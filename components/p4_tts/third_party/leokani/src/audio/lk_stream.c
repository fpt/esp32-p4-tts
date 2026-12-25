/* Leokani for Arduino: sentence streaming with auto-lead (lk_stream.h). MIT, Milliwatt Labs. */
#include "lk_stream.h"

#include <string.h>

#define LK_XRT_START 0.8f

void lk_stream_init(lk_stream *s, int16_t *buf, uint32_t cap, int sr)
{
    memset(s, 0, sizeof *s);
    s->buf = buf;
    s->cap = cap;
    s->sr = sr;
    s->xrt_est = LK_XRT_START;
    s->auto_lead = 1;
}

void lk_stream_reset(lk_stream *s)
{
    __sync_synchronize();
    s->r = s->w;
    s->rel = s->w;
    s->sent_open = 0;
    s->sent_released = 1;
    s->sent_start = s->w;
    s->sent_lead = 0;
    s->starving = 0;
    __sync_synchronize();
}

uint32_t lk_stream_lead_samples(const lk_stream *s, uint32_t audio)
{
    double lead = 0;
    if (s->auto_lead && s->xrt_est > 0.f) {
        if (s->xrt_est < 1.f)
            lead = audio * (1.0 / s->xrt_est - 1.0) * 1.15 + s->step;
        else
            lead = s->step;     /* faster than real time: still one step, since a sentence's first write can be short */
        if (lead > audio)
            lead = audio;
    }
    double min = (double)s->min_lead_ms * s->sr / 1000.0;
    if (lead < min)
        lead = min;
    return (uint32_t)lead;
}

void lk_stream_sentence_begin(lk_stream *s, uint32_t audio)
{
    s->sent_start = s->w;
    s->sent_lead = lk_stream_lead_samples(s, audio);
    s->sent_released = 0;
    s->sent_underruns0 = s->underruns;
    s->last_lead_ms = (float)(s->sent_lead * 1000.0 / s->sr);
    s->last_audio_ms = (float)(audio * 1000.0 / s->sr);
}

uint32_t lk_stream_space(const lk_stream *s)
{
    return s->cap - (s->w - s->r);
}

static void release_check(lk_stream *s)
{
    if (!s->sent_released && (s->w - s->sent_start >= s->sent_lead || lk_stream_space(s) == 0)) {
        s->sent_released = 1;
        s->sent_open = 1;
    }
    if (s->sent_released) {
        __sync_synchronize();
        s->rel = s->w;
    }
}

uint32_t lk_stream_write(lk_stream *s, const int16_t *pcm, uint32_t n)
{
    uint32_t space = lk_stream_space(s);
    if (n > space)
        n = space;
    if (n > s->step)
        s->step = n;
    for (uint32_t k = 0; k < n;) {
        uint32_t at = (s->w + k) % s->cap, run = s->cap - at;
        if (run > n - k)
            run = n - k;
        memcpy(s->buf + at, pcm + k, run * sizeof(int16_t));
        k += run;
    }
    __sync_synchronize();
    s->w += n;
    release_check(s);
    return n;
}

void lk_stream_sentence_end(lk_stream *s, double synth_s)
{
    s->sent_released = 1;
    __sync_synchronize();
    s->rel = s->w;
    s->sent_open = 0;
    double audio_s = s->last_audio_ms / 1000.0;
    float xrt = synth_s > 0 ? (float)(audio_s / synth_s) : 0.f;
    s->last_xrt = xrt;
    if (xrt > 0.05f && audio_s > 0.5)
        s->xrt_est = 0.6f * s->xrt_est + 0.4f * xrt;
    s->last_underruns = s->underruns - s->sent_underruns0;
}

uint32_t lk_stream_read(lk_stream *s, int16_t *out, uint32_t n)
{
    __sync_synchronize();
    uint32_t avail = s->rel - s->r;
    if (avail == 0) {
        if (s->sent_open && !s->starving) {
            s->underruns++;
            s->starving = 1;
        }
        return 0;
    }
    s->starving = 0;
    if (n > avail)
        n = avail;
    for (uint32_t k = 0; k < n;) {
        uint32_t at = (s->r + k) % s->cap, run = s->cap - at;
        if (run > n - k)
            run = n - k;
        memcpy(out + k, s->buf + at, run * sizeof(int16_t));
        k += run;
    }
    __sync_synchronize();
    s->r += n;
    return n;
}

uint32_t lk_stream_queued(const lk_stream *s)
{
    return s->w - s->r;
}

int lk_stream_idle(const lk_stream *s)
{
    return s->w == s->r && !s->sent_open;
}
