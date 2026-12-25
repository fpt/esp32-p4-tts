/* The board's speaker: ES8311 and NS4150B, 24 kHz. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define SPEAKER_RATE 24000

esp_err_t speaker_init(int volume);
void speaker_volume(int percent);
/* Mono samples; blocks until the DMA takes them. */
void speaker_write(const int16_t *pcm, size_t n);
