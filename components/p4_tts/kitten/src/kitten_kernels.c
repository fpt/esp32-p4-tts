#include "kitten_kernels.h"

#include <string.h>

/* sin^2(pi p / 2) = v (c0 + c1 v + c2 v^2 + c3 v^3) for v = p^2, within 1.5e-4, in 1/8192. c3 = -773 is in the caller's table. */
#define EIGHT(x) x, x, x, x, x, x, x, x
static const int16_t s_poly[24] __attribute__((aligned(16))) = { EIGHT(20212), EIGHT(-16599), EIGHT(5351) };

/* ---- What the SIMD does, in C ---- */

static inline int16_t sat(int s) { return s > 32767 ? 32767 : s < -32768 ? -32768 : s; }
static inline int16_t mul(int a, int b, int shift) { return sat((a * b) >> shift); }
static inline int mulh(int a, int b) { return (int)(((int64_t)a * b) >> 32); }
static inline int16_t output(uint32_t sum, const output_t *o) { return sat(mulh((int32_t)sum, o->factor) + o->offset); }

static uint32_t dot(const int16_t *x, const int8_t *w, int n)
{
    uint32_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += (uint32_t)(w[i] * x[i]);
    }
    return sum;
}

static void dense_c(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int tokens, int step, int inputs)
{
    for (int t = 0; t < tokens; t++) {
        y[t * step] = output(dot(x + t * inputs, w, inputs), out);
    }
}

static int scores_c(const int16_t *q, const int16_t *k, int n, int16_t *out, int shift)
{
    int top = -32768;
    for (int u = 0; u < n; u++, k += 64) {
        uint32_t sum = 0;
        for (int i = 0; i < 64; i++) {
            sum += (uint32_t)(q[i] * k[i]);
        }
        out[u] = sat((int32_t)sum >> shift);
        top = out[u] > top ? out[u] : top;
    }
    return top;
}

static int polynomial(int t, const curve_t *c, int first)
{
    int r = c->c[first][0];
    for (int j = first + 1; j < 9; j++) {
        r = sat(mul(r, t, 15) + c->c[j][0]);
    }
    return r;
}

static int argument(int x, const curve_t *c, int shift)
{
    x = x < c->cap[0] ? x : c->cap[0];
    return mul(sat(x - c->half[0]), c->k[0], shift);
}

static int exp_c(const int16_t *s, int16_t *w, int vecs, const curve_t *c, int top, int shift)
{
    int total = 0;
    for (int i = 0; i < vecs * 8; i++) {
        int r = polynomial(argument(sat(top - s[i]), c, shift), c, 4);
        for (int j = 0; j < 3; j++) {
            r = mul(r, r, 15);
        }
        w[i] = r;
        total += r;
    }
    return total;
}

static void mix_c(const int16_t *w, const int16_t *v, int pairs, int16_t *y, int factor)
{
    for (int j = 0; j < 64; j++, v += pairs * 16) {
        int64_t sum = 0;
        for (int i = 0; i < pairs * 16; i++) {
            sum += w[i] * v[i];
        }
        y[j] = sat(mulh((int32_t)(sum >> 8), factor));
    }
}

static void sum_c(const int16_t *x, const int16_t *d, int16_t *s, int vecs, const int16_t *factor, sums_t *sums)
{
    int64_t squares = 0;
    sums->sum = 0;
    for (int i = 0; i < vecs * 8; i++) {
        s[i] = sat(mul(x[i], factor[i & 7], 15) + d[i]);
        sums->sum += s[i];
        squares += s[i] * s[i];
    }
    sums->low = (uint32_t)squares;
    sums->high = (int32_t)(squares >> 32);
}

static void norm_c(const int16_t *s, int16_t *y, const int16_t *t, int vecs, const int16_t *mean_scale, int shift, int shift2)
{
    for (int i = 0; i < vecs * 8; i++) {
        const int16_t *q = t + (i & ~7) * 2 + (i & 7);
        int z = mul(sat(s[i] - mean_scale[i & 7]), mean_scale[8 + (i & 7)], shift);
        y[i] = sat(mul(z, q[0], shift2) + q[8]);
    }
}

static void gelu_c(int16_t *x, int vecs, const curve_t *c, int shift)
{
    for (int i = 0; i < vecs * 8; i++) {
        int minus = sat(-x[i]), r = polynomial(argument(minus > x[i] ? minus : x[i], c, shift), c, 0);
        x[i] = sat((x[i] > 0 ? x[i] : 0) - mul(r, c->gain[0], 15));
    }
}

static void rows_c(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int outputs, int inputs)
{
    for (int o = 0; o < outputs; o++) {
        y[o] = output(dot(x, w + o * inputs, inputs), out + o);
    }
}

static void conv_c(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int dilation, int channels, int taps)
{
    for (int o = 0; o < channels; o++) {
        uint32_t sum = 0;
        for (int k = 0; k < taps; k++, w += channels) {
            sum += dot(x + k * dilation * channels, w, channels);
        }
        y[o] = output(sum, out + o);
    }
}

/* q: a channel's values, 8 apart, from the phase factor on */
static int16_t snake(int y, const int16_t *q, int shift)
{
    /* Less n whole periods, as the products saturate. */
    int n = mul(sat(y + q[8]), q[0], shift + 16), half = mul(n, q[8], 0);
    int p = sat(mul(sat(sat(y - half) - half), q[0], shift) + mul(n, q[16], 0)), v = mul(p, p, 16), r = mul(v, q[24], 14);
    r = sat(r + s_poly[16]);
    r = sat(mul(r, v, 14) + s_poly[8]);
    r = sat(mul(r, v, 14) + s_poly[0]);
    return sat(y + mul(mul(mul(r, v, 14), q[32], 0), q[40], shift));
}

static void snake_c(const int16_t *y, int16_t *u, const int16_t *t, int vecs, int frames, int shift, bool affine)
{
    int rows = affine ? SHAPE_ROWS : SNAKE_ROWS;
    for (; frames--; y += vecs * 8, u += vecs * 8) {
        for (int c = 0; c < vecs * 8; c++) {
            const int16_t *q = t + (c & ~7) * rows + (c & 7);
            u[c] = affine ? snake(sat(mul(sat(y[c] + q[0]), q[8], shift) + q[16]), q + 24, shift) : snake(y[c], q, shift);
        }
    }
}

static void merge_c(const int16_t *a, const int16_t *b, const int16_t *t, int16_t *y, int vecs, int frames, int slope)
{
    for (; frames--; a += vecs * 8, b += vecs * 8, y += vecs * 8) {
        for (int c = 0; c < vecs * 8; c++) {
            const int16_t *q = t + (c & ~7) * 3 + (c & 7);
            int v = sat(sat(mul(a[c], q[0], 15) + mul(b[c], q[8], 15)) + q[16]), low = mul(v, slope, 15);
            y[c] = v > low ? v : low;
        }
    }
}

/* ---- The same on the P4 ---- */

#if CHIBI_P4
typedef void dense_t(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int tokens, int step_bytes);
dense_t kitten_p4_dense_384, kitten_p4_dense_1024;
int kitten_p4_scores(const int16_t *q, const int16_t *k, int n, int16_t *out, int shift);
int kitten_p4_exp(const int16_t *s, int16_t *w, int vecs, const curve_t *c, const int16_t *top, int shift);     /* 8 tops */
void kitten_p4_mix(const int16_t *w, const int16_t *v, int pairs, int16_t *y, int factor);
void kitten_p4_sum(const int16_t *x, const int16_t *d, int16_t *s, int vecs, const int16_t *factor, sums_t *sums);
void kitten_p4_norm(const int16_t *s, int16_t *y, const int16_t *t, int vecs, const int16_t *mean_scale, int shift, int shift2);
void kitten_p4_gelu(int16_t *x, int vecs, const curve_t *c, int shift);
void kitten_p4_rows(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int outputs, int sixteens);
/* step: bytes from a tap's last vector to the next tap's first */
typedef void conv_t(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int step);
conv_t kitten_p4_conv_32_3, kitten_p4_conv_32_11, kitten_p4_conv_64_3, kitten_p4_conv_64_7;
void kitten_p4_snake(const int16_t *y, int16_t *u, const int16_t *t, int vecs, int frames, int shift, const int16_t *poly);
void kitten_p4_shape(const int16_t *x, int16_t *u, const int16_t *t, int vecs, int frames, int shift, const int16_t *poly);
void kitten_p4_add(const int16_t *a, const int16_t *b, int16_t *y, int vecs);
void kitten_p4_merge(const int16_t *a, const int16_t *b, const int16_t *t, int16_t *y, int vecs, int frames, const int16_t *slope);
static bool s_simd = true;
#define ON_P4(call) do { if (s_simd) { call; return; } } while (0)
#define ON_P4_GIVES(call) do { if (s_simd) { return call; } } while (0)

static inline void eight(int16_t *v, int value)
{
    for (int i = 0; i < 8; i++) {
        v[i] = value;
    }
}
#else
#define ON_P4(call) do { } while (0)
#define ON_P4_GIVES(call) do { } while (0)
#endif

void kitten_set_simd(bool on)
{
#if CHIBI_P4
    s_simd = on;
#else
    (void)on;
#endif
}

void kt_dense(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int tokens, int step, int inputs)
{
    ON_P4((inputs == 384 ? kitten_p4_dense_384 : kitten_p4_dense_1024)(x, w, out, y, tokens, 2 * step));
    dense_c(x, w, out, y, tokens, step, inputs);
}

int kt_scores(const int16_t *q, const int16_t *k, int n, int16_t *out, int shift)
{
    ON_P4_GIVES(kitten_p4_scores(q, k, n, out, shift));
    return scores_c(q, k, n, out, shift);
}

int kt_exp(const int16_t *s, int16_t *w, int vecs, const curve_t *c, int top, int shift)
{
#if CHIBI_P4
    if (s_simd) {
        int16_t tops[8] __attribute__((aligned(16)));
        eight(tops, top);
        return kitten_p4_exp(s, w, vecs, c, tops, shift);
    }
#endif
    return exp_c(s, w, vecs, c, top, shift);
}

void kt_mix(const int16_t *w, const int16_t *v, int pairs, int16_t *y, int factor)
{
    ON_P4(kitten_p4_mix(w, v, pairs, y, factor));
    mix_c(w, v, pairs, y, factor);
}

void kt_sum(const int16_t *x, const int16_t *d, int16_t *s, int vecs, const int16_t *factor, sums_t *sums)
{
    ON_P4(kitten_p4_sum(x, d, s, vecs, factor, sums));
    sum_c(x, d, s, vecs, factor, sums);
}

void kt_norm(const int16_t *s, int16_t *y, const int16_t *t, int vecs, const int16_t *mean_scale, int shift, int shift2)
{
    ON_P4(kitten_p4_norm(s, y, t, vecs, mean_scale, shift, shift2));
    norm_c(s, y, t, vecs, mean_scale, shift, shift2);
}

void kt_gelu(int16_t *x, int vecs, const curve_t *c, int shift)
{
    ON_P4(kitten_p4_gelu(x, vecs, c, shift));
    gelu_c(x, vecs, c, shift);
}

void kt_rows(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int outputs, int inputs)
{
    ON_P4(kitten_p4_rows(x, w, out, y, outputs, inputs / 16));
    rows_c(x, w, out, y, outputs, inputs);
}

void kt_conv(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int dilation, int channels, int taps,
                 int frames)
{
#if CHIBI_P4
    if (s_simd) {
        conv_t *conv = channels == 32 ? (taps == 3 ? kitten_p4_conv_32_3 : kitten_p4_conv_32_11)
                                      : (taps == 3 ? kitten_p4_conv_64_3 : kitten_p4_conv_64_7);
        for (int t = 0; t < frames; t++) {
            conv(x + t * channels, w, out, y + t * channels, 2 * dilation * channels - (2 * channels - 16));
        }
        return;
    }
#endif
    for (int t = 0; t < frames; t++) {
        conv_c(x + t * channels, w, out, y + t * channels, dilation, channels, taps);
    }
}

void kt_snake(const int16_t *y, int16_t *u, const int16_t *t, int vecs, int frames, int shift)
{
    ON_P4(kitten_p4_snake(y, u, t, vecs, frames, shift, s_poly));
    snake_c(y, u, t, vecs, frames, shift, false);
}

void kt_shape(const int16_t *x, int16_t *u, const int16_t *t, int vecs, int frames, int shift)
{
    ON_P4(kitten_p4_shape(x, u, t, vecs, frames, shift, s_poly));
    snake_c(x, u, t, vecs, frames, shift, true);
}

void kt_add(const int16_t *a, const int16_t *b, int16_t *y, int vecs)
{
    ON_P4(kitten_p4_add(a, b, y, vecs));
    for (int i = 0; i < vecs * 8; i++) {
        y[i] = sat(a[i] + b[i]);
    }
}

void kt_merge(const int16_t *a, const int16_t *b, const int16_t *t, int16_t *y, int vecs, int frames, int slope)
{
#if CHIBI_P4
    if (s_simd) {
        int16_t slopes[8] __attribute__((aligned(16)));
        eight(slopes, slope);
        kitten_p4_merge(a, b, t, y, vecs, frames, slopes);
        return;
    }
#endif
    merge_c(a, b, t, y, vecs, frames, slope);
}

/* ---- The comparison ---- */

typedef struct { int16_t *x, *t, *y; int8_t *w; output_t *out; curve_t *curve; int round; } trial_t;

/* Calls a kernel on random values; what it returns belongs to the result. y holds 1024 values. */
static int trial(const trial_t *a, int kernel)
{
    static const int8_t shapes[4][2] = { { 32, 3 }, { 32, 11 }, { 64, 3 }, { 64, 7 } };
    int small = a->round % 5;
    sums_t *sums = (sums_t *)(a->y + 512);
    switch (kernel) {
    case 0: kt_dense(a->x, a->w, a->out, a->y, 4, 5, 384); break;
    case 1: kt_dense(a->x, a->w, a->out, a->y, 4, 1, 1024); break;
    case 2: return kt_scores(a->x, a->x + 64, 21, a->y, 9 + small);
    case 3: return kt_exp(a->x, a->y, 6, a->curve, 32767 >> small, 11 + small);
    case 4: kt_mix(a->x, a->x + 64, 1 + small, a->y, 1 << (20 + small)); break;
    case 5: kt_sum(a->x, a->x + 384, a->y, 48, a->t, sums); break;
    case 6: kt_norm(a->x, a->y, a->t, 48, a->t + 800, 10 + small, 9 + small); break;
    case 7: memcpy(a->y, a->x, 2048); kt_gelu(a->y, 128, a->curve, 11 + small); break;
    case 8: kt_rows(a->x, a->w, a->out, a->y, 9, 128 + 32 * small); break;
    case 9: case 10: case 11: case 12:
        kt_conv(a->x, a->w, a->out, a->y, 1 + 2 * (small % 3), shapes[kernel - 9][0], shapes[kernel - 9][1], 2); break;
    case 13: kt_snake(a->x, a->y, a->t, 8, 2, 6 + 2 * small); break;
    case 14: kt_shape(a->x, a->y, a->t, 8, 2, 6 + 2 * small); break;
    case 15: kt_add(a->x, a->x + 512, a->y, 8); break;
    default: kt_merge(a->x, a->x + 512, a->t, a->y, 8, 2, a->round % 2 ? 32767 : 3277); break;
    }
    return 0;
}

int kitten_selftest(const chibi_port_t *port)
{
    enum { X = 4096, T = 1024, Y = 1024, W = 32768 };
    trial_t a = { .x = port->alloc((X + 32) * 2, false), .t = port->alloc(T * 2, false), .y = port->alloc(2 * Y * 2, false),
                  .w = port->alloc(W, false), .out = port->alloc(64 * sizeof(output_t), false),
                  .curve = port->alloc(sizeof(curve_t), false) };
    int bad = a.x && a.t && a.y && a.w && a.out && a.curve ? 0 : -1;
    uint32_t seed = 1;
#define RANDOM (seed = seed * 1664525u + 1013904223u, (int32_t)seed >> 16)
    for (a.round = 0; bad >= 0 && a.round < 40; a.round++) {
        int quiet = a.round % 4;            /* the loudest find the saturations */
        for (int i = 0; i < X + 32; i++) {
            a.x[i] = RANDOM >> quiet;
        }
        for (int i = 0; i < T; i++) {
            a.t[i] = RANDOM;
        }
        for (int i = 0; i < W; i++) {
            a.w[i] = (int8_t)RANDOM;
        }
        for (int i = 0; i < 64; i++) {
            a.out[i].factor = RANDOM * (1 << (a.round % 15));
            a.out[i].offset = RANDOM >> 2;
        }
        int16_t *curve = (int16_t *)a.curve;
        for (int i = 0; i < (int)(sizeof(curve_t) / 2); i++) {
            curve[i] = i % 8 ? curve[i - 1] : i < 24 ? RANDOM & 0x7fff : RANDOM;
        }
        for (int kernel = 0; kernel < 17; kernel++) {
            int16_t *mine = a.y;
            memset(mine, 0, 2 * Y * 2);
            kitten_set_simd(true);
            int one = trial(&a, kernel);
            a.y = mine + Y;
            kitten_set_simd(false);
            int two = trial(&a, kernel);
            a.y = mine;
            bad |= (one != two || memcmp(mine, mine + Y, Y * 2) != 0) << kernel;
        }
    }
    kitten_set_simd(true);
    port->free(a.x);
    port->free(a.t);
    port->free(a.y);
    port->free(a.w);
    port->free(a.out);
    port->free(a.curve);
    return bad;
}
