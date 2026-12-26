/*
 * The generator: an iSTFT vocoder with a harmonic branch, as a stream in 16-bit integers with int8 weights.
 *
 *   source (24 kHz) -> spectrum `har` (4800 frames/s) -> noise_convs.0 -> noise_res.0 --+
 *   decoder's output (80/s) -> ups.0 (800/s) -------------------------------------------+-> resblocks.0, .1 -> their mean
 *                              har -> noise_convs.1 -> noise_res.1 --+
 *                              that mean -> ups.1 (4800/s) ----------+-> resblocks.2, .3 -> their mean -> conv_post -> iSTFT
 *
 * The published model normalises over the whole utterance. Here the mean and deviation of each channel are known before, from the
 * converter's table by voice and length, so that sound comes out while the rest is still to be made.
 *
 * A step makes 40 ms: 32 frames at 800/s and 192 at 4800/s. A block's output is `lag` frames behind its input. Every signal
 * keeps the number of its first frame, and frames outside the utterance count as the zeros that the convolutions are padded with.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chibi_math.h"
#include "kitten_internal.h"

#define SLOW 32                     /* frames of a step at 800/s, which go through a block together */
#define FAST 192                    /* at 4800/s, */
#define FAST_TILE 96                /* of which these go through together: more fetch the weights less often, but need more cache */
#define PART 32                     /* and these through what isn't a block */
#define HAR 24                      /* values a frame of `har`: 11 magnitudes, 11 phases and two zeros */
#define BANDS 11
#define POINTS 10                   /* signals of a block with statistics */
#define CHANNELS_MAX 64
#define BLOCKS 6
#define HEADROOM 1.2f               /* above what the converter saw */
#define FADE 120                    /* samples at both ends */
#define PI 3.14159265f

enum { NOISE_0, RES_0, RES_1, NOISE_1, RES_2, RES_3 };     /* the order of the statistics in the file */
static const struct { const char *name; uint8_t channels, taps; } s_shapes[BLOCKS] = {
    { "gen.noise_res.0", 64, 7 }, { "gen.resblocks.0", 64, 3 }, { "gen.resblocks.1", 64, 3 },
    { "gen.noise_res.1", 32, 11 }, { "gen.resblocks.2", 32, 3 }, { "gen.resblocks.3", 32, 3 },
};
static const uint8_t s_dilation[6] = { 1, 1, 3, 1, 5, 1 };

/* What a core works on: the same for all blocks and their stages, so that it stays in the L1 cache */
typedef struct { int16_t *u, *delay, *v; } scratch_t;
#define SCRATCH_ROWS (FAST_TILE + 60)           /* of 32 channels: with the longest history. Enough for SLOW of 64. */

/* What is known of a signal, a value a channel */
typedef struct { const float *mean, *deviation, *least, *most; } point_t;       /* least, most: in deviations */

typedef struct {
    int channels, taps, lag, frames;            /* frames: of the utterance at this rate */
    matrix_t conv[6];
    float unit[CHANNELS_MAX], centre[CHANNELS_MAX];     /* input and output: value = centre + unit * integer */
    int shift[6];
    int16_t *shape[6];                          /* kt_shape's or kt_snake's table */
    output_t *out[6];
    int16_t *silence[6];                        /* what 0 is to a convolution, a value a channel */
    int tile;                                   /* frames at once */
    int16_t *history[6], *late[3];              /* the last frames of the convolutions' inputs, and of the block's, until the residual is there */
} block_t;

struct vocoder {
    point_t point[BLOCKS][POINTS], ups[2], spectrum;
    float *stats;                               /* interpolated for the utterance: means, deviations */
    block_t block[BLOCKS];
    scratch_t scratch[CHIBI_WORKERS];
    void *memory[BLOCKS * 28 + 32];
    int allocated;
    /* The utterance */
    int halves, n0, n1, step, samples, made;    /* n0, n1: frames at 800/s and 4800/s */
    float gain;
    uint32_t seed;
    float *f0, *turns;                          /* [halves]: turns of the fundamental, below 1 */
    float *wave;                                /* the source: [KEEP + FAST * 5] */
    int16_t *x, *har, *x0, *y0[3], *u1, *noise1, *x1, *y1[2], *post;
    output_t *ups_out[2], noise_out[2][CHANNELS_MAX], post_out[2 * BANDS];
    matrix_t ups_conv[2], noise_conv[2], post_conv;
    int16_t *sum_table[2], *mean_table[2];      /* kt_merge's */
    float har_scale[2 * BANDS];                 /* integers per 1; the weights of noise_convs contain its inverse */
    float post_unit[2 * BANDS], post_centre[2 * BANDS];
    float overlap[20], *frames;                 /* [FAST, 20] */
};

static float s_cos[20], s_sin[20], s_window[20];
/* 20-point transforms: sample 10 - n has the same cosines and sines as n, but for signs. */
static float s_fold_cos[BANDS][6], s_fold_sin[BANDS][6];

/* ---- Before the first step ---- */

static void *hold(kitten_tts_t *t, size_t size, bool fast, bool *ok)
{
    vocoder_t *v = t->vocoder;
    void *p = t->port.alloc(size + 32, fast);       /* loads run past the end */
    if (!p || v->allocated == sizeof v->memory / sizeof v->memory[0]) {
        t->port.free(p);
        *ok = false;
        return NULL;
    }
    memset(p, 0, size + 32);
    return v->memory[v->allocated++] = p;
}

static inline float smaller(float a, float b) { return a < b ? a : b; }
static inline float larger(float a, float b) { return a > b ? a : b; }
static inline float low(const point_t *p, int c) { return p->mean[c] + p->least[c] * p->deviation[c]; }
static inline float high(const point_t *p, int c) { return p->mean[c] + p->most[c] * p->deviation[c]; }
static inline int32_t rounded(float x) { return (int32_t)floorf(x + .5f); }
static inline int16_t s16(float x) { return (int16_t)nearest(clampf(x, -32768.f, 32767.f)); }

/* The factor and offset of an output that is `scale` * sum + offset */
static output_t output_of(float scale, float offset)
{
    return (output_t){ .factor = (int32_t)clampf(scale * 4294967296.f, -2147483520.f, 2147483520.f),
                       .offset = rounded(clampf(offset, -1e6f, 1e6f)) };
}

/* The largest shift with which `most` << shift stays in 16 bits */
static int shift_for(float most)
{
    int shift = 15;
    while (shift > 0 && most * (float)(1 << shift) > 32767.f) {
        shift--;
    }
    return shift;
}

/* The integers of a signal that goes into a residual chain: wide enough for all in `points` and for what is added to it */
static void range(block_t *b, const point_t *p, int c, const point_t *q, float atleast)
{
    float least = 1e30f, most = -1e30f, added = 0;
    for (const point_t *from = p; from; from = from == q ? NULL : q) {
        for (int i = 0; i < POINTS; i++) {
            if (i % 3 == 2) {                   /* what the second convolution adds */
                added = larger(added, larger(-low(from + i, c), high(from + i, c)));
            } else if (i % 3 == 0) {
                least = smaller(least, low(from + i, c));
                most = larger(most, high(from + i, c));
            }
        }
    }
    b->centre[c] = (least + most) / 2;
    b->unit[c] = larger(atleast, HEADROOM * larger((most - least) / 2, added) / 32767.f);
}

typedef struct { float a[CHANNELS_MAX], b[CHANNELS_MAX], off[CHANNELS_MAX], unit; } stage_t;

/* The fixed-point tables of a block for this style. Each of the six stages is y = a h + b (AdaIN), u = y + sin^2(alpha y) / alpha, and a
 * convolution of u. Integers hold u less `off`, a whole number of periods of the sine: channels may lie far from 0. */
static bool tables(kitten_tts_t *t, int which, const float *style, stage_t *stage)
{
    vocoder_t *v = t->vocoder;
    block_t *b = &v->block[which];
    const char *name = s_shapes[which].name;
    int channels = b->channels;
    for (int i = 0; i < 6; i++) {
        const point_t *p = &v->point[which][i / 2 * 3 + i % 2];
        float gamma[CHANNELS_MAX], beta[CHANNELS_MAX], reach[CHANNELS_MAX], most = 0;
        char full[48];
        snprintf(full, sizeof full, "%s.adain%d.%d", name, i % 2 + 1, i / 2);
        const float *weight = kt_floats(t, full, ".norm.weight"), *bias = kt_floats(t, full, ".norm.bias");
        if (!kt_gamma_beta(t, full, style, gamma, beta, channels)) {
            return false;
        }
        snprintf(full, sizeof full, "%s.alpha%d.%d", name, i % 2 + 1, i / 2);
        const float *alpha = kt_floats(t, full, "");
        for (int c = 0; c < channels; c++) {
            float a = gamma[c] * weight[c] / p->deviation[c];
            float add = gamma[c] * (bias[c] - weight[c] * p->mean[c] / p->deviation[c]) + beta[c];
            float one = a * low(p, c) + add, two = a * high(p, c) + add, least = smaller(one, two), top = larger(one, two);
            float farthest = larger(-least, top), size = fabsf(alpha[c]);
            float snake = smaller(1.f / larger(size, 1e-6f), size * farthest * farthest);
            least -= alpha[c] < 0 ? snake : 0;
            top += alpha[c] > 0 ? snake : 0;
            float turns = (least + top) / 2 * alpha[c] / PI;
            stage[i].a[c] = a;
            stage[i].b[c] = add;
            stage[i].off[c] = size > 1e-3f ? floorf(turns + .5f) * PI / alpha[c] : 0;
            reach[c] = larger(top - stage[i].off[c], stage[i].off[c] - least);
            most = larger(most, reach[c]);
        }
        float unit = stage[i].unit = HEADROOM * most / 32767.f, factor = 0;
        float scaled[CHANNELS_MAX], phase[CHANNELS_MAX];
        for (int c = 0; c < channels; c++) {
            scaled[c] = i % 2 ? 0 : stage[i].a[c] * b->unit[c] / unit;
            phase[c] = unit * alpha[c] * 65536.f / PI;
            factor = larger(factor, larger(fabsf(scaled[c]), fabsf(phase[c])));
        }
        int shift = b->shift[i] = shift_for(factor), rows = i % 2 ? SNAKE_ROWS : SHAPE_ROWS;
        float two = (float)(1 << shift);
        for (int c = 0; c < channels; c++) {
            int16_t *q = b->shape[i] + (c & ~7) * rows + (c & 7);
            if (i % 2 == 0) {
                float middle = (low(p, c) + high(p, c)) / 2;
                q[0] = s16((b->centre[c] - middle) / b->unit[c]);
                q[8] = s16(scaled[c] * two);
                q[16] = s16((stage[i].a[c] * middle + stage[i].b[c] - stage[i].off[c]) / unit + .5f);
                q += 24;
            }
            float turn = s16(phase[c] * two), period = 65536.f * two / larger(fabsf(turn), 1.f);
            bool within = period / 2 >= HEADROOM * reach[c] / unit;     /* never leaves the middle period */
            float half = within ? 0 : rounded(period / 2) * (turn < 0 ? -1.f : 1.f);
            float inverse = fabsf(alpha[c]) > 1e-6f ? two / (8192.f * alpha[c] * unit) : 0, power = 1;
            float peak = fabsf(alpha[c]) * (reach[c] + fabsf(stage[i].off[c]));
            peak = smaller(1.f, peak * peak);
            while (fabsf(inverse) / power > 32767.f && power * 2.f * peak * 8192.f * HEADROOM < 32767.f) {
                power *= 2.f;
            }
            q[0] = (int16_t)turn;
            q[8] = s16(half);
            q[16] = within ? 0 : s16((2.f * half * turn - 65536.f * two) / two);
            q[24] = SNAKE_CUBE;
            q[32] = (int16_t)power;
            q[40] = s16(inverse / power);
            b->silence[i][c] = s16(-stage[i].off[c] / unit);
        }
    }
    for (int i = 0; i < 6; i++) {
        const matrix_t *w = &b->conv[i];
        for (int o = 0; o < channels; o++) {
            const int8_t *row = w->q8 + o * w->stride;
            float moved = 0;                    /* what `off` adds */
            for (int c = 0; c < channels; c++) {
                int sum = 0;
                for (int k = 0; k < b->taps; k++) {
                    sum += row[k * channels + c];
                }
                moved += sum * stage[i].off[c];
            }
            float scale = w->scale[o] * stage[i].unit, offset = w->scale[o] * moved + w->bias[o];
            if (i % 2 == 0) {                   /* straight to the next stage's y */
                float a = stage[i + 1].a[o] / stage[i + 1].unit;
                b->out[i][o] = output_of(scale * a, offset * a + (stage[i + 1].b[o] - stage[i + 1].off[o]) / stage[i + 1].unit);
            } else {
                b->out[i][o] = output_of(scale / b->unit[o], offset / b->unit[o]);
            }
        }
    }
    return true;
}

static bool make_block(kitten_tts_t *t, int which, int frames)
{
    block_t *b = &t->vocoder->block[which];
    bool ok = true;
    size_t row = b->channels * sizeof(int16_t);
    b->frames = frames;
    b->tile = which < NOISE_1 ? SLOW : FAST_TILE;
    for (int i = 0; ok && i < 6; i++) {
        b->shape[i] = hold(t, SHAPE_ROWS * row, true, &ok);
        b->out[i] = hold(t, b->channels * sizeof(output_t), true, &ok);
        b->silence[i] = hold(t, row, true, &ok);
        b->history[i] = hold(t, (b->taps - 1) * s_dilation[i] * row, true, &ok);
        if (i % 2 == 0) {
            b->late[i / 2] = hold(t, (b->taps - 1) / 2 * (s_dilation[i] + 1) * row, true, &ok);
        }
    }
    return ok;
}

static void fill(int16_t *row, const int16_t *with, int rows, int channels)
{
    for (int r = 0; r < rows; r++, row += channels) {
        memcpy(row, with, channels * sizeof *row);
    }
}

/* mean and deviation for this many tokens, between the two nearest lengths of the table */
static void statistics(kitten_tts_t *t, int voice, int tokens)
{
    int count = t->config.points, last = t->config.lengths - 1, at = 0;
    const float *lengths = kt_floats(t, "lengths", ""), *all = kt_floats(t, "stats", "");
    float n = clampf((float)tokens, lengths[0], lengths[last]);
    while (at < last - 1 && n > lengths[at + 1]) {
        at++;
    }
    float part = (n - lengths[at]) / (lengths[at + 1] - lengths[at]);
    const float *a = all + (voice * (last + 1) + at) * 2 * count, *b = a + 2 * count;
    for (int i = 0; i < 2 * count; i++) {
        t->vocoder->stats[i] = a[i] + part * (b[i] - a[i]);
    }
}

/* For kt_merge: y = (a * one + b * two + add) / unit */
static void merge_table(int16_t *table, int c, float one, float two, float add, float unit)
{
    int16_t *q = table + (c & ~7) * 3 + (c & 7);
    q[0] = s16(one / unit * 32768.f);
    q[8] = s16(two / unit * 32768.f);
    q[16] = s16(add / unit + .5f);
}

/* The upsampling `i`, its sum with the harmonic branch, the two blocks and their mean, whose integers get `unit` */
static bool stage_tables(kitten_tts_t *t, int i, const float *style, float in_unit, stage_t *stage, float *unit)
{
    vocoder_t *v = t->vocoder;
    block_t *noise = &v->block[i ? NOISE_1 : NOISE_0], *a = &v->block[i ? RES_2 : RES_0], *b = a + 1;
    const point_t *points = v->point[i ? RES_2 : RES_0], *own = v->point[i ? NOISE_1 : NOISE_0], *ups = &v->ups[i];
    const matrix_t *up = &v->ups_conv[i], *in = &v->noise_conv[i];
    int channels = a->channels;
    for (int c = 0; c < channels; c++) {
        range(noise, own, c, own, 0);
        range(a, points, c, points + POINTS, larger(noise->unit[c], HEADROOM * (high(ups, c) - low(ups, c)) / 2 / 32767.f));
        b->unit[c] = a->unit[c];
        b->centre[c] = a->centre[c];
        float middle = (high(ups, c) + low(ups, c)) / 2;
        for (int p = 0; p < up->outputs / channels; p++) {
            int o = p * channels + c;
            v->ups_out[i][o] = output_of(up->scale[o] * in_unit / a->unit[c], (up->bias[c] - middle) / a->unit[c]);
        }
        v->noise_out[i][c] = output_of(in->scale[c] / noise->unit[c], (in->bias[c] - noise->centre[c]) / noise->unit[c]);
        merge_table(v->sum_table[i], c, a->unit[c], noise->unit[c], middle + noise->centre[c] - a->centre[c], a->unit[c]);
        /* The mean, before its ReLU: around its centre, then with it. */
        *unit = larger(*unit, larger(a->unit[c], fabsf(a->centre[c]) / 32767.f));
    }
    for (int c = 0; c < channels; c++) {
        merge_table(v->mean_table[i], c, a->unit[c] / 2, a->unit[c] / 2, a->centre[c], *unit);
    }
    return tables(t, i ? NOISE_1 : NOISE_0, style, stage) && tables(t, i ? RES_2 : RES_0, style, stage) &&
           tables(t, i ? RES_3 : RES_1, style, stage);
}

chibi_err_t kt_vocoder_open(kitten_tts_t *t)
{
    vocoder_t *v = t->vocoder = t->port.alloc(sizeof *v, false);
    if (!v) {
        return CHIBI_NO_MEMORY;
    }
    memset(v, 0, sizeof *v);
    int count = t->config.points, at = 0;
    v->stats = t->port.alloc(2 * count * sizeof *v->stats, false);
    if (!v->stats) {
        return CHIBI_NO_MEMORY;
    }
    const float *reach = kt_floats(t, "reach", ""), *spectrum = kt_floats(t, "spectrum", "");
    const float *har = kt_floats(t, "har", "");
#define POINT(p, n) do { *(p) = (point_t){ v->stats + at, v->stats + count + at, reach + at, reach + count + at }; at += n; } while (0)
    for (int which = 0; which < BLOCKS; which++) {
        block_t *b = &v->block[which];
        b->channels = s_shapes[which].channels;
        b->taps = s_shapes[which].taps;
        for (int i = 0; i < 6; i++) {
            char full[48];
            snprintf(full, sizeof full, "%s.convs%d.%d", s_shapes[which].name, i % 2 + 1, i / 2);
            b->conv[i] = kt_matrix(t, full, "");
            if (b->conv[i].inputs != b->channels * b->taps || b->conv[i].outputs != b->channels) {
                return CHIBI_BAD_FILE;
            }
        }
        b->lag = (b->taps - 1) / 2 * (1 + 3 + 5 + 3);
        for (int i = 0; i < POINTS; i++) {
            POINT(&v->point[which][i], b->channels);
        }
    }
    POINT(&v->ups[0], 64);
    POINT(&v->ups[1], 32);
    v->ups_conv[0] = kt_matrix(t, "gen.ups.0", "");
    v->ups_conv[1] = kt_matrix(t, "gen.ups.1", "");
    v->noise_conv[0] = kt_matrix(t, "gen.noise_convs.0", "");
    v->noise_conv[1] = kt_matrix(t, "gen.noise_convs.1", "");
    v->post_conv = kt_matrix(t, "gen.conv_post", "");
    if (at != count || v->ups_conv[0].outputs != 640 || v->ups_conv[1].outputs != 192 || v->noise_conv[0].stride != 288 ||
        v->noise_conv[1].stride != 32 || v->post_conv.stride != 224) {
        return CHIBI_BAD_FILE;
    }
    for (int c = 0; c < 2 * BANDS; c++) {
        v->har_scale[c] = 1.f / har[c];
        v->post_centre[c] = (spectrum[c] + spectrum[2 * BANDS + c]) / 2;
        v->post_unit[c] = HEADROOM * (spectrum[2 * BANDS + c] - spectrum[c]) / 2 / 32767.f;
    }
    for (int i = 0; i < 20; i++) {
        s_cos[i] = cosf(2 * PI * i / 20);
        s_sin[i] = sinf(2 * PI * i / 20);
        s_window[i] = .5f - .5f * s_cos[i];
    }
    for (int k = 0; k < BANDS; k++) {
        for (int n = 1; n <= 5; n++) {
            s_fold_cos[k][n] = s_cos[k * n % 20];
            s_fold_sin[k][n] = s_sin[k * n % 20];
        }
    }
    return CHIBI_OK;
}

void kt_vocoder_end(kitten_tts_t *t)
{
    vocoder_t *v = t->vocoder;
    while (v->allocated) {
        t->port.free(v->memory[--v->allocated]);
    }
    v->halves = 0;
}

void kt_vocoder_close(kitten_tts_t *t)
{
    if (t->vocoder) {
        kt_vocoder_end(t);
        t->port.free(t->vocoder->stats);
        t->port.free(t->vocoder);
        t->vocoder = NULL;
    }
}

/* ---- What each signal keeps between two steps. Step j makes: ----
 *   har        up to frame 192 j + 196, kept from 192 j - 232 on
 *   noise_res.0's input    32 j ..., its output and x0  32 j - 36 ..., the slow blocks' output  32 j - 48 ...
 *   ups.1's output and x1  B = 192 j - 290 ..., noise_res.1's input B + 60 ..., the fast blocks' output  B - 12 ...
 *   conv_post and the iSTFT  B - 15 ...
 */
#define HAR_KEEP 428                /* frames of har: 232 + 196 */
#define HAR_FROM(j) (FAST * (j) - 232)
#define FAST_FROM(j) (FAST * (j) - 290)
#define WAVE_KEEP 40                /* samples of the source that the next spectrum needs again */

chibi_err_t kt_vocoder_begin(kitten_tts_t *t, const float *decoded, const float *f0, int halves, const float *style, int tokens,
                          const kitten_options_t *options)
{
    vocoder_t *v = t->vocoder;
    kt_vocoder_end(t);
    statistics(t, options->voice, tokens);
    v->n0 = 10 * halves;
    v->n1 = 60 * halves + 1;
    v->samples = halves * 300;
    v->step = v->made = 0;
    v->gain = options->gain * kt_floats(t, "gains", "")[options->voice] * 32767.f;
    v->seed = options->seed;
    memset(v->overlap, 0, sizeof v->overlap);
    bool ok = true;
    for (int i = 0; ok && i < BLOCKS; i++) {
        ok = make_block(t, i, i < NOISE_1 ? v->n0 : v->n1);
    }
    v->x = hold(t, (halves + 2) * 128 * sizeof(int16_t), false, &ok);       /* a frame of zeros before and after */
    v->f0 = hold(t, halves * sizeof(float), false, &ok);
    v->turns = hold(t, halves * sizeof(float), false, &ok);
    v->har = hold(t, HAR_KEEP * HAR * sizeof(int16_t), true, &ok);
    v->wave = hold(t, (WAVE_KEEP + FAST * 5) * sizeof(float), true, &ok);
    for (int i = 0; i < CHIBI_WORKERS; i++) {
        v->scratch[i].u = hold(t, SCRATCH_ROWS * 32 * sizeof(int16_t), true, &ok);
        v->scratch[i].delay = hold(t, SCRATCH_ROWS * 32 * sizeof(int16_t), true, &ok);
        v->scratch[i].v = hold(t, FAST_TILE * 32 * sizeof(int16_t), true, &ok);
    }
    v->x0 = hold(t, SLOW * 64 * sizeof(int16_t), true, &ok);
    for (int i = 0; i < 3; i++) {
        v->y0[i] = hold(t, SLOW * 64 * sizeof(int16_t), true, &ok);
    }
    v->u1 = hold(t, (SLOW + 1) * 64 * sizeof(int16_t), true, &ok);
    v->noise1 = hold(t, FAST * 32 * sizeof(int16_t), true, &ok);
    v->x1 = hold(t, FAST * 32 * sizeof(int16_t), true, &ok);
    v->y1[0] = hold(t, FAST * 32 * sizeof(int16_t), true, &ok);
    v->y1[1] = hold(t, FAST * 32 * sizeof(int16_t), true, &ok);
    v->post = hold(t, (FAST + 6) * 32 * sizeof(int16_t), true, &ok);
    v->frames = hold(t, FAST * 20 * sizeof(float), false, &ok);
    stage_t *stage = hold(t, 6 * sizeof *stage, false, &ok);     /* only now, but too much for the stack */
    for (int i = 0; i < 2; i++) {
        v->ups_out[i] = hold(t, v->ups_conv[i].outputs * sizeof(output_t), true, &ok);
        v->sum_table[i] = hold(t, 3 * 64 * sizeof(int16_t), true, &ok);
        v->mean_table[i] = hold(t, 3 * 64 * sizeof(int16_t), true, &ok);
    }
    if (!ok) {
        kt_vocoder_end(t);
        return CHIBI_NO_MEMORY;
    }
    v->halves = halves;
    memcpy(v->f0, f0, halves * sizeof *f0);
    float turns = 0, most = 1e-6f;
    for (int i = 0; i < halves; i++) {
        turns += f0[i] * (300.f / KITTEN_RATE);
        turns -= floorf(turns);
        v->turns[i] = turns;
    }
    for (int i = 0; i < halves * 128; i++) {
        most = larger(most, larger(decoded[i], -.1f * decoded[i]));
    }
    for (int i = 0; i < halves * 128; i++) {
        float x = decoded[i] > 0 ? decoded[i] : .1f * decoded[i];
        v->x[128 + i] = (int16_t)nearest(x * (32767.f / most));
    }
    float mean_unit = t->config.ups1, post_unit = t->config.post;
    if (!stage_tables(t, 0, style, most / 32767.f, stage, &mean_unit) ||
        !stage_tables(t, 1, style, mean_unit, stage, &post_unit)) {
        kt_vocoder_end(t);
        return CHIBI_NO_MEMORY;
    }
    for (int c = 0; c < 2 * BANDS; c++) {
        v->post_out[c] = output_of(v->post_conv.scale[c] * post_unit / v->post_unit[c],
                                   (v->post_conv.bias[c] - v->post_centre[c]) / v->post_unit[c]);
    }
    for (int which = 0; which < BLOCKS; which++) {
        block_t *b = &v->block[which];
        for (int i = 0; i < 6; i++) {
            fill(b->history[i], b->silence[i], (b->taps - 1) * s_dilation[i], b->channels);
        }
    }
    return CHIBI_OK;
}

/* ---- The blocks ---- */

/* b->tile frames from number `first` on, x aligned; y gets those from first - lag on, and may be x. */
static void run_block(const block_t *b, const scratch_t *work, const int16_t *x, int first, int16_t *y)
{
    int channels = b->channels, vecs = channels / 8, rows = b->tile, tile = rows * channels;
    for (int i = 0; i < 6; i++) {
        int half = (b->taps - 1) / 2, history = 2 * half * s_dilation[i] * channels;
        int late = half * (s_dilation[i & ~1] + 1) * channels;
        int16_t *u = work->u + history;
        memcpy(work->u, b->history[i], history * sizeof *u);
        if (i % 2 == 0) {
            memcpy(work->delay, b->late[i / 2], late * sizeof *u);
            memcpy(work->delay + late, x, tile * sizeof *u);
            memcpy(b->late[i / 2], work->delay + tile, late * sizeof *u);
            kt_shape(x, u, b->shape[i], vecs, rows, b->shift[i]);
        } else {
            kt_snake(work->v, u, b->shape[i], vecs, rows, b->shift[i]);
        }
        int before = first < 0 ? (-first < rows ? -first : rows) : 0, inside = b->frames - first;
        inside = inside < 0 ? 0 : inside > rows ? rows : inside;
        fill(u, b->silence[i], before, channels);
        fill(u + inside * channels, b->silence[i], rows - inside, channels);
        memcpy(b->history[i], work->u + tile, history * sizeof *u);
        kt_conv(work->u, b->conv[i].q8, b->out[i], work->v, s_dilation[i], channels, b->taps, rows);
        first -= half * s_dilation[i];
        if (i % 2) {
            kt_add(work->delay, work->v, y, rows * vecs);
            x = y;
        }
    }
}

/* ---- The source and its spectrum ---- */

/* N(0, 1) from an index, as in tools/kitten_float.py */
static float normal(uint32_t seed, uint32_t i)
{
    uint32_t x = i + seed * 0x9E3779B9u;
    float sin, cos;
    x = (x ^ x >> 16) * 0x85EBCA6Bu;
    x = (x ^ x >> 13) * 0xC2B2AE35u;
    x ^= x >> 16;
    fast_sincos((x & 0xffff) * (2 * PI / 65536.f), &sin, &cos);
    return sqrtf(-2.f * fast_log(((x >> 16) + .5f) * (1.f / 65536.f))) * cos;
}

static void source(const kitten_tts_t *t, int from, int n, float *out)
{
    const vocoder_t *v = t->vocoder;
    const float *w = kt_floats(t, "gen.m_source.l_linear", ".weight"), bias = kt_floats(t, "gen.m_source.l_linear", ".bias")[0];
    float loud = 0;
    for (int h = 0; h < 9; h++) {
        loud += w[h] * w[h];
    }
    loud = sqrtf(loud);
    for (int i = from; i < from + n; i++) {
        float f0 = v->f0[i / 300], tone = 0;
        bool voiced = f0 > 10.f;
        if (voiced) {
            /* The phase is known in the middle of each half frame, and a line between. */
            int k = (i + 150) / 300 - 1;
            float turns = k < 0 ? v->turns[0] : v->turns[k], sin, cos, one = 0;
            if (k >= 0 && k + 1 < v->halves) {
                turns += ((i - 150 - k * 300) + .5f) * v->f0[k + 1] * (1.f / KITTEN_RATE);
            }
            fast_sincos(turns * (2 * PI), &sin, &cos);
            for (int h = 0; h < 9; h++) {       /* sin((h + 1) x) from the two before */
                tone += w[h] * sin;
                float next = 2.f * cos * sin - one;
                one = sin;
                sin = next;
            }
        }
        float x = .1f * tone + loud * (voiced ? .003f : .1f / 3) * normal(v->seed, i) + bias;
        out[i - from] = 1.f - 2.f / (1.f + fast_exp(2.f * x));
    }
}

static inline float arctangent(float y, float x)
{
    float ay = fabsf(y), ax = fabsf(x), top = larger(ax, ay);
    if (top == 0) {
        return 0;
    }
    float a = smaller(ax, ay) / top, s = a * a;
    float r = a * (.99997726f + s * (-.33262347f + s * (.19354346f + s * (-.11643287f + s * (.05265332f - s * .0117212f)))));
    r = ay > ax ? PI / 2 - r : r;
    r = x < 0 ? PI - r : r;
    return y < 0 ? -r : r;
}

/* The new frames of har in step j */
static void spectrum(const kitten_tts_t *t, int j)
{
    vocoder_t *v = t->vocoder;
    int last = FAST * j + 196, first = j ? last - FAST : 0;
    /* The wave from sample base on: a frame p needs 5 p - 10 ... 5 p + 9. */
    int base = 5 * first - 10, end = 5 * last + 5, have = j ? base + 15 : 0;
    float *wave = v->wave;
    int inside = v->samples - have, count = end - have;
    inside = inside < 0 ? 0 : inside < count ? inside : count;
    source(t, have, inside, wave + have - base);
    for (int at = have + inside; at < end; at++) {          /* mirrored at the end */
        int k = 2 * (v->samples - 1) - at;
        wave[at - base] = at < v->samples + 10 && k >= base ? wave[k - base] : 0;
    }
    if (j == 0) {
        for (int i = 1; i <= 10; i++) {
            wave[10 - i] = wave[10 + i];
        }
    }
    for (int p = first; p < last; p++) {
        int16_t *to = v->har + (p - HAR_FROM(j)) * HAR;
        if (p >= v->n1) {
            memset(to, 0, HAR * sizeof *to);
            continue;
        }
        const float *x = wave + 5 * p - 10 - base;
        float even[10], odd[10];                /* of samples n and 20 - n: the window is 0 at 0 */
        for (int n = 1; n < 10; n++) {
            even[n] = (x[n] + x[20 - n]) * s_window[n];
            odd[n] = (x[n] - x[20 - n]) * s_window[n];
        }
        float cosines[2][6], sines[2][6];       /* for even bands, for odd ones */
        for (int n = 1; n <= 5; n++) {
            float e = n < 5 ? even[10 - n] : 0, o = n < 5 ? odd[10 - n] : 0;
            cosines[0][n] = even[n] + e;
            cosines[1][n] = even[n] - e;
            sines[0][n] = odd[n] - o;
            sines[1][n] = odd[n] + o;
        }
        for (int k = 0; k < BANDS; k++) {
            float real = k & 1 ? -x[10] : x[10], imaginary = 0;
            const float *e = cosines[k & 1], *o = sines[k & 1];
            for (int n = 1; n <= 5; n++) {
                real += e[n] * s_fold_cos[k][n];
                imaginary -= o[n] * s_fold_sin[k][n];
            }
            to[k] = s16(sqrtf(real * real + imaginary * imaginary) * v->har_scale[k]);
            /* Exactly 0 in the first and the last band: rounded, it would make the phase jump between -pi and pi. */
            to[BANDS + k] = s16(arctangent(k % (BANDS - 1) ? imaginary : 0, real) * v->har_scale[BANDS + k]);
        }
        to[22] = to[23] = 0;
    }
    memmove(wave, wave + 5 * last - 10 - base, 15 * sizeof *wave);
}

/* ---- A step, in jobs for both cores ---- */

/* noise_res.1 takes about as long as all that happens at 800/s. */
static void first_job(void *arg, int worker, int i)
{
    kitten_tts_t *t = arg;
    vocoder_t *v = t->vocoder;
    const scratch_t *work = &v->scratch[worker];
    int j = v->step;
    if (i == 0) {
        int first = FAST_FROM(j) + v->block[NOISE_1].lag;
        for (int k = 0; k < FAST; k += FAST_TILE) {
            int16_t *x = v->noise1 + k * 32;
            for (int r = 0; r < FAST_TILE; r++) {
                kt_rows(v->har + (first + k + r - HAR_FROM(j)) * HAR, v->noise_conv[1].q8, v->noise_out[1], x + r * 32, 32, 32);
            }
            run_block(&v->block[NOISE_1], work, x, first + k, x);
        }
        return;
    }
    spectrum(t, j);
    for (int r = 0; r < SLOW; r++) {
        kt_rows(v->har + (6 * (SLOW * j + r) - 3 - HAR_FROM(j)) * HAR, v->noise_conv[0].q8, v->noise_out[0],
                    v->x0 + r * 64, 64, 288);
    }
    run_block(&v->block[NOISE_0], work, v->x0, SLOW * j, v->y0[2]);
    int first = SLOW * j - v->block[NOISE_0].lag;
    /* ups.0. Frames 10 apart have the same weights, 16 KB: a few outputs of all of them at a time, before the cache forgets. */
    for (int phase = 0; phase < 10; phase++) {
        for (int o = 0; o < 64; o += 16) {
            for (int r = (phase - first - 5 + 1000 * 10) % 10; r < SLOW; r += 10) {
                int at = first + r + 5, frame = at < 0 ? -1 : at / 10;
                int16_t *to = v->x0 + r * 64 + o;
                if (frame < 0 || frame > v->halves) {
                    memset(to, 0, 16 * sizeof *to);
                } else {
                    kt_rows(v->x + frame * 128, v->ups_conv[0].q8 + (phase * 64 + o) * 256, v->ups_out[0] + phase * 64 + o, to, 16, 256);
                }
            }
        }
    }
    kt_merge(v->x0, v->y0[2], v->sum_table[0], v->x0, 8, SLOW, 32767);
    run_block(&v->block[RES_0], work, v->x0, first, v->y0[0]);
    run_block(&v->block[RES_1], work, v->x0, first, v->y0[1]);
}

/* ups.1 and the sum */
static void upsample_job(void *arg, int worker, int i)
{
    vocoder_t *v = ((kitten_tts_t *)arg)->vocoder;
    (void)worker;
    int first = FAST_FROM(v->step) + i * PART;
    int16_t *to = v->x1 + i * PART * 32;
    for (int r = 0; r < PART; r++) {
        int frame = first + r, at = (frame == 0 ? 1 : frame - 1) + 3;       /* the published padding: frame 1 comes first, again */
        if (frame < 0 || frame >= v->n1) {
            memset(to + r * 32, 0, 32 * sizeof *to);
        } else {
            int from = at / 6 - (SLOW * v->step - 49) - 1;                  /* u1 starts at frame 32 j - 49 */
            kt_rows(v->u1 + from * 64, v->ups_conv[1].q8 + at % 6 * 32 * 128, v->ups_out[1] + at % 6 * 32, to + r * 32, 32, 128);
        }
    }
    kt_merge(to, v->noise1 + i * PART * 32, v->sum_table[1], to, 4, PART, 32767);
}

static void fast_job(void *arg, int worker, int i)
{
    vocoder_t *v = ((kitten_tts_t *)arg)->vocoder;
    for (int k = 0; k < FAST; k += FAST_TILE) {
        run_block(&v->block[RES_2 + i], &v->scratch[worker], v->x1 + k * 32, FAST_FROM(v->step) + k, v->y1[i] + k * 32);
    }
}

/* conv_post and the windowed inverse transform of each frame */
static void inverse_job(void *arg, int worker, int i)
{
    vocoder_t *v = ((kitten_tts_t *)arg)->vocoder;
    (void)worker;
    int first = FAST_FROM(v->step) - v->block[RES_2].lag - 3;
    for (int r = i * PART; r < (i + 1) * PART; r++) {
        float *x = v->frames + r * 20, real[BANDS], imaginary[BANDS];
        if (first + r < 0 || first + r >= v->n1) {
            memset(x, 0, 20 * sizeof *x);
            continue;
        }
        int16_t y[32] __attribute__((aligned(16)));
        kt_rows(v->post + r * 32, v->post_conv.q8, v->post_out, y, 2 * BANDS, 224);
        for (int k = 0; k < BANDS; k++) {
            float size = fast_exp(v->post_centre[k] + v->post_unit[k] * y[k]), phase, unused;
            fast_sincos(v->post_centre[BANDS + k] + v->post_unit[BANDS + k] * y[BANDS + k], &phase, &unused);
            fast_sincos(phase, &imaginary[k], &real[k]);
            float twice = k % 10 ? 2 * size : size;
            real[k] *= twice;
            imaginary[k] *= twice;
        }
        x[0] = 0;                               /* the window */
        for (int n = 1; n <= 5; n++) {
            /* Of even and of odd bands: they give samples n, 10 - n, 10 + n and 20 - n. */
            float cosines[2] = { real[0] + real[10] * (n & 1 ? -1 : 1), 0 }, sines[2] = { 0, 0 };
            for (int k = 1; k < 10; k++) {
                cosines[k & 1] += real[k] * s_fold_cos[k][n];
                sines[k & 1] += imaginary[k] * s_fold_sin[k][n];
            }
            const float scale = 1.f / 20 / 1.5f;            /* 1.5: the sum of the squared windows */
            float w = s_window[n] * scale, w10 = s_window[10 - n] * scale;
            x[n] = (cosines[0] + cosines[1] - sines[0] - sines[1]) * w;
            x[20 - n] = (cosines[0] + cosines[1] + sines[0] + sines[1]) * w;
            x[10 - n] = (cosines[0] - cosines[1] + sines[0] - sines[1]) * w10;
            x[10 + n] = (cosines[0] - cosines[1] - sines[0] + sines[1]) * w10;
        }
        float middle = real[0] + real[10];
        for (int k = 1; k < 10; k++) {
            middle += k & 1 ? -real[k] : real[k];
        }
        x[10] = middle * (1.f / 20 / 1.5f);
    }
}

/* Frames outside the utterance are 0 to what follows. */
static void silence(int16_t *x, int first, int rows, int channels, int frames)
{
    for (int r = 0; r < rows; r++) {
        if (first + r < 0 || first + r >= frames) {
            memset(x + r * channels, 0, channels * sizeof *x);
        }
    }
}

int kt_vocoder_step(kitten_tts_t *t, int16_t *pcm)
{
    vocoder_t *v = t->vocoder;
    void (*parallel)(void (*)(void *, int, int), void *, int) = t->port.parallel;
    int count = 0;
    while (v->halves && !count && v->made < v->samples) {
        if (kt_cancelled(t)) {
            return CHIBI_CANCELLED;
        }
        int j = v->step;
        if (j) {
            memmove(v->har, v->har + FAST * HAR, (HAR_KEEP - FAST) * HAR * sizeof *v->har);
        }
        parallel(first_job, t, 2);
        memmove(v->u1, v->u1 + SLOW * 64, 64 * sizeof *v->u1);
        kt_merge(v->y0[0], v->y0[1], v->mean_table[0], v->u1 + 64, 8, SLOW, 3277);
        silence(v->u1 + 64, SLOW * j - 48, SLOW, 64, v->n0);
        parallel(upsample_job, t, FAST / PART);
        parallel(fast_job, t, 2);
        memmove(v->post, v->post + FAST * 32, 6 * 32 * sizeof *v->post);
        kt_merge(v->y1[0], v->y1[1], v->mean_table[1], v->post + 6 * 32, 4, FAST, 328);
        silence(v->post + 6 * 32, FAST_FROM(j) - 12, FAST, 32, v->n1);
        parallel(inverse_job, t, FAST / PART);
        /* Overlap-add: frame p ends samples 5 p - 10 ... 5 p - 6. */
        for (int r = 0; r < FAST; r++) {
            int at = 5 * (FAST_FROM(j) - 15 + r) - 10;
            for (int i = 0; i < 20; i++) {
                v->overlap[i] += v->frames[r * 20 + i];
            }
            for (int i = 0; i < 5; i++) {
                if (at + i >= 0 && at + i < v->samples) {
                    /* At both ends a window is missing. */
                    int missing = at + i < 5 ? 15 + at + i : at + i >= v->samples - 5 ? at + i - (v->samples - 5) : 0;
                    float edge = 1.5f / (1.5f - s_window[missing] * s_window[missing]);
                    int end = at + i < v->samples - 1 - at - i ? at + i : v->samples - 1 - at - i;
                    float fade = end < FADE ? end * (1.f / FADE) : 1;
                    pcm[count++] = s16(v->overlap[i] * edge * fade * v->gain);
                }
            }
            memmove(v->overlap, v->overlap + 5, 15 * sizeof *v->overlap);
            memset(v->overlap + 15, 0, 5 * sizeof *v->overlap);
        }
        v->made += count;
        v->step++;
    }
    return count;
}
