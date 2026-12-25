/* chibi_port_t for ESP-IDF: both cores, buffers in PSRAM or internal RAM. */
#pragma once

#include "chibi_tts.h"
#include "esp_err.h"

/* Starts the worker on core 0. Synthesis must then run in a task pinned to core 1. */
esp_err_t chibi_port_esp_init(int worker_priority);
const chibi_port_t *chibi_port_esp(void);
/* The SIMD kernels against the C ones: how many results differ, or -1 without memory */
int chibi_port_esp_selftest(void);
void chibi_port_esp_set_simd(bool on);
