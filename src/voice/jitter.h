/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* When to play what has arrived. One voice_jitter per transmission heard, one
 * voice_path for all of them. Pure: time comes in, in microseconds, and says
 * what to do; it knows nothing of the codec.
 *
 * Every frame has a time at which it would arrive on the quickest way: the
 * smallest of (arrival - 20 ms x number) over the last seconds. It is played
 * `target` after that. The target covers 95 % of what datagrams came later
 * than the quickest (the path keeps the last 100, across transmissions, so a
 * short one starts with what the ones before taught), plus what the output
 * asks for in advance, 20 to 120 ms; and 20 ms more while datagrams carry two
 * frames, since a lost one is replaced by the next.
 *
 * The delay then changes by itself when nothing is there to play: the wait
 * becomes part of it. It shrinks where frames were lost, if it is too long. voice_jitter_excess says how far it is
 * off, and the caller drops or repeats 10 ms where it is quiet. The same
 * corrects two clocks that do not run alike. */
#ifndef OPENFSD_VOICE_JITTER_H
#define OPENFSD_VOICE_JITTER_H

#include <stddef.h>
#include <stdint.h>

#include "voice/packet.h"

#define VOICE_SLOTS 32u              /* frames that can wait: 640 ms */
#define VOICE_PATH_KEEP 100u
#define VOICE_PATH_STEPS 32u         /* of 10 ms */
#define VOICE_DELAY_MIN_US 20000
#define VOICE_DELAY_MAX_US 120000
#define VOICE_DELAY_NEW_US 40000     /* on a path nothing is known of */
#define VOICE_GONE_US 250000         /* nothing to play for so long: over, the END was lost */

typedef struct {
    uint8_t step[VOICE_PATH_KEEP];   /* the last ones, how late, rounded up */
    uint8_t count[VOICE_PATH_STEPS]; /* how often each is in there */
    uint32_t n, at;
    uint32_t jitter_us;              /* mean, smoothed: for people to look at */
} voice_path;

void voice_path_init(voice_path *p);
void voice_path_note(voice_path *p, int64_t late_us);
int32_t voice_path_late(const voice_path *p); /* 95 % come within this */

typedef struct {                     /* counted up, never reset */
    uint32_t frames;                 /* new ones that arrived in time */
    uint32_t copies;                 /* of those: from the next datagram, their own was lost */
    uint32_t lost, late, duplicate, malformed, dropped;
} voice_counts;

typedef struct {
    int64_t number;                  /* -1: never used */
    int64_t at;
    uint16_t len;
    uint8_t waiting;
    uint8_t flags, nheard;
    voice_heard heard[VOICE_HEARD_MAX];
    uint8_t opus[VOICE_OPUS_MAX];
} voice_slot;

typedef struct {
    voice_slot slot[VOICE_SLOTS];
    int64_t next, newest;            /* frame numbers: seq without the wrap */
    int64_t end;                     /* the first one that does not exist; 0: not known */
    int64_t base, base_before, base_at;  /* the quickest way: this window and the last */
    int64_t last_at;                 /* the latest arrival */
    int64_t delay;                   /* of the frame played last, over the quickest way */
    int64_t behind;                  /* time filled since `next` was due */
    int64_t missing;                 /* time filled since a frame was played */
    int32_t two;                     /* datagrams with two frames were seen not long ago */
    uint8_t any, started, overlap, timed_out;
} voice_jitter;

void voice_jitter_init(voice_jitter *j);
/* A datagram of this transmission. Checks its frames; path may be NULL. */
void voice_jitter_put(voice_jitter *j, voice_path *path, voice_counts *c, const voice_rx *p, int64_t at);

typedef enum {
    VOICE_WAIT,     /* not yet: nothing for us microseconds, ask again then */
    VOICE_PLAY,     /* slot, 20 ms */
    VOICE_LOST,     /* conceal us microseconds: a frame that will not come */
    VOICE_LATE,     /* the same: nothing is there, it may still come */
    VOICE_OVER
} voice_what;

typedef struct {
    voice_what what;
    int32_t us;
    const voice_slot *slot;          /* until the next call that gets this voice_jitter */
} voice_step;

/* How long to keep frames, for a path and an output that asks for sound up to
 * ahead_us before it is due. */
int32_t voice_jitter_target(const voice_jitter *j, const voice_path *path, int32_t ahead_us);
/* What to play at the time `play`; the caller asks again when that is used up. */
voice_step voice_jitter_step(voice_jitter *j, voice_counts *c, int32_t target, int64_t play);
/* How much longer than the target frames wait; negative: shorter. */
int64_t voice_jitter_excess(const voice_jitter *j, int32_t target);
/* The output stood still: forget what should have been played before `play`. */
void voice_jitter_skip(voice_jitter *j, voice_counts *c, int32_t target, int64_t play);

/* For a program with a buffer of its own: frames in order as soon as they are
 * there. A hole is kept open for hold_us, for datagrams that overtook each
 * other, then VOICE_LOST. Never VOICE_LATE. */
voice_step voice_jitter_take(voice_jitter *j, voice_counts *c, int32_t hold_us, int64_t now);

#endif
