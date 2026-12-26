/* Speaks a few texts, offline, in the language chosen in menuconfig (p4_tts: text to speech > Language). */
#include <inttypes.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_tts.h"
#include "speaker.h"

#if CONFIG_P4_TTS_LANGUAGE_JAPANESE
#define HELLO "こんばんは。今日はどんな一日でしたか？"
#define NUMBERS "明日の会議は午前十時から、東京駅の近くで始まります。参加者は128人です。"
#define LONG "午後から雨が降るかもしれないので、傘を持って出かけてください。"
#define BYE "はい、わかりました。"
static const char *const WRITTEN[] = { "この文は、書かれ", "ている途中から", "話し始めます。続き", "もすぐに読みます。" };
#elif CONFIG_P4_TTS_KITTEN
#include "phonemes.h"

/* What the texts are already: a real one turns words into phonemes. */
static bool already_phonemes(const char *text, char *ipa, size_t size, void *unused)
{
    return strlcpy(ipa, text, size) < size;
}
#else
#define HELLO "Hi! This speech is made on the board, without a network."
#define NUMBERS "Your flight leaves on March 14th at 7:45 AM, and the fare is 219 dollars."
#define LONG "The old lighthouse stood at the edge of the bay for more than a century."
#define BYE "Sure, no problem."
static const char *const WRITTEN[] = { "This text is spo", "ken while it is being writ", "ten. The rest", " follows right away." };
#endif

static const char *TAG = "hello_tts";

/* Plays the current request to its end, or for `limit` samples. */
static esp_err_t play(size_t limit)
{
    static int16_t pcm[240];        /* 10 ms */
    size_t played = 0;
    while (played < limit) {
        p4_tts_state_t state = p4_tts_state();      /* before reading: DONE means that the rest is there to read */
        size_t n = p4_tts_read((uint8_t *)pcm, sizeof pcm) / sizeof pcm[0];
        if (n) {
            speaker_write(pcm, n);                  /* waits while the speaker is busy; use your own output here */
            played += n;
        } else if (state == P4_TTS_RUNNING) {
            vTaskDelay(1);                          /* nothing is ready yet */
        } else if (state == P4_TTS_DONE) {
            break;
        } else {
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

static esp_err_t report(const char *text)
{
    p4_tts_stats_t s;
    p4_tts_stats(&s);
    ESP_LOGI(TAG, "%" PRIu32 " ms of speech in %" PRIu32 " ms, first audio after %" PRIu32 " ms, gaps %" PRIu32 " ms: %s",
             s.audio_ms, s.synth_ms + s.text_ms, s.first_read_ms, s.gap_ms, text);
    return ESP_OK;
}

static esp_err_t say(const char *text)
{
    ESP_RETURN_ON_FALSE(p4_tts_start(text), ESP_FAIL, TAG, "text not taken");
    ESP_RETURN_ON_ERROR(play(SIZE_MAX), TAG, "synthesis failed");
    return report(text);
}

/* A text that is still being written, as a language model's reply is */
static esp_err_t say_as_written(void)
{
    ESP_RETURN_ON_FALSE(p4_tts_open(), ESP_FAIL, TAG, "can't open a request");
    for (int i = 0; i < sizeof WRITTEN / sizeof WRITTEN[0]; i++) {
        ESP_RETURN_ON_FALSE(p4_tts_append(WRITTEN[i]), ESP_FAIL, TAG, "too much text is waiting");
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    p4_tts_finish();
    ESP_RETURN_ON_ERROR(play(SIZE_MAX), TAG, "synthesis failed");
    return report("(in fragments)");
}

static esp_err_t interrupt(void)
{
    ESP_RETURN_ON_FALSE(p4_tts_start(LONG), ESP_FAIL, TAG, "text not taken");
    ESP_RETURN_ON_ERROR(play(P4_TTS_RATE), TAG, "synthesis failed");    /* one second of it */
    p4_tts_cancel();                                /* p4_tts_start() alone would replace it too */
    return say(BYE);
}

static esp_err_t run(void)
{
#if CONFIG_P4_TTS_KITTEN
    p4_tts_set_phonemizer(already_phonemes, NULL);
#endif
    ESP_RETURN_ON_ERROR(p4_tts_init(P4_TTS_ENGINE), TAG, "no speech: are the models on the board? See README.md");
    ESP_RETURN_ON_ERROR(speaker_init(50), TAG, "no speaker");
    ESP_RETURN_ON_ERROR(say(HELLO), TAG, "hello");
    ESP_RETURN_ON_ERROR(say(NUMBERS), TAG, "numbers");
    ESP_RETURN_ON_ERROR(say_as_written(), TAG, "fragments");
    return interrupt();
}

void app_main(void)
{
    esp_err_t err = run();
    ESP_LOGI(TAG, "%s", err == ESP_OK ? "all done" : esp_err_to_name(err));
}
