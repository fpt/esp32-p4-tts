/* The voice model, after crates/tts/src/model.rs of chibi-runtime (Apache-2.0). Differences: the attention works on
 * 16-bit integers, frames go through the layers a few at a time, and the vocoder streams. */
#include "chibi_tts.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chibi_debug.h"
#include "chibi_file.h"
#include "chibi_kernels.h"
#include "chibi_math.h"
#include "chibi_vocoder.h"

#define CHUNK 8                /* rows that go through a layer together */
#define TILE 64                 /* keys a chunk of queries goes over at a time: 6 KB, for the L1 cache */
#define TAPS 3                  /* of the duration predictor's convolutions */
#define GELU_REACH 5            /* the table goes from -5 to 5 */
#define GELU_STEPS 64           /* a unit */
#define LAYERS_MAX 8
#define HEADS_MAX 4
#define ALIGN16(n) (((n) + 15) & ~15)

typedef struct {
    const float *w, *b;
    int width;
} norm_t;

typedef struct {
    norm_t norm1, norm2;
    matrix_t qkv, out, expand, project;
    const float *depthwise, *depthwise_bias;    /* [kernel, channels] */
} block_t;

typedef struct {
    block_t blocks[LAYERS_MAX];
    int layers;
    norm_t norm;
} stack_t;

/* A worker's buffers in internal RAM */
typedef struct {
    float *wide;                /* [CHUNK, max(3 * channels, feedforward)] */
    float *narrow;              /* [CHUNK, channels] */
    int16_t *q;                 /* [CHUNK, stride of the widest input] */
    float scales[CHUNK];
    float *scores;              /* [CHUNK, rows], an utterance's */
    int16_t *weights;           /* [CHUNK, stride] */
} scratch_t;

struct chibi_tts {
    const uint8_t *file;
    const config_t *c;
    const chibi_port_t *port;
    const float *tokens, *stress, *voices, *frame_voices, *phase_noise;
    const uint8_t *flags;
    int symbols, n_voices, pitch_values;
    stack_t encoder, prosody_stack, acoustic_stack;
    matrix_t conv1, conv2, duration_out, frame_position, prosody_head, prosody_projection, harmonic, noise;
    norm_t duration_norm1, duration_norm2;
    scratch_t scratch[CHIBI_WORKERS];
    float *gelu;                /* [2 * GELU_REACH * GELU_STEPS, 2]: a value and the step to the next */
    vocoder_t *vocoder;
    /* The utterance */
    float *harmonic_out, *noise_out, *f0;
    int frames, put;
    chibi_tts_profile_t profile;
    chibi_tts_debug_t debug;
};

static int64_t now(const chibi_tts_t *t)
{
    return t->port->now_us ? t->port->now_us() : 0;
}

/* ---- The file ---- */

typedef struct {
    const uint8_t *file;
    size_t size;
    const file_tensor_t *table;
    int tensors;
    bool bad;
} reader_t;

static const void *find(reader_t *r, const char *name, int kind, int rows, int columns, const file_tensor_t **entry)
{
    for (int i = 0; i < r->tensors; i++) {
        const file_tensor_t *e = &r->table[i];
        if (strncmp(e->name, name, sizeof e->name) != 0) {
            continue;
        }
        size_t bytes = e->kind == TENSOR_F32 ? (size_t)e->rows * e->columns * 4
                     : e->kind == TENSOR_Q8  ? (size_t)e->rows * (ALIGN16(e->columns) + 4)
                                             : (size_t)e->rows * e->columns;
        if ((kind >= 0 && (int)e->kind != kind) || (rows && (int)e->rows != rows) ||
            (columns && (int)e->columns != columns) || e->offset % 16 || e->offset > r->size ||
            bytes > r->size - e->offset) {
            break;
        }
        if (entry) {
            *entry = e;
        }
        return r->file + e->offset;
    }
    r->bad = true;
    return NULL;
}

static const float *floats(reader_t *r, const char *name, int rows, int columns)
{
    return find(r, name, TENSOR_F32, rows, columns, NULL);
}

static matrix_t matrix(reader_t *r, const char *name, int inputs, int outputs)
{
    char full[64];
    const file_tensor_t *e = NULL;
    matrix_t m = { .outputs = outputs, .inputs = inputs, .stride = ALIGN16(inputs) };
    snprintf(full, sizeof full, "%s.weight", name);
    const void *data = find(r, full, -1, outputs, inputs, &e);
    if (!data || e->kind == TENSOR_BYTES) {
        r->bad = true;
    } else if (e->kind == TENSOR_F32) {
        m.f32 = data;
    } else {
        m.q8 = data;
        m.scale = (const float *)(m.q8 + outputs * m.stride);
    }
    snprintf(full, sizeof full, "%s.bias", name);
    m.bias = floats(r, full, 1, outputs);
    return m;
}

static norm_t norm(reader_t *r, const char *name, int width)
{
    char full[64];
    norm_t n = { .width = width };
    snprintf(full, sizeof full, "%s.weight", name);
    n.w = floats(r, full, 1, width);
    snprintf(full, sizeof full, "%s.bias", name);
    n.b = floats(r, full, 1, width);
    return n;
}

static stack_t stack(reader_t *r, const char *name, int layers, const config_t *c)
{
    stack_t s = { .layers = layers };
    char at[48], full[64];
    for (int i = 0; i < layers; i++) {
        block_t *b = &s.blocks[i];
#define PART(part) (snprintf(at, sizeof at, "%s.blocks.%d.%s", name, i, part), at)
        b->norm1 = norm(r, PART("norm1"), c->channels);
        b->qkv = matrix(r, PART("attention.qkv"), c->channels, 3 * c->channels);
        b->out = matrix(r, PART("attention.out"), c->channels, c->channels);
        b->norm2 = norm(r, PART("norm2"), c->channels);
        snprintf(full, sizeof full, "%s.weight", PART("depthwise"));
        b->depthwise = floats(r, full, c->kernel, c->channels);
        snprintf(full, sizeof full, "%s.bias", at);
        b->depthwise_bias = floats(r, full, 1, c->channels);
        b->expand = matrix(r, PART("expand"), c->channels, c->feedforward);
        b->project = matrix(r, PART("project"), c->feedforward, c->channels);
#undef PART
    }
    snprintf(at, sizeof at, "%s.norm", name);
    s.norm = norm(r, at, c->channels);
    return s;
}

/* At most 4096 rows: the attention sums products of 32767 and KERNEL_QK_MAX over them in 40 bits. */
static bool config_ok(const config_t *c)
{
    return c->channels && c->channels % 16 == 0 && c->channels <= 1024 && c->heads && c->heads <= HEADS_MAX &&
           c->channels % (c->heads * 16) == 0 && c->feedforward && c->feedforward <= 4096 && c->kernel % 2 &&
           c->encoder_layers <= LAYERS_MAX && c->prosody_layers <= LAYERS_MAX && c->acoustic_layers <= LAYERS_MAX &&
           c->predictor && c->predictor <= c->channels && c->max_frames && c->max_frames <= 4096 &&
           c->max_tokens <= 4096 && c->sample_rate == CHIBI_TTS_RATE;
}

static void gelu_table(float *table)
{
    for (int k = 0; k < 2 * GELU_REACH * GELU_STEPS; k++) {
        float x[2], y[2];
        for (int i = 0; i < 2; i++) {
            x[i] = (float)(k + i) / GELU_STEPS - GELU_REACH;
            y[i] = 0.5f * x[i] * (1.f + fast_erf(x[i] * 0.707106781f));
        }
        table[2 * k] = y[0];
        table[2 * k + 1] = y[1] - y[0];
    }
}

chibi_err_t chibi_tts_open(chibi_tts_t **out, const void *file, size_t size, const chibi_port_t *port)
{
    *out = NULL;
    const file_head_t *head = file;
    const config_t *c = (const config_t *)(head + 1);
    if (size < sizeof *head + sizeof *c || memcmp(head->magic, "CHT1", 4) != 0 || head->version != 1 ||
        head->tensors > (size - sizeof *head - sizeof *c) / sizeof(file_tensor_t) || !config_ok(c)) {
        return CHIBI_BAD_FILE;
    }
    chibi_tts_t *t = port->alloc(sizeof *t, false);
    if (!t) {
        return CHIBI_NO_MEMORY;
    }
    memset(t, 0, sizeof *t);
    t->file = file;
    t->c = c;
    t->port = port;
    reader_t r = { .file = file, .size = size, .table = (const file_tensor_t *)(c + 1), .tensors = head->tensors };
    const file_tensor_t *e = NULL;
    int channels = c->channels, predictor = c->predictor;
    t->tokens = find(&r, "tokens.weight", TENSOR_F32, 0, channels, &e);
    t->symbols = e ? e->rows : 0;
    t->stress = find(&r, "stress.weight", TENSOR_F32, 0, channels, &e);
    t->pitch_values = e ? e->rows : 0;
    t->voices = find(&r, "voices.weight", TENSOR_F32, 0, channels, &e);
    t->n_voices = e ? e->rows : 0;
    t->frame_voices = floats(&r, "frame_voices.weight", t->n_voices, channels);
    t->phase_noise = floats(&r, "phase_noise", 1, t->n_voices);
    t->flags = find(&r, "symbol_flags", TENSOR_BYTES, 1, t->symbols, NULL);
    t->encoder = stack(&r, "encoder", c->encoder_layers, c);
    t->prosody_stack = stack(&r, "prosody_stack", c->prosody_layers, c);
    t->acoustic_stack = stack(&r, "acoustic_stack", c->acoustic_layers, c);
    t->conv1 = matrix(&r, "duration.conv1", TAPS * channels, predictor);
    t->duration_norm1 = norm(&r, "duration.norm1", predictor);
    t->conv2 = matrix(&r, "duration.conv2", TAPS * predictor, predictor);
    t->duration_norm2 = norm(&r, "duration.norm2", predictor);
    t->duration_out = matrix(&r, "duration.out", predictor, 2);
    t->frame_position = matrix(&r, "frame_position", 3, channels);
    t->prosody_head = matrix(&r, "prosody_head", channels, 3);
    t->prosody_projection = matrix(&r, "prosody_projection", 3, channels);
    t->harmonic = matrix(&r, "vocoder.harmonic", channels, c->cep_causal + c->cep_anti + c->hop / c->synth_hop);
    t->noise = matrix(&r, "vocoder.noise", channels, c->noise_cep + c->hop / c->noise_hop);
    if (r.bad) {
        port->free(t);
        return CHIBI_BAD_FILE;
    }
    int wide = c->feedforward > 3 * c->channels ? c->feedforward : 3 * c->channels;
    t->gelu = port->alloc(4 * GELU_REACH * GELU_STEPS * sizeof(float), true);
    bool ok = (t->vocoder = vocoder_new(c, port)) != NULL && t->gelu;
    if (t->gelu) {
        gelu_table(t->gelu);
    }
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        scratch_t *s = &t->scratch[w];
        s->wide = port->alloc(CHUNK * wide * sizeof(float), true);
        s->narrow = port->alloc(CHUNK * channels * sizeof(float), true);
        s->q = port->alloc(CHUNK * ALIGN16(wide) * sizeof(int16_t), true);
        ok = ok && s->wide && s->narrow && s->q;
    }
    if (!ok) {
        chibi_tts_close(t);
        return CHIBI_NO_MEMORY;
    }
    *out = t;
    return CHIBI_OK;
}

static void drop_utterance(chibi_tts_t *t)
{
    float **all[] = { &t->harmonic_out, &t->noise_out, &t->f0 };
    for (int i = 0; i < 3; i++) {
        t->port->free(*all[i]);
        *all[i] = NULL;
    }
    t->frames = t->put = 0;
}

void chibi_tts_close(chibi_tts_t *t)
{
    if (!t) {
        return;
    }
    drop_utterance(t);
    vocoder_free(t->vocoder);
    t->port->free(t->gelu);
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        t->port->free(t->scratch[w].wide);
        t->port->free(t->scratch[w].narrow);
        t->port->free(t->scratch[w].q);
    }
    t->port->free(t);
}

void chibi_tts_set_debug(chibi_tts_t *t, const chibi_tts_debug_t *debug)
{
    t->debug = debug ? *debug : (chibi_tts_debug_t){ 0 };
}

const chibi_tts_profile_t *chibi_tts_profile(const chibi_tts_t *t)
{
    return &t->profile;
}

/* ---- The layers ---- */

static void normalize(const norm_t *norm, const float *x, float *y)
{
    int width = norm->width;
    float mean = 0, variance = 0;
    for (int i = 0; i < width; i++) {
        mean += x[i];
    }
    mean /= width;
    for (int i = 0; i < width; i++) {
        variance += (x[i] - mean) * (x[i] - mean);
    }
    float scale = 1.f / sqrtf(variance / width + 1e-5f);
    for (int i = 0; i < width; i++) {
        y[i] = (x[i] - mean) * scale * norm->w[i] + norm->b[i];
    }
}

/* From a table, straight between its points: within 3e-5 of the exact value */
static void gelu(const chibi_tts_t *t, float *x, int n)
{
    const float *table = t->gelu;
    for (int i = 0; i < n; i++) {
        float at = (x[i] + GELU_REACH) * GELU_STEPS;
        if (at < 0) {
            x[i] = 0;
        } else if (at < 2 * GELU_REACH * GELU_STEPS) {
            int k = (int)at;
            x[i] = table[2 * k] + (at - k) * table[2 * k + 1];
        }
    }
}

/* A stack's work on [rows, channels] values, shared by the jobs of a layer */
typedef struct {
    chibi_tts_t *t;
    const block_t *b;
    int rows, stride;           /* stride: rows, padded for the products over them */
    float *x;                   /* [rows, channels] */
    float *y;                   /* [rows, channels], x normalized for the feed-forward half */
    float *cos, *sin;           /* rotary positions, [rows, width / 2] */
    int16_t *q, *k;             /* [heads, rows, width] */
    int16_t *v;                 /* [heads, width, stride] */
    float *q_scale, *k_scale, *v_scale;     /* [heads, rows] */
    int16_t *v_ratio;           /* [heads, rows], v_scale as a part of v_most in 1/32767 */
    float v_most[HEADS_MAX];
} layer_t;

static int chunk_rows(const layer_t *l, int i)
{
    int left = l->rows - i * CHUNK;
    return left < CHUNK ? left : CHUNK;
}

static int chunks(int rows)
{
    return (rows + CHUNK - 1) / CHUNK;
}

/* Queries, keys and values of a chunk of rows, in integers with a scale a row and head */
static void project_job(void *arg, int worker, int i)
{
    layer_t *l = arg;
    scratch_t *s = &l->t->scratch[worker];
    int channels = l->t->c->channels, heads = l->t->c->heads, width = channels / heads;
    int first = i * CHUNK, rows = chunk_rows(l, i);
    for (int r = 0; r < rows; r++) {
        normalize(&l->b->norm1, l->x + (first + r) * channels, s->narrow + r * channels);
    }
    matrix_apply(&l->b->qkv, s->narrow, rows, s->wide, s->q, s->scales);
    for (int r = 0; r < rows; r++) {
        int t = first + r;
        const float *cos = l->cos + t * width / 2, *sin = l->sin + t * width / 2;
        for (int h = 0; h < heads; h++) {
            float *q = s->wide + r * 3 * channels + h * width, *k = q + channels, *v = k + channels;
            for (int j = 0; j < width / 2; j++) {
                float a = q[2 * j], b = q[2 * j + 1];
                q[2 * j] = a * cos[j] - b * sin[j];
                q[2 * j + 1] = a * sin[j] + b * cos[j];
                a = k[2 * j];
                b = k[2 * j + 1];
                k[2 * j] = a * cos[j] - b * sin[j];
                k[2 * j + 1] = a * sin[j] + b * cos[j];
            }
            int at = h * l->rows + t;
            l->q_scale[at] = quantize_s16(q, l->q + at * width, width, KERNEL_QK_MAX);
            l->k_scale[at] = quantize_s16(k, l->k + at * width, width, KERNEL_QK_MAX);
            int16_t line[1024 / 2];
            l->v_scale[at] = quantize_s16(v, line, width, KERNEL_QK_MAX);
            int16_t *column = l->v + h * width * l->stride + t;
            for (int j = 0; j < width; j++) {
                column[j * l->stride] = line[j];
            }
        }
    }
}

/* The attention of a chunk of rows over all of them, added to x; then y */
static void attend_job(void *arg, int worker, int i)
{
    layer_t *l = arg;
    scratch_t *s = &l->t->scratch[worker];
    int channels = l->t->c->channels, heads = l->t->c->heads, width = channels / heads;
    int first = i * CHUNK, rows = chunk_rows(l, i), all = l->rows;
    float root = 1.f / sqrtf(width);
    for (int r = 0; r < rows; r++) {
        memset(s->weights + r * l->stride + all, 0, (l->stride - all) * sizeof *s->weights);
    }
    /* Keys and values are in PSRAM: each part is read once for the whole chunk of queries. */
    for (int h = 0; h < heads; h++) {
        const int16_t *queries = l->q + (h * all + first) * width, *keys = l->k + h * all * width;
        const int16_t *values = l->v + h * width * l->stride;
        const float *q_scale = l->q_scale + h * all + first, *k_scale = l->k_scale + h * all;
        const int16_t *v_ratio = l->v_ratio + h * all;
        float top[CHUNK], out[CHUNK];
        for (int r = 0; r < rows; r++) {
            top[r] = -INFINITY;
        }
        for (int from = 0; from < all; from += TILE) {
            int32_t sums[TILE];
            int n = all - from < TILE ? all - from : TILE;
            for (int r = 0; r < rows; r++) {
                float scale = q_scale[r] * root, *scores = s->scores + r * all + from, most = top[r];
                dot_rows_s16(queries + r * width, keys + from * width, width, n, sums);
                for (int u = 0; u < n; u++) {
                    float score = (float)sums[u] * (scale * k_scale[from + u]);
                    scores[u] = score;
                    most = score > most ? score : most;
                }
                top[r] = most;
            }
        }
        for (int r = 0; r < rows; r++) {
            /* The softmax times each value's scale, in integers: the largest score counts 32767. */
            const float *scores = s->scores + r * all;
            int16_t *weights = s->weights + r * l->stride;
            int32_t total = 0;
            for (int u = 0; u < all; u++) {
                int32_t e = exp_q15(scores[u] - top[r]);
                total += e;
                weights[u] = (int16_t)((e * v_ratio[u] + (1 << 14)) >> 15);
            }
            out[r] = 256.f * l->v_most[h] / total;
        }
        for (int j = 0; j < width; j++) {
            for (int r = 0; r < rows; r++) {
                s->narrow[r * channels + h * width + j] =
                    (float)dot_s16s16_256(s->weights + r * l->stride, values + j * l->stride, l->stride) * out[r];
            }
        }
    }
    matrix_apply(&l->b->out, s->narrow, rows, s->wide, s->q, s->scales);
    for (int r = 0; r < rows; r++) {
        float *x = l->x + (first + r) * channels, *add = s->wide + r * channels;
        for (int j = 0; j < channels; j++) {
            x[j] += add[j];
        }
        normalize(&l->b->norm2, x, l->y + (first + r) * channels);
    }
}

/* The depthwise convolution and the feed-forward layer, added to x */
static void feed_job(void *arg, int worker, int i)
{
    layer_t *l = arg;
    scratch_t *s = &l->t->scratch[worker];
    int channels = l->t->c->channels, kernel = l->t->c->kernel, first = i * CHUNK, rows = chunk_rows(l, i);
    for (int r = 0; r < rows; r++) {
        float *near = s->narrow + r * channels;
        memcpy(near, l->b->depthwise_bias, channels * sizeof *near);
        for (int k = 0; k < kernel; k++) {
            int from = first + r + k - kernel / 2;
            if (from < 0 || from >= l->rows) {
                continue;
            }
            const float *y = l->y + from * channels, *w = l->b->depthwise + k * channels;
            for (int j = 0; j < channels; j++) {
                near[j] += y[j] * w[j];
            }
        }
    }
    matrix_apply(&l->b->expand, s->narrow, rows, s->wide, s->q, s->scales);
    gelu(l->t, s->wide, rows * l->t->c->feedforward);
    matrix_apply(&l->b->project, s->wide, rows, s->narrow, s->q, s->scales);
    for (int j = 0; j < rows * channels; j++) {
        l->x[first * channels + j] += s->narrow[j];
    }
}

/* Runs a stack on x[rows, channels] in place. */
static bool run_stack(chibi_tts_t *t, const stack_t *stack, float *x, int rows)
{
    const chibi_port_t *port = t->port;
    int channels = t->c->channels, heads = t->c->heads, width = channels / heads, stride = ALIGN16(rows);
    layer_t l = { .t = t, .rows = rows, .stride = stride, .x = x };
    l.y = port->alloc(rows * channels * sizeof(float), false);
    l.cos = port->alloc(rows * width * sizeof(float), false);
    l.q = port->alloc((2 * rows * channels + 16) * sizeof(int16_t), false);     /* dot_rows_s16 reads on */
    l.v = port->alloc(stride * channels * sizeof(int16_t), false);
    l.q_scale = port->alloc(3 * heads * rows * sizeof(float), false);
    l.v_ratio = port->alloc(heads * rows * sizeof(int16_t), false);
    bool ok = l.y && l.cos && l.q && l.v && l.q_scale && l.v_ratio;
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        t->scratch[w].scores = port->alloc(CHUNK * rows * sizeof(float), true);
        t->scratch[w].weights = port->alloc(CHUNK * stride * sizeof(int16_t), true);
        ok = ok && t->scratch[w].scores && t->scratch[w].weights;
    }
    if (ok) {
        l.sin = l.cos + rows * width / 2;
        l.k = l.q + rows * channels;
        l.k_scale = l.q_scale + heads * rows;
        l.v_scale = l.k_scale + heads * rows;
        memset(l.v, 0, stride * channels * sizeof(int16_t));
        for (int j = 0; j < width / 2; j++) {
            float inverse = 1.f / powf(10000.f, (float)(2 * j) / width);
            for (int r = 0; r < rows; r++) {
                fast_sincos(r * inverse, &l.sin[r * width / 2 + j], &l.cos[r * width / 2 + j]);
            }
        }
        for (int i = 0; i < stack->layers; i++) {
            l.b = &stack->blocks[i];
            port->parallel(project_job, &l, chunks(rows));
            int64_t start = now(t);
            for (int h = 0; h < heads; h++) {
                l.v_most[h] = quantize_s16(l.v_scale + h * rows, l.v_ratio + h * rows, rows, 32767) * 32767.f;
            }
            port->parallel(attend_job, &l, chunks(rows));
            t->profile.attention += now(t) - start;
            port->parallel(feed_job, &l, chunks(rows));
        }
        for (int r = 0; r < rows; r++) {
            normalize(&stack->norm, x + r * channels, x + r * channels);
        }
    }
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        port->free(t->scratch[w].scores);
        port->free(t->scratch[w].weights);
    }
    port->free(l.y);
    port->free(l.cos);
    port->free(l.q);
    port->free(l.v);
    port->free(l.q_scale);
    port->free(l.v_ratio);
    return ok;
}

/* A matrix on many rows, a chunk at a time, on this task */
static void apply_rows(chibi_tts_t *t, const matrix_t *m, const float *x, int rows, float *y)
{
    scratch_t *s = &t->scratch[0];
    for (int r = 0; r < rows; r += CHUNK) {
        int n = rows - r < CHUNK ? rows - r : CHUNK;
        matrix_apply(m, x + r * m->inputs, n, y + r * m->outputs, s->q, s->scales);
    }
}

/* A convolution over TAPS rows, its activation and its norm */
static void convolve(chibi_tts_t *t, const matrix_t *m, const norm_t *norm, const float *x, int rows, float *y)
{
    scratch_t *s = &t->scratch[0];
    int width = m->inputs / TAPS;
    for (int r = 0; r < rows; r++) {
        for (int k = 0; k < TAPS; k++) {
            int from = r + k - TAPS / 2;
            float *patch = s->wide + k * width;
            if (from < 0 || from >= rows) {
                memset(patch, 0, width * sizeof *patch);
            } else {
                memcpy(patch, x + from * width, width * sizeof *patch);
            }
        }
        float *line = y + r * m->outputs;
        matrix_apply(m, s->wide, 1, line, s->q, s->scales);
        gelu(t, line, m->outputs);
        normalize(norm, line, line);
    }
}

/* log(1 + frames) of each token and the logit of a pause's presence, [n, 2] */
static bool predict_durations(chibi_tts_t *t, const float *hidden, int n, float *out)
{
    int width = t->c->predictor;
    float *a = t->port->alloc(n * width * sizeof(float), false), *b = t->port->alloc(n * width * sizeof(float), false);
    if (a && b) {
        convolve(t, &t->conv1, &t->duration_norm1, hidden, n, a);
        convolve(t, &t->conv2, &t->duration_norm2, a, n, b);
        apply_rows(t, &t->duration_out, b, n, out);
    }
    t->port->free(a);
    t->port->free(b);
    return a && b;
}

/* ---- An utterance ---- */

typedef struct {
    float *hidden, *predicted, *x, *melody, *prosody;
    int32_t *durations;
    uint8_t *vowel;             /* a frame's token is a voiced vowel */
} work_t;

static chibi_err_t networks(chibi_tts_t *t, work_t *w, const uint8_t *ids, const uint8_t *pitch, int n,
                            const chibi_tts_options_t *o)
{
    const config_t *c = t->c;
    const chibi_port_t *port = t->port;
    int channels = c->channels;
    w->hidden = port->alloc(n * channels * sizeof(float), false);
    w->predicted = port->alloc(n * 2 * sizeof(float), false);
    w->durations = port->alloc(n * sizeof(int32_t), false);
    if (!w->hidden || !w->predicted || !w->durations) {
        return CHIBI_NO_MEMORY;
    }
    int64_t start = now(t);
    for (int i = 0; i < n; i++) {
        const float *token = t->tokens + ids[i] * channels, *mark = t->stress + pitch[i] * channels;
        const float *voice = t->voices + o->voice * channels;
        for (int j = 0; j < channels; j++) {
            w->hidden[i * channels + j] = token[j] + mark[j] + voice[j];
        }
    }
    if (!run_stack(t, &t->encoder, w->hidden, n)) {
        return CHIBI_NO_MEMORY;
    }
    int64_t at = now(t);
    t->profile.encoder = at - start;
    if (!predict_durations(t, w->hidden, n, w->predicted)) {
        return CHIBI_NO_MEMORY;
    }
    int64_t total = 0;
    for (int i = 0; i < n; i++) {
        float frames = expm1f(clampf(w->predicted[2 * i], 0, logf(401.f))) / o->speed;
        bool kept = t->flags[ids[i]] & (SYMBOL_PHONE | SYMBOL_EDGE) || w->predicted[2 * i + 1] > 0;
        w->durations[i] = kept ? (int32_t)fmaxf(nearest(frames), 1) : 0;
    }
    if (t->debug.own_durations) {
        memcpy(t->debug.own_durations, w->durations, n * sizeof *w->durations);
    }
    if (t->debug.durations) {
        memcpy(w->durations, t->debug.durations, n * sizeof *w->durations);
    }
    for (int i = 0; i < n; i++) {
        total += w->durations[i];
    }
    if (total == 0 || total > c->max_frames) {
        return CHIBI_BAD_INPUT;
    }
    int frames = (int)total;
    start = now(t);
    t->profile.duration = start - at;

    int harmonics = t->harmonic.outputs, noises = t->noise.outputs;
    w->x = port->alloc(frames * channels * sizeof(float), false);
    w->melody = port->alloc(frames * channels * sizeof(float), false);
    w->prosody = port->alloc(frames * 3 * sizeof(float), false);
    w->vowel = port->alloc(frames, false);
    t->harmonic_out = port->alloc(frames * harmonics * sizeof(float), false);
    t->noise_out = port->alloc(frames * noises * sizeof(float), false);
    t->f0 = port->alloc(frames * sizeof(float), false);
    if (!w->x || !w->melody || !w->prosody || !w->vowel || !t->harmonic_out || !t->noise_out || !t->f0) {
        return CHIBI_NO_MEMORY;
    }
    /* Each token's output repeated over its frames, with the place in the token */
    float *melody = w->melody;
    const float *voice = t->frame_voices + o->voice * channels;
    for (int i = 0, f = 0; i < n; i++) {
        int count = w->durations[i];
        for (int k = 0; k < count; k++, f++) {
            float relative = (k + 0.5f) / count;
            float place[3] = { relative, 1.f - relative, log1pf(count) / 4.f };
            float *line = melody + f * channels;
            matrix_apply(&t->frame_position, place, 1, line, t->scratch[0].q, t->scratch[0].scales);
            for (int j = 0; j < channels; j++) {
                line[j] += w->hidden[i * channels + j] + voice[j];
            }
            w->vowel[f] = t->flags[ids[i]] & SYMBOL_VOWEL;
        }
    }
    if (!run_stack(t, &t->prosody_stack, melody, frames)) {
        return CHIBI_NO_MEMORY;
    }
    apply_rows(t, &t->prosody_head, melody, frames, w->prosody);
    float mean = 0;
    int voiced = 0;
    for (int f = 0; f < frames; f++) {
        float *p = w->prosody + 3 * f;      /* log(F0 / reference), voicing, energy */
        if (w->vowel[f]) {
            p[1] = fmaxf(p[1], 2.f);
        }
        if (p[1] > 0) {
            mean += p[0];
            voiced++;
        }
    }
    mean /= voiced ? voiced : 1;
    for (int f = 0; f < frames; f++) {
        float *p = w->prosody + 3 * f;
        if (o->pitch_range != 1.f) {
            p[0] = mean + (p[0] - mean) * o->pitch_range;
        }
        float told[3] = { clampf(p[0], -2.f, 1.8f), p[1] > 0 ? 1.f : 0.f, clampf(p[2], -4.5f, 3.f) };
        t->f0[f] = clampf(c->pitch_reference * expf(p[0] + o->pitch_shift), c->f0_min, c->f0_max);
        float *line = w->x + f * channels;
        matrix_apply(&t->prosody_projection, told, 1, line, t->scratch[0].q, t->scratch[0].scales);
        for (int j = 0; j < channels; j++) {
            line[j] += melody[f * channels + j];
        }
    }
    at = now(t);
    t->profile.prosody = at - start;
    if (!run_stack(t, &t->acoustic_stack, w->x, frames)) {
        return CHIBI_NO_MEMORY;
    }
    apply_rows(t, &t->harmonic, w->x, frames, t->harmonic_out);
    apply_rows(t, &t->noise, w->x, frames, t->noise_out);
    t->profile.acoustic = now(t) - at;

    const chibi_tts_debug_t *d = &t->debug;
    struct { float *to; const float *from; int n; } stages[] = {
        { d->hidden, w->hidden, n * channels }, { d->predicted, w->predicted, n * 2 },
        { d->prosody, w->prosody, frames * 3 }, { d->f0, t->f0, frames }, { d->acoustic, w->x, frames * channels },
    };
    for (int i = 0; i < 5; i++) {
        if (stages[i].to) {
            memcpy(stages[i].to, stages[i].from, stages[i].n * sizeof(float));
        }
    }
    if (d->vocoder_f0) {
        memcpy(t->f0, d->vocoder_f0, frames * sizeof(float));
    }
    t->frames = frames;
    vocoder_input_t in = {
        .harmonic = t->harmonic_out, .noise = t->noise_out, .f0 = t->f0, .frames = frames,
        .lead = t->flags[ids[0]] & SYMBOL_EDGE ? w->durations[0] : 0,
        .trail = t->flags[ids[n - 1]] & SYMBOL_EDGE ? w->durations[n - 1] : 0,
        .phase_depth = t->phase_noise[o->voice], .seed = o->seed,
        .white = d->white, .phase_white = d->phase_white,
    };
    start = now(t);
    vocoder_begin(t->vocoder, &in);
    t->profile.vocoder = now(t) - start;
    return CHIBI_OK;
}

int chibi_tts_begin(chibi_tts_t *t, const uint8_t *ids, const uint8_t *pitch, int n, const chibi_tts_options_t *o)
{
    drop_utterance(t);
    memset(&t->profile, 0, sizeof t->profile);
    if (n < 1 || n > (int)t->c->max_tokens || o->voice < 0 || o->voice >= t->n_voices ||
        !(o->speed >= 0.25f && o->speed <= 4.f) || !(o->pitch_range >= 0 && o->pitch_range <= 3.f) ||
        !(fabsf(o->pitch_shift) <= 4.f)) {
        return CHIBI_BAD_INPUT;
    }
    for (int i = 0; i < n; i++) {
        if (ids[i] >= t->symbols || pitch[i] >= t->pitch_values) {
            return CHIBI_BAD_INPUT;
        }
    }
    work_t w = { 0 };
    chibi_err_t err = networks(t, &w, ids, pitch, n, o);
    void *all[] = { w.hidden, w.predicted, w.x, w.melody, w.prosody, w.durations, w.vowel };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        t->port->free(all[i]);
    }
    if (err != CHIBI_OK) {
        drop_utterance(t);
        return err;
    }
    return t->frames;
}

int chibi_tts_step(chibi_tts_t *t, int16_t *pcm, int frames)
{
    int left = t->frames - t->put, n = frames < left ? frames : left;
    int64_t start = now(t);
    float *out = t->scratch[0].narrow;      /* a frame is shorter than a chunk of rows */
    for (int f = 0; f < n; f++) {
        vocoder_frame(t->vocoder, out);
        if (t->debug.audio) {
            memcpy(t->debug.audio + t->put * CHIBI_TTS_HOP, out, CHIBI_TTS_HOP * sizeof *out);
        }
        for (int i = 0; i < CHIBI_TTS_HOP; i++) {
            *pcm++ = (int16_t)nearest(clampf(out[i] * 32767.f, -32768.f, 32767.f));
        }
        t->put++;
    }
    t->profile.vocoder += now(t) - start;
    return n * CHIBI_TTS_HOP;
}
