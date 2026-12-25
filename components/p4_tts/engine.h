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
    esp_err_t (*speak)(const char *text, const engine_sink_t *sink);
};
