/* Requests, the synthesis task and the ring between it and read(). */
#include "p4_tts.h"

#include <stdlib.h>
#include <string.h>

#include "audio/lk_stream.h"
#include "engine.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "language.h"
#include "sdkconfig.h"

static const char *TAG = "p4_tts";

static SemaphoreHandle_t s_lock;    /* everything below; held only for copies */
static TaskHandle_t s_task;
static lk_stream s_ring;
static uint32_t s_request;          /* the latest start() or cancel() */
static uint32_t s_ring_request;     /* whose audio the ring holds */
static char *s_text;                /* not yet taken by the task */
static p4_tts_state_t s_state;
static p4_tts_stats_t s_stats;
static int64_t s_started_us;
static uint32_t s_underruns0;

/* The task's own */
static uint32_t s_speaking;
static int64_t s_synth_us, s_wait_us, s_samples;
static int64_t s_played_us;         /* when the sentences so far will have been played */
static uint32_t s_waiting;          /* samples of a sentence the ring still holds back */

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static uint32_t since_start_ms(void)
{
    return (uint32_t)((esp_timer_get_time() - s_started_us) / 1000);
}

/* Once the ring lets go of a sentence: how long a listener has waited for it since the one before */
static void count_gap(void)
{
    if (s_waiting && s_ring.sent_released) {
        int64_t now = esp_timer_get_time();
        if (now > s_played_us) {
            s_stats.gap_ms += s_played_us ? (now - s_played_us) / 1000 : 0;
            s_played_us = now;
        }
        s_played_us += (int64_t)s_waiting * 1000000 / P4_TTS_RATE;
        s_waiting = 0;
    }
}

static bool sink_begin(uint32_t samples)
{
    lock();
    bool ours = s_speaking == s_request;
    if (ours) {
        lk_stream_sentence_begin(&s_ring, samples);
        s_waiting = samples;
    }
    unlock();
    return ours;
}

static bool sink_write(const int16_t *pcm, uint32_t n)
{
    for (uint32_t at = 0;;) {
        lock();
        bool ours = s_speaking == s_request;
        if (ours) {
            if (s_samples == 0 && at == 0) {
                s_stats.first_pcm_ms = since_start_ms();
            }
            at += lk_stream_write(&s_ring, pcm + at, n - at);
            count_gap();
        }
        unlock();
        if (!ours) {
            return false;
        }
        if (at == n) {
            s_samples += n;
            return true;
        }
        int64_t t = esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(5));
        s_wait_us += esp_timer_get_time() - t;
    }
}

static bool sink_end(int64_t synth_us)
{
    s_synth_us += synth_us;
    lock();
    bool ours = s_speaking == s_request;
    if (ours) {
        lk_stream_sentence_end(&s_ring, synth_us / 1e6);
        count_gap();
    }
    unlock();
    return ours;
}

static bool sink_dropped(void)
{
    lock();
    bool ours = s_speaking == s_request;
    unlock();
    return !ours;
}

static const engine_sink_t s_sink = {
    .begin = sink_begin, .write = sink_write, .end = sink_end, .dropped = sink_dropped,
};

/* Each stretch in one language to its engine */
static esp_err_t speak(char *text)
{
    esp_err_t err = ESP_OK;
    language_t language;
    size_t n;
    while (err == ESP_OK && !sink_dropped() && (n = language_run(text, &language)) > 0) {
        char next = text[n];
        text[n] = 0;
        err = language == LANGUAGE_JAPANESE ? chibi_engine_speak(text, &s_sink) : leokani_engine_speak(text, &s_sink);
        text[n] = next;
        text += n;
    }
    return err;
}

static void synth_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        lock();
        char *text = s_text;
        s_text = NULL;
        s_speaking = s_request;
        if (text) {
            lk_stream_reset(&s_ring);
            s_ring_request = s_request;
            s_underruns0 = s_ring.underruns;
        }
        unlock();
        if (text) {
            s_synth_us = s_wait_us = s_samples = s_played_us = 0;
            s_waiting = 0;
            int64_t t = esp_timer_get_time();
            esp_err_t err = speak(text);
            int64_t total_us = esp_timer_get_time() - t;
            free(text);
            lock();
            if (s_speaking == s_request) {
                s_stats.audio_ms = (uint32_t)(s_samples * 1000 / P4_TTS_RATE);
                s_stats.synth_ms = (uint32_t)(s_synth_us / 1000);
                s_stats.text_ms = (uint32_t)((total_us - s_synth_us - s_wait_us) / 1000);
                s_state = err == ESP_OK ? P4_TTS_DONE : P4_TTS_FAILED;
            }
            unlock();
        }
    }
}

esp_err_t p4_tts_init(void)
{
    ESP_RETURN_ON_FALSE(!s_task, ESP_ERR_INVALID_STATE, TAG, "already started");
    uint32_t samples = CONFIG_P4_TTS_RING_SECONDS * P4_TTS_RATE;
    int16_t *ring = heap_caps_malloc(samples * sizeof *ring, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(ring && s_lock, ESP_ERR_NO_MEM, TAG, "out of memory");
    lk_stream_init(&s_ring, ring, samples, P4_TTS_RATE);
    s_ring.xrt_est = CONFIG_P4_TTS_INITIAL_SPEED / 100.f;
    /* Leokani first: it is slower without internal RAM, while chibi takes for each sentence what there is. */
    ESP_RETURN_ON_ERROR(leokani_engine_init(), TAG, "Leokani");
    ESP_RETURN_ON_ERROR(chibi_engine_init(), TAG, "chibi");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(synth_task, "p4_tts", 8192, NULL, CONFIG_P4_TTS_TASK_PRIORITY,
                                                &s_task, 1) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

bool p4_tts_start(const char *text)
{
    if (!s_task || !text) {
        return false;
    }
    size_t size = strlen(text) + 1;
    char *copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) {
        return false;
    }
    memcpy(copy, text, size);
    lock();
    char *unread = s_text;
    s_text = copy;
    s_request++;
    s_state = P4_TTS_RUNNING;
    memset(&s_stats, 0, sizeof s_stats);
    s_started_us = esp_timer_get_time();
    unlock();
    free(unread);
    xTaskNotifyGive(s_task);
    return true;
}

size_t p4_tts_read(uint8_t *buf, size_t len)
{
    if (!s_task) {
        return 0;
    }
    lock();
    uint32_t n = 0;
    if (s_ring_request == s_request) {
        n = lk_stream_read(&s_ring, (int16_t *)buf, len / sizeof(int16_t));
        s_stats.underruns = s_ring.underruns - s_underruns0;
        if (n && !s_stats.first_read_ms) {
            s_stats.first_read_ms = since_start_ms();
        }
    }
    unlock();
    return n * sizeof(int16_t);
}

p4_tts_state_t p4_tts_state(void)
{
    if (!s_task) {
        return P4_TTS_IDLE;
    }
    lock();
    p4_tts_state_t state = s_state;
    unlock();
    return state;
}

void p4_tts_cancel(void)
{
    if (!s_task) {
        return;
    }
    lock();
    char *unread = s_text;
    s_text = NULL;
    s_request++;
    s_state = P4_TTS_IDLE;
    unlock();
    free(unread);
}

void p4_tts_stats(p4_tts_stats_t *out)
{
    memset(out, 0, sizeof *out);
    if (s_task) {
        lock();
        *out = s_stats;
        unlock();
    }
}
