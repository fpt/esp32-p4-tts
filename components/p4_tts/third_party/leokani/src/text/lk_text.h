/* Leokani text front end. MIT, Milliwatt Labs. */
#ifndef LK_TEXT_H
#define LK_TEXT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct lk_text lk_text;

typedef int (*lk_text_chunk_fn)(void *ctx, const int16_t *ids, int n);

int lk_text_open(lk_text **out, const uint8_t *data, size_t len);

int lk_text_run(lk_text *t, const char *utf8, lk_text_chunk_fn fn, void *ctx);

int lk_text_phonemes(lk_text *t, const char *utf8, char *out, size_t cap);
size_t lk_text_ram_bytes(const lk_text *t);
void lk_text_close(lk_text *t);

#ifdef __cplusplus
}
#endif
#endif
