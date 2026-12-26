/* German, Spanish, French and Italian through kitten/: Kitten TTS 2 Pico, whose phonemes come from the application
 * (p4_tts_set_phonemizer). */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "chibi_port_esp.h"
#include "engine.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "kitten_kernels.h"
#include "kitten_text.h"
#include "kitten_tts.h"
#include "model_store.h"
#include "p4_tts.h"
#include "sdkconfig.h"

#define GAP (KITTEN_RATE * 3 / 20)      /* silence after an utterance, as in the published code */
#define SPEAKING_BYTES (4000u << 10)    /* PSRAM a long utterance takes while it is made: 3.9 million bytes for 11 s */

static const char *TAG = "kitten";
static model_blob_t s_blob;
static kitten_tts_t *s_voice;
static chibi_port_t s_port;
static p4_tts_phonemizer_t s_phonemizer;
static void *s_phonemizer_arg;
static const engine_sink_t *s_sink;
static int16_t *s_pcm;
static uint8_t *s_symbols;
static uint32_t s_seed;

/* What to expect, in microseconds, as measured with German on an ESP32-P4 rev v3.2 at 400 MHz. The loads follow what the work takes,
 * from the first utterance on. */
#define START_US 700000.f       /* of speech: at speed 1 an utterance has this much, */
#define SYMBOL_US 49000.f       /* and this much more a symbol */
#define NETWORKS 0.31f          /* of the speech's length: all that happens before the first sample */
#define VOCODER 0.53f
#define LATE 1.08f              /* a little too long a wait is better than a gap */
static float s_networks = 1, s_vocoder = 1;
static bool s_known;

void p4_tts_set_phonemizer(p4_tts_phonemizer_t phonemizer, void *arg)
{
    s_phonemizer = phonemizer;
    s_phonemizer_arg = arg;
}

static speech_unit_t unit(int symbols)
{
    float audio_us = START_US + SYMBOL_US * symbols;
    return (speech_unit_t){
        .first_us = (uint32_t)(LATE * s_networks * NETWORKS * audio_us),
        .rest_us = (uint32_t)(s_vocoder * VOCODER * audio_us),
        .audio_us = (uint32_t)(audio_us + GAP * (1e6f / KITTEN_RATE)),
    };
}

/* A sentence has about as many symbols as characters. */
static int expect(const char *text, speech_unit_t *next, int max)
{
    int n = 0;
    while (*text && n < max) {
        size_t size = kitten_text_complete(text, false);
        int characters = 0;
        for (const char *end = text + (size ? size : strlen(text)); text < end; text++) {
            characters += (*text & 0xc0) != 0x80;
        }
        for (; characters > 1 && n < max; characters -= KITTEN_UTTERANCE) {
            next[n++] = unit(characters < KITTEN_UTTERANCE ? characters : KITTEN_UTTERANCE);
        }
    }
    return n;
}

static size_t complete(const char *text, bool first, bool settled)
{
    return kitten_text_complete(text, settled);
}

/* The networks take seconds for a long utterance: they ask this between layers. */
static bool cancelled(void)
{
    return s_sink && s_sink->dropped();
}

static esp_err_t init(void)
{
    ESP_RETURN_ON_FALSE(s_phonemizer, ESP_ERR_INVALID_STATE, TAG, "no phonemizer: call p4_tts_set_phonemizer() before p4_tts_init()");
    ESP_RETURN_ON_ERROR(chibi_port_esp_init(CONFIG_P4_TTS_TASK_PRIORITY), TAG, "worker");
    chibi_port_esp_keep_internal(CONFIG_P4_TTS_KEEP_INTERNAL_KB * 1024);
    s_port = *chibi_port_esp();
    s_port.cancelled = cancelled;
    int bad = chibi_port_esp_selftest(), mine = kitten_selftest(&s_port);
    ESP_RETURN_ON_FALSE(bad >= 0 && mine >= 0, ESP_ERR_NO_MEM, TAG, "out of memory");
    if (bad || mine) {
        ESP_LOGE(TAG, "SIMD self-test: %d wrong and %#x, using plain C", bad, mine);
    }
    chibi_port_esp_set_simd(bad == 0);
    kitten_set_simd(mine == 0);
    ESP_RETURN_ON_ERROR(model_load("kitten", "KTTP", true, &s_blob), TAG, "voice");
    chibi_err_t err = kitten_tts_open(&s_voice, s_blob.data, s_blob.len, &s_port);
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "voice: %d", err);
    s_pcm = heap_caps_malloc(KITTEN_STEP * sizeof *s_pcm, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_symbols = heap_caps_malloc(KITTEN_TEXT_SYMBOLS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_pcm && s_symbols, ESP_ERR_NO_MEM, TAG, "out of memory");
    size_t left = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(left >= SPEAKING_BYTES, ESP_ERR_NO_MEM, TAG,
                        "too little PSRAM: %u KB left beside the model, speaking takes %u KB", (unsigned)(left / 1024),
                        SPEAKING_BYTES / 1024);
    return ESP_OK;
}

static void deinit(void)
{
    kitten_tts_close(s_voice);
    s_voice = NULL;
    heap_caps_free(s_pcm);
    heap_caps_free(s_symbols);
    s_pcm = NULL;
    s_symbols = NULL;
    model_unload(&s_blob);
    chibi_port_esp_deinit();
}

static bool gap(void)
{
    memset(s_pcm, 0, KITTEN_STEP * sizeof *s_pcm);
    for (int left = GAP; left > 0; left -= KITTEN_STEP) {
        if (!s_sink->write(s_pcm, left < KITTEN_STEP ? left : KITTEN_STEP)) {
            return false;
        }
    }
    return true;
}

/* False when the request was dropped or something failed. later: symbols of this text after these */
static bool speak_utterance(const uint8_t *symbols, int n, int later, esp_err_t *err)
{
    uint8_t ids[KITTEN_MAX_TOKENS] = { 0 };
    memcpy(ids + 1, symbols, n);
    ids[n + 1] = 10;
    ids[n + 2] = 0;
    kitten_options_t options = KITTEN_DEFAULTS;
    options.voice = CONFIG_P4_TTS_KITTEN_VOICE;
    options.gain = CONFIG_P4_TTS_KITTEN_GAIN / 100.f;
    options.seed = s_seed++;
    int64_t t = esp_timer_get_time();
    int samples = kitten_tts_begin(s_voice, ids, n + 3, &options);
    int64_t networks_us = esp_timer_get_time() - t, vocoder_us = 0;
    if (samples < 0) {
        if (samples != CHIBI_CANCELLED) {
            ESP_LOGE(TAG, "kitten_tts_begin: %d", samples);
            *err = ESP_FAIL;
        }
        return false;
    }
    float audio_us = samples * (1e6f / KITTEN_RATE), follow = s_known ? 0.3f : 1;
    s_networks += follow * (networks_us / (NETWORKS * audio_us) - s_networks);
    speech_unit_t next[8];
    int expected = 0;
    for (; later > 0 && expected < 8; later -= KITTEN_UTTERANCE) {
        next[expected++] = unit(later < KITTEN_UTTERANCE ? later : KITTEN_UTTERANCE);
    }
    if (!s_sink->begin(samples + GAP, (uint32_t)(s_vocoder * VOCODER * audio_us), next, expected)) {
        return false;
    }
    for (;;) {
        t = esp_timer_get_time();
        int count = kitten_tts_step(s_voice, s_pcm);
        vocoder_us += esp_timer_get_time() - t;
        if (count < 0) {
            if (count != CHIBI_CANCELLED) {
                ESP_LOGE(TAG, "kitten_tts_step: %d", count);
                *err = ESP_FAIL;
            }
            return false;
        }
        if (count == 0) {
            break;
        }
        if (!s_sink->write(s_pcm, count)) {
            return false;
        }
    }
    s_vocoder += follow * (vocoder_us / (VOCODER * audio_us) - s_vocoder);
    s_known = true;
    const kitten_profile_t *p = kitten_tts_profile(s_voice);
    ESP_LOGD(TAG, "%d symbols, %d ms of speech: BERT %d, prosody %d, text %d, decoder %d, vocoder %d ms; PSRAM %u KB at least free, stack %u",
             n, (int)(audio_us / 1000), (int)(p->bert / 1000), (int)(p->prosody / 1000), (int)(p->text / 1000),
             (int)(p->decoder / 1000), (int)(p->vocoder / 1000),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return gap() && s_sink->end(networks_us + vocoder_us);
}

static esp_err_t speak(const char *text, const engine_sink_t *sink)
{
    esp_err_t err = ESP_OK;
    bool go_on = true;
    s_sink = sink;
    while (*text && go_on) {
        size_t size = kitten_text_complete(text, true);
        size = size ? size : strlen(text);
        int n = kitten_text_symbols(s_voice, &s_port, text, size, s_phonemizer, s_phonemizer_arg, s_symbols);
        if (n < 0) {
            ESP_LOGE(TAG, "%s", n == CHIBI_BAD_INPUT ? "the phonemizer failed" : "out of memory");
            err = n == CHIBI_BAD_INPUT ? ESP_FAIL : ESP_ERR_NO_MEM;
            break;
        }
        for (int at = 0; at < n && go_on;) {
            int count = kitten_text_cut(s_voice, s_symbols + at, n - at);
            go_on = speak_utterance(s_symbols + at, count, n - at - count, &err);
            at += count;
        }
        text += size;
    }
    s_sink = NULL;
    return err;
}

#if CONFIG_P4_TTS_LANGUAGE_GERMAN
#define NAME "German"
#elif CONFIG_P4_TTS_LANGUAGE_SPANISH
#define NAME "Spanish"
#elif CONFIG_P4_TTS_LANGUAGE_FRENCH
#define NAME "French"
#else
#define NAME "Italian"
#endif

const p4_tts_engine_t p4_tts_kitten = {
    .name = NAME, .init = init, .deinit = deinit, .complete = complete, .speak = speak, .expect = expect,
};
