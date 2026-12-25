/* The speaker of the Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3: ES8311 and NS4150B, 24 kHz. For another board, replace this
 * component. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define SPEAKER_RATE 24000

esp_err_t speaker_init(int volume);
void speaker_volume(int percent);
/* Mono samples; blocks until the DMA takes them. */
void speaker_write(const int16_t *pcm, size_t n);
