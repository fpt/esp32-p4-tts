/* What p4_tts.c needs of a speech engine. Engines run on the synthesis task. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Where an engine puts its speech. Each returns false when the request was dropped: the engine returns then,
 * with ESP_OK. */
typedef struct {
    bool (*begin)(uint32_t samples);                /* a sentence of this length follows */
    bool (*write)(const int16_t *pcm, uint32_t n);  /* waits for room */
    bool (*end)(int64_t synth_us);                  /* the sentence is complete; time spent making it */
    bool (*dropped)(void);                          /* whether the request was, for use in long work */
} engine_sink_t;

esp_err_t leokani_engine_init(void);
esp_err_t leokani_engine_speak(const char *text, const engine_sink_t *sink);
esp_err_t chibi_engine_init(void);
esp_err_t chibi_engine_speak(const char *text, const engine_sink_t *sink);
