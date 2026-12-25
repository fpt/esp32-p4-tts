/* Leokani engine. MIT, Milliwatt Labs. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "lk_internal.h"

#define D_ENC 256
#define D_DEC 384
#define D_VOC 256
#define D_FF 768

typedef struct {
    int16_t *buf;
    int w, cap, first, n;
} rows_t;

struct lk_synth {
    const lk_model *m;
    int K, KMAX, K0;
    lk_tap_fn tap;
    void *tap_ctx;

    int N, T;
    int16_t *z;
    int32_t d80[LK_MAX_IDS];

    int16_t *e_emb, *e_a, *e_b, *e_pre, *e_oin, *e_cat;

    int dec_t, ph, ph_k;
    int32_t h[2][D_DEC], he[D_ENC];
    int16_t *xin, *x, *nrm, *pre, *oin, *y, *x8;

    rows_t xb;
    int post_t, x_closed;
    int16_t *pc, *pg, *mel;

    rows_t mb;
    int voc_t, mel_closed;
    int16_t *ve, *vx, *vxp, *vdw, *vz, *vh, *vg, *vy, *vhead;
    int16_t hist[8][6 * D_VOC];
    int32_t re[LK_BINS], im[LK_BINS];
    float frame[LK_NFFT], ola[LK_NFFT + LK_HOP], win[LK_NFFT], win2[LK_NFFT];
    float audio[LK_HOP + LK_PAD];
    int ola_t, finished;
};

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
static void *lk_alloc(size_t n) { return heap_caps_aligned_calloc(16, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
#ifndef LK_FAST_RESERVE
#define LK_FAST_RESERVE (32 * 1024)
#endif
static void *lk_alloc_fast(size_t n)
{
    void *p = NULL;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + LK_FAST_RESERVE)
        p = heap_caps_aligned_calloc(16, 1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : lk_alloc(n);
}
static void lk_free(void *p) { heap_caps_free(p); }
#else
static void *lk_alloc(size_t n)
{
    void *p = NULL;
    if (posix_memalign(&p, 16, (n + 15) & ~(size_t)15))
        return NULL;
    memset(p, 0, n);
    return p;
}
static void lk_free(void *p) { free(p); }
#define lk_alloc_fast lk_alloc
#endif

static int rows_init(rows_t *r, int w, int cap)
{
    r->buf = lk_alloc((size_t)w * cap * sizeof(int16_t));
    r->w = w;
    r->cap = cap;
    r->first = r->n = 0;
    return r->buf ? 0 : -1;
}

static int16_t *rows_at(rows_t *r, int abs_row) { return r->buf + (size_t)(abs_row - r->first) * r->w; }

static void rows_drop_before(rows_t *r, int abs_row)
{
    int k = abs_row - r->first;
    if (k <= 0)
        return;
    if (k > r->n)
        k = r->n;
    memmove(r->buf, r->buf + (size_t)k * r->w, (size_t)(r->n - k) * r->w * sizeof(int16_t));
    r->first += k;
    r->n -= k;
}

static void rows_push(rows_t *r, const int16_t *src, int count)
{
    int16_t *d = r->buf + (size_t)r->n * r->w;
    if (src)
        memcpy(d, src, (size_t)count * r->w * sizeof(int16_t));
    else
        memset(d, 0, (size_t)count * r->w * sizeof(int16_t));
    r->n += count;
}

typedef struct {
    const int16_t *pre;
    int16_t *oin;
    int32_t *h;
    int d, rows, reverse, oshift;
} scan_job;

static void scan(void *ctx, int i0, int i1)
{
    const scan_job *j = ctx;
    const int d = j->d, d3 = 3 * d;
    for (int k = 0; k < j->rows; k++) {
        int r = j->reverse ? j->rows - 1 - k : k;
        const int16_t *f = j->pre + (size_t)r * d3, *c = f + d, *g = f + 2 * d;
        int16_t *o = j->oin + (size_t)r * d;
        for (int i = i0; i < i1; i++) {
            int64_t hv = lk_rhe((int64_t)f[i] * j->h[i] + (int64_t)(32768 - f[i]) * ((int64_t)c[i] * (1 << LK_HX)), 15);
            j->h[i] = lk_sat32(hv);
            o[i] = lk_sat16(lk_rhe((int64_t)g[i] * j->h[i], j->oshift));
        }
    }
}

static void mlgru(const lk_mlgru *M, const int16_t *x, int ldx, int rows, int reverse, int32_t *h, int16_t *pre,
                  int16_t *oin, int16_t *out, int ldo)
{
    const int d = M->wo.O, d3 = 3 * d;
    lk_linear(&M->fcg, x, ldx, rows, pre, d3);
    for (int r = 0; r < rows; r++) {
        int16_t *p = pre + (size_t)r * d3;
        lk_lut16_rows(M->sig_f, p, d, p);
        lk_lut16_rows(M->silu, p + d, d, p + d);
        lk_lut16_rows(M->sig_g, p + 2 * d, d, p + 2 * d);
    }
    scan_job j = {pre, oin, h, d, rows, reverse, M->oshift};
    lk_par(scan, &j, d);
    lk_linear(&M->wo, oin, d, rows, out, ldo);
}

typedef struct {
    int16_t *x;
    const int16_t *y;
} add_job;

static void add_range(void *ctx, int i0, int i1)
{
    const add_job *j = ctx;
    for (int i = i0; i < i1; i++)
        j->x[i] = lk_sat16_32((int32_t)j->x[i] + j->y[i]);
}

static void add_sat(int16_t *x, const int16_t *y, int n)
{
    add_job j = {x, y};
    lk_par(add_range, &j, n);
}

lk_synth *lk_synth_new(const lk_model *m, int chunk_frames)
{
    lk_synth *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    if (lk_fft_init()) {
        free(s);
        return NULL;
    }
    s->m = m;
    s->K = chunk_frames < 1 ? 8 : chunk_frames;
    s->KMAX = s->K + 8;
    const int N = LK_MAX_IDS, K = s->K, KM = s->KMAX;
    int ok = 1;
#define A(p, n) ok &= ((p) = lk_alloc((size_t)(n) * sizeof(int16_t))) != NULL
    A(s->z, N * D_ENC);
    A(s->e_emb, (N + 4) * 192);
    A(s->e_a, (N + 4) * D_ENC);
    A(s->e_b, (N + 4) * D_ENC);
    A(s->e_pre, N * 3 * D_ENC);
    A(s->e_oin, N * D_ENC);
    A(s->e_cat, N * 2 * D_ENC);
    A(s->xin, K * 257);
    A(s->x, K * D_DEC);
    A(s->nrm, K * D_DEC);
    A(s->pre, K * 3 * D_DEC);
    A(s->oin, K * D_DEC);
    A(s->y, K * D_DEC);
    A(s->x8, K * D_DEC);
    A(s->pc, KM * 256);
    A(s->pg, KM * 256);
    A(s->mel, KM * LK_MELS);
    A(s->vhead, KM * 2 * LK_BINS);
#define F(p, n) ok &= ((p) = lk_alloc_fast((size_t)(n) * sizeof(int16_t))) != NULL
    F(s->vxp, (KM + 6) * D_VOC);
    F(s->vdw, KM * D_VOC);
    F(s->vz, KM * D_VOC);
    F(s->vx, KM * D_VOC);
    F(s->vy, KM * D_VOC);
    F(s->vg, KM * D_FF);
    F(s->vh, KM * D_FF);
    F(s->ve, KM * D_VOC);
#undef F
#undef A
    ok &= rows_init(&s->xb, D_DEC, K + 16) == 0;
    ok &= rows_init(&s->mb, LK_MELS, KM + 16) == 0;
    if (!ok) {
        lk_synth_free(s);
        return NULL;
    }
    for (int n = 0; n < LK_NFFT; n++) {
        double w = 0.5 - 0.5 * cos(2.0 * M_PI * n / LK_NFFT);
        s->win[n] = (float)w;
        s->win2[n] = (float)(w * w);
    }
    s->finished = 1;
    return s;
}

void lk_synth_free(lk_synth *s)
{
    if (!s)
        return;
    int16_t *bufs[] = {s->z, s->e_emb, s->e_a, s->e_b, s->e_pre, s->e_oin, s->e_cat, s->xin, s->x, s->nrm,
                       s->pre, s->oin, s->y, s->x8, s->pc, s->pg, s->mel, s->ve, s->vx, s->vxp, s->vdw, s->vz,
                       s->vh, s->vg, s->vy, s->vhead, s->xb.buf, s->mb.buf};
    for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; i++)
        lk_free(bufs[i]);
    free(s);
}

void lk_synth_set_tap(lk_synth *s, lk_tap_fn fn, void *ctx)
{
    s->tap = fn;
    s->tap_ctx = ctx;
}

int lk_synth_pcm_max(const lk_synth *s) { return (s->KMAX + 8) * LK_HOP + LK_PAD; }

#define TAP(kind, frame, data, n) \
    do { if (s->tap) s->tap(s->tap_ctx, kind, frame, data, n); } while (0)

int lk_synth_begin(lk_synth *s, const int16_t *ids, int n)
{
    const lk_model *m = s->m;
    if (n < 1 || n > LK_MAX_IDS)
        return -1;
    for (int i = 0; i < n; i++)
        if (ids[i] < 0 || ids[i] >= m->n_vocab)
            return -2;
    LK_PROF(LK_ST_ENC);
    s->N = n;

    memset(s->e_emb, 0, (size_t)(n + 4) * 192 * sizeof(int16_t));
    for (int i = 0; i < n; i++)
        memcpy(s->e_emb + (size_t)(i + 2) * 192, m->embed + (size_t)ids[i] * 192, 192 * sizeof(int16_t));
    const int16_t *in = s->e_emb;
    int ld = 192;
    for (int c = 0; c < 3; c++) {
        int16_t *dst = (c & 1) ? s->e_b : s->e_a;
        memset(dst, 0, (size_t)(n + 4) * D_ENC * sizeof(int16_t));
        int16_t *rowp = dst + 2 * D_ENC;
        lk_linear(&m->conv[c], in, ld, n, s->e_pre, D_ENC);
        lk_lut16_rows(m->gelu[c], s->e_pre, n * D_ENC, s->e_pre);
        lk_layernorm(&m->ln[c], s->e_pre, D_ENC, n, rowp, D_ENC);
        in = dst;
        ld = D_ENC;
    }
    const int16_t *x = in + 2 * D_ENC;
    memset(s->he, 0, sizeof s->he);
    mlgru(&m->fwd, x, D_ENC, n, 0, s->he, s->e_pre, s->e_oin, s->e_cat, 2 * D_ENC);
    memset(s->he, 0, sizeof s->he);
    mlgru(&m->bwd, x, D_ENC, n, 1, s->he, s->e_pre, s->e_oin, s->e_cat + D_ENC, 2 * D_ENC);
    lk_linear(&m->enc_out, s->e_cat, 2 * D_ENC, n, s->e_a, D_ENC);
    lk_layernorm(&m->enc_norm, s->e_a, D_ENC, n, s->z, D_ENC);
    int16_t logd[LK_MAX_IDS];
    lk_linear(&m->dur, s->z, D_ENC, n, logd, 1);
    s->T = 0;
    for (int i = 0; i < n; i++) {
        int d40 = 1;
        for (int k = 0; k < LK_DUR_THR; k++)
            d40 += logd[i] >= m->dur_thr[k];
        s->d80[i] = 2 * d40;
        s->T += s->d80[i];
    }
    TAP(LK_TAP_D80, 0, s->d80, n);

    s->dec_t = s->ph = s->ph_k = 0;
    memset(s->h, 0, sizeof s->h);
    s->xb.first = s->xb.n = 0;
    rows_push(&s->xb, NULL, 2);
    s->post_t = s->x_closed = 0;
    s->mb.first = s->mb.n = 0;
    s->voc_t = s->mel_closed = 0;
    memset(s->hist, 0, sizeof s->hist);
    memset(s->ola, 0, sizeof s->ola);
    s->ola_t = 0;
    s->finished = 0;
    LK_PROF(LK_ST_OTHER);
    return s->T;
}

static void decode_chunk(lk_synth *s, int rows)
{
    const lk_model *m = s->m;
    for (int r = 0; r < rows; r++) {
        int16_t *row = s->xin + (size_t)r * 257;
        memcpy(row, s->z + (size_t)s->ph * D_ENC, D_ENC * sizeof(int16_t));
        int64_t d = s->d80[s->ph];
        row[256] = lk_sat16(lk_rdiv((int64_t)(2 * s->ph_k + 1) * ((int64_t)1 << m->frac_z), 2 * d));
        if (++s->ph_k == d) {
            s->ph_k = 0;
            s->ph++;
        }
    }
    lk_linear(&m->dec_in, s->xin, 257, rows, s->x, D_DEC);
    for (int j = 0; j < 2; j++) {
        lk_layernorm(&m->dec_ln[j], s->x, D_DEC, rows, s->nrm, D_DEC);
        mlgru(&m->dec[j], s->nrm, D_DEC, rows, 0, s->h[j], s->pre, s->oin, s->y, D_DEC);
        add_sat(s->x, s->y, rows * D_DEC);
    }
    for (int i = 0; i < rows * D_DEC; i++)
        s->x8[i] = lk_sat16(lk_rhe(s->x[i], m->post_in_shift));
    rows_push(&s->xb, s->x8, rows);
    s->dec_t += rows;
    if (s->dec_t == s->T) {
        rows_push(&s->xb, NULL, 2);
        s->x_closed = 1;
    }
}

static void push_mel(lk_synth *s, const int16_t *mel, int rows)
{
    if (s->mb.n == 0 && s->mb.first == 0)
        for (int k = 0; k < 4; k++)
            rows_push(&s->mb, mel, 1);
    rows_push(&s->mb, mel, rows);
}

static int post_stage(lk_synth *s)
{
    const lk_model *m = s->m;
    int done = 0;
    while (s->post_t < s->T) {
        int last = s->xb.first + s->xb.n - 1;
        int rows = last - 4 - s->post_t + 1;
        if (rows <= 0)
            break;
        if (rows > s->KMAX)
            rows = s->KMAX;
        if (rows > s->T - s->post_t)
            rows = s->T - s->post_t;
        lk_linear(&m->post, rows_at(&s->xb, s->post_t), D_DEC, rows, s->pc, 256);
        lk_lut16_rows(m->post_gelu, s->pc, rows * 256, s->pg);
        lk_linear(&m->head, s->pg, 256, rows, s->mel, LK_MELS);
        for (int r = 0; r < rows; r++)
            TAP(LK_TAP_MEL, s->post_t + r, s->mel + (size_t)r * LK_MELS, LK_MELS);
        push_mel(s, s->mel, rows);
        s->post_t += rows;
        rows_drop_before(&s->xb, s->post_t);
        done += rows;
    }
    if (s->post_t == s->T && !s->mel_closed) {
        const int16_t *lastrow = rows_at(&s->mb, s->mb.first + s->mb.n - 1);
        int16_t tmp[LK_MELS];
        memcpy(tmp, lastrow, sizeof tmp);
        rows_push(&s->mb, tmp, 1);
        rows_push(&s->mb, tmp, 1);
        s->mel_closed = 1;
    }
    return done;
}

static int emit(lk_synth *s, int16_t *pcm, int max, int written)
{

    const int t = s->ola_t - 1, T = s->T;
    int k = 0;
    for (int i = 0; i < LK_HOP; i++) {
        int u = t * LK_HOP + i, sidx = u - LK_PAD;
        if (sidx < 0 || sidx >= T * LK_HOP)
            continue;
        int j0 = u - (LK_NFFT - 1) <= 0 ? 0 : (u - (LK_NFFT - 1) + LK_HOP - 1) / LK_HOP;
        int j1 = u / LK_HOP < T - 1 ? u / LK_HOP : T - 1;
        float env = 0.0f;
        for (int j = j0; j <= j1; j++)
            env += s->win2[u - j * LK_HOP];
        float y = s->ola[i] / (env > 1e-11f ? env : 1e-11f);
        s->audio[k++] = y;
        float c = y < -1.0f ? -1.0f : y > 1.0f ? 1.0f : y;
        if (written < max)
            pcm[written++] = (int16_t)lrintf(c * 32767.0f);
    }
    TAP(LK_TAP_AUDIO, t, s->audio, k);
    memmove(s->ola, s->ola + LK_HOP, (LK_NFFT) * sizeof(float));
    memset(s->ola + LK_NFFT, 0, LK_HOP * sizeof(float));
    return written;
}

typedef struct {
    const lk_lin *L;
    const int16_t *x;
    int16_t *y;
    int rows;
} dw_job;

static void dw_range(void *ctx, int c0, int c1)
{
    const dw_job *j = ctx;
    const lk_lin *L = j->L;
    for (int r = 0; r < j->rows; r++) {
        const int16_t *x = j->x + (size_t)r * D_VOC;
        int16_t *y = j->y + (size_t)r * D_VOC;
        for (int c = c0; c < c1; c++) {
            const int8_t *w = L->w8 + c * 7;
            int32_t sum = 0;
            for (int k = 0; k < 7; k++)
                sum += (int32_t)x[k * D_VOC + c] * w[k];
            int64_t acc = (int64_t)L->b[c] + sum;
            int sh = L->shift[c];
            y[c] = sh >= 1 && sh <= 30 && acc == (int32_t)acc ? lk_sat16_32(lk_rhe32((int32_t)acc, sh))
                                                               : lk_sat16(lk_rhe(acc, sh));
        }
    }
}

typedef struct {
    const lk_model *m;
    const int16_t *lm, *ph;
    int32_t *re, *im;
} spec_job;

static void spec_range(void *ctx, int k0, int k1)
{
    const spec_job *j = ctx;
    const lk_model *m = j->m;
    for (int k = k0; k < k1; k++) {
        int64_t mag = lk_sat32(lk_lut(m->v_exp, 1, j->lm[k]));
        uint32_t u = (uint32_t)(uint64_t)lk_rhe((int64_t)j->ph[k] * m->turn_k, 16) & 0xFFFFu;
        uint32_t uc = (u + 16384u) & 0xFFFFu;
        int i = (int)(u >> 4), ic = (int)(uc >> 4);
        int32_t sn = m->v_sin[i] + lk_rhe32((m->v_sin[i + 1] - m->v_sin[i]) * (int32_t)(u & 15), 4);
        int32_t cs = m->v_sin[ic] + lk_rhe32((m->v_sin[ic + 1] - m->v_sin[ic]) * (int32_t)(uc & 15), 4);
        j->re[k] = (int32_t)lk_rhe(mag * cs, 15);
        j->im[k] = (int32_t)lk_rhe(mag * sn, 15);
    }
}

static int vocoder_stage(lk_synth *s, int16_t *pcm, int max, int written)
{
    const lk_model *m = s->m;
    while (s->voc_t < s->T) {
        int last = s->mb.first + s->mb.n - 1;
        int rows = last - 6 - s->voc_t + 1;
        if (rows <= 0)
            break;
        if (rows > s->KMAX)
            rows = s->KMAX;
        if (rows > s->T - s->voc_t)
            rows = s->T - s->voc_t;
        LK_PROF(LK_ST_VOC);
        lk_linear(&m->v_embed, rows_at(&s->mb, s->voc_t), LK_MELS, rows, s->ve, D_VOC);
        LK_PROF(LK_ST_VLN);
        lk_layernorm(&m->v_norm, s->ve, D_VOC, rows, s->vx, D_VOC);
        for (int b = 0; b < 8; b++) {
            const lk_block *B = &m->blk[b];
            LK_PROF(LK_ST_VDW);
            memcpy(s->vxp, s->hist[b], sizeof s->hist[b]);
            memcpy(s->vxp + 6 * D_VOC, s->vx, (size_t)rows * D_VOC * sizeof(int16_t));
            dw_job dj = {&B->dw, s->vxp, s->vdw, rows};
            lk_par(dw_range, &dj, D_VOC);
            memcpy(s->hist[b], s->vxp + (size_t)rows * D_VOC, sizeof s->hist[b]);
            LK_PROF(LK_ST_VLN);
            lk_layernorm(&B->ln, s->vdw, D_VOC, rows, s->vz, D_VOC);
            LK_PROF(LK_ST_VOC);
            lk_linear(&B->pw1, s->vz, D_VOC, rows, s->vh, D_FF);
            LK_PROF(LK_ST_VGELU);
            lk_lut16_rows(B->gelu, s->vh, rows * D_FF, s->vg);
            LK_PROF(LK_ST_VOC);
            lk_linear(&B->pw2, s->vg, D_FF, rows, s->vy, D_VOC);
            LK_PROF(LK_ST_VRES);
            add_sat(s->vx, s->vy, rows * D_VOC);
        }
        LK_PROF(LK_ST_VLN);
        lk_layernorm(&m->v_final, s->vx, D_VOC, rows, s->vz, D_VOC);
        LK_PROF(LK_ST_VOC);
        lk_linear(&m->v_head, s->vz, D_VOC, rows, s->vhead, 2 * LK_BINS);
        for (int r = 0; r < rows; r++) {
            LK_PROF(LK_ST_SPEC);
            const int16_t *lm = s->vhead + (size_t)r * 2 * LK_BINS, *ph = lm + LK_BINS;
            int t = s->voc_t + r;
            TAP(LK_TAP_LOGMAG, t, lm, LK_BINS);
            TAP(LK_TAP_PHASE, t, ph, LK_BINS);
            spec_job sj = {m, lm, ph, s->re, s->im};
            lk_par(spec_range, &sj, LK_BINS);
            TAP(LK_TAP_RE, t, s->re, LK_BINS);
            TAP(LK_TAP_IM, t, s->im, LK_BINS);
            LK_PROF(LK_ST_ISTFT);
            lk_irfft1024(s->re, s->im, s->frame);
            for (int n = 0; n < LK_NFFT; n++)
                s->ola[n] += s->frame[n] * s->win[n];
            s->ola_t++;
            written = emit(s, pcm, max, written);
        }
        s->voc_t += rows;
        rows_drop_before(&s->mb, s->voc_t);
        LK_PROF(LK_ST_VOC);
    }
    if (s->voc_t == s->T && !s->finished) {
        int k = 0, T = s->T;
        for (int i = 0; i < LK_PAD; i++) {
            int u = T * LK_HOP + i;
            int j0 = (u - (LK_NFFT - 1) + LK_HOP - 1) / LK_HOP, j1 = T - 1;
            if (j0 < 0)
                j0 = 0;
            float env = 0.0f;
            for (int j = j0; j <= j1; j++)
                env += s->win2[u - j * LK_HOP];
            float y = s->ola[i] / (env > 1e-11f ? env : 1e-11f);
            s->audio[k++] = y;
            float c = y < -1.0f ? -1.0f : y > 1.0f ? 1.0f : y;
            if (written < max)
                pcm[written++] = (int16_t)lrintf(c * 32767.0f);
        }
        TAP(LK_TAP_AUDIO, T, s->audio, k);
        s->finished = 1;
    }
    return written;
}

void lk_synth_set_first(lk_synth *s, int rows)
{
    s->K0 = rows;
}

int lk_synth_step(lk_synth *s, int16_t *pcm, int max)
{
    int written = 0;
    while (!s->finished && written == 0) {
        if (s->dec_t < s->T) {
            int k = s->dec_t == 0 && s->K0 > 0 && s->K0 < s->K ? s->K0 : s->K;
            int rows = s->T - s->dec_t < k ? s->T - s->dec_t : k;
            LK_PROF(LK_ST_DEC);
            decode_chunk(s, rows);
        }
        LK_PROF(LK_ST_POST);
        post_stage(s);
        LK_PROF(LK_ST_VOC);
        written = vocoder_stage(s, pcm, max, written);
    }
    LK_PROF(LK_ST_OTHER);
    return written;
}
