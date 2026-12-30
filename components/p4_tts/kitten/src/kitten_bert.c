/* PL-BERT: 12 passes of one ALBERT layer, in 16-bit integers with int8 weights. The scales are the converter's. */
#include <math.h>
#include <string.h>

#include "chibi_math.h"
#include "kitten_internal.h"

#define PASSES 12
#define CHUNK 32                    /* tokens at once after the attention */
#define TILE_ROWS 16                /* outputs and tokens done together, to stay in the L1 cache: 64 KB for both cores */
#define TILE_TOKENS 8

typedef struct {
    const kitten_tts_t *t;
    const bert_tables_t *b;
    int n, stride, head;            /* stride: n, padded for the products over the tokens */
    int16_t *x, *a;                 /* [n, 384]: the hidden states, the attention's result */
    int16_t *q, *k, *v;             /* of one head: [n, 64] twice, [64, stride] */
    int16_t *d, *f;                 /* [CHUNK, 384], [CHUNK, 1024] */
    int16_t *scores[CHIBI_WORKERS], *weights[CHIBI_WORKERS], *line[CHIBI_WORKERS];
    /* A dense layer: */
    const int16_t *in;
    const int8_t *w;
    const output_t *out;
    int16_t *to;
    int rows, inputs, tokens, next, step;   /* next: values from an output to the next; step: from a token to the next */
    int which, tile;
} job_t;

static void dense_job(void *arg, int worker, int i)
{
    const job_t *l = arg;
    (void)worker;
    int first = i * l->tile, last = first + l->tile < l->rows ? first + l->tile : l->rows;
    for (int at = 0; at < l->tokens; at += TILE_TOKENS) {
        int count = l->tokens - at < TILE_TOKENS ? l->tokens - at : TILE_TOKENS;
        for (int r = first; r < last; r++) {
            kt_dense(l->in + at * l->inputs, l->w + r * l->inputs, l->out + r, l->to + r * l->next + at * l->step, count,
                         l->step, l->inputs);
        }
    }
}

static void dense(job_t *l, const int16_t *x, int *row, const int8_t **w, int rows, int inputs, int tokens, int16_t *to,
                  int next, int step)
{
    l->in = x;
    l->w = *w;
    l->out = l->b->out + *row;
    l->to = to;
    l->rows = rows;
    l->inputs = inputs;
    l->tokens = tokens;
    l->next = next;
    l->step = step;
    l->tile = inputs > BERT_WIDTH ? TILE_ROWS / 2 : TILE_ROWS;
    l->t->port.parallel(dense_job, l, (rows + l->tile - 1) / l->tile);
    *row += rows;
    *w += rows * inputs;
}

static void attend_job(void *arg, int worker, int i)
{
    const job_t *l = arg;
    int16_t *scores = l->scores[worker], *weights = l->weights[worker];
    int h = l->head, last = (i + 1) * TILE_TOKENS < l->n ? (i + 1) * TILE_TOKENS : l->n;
    for (int row = i * TILE_TOKENS; row < last; row++) {
        for (int u = l->n; u < l->stride; u++) {
            scores[u] = -32768;
        }
        int top = kt_scores(l->q + row * BERT_HEAD, l->k, l->n, scores, l->b->score_shift[h]);
        int total = kt_exp(scores, weights, l->stride / 8, &l->b->exp[h], top, l->b->exp_shift[h]);
        kt_mix(weights, l->v, l->stride / 16, l->a + row * BERT_WIDTH + h * BERT_HEAD,
                   (int)(l->b->mix[h] / (float)total));
    }
}

/* x = norm(x + d) */
static void norm_job(void *arg, int worker, int i)
{
    const job_t *l = arg;
    const bert_tables_t *b = l->b;
    int16_t *x = l->to + i * BERT_WIDTH, *line = l->line[worker];
    sums_t s;
    kt_sum(x, l->d + i * BERT_WIDTH, line, BERT_WIDTH / 8, b->residual[l->which], &s);
    float mean = s.sum * (1.f / BERT_WIDTH);
    float variance = (float)(int32_t)((uint32_t)s.high << 24 | s.low >> 8) * (256.f / BERT_WIDTH) - mean * mean;
    float r = (float)(1 << b->z_bits) / sqrtf(variance > 1.f ? variance : 1.f);
    int shift = 0;
    for (; shift < 15 && r < 16383.f; shift++) {
        r *= 2.f;
    }
    int16_t mean_scale[16] __attribute__((aligned(16)));
    for (int j = 0; j < 8; j++) {
        mean_scale[j] = (int16_t)nearest(mean);
        mean_scale[8 + j] = r < 32767.f ? (int16_t)r : 32767;
    }
    kt_norm(line, x, b->norm[l->which], BERT_WIDTH / 8, mean_scale, shift, b->norm_shift[l->which]);
}

static void gelu_job(void *arg, int worker, int i)
{
    const job_t *l = arg;
    (void)worker;
    kt_gelu(l->f + i * BERT_INNER, BERT_INNER / 8, &l->b->gelu, l->b->gelu_shift);
}

static void pass(job_t *l, const int8_t *weights)
{
    void (*parallel)(void (*)(void *, int, int), void *, int) = l->t->port.parallel;
    int row = 0;
    const int8_t *w = weights;
    for (l->head = 0; l->head < BERT_HEADS; l->head++) {
        dense(l, l->x, &row, &w, BERT_HEAD, BERT_WIDTH, l->n, l->q, 1, BERT_HEAD);
        dense(l, l->x, &row, &w, BERT_HEAD, BERT_WIDTH, l->n, l->k, 1, BERT_HEAD);
        dense(l, l->x, &row, &w, BERT_HEAD, BERT_WIDTH, l->n, l->v, l->stride, 1);
        parallel(attend_job, l, (l->n + TILE_TOKENS - 1) / TILE_TOKENS);
    }
    for (int from = 0; from < l->n; from += CHUNK) {
        int count = l->n - from < CHUNK ? l->n - from : CHUNK, r = row;
        const int8_t *next = w;
        int16_t *x = l->x + from * BERT_WIDTH;
        dense(l, l->a + from * BERT_WIDTH, &r, &next, BERT_WIDTH, BERT_WIDTH, count, l->d, 1, BERT_WIDTH);
        l->which = 0;
        l->to = x;
        parallel(norm_job, l, count);
        dense(l, x, &r, &next, BERT_INNER, BERT_WIDTH, count, l->f, 1, BERT_INNER);
        parallel(gelu_job, l, count);
        dense(l, l->f, &r, &next, BERT_WIDTH, BERT_INNER, count, l->d, 1, BERT_WIDTH);
        l->which = 1;
        l->to = x;
        parallel(norm_job, l, count);
    }
}

/* The embeddings, 384 wide, in the scale of the hidden states */
static bool embed(const kitten_tts_t *t, const uint8_t *ids, int n, float scale, int16_t *x)
{
    enum { E = 128 };
    const float *word = kt_floats(t, "bert.embeddings.", "word"), *position = kt_floats(t, "bert.embeddings.", "position");
    const float *gamma = kt_floats(t, "bert.embeddings.", "LayerNorm.weight");
    const float *beta = kt_floats(t, "bert.embeddings.", "LayerNorm.bias");
    matrix_t input = kt_matrix(t, "bert.input", "");
    float *e = t->port.alloc(n * (E + BERT_WIDTH) * sizeof *e, false);
    if (!e) {
        return false;
    }
    float *y = e + n * E;
    for (int i = 0; i < n; i++) {
        float *row = e + i * E, mean = 0, square = 0;
        for (int j = 0; j < E; j++) {
            row[j] = word[ids[i] * E + j] + position[i * E + j];
            mean += row[j] * (1.f / E);
            square += row[j] * row[j] * (1.f / E);
        }
        float r = 1.f / sqrtf(square - mean * mean + 1e-12f);
        for (int j = 0; j < E; j++) {
            row[j] = (row[j] - mean) * r * gamma[j] + beta[j];
        }
    }
    bool ok = kt_apply(t, &input, e, n, y);
    for (int i = 0; ok && i < n * BERT_WIDTH; i++) {
        x[i] = (int16_t)nearest(clampf(y[i] * (1.f / scale), -32767.f, 32767.f));
    }
    t->port.free(e);
    return ok;
}

chibi_err_t kt_bert(const kitten_tts_t *t, const uint8_t *ids, int n, int16_t *x)
{
    const chibi_port_t *port = &t->port;
    const int8_t *weights = kt_data(t, "bert.weights", NULL, NULL);
    job_t l = { .t = t, .b = kt_data(t, "bert.tables", NULL, NULL), .n = n, .stride = (n + 15) & ~15, .x = x };
    if (!embed(t, ids, n, l.b->scale, x)) {
        return CHIBI_NO_MEMORY;
    }
    /* The smallest and busiest first: they get what internal RAM there is. Loads run 32 bytes past the end. */
    enum { SPARE = 16 };
    void **all[] = { (void **)&l.scores[0], (void **)&l.scores[1], (void **)&l.weights[0], (void **)&l.weights[1],
                     (void **)&l.line[0], (void **)&l.line[1], (void **)&l.q, (void **)&l.k, (void **)&l.v,
                     (void **)&l.d, (void **)&l.f, (void **)&l.a };
    const int size[] = { l.stride, l.stride, l.stride, l.stride, BERT_WIDTH, BERT_WIDTH, n * BERT_HEAD, n * BERT_HEAD,
                         l.stride * BERT_HEAD, CHUNK * BERT_WIDTH, CHUNK * BERT_INNER, n * BERT_WIDTH };
    chibi_err_t err = CHIBI_OK;
    for (int i = 0; i < 12; i++) {
        *all[i] = port->alloc((size[i] + SPARE) * sizeof(int16_t), true);
        err = *all[i] ? err : CHIBI_NO_MEMORY;
    }
    if (err == CHIBI_OK) {
        memset(l.v, 0, l.stride * BERT_HEAD * sizeof *l.v);
        for (int i = 0; i < PASSES && err == CHIBI_OK; i++) {
            pass(&l, weights);
            err = kt_cancelled(t) ? CHIBI_CANCELLED : CHIBI_OK;
        }
    }
    for (int i = 0; i < 12; i++) {
        port->free(*all[i]);
    }
    return err;
}
