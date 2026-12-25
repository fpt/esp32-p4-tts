/* The integer products everything else is built on, in C and for the P4's SIMD. Both give the same integers. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "chibi_tts.h"

/* Inputs are scaled to this at most, so that a sum of 2000 products with int8 weights fits in 32 bits. */
#define KERNEL_X_MAX 8191
/* Queries, keys and values; sums of 64 products of two fit in 32 bits. */
#define KERNEL_QK_MAX 4095

/* sum of x[i] * w[i]; both 16-byte aligned, n a multiple of 16 */
int32_t dot_s16s8(const int16_t *x, const int8_t *w, int n);
/* Both 16-byte aligned, n a multiple of 16; the sum has to fit in 40 bits. Returns
 * it divided by 256, rounded down: the P4 converts 64-bit integers to float in software. */
int32_t dot_s16s16_256(const int16_t *a, const int16_t *b, int n);
/* out[r] = a . b[r] for `count` rows of n values, sums that fit in 32 bits; aligned, n a multiple of 16, with SIMD for
 * 48 and 64. May read 32 bytes past the last row. */
void dot_rows_s16(const int16_t *a, const int16_t *b, int n, int count, int32_t *out);

/* The P4's SIMD is on from the start; off is for comparisons. */
void kernels_set_simd(bool on);
/* Compares both on random and extreme values. Returns how many differ, or -1 without memory. */
int kernels_selftest(const chibi_port_t *port);

/* x scaled so that its largest value becomes `top`, rounded. Returns the scale that undoes it. */
float quantize_s16(const float *x, int16_t *q, int n, int top);

/* A matrix [outputs, inputs] of the file with its bias */
typedef struct {
    const float *f32;           /* or NULL: */
    const int8_t *q8;
    const float *scale;         /* a value an output */
    const float *bias;          /* or NULL */
    int outputs, inputs, stride;
} matrix_t;

/* y[rows, outputs] = x[rows, inputs] . wT + bias. `scratch` holds rows * stride int16 values, 16-byte aligned; `scales`
 * rows floats. */
void matrix_apply(const matrix_t *w, const float *x, int rows, float *y, int16_t *scratch, float *scales);
