/* Leokani engine. MIT, Milliwatt Labs. */
#include <stdlib.h>

#include "../lk_internal.h"

int32_t lk_p4_dot_s16s8(const int16_t *x, const int8_t *w, int n);

static int use_pie;

int64_t lk_dot_s16s8(const int16_t *x, const int8_t *w, int n)
{
    if (!use_pie || (((uintptr_t)x | (uintptr_t)w) & 15))
        return lk_dot_s16s8_c(x, w, n);
    int64_t acc = 0;
    int i = 0;
    for (; i + 16 <= n; ) {
        int len = (n - i) & ~15;
        if (len > 256)
            len = 256;
        acc += lk_p4_dot_s16s8(x + i, w + i, len);
        i += len;
    }
    if (i < n)
        acc += lk_dot_s16s8_c(x + i, w + i, n - i);
    return acc;
}

int lk_dot_p4_selftest(void)
{
    static const int lens[] = {16, 32, 192, 256, 384, 512, 768, 960, 1280, 1920};
    int16_t *x = aligned_alloc(16, 1920 * sizeof(int16_t));
    int8_t *w = aligned_alloc(16, 1920);
    if (!x || !w) {
        free(x);
        free(w);
        return -1;
    }
    uint32_t seed = 0x1eca7a1u;
    int bad = 0;
    for (int round = 0; round < 24; round++) {
        for (int i = 0; i < 1920; i++) {
            seed = seed * 1664525u + 1013904223u;
            int mode = round % 3;
            x[i] = mode == 0 ? (int16_t)(seed >> 16) : mode == 1 ? (int16_t)((seed >> 31) ? 32767 : -32768)
                                                                  : (int16_t)((int32_t)(seed >> 20) - 2048);
            w[i] = mode == 1 ? (int8_t)((seed >> 30) & 1 ? 127 : -128) : (int8_t)(seed >> 8);
        }
        for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            use_pie = 1;
            int64_t a = lk_dot_s16s8(x, w, lens[k]);
            use_pie = 0;
            int64_t b = lk_dot_s16s8_c(x, w, lens[k]);
            bad += a != b;
        }
    }
    free(x);
    free(w);
    use_pie = bad == 0;
    return bad;
}
