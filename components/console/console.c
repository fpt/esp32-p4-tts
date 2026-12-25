#include "console.h"

#include <stdio.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define UART CONFIG_ESP_CONSOLE_UART_NUM
#define LINE_MAX_BYTES 2000
#define LEAVE_MAGIC 0x4c454156

/* Survives esp_restart() */
static RTC_NOINIT_ATTR struct { uint32_t magic, kb, psram_mb; } s_leave;

void console_init(void)
{
    ESP_ERROR_CHECK(uart_driver_install(UART, 4096, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART);
    setvbuf(stdin, NULL, _IONBF, 0);
    if (s_leave.magic == LEAVE_MAGIC) {
        s_leave.magic = 0;
        size_t size = esp_psram_get_size(), left = s_leave.psram_mb << 20;
        if (left && left < size && !heap_caps_malloc(size - left, MALLOC_CAP_SPIRAM)) {
            printf("this much PSRAM can't be taken\n");
        }
        while (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > s_leave.kb * 1024 &&
               heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
        }
    }
}

void console_leave(int kb, int psram_mb)
{
    s_leave.magic = LEAVE_MAGIC;
    s_leave.kb = kb;
    s_leave.psram_mb = psram_mb;
    esp_restart();
}

void console_send_pcm(const int16_t *pcm, size_t n)
{
    size_t bytes = n * sizeof *pcm;
    printf("@pcm %u %08lx\n", (unsigned)bytes, esp_rom_crc32_le(0, (const uint8_t *)pcm, bytes));
    fflush(stdout);
    uart_write_bytes(UART, pcm, bytes);
}

void console_print_memory(void)
{
    printf("internal: free %u, largest %u, least free %u | psram: free %u, least free %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
}

void console_run(bool (*run)(char *line))
{
    uart_flush_input(UART);     /* noise from the reset */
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
