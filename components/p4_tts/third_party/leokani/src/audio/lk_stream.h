/* Leokani for Arduino: sentence streaming with auto-lead. MIT, Milliwatt Labs.
 *
 * One writer (the synthesis task) and one reader (the audio task) share a ring of int16 samples. Each sentence is
 * held back until `lead` samples of it are in the ring (or it is complete, or the ring is full), then released to
 * the reader. Pauses therefore fall between sentences, never inside one; a released sentence that runs dry is an
 * underrun.
 *
 *   lead_ms = audio_ms * (1/xrt - 1) * 1.15 + one step when xrt < 1; one step when xrt >= 1; capped at audio_ms;
 *   at least min_lead_ms. (One step: the first write of a sentence can be much shorter than a step, e.g. the engine's
 *   half-size first step minus its 4-frame lag, and with no hold-back it runs dry before the next step lands.)
 *   xrt is the recent speed: it starts at 0.8 and moves 40 % toward each sentence's measured speed.
 *   The writer hands over whole synthesis steps (one step = the largest write seen): the formula is for a continuous
 *   writer, and a step writer is released up to one step late.
 *
 * Plain C with no RTOS calls, so it can run with a fake clock. The caller supplies the locking (the
 * counters are single-writer each: `w`/`rel_*` by the writer, `r` by the reader).
 */
#ifndef LK_STREAM_H
#define LK_STREAM_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t *buf;
    uint32_t cap;                   /* samples */
    int sr;                         /* samples per second */
    volatile uint32_t w;            /* samples written (monotonic) */
    volatile uint32_t r;            /* samples read (monotonic) */
    volatile uint32_t rel;          /* the reader may read up to here */
    volatile int sent_open;         /* a sentence is being written and has been released */
    uint32_t sent_start;            /* where the sentence being written starts */
    uint32_t sent_lead;             /* samples of it to hold back before release */
    int sent_released;
    float xrt_est;                  /* recent speed */
    int auto_lead;                  /* 1: the rule above; 0: min_lead_ms only */
    int min_lead_ms;
    uint32_t step;                  /* largest single write so far (samples) */
    volatile uint32_t underruns;    /* gaps inside released sentences */
    int starving;                   /* the reader is inside a gap */
    /* the last sentence */
    float last_xrt, last_lead_ms, last_audio_ms;
    uint32_t last_underruns;
    uint32_t sent_underruns0;
} lk_stream;

void lk_stream_init(lk_stream *s, int16_t *buf, uint32_t cap, int sr);
void lk_stream_reset(lk_stream *s);                         /* drop everything (stop) */

/* writer */
uint32_t lk_stream_lead_samples(const lk_stream *s, uint32_t audio_samples);
void lk_stream_sentence_begin(lk_stream *s, uint32_t audio_samples);
uint32_t lk_stream_space(const lk_stream *s);
uint32_t lk_stream_write(lk_stream *s, const int16_t *pcm, uint32_t n);  /* returns samples taken (<= space) */
/* synth_s: compute seconds the sentence took; updates the speed estimate */
void lk_stream_sentence_end(lk_stream *s, double synth_s);

/* reader: copies up to n released samples; *gap is set when the reader is waiting inside a released sentence */
uint32_t lk_stream_read(lk_stream *s, int16_t *out, uint32_t n);
uint32_t lk_stream_queued(const lk_stream *s);              /* written and not yet read */
int lk_stream_idle(const lk_stream *s);                     /* nothing written that is not yet read */

#ifdef __cplusplus
}
#endif
#endif
