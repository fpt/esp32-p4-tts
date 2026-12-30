/* Model files in flash partitions. A partition holds 16 bytes, little-endian (magic, length, CRC-32 of the
 * file, 0), then the file. tools/models.py writes them. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint8_t *data;                      /* 16-byte aligned */
    size_t len;
} model_blob_t;

/* Copies it into PSRAM. Never map a partition to read it in place: with CONFIG_SPIRAM_XIP_FROM_PSRAM the cache stays on while the
 * application writes or erases flash, and a mapped read at that moment stops the chip. */
esp_err_t model_load(const char *partition, const char magic[4], model_blob_t *out);
void model_unload(model_blob_t *blob);
