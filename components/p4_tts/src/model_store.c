#include "model_store.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"

#define HEADER 16
#define CHUNK (64 * 1024)

static const char *TAG = "model_store";

void model_unload(model_blob_t *blob)
{
    if (blob->copy) {
        heap_caps_free(blob->copy);
    } else if (blob->data) {
        esp_partition_munmap(blob->map);
    }
    memset(blob, 0, sizeof *blob);
}

esp_err_t model_load(const char *partition, const char magic[4], bool to_psram, model_blob_t *out)
{
    memset(out, 0, sizeof *out);
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, partition);
    if (!part) {
        ESP_LOGE(TAG, "no partition %s", partition);
        return ESP_ERR_NOT_FOUND;
    }
    uint32_t header[4];
    esp_err_t err = esp_partition_read(part, 0, header, sizeof header);
    if (err != ESP_OK) {
        return err;
    }
    if (memcmp(header, magic, 4) != 0 || header[1] == 0 || header[1] > part->size - HEADER) {
        ESP_LOGE(TAG, "%s holds no %.4s model: write it with tools/models.py", partition, magic);
        return ESP_ERR_NOT_FOUND;
    }
    out->len = header[1];
    if (to_psram) {
        uint8_t *copy = heap_caps_aligned_alloc(16, out->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!copy) {
            return ESP_ERR_NO_MEM;
        }
        out->copy = copy;
        out->data = copy;
        for (size_t at = 0; at < out->len && err == ESP_OK; at += CHUNK) {
            size_t n = out->len - at < CHUNK ? out->len - at : CHUNK;
            err = esp_partition_read(part, HEADER + at, copy + at, n);
        }
    } else {
        const void *mapped;
        err = esp_partition_mmap(part, 0, HEADER + out->len, ESP_PARTITION_MMAP_DATA, &mapped, &out->map);
        if (err != ESP_OK) {
            memset(out, 0, sizeof *out);
            ESP_LOGE(TAG, "%s: mmap: %s", partition, esp_err_to_name(err));
            return err;
        }
        out->data = (const uint8_t *)mapped + HEADER;
    }
    if (err == ESP_OK && esp_rom_crc32_le(0, out->data, out->len) != header[2]) {
        err = ESP_ERR_INVALID_CRC;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s: %s", partition, esp_err_to_name(err));
        model_unload(out);
    }
    return err;
}
