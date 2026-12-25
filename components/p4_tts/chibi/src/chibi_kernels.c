#include "chibi_kernels.h"

#include <math.h>
#include <string.h>

#include "chibi_math.h"

const int16_t chibi_exp2_table[256] = {
    16384, 16428, 16472, 16517, 16562, 16607, 16652, 16697, 16742, 16788, 16833, 16879, 16925, 16970, 17016,
    17063, 17109, 17155, 17202, 17248, 17295, 17342, 17389, 17436, 17483, 17531, 17578, 17626, 17674, 17722,
    17770, 17818, 17866, 17915, 17963, 18012, 18061, 18110, 18159, 18208, 18258, 18307, 18357, 18406, 18456,
    18506, 18557, 18607, 18657, 18708, 18759, 18810, 18861, 18912, 18963, 19014, 19066, 19118, 19169, 19221,
    19274, 19326, 19378, 19431, 19483, 19536, 19589, 19642, 19696, 19749, 19802, 19856, 19910, 19964, 20018,
    20072, 20127, 20181, 20236, 20291, 20346, 20401, 20456, 20512, 20568, 20623, 20679, 20735, 20791, 20848,
    20904, 20961, 21018, 21075, 21132, 21189, 21247, 21304, 21362, 21420, 21478, 21536, 21595, 21653, 21712,
    21771, 21830, 21889, 21948, 22008, 22068, 22127, 22187, 22248, 22308, 22368, 22429, 22490, 22551, 22612,
    22673, 22735, 22796, 22858, 22920, 22982, 23045, 23107, 23170, 23233, 23296, 23359, 23422, 23486, 23549,
    23613, 23677, 23741, 23806, 23870, 23935, 24000, 24065, 24130, 24196, 24261, 24327, 24393, 24459, 24525,
    24592, 24659, 24725, 24792, 24860, 24927, 24995, 25062, 25130, 25198, 25267, 25335, 25404, 25473, 25542,
    25611, 25681, 25750, 25820, 25890, 25960, 26031, 26101, 26172, 26243, 26314, 26385, 26457, 26529, 26601,
    26673, 26745, 26818, 26890, 26963, 27036, 27110, 27183, 27257, 27331, 27405, 27479, 27554, 27628, 27703,
    27778, 27854, 27929, 28005, 28081, 28157, 28233, 28310, 28387, 28464, 28541, 28618, 28696, 28774, 28852,
    28930, 29008, 29087, 29166, 29245, 29324, 29404, 29483, 29563, 29643, 29724, 29804, 29885, 29966, 30047,
    30129, 30211, 30293, 30375, 30457, 30540, 30622, 30705, 30789, 30872, 30956, 31040, 31124, 31208, 31293,
    31378, 31463, 31548, 31634, 31719, 31805, 31892, 31978, 32065, 32152, 32239, 32326, 32414, 32502, 32590,
    32678,
};

#if CHIBI_P4                    /* chibi_kernels_p4.S */
int32_t chibi_p4_dot_s16s8(const int16_t *x, const int8_t *w, int n);
int32_t chibi_p4_dot_s16s16_256(const int16_t *a, const int16_t *b, int n);
void chibi_p4_dot_rows_48(const int16_t *a, const int16_t *b, int count, int32_t *out);
void chibi_p4_dot_rows_64(const int16_t *a, const int16_t *b, int count, int32_t *out);
static bool s_simd = true;
#endif

void kernels_set_simd(bool on)
{
#if CHIBI_P4
    s_simd = on;
#else
    (void)on;
#endif
}

int32_t dot_s16s8(const int16_t *x, const int8_t *w, int n)
{
#if CHIBI_P4
    if (s_simd) {
        return chibi_p4_dot_s16s8(x, w, n);
    }
#endif
    int32_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += (int32_t)x[i] * w[i];
    }
    return sum;
}

int32_t dot_s16s16_256(const int16_t *a, const int16_t *b, int n)
{
#if CHIBI_P4
    if (s_simd) {
        return chibi_p4_dot_s16s16_256(a, b, n);
    }
#endif
    int64_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += (int32_t)a[i] * b[i];
    }
    return (int32_t)(sum >> 8);
}

void dot_rows_s16(const int16_t *a, const int16_t *b, int n, int count, int32_t *out)
{
#if CHIBI_P4
    if (s_simd && (n == 48 || n == 64) && count > 0) {
        (n == 48 ? chibi_p4_dot_rows_48 : chibi_p4_dot_rows_64)(a, b, count, out);
        return;
    }
#endif
    for (int r = 0; r < count; r++) {
        const int16_t *line = b + r * n;
        int32_t sum = 0;
        for (int i = 0; i < n; i++) {
            sum += (int32_t)a[i] * line[i];
        }
        out[r] = sum;
    }
}

int kernels_selftest(const chibi_port_t *port)
{
    enum { N = 1920, ROWS = N / 64 };
    int16_t *a = port->alloc(N * sizeof *a, false), *b = port->alloc((N + 16) * sizeof *b, false);
    int8_t *w = port->alloc(N, false);
    int32_t *sums = port->alloc(2 * ROWS * sizeof *sums, false);
    int bad = a && b && w && sums ? 0 : -1;
    uint32_t seed = 1;
    for (int round = 0; bad >= 0 && round < 30; round++) {
        /* Every third round only the largest values, which find an overflow */
        bool extreme = round % 3 == 0;
        for (int i = 0; i < N; i++) {
            seed = seed * 1664525u + 1013904223u;
            bool minus = seed >> 31;
            a[i] = extreme ? (minus ? -KERNEL_QK_MAX : KERNEL_QK_MAX) : (int)(seed >> 8 & 0x1fff) - 4095;
            b[i] = extreme ? (seed >> 30 & 1 ? KERNEL_QK_MAX : -KERNEL_QK_MAX) : (int)(seed >> 17 & 0x1fff) - 4095;
            a[i] = a[i] > KERNEL_QK_MAX ? KERNEL_QK_MAX : a[i];
            b[i] = b[i] > KERNEL_QK_MAX ? KERNEL_QK_MAX : b[i];
            w[i] = extreme ? (seed >> 29 & 1 ? 127 : -127) : (int8_t)(seed >> 9);
        }
        for (int n = 16; n <= N; n += round % 2 ? 16 : 80) {
            kernels_set_simd(true);
            int32_t narrow = dot_s16s8(a, w, n);
            int32_t wide = dot_s16s16_256(a, b, n);
            kernels_set_simd(false);
            bad += narrow != dot_s16s8(a, w, n);
            bad += wide != dot_s16s16_256(a, b, n);
        }
        for (int count = 1; count <= 2 * ROWS; count++) {
            int width = count % 2 ? 48 : 64, rows = (count + 1) / 2;
            kernels_set_simd(true);
            dot_rows_s16(a, b, width, rows, sums);
            kernels_set_simd(false);
            dot_rows_s16(a, b, width, rows, sums + ROWS);
            bad += memcmp(sums, sums + ROWS, rows * sizeof *sums) != 0;
        }
    }
    kernels_set_simd(true);
    port->free(a);
    port->free(b);
    port->free(w);
    port->free(sums);
    return bad;
}

float quantize_s16(const float *x, int16_t *q, int n, int top)
{
    float most = 0;
    for (int i = 0; i < n; i++) {
        float a = fabsf(x[i]);
        most = a > most ? a : most;
    }
    if (most == 0) {
        memset(q, 0, n * sizeof *q);
        return 0;
    }
    float scale = top / most;
    for (int i = 0; i < n; i++) {
        q[i] = (int16_t)nearest(x[i] * scale);
    }
    return most / top;
}

void matrix_apply(const matrix_t *w, const float *x, int rows, float *y, int16_t *scratch, float *scales)
{
    if (w->f32) {
        for (int r = 0; r < rows; r++) {
            for (int o = 0; o < w->outputs; o++) {
                const float *line = w->f32 + o * w->inputs, *in = x + r * w->inputs;
                float sum = w->bias ? w->bias[o] : 0;
                for (int i = 0; i < w->inputs; i++) {
                    sum += line[i] * in[i];
                }
                y[r * w->outputs + o] = sum;
            }
        }
        return;
    }
    for (int r = 0; r < rows; r++) {
        int16_t *q = scratch + r * w->stride;
        scales[r] = quantize_s16(x + r * w->inputs, q, w->inputs, KERNEL_X_MAX);
        memset(q + w->inputs, 0, (w->stride - w->inputs) * sizeof *q);
    }
    /* A weight row at a time over all the inputs: the weights are read from PSRAM once a call. */
    for (int o = 0; o < w->outputs; o++) {
        const int8_t *line = w->q8 + o * w->stride;
        float scale = w->scale[o], bias = w->bias ? w->bias[o] : 0;
        for (int r = 0; r < rows; r++) {
            y[r * w->outputs + o] = dot_s16s8(scratch + r * w->stride, line, w->stride) * (scale * scales[r]) + bias;
        }
    }
}
