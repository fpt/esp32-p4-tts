/*
 * On-device text to speech in the language chosen in menuconfig (p4_tts: text to speech > Language).
 *
 * Only p4_tts_init() and p4_tts_deinit() block: speech is made by a task of its own. One request is active at a time, and
 * read() never returns audio of a request that start(), open() or cancel() replaced. Call them from one task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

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

/* A language's engine. Only the one chosen in menuconfig exists: P4_TTS_ENGINE. */
typedef struct p4_tts_engine p4_tts_engine_t;
#if CONFIG_P4_TTS_LANGUAGE_JAPANESE
extern const p4_tts_engine_t p4_tts_japanese;   /* chibi-yomi and chibi-tts */
#define P4_TTS_ENGINE (&p4_tts_japanese)
#elif CONFIG_P4_TTS_KITTEN
extern const p4_tts_engine_t p4_tts_kitten;     /* Kitten TTS 2 Pico: German, Spanish, French or Italian */
#define P4_TTS_ENGINE (&p4_tts_kitten)
#else
extern const p4_tts_engine_t p4_tts_english;    /* Leokani */
#define P4_TTS_ENGINE (&p4_tts_english)
#endif

#if CONFIG_P4_TTS_KITTEN
/* Kitten TTS speaks phonemes, and this component can't make them from text: the application does, with a function given here
 * before p4_tts_init(). The model was trained with those of eSpeak NG, a GPLv3 program that is not part of this component.
 *
 * It gets some words without punctuation, in the language chosen in menuconfig, and writes their IPA with stress marks as a
 * NUL-terminated string of at most `size` bytes. Two characters of one sound need a tie (U+0361 or ^) between them, which eSpeak
 * NG writes only when asked: README.md has the call. False: it failed, and so does the request. It runs on the synthesis task,
 * whose stack has CONFIG_P4_TTS_STACK_KB. */
typedef bool (*p4_tts_phonemizer_t)(const char *text, char *ipa, size_t size, void *arg);
void p4_tts_set_phonemizer(p4_tts_phonemizer_t phonemizer, void *arg);
#endif

/* Loads the engine's models from their flash partitions and starts the synthesis task: p4_tts_init(P4_TTS_ENGINE), not twice without p4_tts_deinit().
 * ESP_ERR_NOT_FOUND: a partition is missing or holds no model. ESP_ERR_INVALID_CRC: a model is damaged.
 * ESP_ERR_NO_MEM: too little internal RAM or PSRAM. ESP_ERR_INVALID_STATE: this language needs p4_tts_set_phonemizer(). */
esp_err_t p4_tts_init(const p4_tts_engine_t *engine);

/* Stops speaking, ends the tasks and gives all memory back; p4_tts_init() may follow. Waits until the engine has left what
 * it is making. */
void p4_tts_deinit(void);

/* Speaks a whole UTF-8 text. False if it was not taken: out of memory, or not initialized. */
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
