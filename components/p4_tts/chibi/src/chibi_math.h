/* Float functions as chibi-runtime computes them (crates/core/src/fastmath.rs, crates/tts/src/fastmath.rs, Apache-2.0):
 * polynomials, accurate to a few ulp. */
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

static inline float bits_float(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static inline float clampf(float x, float low, float high)
{
    return x < low ? low : x > high ? high : x;
}

/* To the nearest integer, ties to even */
static inline int32_t nearest(float x)
{
#if defined(__riscv)
    int32_t i;
    __asm__("fcvt.w.s %0, %1, rne" : "=r"(i) : "f"(x));
    return i;
#else
    return (int32_t)lrintf(x);
#endif
}

static inline float fast_exp(float x)
{
    x = clampf(x, -87.f, 88.f);
    int32_t i = nearest(x * 1.44269504f);
    float n = (float)i;
    float r = x - n * 0.69314575f - n * 1.4286068e-6f;
    float p = 1.f + r * (1.f + r * (0.5f + r * (0.16666667f + r * (0.04166642f + r * (0.00833345f + r * 0.0013917f)))));
    return p * bits_float((uint32_t)(i + 127) << 23);
}

/* 32767 * 2^(k / 256 - 1) */
extern const int16_t chibi_exp2_table[256];

/* 32767 e^x for x <= 0, within 0.14% or 1 */
static inline int32_t exp_q15(float x)
{
    int32_t i = nearest(x * 369.329930f) + 256;     /* 256 / ln 2 */
    if (i == 256) {
        return 32767;
    }
    return i < -14 * 256 ? 0 : chibi_exp2_table[i & 255] >> -(i >> 8);
}

static inline float fast_erf(float x)
{
    float a = fabsf(x);
    float t = 1.f / (1.f + 0.3275911f * a);
    float y = 1.f - t * (0.2548296f + t * (-0.28449674f + t * (1.4214137f + t * (-1.4531521f + t * 1.0614054f)))) *
              fast_exp(-a * a);
    return x < 0 ? -y : y;
}

static inline void fast_sincos(float x, float *sin, float *cos)
{
    int32_t quadrant = nearest(x * 0.636619772f);
    float q = (float)quadrant;
    float r = x - q * 1.5703125f - q * 4.837513e-4f - q * 7.54979e-8f;
    float r2 = r * r;
    float s = r + r * r2 * (-1.6666655e-1f + r2 * (8.332161e-3f + r2 * -1.9515296e-4f));
    float c = 1.f - 0.5f * r2 + r2 * r2 * (4.1666646e-2f + r2 * (-1.3887316e-3f + r2 * 2.4433157e-5f));
    float a = quadrant & 1 ? c : s, b = quadrant & 1 ? s : c;
    *sin = quadrant & 2 ? -a : a;
    *cos = (quadrant + 1) & 2 ? -b : b;
}

/* x > 0 and finite */
static inline float fast_log(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, sizeof bits);
    int e = (int)((bits >> 23) & 0xff) - 126;
    float m = bits_float((bits & 0x007fffff) | 0x3f000000);
    if (m < 0.707106781f) {
        e--;
        m = m + m - 1.f;
    } else {
        m -= 1.f;
    }
    static const float c[] = { -1.151461e-1f, 1.1676999e-1f, -1.2420141e-1f, 1.4249323e-1f, -1.6668058e-1f,
                               2.0000714e-1f, -2.4999994e-1f, 3.333333e-1f };
    float z = m * m, y = 7.0376836e-2f;
    for (int i = 0; i < 8; i++) {
        y = y * m + c[i];
    }
    y = y * m * z - 2.1219444e-4f * e - 0.5f * z;
    return m + y + 0.6933594f * e;
}
