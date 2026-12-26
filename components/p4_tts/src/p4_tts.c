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

#if !CONFIG_SPIRAM || CONFIG_FREERTOS_UNICORE
#error "p4_tts needs PSRAM (CONFIG_SPIRAM) and both cores"
#endif

static const char *TAG = "p4_tts";

typedef struct {
    char *bytes;                    /* `size` and a NUL; NULL if there are none */
    size_t size;
} text_t;

static SemaphoreHandle_t s_lock;    /* everything below; held only for copies */
static TaskHandle_t s_task;
static const p4_tts_engine_t *s_engine;
static lk_stream s_ring;
static uint32_t s_request;          /* the latest start() or cancel() */
static uint32_t s_ring_request;     /* whose audio the ring holds */
static text_t s_text;               /* not yet taken by the task */
static size_t s_waiting_bytes;      /* of it and of the task's own that aren't spoken yet */
static bool s_finished;             /* no more will come */
static int64_t s_text_us;           /* when the last came */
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
static int64_t s_synth_us, s_wait_us, s_busy_us, s_samples;
static text_t s_pending;            /* the text to speak */
static bool s_first, s_failed;
static volatile bool s_stop;        /* set by p4_tts_deinit() */

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static bool text_add(text_t *t, const char *more, size_t size)
{
    if (!size) {
        return true;
    }
    char *bytes = heap_caps_realloc(t->bytes, t->size + size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!bytes) {
        return false;
    }
    memcpy(bytes + t->size, more, size);
    t->bytes = bytes;
    t->size += size;
    bytes[t->size] = 0;
    return true;
}

/* Without its first `size` bytes */
static void text_drop(text_t *t, size_t size)
{
    if (size == t->size) {
        free(t->bytes);
        *t = (text_t){ 0 };
    } else {
        t->size -= size;
        memmove(t->bytes, t->bytes + size, t->size + 1);
    }
}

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

static bool take_text(bool *finished, bool *settled);

static bool sink_begin(uint32_t samples, uint32_t rest_us, const speech_unit_t *next, int n)
{
    speech_unit_t later[AHEAD_MAX];
    int more = 0;
    bool finished, settled;
    if (s_engine->expect && n < AHEAD_MAX && take_text(&finished, &settled) && s_pending.size) {
        more = s_engine->expect(s_pending.bytes, later, AHEAD_MAX - n);
    }
    lock();
    bool ours = s_speaking == s_request;
    if (ours) {
        lk_stream_sentence_begin(&s_ring, samples);
        s_unit.samples = samples;
        s_unit.rest_us = rest_us;
        n = n < AHEAD_MAX ? n : AHEAD_MAX;
        s_unit.n = n + more;
        for (int i = 0; i < s_unit.n; i++) {
            s_unit.next[i] = i < n ? next[i] : later[i - n];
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

/* Moves what append() left to the task's own text. False when the request is over. */
static bool take_text(bool *finished, bool *settled)
{
    lock();
    bool ours = s_speaking == s_request && s_state == P4_TTS_RUNNING;
    text_t more = { 0 };
    if (ours) {
        more = s_text;
        s_text = (text_t){ 0 };
        *finished = s_finished;
        *settled = esp_timer_get_time() - s_text_us >= CONFIG_P4_TTS_SETTLE_MS * 1000LL;
    }
    unlock();
    if (more.bytes) {
        ours = text_add(&s_pending, more.bytes, more.size) && ours;     /* no memory: ends as FAILED */
        s_failed = s_failed || !ours;
    }
    free(more.bytes);
    return ours;
}

/* The first `size` bytes of the pending text, spoken */
static esp_err_t speak(size_t size)
{
    char *piece = heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!piece) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(piece, s_pending.bytes, size);
    piece[size] = 0;
    /* While the last unit was made, this one may still have been in writing. */
    speech_unit_t next[AHEAD_MAX];
    int n = s_engine->expect ? s_engine->expect(s_pending.bytes, next, AHEAD_MAX) : 0;
    text_drop(&s_pending, size);
    lock();
    if (s_speaking == s_request) {
        s_waiting_bytes -= size;
        if (n) {
            schedule_again(&s_schedule, esp_timer_get_time(), next, n);
        }
        if (s_first) {
            s_stats.first_text_ms = since_start_ms();
        }
    }
    unlock();
    int64_t t = esp_timer_get_time();
    esp_err_t err = s_engine->speak(piece, &s_sink);
    s_busy_us += esp_timer_get_time() - t;
    free(piece);
    return err;
}

static void begin_request(void)
{
    text_drop(&s_pending, s_pending.size);
    s_synth_us = s_wait_us = s_busy_us = s_samples = 0;
    s_failed = false;
    lock();
    s_speaking = s_request;
    if (s_state == P4_TTS_RUNNING) {
        lk_stream_reset(&s_ring);
        s_ring_request = s_request;
        s_underruns0 = s_ring.underruns;
        schedule_reset(&s_schedule, CONFIG_P4_TTS_LONGEST_HOLD_MS * 1000LL);
        s_unit.samples = 0;
    }
    unlock();
}

/* Speaks what is complete. True if the request goes on: more text may come. */
static bool work(void)
{
    bool first = s_speaking != s_request, finished = false, settled = false;      /* only the task writes s_speaking */
    if (first) {
        begin_request();
        s_first = true;
    }
    for (;;) {
        bool ours = take_text(&finished, &settled);
        if (!ours && !s_failed) {
            return false;
        }
        size_t n = s_pending.size && !s_failed ? s_engine->complete(s_pending.bytes, s_first, settled) : 0;
        n = n || !finished ? n : s_pending.size;
        if (n) {
            if (speak(n) != ESP_OK) {
                s_failed = true;
            }
            s_first = false;
        }
        bool over = s_failed || (finished && !s_pending.size);
        lock();
        if (s_speaking == s_request) {
            s_stats.audio_ms = (uint32_t)(s_samples * 1000 / P4_TTS_RATE);
            s_stats.synth_ms = (uint32_t)(s_synth_us / 1000);
            s_stats.text_ms = (uint32_t)((s_busy_us - s_synth_us - s_wait_us) / 1000);
            if (over) {
                schedule_release(&s_schedule, esp_timer_get_time());     /* once DONE, read() must not return 0 */
                s_state = s_failed ? P4_TTS_FAILED : P4_TTS_DONE;
            }
        }
        unlock();
        if (over || !n) {
            return !over;
        }
    }
}

static void synth_task(void *arg)
{
    for (bool open = false;;) {
        /* While text may come: also look whether it has settled */
        ulTaskNotifyTake(pdTRUE, open ? pdMS_TO_TICKS(CONFIG_P4_TTS_SETTLE_MS / 2) : portMAX_DELAY);
        if (s_stop) {
            vTaskSuspend(NULL);     /* p4_tts_deinit() deletes it */
        }
        open = work();
    }
}

/* What init() took, or the part of it that it got. The task is gone, or never was. */
static void release(void)
{
    s_engine->deinit();
    s_engine = NULL;
    heap_caps_free(s_ring.buf);
    s_ring = (lk_stream){ 0 };
    if (s_lock) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
    }
}

static esp_err_t start(void)
{
    uint32_t samples = CONFIG_P4_TTS_RING_SECONDS * P4_TTS_RATE;
    int16_t *ring = heap_caps_malloc(samples * sizeof *ring, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lk_stream_init(&s_ring, ring, samples, P4_TTS_RATE);
    s_ring.xrt_est = CONFIG_P4_TTS_INITIAL_SPEED / 100.f;
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(ring && s_lock, ESP_ERR_NO_MEM, TAG, "out of memory");
    ESP_RETURN_ON_ERROR(s_engine->init(), TAG, "%s", s_engine->name);
    s_stop = false;
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(synth_task, "p4_tts", CONFIG_P4_TTS_STACK_KB * 1024, NULL, CONFIG_P4_TTS_TASK_PRIORITY,
                                                &s_task, 1) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

esp_err_t p4_tts_init(const p4_tts_engine_t *engine)
{
    ESP_RETURN_ON_FALSE(!s_task && engine, ESP_ERR_INVALID_STATE, TAG, "already started, or no engine");
    s_engine = engine;
    esp_err_t err = start();
    if (err != ESP_OK) {
        s_task = NULL;
        release();
    }
    return err;
}

void p4_tts_deinit(void)
{
    if (!s_task) {
        return;
    }
    p4_tts_cancel();                /* the engine then leaves what it is making */
    s_stop = true;
    xTaskNotifyGive(s_task);
    while (eTaskGetState(s_task) != eSuspended) {
        vTaskDelay(1);
    }
    vTaskDelete(s_task);
    s_task = NULL;
    text_drop(&s_pending, s_pending.size);
    release();
}

bool p4_tts_open(void)
{
    if (!s_task) {
        return false;
    }
    lock();
    char *unread = s_text.bytes;
    s_text = (text_t){ 0 };
    s_waiting_bytes = 0;
    s_finished = false;
    s_request++;
    s_state = P4_TTS_RUNNING;
    memset(&s_stats, 0, sizeof s_stats);
    s_started_us = s_text_us = esp_timer_get_time();
    unlock();
    free(unread);
    xTaskNotifyGive(s_task);
    return true;
}

static bool append(const char *text, bool finish)
{
    if (!s_task || !text) {
        return false;
    }
    size_t size = strlen(text);
    lock();
    bool ok = s_state == P4_TTS_RUNNING && !s_finished &&
              (!s_waiting_bytes || s_waiting_bytes + size <= CONFIG_P4_TTS_TEXT_KB * 1024) &&
              text_add(&s_text, text, size);
    if (ok) {
        s_waiting_bytes += size;
        s_finished = finish;
        s_text_us = size ? esp_timer_get_time() : s_text_us;
    }
    unlock();
    xTaskNotifyGive(s_task);
    return ok;
}

bool p4_tts_append(const char *text)
{
    return append(text, false);
}

void p4_tts_finish(void)
{
    append("", true);
}

bool p4_tts_start(const char *text)
{
    if (!text || !p4_tts_open()) {
        return false;
    }
    if (!append(text, true)) {
        p4_tts_cancel();
        return false;
    }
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
    char *unread = s_text.bytes;
    s_text = (text_t){ 0 };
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
