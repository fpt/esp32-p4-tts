/* Japanese through components/chibi. */
#include "chibi_port_esp.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"
#include "engine.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "model_store.h"
#include "sdkconfig.h"

#define STEP_FRAMES 16          /* 170 ms a step */

static const char *TAG = "chibi";
static model_blob_t s_reader_blob, s_voice_blob;
static chibi_yomi_t *s_reader;
static chibi_tts_t *s_voice;
static chibi_port_t s_port;
static const engine_sink_t *s_sink;
static int16_t *s_pcm;

/* The networks take seconds for a long utterance: they ask this between layers. */
static bool cancelled(void)
{
    return s_sink && s_sink->dropped();
}

static esp_err_t load(void)
{
    ESP_RETURN_ON_ERROR(chibi_port_esp_init(CONFIG_P4_TTS_TASK_PRIORITY), TAG, "worker");
    chibi_port_esp_keep_internal(CONFIG_P4_TTS_KEEP_INTERNAL_KB * 1024);
    s_port = *chibi_port_esp();
    s_port.cancelled = cancelled;
    int bad = chibi_port_esp_selftest();
    ESP_RETURN_ON_FALSE(bad >= 0, ESP_ERR_NO_MEM, TAG, "out of memory");
    if (bad) {
        ESP_LOGE(TAG, "SIMD self-test: %d wrong, using plain C", bad);
    }
    chibi_port_esp_set_simd(bad == 0);
    ESP_RETURN_ON_ERROR(model_load("ch_yomi", "CHYP", true, &s_reader_blob), TAG, "reader");
    ESP_RETURN_ON_ERROR(model_load("ch_tts", "CHTP", true, &s_voice_blob), TAG, "voice");
    chibi_err_t err = chibi_yomi_open(&s_reader, s_reader_blob.data, s_reader_blob.len, &s_port);
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "reader: %d", err);
    err = chibi_tts_open(&s_voice, s_voice_blob.data, s_voice_blob.len, &s_port);
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "voice: %d", err);
    s_pcm = heap_caps_malloc(STEP_FRAMES * CHIBI_TTS_HOP * sizeof *s_pcm, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_pcm, ESP_ERR_NO_MEM, TAG, "out of memory");
    return ESP_OK;
}

esp_err_t chibi_engine_init(void)
{
    esp_err_t err = load();
    if (err != ESP_OK) {
        chibi_tts_close(s_voice);
        chibi_yomi_close(s_reader);
        s_voice = NULL;
        s_reader = NULL;
        model_unload(&s_voice_blob);
        model_unload(&s_reader_blob);
    }
    return err;
}

/* False when the request was dropped */
static bool speak_utterance(const uint8_t *ids, const uint8_t *pitch, int n, esp_err_t *err)
{
    chibi_tts_options_t options = CHIBI_TTS_DEFAULTS;
    options.gain = CONFIG_P4_TTS_JAPANESE_GAIN / 100.f;
    int64_t t = esp_timer_get_time();
    int frames = chibi_tts_begin(s_voice, ids, pitch, n, &options);
    int64_t synth_us = esp_timer_get_time() - t;
    if (frames < 0) {
        if (frames != CHIBI_CANCELLED) {
            ESP_LOGE(TAG, "chibi_tts_begin: %d", frames);
            *err = ESP_FAIL;
        }
        return false;
    }
    if (!s_sink->begin((uint32_t)frames * CHIBI_TTS_HOP)) {
        return false;
    }
    for (;;) {
        t = esp_timer_get_time();
        int count = chibi_tts_step(s_voice, s_pcm, STEP_FRAMES);
        synth_us += esp_timer_get_time() - t;
        if (count == 0) {
            return s_sink->end(synth_us);
        }
        if (!s_sink->write(s_pcm, count)) {
            return false;
        }
    }
}

esp_err_t chibi_engine_speak(const char *text, const engine_sink_t *sink)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    esp_err_t err = ESP_OK;
    s_sink = sink;
    int n = chibi_yomi_start(s_reader, text);
    while (n == CHIBI_OK && (n = chibi_yomi_next(s_reader, ids, pitch)) > 0) {
        n = speak_utterance(ids, pitch, n, &err) ? CHIBI_OK : CHIBI_CANCELLED;
    }
    s_sink = NULL;
    if (n < 0 && n != CHIBI_CANCELLED) {
        ESP_LOGE(TAG, "chibi_yomi: %d", n);
        return ESP_FAIL;
    }
    return err;
}
