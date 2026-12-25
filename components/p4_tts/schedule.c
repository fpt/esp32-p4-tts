#include "schedule.h"

#include <string.h>

void schedule_reset(schedule_t *s, int64_t longest_hold_us)
{
    memset(s, 0, sizeof *s);
    s->longest_hold_us = longest_hold_us;
}

/* How long to wait so that every coming unit has its first samples before the audio in front of it ends */
static int64_t lead(int64_t queued_us, uint32_t rest_us, const speech_unit_t *next, int n)
{
    int64_t ready = rest_us, audio = queued_us, most = 0;
    for (int i = 0; i < n; i++) {
        ready += next[i].first_us;
        most = ready - audio > most ? ready - audio : most;
        ready += next[i].rest_us;
        audio += next[i].audio_us;
    }
    return most;
}

static void play_from(schedule_t *s, int64_t at)
{
    s->play_at = at;
    s->gap_us = s->first ? 0 : s->gap_before_us + at - s->silent_from;
}

static void plan(schedule_t *s, int64_t now, uint32_t rest_us, const speech_unit_t *next, int n)
{
    int64_t latest = s->held_since + s->longest_hold_us, at = now + lead(s->queued_us, rest_us, next, n);
    at = at < latest ? at : latest;
    play_from(s, at > now ? at : now);
}

void schedule_unit(schedule_t *s, int64_t now, uint32_t audio_us, uint32_t rest_us, const speech_unit_t *next, int n)
{
    if (s->started && now >= s->play_at && now <= s->play_at + s->queued_us) {
        s->queued_us += audio_us;       /* playing: too late to wait */
        return;
    }
    if (!s->started || now > s->play_at) {      /* the first, or the one before has ended */
        s->first = !s->started;
        s->silent_from = s->play_at + s->queued_us;
        s->gap_before_us = s->gap_us;
        s->queued_us = 0;
        s->held_since = now;
    }
    s->started = true;
    s->queued_us += audio_us;
    plan(s, now, rest_us, next, n);
}

void schedule_again(schedule_t *s, int64_t now, const speech_unit_t *next, int n)
{
    if (s->started && now < s->play_at) {
        plan(s, now, 0, next, n);
    }
}

void schedule_release(schedule_t *s, int64_t now)
{
    if (s->started && s->play_at > now) {
        play_from(s, now);
    }
}

bool schedule_may_play(const schedule_t *s, int64_t now)
{
    return s->started && now >= s->play_at;
}
