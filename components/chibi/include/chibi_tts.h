/*
 * chibi-tts (github.com/simulacra-inc/chibi-tts, Apache-2.0): Japanese phonemes to 24 kHz speech. Plain C, with what
 * the platform provides in chibi_port_t, so that the same code runs on the host against PyTorch.
 *
 * The networks attend over the whole utterance, so chibi_tts_begin() runs them all; chibi_tts_step() then makes the
 * samples a few frames at a time. One utterance at a time, called from one task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHIBI_TTS_RATE 24000
#define CHIBI_TTS_HOP 256       /* samples a frame */
#define CHIBI_WORKERS 2

typedef struct {
    /* 16-byte aligned, not cleared. fast: internal RAM if there is any, for buffers of a few KB in constant use. */
    void *(*alloc)(size_t size, bool fast);
    void (*free)(void *p);
    /* Calls job(arg, worker, i) for every i below n, with worker below CHIBI_WORKERS and never the same at the same
     * time. Returns when all are done. */
    void (*parallel)(void (*job)(void *arg, int worker, int i), void *arg, int n);
    int64_t (*now_us)(void);    /* NULL: no profile */
    bool (*cancelled)(void);    /* NULL: never. Asked before each layer; true ends the call with CHIBI_CANCELLED. */
} chibi_port_t;

typedef struct {
    int voice;                  /* 0 yamato, 1 mio */
    float speed;                /* 0.25 to 4 */
    float pitch_shift;          /* natural log of a factor */
    float pitch_range;          /* 0 (monotone) to 3 */
    uint32_t seed;
    float gain;                 /* of the samples, 0 to 1 */
} chibi_tts_options_t;

#define CHIBI_TTS_DEFAULTS { .voice = 0, .speed = 1, .pitch_shift = 0, .pitch_range = 1, .seed = 0, .gain = 1 }

typedef enum {
    CHIBI_OK = 0,
    CHIBI_BAD_FILE = -1,
    CHIBI_NO_MEMORY = -2,
    CHIBI_BAD_INPUT = -3,       /* an id, a pitch value or an option out of range, or too long an utterance */
    CHIBI_CANCELLED = -4,
} chibi_err_t;

/* Microseconds, over the utterance */
typedef struct {
    int64_t encoder, duration, prosody, acoustic, vocoder;
    int64_t attention;          /* its part of the three stacks */
} chibi_tts_profile_t;

typedef struct chibi_tts chibi_tts_t;

/* `file` is used in place and must stay, 16-byte aligned. */
chibi_err_t chibi_tts_open(chibi_tts_t **out, const void *file, size_t size, const chibi_port_t *port);
void chibi_tts_close(chibi_tts_t *t);

/* ids: symbols of layout ja-l1-1, devoiced by rule, with <bos> and <eos>. pitch: 0 to 3 each.
 * Returns the utterance's frames, or a chibi_err_t. */
int chibi_tts_begin(chibi_tts_t *t, const uint8_t *ids, const uint8_t *pitch, int n, const chibi_tts_options_t *options);

/* The samples of the next frames, CHIBI_TTS_HOP each. Returns how many samples, 0 at the end. */
int chibi_tts_step(chibi_tts_t *t, int16_t *pcm, int frames);

const chibi_tts_profile_t *chibi_tts_profile(const chibi_tts_t *t);

#ifdef __cplusplus
}
#endif
