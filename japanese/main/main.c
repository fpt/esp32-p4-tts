/* Development app for components/chibi alone: speaks prepared phonemes. The text front end comes later. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chibi_port_esp.h"
#include "chibi_tts.h"
#include "console.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "model_store.h"
#include "sdkconfig.h"
#include "speaker.h"

#define VOLUME 50
#define PRIORITY 2
#define STEP_FRAMES 8

typedef struct {
    const char *name;
    int n;
    uint8_t ids[128], pitch[128];
    chibi_tts_options_t options;
} utterance_t;

#include "utterances.h"

#define UTTERANCE_COUNT ((int)(sizeof UTTERANCES / sizeof UTTERANCES[0]))

typedef enum { DRAIN, PLAY, RECORD } sink_t;

static chibi_tts_t *s_tts;

static bool speak(const utterance_t *u, sink_t sink, int64_t *audio_us, int64_t *synth_us)
{
    static int16_t pcm[STEP_FRAMES * CHIBI_TTS_HOP];
    int64_t start = esp_timer_get_time();
    int frames = chibi_tts_begin(s_tts, u->ids, u->pitch, u->n, &u->options);
    if (frames < 0) {
        printf("chibi_tts_begin: %d\n", frames);
        return false;
    }
    int samples = frames * CHIBI_TTS_HOP, at = 0;
    int16_t *record = sink == RECORD ? heap_caps_malloc(samples * sizeof *record, MALLOC_CAP_SPIRAM) : NULL;
    if (sink == RECORD && !record) {
        return false;
    }
    int64_t synth = esp_timer_get_time() - start, first = 0;
    for (;;) {
        int64_t t = esp_timer_get_time();
        int n = chibi_tts_step(s_tts, pcm, STEP_FRAMES);
        synth += esp_timer_get_time() - t;
        first = first ? first : synth;
        if (n == 0) {
            break;
        }
        if (sink == PLAY) {
            speaker_write(pcm, n);
        } else if (record) {
            memcpy(record + at, pcm, n * sizeof *pcm);
        }
        at += n;
    }
    *audio_us = (int64_t)samples * 1000000 / CHIBI_TTS_RATE;
    *synth_us = synth;
    const chibi_tts_profile_t *p = chibi_tts_profile(s_tts);
    printf("%-13s audio %5d ms  synth %5d ms  %.2fx  first pcm %4d ms | encoder %d, durations %d, prosody %d, "
           "acoustic %d (attention %d), vocoder %d ms\n",
           u->name, (int)(*audio_us / 1000), (int)(synth / 1000), (double)*audio_us / synth, (int)(first / 1000),
           (int)(p->encoder / 1000), (int)(p->duration / 1000), (int)(p->prosody / 1000), (int)(p->acoustic / 1000),
           (int)(p->attention / 1000), (int)(p->vocoder / 1000));
    if (record) {
        console_send_pcm(record, samples);
        free(record);
    }
    return true;
}

static bool bench(sink_t sink)
{
    int64_t audio = 0, synth = 0;
    printf("CPU %d MHz, L2 %d KB / %d B lines, PSRAM %d MHz\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           CONFIG_CACHE_L2_CACHE_SIZE / 1024, CONFIG_CACHE_L2_CACHE_LINE_SIZE, CONFIG_SPIRAM_SPEED);
    for (int i = 0; i < UTTERANCE_COUNT; i++) {
        int64_t a, s;
        if (!speak(&UTTERANCES[i], sink, &a, &s)) {
            return false;
        }
        audio += a;
        synth += s;
    }
    printf("total: %d ms of speech in %d ms, %.3fx real time\n", (int)(audio / 1000), (int)(synth / 1000),
           (double)audio / synth);
    console_print_memory();
    return true;
}

static bool run(char *line)
{
    char *arg = strchr(line, ' ');
    if (arg) {
        *arg++ = 0;
    } else {
        arg = line + strlen(line);
    }
    int number = atoi(arg);
    if (strcmp(line, "say") == 0 || strcmp(line, "dump") == 0 || strcmp(line, "run") == 0) {
        int64_t audio, synth;
        return number >= 0 && number < UTTERANCE_COUNT &&
               speak(&UTTERANCES[number], line[0] == 's' ? PLAY : line[0] == 'd' ? RECORD : DRAIN, &audio, &synth);
    }
    if (strcmp(line, "bench") == 0) {
        return bench(strcmp(arg, "play") == 0 ? PLAY : DRAIN);
    }
    if (strcmp(line, "simd") == 0) {
        chibi_port_esp_set_simd(number);
        return true;
    }
    if (strcmp(line, "test") == 0) {
        int bad = chibi_port_esp_selftest();
        printf("%d of the SIMD products differ from C\n", bad);
        return bad == 0;
    }
    if (strcmp(line, "leave") == 0) {
        console_leave(number);
    }
    if (strcmp(line, "volume") == 0) {
        speaker_volume(number);
        return true;
    }
    if (strcmp(line, "mem") == 0) {
        console_print_memory();
        return true;
    }
    printf("say|run|dump <0-%d> | bench [play] | simd <0|1> | test | volume <0-100> | leave <KB> | mem\n",
           UTTERANCE_COUNT - 1);
    return false;
}

static esp_err_t start(void)
{
    static const char *TAG = "main";
    model_blob_t voice;
    /* First: its DMA buffers need internal RAM, the engine can do without. */
    ESP_RETURN_ON_ERROR(speaker_init(VOLUME), TAG, "speaker");
    ESP_RETURN_ON_ERROR(chibi_port_esp_init(PRIORITY), TAG, "worker");
    ESP_RETURN_ON_ERROR(model_load("ch_tts", "CHTP", true, &voice), TAG, "voice");
    console_print_memory();
    chibi_err_t err = chibi_tts_open(&s_tts, voice.data, voice.len, chibi_port_esp());
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "chibi_tts_open: %d", err);
    console_print_memory();
    return ESP_OK;
}

static void app_task(void *unused)
{
    esp_err_t err = start();
    if (err != ESP_OK) {
        printf("@error %s\n", esp_err_to_name(err));
        vTaskDelete(NULL);
    }
    console_run(run);
}

void app_main(void)
{
    console_init();
    console_print_memory();
    xTaskCreatePinnedToCore(app_task, "app", 12288, NULL, PRIORITY, NULL, 1);
}
