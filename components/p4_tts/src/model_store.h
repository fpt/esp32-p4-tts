/* Model files in flash partitions. A partition holds 16 bytes, little-endian (magic, length, CRC-32 of the
 * file, 0), then the file. tools/models.py writes them. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_partition.h"

typedef struct {
    const uint8_t *data;                /* 16-byte aligned */
    size_t len;
    void *copy;                         /* the PSRAM copy, or NULL when mapped */
    esp_partition_mmap_handle_t map;
} model_blob_t;

/* to_psram: copy it into PSRAM; otherwise it is read in place from flash. */
esp_err_t model_load(const char *partition, const char magic[4], bool to_psram, model_blob_t *out);
void model_unload(model_blob_t *blob);
