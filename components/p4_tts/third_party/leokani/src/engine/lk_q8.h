/* Leokani engine. MIT, Milliwatt Labs. */
#ifndef LK_Q8_H
#define LK_Q8_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LK_SR 24000
#define LK_HOP 300
#define LK_NFFT 1024
#define LK_BINS 513
#define LK_MELS 100
#define LK_MAX_IDS 402

typedef struct lk_model lk_model;
typedef struct lk_synth lk_synth;

enum {
    LK_TAP_D80 = 1,
    LK_TAP_MEL,
    LK_TAP_LOGMAG,
    LK_TAP_PHASE,
    LK_TAP_RE,
    LK_TAP_IM,
    LK_TAP_AUDIO,
};
typedef void (*lk_tap_fn)(void *ctx, int kind, int frame, const void *data, int n);

int lk_model_open(lk_model **out, const uint8_t *blob, size_t len, char *err, size_t errlen);
void lk_model_close(lk_model *m);
const char *lk_model_meta(const lk_model *m, size_t *len);

lk_synth *lk_synth_new(const lk_model *m, int chunk_frames);
void lk_synth_free(lk_synth *s);

void lk_synth_set_first(lk_synth *s, int rows);
void lk_synth_set_tap(lk_synth *s, lk_tap_fn fn, void *ctx);

int lk_synth_begin(lk_synth *s, const int16_t *ids, int n);

int lk_synth_step(lk_synth *s, int16_t *pcm, int max);
int lk_synth_pcm_max(const lk_synth *s);

uint32_t lk_crc32(uint32_t crc, const void *data, size_t n);

int64_t lk_dot_s16s8_c(const int16_t *x, const int8_t *w, int n);
int64_t lk_dot_s16s8(const int16_t *x, const int8_t *w, int n);

#ifdef __cplusplus
}
#endif
#endif
