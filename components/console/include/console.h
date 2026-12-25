/* The serial console of the development apps. Each command ends with a line starting "@ok" or "@error", which
 * tools/board.py waits for. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* First thing in app_main(). Takes the memory console_leave() asked for. */
void console_init(void);
/* Prints "@ready" and runs `run` on every line. It returns whether the command worked. Doesn't return. */
void console_run(bool (*run)(char *line));
/* Restarts with only this much internal RAM free, as in a bigger app, and as if the chip had only psram_mb of PSRAM
 * (0: all it has). Its "@ready" ends the command. */
void console_leave(int kb, int psram_mb);
/* Sends samples to tools/board.py, which saves them. */
void console_send_pcm(const int16_t *pcm, size_t n);
void console_print_memory(void);
