/* When playback may start: so late that the next audio is there before the last runs out, and no later. Plain C with the
 * caller's clock, checked by test/check_schedule.py. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Speech an engine expects to make */
typedef struct {
    uint32_t first_us;          /* work before its first samples */
    uint32_t rest_us;           /* work after them */
    uint32_t audio_us;
} speech_unit_t;

typedef struct {
    int64_t play_at;            /* when what is queued starts playing, or did */
    int64_t queued_us;          /* the audio from there on */
    int64_t held_since;
    int64_t silent_from;        /* when the audio before that ended */
    int64_t gap_us;             /* silence up to play_at because audio was late */
    int64_t gap_before_us;      /* the same without the last */
    int64_t longest_hold_us;
    bool started, first;        /* first: nothing has played yet */
} schedule_t;

void schedule_reset(schedule_t *s, int64_t longest_hold_us);
/* A unit has its first samples; it needs rest_us more, and `next` come after it. */
void schedule_unit(schedule_t *s, int64_t now, uint32_t audio_us, uint32_t rest_us, const speech_unit_t *next, int n);
/* Between units: more is known about `next`. Changes nothing once playback has started. */
void schedule_again(schedule_t *s, int64_t now, const speech_unit_t *next, int n);
/* Nothing more comes, or there is no room for more: play what is there. */
void schedule_release(schedule_t *s, int64_t now);
bool schedule_may_play(const schedule_t *s, int64_t now);
