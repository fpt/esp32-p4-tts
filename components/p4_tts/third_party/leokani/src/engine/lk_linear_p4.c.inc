/* Leokani engine. MIT, Milliwatt Labs. */
#include <stdlib.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lk_internal.h"
#include "lk_p4.h"

#define ROW_MAX 1920
#define BLOCK 256
#define ROWS_MAX 1024
#define NSPLIT 8

static const lk_model *model;
static int16_t *xt;
static size_t xt_cap;
static int8_t *wrow[2][2];
static int32_t xsum[ROWS_MAX];
static int n_cores = 1, use_simd = 1, inplace = 0, dynamic = 0;
static int worker_core = 0, worker_prio = 5;
static lk_p4_prof prof;

typedef struct {
    const lk_lin *L;
    int8_t *h, *l;
} split_t;
static split_t split[NSPLIT];
static size_t split_bytes;

typedef struct {
    const lk_lin *L;
    const split_t *sp;
    const int16_t *xs;
    int Ip, ldx, rows, ldy;
    int16_t *y;
    int cls;
} job_t;

static job_t wjob;
static int wo0, wo1;
static lk_par_fn wfn;
static void *wctx;
static int wlo, whi;
static SemaphoreHandle_t go, done;
static int wdyn;
static int dnext, dend, dblk;

static inline int claim(void) { return __atomic_fetch_add(&dnext, dblk, __ATOMIC_RELAXED); }

enum { W_POSTED, W_RUNNING, W_CANCELLED };
static int wstate = W_RUNNING;
static uint32_t n_cancel, n_dispatch;

static inline void post(void)
{
    n_dispatch++;
    __atomic_store_n(&wstate, W_POSTED, __ATOMIC_RELEASE);
    xSemaphoreGive(go);
}

static inline void join(int may_cancel)
{
    int want = W_POSTED;
    if (may_cancel && __atomic_compare_exchange_n(&wstate, &want, W_CANCELLED, false, __ATOMIC_ACQ_REL,
                                                  __ATOMIC_ACQUIRE)) {
        n_cancel++;
        return;
    }
    xSemaphoreTake(done, portMAX_DELAY);
}

void lk_p4_join_stats(uint32_t *dispatches, uint32_t *cancelled)
{
    *dispatches = n_dispatch;
    *cancelled = n_cancel;
}

static void set_claims(int n, int blk)
{
    dend = n;
    dblk = blk < 1 ? 1 : blk;
    __atomic_store_n(&dnext, 0, __ATOMIC_RELAXED);
}

static inline uint32_t cyc(void) { return esp_cpu_get_cycle_count(); }

static inline int64_t dot8(const int16_t *x, const int8_t *w, int n)
{
    if (!use_simd)
        return lk_dot_s16s8_c(x, w, n);
    int64_t acc = 0;
    for (int i = 0; i < n; i += BLOCK)
        acc += lk_p4_dot_s16s8(x + i, w + i, n - i < BLOCK ? n - i : BLOCK);
    return acc;
}

void lk_p4_dot_g32(const int16_t *x, const int8_t *c, int ng, int32_t *out);

static uint16_t code_lut[256];

static void unpack_codes(const uint8_t *p, int I, int8_t *c)
{
    uint16_t *d = (uint16_t *)c;
    for (int i = 0; i < I / 2; i++)
        d[i] = code_lut[p[i]];
}

static int64_t dot_g32_c(const int16_t *x, const int8_t *c, const uint16_t *m, int ng)
{
    int64_t acc = 0;
    for (int g = 0; g < ng; g++)
        acc += (int64_t)m[g] * lk_dot_s16s8_c(x + g * LK_G4, c + g * LK_G4, LK_G4);
    return acc;
}

static inline int64_t dot_g32(const int16_t *x, const int8_t *c, const uint16_t *m, int ng)
{
    if (!use_simd)
        return dot_g32_c(x, c, m, ng);
    int32_t part[ROW_MAX / LK_G4];
    lk_p4_dot_g32(x, c, ng, part);
    int64_t acc = 0;
    for (int g = 0; g < ng; g++)
        acc += (int64_t)m[g] * part[g];
    return acc;
}

static const split_t *split_of(const lk_lin *L)
{
    int Ip = (L->I + 15) & ~15;
    for (int k = 0; k < NSPLIT; k++)
        if (split[k].L == L)
            return &split[k];
    for (int k = 0; k < NSPLIT; k++) {
        if (split[k].L)
            continue;
        size_t n = (size_t)L->O * Ip;
        int8_t *h = heap_caps_aligned_calloc(16, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int8_t *l = heap_caps_aligned_calloc(16, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!h || !l) {
            heap_caps_free(h);
            heap_caps_free(l);
            return NULL;
        }
        for (int o = 0; o < L->O; o++)
            for (int i = 0; i < L->I; i++) {
                int32_t w = L->w16[(size_t)o * L->I + i] - 128;
                int32_t hh = (w + 128) >> 8;
                h[(size_t)o * Ip + i] = (int8_t)hh;
                l[(size_t)o * Ip + i] = (int8_t)(w - 256 * hh);
            }
        split[k] = (split_t){L, h, l};
        split_bytes += 2 * n;
        return &split[k];
    }
    return NULL;
}

static void run_range(const job_t *j, int o0, int o1, int8_t *const *w, lk_p4_cls *pc)
{
    const lk_lin *L = j->L;
    const int I = L->I, Ip = j->Ip;
    uint32_t f = 0, d = 0;
    for (int o = o0; o < o1; o++) {
        uint32_t t0 = cyc();
        int64_t b = L->b[o];
        int s = L->shift[o];
        if (L->w4) {
            const int ng = I / LK_G4;
            const uint16_t *m = L->wm + (size_t)o * ng;
            unpack_codes(L->w4 + (size_t)o * (I / 2), I, w[0]);
            uint32_t t1 = cyc();
            for (int r = 0; r < j->rows; r++) {
                int64_t acc = dot_g32(j->xs + (size_t)r * j->ldx, w[0], m, ng);
                j->y[(size_t)r * j->ldy + o] = lk_sat16(lk_rhe(acc + b, s));
            }
            f += t1 - t0;
            d += cyc() - t1;
            continue;
        }
        if (j->sp) {
            const int8_t *h = j->sp->h + (size_t)o * Ip, *l = j->sp->l + (size_t)o * Ip;
            if (!inplace) {
                memcpy(w[0], h, (size_t)Ip);
                memcpy(w[1], l, (size_t)Ip);
                h = w[0];
                l = w[1];
            }
            uint32_t t1 = cyc();
            for (int r = 0; r < j->rows; r++) {
                const int16_t *x = j->xs + (size_t)r * j->ldx;
                int64_t acc = 256 * dot8(x, h, Ip) + dot8(x, l, Ip) + 128 * (int64_t)xsum[r];
                j->y[(size_t)r * j->ldy + o] = lk_sat16(lk_rhe(acc + b, s));
            }
            f += t1 - t0;
            d += cyc() - t1;
            continue;
        }
        const int8_t *wr = L->w8 + (size_t)o * I;
        if (!inplace || (I & 15) || ((uintptr_t)wr & 15)) {
            memcpy(w[0], wr, (size_t)I);
            memset(w[0] + I, 0, (size_t)(Ip - I));
            wr = w[0];
        }
        uint32_t t1 = cyc();
        for (int r = 0; r < j->rows; r++)
            j->y[(size_t)r * j->ldy + o] = lk_sat16(lk_rhe(dot8(j->xs + (size_t)r * j->ldx, wr, Ip) + b, s));
        f += t1 - t0;
        d += cyc() - t1;
    }
    pc->fetch_cyc += f;
    pc->dot_cyc += d;
    pc->bytes += (uint64_t)(L->w4 ? I / 2 + 2 * (I / LK_G4) : I * (j->sp ? 2 : 1)) * (uint64_t)(o1 - o0);
    pc->macs += (uint64_t)I * j->rows * (uint64_t)(o1 - o0);
    pc->calls++;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(go, portMAX_DELAY);
        int want = W_POSTED;
        if (!__atomic_compare_exchange_n(&wstate, &want, W_RUNNING, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            continue;
        if (wdyn) {
            for (int a; (a = claim()) < dend;) {
                int b = a + dblk < dend ? a + dblk : dend;
                if (wfn)
                    wfn(wctx, a, b);
                else
                    run_range(&wjob, a, b, wrow[1], &prof.cls[1][wjob.cls]);
            }
        } else if (wfn)
            wfn(wctx, wlo, whi);
        else
            run_range(&wjob, wo0, wo1, wrow[1], &prof.cls[1][wjob.cls]);
        xSemaphoreGive(done);
    }
}

void lk_linear(const lk_lin *L, const int16_t *x, int ldx, int rows, int16_t *y, int ldy)
{
    const int I = L->I, Ip = (I + 15) & ~15;
    const int cls = model && (const char *)L >= (const char *)&model->v_embed ? 1 : 0;
    const split_t *sp = L->w16 ? split_of(L) : NULL;
    if (L->w16 && !sp)
        abort();
    if (L->w4 && (I % LK_G4 || I > ROW_MAX))
        abort();
    const int direct = ldx == Ip && !((uintptr_t)x & 15) && esp_ptr_internal(x);
    int RB = direct ? rows : (int)(xt_cap / (size_t)Ip);
    if (RB > ROWS_MAX)
        RB = ROWS_MAX;
    for (int r0 = 0; r0 < rows; r0 += RB) {
        int nr = rows - r0 < RB ? rows - r0 : RB;
        const int16_t *xs = x + (size_t)r0 * ldx;
        if (!direct) {
            uint32_t t0 = cyc();
            for (int r = 0; r < nr; r++) {
                memcpy(xt + (size_t)r * Ip, x + (size_t)(r0 + r) * ldx, (size_t)I * sizeof(int16_t));
                for (int i = I; i < Ip; i++)
                    xt[(size_t)r * Ip + i] = 0;
            }
            prof.cls[0][cls].xcopy_cyc += cyc() - t0;
            xs = xt;
        }
        if (sp)
            for (int r = 0; r < nr; r++) {
                int32_t s = 0;
                for (int i = 0; i < I; i++)
                    s += xs[(size_t)r * (direct ? ldx : Ip) + i];
                xsum[r] = s;
            }
        job_t j = {L, sp, xs, Ip, direct ? ldx : Ip, nr, ldy, y + (size_t)r0 * ldy, cls};
        if (n_cores == 2 && L->O >= 16 && dynamic) {
            wfn = NULL;
            wjob = j;
            wdyn = 1;
            set_claims(L->O, L->O / 32 > 2 ? L->O / 32 : 2);
            post();
            for (int a; (a = claim()) < dend;)
                run_range(&j, a, a + dblk < dend ? a + dblk : dend, wrow[0], &prof.cls[0][cls]);
            join(1);
        } else if (n_cores == 2 && L->O >= 16) {
            int mid = L->O / 2;
            wfn = NULL;
            wdyn = 0;
            wjob = j;
            wo0 = mid;
            wo1 = L->O;
            post();
            run_range(&j, 0, mid, wrow[0], &prof.cls[0][cls]);
            join(0);
        } else {
            run_range(&j, 0, L->O, wrow[0], &prof.cls[0][cls]);
        }
    }
}

void lk_par(lk_par_fn fn, void *ctx, int n)
{
    if (n_cores != 2 || n < 2) {
        fn(ctx, 0, n);
        return;
    }
    wfn = fn;
    wctx = ctx;
    if (dynamic) {
        wdyn = 1;
        set_claims(n, n / 16 > 1 ? n / 16 : 1);
        post();
        for (int a; (a = claim()) < dend;)
            fn(ctx, a, a + dblk < dend ? a + dblk : dend);
        join(1);
        return;
    }
    int mid = n / 2;
    wdyn = 0;
    wlo = mid;
    whi = n;
    post();
    fn(ctx, 0, mid);
    join(0);
}

void lk_prof_stage(int stage)
{
    static int cur = LK_ST_OTHER;
    static int64_t t_last;
    int64_t t = esp_timer_get_time();
    if (t_last)
        prof.stage_us[cur] += t - t_last;
    t_last = t;
    cur = stage;
}

void lk_p4_prof_reset(void)
{
    lk_prof_stage(LK_ST_OTHER);
    memset(&prof, 0, sizeof prof);
}

const lk_p4_prof *lk_p4_prof_get(void)
{
    lk_prof_stage(LK_ST_OTHER);
    return &prof;
}

int lk_p4_reserve_sram(size_t bytes)
{
    if (xt)
        return 0;
    bytes &= ~(size_t)15;
    if (!(xt = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_INTERNAL)))
        return -1;
    xt_cap = bytes / sizeof(int16_t);
    return 0;
}

int lk_p4_init(const lk_model *m, int cores)
{
    for (int b = 0; b < 256; b++)
        code_lut[b] = (uint16_t)((uint8_t)(2 * (b & 15) - 15) | (uint8_t)(2 * (b >> 4) - 15) << 8);
    model = m;
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 2; k++)
            if (!wrow[c][k] && !(wrow[c][k] = heap_caps_aligned_alloc(16, ROW_MAX, MALLOC_CAP_INTERNAL)))
                return -1;
    if (!xt) {
        size_t want = 128 * 1024, big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (big < 80 * 1024)
            want = 16 * 1024;
        else if (want > big - 64 * 1024)
            want = big - 64 * 1024;
        want &= ~(size_t)15;
        if (!(xt = heap_caps_aligned_alloc(16, want, MALLOC_CAP_INTERNAL)))
            return -1;
        xt_cap = want / sizeof(int16_t);
    }
    if (!go) {
        go = xSemaphoreCreateBinary();
        done = xSemaphoreCreateBinary();
        if (!go || !done || xTaskCreatePinnedToCore(worker, "lk_worker", 8192, NULL, worker_prio, NULL, worker_core) != pdPASS)
            return -1;
    }
    n_cores = cores;
    return 0;
}

void lk_p4_set_model(const lk_model *m)
{
    if (m != model)
        for (int k = 0; k < NSPLIT; k++) {
            heap_caps_free(split[k].h);
            heap_caps_free(split[k].l);
            split[k] = (split_t){0};
        }
    if (m != model)
        split_bytes = 0;
    model = m;
}

void lk_p4_set_worker(int core, int prio)
{
    worker_core = core == 1 ? 1 : 0;
    worker_prio = prio;
}
void lk_p4_set_dynamic(int on) { dynamic = on != 0; }
int lk_p4_dynamic(void) { return dynamic; }
void lk_p4_set_cores(int cores) { n_cores = cores == 2 ? 2 : 1; }
int lk_p4_cores(void) { return n_cores; }
void lk_p4_set_simd(int on) { use_simd = on; }
int lk_p4_simd(void) { return use_simd; }
void lk_p4_set_inplace(int on) { inplace = on != 0; }
int lk_p4_inplace(void) { return inplace; }
size_t lk_p4_sram_bytes(void) { return xt_cap * sizeof(int16_t) + 4 * ROW_MAX; }
size_t lk_p4_split_bytes(void) { return split_bytes; }

int lk_p4_selftest(void)
{
    static const int lens[] = {16, 112, 256, 272, 384, 512, 768, 960, 1280, 1920};
    int16_t *x = heap_caps_aligned_alloc(16, ROW_MAX * sizeof(int16_t), MALLOC_CAP_INTERNAL);
    int16_t *w = heap_caps_aligned_alloc(16, ROW_MAX * sizeof(int16_t), MALLOC_CAP_INTERNAL);
    int8_t *w8 = heap_caps_aligned_alloc(16, ROW_MAX, MALLOC_CAP_INTERNAL);
    int8_t *h = heap_caps_aligned_alloc(16, ROW_MAX, MALLOC_CAP_INTERNAL);
    int8_t *l = heap_caps_aligned_alloc(16, ROW_MAX, MALLOC_CAP_INTERNAL);
    int8_t *c4 = heap_caps_aligned_alloc(16, ROW_MAX, MALLOC_CAP_INTERNAL);
    int bad = -1;
    if (x && w && w8 && h && l && c4) {
        uint32_t seed = 0x9e4a11u;
        int keep = use_simd;
        bad = 0;
        for (int round = 0; round < 24; round++) {
            int mode = round % 3;
            for (int i = 0; i < ROW_MAX; i++) {
                seed = seed * 1664525u + 1013904223u;
                x[i] = mode == 0 ? (int16_t)(seed >> 16) : mode == 1 ? (int16_t)((seed >> 31) ? 32767 : -32768)
                                                                      : (int16_t)((int32_t)(seed >> 20) - 2048);
                w[i] = mode == 1 ? (int16_t)((seed >> 30) & 1 ? 32767 : -32768) : (int16_t)(seed >> 3);
                w8[i] = (int8_t)w[i];
                int32_t v = w[i] - 128, hh = (v + 128) >> 8;
                h[i] = (int8_t)hh;
                l[i] = (int8_t)(v - 256 * hh);
            }
            for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
                int n = lens[k];
                int64_t ref8 = lk_dot_s16s8_c(x, w8, n), ref16 = 0, sx = 0;
                for (int i = 0; i < n; i++) {
                    ref16 += (int32_t)x[i] * w[i];
                    sx += x[i];
                }
                use_simd = 1;
                bad += dot8(x, w8, n) != ref8;
                bad += 256 * dot8(x, h, n) + dot8(x, l, n) + 128 * sx != ref16;
                if (n % LK_G4 == 0) {
                    uint16_t m[ROW_MAX / LK_G4];
                    int64_t ref4 = 0;
                    for (int g = 0; g < n / LK_G4; g++)
                        m[g] = (uint16_t)(mode == 1 ? 2047 : 1 + ((seed >> (g % 16)) & 2047) % 2047);
                    for (int i = 0; i < n; i++) {
                        int8_t c = (int8_t)(mode == 1 ? ((w[i] & 1) ? 15 : -15) : 2 * ((uint16_t)w[i] & 15) - 15);
                        c4[i] = c;
                        ref4 += (int64_t)x[i] * (c * m[i / LK_G4]);
                    }
                    bad += dot_g32(x, c4, m, n / LK_G4) != ref4;
                }
            }
        }
        use_simd = bad == 0 && keep;
    }
    heap_caps_free(x);
    heap_caps_free(w);
    heap_caps_free(w8);
    heap_caps_free(h);
    heap_caps_free(l);
    heap_caps_free(c4);
    return bad;
}
