/* Japanese through chibi/ (github.com/simulacra-inc/chibi-runtime, ported to C). */
#include "chibi_port_esp.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"
#include "engine.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "model_store.h"
#include "p4_tts.h"
#include "sdkconfig.h"

#if CONFIG_P4_TTS_JAPANESE_VOICE_MIO      /* the order of "voices" in chibi-tts' config.json */
#define VOICE 1
#define SYMBOL_US 62000.f       /* of speech: this voice speaks more slowly */
#else
#define VOICE 0
#define SYMBOL_US 54000.f       /* of speech */
#endif
#define STEP_FRAMES 16          /* 170 ms a step */
#define SPEAKING_BYTES (2300u << 10)    /* PSRAM a long phrase takes while it is made: 2.06 million, and 2.28 with mio */

static const char *TAG = "chibi";
static model_blob_t s_reader_blob, s_voice_blob;
static chibi_yomi_t *s_reader;
static chibi_tts_t *s_voice;
static chibi_port_t s_port;
static const engine_sink_t *s_sink;
static int16_t *s_pcm;

/* What to expect, in microseconds: what our board needs with nothing else to do (CLAUDE.md, Measurements), times what the
 * work takes longer in this application. Reading suffers more from other tasks than the voice does. */
#define EDGES_US 420000.f       /* of silence around an utterance */
#define LATE 1.08f              /* a little too long a wait is better than a gap */
#define AHEAD_MAX 8
typedef struct {
    float times;                /* 0: not measured since the start of the program */
} load_t;
static load_t s_reading, s_voicing;

static float load(const load_t *l)
{
    return l->times ? l->times : 1;
}

/* The first measurement counts whole: it comes before anything plays, and a slow start from 1 left gaps. */
static void load_measured(load_t *l, float times)
{
    l->times += (l->times ? 0.3f : 1) * (times - l->times);
}

/* A sentence of this many characters */
static float read_us(int characters)
{
    return 48000.f + (15100.f + 75.f * characters) * characters;
}

/* The networks for this much speech: attention makes long utterances cost more. */
static float networks_us(float audio_us)
{
    return audio_us * (0.391f + 0.0356e-6f * audio_us);
}

static float vocoder_us(float audio_us)
{
    return audio_us * 0.096f;
}

static int units(const chibi_yomi_ahead_t *ahead, int n, speech_unit_t *next)
{
    for (int i = 0; i < n; i++) {
        float audio_us = EDGES_US + SYMBOL_US * ahead[i].symbols;
        float reading_us = ahead[i].characters ? load(&s_reading) * read_us(ahead[i].characters) : 0;
        next[i] = (speech_unit_t){
            .first_us = (uint32_t)(LATE * (reading_us + load(&s_voicing) * networks_us(audio_us))),
            .rest_us = (uint32_t)(load(&s_voicing) * vocoder_us(audio_us)),
            .audio_us = (uint32_t)audio_us,
        };
    }
    return n;
}

static int expect(const char *text, speech_unit_t *next, int max)
{
    chibi_yomi_ahead_t ahead[AHEAD_MAX];
    return units(ahead, chibi_yomi_guess(s_reader, text, ahead, max < AHEAD_MAX ? max : AHEAD_MAX), next);
}

static size_t complete(const char *text, bool first, bool settled)
{
    return chibi_yomi_complete(s_reader, text, settled);
}

/* The networks take seconds for a long utterance: they ask this between layers. */
static bool cancelled(void)
{
    return s_sink && s_sink->dropped();
}

static esp_err_t init(void)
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
    /* The models alone fit a chip with 16 MB, but then no text could be spoken */
    size_t left = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(left >= SPEAKING_BYTES, ESP_ERR_NO_MEM, TAG,
                        "too little PSRAM: %u KB left beside the models, speaking takes %u KB", (unsigned)(left / 1024),
                        SPEAKING_BYTES / 1024);
    return ESP_OK;
}

static void deinit(void)
{
    chibi_tts_close(s_voice);
    chibi_yomi_close(s_reader);
    s_voice = NULL;
    s_reader = NULL;
    heap_caps_free(s_pcm);
    s_pcm = NULL;
    model_unload(&s_voice_blob);
    model_unload(&s_reader_blob);
    chibi_port_esp_deinit();
}

/* False when the request was dropped */
static bool speak_utterance(const uint8_t *ids, const uint8_t *pitch, int n, esp_err_t *err)
{
    chibi_tts_options_t options = CHIBI_TTS_DEFAULTS;
    options.voice = VOICE;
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
    float audio_us = frames * (CHIBI_TTS_HOP * 1e6f / CHIBI_TTS_RATE);
    load_measured(&s_voicing, synth_us / networks_us(audio_us));
    speech_unit_t next[AHEAD_MAX];
    chibi_yomi_ahead_t ahead[AHEAD_MAX];
    int expected = units(ahead, chibi_yomi_ahead(s_reader, ahead, AHEAD_MAX), next);
    if (!s_sink->begin((uint32_t)frames * CHIBI_TTS_HOP, (uint32_t)(load(&s_voicing) * vocoder_us(audio_us)), next,
                       expected)) {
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

static esp_err_t speak(const char *text, const engine_sink_t *sink)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    esp_err_t err = ESP_OK;
    s_sink = sink;
    chibi_yomi_ahead_t sentence = { 0 };
    chibi_yomi_guess(s_reader, text, &sentence, 1);
    int n = chibi_yomi_start(s_reader, text);
    int64_t t = esp_timer_get_time();
    while (n == CHIBI_OK && (n = chibi_yomi_next(s_reader, ids, pitch)) > 0) {
        if (sentence.characters) {      /* the first utterance: the sentence was read for it */
            load_measured(&s_reading, (esp_timer_get_time() - t) / read_us(sentence.characters));
            sentence.characters = 0;
        }
        n = speak_utterance(ids, pitch, n, &err) ? CHIBI_OK : CHIBI_CANCELLED;
    }
    s_sink = NULL;
    if (n < 0 && n != CHIBI_CANCELLED) {
        ESP_LOGE(TAG, "chibi_yomi: %d", n);
        return ESP_FAIL;
    }
    return err;
}

const p4_tts_engine_t p4_tts_japanese = {
    .name = "Japanese", .init = init,
    .deinit = deinit, .complete = complete, .speak = speak, .expect = expect,
};
