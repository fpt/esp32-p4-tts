/* Text to the symbols of the model, with somebody else's phonemes: in the languages here, eSpeak NG's IPA. What is between them
 * is done as in the published code (misaki's EspeakG2P). */
#pragma once

#include <stddef.h>

#include "kitten_tts.h"

#define KITTEN_TEXT_PIECE 600       /* bytes at most */
#define KITTEN_TEXT_SYMBOLS 2048    /* more than a piece has */
#define KITTEN_UTTERANCE (KITTEN_MAX_TOKENS - 3)

/* p4_tts_phonemizer_t */
typedef bool (*kitten_phonemizer_t)(const char *text, char *ipa, size_t size, void *arg);

/* The bytes of the first sentence of a text that may go on, or 0 if its end isn't certain yet. settled: nothing has come for a
 * while, so a mark at the end is the end. */
size_t kitten_text_complete(const char *text, bool settled);
/* The ids of a text of KITTEN_TEXT_PIECE bytes at most. Returns how many, 0 if there is nothing to say, or a chibi_err_t:
 * CHIBI_BAD_INPUT if the phonemizer failed. */
int kitten_text_symbols(const kitten_tts_t *t, const chibi_port_t *port, const char *text, size_t size,
                        kitten_phonemizer_t phonemizer, void *arg, uint8_t *symbols);
/* How many of n symbols the next utterance should have: all, or up to a mark or a space */
int kitten_text_cut(const kitten_tts_t *t, const uint8_t *symbols, int n);
