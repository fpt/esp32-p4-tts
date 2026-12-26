/*
 * Kitten TTS 2 Pico (huggingface.co/KittenML/kitten-tts-2-pico, Apache-2.0): phonemes to 24 kHz speech, one language a
 * model file. Plain C, with what the platform provides in chibi_port_t, so that the same code runs on the host.
 *
 * kitten_tts_begin() runs the networks that see the whole utterance; kitten_tts_step() then makes the samples, 40 ms at a
 * time. One utterance at a time, called from one task.
 */
#pragma once

#include "chibi_tts.h"

#define KITTEN_RATE 24000
#define KITTEN_FRAME 600            /* samples in a frame of the durations */
#define KITTEN_STEP 960             /* samples a step, at most */
#define KITTEN_MAX_TOKENS 200       /* with the three that kitten_tts_tokens() adds */
#define KITTEN_MAX_FRAMES 1000      /* 25 s */

typedef struct {
    int voice;
    float speed;                    /* 0.5 to 2 */
    float gain;                     /* 1: -23.5 dBFS, whatever the voice */
    uint32_t seed;
} kitten_options_t;

#define KITTEN_DEFAULTS { .voice = 0, .speed = 1, .gain = 1, .seed = 0 }

/* Microseconds, over the utterance */
typedef struct { int64_t text, bert, prosody, decoder, vocoder; } kitten_profile_t;

typedef struct kitten_tts kitten_tts_t;

/* `file` is used in place and must stay, 16-byte aligned. */
chibi_err_t kitten_tts_open(kitten_tts_t **out, const void *file, size_t size, const chibi_port_t *port);
void kitten_tts_close(kitten_tts_t *t);
int kitten_tts_voices(const kitten_tts_t *t);

/* The token of a symbol of the published vocab.json, or -1 */
int kitten_tts_symbol(const kitten_tts_t *t, uint32_t codepoint);

/* ids: 0, the symbols, 10, 0. Returns the utterance's samples without the silence at its ends, or a chibi_err_t. */
int kitten_tts_begin(kitten_tts_t *t, const uint8_t *ids, int n, const kitten_options_t *options);
/* The next samples. Returns how many, 0 at the end, or a chibi_err_t. */
int kitten_tts_step(kitten_tts_t *t, int16_t *pcm);

const kitten_profile_t *kitten_tts_profile(const kitten_tts_t *t);
