/*
 * chibi-yomi (github.com/simulacra-inc/chibi-yomi, Apache-2.0): Japanese text to the phonemes and pitch marks
 * chibi_tts.h speaks. English words of its dictionary and units after numbers are read in katakana.
 *
 *   chibi_yomi_start(y, text);
 *   while ((n = chibi_yomi_next(y, ids, pitch)) > 0) { chibi_tts_begin(tts, ids, pitch, n, ...); ... }
 *
 * Called from one task, the same as chibi_tts.h.
 */
#pragma once

#include "chibi_tts.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CHIBI_YOMI_MAX 256      /* symbols of an utterance */

typedef struct chibi_yomi chibi_yomi_t;

/* Microseconds, over the text so far */
typedef struct {
    int64_t encoder, slots, accent, total;
    int64_t attention;          /* its part of the three */
    int characters;
} chibi_yomi_profile_t;

/* `file` is used in place and must stay, 16-byte aligned. */
chibi_err_t chibi_yomi_open(chibi_yomi_t **out, const void *file, size_t size, const chibi_port_t *port);
void chibi_yomi_close(chibi_yomi_t *y);

/* UTF-8. Drops what is left of the text before. */
chibi_err_t chibi_yomi_start(chibi_yomi_t *y, const char *text);

/* The next utterance: a sentence, or its part up to a pause. Reads a sentence when it gets to it. Returns the number
 * of symbols, 0 at the end, or a chibi_err_t. */
int chibi_yomi_next(chibi_yomi_t *y, uint8_t ids[CHIBI_YOMI_MAX], uint8_t pitch[CHIBI_YOMI_MAX]);

/* What chibi_yomi_next() will return after the last one, as far as `max` goes: for planning, before the text is read. */
typedef struct {
    int characters;             /* read by the call that returns it; 0 if the sentence has been read */
    int symbols;                /* of the utterance: exact if the sentence has been read, else a guess */
} chibi_yomi_ahead_t;
int chibi_yomi_ahead(const chibi_yomi_t *y, chibi_yomi_ahead_t *out, int max);
/* The same for a text that hasn't been given to chibi_yomi_start() */
int chibi_yomi_guess(const chibi_yomi_t *y, const char *text, chibi_yomi_ahead_t *out, int max);

/* For a text that is still being written: the bytes up to the end of its first sentence, or 0 if it isn't complete yet.
 * That is known once something follows the mark at its end; with `settled` the mark is enough. A very long sentence is
 * cut at a comma. Started with one after the other, they are read like the whole. */
size_t chibi_yomi_complete(const chibi_yomi_t *y, const char *text, bool settled);

const chibi_yomi_profile_t *chibi_yomi_profile(const chibi_yomi_t *y);

#ifdef __cplusplus
}
#endif
