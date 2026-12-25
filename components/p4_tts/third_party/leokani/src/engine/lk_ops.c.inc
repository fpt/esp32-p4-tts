/* Leokani engine. MIT, Milliwatt Labs. */
#include <math.h>
#include <string.h>

#include "lk_internal.h"

uint64_t lk_isqrt(uint64_t v)
{
    uint64_t r = 0, b = (uint64_t)1 << 62;
    while (b > v)
        b >>= 2;
    while (b) {
        if (v >= r + b) {
            v -= r + b;
            r = (r >> 1) + b;
        } else {
            r >>= 1;
        }
        b >>= 2;
    }
    return r;
}

int64_t lk_dot_s16s8_c(const int16_t *x, const int8_t *w, int n)
{
    int64_t acc = 0;
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        int32_t s = 0;
        for (int j = 0; j < 16; j++)
            s += (int32_t)x[i + j] * w[i + j];
        acc += s;
    }
    for (; i < n; i++)
        acc += (int32_t)x[i] * w[i];
    return acc;
}

#if !defined(LK_PORT_LINEAR)
static int64_t dot_s16s16(const int16_t *x, const int16_t *w, int n)
{
    int64_t acc = 0;
    for (int i = 0; i < n; i++)
        acc += (int32_t)x[i] * w[i];
    return acc;
}
#endif

void lk_unpack4_row(const lk_lin *L, int o, int16_t *dst)
{
    const uint8_t *p = L->w4 + (size_t)o * ((L->I + 1) / 2);
    const uint16_t *m = L->wm + (size_t)o * ((L->I + LK_G4 - 1) / LK_G4);
    for (int i = 0; i < L->I; i++) {
        int k = i & 1 ? p[i >> 1] >> 4 : p[i >> 1] & 15;
        dst[i] = (int16_t)((2 * k - 15) * m[i / LK_G4]);
    }
}

#if !defined(LK_HAVE_P4_DOT)
int64_t lk_dot_s16s8(const int16_t *x, const int8_t *w, int n)
{
    return lk_dot_s16s8_c(x, w, n);
}
#endif

#if !defined(LK_PORT_LINEAR)
void lk_linear(const lk_lin *L, const int16_t *x, int ldx, int rows, int16_t *y, int ldy)
{
    static int16_t row[5 * 384];
    for (int o = 0; o < L->O; o++) {
        int64_t b = L->b[o];
        int s = L->shift[o];
        if (L->w4) {
            lk_unpack4_row(L, o, row);
            for (int r = 0; r < rows; r++)
                y[(size_t)r * ldy + o] = lk_sat16(lk_rhe(dot_s16s16(x + (size_t)r * ldx, row, L->I) + b, s));
        } else if (L->w8) {
            const int8_t *w = L->w8 + (size_t)o * L->I;
            for (int r = 0; r < rows; r++)
                y[(size_t)r * ldy + o] = lk_sat16(lk_rhe(lk_dot_s16s8(x + (size_t)r * ldx, w, L->I) + b, s));
        } else {
            const int16_t *w = L->w16 + (size_t)o * L->I;
            for (int r = 0; r < rows; r++)
                y[(size_t)r * ldy + o] = lk_sat16(lk_rhe(dot_s16s16(x + (size_t)r * ldx, w, L->I) + b, s));
        }
    }
}
#endif

static inline int64_t rdiv_est(int64_t n, int64_t D, float qf)
{
    if (!(qf > -16777216.0f && qf < 16777216.0f))
        return lk_rdiv(n, D);
    int64_t q = (int32_t)qf;
    int64_t r = n - q * D;
    while (r < 0) {
        q--;
        r += D;
    }
    while (r >= D) {
        q++;
        r -= D;
    }
    if (r > D - r || (r == D - r && (q & 1)))
        q++;
    return q;
}

typedef struct {
    const lk_ln *L;
    const int16_t *x;
    int ldx, ldy;
    int16_t *y;
} ln_job;

static void ln_rows(void *ctx, int r0, int r1)
{
    const ln_job *j = ctx;
    const lk_ln *L = j->L;
    const int C = L->C, k = L->k;
    int32_t d[384];
    for (int r = r0; r < r1; r++) {
        const int16_t *q = j->x + (size_t)r * j->ldx;
        int32_t S = 0;
        int64_t V = 0;
        for (int i = 0; i < C; i++)
            S += q[i];
        for (int i = 0; i < C; i++) {
            d[i] = C * q[i] - S;
            V += (int64_t)d[i] * d[i];
        }
        int64_t R = (int64_t)lk_isqrt((uint64_t)(V + L->eps));
        int64_t D = k >= 0 ? R : R * ((int64_t)1 << -k);
        float sc = ldexpf(1.0f / (float)R, k);
        int16_t *o = j->y + (size_t)r * j->ldy;
        for (int i = 0; i < C; i++) {
            int64_t num = (int64_t)d[i] * L->g[i];
            int64_t n = k >= 0 ? num * ((int64_t)1 << k) : num;
            o[i] = lk_sat16(rdiv_est(n, D, (float)d[i] * (float)L->g[i] * sc) + L->beta[i]);
        }
    }
}

void lk_layernorm(const lk_ln *L, const int16_t *x, int ldx, int rows, int16_t *y, int ldy)
{
    ln_job j = {L, x, ldx, ldy, y};
    if (rows > 1)
        lk_par(ln_rows, &j, rows);
    else
        ln_rows(&j, 0, rows);
}

typedef struct {
    const int16_t *table, *x;
    int16_t *y;
} lut_job;

static void lut_range(void *ctx, int i0, int i1)
{
    const lut_job *j = ctx;
    for (int i = i0; i < i1; i++)
        j->y[i] = lk_lut16(j->table, j->x[i]);
}

void lk_lut16_rows(const int16_t *table, const int16_t *x, int n, int16_t *y)
{
    lut_job j = {table, x, y};
    if (n >= 256)
        lk_par(lut_range, &j, n);
    else
        lut_range(&j, 0, n);
}

#if !defined(LK_PORT_PAR)
void lk_par(lk_par_fn fn, void *ctx, int n)
{
    fn(ctx, 0, n);
}
#endif

uint32_t lk_crc32(uint32_t crc, const void *data, size_t n)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    const uint8_t *p = data;
    crc = ~crc;
    while (n--)
        crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
