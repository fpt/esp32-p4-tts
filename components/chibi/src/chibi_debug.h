/* For components/chibi/test: what PyTorch used goes in, the stages come out. Every pointer may be NULL. */
#pragma once

#include "chibi_tts.h"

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
