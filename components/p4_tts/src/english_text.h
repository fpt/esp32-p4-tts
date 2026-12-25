/* How much of a text that is still being written can be spoken. Plain C, checked against Leokani by
 * test/check_streaming.py. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* See `complete` in engine.h. The pieces are the chunks lk_text_run() would make of the whole text. */
size_t english_complete(const char *text, bool first, bool settled);
