/* Leokani engine. MIT, Milliwatt Labs. */
#ifndef LK_INTERNAL_H
#define LK_INTERNAL_H

#include "lk_q8.h"

#define LK_LUT_SHIFT 5
#define LK_LUT_N 2049
#define LK_SIN_N 4097
#define LK_HX 16
#define LK_DUR_THR 254
#define LK_PAD ((LK_NFFT - LK_HOP) / 2)
#define LK_LOOKAHEAD 2

#define LK_G4 32

typedef struct {
    int O, I;
    const int8_t *w8;
    const int16_t *w16;
    const uint8_t *w4;
    const uint16_t *wm;
    const int32_t *b;
    const int8_t *shift;
} lk_lin;

typedef struct {
    int C;
    const int32_t *g, *beta;
    int64_t eps;
    int k;
} lk_ln;

typedef struct {
    lk_lin fcg, wo;
    const int16_t *sig_f, *silu, *sig_g;
    int oshift;
} lk_mlgru;

typedef struct {
    lk_lin dw, pw1, pw2;
    lk_ln ln;
    const int16_t *gelu;
} lk_block;

struct lk_model {
    const char *meta;
    size_t meta_len;

    const int16_t *embed;
    int n_vocab, emb;
    lk_lin conv[3];
    const int16_t *gelu[3];
    lk_ln ln[3];
    lk_mlgru fwd, bwd, dec[2];
    lk_lin enc_out, dur, dec_in, post, head;
    lk_ln enc_norm, dec_ln[2];
    const int32_t *dur_thr;
    int frac_z, post_in_shift;
    const int16_t *post_gelu;

    lk_lin v_embed, v_head;
    lk_ln v_norm, v_final;
    lk_block blk[8];
    const int32_t *v_exp;
    const int16_t *v_sin;
    int64_t turn_k;
};

static inline int64_t lk_rhe(int64_t x, int s)
{
    if (s <= 0)
        return x * ((int64_t)1 << -s);
    int64_t q = x >> s;
    int64_t r = x - q * ((int64_t)1 << s);
    int64_t half = (int64_t)1 << (s - 1);
    if (r > half || (r == half && (q & 1)))
        q++;
    return q;
}

static inline int16_t lk_sat16(int64_t x)
{
    return (int16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x);
}

static inline int16_t lk_sat16_32(int32_t x)
{
    return (int16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x);
}

static inline int32_t lk_rhe32(int32_t x, int s)
{
    int32_t q = x >> s;
    uint32_t r = (uint32_t)x & ((1u << s) - 1), half = 1u << (s - 1);
    return q + (r > half || (r == half && (q & 1)));
}

static inline int32_t lk_sat32(int64_t x)
{
    return (int32_t)(x < INT32_MIN ? INT32_MIN : x > INT32_MAX ? INT32_MAX : x);
}

static inline int64_t lk_fdiv(int64_t n, int64_t d)
{
    int64_t q = n / d;
    if ((n % d) != 0 && n < 0)
        q--;
    return q;
}

static inline int64_t lk_rdiv(int64_t n, int64_t d)
{
    int64_t q = lk_fdiv(n, d);
    int64_t r = n - q * d;
    if (2 * r > d || (2 * r == d && (q & 1)))
        q++;
    return q;
}

static inline int64_t lk_lut(const void *table, int is32, int32_t q)
{
    int32_t u = q + 32768;
    int i = u >> LK_LUT_SHIFT, r = u & ((1 << LK_LUT_SHIFT) - 1);
    int64_t t0, t1;
    if (is32) {
        t0 = ((const int32_t *)table)[i];
        t1 = ((const int32_t *)table)[i + 1];
    } else {
        t0 = ((const int16_t *)table)[i];
        t1 = ((const int16_t *)table)[i + 1];
    }
    return t0 + lk_rhe((t1 - t0) * r, LK_LUT_SHIFT);
}

static inline int16_t lk_lut16(const int16_t *t, int16_t q)
{
    int32_t u = (int32_t)q + 32768;
    int i = u >> LK_LUT_SHIFT, r = u & ((1 << LK_LUT_SHIFT) - 1);
    int32_t t0 = t[i];
    return lk_sat16_32(t0 + lk_rhe32((t[i + 1] - t0) * r, LK_LUT_SHIFT));
}

enum {
    LK_ST_OTHER, LK_ST_ENC, LK_ST_DEC, LK_ST_POST,
    LK_ST_VOC,
    LK_ST_SPEC,
    LK_ST_VDW, LK_ST_VLN, LK_ST_VGELU, LK_ST_VRES,
    LK_ST_ISTFT,
    LK_ST_N
};
#ifdef LK_PROFILE
void lk_prof_stage(int stage);
#define LK_PROF(st) lk_prof_stage(st)
#else
#define LK_PROF(st) ((void)0)
#endif

typedef void (*lk_par_fn)(void *ctx, int lo, int hi);
void lk_par(lk_par_fn fn, void *ctx, int n);

uint64_t lk_isqrt(uint64_t v);
void lk_unpack4_row(const lk_lin *L, int o, int16_t *dst);
void lk_linear(const lk_lin *L, const int16_t *x, int ldx, int rows, int16_t *y, int ldy);
void lk_layernorm(const lk_ln *L, const int16_t *x, int ldx, int rows, int16_t *y, int ldy);
void lk_lut16_rows(const int16_t *table, const int16_t *x, int n, int16_t *y);

int lk_fft_init(void);
void lk_irfft1024(const int32_t *re, const int32_t *im, float *out);

#endif
