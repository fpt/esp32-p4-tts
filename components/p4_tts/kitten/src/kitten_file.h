/* The model file, as tools/convert_kitten.py writes it; the format is in tools/chibi_file.py. */
#pragma once

#include <stdint.h>

#include "chibi_file.h"
#include "kitten_kernels.h"

typedef struct {
    uint32_t voices, lengths, max_tokens, points;
    float style, ups1, post;    /* what 1 of the integers is: the styles, the inputs of ups.1 and of conv_post */
} kitten_config_t;

#define BERT_WIDTH 384
#define BERT_INNER 1024
#define BERT_HEADS 6
#define BERT_HEAD 64

/* "bert.tables". Fixed for all 12 passes. */
typedef struct {
    int32_t z_bits, score_shift[BERT_HEADS], exp_shift[BERT_HEADS], gelu_shift, norm_shift[2];
    float mix[BERT_HEADS], scale;           /* scale: what 1 of the hidden states is */
    int32_t zero;
    curve_t exp[BERT_HEADS], gelu;          /* from here on aligned to 16 bytes */
    int16_t residual[2][8], norm[2][2 * BERT_WIDTH];
    output_t out[5 * BERT_WIDTH - BERT_WIDTH + BERT_INNER + BERT_WIDTH];
} bert_tables_t;
