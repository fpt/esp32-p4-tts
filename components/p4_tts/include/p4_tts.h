/*
 * On-device text to speech, in the language of the engine given to p4_tts_init(). start/read/state/cancel have the semantics of the
 * Muse gadget SDK's muse_tts.h provider: they don't block, one request is
 * active at a time, and read() never returns audio of a request that start()
 * or cancel() replaced. Call them from one task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define P4_TTS_RATE 24000   /* read() returns 16-bit little-endian mono PCM at this rate */

typedef enum {
    P4_TTS_IDLE,      /* nothing started, or cancelled */
    P4_TTS_RUNNING,   /* synthesizing, or waiting for text: read what is ready */
    P4_TTS_DONE,      /* all of it is ready: read the rest */
    P4_TTS_FAILED,    /* what was read is all there is */
} p4_tts_state_t;

/* The last request's figures, final once its state is DONE. */
typedef struct {
    uint32_t audio_ms;      /* speech made */
    uint32_t synth_ms;      /* spent in the voice model */
    uint32_t text_ms;       /* spent turning text into phonemes */
    uint32_t first_text_ms; /* start() or open() to the first text that could be spoken */
    uint32_t first_pcm_ms;  /* the same to the first samples made */
    uint32_t first_read_ms; /* the same to the first samples read() returned */
    uint32_t underruns;     /* times read() ran dry inside a sentence */
    uint32_t hold_ms;       /* the first samples were held back this long, so that the next would be in time */
    uint32_t gap_ms;        /* silence between sentences because the next one was late, for a reader that
                             * keeps up */
} p4_tts_stats_t;

/* A language. Only what the application names is linked into it. */
typedef struct p4_tts_engine p4_tts_engine_t;
extern const p4_tts_engine_t p4_tts_english;    /* Leokani */
extern const p4_tts_engine_t p4_tts_japanese;   /* chibi */

/* Loads the engine's models from their flash partitions and starts the synthesis task. Once. */
esp_err_t p4_tts_init(const p4_tts_engine_t *engine);

/* Speaks a whole text. */
bool p4_tts_start(const char *text);

/* Or one that is still being written: open(), append() for each fragment, finish(). Fragments may end anywhere, even
 * inside a character. A sentence is spoken once it is complete, the last one after finish(). open() replaces the
 * request before, like start(). */
bool p4_tts_open(void);
/* False if nothing is open, or if CONFIG_P4_TTS_TEXT_KB of text are waiting already: none of it is taken then, and the
 * same fragment can be given again later. */
bool p4_tts_append(const char *text);
void p4_tts_finish(void);

size_t p4_tts_read(uint8_t *buf, size_t len);
p4_tts_state_t p4_tts_state(void);
void p4_tts_cancel(void);

void p4_tts_stats(p4_tts_stats_t *out);

#ifdef __cplusplus
}
#endif
