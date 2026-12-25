#include "chibi_port_esp.h"

#include <stdatomic.h>

#include "chibi_kernels.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static TaskHandle_t s_worker;
static SemaphoreHandle_t s_done;
static struct {
    void (*job)(void *arg, int worker, int i);
    void *arg;
    int n;
    atomic_int next;
} s_work;

static size_t s_keep;

static void *esp_alloc(size_t size, bool fast)
{
    /* MALLOC_CAP_SIMD leaves out LP RAM, which the SIMD loads can't read. */
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_SIMD;
    fast = fast && (!s_keep || heap_caps_get_free_size(internal) >= size + s_keep);
    void *p = fast ? heap_caps_aligned_alloc(16, size, internal) : NULL;
    return p ? p : heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM);
}

static void work(int worker)
{
    for (int i; (i = atomic_fetch_add(&s_work.next, 1)) < s_work.n;) {
        s_work.job(s_work.arg, worker, i);
    }
}

static void worker_task(void *unused)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        work(1);
        xSemaphoreGive(s_done);
    }
}

static void esp_parallel(void (*job)(void *, int, int), void *arg, int n)
{
    s_work.job = job;
    s_work.arg = arg;
    s_work.n = n;
    atomic_store(&s_work.next, 0);
    if (n > 1) {
        xTaskNotifyGive(s_worker);
    }
    work(0);
    if (n > 1) {
        xSemaphoreTake(s_done, portMAX_DELAY);
    }
}

static const chibi_port_t s_port = {
    .alloc = esp_alloc, .free = heap_caps_free, .parallel = esp_parallel, .now_us = esp_timer_get_time,
};

esp_err_t chibi_port_esp_init(int worker_priority)
{
    if (s_worker) {
        return ESP_OK;
    }
    if (!s_done && !(s_done = xSemaphoreCreateBinary())) {
        return ESP_ERR_NO_MEM;
    }
    return xTaskCreatePinnedToCore(worker_task, "chibi_worker", 4096, NULL, worker_priority, &s_worker, 0) == pdPASS
               ? ESP_OK : ESP_ERR_NO_MEM;
}

void chibi_port_esp_deinit(void)
{
    if (s_worker) {
        while (eTaskGetState(s_worker) != eBlocked) {       /* it may still be on its way back to waiting */
            vTaskDelay(1);
        }
        vTaskDelete(s_worker);
        s_worker = NULL;
    }
    if (s_done) {
        vSemaphoreDelete(s_done);
        s_done = NULL;
    }
}

const chibi_port_t *chibi_port_esp(void)
{
    return &s_port;
}

void chibi_port_esp_keep_internal(size_t bytes)
{
    s_keep = bytes;
}

int chibi_port_esp_selftest(void)
{
    return kernels_selftest(&s_port);
}

void chibi_port_esp_set_simd(bool on)
{
    kernels_set_simd(on);
}
