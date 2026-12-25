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
#include "schedule.h"
#include "sdkconfig.h"

static const char *TAG = "p4_tts";

static SemaphoreHandle_t s_lock;    /* everything below; held only for copies */
static TaskHandle_t s_task;
static const p4_tts_engine_t *s_engine;
static lk_stream s_ring;
static uint32_t s_request;          /* the latest start() or cancel() */
static uint32_t s_ring_request;     /* whose audio the ring holds */
static char *s_text;                /* not yet taken by the task */
static p4_tts_state_t s_state;
static p4_tts_stats_t s_stats;
static int64_t s_started_us;
static schedule_t s_schedule;
#define AHEAD_MAX 8
static struct {                     /* the one the ring still holds back; none if samples is 0 */
    uint32_t samples, rest_us;
    speech_unit_t next[AHEAD_MAX];
    int n;
} s_unit;
static uint32_t s_underruns0;

/* The task's own */
static uint32_t s_speaking;
static int64_t s_synth_us, s_wait_us, s_samples;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static uint32_t since_start_ms(void)
{
    return (uint32_t)((esp_timer_get_time() - s_started_us) / 1000);
}

/* Once the ring lets go of a unit, with s_lock held */
static void schedule(void)
{
    if (s_unit.samples && s_ring.sent_released) {
        int64_t now = esp_timer_get_time();
        schedule_unit(&s_schedule, now, (uint32_t)((int64_t)s_unit.samples * 1000000 / P4_TTS_RATE), s_unit.rest_us,
                      s_unit.next, s_unit.n);
        s_unit.samples = 0;
        s_stats.gap_ms = (uint32_t)(s_schedule.gap_us / 1000);
    }
}

static bool sink_begin(uint32_t samples, uint32_t rest_us, const speech_unit_t *next, int n)
{
    lock();
    bool ours = s_speaking == s_request;
    if (ours) {
        lk_stream_sentence_begin(&s_ring, samples);
        s_unit.samples = samples;
        s_unit.rest_us = rest_us;
        s_unit.n = n < AHEAD_MAX ? n : AHEAD_MAX;
        for (int i = 0; i < s_unit.n; i++) {
            s_unit.next[i] = next[i];
        }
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
            schedule();
            if (at < n) {               /* full: waiting longer gives nothing */
                schedule_release(&s_schedule, esp_timer_get_time());
            }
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
        schedule();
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
            schedule_reset(&s_schedule, CONFIG_P4_TTS_LONGEST_HOLD_MS * 1000LL);
            s_unit.samples = 0;
        }
        unlock();
        if (text) {
            s_synth_us = s_wait_us = s_samples = 0;
            int64_t t = esp_timer_get_time();
            esp_err_t err = s_engine->speak(text, &s_sink);
            int64_t total_us = esp_timer_get_time() - t;
            free(text);
            lock();
            if (s_speaking == s_request) {
                s_stats.audio_ms = (uint32_t)(s_samples * 1000 / P4_TTS_RATE);
                s_stats.synth_ms = (uint32_t)(s_synth_us / 1000);
                s_stats.text_ms = (uint32_t)((total_us - s_synth_us - s_wait_us) / 1000);
                schedule_release(&s_schedule, esp_timer_get_time());     /* once DONE, read() must not return 0 */
                s_state = err == ESP_OK ? P4_TTS_DONE : P4_TTS_FAILED;
            }
            unlock();
        }
    }
}

esp_err_t p4_tts_init(const p4_tts_engine_t *engine)
{
    ESP_RETURN_ON_FALSE(!s_task && engine, ESP_ERR_INVALID_STATE, TAG, "already started, or no engine");
    s_engine = engine;
    uint32_t samples = CONFIG_P4_TTS_RING_SECONDS * P4_TTS_RATE;
    int16_t *ring = heap_caps_malloc(samples * sizeof *ring, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(ring && s_lock, ESP_ERR_NO_MEM, TAG, "out of memory");
    lk_stream_init(&s_ring, ring, samples, P4_TTS_RATE);
    s_ring.xrt_est = CONFIG_P4_TTS_INITIAL_SPEED / 100.f;
    ESP_RETURN_ON_ERROR(engine->init(), TAG, "%s", engine->name);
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
    if (s_ring_request == s_request && schedule_may_play(&s_schedule, esp_timer_get_time())) {
        n = lk_stream_read(&s_ring, (int16_t *)buf, len / sizeof(int16_t));
        s_stats.underruns = s_ring.underruns - s_underruns0;
        if (n && !s_stats.first_read_ms) {
            s_stats.first_read_ms = since_start_ms();
            s_stats.hold_ms = (uint32_t)((s_schedule.play_at - s_schedule.held_since) / 1000);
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
