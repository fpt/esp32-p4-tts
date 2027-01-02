/* The text encoder, the predictors and the decoder: float32 signals, int8 weights (chibi's matrix_apply()). 40 frames a second,
 * 80 after an upsampling. Signals are [frames, channels]. Every normalisation is over the utterance, as published. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chibi_math.h"
#include "kitten_internal.h"

#define ROWS 8                      /* that go through a matrix together */
#define CONV_ROWS 32                /* through a convolution: their inputs overlap */
#define LSTM_ROWS 16
#define STYLE 128
#define HIDDEN 192
#define NAME 48                     /* bytes of a tensor name at most */

/* ---- The file ---- */

const void *kt_data(const kitten_tts_t *t, const char *name, int *rows, int *columns)
{
    for (uint32_t i = 0; i < t->head->tensors; i++) {
        const file_tensor_t *f = t->tensors + i;
        if (strncmp(f->name, name, sizeof f->name) == 0) {
            if (rows) {
                *rows = f->rows;
                *columns = f->columns;
            }
            return t->file + f->offset;
        }
    }
    return NULL;
}

static const char *join(char *room, const char *a, const char *b, const char *c)
{
    snprintf(room, NAME, "%s%s%s", a, b, c);
    return room;
}

const float *kt_floats(const kitten_tts_t *t, const char *prefix, const char *name)
{
    char full[NAME];
    return kt_data(t, join(full, prefix, name, ""), NULL, NULL);
}

matrix_t kt_matrix(const kitten_tts_t *t, const char *prefix, const char *name)
{
    char full[NAME];
    matrix_t m = { 0 };
    m.q8 = kt_data(t, join(full, prefix, name, ".weight"), &m.outputs, &m.inputs);
    if (m.q8) {
        m.stride = (m.inputs + 15) & ~15;
        m.scale = (const float *)(m.q8 + m.outputs * m.stride);
        m.bias = kt_data(t, join(full, prefix, name, ".bias"), NULL, NULL);
    }
    return m;
}

int64_t kt_now(const kitten_tts_t *t)
{
    return t->port.now_us ? t->port.now_us() : 0;
}

bool kt_cancelled(const kitten_tts_t *t)
{
    return t->port.cancelled && t->port.cancelled();
}

/* ---- Matrices ---- */

typedef struct {
    const matrix_t *w;
    const float *x;
    float *y;
    int rows;
    int16_t *ints[CHIBI_WORKERS];
} apply_t;

static void apply_job(void *arg, int worker, int i)
{
    const apply_t *a = arg;
    int first = i * ROWS, rows = a->rows - first < ROWS ? a->rows - first : ROWS;
    float scales[ROWS];
    matrix_apply(a->w, a->x + first * a->w->inputs, rows, a->y + first * a->w->outputs, a->ints[worker], scales);
}

bool kt_apply(const kitten_tts_t *t, const matrix_t *w, const float *x, int rows, float *y)
{
    apply_t a = { .w = w, .x = x, .y = y, .rows = rows };
    bool ok = w->outputs != 0;
    for (int i = 0; i < CHIBI_WORKERS; i++) {
        a.ints[i] = t->port.alloc(ROWS * w->stride * sizeof(int16_t), true);
        ok = ok && a.ints[i];
    }
    if (ok) {
        t->port.parallel(apply_job, &a, (rows + ROWS - 1) / ROWS);
    }
    for (int i = 0; i < CHIBI_WORKERS; i++) {
        t->port.free(a.ints[i]);
    }
    return ok;
}

/* A convolution: the whole signal in integers of one scale, so that a frame's inputs lie one after another. */
typedef struct {
    const matrix_t *w;
    const float *x;
    float *y, scale, most[CHIBI_WORKERS];
    int rows, channels, stride;     /* stride: the channels, padded to 16 */
    int16_t *q;                     /* [taps / 2 + rows + taps / 2, stride] */
    int16_t *frames;                /* q's first of the signal */
} conv_t;

static void most_job(void *arg, int worker, int i)
{
    conv_t *c = arg;
    int last = (i + 1) * CONV_ROWS < c->rows ? (i + 1) * CONV_ROWS : c->rows;
    float most = c->most[worker];
    for (const float *x = c->x + i * CONV_ROWS * c->channels, *end = c->x + last * c->channels; x < end; x++) {
        float a = fabsf(*x);
        most = a > most ? a : most;
    }
    c->most[worker] = most;
}

static void quantize_job(void *arg, int worker, int i)
{
    const conv_t *c = arg;
    (void)worker;
    for (int r = i * CONV_ROWS; r < (i + 1) * CONV_ROWS && r < c->rows; r++) {
        for (int j = 0; j < c->channels; j++) {
            c->frames[r * c->stride + j] = (int16_t)nearest(c->x[r * c->channels + j] * c->scale);
        }
    }
}

static void conv_job(void *arg, int worker, int i)
{
    const conv_t *c = arg;
    const matrix_t *w = c->w;
    int first = i * CONV_ROWS, last = first + CONV_ROWS < c->rows ? first + CONV_ROWS : c->rows;
    (void)worker;
    for (int o = 0; o < w->outputs; o++) {      /* a row of the weights for all these frames */
        const int8_t *line = w->q8 + o * w->stride;
        float scale = w->scale[o] / c->scale, bias = w->bias[o];
        for (int r = first; r < last; r++) {
            c->y[r * w->outputs + o] = dot_s16s8(c->q + r * c->stride, line, w->stride) * scale + bias;
        }
    }
}

static bool convolve(const kitten_tts_t *t, const matrix_t *w, const float *x, int rows, int channels, float *y)
{
    conv_t c = { .w = w, .x = x, .y = y, .rows = rows, .channels = channels, .stride = (channels + 15) & ~15 };
    int taps = w->inputs / c.stride, jobs = (rows + CONV_ROWS - 1) / CONV_ROWS;
    size_t size = (rows + taps - 1) * c.stride * sizeof(int16_t) + 32;     /* loads run past the end */
    c.q = t->port.alloc(size, true);
    if (!c.q) {
        return false;
    }
    memset(c.q, 0, size);
    c.frames = c.q + taps / 2 * c.stride;
    t->port.parallel(most_job, &c, jobs);
    float most = c.most[0] > c.most[1] ? c.most[0] : c.most[1];
    c.scale = most > 0 ? KERNEL_X_MAX / most : 1;
    t->port.parallel(quantize_job, &c, jobs);
    t->port.parallel(conv_job, &c, jobs);
    t->port.free(c.q);
    return true;
}

bool kt_gamma_beta(const kitten_tts_t *t, const char *prefix, const float *style, float *gamma, float *beta, int n)
{
    float h[2 * 194];
    matrix_t fc = kt_matrix(t, prefix, ".fc");
    if (fc.outputs != 2 * n || !kt_apply(t, &fc, style, 1, h)) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        gamma[i] = 1.f + h[i];
        beta[i] = h[n + i];
    }
    return true;
}

static void leaky(float *x, int n)
{
    for (int i = 0; i < n; i++) {
        x[i] = x[i] > 0 ? x[i] : .2f * x[i];
    }
}

/* Over the channels of each row; gamma and beta may be NULL */
static void layer_norm(float *x, int rows, int channels, const float *gamma, const float *beta)
{
    for (int r = 0; r < rows; r++, x += channels) {
        float mean = 0, square = 0;
        for (int j = 0; j < channels; j++) {
            mean += x[j];
        }
        mean /= channels;
        for (int j = 0; j < channels; j++) {
            x[j] -= mean;
            square += x[j] * x[j];
        }
        float s = 1.f / sqrtf(square / channels + 1e-5f);
        for (int j = 0; j < channels; j++) {
            x[j] = x[j] * s * gamma[j] + beta[j];
        }
    }
}

/* ---- LSTM ---- */

#define CELLS 96

typedef struct {
    const float *x;
    float *y;                       /* [rows, 2, CELLS]: forwards, backwards */
    int rows;
    matrix_t in[2], again[2];
    const float *bias[2][2];
    int16_t *ints[2];
    float *given[2];                /* [LSTM_ROWS, 4, CELLS] */
} lstm_t;

static inline float sigmoid(float x)
{
    return 1.f / (1.f + fast_exp(-x));
}

static inline float hyperbolic(float x)
{
    return 1.f - 2.f / (1.f + fast_exp(2.f * x));
}

static void lstm_job(void *arg, int worker, int back)
{
    const lstm_t *l = arg;
    (void)worker;                   /* a direction has its own scratch */
    float h[CELLS] = { 0 }, c[CELLS] = { 0 }, g[4 * CELLS], scales[LSTM_ROWS];
    for (int done = 0; done < l->rows; done += LSTM_ROWS) {
        int count = l->rows - done < LSTM_ROWS ? l->rows - done : LSTM_ROWS, first = back ? l->rows - done - count : done;
        matrix_apply(&l->in[back], l->x + first * l->in[back].inputs, count, l->given[back], l->ints[back], scales);
        for (int i = 0; i < count; i++) {
            int r = back ? count - 1 - i : i;
            const float *given = l->given[back] + r * 4 * CELLS;
            matrix_apply(&l->again[back], h, 1, g, l->ints[back], scales);
            for (int j = 0; j < 4 * CELLS; j++) {
                g[j] += given[j] + l->bias[back][0][j] + l->bias[back][1][j];
            }
            for (int j = 0; j < CELLS; j++) {
                c[j] = sigmoid(g[CELLS + j]) * c[j] + sigmoid(g[j]) * hyperbolic(g[2 * CELLS + j]);
                h[j] = sigmoid(g[3 * CELLS + j]) * hyperbolic(c[j]);
            }
            memcpy(l->y + ((first + r) * 2 + back) * CELLS, h, sizeof h);
        }
    }
}

static matrix_t lstm_matrix(const kitten_tts_t *t, const char *prefix, const char *name)
{
    char full[NAME];
    matrix_t m = { 0 };
    m.q8 = kt_data(t, join(full, prefix, name, ""), &m.outputs, &m.inputs);
    m.stride = (m.inputs + 15) & ~15;
    m.scale = (const float *)(m.q8 + m.outputs * m.stride);
    return m;
}

static bool lstm(const kitten_tts_t *t, const char *prefix, const float *x, int rows, float *y)
{
    lstm_t l = { .x = x, .y = y, .rows = rows };
    bool ok = true;
    for (int back = 0; back < 2; back++) {
        l.in[back] = lstm_matrix(t, prefix, back ? ".w_ih_reverse" : ".w_ih");
        l.again[back] = lstm_matrix(t, prefix, back ? ".w_hh_reverse" : ".w_hh");
        l.bias[back][0] = kt_floats(t, prefix, back ? ".b_ih_reverse" : ".b_ih");
        l.bias[back][1] = kt_floats(t, prefix, back ? ".b_hh_reverse" : ".b_hh");
        l.ints[back] = t->port.alloc(LSTM_ROWS * l.in[back].stride * sizeof(int16_t), true);
        l.given[back] = t->port.alloc(LSTM_ROWS * 4 * CELLS * sizeof(float), true);
        ok = ok && l.ints[back] && l.given[back];
    }
    if (ok) {
        t->port.parallel(lstm_job, &l, 2);
    }
    for (int back = 0; back < 2; back++) {
        t->port.free(l.ints[back]);
        t->port.free(l.given[back]);
    }
    return ok;
}

/* ---- AdainResBlk1d ---- */

/* AdaIN over the rows, then a leaky ReLU: y may be x. */
static bool adain(const kitten_tts_t *t, const char *prefix, const float *x, float *y, int rows, int channels,
                  const float *style)
{
    float gamma[194], beta[194], mean[194] = { 0 }, square[194] = { 0 };
    char full[NAME];
    if (!kt_gamma_beta(t, prefix, style, gamma, beta, channels)) {
        return false;
    }
    const float *weight = kt_data(t, join(full, prefix, ".norm.weight", ""), NULL, NULL);
    const float *bias = kt_data(t, join(full, prefix, ".norm.bias", ""), NULL, NULL);
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < channels; c++) {
            mean[c] += x[r * channels + c];
        }
    }
    for (int c = 0; c < channels; c++) {
        mean[c] /= rows;
    }
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < channels; c++) {
            float d = x[r * channels + c] - mean[c];
            square[c] += d * d;
        }
    }
    for (int c = 0; c < channels; c++) {
        float s = gamma[c] * (weight ? weight[c] : 1.f) / sqrtf(square[c] / rows + 1e-5f);
        beta[c] += (bias ? gamma[c] * bias[c] : 0.f) - s * mean[c];
        gamma[c] = s;
    }
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < channels; c++) {
            float v = x[r * channels + c] * gamma[c] + beta[c];
            y[r * channels + c] = v > 0 ? v : .2f * v;
        }
    }
    return true;
}

/* x[rows, in] -> y[rows, out], or with `up` y[2 * rows, out] */
static chibi_err_t adain_block(const kitten_tts_t *t, const char *prefix, const float *x, int rows, bool up, const float *style,
                               float *y)
{
    char norm1[NAME], norm2[NAME];
    join(norm1, prefix, ".norm1", "");
    join(norm2, prefix, ".norm2", "");
    matrix_t conv1 = kt_matrix(t, prefix, ".conv1"), conv2 = kt_matrix(t, prefix, ".conv2");
    matrix_t narrow = kt_matrix(t, prefix, ".conv1x1");
    int in = narrow.outputs ? narrow.inputs : conv1.inputs / 3, out = conv1.outputs, after = up ? 2 * rows : rows;
    if (kt_cancelled(t)) {
        return CHIBI_CANCELLED;
    }
    float *a = t->port.alloc(after * in * sizeof *a, false), *b = t->port.alloc(after * out * sizeof *b, false);
    bool ok = a && b && adain(t, norm1, x, up ? a + rows * in : a, rows, in, style);
    if (ok && up) {
        /* A transposed convolution, a filter a channel, 2 rows for each. The rows wait in the second half of `a`: written ones
         * overtake them only once they are used. */
        const float *w = kt_floats(t, prefix, ".pool.weight"), *bias = kt_floats(t, prefix, ".pool.bias");
        for (int r = 0; r < rows; r++) {
            for (int c = 0; c < in; c++) {
                float now = a[(rows + r) * in + c], next = r + 1 < rows ? a[(rows + r + 1) * in + c] : 0;
                a[2 * r * in + c] = now * w[in + c] + bias[c];
                a[(2 * r + 1) * in + c] = now * w[2 * in + c] + next * w[c] + bias[c];
            }
        }
    }
    ok = ok && convolve(t, &conv1, a, after, in, b) && adain(t, norm2, b, b, after, out, style) && convolve(t, &conv2, b, after, out, y);
    if (ok && narrow.outputs) {
        ok = kt_apply(t, &narrow, x, rows, b);          /* before the repetition: the same values */
    }
    const float *side = narrow.outputs ? b : x;
    for (int r = 0; ok && r < after; r++) {
        const float *s = side + (up ? r / 2 : r) * out;
        for (int c = 0; c < out; c++) {
            y[r * out + c] = (y[r * out + c] + s[c]) * 0.707106781f;
        }
    }
    t->port.free(a);
    t->port.free(b);
    return ok ? CHIBI_OK : CHIBI_NO_MEMORY;
}

/* ---- The networks ---- */

chibi_err_t kt_text(const kitten_tts_t *t, const uint8_t *ids, int n, float *text)
{
    const float *embedding = kt_floats(t, "text.", "embedding.weight");
    float *x = t->port.alloc(n * HIDDEN * sizeof *x, false);
    if (!x) {
        return CHIBI_NO_MEMORY;
    }
    for (int i = 0; i < n; i++) {
        memcpy(x + i * HIDDEN, embedding + ids[i] * HIDDEN, HIDDEN * sizeof *x);
    }
    bool ok = true;
    for (int i = 0; ok && i < 2; i++) {
        matrix_t conv = kt_matrix(t, i ? "text.cnn.1.0" : "text.cnn.0.0", "");
        const char *norm = i ? "text.cnn.1.1" : "text.cnn.0.1";
        ok = convolve(t, &conv, x, n, HIDDEN, text);
        if (!ok) {
            break;                      /* `text` is unset */
        }
        layer_norm(text, n, HIDDEN, kt_floats(t, norm, ".gamma"), kt_floats(t, norm, ".beta"));
        leaky(text, n * HIDDEN);
        memcpy(x, text, n * HIDDEN * sizeof *x);
    }
    ok = ok && lstm(t, "text.lstm", x, n, text);
    t->port.free(x);
    return ok ? CHIBI_OK : CHIBI_NO_MEMORY;
}

/* F0 or the energy, a value every half frame */
static chibi_err_t curve(const kitten_tts_t *t, const char *kind, const float *shared, int frames, const float *style, float *out)
{
    float *a = t->port.alloc(frames * HIDDEN * sizeof *a, false), *b = t->port.alloc(2 * frames * CELLS * sizeof *b, false);
    float *c = t->port.alloc(2 * frames * CELLS * sizeof *c, false);
    char name[24];
    chibi_err_t err = a && b && c ? CHIBI_OK : CHIBI_NO_MEMORY;
    for (int i = 0; i < 3 && err == CHIBI_OK; i++) {
        snprintf(name, sizeof name, "pred.%s.%d", kind, i);
        err = adain_block(t, name, i == 0 ? shared : i == 1 ? a : b, i == 2 ? 2 * frames : frames, i == 1, style,
                          i == 0 ? a : i == 1 ? b : c);
    }
    if (err == CHIBI_OK) {
        snprintf(name, sizeof name, "pred.%s_proj", kind);
        const float *w = kt_floats(t, name, ".weight"), *bias = kt_floats(t, name, ".bias");
        for (int r = 0; r < 2 * frames; r++) {
            float sum = bias[0];
            for (int j = 0; j < CELLS; j++) {
                sum += w[j] * c[r * CELLS + j];
            }
            out[r] = sum;
        }
    }
    t->port.free(a);
    t->port.free(b);
    t->port.free(c);
    return err;
}

chibi_err_t kt_prosody(const kitten_tts_t *t, const int16_t *hidden, float scale, int n, const float *style, float speed,
                       int32_t *durations, int *frames, float **f0, float **energy)
{
    enum { IN = HIDDEN + STYLE, BINS = 50 };
    float *x = t->port.alloc(n * IN * sizeof *x, false), *y = t->port.alloc(n * BERT_WIDTH * sizeof *y, false);
    float *long_x = NULL, *shared = NULL, gamma[HIDDEN], beta[HIDDEN];
    matrix_t narrow = kt_matrix(t, "bert_encoder", ""), bins = kt_matrix(t, "pred.duration", "");
    chibi_err_t err = CHIBI_NO_MEMORY;
    *f0 = *energy = NULL;
    bool ok = x && y;
    for (int i = 0; ok && i < n * BERT_WIDTH; i++) {
        y[i] = hidden[i] * scale;
    }
    ok = ok && kt_apply(t, &narrow, y, n, x);           /* [n, 192], then moved apart for the style */
    for (int layer = 0; ok && layer < 3; layer++) {
        const float *from = layer ? y : x;
        for (int r = n - 1; r >= 0; r--) {
            memmove(x + r * IN, from + r * HIDDEN, HIDDEN * sizeof *x);
            memcpy(x + r * IN + HIDDEN, style, STYLE * sizeof *x);
        }
        if (layer < 2) {
            ok = lstm(t, layer ? "pred.dur.2" : "pred.dur.0", x, n, y) &&
                 kt_gamma_beta(t, layer ? "pred.dur.3" : "pred.dur.1", style, gamma, beta, HIDDEN);
            layer_norm(y, n, HIDDEN, gamma, beta);
        }
    }
    ok = ok && lstm(t, "pred.lstm", x, n, y);
    int total = 0;
    for (int r = 0; ok && r < n; r++) {
        float value[BINS], sum = 0;
        int16_t ints[HIDDEN] __attribute__((aligned(16)));
        float s;
        matrix_apply(&bins, y + r * HIDDEN, 1, value, ints, &s);
        for (int j = 0; j < BINS; j++) {
            sum += sigmoid(value[j]);
        }
        durations[r] = nearest(sum / speed);
        durations[r] = durations[r] < 1 ? 1 : durations[r];
        total += durations[r];
    }
    *frames = total;
    if (ok && total > KITTEN_MAX_FRAMES) {
        err = CHIBI_BAD_INPUT;
        ok = false;
    }
    if (ok) {
        long_x = t->port.alloc(total * IN * sizeof *long_x, false);
        shared = t->port.alloc(total * HIDDEN * sizeof *shared, false);
        *f0 = t->port.alloc(2 * total * sizeof **f0, false);
        *energy = t->port.alloc(2 * total * sizeof **energy, false);
        ok = long_x && shared && *f0 && *energy;
    }
    if (ok) {
        float *to = long_x;
        for (int r = 0; r < n; r++) {
            for (int k = 0; k < durations[r]; k++, to += IN) {
                memcpy(to, x + r * IN, IN * sizeof *to);
            }
        }
        ok = lstm(t, "pred.shared", long_x, total, shared);
    }
    if (ok) {
        err = curve(t, "F0", shared, total, style, *f0);
        err = err == CHIBI_OK ? curve(t, "N", shared, total, style, *energy) : err;
    }
    t->port.free(x);
    t->port.free(y);
    t->port.free(long_x);
    t->port.free(shared);
    return err;
}

/* Every other value of a curve through its filter of 3 taps */
static float halved(const float *w, const float *bias, const float *curve, int n, int at)
{
    return (at ? curve[at - 1] * w[0] : 0) + curve[at] * w[1] + (at + 1 < n ? curve[at + 1] * w[2] : 0) + bias[0];
}

chibi_err_t kt_decode(const kitten_tts_t *t, const float *text, const int32_t *durations, int n, int frames, const float *f0,
                      const float *energy, const float *style, float **decoded)
{
    enum { WIDE = 194, SIDE = 64, OUT = 128 };
    float *x = t->port.alloc(frames * WIDE * sizeof *x, false), *y = t->port.alloc(2 * frames * OUT * sizeof *y, false);
    float *side = t->port.alloc(frames * SIDE * sizeof *side, false), *curves = t->port.alloc(frames * 2 * sizeof *curves, false);
    float *token_side = t->port.alloc(n * SIDE * sizeof *token_side, false);
    matrix_t narrow = kt_matrix(t, "dec.asr_res.0", "");
    chibi_err_t err = x && y && side && curves && token_side && kt_apply(t, &narrow, text, n, token_side) ? CHIBI_OK
                                                                                                          : CHIBI_NO_MEMORY;
    if (err == CHIBI_OK) {
        const float *w[2] = { kt_floats(t, "dec.F0_conv", ".weight"), kt_floats(t, "dec.N_conv", ".weight") };
        const float *bias[2] = { kt_floats(t, "dec.F0_conv", ".bias"), kt_floats(t, "dec.N_conv", ".bias") };
        for (int token = 0, r = 0; token < n; token++) {
            for (int k = 0; k < durations[token]; k++, r++) {
                curves[2 * r] = halved(w[0], bias[0], f0, 2 * frames, 2 * r);
                curves[2 * r + 1] = halved(w[1], bias[1], energy, 2 * frames, 2 * r);
                memcpy(x + r * WIDE, text + token * HIDDEN, HIDDEN * sizeof *x);
                memcpy(x + r * WIDE + HIDDEN, curves + 2 * r, 2 * sizeof *x);
                memcpy(side + r * SIDE, token_side + token * SIDE, SIDE * sizeof *side);
            }
        }
        err = adain_block(t, "dec.encode", x, frames, false, style, y);
    }
    for (int i = 0; i < 4 && err == CHIBI_OK; i++) {
        char name[] = "dec.decode.0";
        name[sizeof name - 2] += i;
        for (int r = 0; r < frames; r++) {
            memcpy(x + r * WIDE, y + r * OUT, OUT * sizeof *x);
            memcpy(x + r * WIDE + OUT, side + r * SIDE, SIDE * sizeof *x);
            memcpy(x + r * WIDE + OUT + SIDE, curves + 2 * r, 2 * sizeof *x);
        }
        err = adain_block(t, name, x, frames, i == 3, style, y);
    }
    t->port.free(x);
    t->port.free(side);
    t->port.free(curves);
    t->port.free(token_side);
    if (err != CHIBI_OK) {
        t->port.free(y);
        y = NULL;
    }
    *decoded = y;
    return err;
}
