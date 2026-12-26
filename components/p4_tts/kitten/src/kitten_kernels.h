/* The integer loops of the engine, in C and for the P4's SIMD (kitten_kernels_p4.S). Both give the same integers.
 * All arrays are 16-byte aligned; loads run up to 32 bytes past their end. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "chibi_tts.h"

typedef struct { int32_t factor, offset; } output_t;    /* y = (sum * factor >> 32) + offset, saturated */

/* ---- BERT ---- */

/* A polynomial on [0, cap], each value 8 times. c[0] is the highest power. */
typedef struct { int16_t cap[8], half[8], k[8], c[9][8], gain[8]; } curve_t;
typedef struct { int32_t sum; uint32_t low; int32_t high; } sums_t;

/* One output for `tokens` rows of x, one after another; `step`: values from one y to the next. inputs: 384 or 1024. */
void kt_dense(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int tokens, int step, int inputs);
/* The products of q with n keys of 64 values, >> shift. Returns the largest. */
int kt_scores(const int16_t *q, const int16_t *k, int n, int16_t *out, int shift);
/* w = exp(s - top) in 1/32768, 8 * vecs values. Returns their sum. */
int kt_exp(const int16_t *s, int16_t *w, int vecs, const curve_t *c, int top, int shift);
/* 64 sums over the tokens of w * v[row], v's rows 16 * pairs long, times factor / 2^40 */
void kt_mix(const int16_t *w, const int16_t *v, int pairs, int16_t *y, int factor);
/* s = x * factor / 32768 + d (8 times factor); the sums of s and of its squares */
void kt_sum(const int16_t *x, const int16_t *d, int16_t *s, int vecs, const int16_t *factor, sums_t *sums);
/* y = ((s - mean) * scale >> shift) * t[0..7] >> shift2) + t[8..15]; mean_scale: 8 times mean, 8 times scale */
void kt_norm(const int16_t *s, int16_t *y, const int16_t *t, int vecs, const int16_t *mean_scale, int shift, int shift2);
void kt_gelu(int16_t *x, int vecs, const curve_t *c, int shift);

/* ---- The vocoder ---- */

/* `outputs` sums over `inputs` values, a multiple of 32 or of 16 */
void kt_rows(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int outputs, int inputs);
/* A dilated convolution of 32 channels with 3 or 11 taps, or 64 with 3 or 7: w[out][tap][in] */
void kt_conv(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int dilation, int channels, int taps,
                 int frames);
#define SNAKE_ROWS 6
#define SNAKE_CUBE (-773)
#define SHAPE_ROWS 9
/* u = y + sin^2(alpha y) / alpha. t: SNAKE_ROWS vectors for 8 channels, then for the next 8: phase factor, half a period, its
 * error, the polynomial's cube, 2^n, 1 / alpha / 2^n */
void kt_snake(const int16_t *y, int16_t *u, const int16_t *t, int vecs, int frames, int shift);
/* The same of y = (x + t[0]) * t[1] + t[2], with SHAPE_ROWS vectors */
void kt_shape(const int16_t *x, int16_t *u, const int16_t *t, int vecs, int frames, int shift);
void kt_add(const int16_t *a, const int16_t *b, int16_t *y, int vecs);
/* y = a * t[0] + b * t[1] + t[2], times slope / 32768 where that is larger: a leaky ReLU. 32767: none */
void kt_merge(const int16_t *a, const int16_t *b, const int16_t *t, int16_t *y, int vecs, int frames, int slope);

/* The P4's SIMD is on from the start; off is for comparisons. */
void kitten_set_simd(bool on);
/* Compares both on random values. Returns a bit a kernel that differs, or -1 without memory. */
int kitten_selftest(const chibi_port_t *port);
