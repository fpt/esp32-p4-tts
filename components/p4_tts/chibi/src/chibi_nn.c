#include "chibi_nn.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chibi_math.h"

#define TILE 64                 /* keys a chunk of queries goes over at a time: 6-8 KB, for the L1 cache */
#define HEAD_MAX 128            /* a head's channels */

const void *nn_find(reader_t *r, const char *name, int kind, int rows, int columns, const file_tensor_t **entry)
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

const float *nn_floats(reader_t *r, const char *name, int rows, int columns)
{
    return nn_find(r, name, TENSOR_F32, rows, columns, NULL);
}

matrix_t nn_matrix(reader_t *r, const char *name, int inputs, int outputs, bool bias)
{
    char full[64];
    const file_tensor_t *e = NULL;
    matrix_t m = { .outputs = outputs, .inputs = inputs, .stride = ALIGN16(inputs) };
    snprintf(full, sizeof full, "%s.weight", name);
    const void *data = nn_find(r, full, -1, outputs, inputs, &e);
    if (!data || e->kind == TENSOR_BYTES) {
        r->bad = true;
    } else if (e->kind == TENSOR_F32) {
        m.f32 = data;
    } else {
        m.q8 = data;
        m.scale = (const float *)(m.q8 + outputs * m.stride);
    }
    if (bias) {
        snprintf(full, sizeof full, "%s.bias", name);
        m.bias = nn_floats(r, full, 1, outputs);
    }
    return m;
}

norm_t nn_norm(reader_t *r, const char *name, int width)
{
    char full[64];
    norm_t n = { .width = width };
    snprintf(full, sizeof full, "%s.weight", name);
    n.w = nn_floats(r, full, 1, width);
    snprintf(full, sizeof full, "%s.bias", name);
    n.b = nn_floats(r, full, 1, width);
    return n;
}

matrix_t nn_outputs(const matrix_t *m, int first, int count)
{
    matrix_t part = *m;
    part.outputs = count;
    part.f32 = m->f32 ? m->f32 + first * m->inputs : NULL;
    part.q8 = m->q8 ? m->q8 + first * m->stride : NULL;
    part.scale = m->scale ? m->scale + first : NULL;
    part.bias = m->bias ? m->bias + first : NULL;
    return part;
}

bool nn_begin(nn_t *nn, const chibi_port_t *port, int channels, int heads, int widest)
{
    *nn = (nn_t){ .port = port, .channels = channels, .heads = heads };
    bool ok = true;
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        scratch_t *s = &nn->scratch[w];
        s->wide = port->alloc(NN_CHUNK * widest * sizeof(float), true);
        s->narrow = port->alloc(NN_CHUNK * channels * sizeof(float), true);
        s->q = port->alloc(NN_CHUNK * ALIGN16(widest) * sizeof(int16_t), true);
        ok = ok && s->wide && s->narrow && s->q;
    }
    return ok;
}

void nn_end(nn_t *nn)
{
    for (int w = 0; w < CHIBI_WORKERS && nn->port; w++) {
        nn->port->free(nn->scratch[w].wide);
        nn->port->free(nn->scratch[w].narrow);
        nn->port->free(nn->scratch[w].q);
    }
    nn->port = NULL;
}

chibi_err_t nn_failure(const chibi_port_t *port)
{
    return port->cancelled && port->cancelled() ? CHIBI_CANCELLED : CHIBI_NO_MEMORY;
}

void nn_normalize(const norm_t *norm, const float *x, float *y)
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

typedef struct {
    nn_t *nn;
    const matrix_t *m;
    const float *x;
    float *y;
    int rows;
} apply_t;

static void apply_job(void *arg, int worker, int i)
{
    const apply_t *a = arg;
    scratch_t *s = &a->nn->scratch[worker];
    int first = i * NN_CHUNK;
    matrix_apply(a->m, a->x + first * a->m->inputs, nn_chunk_rows(a->rows, i), a->y + first * a->m->outputs, s->q,
                 s->scales);
}

void nn_apply(nn_t *nn, const matrix_t *m, const float *x, int rows, float *y)
{
    apply_t a = { nn, m, x, y, rows };
    nn->port->parallel(apply_job, &a, nn_chunks(rows));
}

/* ---- Attention: `n` queries over `m` keys and values, in 16-bit integers with a scale a row and head ---- */

typedef struct {
    nn_t *nn;
    const attention_t *a;
    matrix_t q_part, kv_part;   /* for attending to a memory */
    const norm_t *norm, *after_norm;
    const rotary_t *rotary;
    const float *memory;
    float *x, *after;
    int n, m, stride;           /* stride: m, padded for the products over them */
    int16_t *q, *k;             /* [heads, n or m, width] */
    int16_t *v;                 /* [heads, width, stride] */
    float *q_scale, *k_scale, *v_scale;     /* [heads, n or m] */
    int16_t *v_ratio;           /* [heads, m], v_scale as a part of v_most in 1/32767 */
    float v_most[NN_HEADS_MAX];
} job_t;

static void rotate(const rotary_t *rotary, int row, float *x, int width)
{
    const float *cos = rotary->cos + row * width / 2, *sin = rotary->sin + row * width / 2;
    for (int j = 0; j < width / 2; j++) {
        float a = x[2 * j], b = x[2 * j + 1];
        x[2 * j] = a * cos[j] - b * sin[j];
        x[2 * j + 1] = a * sin[j] + b * cos[j];
    }
}

static void put_queries(job_t *l, int row, float *q)
{
    int heads = l->nn->heads, width = l->nn->channels / heads;
    for (int h = 0; h < heads; h++) {
        int at = h * l->n + row;
        if (l->rotary) {
            rotate(l->rotary, row, q + h * width, width);
        }
        l->q_scale[at] = quantize_s16(q + h * width, l->q + at * width, width, KERNEL_QK_MAX);
    }
}

static void put_keys_values(job_t *l, int row, float *kv)
{
    int channels = l->nn->channels, heads = l->nn->heads, width = channels / heads;
    for (int h = 0; h < heads; h++) {
        int at = h * l->m + row;
        int16_t line[HEAD_MAX];
        if (l->rotary) {
            rotate(l->rotary, row, kv + h * width, width);
        }
        l->k_scale[at] = quantize_s16(kv + h * width, l->k + at * width, width, KERNEL_QK_MAX);
        l->v_scale[at] = quantize_s16(kv + channels + h * width, line, width, KERNEL_QK_MAX);
        int16_t *column = l->v + h * width * l->stride + row;
        for (int j = 0; j < width; j++) {
            column[j * l->stride] = line[j];
        }
    }
}

static void project_job(void *arg, int worker, int i)
{
    job_t *l = arg;
    scratch_t *s = &l->nn->scratch[worker];
    int channels = l->nn->channels, first = i * NN_CHUNK, rows = nn_chunk_rows(l->n, i);
    const matrix_t *w = l->memory ? &l->q_part : &l->a->qkv;
    for (int r = 0; r < rows; r++) {
        nn_normalize(l->norm, l->x + (first + r) * channels, s->narrow + r * channels);
    }
    matrix_apply(w, s->narrow, rows, s->wide, s->q, s->scales);
    for (int r = 0; r < rows; r++) {
        float *q = s->wide + r * w->outputs;
        put_queries(l, first + r, q);
        if (!l->memory) {
            put_keys_values(l, first + r, q + channels);
        }
    }
}

static void memory_job(void *arg, int worker, int i)
{
    job_t *l = arg;
    scratch_t *s = &l->nn->scratch[worker];
    int first = i * NN_CHUNK, rows = nn_chunk_rows(l->m, i);
    matrix_apply(&l->kv_part, l->memory + first * l->nn->channels, rows, s->wide, s->q, s->scales);
    for (int r = 0; r < rows; r++) {
        put_keys_values(l, first + r, s->wide + r * l->kv_part.outputs);
    }
}

static void attend_job(void *arg, int worker, int i)
{
    job_t *l = arg;
    scratch_t *s = &l->nn->scratch[worker];
    int channels = l->nn->channels, heads = l->nn->heads, width = channels / heads;
    int first = i * NN_CHUNK, rows = nn_chunk_rows(l->n, i), all = l->m;
    float root = 1.f / sqrtf(width);
    for (int r = 0; r < rows; r++) {
        memset(s->weights + r * l->stride + all, 0, (l->stride - all) * sizeof *s->weights);
    }
    /* Keys and values are in PSRAM: each part is read once for the whole chunk of queries. */
    for (int h = 0; h < heads; h++) {
        const int16_t *queries = l->q + (h * l->n + first) * width, *keys = l->k + h * all * width;
        const int16_t *values = l->v + h * width * l->stride;
        const float *q_scale = l->q_scale + h * l->n + first, *k_scale = l->k_scale + h * all;
        const int16_t *v_ratio = l->v_ratio + h * all;
        float top[NN_CHUNK], out[NN_CHUNK];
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
    matrix_apply(&l->a->out, s->narrow, rows, s->wide, s->q, s->scales);
    for (int r = 0; r < rows; r++) {
        float *x = l->x + (first + r) * channels, *add = s->wide + r * channels;
        for (int j = 0; j < channels; j++) {
            x[j] += add[j];
        }
        if (l->after) {
            nn_normalize(l->after_norm, x, l->after + (first + r) * channels);
        }
    }
}

bool nn_attention(nn_t *nn, const attention_t *a, const norm_t *norm, float *x, int n, const float *memory, int m,
                  const rotary_t *rotary, const norm_t *after_norm, float *after)
{
    const chibi_port_t *port = nn->port;
    if (port->cancelled && port->cancelled()) {
        return false;
    }
    int channels = nn->channels, heads = nn->heads;
    m = memory ? m : n;
    job_t l = { .nn = nn, .a = a, .norm = norm, .after_norm = after_norm, .rotary = rotary, .memory = memory, .x = x,
                .after = after, .n = n, .m = m, .stride = ALIGN16(m) };
    l.q = port->alloc(n * channels * sizeof(int16_t), false);
    l.k = port->alloc((m * channels + 16) * sizeof(int16_t), false);        /* dot_rows_s16 reads on */
    l.v = port->alloc(l.stride * channels * sizeof(int16_t), false);
    l.q_scale = port->alloc(heads * (n + 2 * m) * sizeof(float), false);
    l.v_ratio = port->alloc(heads * m * sizeof(int16_t), false);
    bool ok = l.q && l.k && l.v && l.q_scale && l.v_ratio;
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        scratch_t *s = &nn->scratch[w];
        s->scores = port->alloc(NN_CHUNK * m * sizeof(float), true);
        s->weights = port->alloc(NN_CHUNK * l.stride * sizeof(int16_t), true);
        ok = ok && s->scores && s->weights;
    }
    if (ok) {
        l.k_scale = l.q_scale + heads * n;
        l.v_scale = l.k_scale + heads * m;
        for (int j = 0; j < channels; j++) {
            memset(l.v + j * l.stride + m, 0, (l.stride - m) * sizeof *l.v);
        }
        if (memory) {
            l.q_part = nn_outputs(&a->qkv, 0, channels);
            l.kv_part = nn_outputs(&a->qkv, channels, 2 * channels);
            port->parallel(memory_job, &l, nn_chunks(m));
        }
        port->parallel(project_job, &l, nn_chunks(n));
        for (int h = 0; h < heads; h++) {
            l.v_most[h] = quantize_s16(l.v_scale + h * m, l.v_ratio + h * m, m, 32767) * 32767.f;
        }
        int64_t start = port->now_us ? port->now_us() : 0;
        port->parallel(attend_job, &l, nn_chunks(n));
        nn->attention_us += port->now_us ? port->now_us() - start : 0;
    }
    for (int w = 0; w < CHIBI_WORKERS; w++) {
        port->free(nn->scratch[w].scores);
        port->free(nn->scratch[w].weights);
    }
    port->free(l.q);
    port->free(l.k);
    port->free(l.v);
    port->free(l.q_scale);
    port->free(l.v_ratio);
    return ok;
}
