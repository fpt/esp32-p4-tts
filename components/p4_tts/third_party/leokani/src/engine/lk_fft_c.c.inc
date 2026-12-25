/* Leokani engine. MIT, Milliwatt Labs. */
#include <math.h>

#include "../lk_internal.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float tw_re[LK_NFFT / 2], tw_im[LK_NFFT / 2];
static int rev[LK_NFFT], ready;

int lk_fft_init(void)
{
    if (ready)
        return 0;
    for (int k = 0; k < LK_NFFT / 2; k++) {
        tw_re[k] = (float)cos(-2.0 * M_PI * k / LK_NFFT);
        tw_im[k] = (float)sin(-2.0 * M_PI * k / LK_NFFT);
    }
    for (int i = 0; i < LK_NFFT; i++) {
        int r = 0;
        for (int b = 0; b < 10; b++)
            r |= ((i >> b) & 1) << (9 - b);
        rev[i] = r;
    }
    ready = 1;
    return 0;
}

void lk_irfft1024(const int32_t *re, const int32_t *im, float *out)
{
    static float xr[LK_NFFT], xi[LK_NFFT];
    const float sc = 1.0f / 65536.0f;

    for (int k = 0; k < LK_NFFT; k++) {
        int kk = k <= LK_NFFT / 2 ? k : LK_NFFT - k;
        float a = re[kk] * sc, b = (kk == 0 || kk == LK_NFFT / 2) ? 0.0f : im[kk] * sc;
        if (k > LK_NFFT / 2)
            b = -b;
        xr[rev[k]] = a;
        xi[rev[k]] = -b;
    }
    for (int len = 2; len <= LK_NFFT; len <<= 1) {
        int half = len >> 1, step = LK_NFFT / len;
        for (int i = 0; i < LK_NFFT; i += len)
            for (int j = 0; j < half; j++) {
                float wr = tw_re[j * step], wi = tw_im[j * step];
                int p = i + j, q = p + half;
                float tr = xr[q] * wr - xi[q] * wi, ti = xr[q] * wi + xi[q] * wr;
                xr[q] = xr[p] - tr;
                xi[q] = xi[p] - ti;
                xr[p] += tr;
                xi[p] += ti;
            }
    }
    for (int n = 0; n < LK_NFFT; n++)
        out[n] = xr[n] * (1.0f / LK_NFFT);
}
