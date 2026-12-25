/* A speech engine for one language: what an application gives p4_tts_init(). Its functions run on the synthesis task,
 * init() on the caller's. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "schedule.h"

/* Where an engine puts its speech, a unit (a sentence or a phrase) at a time. Each returns false when the request was
 * dropped: the engine returns then, with ESP_OK. */
typedef struct {
    /* A unit of this length follows, made in about rest_us from now. `next`: what the engine expects to make after it,
     * as far as it can tell; the runtime delays the start of playback for it. */
    bool (*begin)(uint32_t samples, uint32_t rest_us, const speech_unit_t *next, int n);
    bool (*write)(const int16_t *pcm, uint32_t n);  /* waits for room */
    bool (*end)(int64_t synth_us);                  /* the unit is complete; time spent making it */
    bool (*dropped)(void);                          /* whether the request was, for use in long work */
} engine_sink_t;

struct p4_tts_engine {
    const char *name;
    esp_err_t (*init)(void);                        /* loads the models */
    void (*deinit)(void);                           /* releases all of it, also after an init() that failed */
    /* The bytes of the first piece that can be spoken of a text that is still being written, or 0 if it takes more to know:
     * the end of a word, a number or a sentence. `first`: of a request. `settled`: nothing has come for a while, so a
     * mark at the end is the end. */
    size_t (*complete)(const char *text, bool first, bool settled);
    esp_err_t (*speak)(const char *text, const engine_sink_t *sink);    /* one such piece, or the rest of a text */
    /* What speaking this text will take, for text that comes after the piece being spoken. NULL: the engine is fast
     * enough not to need plans. */
    int (*expect)(const char *text, speech_unit_t *next, int max);
};
