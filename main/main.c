/* Development app: drives p4_tts from the serial console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_tts.h"
#include "sdkconfig.h"
#include "speaker.h"
#include "texts.h"

#define DUMP_SECONDS 60
#define VOLUME 50

#if CONFIG_P4_TTS_KITTEN
/* There is no phonemizer here: `say` and the others take phonemes. */
static bool already_phonemes(const char *text, char *ipa, size_t size, void *unused)
{
    return strlcpy(ipa, text, size) < size;
}
#endif

typedef enum { DRAIN, PLAY, RECORD } sink_t;

static int16_t *s_record;       /* DUMP_SECONDS, in PSRAM, while dumping */
static size_t s_recorded;       /* samples */

#if CONFIG_P4_TTS_LANGUAGE_JAPANESE
#define WRITER_RATE 120         /* bytes a second: 40 characters */
#else
#define WRITER_RATE 160
#endif

/* The part of `text` that a writer at `rate` bytes a second has written since the last call, in fragments of odd sizes
 * that don't respect characters. True once all of it has been given. */
static bool write_text(const char *text, int rate, int64_t since_us, size_t *given)
{
    size_t size = strlen(text), due = (size_t)((esp_timer_get_time() - since_us) * rate / 1000000);
    while (*given < size && *given < due) {
        char fragment[12];
        size_t n = 1 + (*given * 7 + 3) % 11;
        n = n < size - *given ? n : size - *given;
        memcpy(fragment, text + *given, n);
        fragment[n] = 0;
        if (!p4_tts_append(fragment)) {
            return false;
        }
        *given += n;
    }
    return *given == size;
}

/* Speaks the text to its end. DRAIN reads as fast as it comes. With a rate, the text comes in fragments. */
static bool speak_at(const char *text, int rate, sink_t sink)
{
    static int16_t block[240];
    int64_t start = esp_timer_get_time();
    size_t given = 0;
    bool finished = !rate;
    if (rate ? !p4_tts_open() : !p4_tts_start(text)) {
        return false;
    }
    for (;;) {
        if (!finished && write_text(text, rate, start, &given)) {
            p4_tts_finish();
            finished = true;
        }
        p4_tts_state_t state = p4_tts_state();      /* before reading: see p4_tts.h */
        size_t n = p4_tts_read((uint8_t *)block, sizeof block) / sizeof block[0];
        if (n == 0) {
            if (state != P4_TTS_RUNNING) {
                return state == P4_TTS_DONE;
            }
            vTaskDelay(1);
        } else if (sink == PLAY) {
            speaker_write(block, n);
        } else if (sink == RECORD && s_recorded + n <= DUMP_SECONDS * P4_TTS_RATE) {
            memcpy(s_record + s_recorded, block, n * sizeof block[0]);
            s_recorded += n;
        }
    }
}

static bool speak(const char *text, sink_t sink)
{
    return speak_at(text, 0, sink);
}

static void print_stats(const char *text, sink_t sink)
{
    p4_tts_stats_t s;
    p4_tts_stats(&s);
    printf("audio %5lu ms  %.2fx  voice %5lu ms  text %4lu ms  first text %4lu  pcm %4lu  held %4lu  read %4lu ms  "
           "gaps %3lu ms | %.45s\n", s.audio_ms, (double)s.audio_ms / (s.synth_ms + s.text_ms + 1), s.synth_ms, s.text_ms,
           s.first_text_ms, s.first_pcm_ms, s.hold_ms, s.first_read_ms, s.gap_ms, text);
    if (sink == PLAY && s.underruns) {      /* DRAIN always outruns the engine */
        printf("%lu underruns\n", s.underruns);
    }
}

/* Takes this much of core 1 from the engine, as an application's display would: a "frame" every 33 ms that copies PSRAM */
static volatile int s_load_percent;

static void load_task(void *unused)
{
    enum { FRAME_MS = 33, BYTES = 64 * 1024 };
    uint8_t *pixels = heap_caps_malloc(2 * BYTES, MALLOC_CAP_SPIRAM);
    for (TickType_t next = xTaskGetTickCount();;) {
        int64_t end = esp_timer_get_time() + FRAME_MS * 10 * s_load_percent;
        while (pixels && esp_timer_get_time() < end) {
            memcpy(pixels, pixels + BYTES, BYTES);
        }
        vTaskDelayUntil(&next, pdMS_TO_TICKS(FRAME_MS));
    }
}

static bool load(int percent)
{
    static TaskHandle_t task;
    s_load_percent = percent;
    return percent >= 0 && percent <= 90 &&
           (task || xTaskCreatePinnedToCore(load_task, "load", 3072, NULL, 5, &task, 1) == pdPASS);
}

/* With a rate, as if the texts were being written. */
static bool bench(int rate, sink_t sink)
{
    uint32_t audio = 0, synth = 0, text = 0, gaps = 0;
    printf("CPU %d MHz, L2 %d KB / %d B lines, PSRAM %d MHz\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           CONFIG_CACHE_L2_CACHE_SIZE / 1024, CONFIG_CACHE_L2_CACHE_LINE_SIZE, CONFIG_SPIRAM_SPEED);
    for (int i = 0; i < TEXT_COUNT; i++) {
        if (!speak_at(TEXTS[i], rate, sink)) {
            return false;
        }
        print_stats(TEXTS[i], sink);
        p4_tts_stats_t s;
        p4_tts_stats(&s);
        audio += s.audio_ms;
        synth += s.synth_ms;
        text += s.text_ms;
        gaps += s.gap_ms;
    }
    printf("total: %lu ms of speech, %.3fx real time, %.3fx the voice alone, gaps %lu ms\n", audio,
           (double)audio / (synth + text), (double)audio / synth, gaps);
    console_print_memory();
    return true;
}

static bool dump(const char *text)
{
    s_recorded = 0;
    s_record = heap_caps_malloc(DUMP_SECONDS * P4_TTS_RATE * sizeof *s_record, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = s_record && speak(text, RECORD);
    if (ok) {
        print_stats(text, RECORD);
        console_send_pcm(s_record, s_recorded);
    }
    free(s_record);
    return ok;
}

/* Replaced and cancelled requests must leave no audio behind, and the next one must be whole. */
static bool test_replacing(void)
{
    static uint8_t buf[960];
    const char *longer = LONG, *text = SHORT;
    if (!speak(text, DRAIN)) {
        return false;
    }
    p4_tts_stats_t whole, again;
    p4_tts_stats(&whole);
    printf("\"%.30s\" alone: first pcm after %lu ms\n", text, whole.first_pcm_ms);
    for (int ms = 0; ms <= 1200; ms += 150) {
        p4_tts_start(longer);
        vTaskDelay(pdMS_TO_TICKS(ms));
        int64_t t = esp_timer_get_time();
        p4_tts_cancel();
        size_t left = p4_tts_read(buf, sizeof buf);
        int cancel_us = (int)(esp_timer_get_time() - t);
        if (p4_tts_state() != P4_TTS_IDLE || left) {
            printf("after cancel at %d ms: state %d, %u bytes\n", ms, p4_tts_state(), (unsigned)left);
            return false;
        }
        p4_tts_start(longer);
        vTaskDelay(pdMS_TO_TICKS(ms));
        if (!speak(text, DRAIN)) {      /* replaces it */
            return false;
        }
        p4_tts_stats(&again);
        printf("%4d ms: cancel took %d us; the next request made %lu of %lu ms, first pcm after %lu ms\n", ms, cancel_us,
               again.audio_ms, whole.audio_ms, again.first_pcm_ms);
        if (again.audio_ms != whole.audio_ms) {
            return false;
        }
    }
    return true;
}

/* Texts in fragments must sound like the whole, and one that stops must not stop the next. */
static bool test_streaming(void)
{
    p4_tts_stats_t whole, parts;
    for (int i = 0; i < TEXT_COUNT; i += 3) {
        bool ok = speak(TEXTS[i], DRAIN);
        p4_tts_stats(&whole);
        ok = ok && speak_at(TEXTS[i], 4000, DRAIN);
        p4_tts_stats(&parts);
        printf("in fragments: %lu of %lu ms\n", parts.audio_ms, whole.audio_ms);
        if (!ok || parts.audio_ms != whole.audio_ms) {
            return false;
        }
    }
    /* Nothing comes after the first sentence: it is spoken, and the request stays open. */
    speak(SHORT, DRAIN);
    p4_tts_stats(&whole);
    p4_tts_open();
    p4_tts_append(SHORT);
    int64_t t = esp_timer_get_time();
    do {
        vTaskDelay(10);
        p4_tts_stats(&parts);
    } while (parts.audio_ms < whole.audio_ms && esp_timer_get_time() - t < 5000000);
    printf("before a pause: %lu of %lu ms, first text after %lu ms, state %d\n", parts.audio_ms, whole.audio_ms,
           parts.first_text_ms, p4_tts_state());
    if (parts.audio_ms != whole.audio_ms || p4_tts_state() != P4_TTS_RUNNING) {
        return false;
    }
    /* Too much text is refused, and after a cancel all of it is. */
    int taken = 0;
    while (taken < 1000 && p4_tts_append(LONG)) {
        taken++;
    }
    p4_tts_cancel();
    printf("%d long texts taken before it was full\n", taken);
    if (taken == 0 || taken == 1000 || p4_tts_append(SHORT) || p4_tts_state() != P4_TTS_IDLE) {
        return false;
    }
    p4_tts_open();
    p4_tts_finish();        /* nothing to say */
    for (int i = 0; i < 100 && p4_tts_state() == P4_TTS_RUNNING; i++) {     /* the engine leaves the cancelled one first */
        vTaskDelay(10);
    }
    return p4_tts_state() == P4_TTS_DONE && speak(SHORT, DRAIN);
}

/* Unloading must give all memory back, also in the middle of a sentence, and speech must work after loading again. */
static bool test_unloading(void)
{
    enum { INTERNAL = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT };
    p4_tts_stats_t whole, again;
    size_t internal = 0, psram = 0;
    if (!speak(SHORT, DRAIN)) {
        return false;
    }
    p4_tts_stats(&whole);
    for (int ms = 0; ms <= 1500; ms += 250) {
        p4_tts_start(LONG);
        vTaskDelay(pdMS_TO_TICKS(ms));
        int64_t t = esp_timer_get_time();
        p4_tts_deinit();
        int took = (int)((esp_timer_get_time() - t) / 1000);
        size_t internal_now = heap_caps_get_free_size(INTERNAL), psram_now = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        printf("unloaded %4d ms into a text, in %d ms: internal %u, psram %u free\n", ms, took, (unsigned)internal_now,
               (unsigned)psram_now);
        if (p4_tts_start(SHORT) || p4_tts_state() != P4_TTS_IDLE) {     /* nothing is there to speak it */
            return false;
        }
        p4_tts_deinit();        /* twice does no harm */
        internal = internal ? internal : internal_now;
        psram = psram ? psram : psram_now;
        if (internal_now != internal || psram_now != psram) {
            return false;
        }
        if (p4_tts_init(P4_TTS_ENGINE) != ESP_OK || !speak(SHORT, DRAIN)) {
            return false;
        }
        p4_tts_stats(&again);
        if (again.audio_ms != whole.audio_ms) {
            return false;
        }
    }
    return true;
}

/* Texts that made versions before 0.2.1 read outside their buffers or run out of memory: many marks after a word, and U+1680, a space */
static bool test_odd_texts(void)
{
    enum { MARKS = 1500 };
    static char marks[MARKS + 2];
    memset(marks, '!', MARKS + 1);
    marks[0] = 'a';
    const char *const odd[] = { "\u1680", marks, "\u1680a\u1680 !\u1680" };
    for (int i = 0; i < 3; i++) {
        int64_t t = esp_timer_get_time();
        p4_tts_start(odd[i]);
        while (p4_tts_state() == P4_TTS_RUNNING && esp_timer_get_time() - t < 60000000) {
            static uint8_t buf[960];
            if (!p4_tts_read(buf, sizeof buf)) {
                vTaskDelay(1);
            }
        }
        printf("odd text %d: state %d after %d ms\n", i, p4_tts_state(), (int)((esp_timer_get_time() - t) / 1000));
        if (p4_tts_state() != P4_TTS_DONE) {
            return false;
        }
    }
    return speak(SHORT, DRAIN);
}

/* Applications write flash whenever they like (settings, files), also while a text is spoken or a model loaded. The NVS partition, which
 * this app doesn't use, is written and erased over and over. Versions before 0.2.2 stopped the chip here in English. */
static volatile bool s_erasing;
static volatile int s_erased;       /* sectors; -1 on an error */
static volatile TaskHandle_t s_eraser;

static void erase_task(void *unused)
{
    enum { SECTOR = 4096 };
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NULL);
    uint8_t bytes[256] = { 0 };
    while (s_erasing && s_erased >= 0) {
        size_t at = part ? s_erased % (part->size / SECTOR) * SECTOR : 0;
        bool ok = part && esp_partition_write(part, at, bytes, sizeof bytes) == ESP_OK &&
                  esp_partition_erase_range(part, at, SECTOR) == ESP_OK;
        s_erased = ok ? s_erased + 1 : -1;
        /* An erase takes 34 ms, in which ESP-IDF keeps the core busy: without a pause this task would leave speech nothing of core 0.
         * No pause is longer than the text of a sentence takes, so that some of it is read during an erase. */
        vTaskDelay(pdMS_TO_TICKS(66));
    }
    s_eraser = NULL;
    vTaskDelete(NULL);
}

static bool test_erasing(void)
{
    p4_tts_stats_t whole, again;
    if (!speak(LONG, DRAIN)) {
        return false;
    }
    p4_tts_stats(&whole);
    print_stats(LONG, DRAIN);
    s_erasing = true;
    s_erased = 0;
    TaskHandle_t task;
    if (xTaskCreatePinnedToCore(erase_task, "erase", 4096, NULL, 5, &task, 0) != pdPASS) {
        return false;
    }
    s_eraser = task;
    bool ok = true;
    for (int i = 0; i < 2 && ok; i++) {
        if (i == 1) {
            int64_t t = esp_timer_get_time();
            p4_tts_deinit();
            ok = p4_tts_init(P4_TTS_ENGINE) == ESP_OK;
            printf("loaded in %d ms while flash is erased\n", (int)((esp_timer_get_time() - t) / 1000));
        }
        ok = ok && speak(LONG, DRAIN);
        p4_tts_stats(&again);
        print_stats(LONG, DRAIN);
        ok = ok && again.audio_ms == whole.audio_ms;
    }
    s_erasing = false;
    while (s_eraser) {
        vTaskDelay(1);
    }
    printf("%d sectors erased meanwhile\n", s_erased);
    return ok && s_erased > 0;
}

static bool test_requests(void)
{
    return test_odd_texts() && test_replacing() && test_streaming() && test_unloading() && test_erasing();
}

static bool run(char *line)
{
    char *arg = strchr(line, ' ');
    if (arg) {
        *arg++ = 0;
    } else {
        arg = line + strlen(line);
    }
    if (strcmp(line, "say") == 0) {
        bool ok = speak(arg, PLAY);
        print_stats(arg, PLAY);
        return ok;
    }
    if (strcmp(line, "stream") == 0) {
        bool ok = speak_at(arg, WRITER_RATE, PLAY);
        print_stats(arg, PLAY);
        return ok;
    }
    if (strcmp(line, "bench") == 0) {
        return bench(strstr(arg, "stream") ? WRITER_RATE : 0, strstr(arg, "play") ? PLAY : DRAIN);
    }
    if (strcmp(line, "dump") == 0) {
        return dump(arg);
    }
    if (strcmp(line, "time") == 0) {
        bool ok = speak(arg, DRAIN);
        print_stats(arg, DRAIN);
        return ok;
    }
    if (strcmp(line, "load") == 0) {
        return load(atoi(arg));
    }
    if (strcmp(line, "leave") == 0) {
        char *psram_mb = strchr(arg, ' ');
        console_leave(atoi(arg), psram_mb ? atoi(psram_mb) : 0);
    }
    if (strcmp(line, "volume") == 0) {
        speaker_volume(atoi(arg));
        return true;
    }
    if (strcmp(line, "mem") == 0) {
        printf("synthesis task: %d bytes of stack never used\n",
               (int)uxTaskGetStackHighWaterMark(xTaskGetHandle("p4_tts")));
        console_print_memory();
        return true;
    }
    if (strcmp(line, "test") == 0) {
        return test_requests();
    }
    if (strcmp(line, "erase") == 0) {
        return test_erasing();
    }
    printf("say <text> | time <text> | load <percent> | stream <text> | bench [stream] [play] | dump <text> | volume <0-100> | leave <KB> [<MB of PSRAM>] | mem | erase | test\n");
    return false;
}

void app_main(void)
{
    console_init();
    console_print_memory();
    int64_t t = esp_timer_get_time();
#if CONFIG_P4_TTS_KITTEN
    esp_log_level_set("kitten", ESP_LOG_DEBUG);
    p4_tts_set_phonemizer(already_phonemes, NULL);
#endif
    esp_err_t err = p4_tts_init(P4_TTS_ENGINE);
    if (err == ESP_OK) {
        printf("models loaded in %d ms\n", (int)((esp_timer_get_time() - t) / 1000));
        err = speaker_init(VOLUME);
    }
    console_print_memory();
    if (err != ESP_OK) {
        printf("@error %s\n", esp_err_to_name(err));
        return;
    }
    console_run(run);
}
