/* Development app for components/chibi alone: speaks Japanese text, or prepared phonemes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chibi_port_esp.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"
#include "console.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/stream_buffer.h"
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

#define RING_SECONDS 12
#define RECORD_SECONDS 60

static chibi_tts_t *s_tts;
static chibi_yomi_t *s_yomi;
static StreamBufferHandle_t s_ring;         /* to player_task */
static volatile bool s_playing;
static int16_t *s_record;
static size_t s_recorded;

static void player_task(void *unused)
{
    static int16_t block[240];
    for (;;) {
        size_t n = xStreamBufferReceive(s_ring, block, sizeof block, pdMS_TO_TICKS(20));
        s_playing = n > 0;
        if (n) {
            speaker_write(block, n / sizeof *block);
        }
    }
}

/* What a request took, and what a listener would notice */
typedef struct {
    int64_t start, read_us, voice_us;
    int64_t audio_us;
    int64_t first_us;           /* to the first samples */
    int64_t ends;               /* when what is made so far will have been played */
    int64_t gaps_us;            /* silence because the next part wasn't ready */
    int parts;
} request_t;

static bool speak_symbols(request_t *q, const uint8_t *ids, const uint8_t *pitch, int n,
                          const chibi_tts_options_t *options, sink_t sink)
{
    static int16_t pcm[STEP_FRAMES * CHIBI_TTS_HOP];
    int64_t t = esp_timer_get_time();
    int frames = chibi_tts_begin(s_tts, ids, pitch, n, options);
    if (frames < 0) {
        printf("chibi_tts_begin: %d\n", frames);
        return false;
    }
    q->voice_us += esp_timer_get_time() - t;
    for (;;) {
        t = esp_timer_get_time();
        int count = chibi_tts_step(s_tts, pcm, STEP_FRAMES);
        int64_t now = esp_timer_get_time();
        q->voice_us += now - t;
        if (count == 0) {
            break;
        }
        if (q->audio_us == 0) {
            q->first_us = now - q->start;
            q->ends = now;
        } else if (now > q->ends) {
            q->gaps_us += now - q->ends;
            q->ends = now;
        }
        int64_t us = (int64_t)count * 1000000 / CHIBI_TTS_RATE;
        q->audio_us += us;
        q->ends += us;
        if (sink == PLAY) {
            xStreamBufferSend(s_ring, pcm, count * sizeof *pcm, portMAX_DELAY);
        } else if (sink == RECORD && s_recorded + count <= RECORD_SECONDS * CHIBI_TTS_RATE) {
            memcpy(s_record + s_recorded, pcm, count * sizeof *pcm);
            s_recorded += count;
        }
    }
    q->parts++;
    return true;
}

/* Prints each utterance's symbols and pitch marks, for components/chibi/test/check_board.py. */
static bool read_text(const char *text)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    int n = chibi_yomi_start(s_yomi, text);
    while (n == CHIBI_OK && (n = chibi_yomi_next(s_yomi, ids, pitch)) > 0) {
        printf("symbols ");
        for (int i = 0; i < n; i++) {
            printf("%02x%d", ids[i], pitch[i]);
        }
        printf("\n");
        n = CHIBI_OK;
    }
    return n == 0;
}

static bool speak_text(request_t *q, const char *text, sink_t sink)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    const chibi_tts_options_t options = CHIBI_TTS_DEFAULTS;
    int64_t t = esp_timer_get_time();
    int n = chibi_yomi_start(s_yomi, text);
    while (n == CHIBI_OK && (n = chibi_yomi_next(s_yomi, ids, pitch)) > 0) {
        q->read_us += esp_timer_get_time() - t;
        if (!speak_symbols(q, ids, pitch, n, &options, sink)) {
            return false;
        }
        t = esp_timer_get_time();
        n = CHIBI_OK;
    }
    if (n < 0) {
        printf("chibi_yomi: %d\n", n);
    }
    return n == 0;
}

static void print_request(const request_t *q, const char *name)
{
    printf("audio %5d ms  %.2fx  read %4d  voice %5d ms  first pcm %4d ms  gaps %4d ms  parts %d | %.60s\n",
           (int)(q->audio_us / 1000), (double)q->audio_us / (q->read_us + q->voice_us), (int)(q->read_us / 1000),
           (int)(q->voice_us / 1000), (int)(q->first_us / 1000), (int)(q->gaps_us / 1000), q->parts, name);
}

/* A number is one of UTTERANCES, anything else is text. */
static bool speak(const char *what, sink_t sink, request_t *q)
{
    *q = (request_t){ .start = esp_timer_get_time() };
    char *end;
    long number = strtol(what, &end, 10);
    const char *name = what;
    bool ok;
    if (*what && !*end) {
        if (number < 0 || number >= UTTERANCE_COUNT) {
            return false;
        }
        const utterance_t *u = &UTTERANCES[number];
        name = u->name;
        ok = speak_symbols(q, u->ids, u->pitch, u->n, &u->options, sink);
    } else {
        ok = speak_text(q, what, sink);
    }
    if (ok && q->audio_us) {
        print_request(q, name);
    }
    while (sink == PLAY && (s_playing || !xStreamBufferIsEmpty(s_ring))) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return ok;
}

static bool dump(const char *what)
{
    request_t q;
    s_recorded = 0;
    s_record = heap_caps_malloc(RECORD_SECONDS * CHIBI_TTS_RATE * sizeof *s_record, MALLOC_CAP_SPIRAM);
    bool ok = s_record && speak(what, RECORD, &q);
    if (ok) {
        console_send_pcm(s_record, s_recorded);
    }
    free(s_record);
    return ok;
}

/* Everyday lines of a gadget, short to long */
static const char *const TEXTS[] = {
    "はい、わかりました。",
    "タイマーを五分にセットしました。",
    "午後から雨が降るかもしれないので、傘を持って出かけてください。",
    "富士山の高さは三千七百七十六メートルです。日本で一番高い山です。",
    "カレーを作るには、玉ねぎ、人参、じゃがいも、肉が必要です。まず、鍋に油を入れて中火で熱します。",
    "明日の会議は午前十時から始まりますので、五分前までに集まってください。資料は共有フォルダに入れておきました。",
};

static bool bench(sink_t sink, bool prepared)
{
    request_t all = { 0 };
    printf("CPU %d MHz, L2 %d KB / %d B lines, PSRAM %d MHz\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           CONFIG_CACHE_L2_CACHE_SIZE / 1024, CONFIG_CACHE_L2_CACHE_LINE_SIZE, CONFIG_SPIRAM_SPEED);
    for (int i = 0; i < (prepared ? UTTERANCE_COUNT : (int)(sizeof TEXTS / sizeof TEXTS[0])); i++) {
        char number[4];
        request_t q;
        snprintf(number, sizeof number, "%d", i);
        if (!speak(prepared ? number : TEXTS[i], sink, &q)) {
            return false;
        }
        if (prepared) {
            const chibi_tts_profile_t *p = chibi_tts_profile(s_tts);
            printf("    encoder %d, durations %d, prosody %d, acoustic %d (attention %d), vocoder %d ms\n",
                   (int)(p->encoder / 1000), (int)(p->duration / 1000), (int)(p->prosody / 1000),
                   (int)(p->acoustic / 1000), (int)(p->attention / 1000), (int)(p->vocoder / 1000));
        } else {
            const chibi_yomi_profile_t *p = chibi_yomi_profile(s_yomi);
            printf("    %d characters: encoder %d, slots %d, accent %d, all %d (attention %d) ms\n", p->characters,
                   (int)(p->encoder / 1000), (int)(p->slots / 1000), (int)(p->accent / 1000), (int)(p->total / 1000),
                   (int)(p->attention / 1000));
        }
        all.audio_us += q.audio_us;
        all.read_us += q.read_us;
        all.voice_us += q.voice_us;
    }
    int64_t work = all.read_us + all.voice_us;
    printf("total: %d ms of speech in %d ms, %.3fx real time (reading %d ms)\n", (int)(all.audio_us / 1000),
           (int)(work / 1000), (double)all.audio_us / work, (int)(all.read_us / 1000));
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
    if (strcmp(line, "say") == 0 || strcmp(line, "run") == 0) {
        request_t q;
        return speak(arg, line[0] == 's' ? PLAY : DRAIN, &q);
    }
    if (strcmp(line, "read") == 0) {
        return read_text(arg);
    }
    if (strcmp(line, "dump") == 0) {
        return dump(arg);
    }
    if (strcmp(line, "bench") == 0) {
        return bench(strstr(arg, "play") ? PLAY : DRAIN, strstr(arg, "voice"));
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
        printf("app task: %d bytes of stack never used\n", (int)uxTaskGetStackHighWaterMark(NULL));
        console_print_memory();
        return true;
    }
    printf("say|run|read|dump <text, or 0-%d> | bench [voice] [play] | simd <0|1> | test | volume <0-100> | leave <KB> | mem\n",
           UTTERANCE_COUNT - 1);
    return false;
}

static esp_err_t start(void)
{
    static const char *TAG = "main";
    model_blob_t voice, reader;
    /* First: its DMA buffers need internal RAM, the engine can do without. */
    ESP_RETURN_ON_ERROR(speaker_init(VOLUME), TAG, "speaker");
    ESP_RETURN_ON_ERROR(chibi_port_esp_init(PRIORITY), TAG, "worker");
    ESP_RETURN_ON_ERROR(model_load("ch_tts", "CHTP", true, &voice), TAG, "voice");
    ESP_RETURN_ON_ERROR(model_load("ch_yomi", "CHYP", true, &reader), TAG, "reader");
    console_print_memory();
    chibi_err_t err = chibi_tts_open(&s_tts, voice.data, voice.len, chibi_port_esp());
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "chibi_tts_open: %d", err);
    err = chibi_yomi_open(&s_yomi, reader.data, reader.len, chibi_port_esp());
    ESP_RETURN_ON_FALSE(err == CHIBI_OK, ESP_FAIL, TAG, "chibi_yomi_open: %d", err);
    s_ring = xStreamBufferCreateWithCaps(RING_SECONDS * CHIBI_TTS_RATE * 2, 2, MALLOC_CAP_SPIRAM);
    /* Above synthesis, on the other core: it only copies. */
    ESP_RETURN_ON_FALSE(s_ring && xTaskCreatePinnedToCore(player_task, "player", 4096, NULL, PRIORITY + 1, NULL, 0) ==
                        pdPASS, ESP_ERR_NO_MEM, TAG, "player");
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
