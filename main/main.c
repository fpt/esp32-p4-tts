/*
 * Development app: drives p4_tts from the serial console. Each command ends with a line starting "@ok" or
 * "@error", which tools/board.py waits for.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p4_tts.h"
#include "sdkconfig.h"
#include "speaker.h"

#define LINE_MAX_BYTES 2000
#define DUMP_SECONDS 60
#define VOLUME 50
#define LEAVE_MAGIC 0x4c454156

/* Leokani's own samples cover greetings, numbers, units and names; short ones show latency, long ones speed. */
static const char *const BENCH[] = {
    "Sure, no problem.",
    "Hello! I'm a small text-to-speech model, and I run on an ordinary computer.",
    "That sounds like a great plan! Let me know how it goes, and good luck tomorrow.",
    "Your flight leaves on March 14th at 7:45 AM, and the fare is 219 dollars.",
    "Maria Gonzalez and Hiroshi Tanaka are meeting Dr. Okafor in Minneapolis on Friday.",
    "The old lighthouse stood at the edge of the bay for more than a century, and every evening the keeper "
    "climbed one hundred and twelve steps to light the lamp.",
};

typedef enum { DRAIN, PLAY, RECORD } sink_t;

/* Survives esp_restart(): the internal RAM to leave free before p4_tts starts, as in a bigger app */
static RTC_NOINIT_ATTR struct { uint32_t magic, kb; } s_leave;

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
    printf("audio %5lu ms  synth %5lu ms  %.2fx  text %3lu ms  first pcm %4lu ms  first read %4lu ms  | %.40s\n", s.audio_ms, s.synth_ms, s.synth_ms ? (double)s.audio_ms / s.synth_ms : 0, s.text_ms,
           s.first_pcm_ms, s.first_read_ms, text);
    if (sink == PLAY && s.underruns) {      /* DRAIN always outruns the engine */
        printf("%lu underruns\n", s.underruns);
    }
}

static void print_memory(void)
{
    printf("internal: free %u, largest %u, least free %u | psram: free %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static bool bench(sink_t sink, size_t sentences)
{
    uint32_t audio = 0, synth = 0;
    printf("CPU %d MHz, L2 %d KB / %d B lines, PSRAM %d MHz\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
           CONFIG_CACHE_L2_CACHE_SIZE / 1024, CONFIG_CACHE_L2_CACHE_LINE_SIZE, CONFIG_SPIRAM_SPEED);
    for (size_t i = 0; i < sentences; i++) {
        if (!speak(BENCH[i], sink)) {
            return false;
        }
        print_stats(BENCH[i], sink);
        p4_tts_stats_t s;
        p4_tts_stats(&s);
        audio += s.audio_ms;
        synth += s.synth_ms;
    }
    printf("total: %lu ms of speech in %lu ms, %.3fx real time\n", audio, synth, (double)audio / synth);
    print_memory();
    return true;
}

/* "@pcm <bytes> <CRC-32>", a newline, then the raw samples */
static bool dump(const char *text)
{
    s_recorded = 0;
    s_record = heap_caps_malloc(DUMP_SECONDS * P4_TTS_RATE * sizeof *s_record, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = s_record && speak(text, RECORD);
    if (ok) {
        print_stats(text, RECORD);
        size_t bytes = s_recorded * sizeof *s_record;
        printf("@pcm %u %08lx\n", (unsigned)bytes, esp_rom_crc32_le(0, (const uint8_t *)s_record, bytes));
        fflush(stdout);
        uart_write_bytes(CONFIG_ESP_CONSOLE_UART_NUM, s_record, bytes);
    }
    free(s_record);
    return ok;
}

/* Replaced and cancelled requests must leave no audio behind, and the next one must be whole. */
static bool test_requests(void)
{
    static uint8_t buf[960];
    const char *text = BENCH[0];
    if (!speak(text, DRAIN)) {
        return false;
    }
    p4_tts_stats_t whole, again;
    p4_tts_stats(&whole);
    for (int ms = 0; ms <= 800; ms += 100) {
        p4_tts_start(BENCH[5]);
        vTaskDelay(pdMS_TO_TICKS(ms));
        int64_t t = esp_timer_get_time();
        p4_tts_cancel();
        size_t left = p4_tts_read(buf, sizeof buf);
        int cancel_us = (int)(esp_timer_get_time() - t);
        if (p4_tts_state() != P4_TTS_IDLE || left) {
            printf("after cancel at %d ms: state %d, %u bytes\n", ms, p4_tts_state(), (unsigned)left);
            return false;
        }
        p4_tts_start(BENCH[5]);
        vTaskDelay(pdMS_TO_TICKS(ms));
        if (!speak(text, DRAIN)) {      /* replaces it */
            return false;
        }
        p4_tts_stats(&again);
        printf("%3d ms: cancel took %d us; the next request made %lu of %lu ms\n", ms, cancel_us, again.audio_ms,
               whole.audio_ms);
        if (again.audio_ms != whole.audio_ms) {
            return false;
        }
    }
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
    if (strcmp(line, "say") == 0) {
        bool ok = speak(arg, PLAY);
        print_stats(arg, PLAY);
        return ok;
    }
    if (strcmp(line, "bench") == 0) {
        return bench(strcmp(arg, "play") == 0 ? PLAY : DRAIN,
                     strcmp(arg, "short") == 0 ? 3 : sizeof BENCH / sizeof BENCH[0]);
    }
    if (strcmp(line, "dump") == 0) {
        return dump(arg);
    }
    if (strcmp(line, "leave") == 0) {
        s_leave.magic = LEAVE_MAGIC;
        s_leave.kb = atoi(arg);
        esp_restart();      /* "@ready" ends this command */
    }
    if (strcmp(line, "volume") == 0) {
        speaker_volume(atoi(arg));
        return true;
    }
    if (strcmp(line, "mem") == 0) {
        print_memory();
        return true;
    }
    if (strcmp(line, "test") == 0) {
        return test_requests();
    }
    printf("say <text> | bench [play|short] | dump <text> | volume <0-100> | leave <KB> | mem | test\n");
    return false;
}

void app_main(void)
{
    ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 4096, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
    setvbuf(stdin, NULL, _IONBF, 0);

    if (s_leave.magic == LEAVE_MAGIC) {
        s_leave.magic = 0;
        while (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > s_leave.kb * 1024 &&
               heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
        }
    }
    print_memory();
    int64_t t = esp_timer_get_time();
    esp_err_t err = p4_tts_init();
    if (err == ESP_OK) {
        printf("models loaded in %d ms\n", (int)((esp_timer_get_time() - t) / 1000));
        err = speaker_init(VOLUME);
    }
    print_memory();
    if (err != ESP_OK) {
        printf("@error %s\n", esp_err_to_name(err));
        return;
    }
    uart_flush_input(CONFIG_ESP_CONSOLE_UART_NUM);     /* noise from the reset */
    printf("@ready\n");

    static char line[LINE_MAX_BYTES];
    size_t n = 0;
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else if (c != '\n' && c != '\r') {
            if (n < sizeof line - 1) {
                line[n++] = (char)c;
            }
        } else if (n) {
            line[n] = 0;
            n = 0;
            printf(run(line) ? "@ok\n" : "@error\n");
        }
    }
}
