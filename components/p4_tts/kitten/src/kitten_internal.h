#pragma once

#include "chibi_kernels.h"
#include "kitten_file.h"
#include "kitten_tts.h"

typedef struct vocoder vocoder_t;

typedef struct {                    /* for tests: used or filled in where not NULL */
    int32_t *durations;             /* [tokens] */
    float *f0, *decoded;            /* [frames, 2], [frames, 2, 128] */
    const float *use_f0, *use_decoded;
    float *hidden;                  /* [tokens, 384] */
} kitten_debug_t;

struct kitten_tts {
    const uint8_t *file;
    const file_head_t *head;
    kitten_config_t config;
    const file_tensor_t *tensors;
    chibi_port_t port;
    vocoder_t *vocoder;
    kitten_profile_t profile;
    kitten_debug_t debug;
};

/* ---- kitten_nn.c ---- */

const void *kt_data(const kitten_tts_t *t, const char *name, int *rows, int *columns);      /* NULL if there is none */
const float *kt_floats(const kitten_tts_t *t, const char *prefix, const char *name);
matrix_t kt_matrix(const kitten_tts_t *t, const char *prefix, const char *name);            /* outputs: 0 if there is none */
int64_t kt_now(const kitten_tts_t *t);
bool kt_cancelled(const kitten_tts_t *t);
/* y[rows, outputs] = x[rows, inputs] . wT + bias, on both cores. False without memory. */
bool kt_apply(const kitten_tts_t *t, const matrix_t *w, const float *x, int rows, float *y);
/* 1 + gamma and beta, `n` of each, of a style's 128 values */
bool kt_gamma_beta(const kitten_tts_t *t, const char *prefix, const float *style, float *gamma, float *beta, int n);

/* x[n, 384] from the ids; its scale is bert_tables_t.scale */
chibi_err_t kt_bert(const kitten_tts_t *t, const uint8_t *ids, int n, int16_t *x);
/* text[n, 192] */
chibi_err_t kt_text(const kitten_tts_t *t, const uint8_t *ids, int n, float *text);
/* The frames of each token, then F0 for every half frame and the decoder's output, 128 values for each. *f0 and *decoded are the
 * caller's to free. */
chibi_err_t kt_prosody(const kitten_tts_t *t, const int16_t *hidden, float scale, int n, const float *style, float speed,
                       int32_t *durations, int *frames, float **f0, float **energy);
chibi_err_t kt_decode(const kitten_tts_t *t, const float *text, const int32_t *durations, int n, int frames, const float *f0,
                      const float *energy, const float *style, float **decoded);

/* ---- kitten_vocoder.c ---- */

chibi_err_t kt_vocoder_open(kitten_tts_t *t);
void kt_vocoder_close(kitten_tts_t *t);
/* decoded[halves, 128] and f0[halves] are only used by this call. tokens: for the statistics */
chibi_err_t kt_vocoder_begin(kitten_tts_t *t, const float *decoded, const float *f0, int halves, const float *style, int tokens,
                          const kitten_options_t *options);
int kt_vocoder_step(kitten_tts_t *t, int16_t *pcm);
void kt_vocoder_end(kitten_tts_t *t);
