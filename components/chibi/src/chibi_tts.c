/* The voice model, after crates/tts/src/model.rs of chibi-runtime (Apache-2.0). Differences: the attention works on
 * 16-bit integers, frames go through the layers a few at a time, and the vocoder streams. */
#include "chibi_tts.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chibi_debug.h"
#include "chibi_file.h"
#include "chibi_kernels.h"
#include "chibi_nn.h"
#include "chibi_math.h"
#include "chibi_vocoder.h"

#define TAPS 3                  /* of the duration predictor's convolutions */
#define GELU_REACH 5            /* the table goes from -5 to 5 */
#define GELU_STEPS 64           /* a unit */
#define LAYERS_MAX 8

typedef struct {
    norm_t norm1, norm2;
    attention_t attention;
    matrix_t expand, project;
    const float *depthwise, *depthwise_bias;    /* [kernel, channels] */
} block_t;

typedef struct {
    block_t blocks[LAYERS_MAX];
    int layers;
    norm_t norm;
} stack_t;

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
    nn_t nn;
    float *gelu;                /* [2 * GELU_REACH * GELU_STEPS, 2]: a value and the step to the next */
    vocoder_t *vocoder;
    /* The utterance */
    float *harmonic_out, *noise_out, *f0;
    int frames, put;
    float gain;
    chibi_tts_profile_t profile;
    chibi_tts_debug_t debug;
};

static int64_t now(const chibi_tts_t *t)
{
    return t->port->now_us ? t->port->now_us() : 0;
}

/* ---- The file ---- */

static stack_t stack(reader_t *r, const char *name, int layers, const config_t *c)
{
    stack_t s = { .layers = layers };
    char at[48], full[64];
    for (int i = 0; i < layers; i++) {
        block_t *b = &s.blocks[i];
#define PART(part) (snprintf(at, sizeof at, "%s.blocks.%d.%s", name, i, part), at)
        b->norm1 = nn_norm(r, PART("norm1"), c->channels);
        b->attention.qkv = nn_matrix(r, PART("attention.qkv"), c->channels, 3 * c->channels, true);
        b->attention.out = nn_matrix(r, PART("attention.out"), c->channels, c->channels, true);
        b->norm2 = nn_norm(r, PART("norm2"), c->channels);
        snprintf(full, sizeof full, "%s.weight", PART("depthwise"));
        b->depthwise = nn_floats(r, full, c->kernel, c->channels);
        snprintf(full, sizeof full, "%s.bias", at);
        b->depthwise_bias = nn_floats(r, full, 1, c->channels);
        b->expand = nn_matrix(r, PART("expand"), c->channels, c->feedforward, true);
        b->project = nn_matrix(r, PART("project"), c->feedforward, c->channels, true);
#undef PART
    }
    snprintf(at, sizeof at, "%s.norm", name);
    s.norm = nn_norm(r, at, c->channels);
    return s;
}

/* At most 4096 rows: the attention sums products of 32767 and KERNEL_QK_MAX over them in 40 bits. */
static bool config_ok(const config_t *c)
{
    return c->channels && c->channels % 16 == 0 && c->channels <= 1024 && c->heads && c->heads <= NN_HEADS_MAX &&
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
    t->tokens = nn_find(&r, "tokens.weight", TENSOR_F32, 0, channels, &e);
    t->symbols = e ? e->rows : 0;
    t->stress = nn_find(&r, "stress.weight", TENSOR_F32, 0, channels, &e);
    t->pitch_values = e ? e->rows : 0;
    t->voices = nn_find(&r, "voices.weight", TENSOR_F32, 0, channels, &e);
    t->n_voices = e ? e->rows : 0;
    t->frame_voices = nn_floats(&r, "frame_voices.weight", t->n_voices, channels);
    t->phase_noise = nn_floats(&r, "phase_noise", 1, t->n_voices);
    t->flags = nn_find(&r, "symbol_flags", TENSOR_BYTES, 1, t->symbols, NULL);
    t->encoder = stack(&r, "encoder", c->encoder_layers, c);
    t->prosody_stack = stack(&r, "prosody", c->prosody_layers, c);
    t->acoustic_stack = stack(&r, "acoustic", c->acoustic_layers, c);
    t->conv1 = nn_matrix(&r, "duration.conv1", TAPS * channels, predictor, true);
    t->duration_norm1 = nn_norm(&r, "duration.norm1", predictor);
    t->conv2 = nn_matrix(&r, "duration.conv2", TAPS * predictor, predictor, true);
    t->duration_norm2 = nn_norm(&r, "duration.norm2", predictor);
    t->duration_out = nn_matrix(&r, "duration.out", predictor, 2, true);
    t->frame_position = nn_matrix(&r, "frame_position", 3, channels, true);
    t->prosody_head = nn_matrix(&r, "prosody_head", channels, 3, true);
    t->prosody_projection = nn_matrix(&r, "prosody_projection", 3, channels, true);
    t->harmonic = nn_matrix(&r, "vocoder.harmonic", channels, c->cep_causal + c->cep_anti + c->hop / c->synth_hop, true);
    t->noise = nn_matrix(&r, "vocoder.noise", channels, c->noise_cep + c->hop / c->noise_hop, true);
    if (r.bad) {
        port->free(t);
        return CHIBI_BAD_FILE;
    }
    t->gelu = port->alloc(4 * GELU_REACH * GELU_STEPS * sizeof(float), true);
    bool ok = (t->vocoder = vocoder_new(c, port)) != NULL && t->gelu;
    if (t->gelu) {
        gelu_table(t->gelu);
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

/* The feed-forward half of a block, shared by its jobs */
typedef struct {
    chibi_tts_t *t;
    const block_t *b;
    float *x, *y;               /* [rows, channels]; y is x normalized */
    int rows;
} feed_t;

/* The depthwise convolution and the feed-forward layer, added to x */
static void feed_job(void *arg, int worker, int i)
{
    feed_t *l = arg;
    scratch_t *s = &l->t->nn.scratch[worker];
    int channels = l->t->c->channels, kernel = l->t->c->kernel, first = i * NN_CHUNK, rows = nn_chunk_rows(l->rows, i);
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
    int channels = t->c->channels, width = channels / t->c->heads;
    float *y = port->alloc(rows * channels * sizeof(float), false);
    rotary_t rotary = { .cos = port->alloc(rows * width * sizeof(float), false) };
    bool ok = y && rotary.cos;
    if (ok) {
        rotary.sin = rotary.cos + rows * width / 2;
        for (int j = 0; j < width / 2; j++) {
            float inverse = 1.f / powf(10000.f, (float)(2 * j) / width);
            for (int r = 0; r < rows; r++) {
                fast_sincos(r * inverse, &rotary.sin[r * width / 2 + j], &rotary.cos[r * width / 2 + j]);
            }
        }
        for (int i = 0; ok && i < stack->layers; i++) {
            const block_t *b = &stack->blocks[i];
            feed_t feed = { t, b, x, y, rows };
            ok = nn_attention(&t->nn, &b->attention, &b->norm1, x, rows, NULL, 0, &rotary, &b->norm2, y);
            if (ok) {
                port->parallel(feed_job, &feed, nn_chunks(rows));
            }
        }
        for (int r = 0; r < rows; r++) {
            nn_normalize(&stack->norm, x + r * channels, x + r * channels);
        }
    }
    port->free(y);
    port->free(rotary.cos);
    return ok;
}

/* A convolution over TAPS rows, its activation and its norm */
static void convolve(chibi_tts_t *t, const matrix_t *m, const norm_t *norm, const float *x, int rows, float *y)
{
    scratch_t *s = &t->nn.scratch[0];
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
        nn_normalize(norm, line, line);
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
        nn_apply(&t->nn, &t->duration_out, b, n, out);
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
            matrix_apply(&t->frame_position, place, 1, line, t->nn.scratch[0].q, t->nn.scratch[0].scales);
            for (int j = 0; j < channels; j++) {
                line[j] += w->hidden[i * channels + j] + voice[j];
            }
            w->vowel[f] = t->flags[ids[i]] & SYMBOL_VOWEL;
        }
    }
    if (!run_stack(t, &t->prosody_stack, melody, frames)) {
        return CHIBI_NO_MEMORY;
    }
    nn_apply(&t->nn, &t->prosody_head, melody, frames, w->prosody);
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
        matrix_apply(&t->prosody_projection, told, 1, line, t->nn.scratch[0].q, t->nn.scratch[0].scales);
        for (int j = 0; j < channels; j++) {
            line[j] += melody[f * channels + j];
        }
    }
    at = now(t);
    t->profile.prosody = at - start;
    if (!run_stack(t, &t->acoustic_stack, w->x, frames)) {
        return CHIBI_NO_MEMORY;
    }
    nn_apply(&t->nn, &t->harmonic, w->x, frames, t->harmonic_out);
    nn_apply(&t->nn, &t->noise, w->x, frames, t->noise_out);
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
    t->gain = o->gain;
    t->profile.vocoder = now(t) - start;
    return CHIBI_OK;
}

int chibi_tts_begin(chibi_tts_t *t, const uint8_t *ids, const uint8_t *pitch, int n, const chibi_tts_options_t *o)
{
    drop_utterance(t);
    memset(&t->profile, 0, sizeof t->profile);
    if (n < 1 || n > (int)t->c->max_tokens || o->voice < 0 || o->voice >= t->n_voices ||
        !(o->speed >= 0.25f && o->speed <= 4.f) || !(o->pitch_range >= 0 && o->pitch_range <= 3.f) ||
        !(fabsf(o->pitch_shift) <= 4.f) || !(o->gain >= 0 && o->gain <= 1.f)) {
        return CHIBI_BAD_INPUT;
    }
    for (int i = 0; i < n; i++) {
        if (ids[i] >= t->symbols || pitch[i] >= t->pitch_values) {
            return CHIBI_BAD_INPUT;
        }
    }
    work_t w = { 0 };
    int widest = t->c->feedforward > 3 * t->c->channels ? t->c->feedforward : 3 * t->c->channels;
    chibi_err_t err = CHIBI_NO_MEMORY;
    if (nn_begin(&t->nn, t->port, t->c->channels, t->c->heads, widest)) {
        err = networks(t, &w, ids, pitch, n, o);
        t->profile.attention = t->nn.attention_us;
    }
    nn_end(&t->nn);
    void *all[] = { w.hidden, w.predicted, w.x, w.melody, w.prosody, w.durations, w.vowel };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        t->port->free(all[i]);
    }
    if (err != CHIBI_OK) {
        drop_utterance(t);
        return err == CHIBI_NO_MEMORY ? nn_failure(t->port) : err;
    }
    return t->frames;
}

int chibi_tts_step(chibi_tts_t *t, int16_t *pcm, int frames)
{
    int left = t->frames - t->put, n = frames < left ? frames : left;
    int64_t start = now(t);
    float out[CHIBI_TTS_HOP];
    for (int f = 0; f < n; f++) {
        vocoder_frame(t->vocoder, out);
        if (t->debug.audio) {
            memcpy(t->debug.audio + t->put * CHIBI_TTS_HOP, out, sizeof out);
        }
        for (int i = 0; i < CHIBI_TTS_HOP; i++) {
            *pcm++ = (int16_t)nearest(clampf(out[i] * t->gain * 32767.f, -32768.f, 32767.f));
        }
        t->put++;
    }
    t->profile.vocoder += now(t) - start;
    return n * CHIBI_TTS_HOP;
}
