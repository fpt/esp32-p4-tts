/* Development app: drives p4_tts from the serial console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_tts.h"
#include "sdkconfig.h"
#include "speaker.h"
#include "texts.h"

#define DUMP_SECONDS 60
#define VOLUME 50

typedef enum { DRAIN, PLAY, RECORD } sink_t;

static int16_t *s_record;       /* DUMP_SECONDS, in PSRAM, while dumping */
static size_t s_recorded;       /* samples */

/* Speaks the text to its end. DRAIN reads as fast as it comes. */
static bool speak(const char *text, sink_t sink)
{
    static int16_t block[240];
    if (!p4_tts_start(text)) {
        return false;
    }
    for (;;) {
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

static void print_stats(const char *text, sink_t sink)
{
    p4_tts_stats_t s;
    p4_tts_stats(&s);
    printf("audio %5lu ms  %.2fx  voice %5lu ms  text %4lu ms  first pcm %4lu ms  first read %4lu ms  gaps %3lu ms | %.45s\n",
           s.audio_ms, (double)s.audio_ms / (s.synth_ms + s.text_ms + 1), s.synth_ms, s.text_ms, s.first_pcm_ms,
           s.first_read_ms, s.gap_ms, text);
    if (sink == PLAY && s.underruns) {      /* DRAIN always outruns the engine */
        printf("%lu underruns\n", s.underruns);
    }
}

#define COUNT(a) (int)(sizeof(a) / sizeof(a)[0])

static bool bench_texts(const char *name, const char *const *texts, int n, sink_t sink)
{
    uint32_t audio = 0, synth = 0, text = 0;
    for (int i = 0; i < n; i++) {
        if (!speak(texts[i], sink)) {
            return false;
        }
        print_stats(texts[i], sink);
        p4_tts_stats_t s;
        p4_tts_stats(&s);
        audio += s.audio_ms;
        synth += s.synth_ms;
        text += s.text_ms;
    }
    printf("%s: %lu ms of speech, %.3fx real time, %.3fx the voice alone\n", name, audio,
           (double)audio / (synth + text), (double)audio / synth);
    return true;
}

/* All of them, or those named: en, ja, mixed. "play" to hear them. */
static bool bench(const char *arg)
{
    sink_t sink = strstr(arg, "play") ? PLAY : DRAIN;
    bool en = strstr(arg, "en"), ja = strstr(arg, "ja"), mixed = strstr(arg, "mixed"), all = !(en || ja || mixed);
    printf("CPU %d MHz, L2 %d KB / %d B lines, PSRAM %d MHz\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           CONFIG_CACHE_L2_CACHE_SIZE / 1024, CONFIG_CACHE_L2_CACHE_LINE_SIZE, CONFIG_SPIRAM_SPEED);
    bool ok = (!(en || all) || bench_texts("English", ENGLISH, COUNT(ENGLISH), sink)) &&
              (!(ja || all) || bench_texts("Japanese", JAPANESE, COUNT(JAPANESE), sink)) &&
              (!(mixed || all) || bench_texts("mixed", MIXED, COUNT(MIXED), sink));
    console_print_memory();
    return ok;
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
static bool test_replacing(const char *longer, const char *text)
{
    static uint8_t buf[960];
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

static bool test_requests(void)
{
    return test_replacing(ENGLISH[5], ENGLISH[0]) && test_replacing(JAPANESE[5], ENGLISH[0]) &&
           test_replacing(ENGLISH[5], JAPANESE[0]) && test_replacing(JAPANESE[5], JAPANESE[0]);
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
    if (strcmp(line, "bench") == 0) {
        return bench(arg);
    }
    if (strcmp(line, "dump") == 0) {
        return dump(arg);
    }
    if (strcmp(line, "leave") == 0) {
        console_leave(atoi(arg));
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
    printf("say <text> | bench [en] [ja] [mixed] [play] | dump <text> | volume <0-100> | leave <KB> | mem | test\n");
    return false;
}

void app_main(void)
{
    console_init();
    console_print_memory();
    int64_t t = esp_timer_get_time();
    esp_err_t err = p4_tts_init();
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
