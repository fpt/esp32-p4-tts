/* Which engine reads what. Plain C, checked on the host by test/check_language.py. */
#pragma once

#include <stddef.h>

typedef enum { LANGUAGE_ENGLISH, LANGUAGE_JAPANESE } language_t;

/* The bytes of `text` (UTF-8) up to where a sentence in the other language starts; 0 at the end of the text.
 *
 * A sentence with any kana, kanji or Japanese punctuation is Japanese: that engine reads English words too. One with two
 * words or more in Latin letters is English. Others ("OK.", "12:30") go with the sentences around them. */
size_t language_run(const char *text, language_t *language);
