/* English through Leokani (github.com/Milliwatt-Labs/leokani-esp-idf, in third_party/). The call sequence follows its
 * examples/speak. */
#include "engine.h"

#include "engine/lk_p4.h"
#include "engine/lk_q8.h"
#include "english_text.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "leokani_release.h"
#include "model_store.h"
#include "p4_tts.h"
#include "sdkconfig.h"
#include "text/lk_text.h"

#define STEP_FRAMES 16          /* 200 ms a step */
#define FIRST_FRAMES 8          /* a shorter first step, for earlier audio */

static const char *TAG = "leokani";
static model_blob_t s_text_blob, s_voice_blob;
static lk_text *s_text;
static lk_model *s_model;
static lk_synth *s_synth;
static int16_t *s_pcm;
static int s_pcm_max;

static esp_err_t load(void)
{
    ESP_RETURN_ON_ERROR(model_load("lk_text", "LKT1", false, &s_text_blob), TAG, "text data");
    ESP_RETURN_ON_FALSE(lk_text_open(&s_text, s_text_blob.data, s_text_blob.len) == 0, ESP_ERR_INVALID_VERSION, TAG,
                        "text data not understood");
    ESP_RETURN_ON_ERROR(model_load("lk_7m", "LKP1", true, &s_voice_blob), TAG, "voice");
    char why[120] = "";
    ESP_RETURN_ON_FALSE(lk_model_open(&s_model, s_voice_blob.data, s_voice_blob.len, why, sizeof why) == 0,
                        ESP_ERR_INVALID_VERSION, TAG, "voice: %s", why);

    lk_p4_set_worker(0, CONFIG_P4_TTS_TASK_PRIORITY);
    ESP_RETURN_ON_FALSE(!CONFIG_P4_TTS_SRAM_KB || lk_p4_reserve_sram(CONFIG_P4_TTS_SRAM_KB * 1024) == 0,
                        ESP_ERR_NO_MEM, TAG, "no %d KB of internal RAM", CONFIG_P4_TTS_SRAM_KB);
    ESP_RETURN_ON_FALSE(lk_p4_init(s_model, 2) == 0, ESP_ERR_NO_MEM, TAG, "out of memory");
    int bad = lk_p4_selftest();
    ESP_RETURN_ON_FALSE(bad >= 0, ESP_ERR_NO_MEM, TAG, "out of memory");
    if (bad) {
        ESP_LOGE(TAG, "SIMD self-test: %d wrong, using plain C", bad);
    }
    lk_p4_set_simd(bad == 0);
    lk_p4_set_inplace(1);
    lk_p4_set_model(s_model);

    s_synth = lk_synth_new(s_model, STEP_FRAMES);
    ESP_RETURN_ON_FALSE(s_synth, ESP_ERR_NO_MEM, TAG, "out of memory");
    lk_synth_set_first(s_synth, FIRST_FRAMES);
    s_pcm_max = lk_synth_pcm_max(s_synth);
    s_pcm = heap_caps_malloc(s_pcm_max * sizeof *s_pcm, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_pcm, ESP_ERR_NO_MEM, TAG, "out of memory");
    ESP_LOGI(TAG, "%u KB of internal RAM for matrix inputs, steps of up to %d samples",
             (unsigned)(lk_p4_sram_bytes() / 1024), s_pcm_max);
    return ESP_OK;
}

static void deinit(void)
{
    if (s_synth) {
        lk_synth_free(s_synth);
        s_synth = NULL;
    }
    leokani_release();
    if (s_model) {
        lk_model_close(s_model);
        s_model = NULL;
    }
    if (s_text) {
        lk_text_close(s_text);
        s_text = NULL;
    }
    heap_caps_free(s_pcm);
    s_pcm = NULL;
    model_unload(&s_voice_blob);
    model_unload(&s_text_blob);
}

static esp_err_t init(void)
{
    /* Once the main internal RAM is used up, the heap gives out LP RAM, which the engine's SIMD loads can't
     * read (load access fault). Taken for now, so that the engine's allocations fail instead. */
    void *lp_ram = heap_caps_malloc(heap_caps_get_largest_free_block(MALLOC_CAP_RTCRAM), MALLOC_CAP_RTCRAM);
    esp_err_t err = load();
    heap_caps_free(lp_ram);
    return err;
}

typedef struct {
    const engine_sink_t *sink;
    esp_err_t err;
} request_t;

/* One chunk of phoneme ids, a sentence or part of one. Nonzero stops lk_text_run(). */
static int speak_chunk(void *arg, const int16_t *ids, int n)
{
    request_t *speak = arg;
    if (n < 3 || n > LK_MAX_IDS) {
        ESP_LOGW(TAG, "skipped a chunk of %d ids", n);
        return 0;
    }
    int64_t t = esp_timer_get_time();
    int frames = lk_synth_begin(s_synth, ids, n);
    int64_t synth_us = esp_timer_get_time() - t;
    if (frames < 0) {
        ESP_LOGE(TAG, "lk_synth_begin: %d", frames);
        speak->err = ESP_FAIL;
        return 1;
    }
    if (!speak->sink->begin((uint32_t)frames * LK_HOP, 0, NULL, 0)) {
        return 1;
    }
    for (;;) {
        t = esp_timer_get_time();
        int k = lk_synth_step(s_synth, s_pcm, s_pcm_max);
        synth_us += esp_timer_get_time() - t;
        if (k <= 0) {
            break;
        }
        if (!speak->sink->write(s_pcm, (uint32_t)k)) {
            return 1;
        }
    }
    return !speak->sink->end(synth_us);
}

static esp_err_t speak(const char *text, const engine_sink_t *sink)
{
    request_t request = { .sink = sink };
    if (lk_text_run(s_text, text, speak_chunk, &request) < 0) {
        ESP_LOGE(TAG, "can't read the text");
        return ESP_FAIL;
    }
    return request.err;
}

const p4_tts_engine_t p4_tts_english = {
    .name = "English", .init = init, .deinit = deinit, .complete = english_complete, .speak = speak,
};
