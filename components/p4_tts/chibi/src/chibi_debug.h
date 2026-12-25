/* For tests/ of the repository: what PyTorch used goes in, the stages come out. Every pointer may be NULL. */
#pragma once

#include "chibi_text.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"

typedef struct {
    const float *white, *phase_white;   /* instead of the generator's noise */
    const int32_t *durations;           /* instead of the predicted ones */
    const float *vocoder_f0;            /* instead of the F0 found, for the vocoder */
    float *hidden;                      /* [tokens, channels] */
    float *predicted;                   /* [tokens, 2] */
    int32_t *own_durations;             /* [tokens] */
    float *prosody;                     /* [frames, 3] */
    float *f0;                          /* [frames] */
    float *acoustic;                    /* [frames, channels] */
    float *audio;                       /* [frames * hop], before the rounding to 16 bits */
} chibi_tts_debug_t;

void chibi_tts_set_debug(chibi_tts_t *t, const chibi_tts_debug_t *debug);

/* Room for the longest sentence the caller reads */
typedef struct {
    float *encoded;                     /* [characters, d] */
    float *logits;                      /* [characters * k, tokens] */
    float *fall, *boundary, *long_;     /* [moras, 2, 3 and 2] */
    uint16_t *kana;                     /* what the network read, before the accents */
    int characters, moras, kanas;       /* out */
} chibi_yomi_debug_t;

void chibi_yomi_set_debug(chibi_yomi_t *y, chibi_yomi_debug_t *debug);
const text_tables_t *chibi_yomi_tables(const chibi_yomi_t *y);
/* One sentence as it is: not split, nothing added */
int chibi_yomi_read(chibi_yomi_t *y, const char *sentence, uint8_t *ids, uint8_t *pitch, int max);
