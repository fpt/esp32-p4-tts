/* What both networks are made of: the file's tensors, layer norms, matrices and attention. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chibi_file.h"
#include "chibi_kernels.h"
#include "chibi_tts.h"

#define NN_CHUNK 8              /* rows that go through a layer together */
#define NN_HEADS_MAX 4
#define NN_HEAD_MAX 128         /* a head's channels */
#define ALIGN16(n) (((n) + 15) & ~15)

/* ---- The file ---- */

typedef struct {
    const uint8_t *file;
    size_t size;
    const file_tensor_t *table;
    int tensors;
    bool bad;                   /* something was missing or of another shape */
} reader_t;

/* The tensor's data; rows, columns 0 and kind -1 are any. */
const void *nn_find(reader_t *r, const char *name, int kind, int rows, int columns, const file_tensor_t **entry);
const float *nn_floats(reader_t *r, const char *name, int rows, int columns);

typedef struct {
    const float *w, *b;
    int width;
} norm_t;

/* `name`.weight and .bias; `bias` false: there is none. */
matrix_t nn_matrix(reader_t *r, const char *name, int inputs, int outputs, bool bias);
norm_t nn_norm(reader_t *r, const char *name, int width);
/* The matrix that gives outputs first to first + count */
matrix_t nn_outputs(const matrix_t *m, int first, int count);

/* ---- Layers ---- */

/* A worker's buffers, in internal RAM if there is any */
typedef struct {
    float *wide;                /* [NN_CHUNK, widest] */
    float *narrow;              /* [NN_CHUNK, channels] */
    int16_t *q;                 /* [NN_CHUNK, widest] */
    float scales[NN_CHUNK];
    float *scores;              /* [NN_CHUNK, keys], during an attention */
    int16_t *weights;           /* the same */
} scratch_t;

typedef struct {
    const chibi_port_t *port;
    int channels, heads;
    scratch_t scratch[CHIBI_WORKERS];
    int64_t attention_us;
} nn_t;

/* Whether attention works with that many: for checking a model file */
static inline bool nn_shape_ok(uint32_t channels, uint32_t heads)
{
    return channels && heads && heads <= NN_HEADS_MAX && channels % (heads * 16) == 0 && channels / heads <= NN_HEAD_MAX;
}

/* Buffers for matrices of up to `widest` inputs, and of up to `widest` outputs where a layer keeps them. Held only while
 * a network runs. False without memory; nn_end() in any case. */
bool nn_begin(nn_t *nn, const chibi_port_t *port, int channels, int heads, int widest);
void nn_end(nn_t *nn);

typedef struct {
    matrix_t qkv;               /* [3 * channels, channels] */
    matrix_t out;
} attention_t;

typedef struct {
    float *cos, *sin;           /* rotary positions, [rows, width / 2] */
} rotary_t;

/* A layer returns false without memory, or when the caller cancelled: this is which. */
chibi_err_t nn_failure(const chibi_port_t *port);

/* x[n, channels] += attention(norm(x)) over itself or over memory[m, channels]. `rotary` may be NULL. With `after`, also
 * after = after_norm(x). */
bool nn_attention(nn_t *nn, const attention_t *a, const norm_t *norm, float *x, int n, const float *memory, int m,
                  const rotary_t *rotary, const norm_t *after_norm, float *after);

void nn_normalize(const norm_t *norm, const float *x, float *y);
/* y = matrix(x) on many rows, on both cores */
void nn_apply(nn_t *nn, const matrix_t *m, const float *x, int rows, float *y);

static inline int nn_chunks(int rows)
{
    return (rows + NN_CHUNK - 1) / NN_CHUNK;
}

static inline int nn_chunk_rows(int rows, int i)
{
    int left = rows - i * NN_CHUNK;
    return left < NN_CHUNK ? left : NN_CHUNK;
}
