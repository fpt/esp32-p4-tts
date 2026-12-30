/* The source-filter head: a pulse train and noise, each through a filter that changes every frame. After
 * crates/tts/src/signal.rs and model.rs of chibi-runtime (Apache-2.0), turned into a stream. */
#pragma once

#include "chibi_file.h"
#include "chibi_tts.h"

typedef struct vocoder vocoder_t;

/* What the utterance is made from; the arrays must stay until its last frame. */
typedef struct {
    const float *harmonic;      /* [frames, cep_causal + cep_anti + 2] */
    const float *noise;         /* [frames, noise_cep + 4] */
    const float *f0;            /* [frames], Hz */
    int frames;
    int lead, trail;            /* frames of the edge tokens, faded */
    float phase_depth;          /* 0: no phase noise */
    uint32_t seed;
    const float *white, *phase_white;   /* instead of the generator's noise, or NULL */
} vocoder_input_t;

/* Whether its numbers suit the vocoder; vocoder_new() counts on it */
bool vocoder_config_ok(const config_t *c);
vocoder_t *vocoder_new(const config_t *c, const chibi_port_t *port);
void vocoder_free(vocoder_t *v);
void vocoder_begin(vocoder_t *v, const vocoder_input_t *in);
/* The next frame's CHIBI_TTS_HOP samples */
void vocoder_frame(vocoder_t *v, float *out);
