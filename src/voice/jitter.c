/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/jitter.h"

#include <string.h>

#include "voice/codec.h"

#define STEP_US 10000
#define WINDOW_US 2000000            /* the quickest way is that of the last 2 to 4 s */
#define JUMP_BACK_US (-500000)       /* numbers that do not fit the time: the sender counts anew */
#define JUMP_ON_US 1500000
#define TWO_FOR 50                   /* datagrams */

/* ---- the path ------------------------------------------------------------- */

void voice_path_init(voice_path *p)
{
    memset(p, 0, sizeof *p);
}

void voice_path_note(voice_path *p, int64_t late_us)
{
    int64_t k;
    if (late_us < 0)
        late_us = 0;
    k = (late_us + STEP_US - 1) / STEP_US;
    if (k > (int64_t)VOICE_PATH_STEPS - 1)
        k = (int64_t)VOICE_PATH_STEPS - 1;
    if (p->n == VOICE_PATH_KEEP)
        p->count[p->step[p->at]]--;
    else
        p->n++;
    p->step[p->at] = (uint8_t)k;
    p->count[k]++;
    p->at = (p->at + 1u) % VOICE_PATH_KEEP;
    if (late_us > 1000000)
        late_us = 1000000;
    p->jitter_us = (p->jitter_us * 15u + (uint32_t)late_us) / 16u;
}

int32_t voice_path_late(const voice_path *p)
{
    uint32_t left = p->n / 20u, k;   /* those that may be later */
    if (p->n < 10u)
        return VOICE_DELAY_NEW_US;
    for (k = VOICE_PATH_STEPS - 1u; k > 0; k--) {
        if (p->count[k] > left)
            break;
        left -= p->count[k];
    }
    return (int32_t)k * STEP_US;
}

/* ---- arrival ---------------------------------------------------------------- */

void voice_jitter_init(voice_jitter *j)
{
    size_t i;
    memset(j, 0, sizeof *j);
    for (i = 0; i < VOICE_SLOTS; i++)
        j->slot[i].number = -1;
}

static voice_slot *slot_of(voice_jitter *j, int64_t number)
{
    return &j->slot[(size_t)((uint64_t)number % VOICE_SLOTS)];
}

static int has(voice_jitter *j, int64_t number)
{
    const voice_slot *s = slot_of(j, number);
    return s->waiting && s->number == number;
}

/* seq as the number nearest to the newest one. */
static int64_t unwrap(const voice_jitter *j, uint16_t seq)
{
    uint16_t d;
    if (!j->any)
        return 65536 + (int64_t)seq;
    d = (uint16_t)(seq - (uint16_t)((uint64_t)j->newest & 0xffffu));
    return j->newest + (d < 32768u ? (int64_t)d : (int64_t)d - 65536);
}

static int64_t quickest(const voice_jitter *j)
{
    return j->base < j->base_before ? j->base : j->base_before;
}

static void note_base(voice_jitter *j, int64_t a, int64_t at)
{
    if (at - j->base_at > WINDOW_US) {
        j->base_before = j->base;
        j->base = a;
        j->base_at = at;
    } else if (a < j->base) {
        j->base = a;
    }
}

/* 1: a new frame, 0: known, too late or not wanted. */
static int store(voice_jitter *j, voice_counts *c, const voice_rx *p, unsigned i, int64_t number, int64_t at)
{
    voice_slot *s = slot_of(j, number);
    if (s->number == number || (j->end != 0 && number >= j->end))
        return 0;
    if (number < j->next) {
        if (j->started || j->next - number > 4)
            return 0;
        j->next = number; /* overtaken by the one that came first */
    }
    if (number - j->next >= (int64_t)VOICE_SLOTS) { /* nobody plays them */
        int64_t to = number - (int64_t)VOICE_SLOTS + 1, k;
        for (k = j->next; k < to && k < j->next + (int64_t)VOICE_SLOTS; k++)
            c->dropped += has(j, k) != 0;
        j->next = to;
    }
    s->number = number;
    s->at = at;
    s->waiting = 1;
    s->flags = p->flags;
    s->nheard = p->nheard;
    memcpy(s->heard, p->heard, sizeof s->heard);
    s->len = p->len[i];
    memcpy(s->opus, p->opus[i], p->len[i]);
    c->frames++;
    return 1;
}

void voice_jitter_put(voice_jitter *j, voice_path *path, voice_counts *c, const voice_rx *p, int64_t at)
{
    int64_t number, last, a, before;
    unsigned i;
    int known;

    for (i = 0; i < p->nheard && i < VOICE_HEARD_MAX && p->heard[i].radio < VOICE_RADIOS; i++)
        ;
    if (i == 0 || i != p->nheard) {
        c->malformed++;
        return;
    }
    if ((p->flags & VOICE_F_END) != 0) {
        number = unwrap(j, p->seq);
        if (j->any && number > j->newest && j->end == 0)
            j->end = number;
        return;
    }
    if (p->nframes == 0 || p->nframes > 2) {
        c->malformed++;
        return;
    }
    for (i = 0; i < p->nframes; i++) {
        if (p->len[i] > VOICE_OPUS_MAX || !voice_packet_ok(p->opus[i], p->len[i])) {
            c->malformed++;
            return;
        }
    }

    number = unwrap(j, p->seq);
    last = number + p->nframes - 1;
    a = at - last * VOICE_FRAME_US;
    if (j->any && (a - quickest(j) < JUMP_BACK_US || a - quickest(j) > JUMP_ON_US)) {
        voice_jitter_init(j);
        number = unwrap(j, p->seq);
        last = number + p->nframes - 1;
        a = at - last * VOICE_FRAME_US;
    }
    if (!j->any) {
        j->any = 1;
        j->next = number;
        j->newest = number - 1;
        j->base = j->base_before = a;
        j->base_at = at;
    }
    before = j->newest;
    j->last_at = at;
    if (p->nframes == 2) {
        j->two = TWO_FOR;
        if (number <= before)
            j->overlap = 1;
    } else if (j->two > 0) {
        j->two--;
    }

    known = slot_of(j, last)->number == last;
    if (known) {
        c->duplicate++;
    } else {
        note_base(j, a, at);
        if (path != NULL)
            voice_path_note(path, a - quickest(j));
        if (last < j->next && j->started)
            c->late++;
    }
    for (i = 0; i < p->nframes; i++) {
        int fresh = store(j, c, p, i, number + (int64_t)i, at);
        if (fresh && i == 0 && p->nframes == 2 && j->overlap)
            c->copies++;
    }
    if (last > j->newest)
        j->newest = last;
}

/* ---- playing ------------------------------------------------------------------ */

int32_t voice_jitter_target(const voice_jitter *j, const voice_path *path, int32_t ahead_us)
{
    int32_t t = voice_path_late(path) + ahead_us;
    if (path->n < 10u)
        t = ahead_us > VOICE_DELAY_NEW_US / 2 ? VOICE_DELAY_NEW_US / 2 + ahead_us : VOICE_DELAY_NEW_US;
    if (t < VOICE_DELAY_MIN_US)
        t = VOICE_DELAY_MIN_US;
    if (t > VOICE_DELAY_MAX_US)
        t = VOICE_DELAY_MAX_US;
    return j->two > 0 ? t + VOICE_FRAME_US : t;
}

int64_t voice_jitter_excess(const voice_jitter *j, int32_t target)
{
    return j->delay - target;
}

static voice_step step_of(voice_what what, int64_t us, const voice_slot *slot)
{
    voice_step s;
    s.what = what;
    s.us = (int32_t)us;
    s.slot = slot;
    return s;
}

/* The frame `next`, which is there. */
static voice_step hand_out(voice_jitter *j)
{
    voice_slot *s = slot_of(j, j->next);
    s->waiting = 0;
    j->next++;
    j->behind = j->missing = 0;
    return step_of(VOICE_PLAY, VOICE_FRAME_US, s);
}

/* A hole that is not worth filling: at the start, or when what follows is
 * already later than it should be. */
static int skips(const voice_jitter *j, int32_t target, int64_t play, int starting)
{
    int64_t over = play - j->next * VOICE_FRAME_US - quickest(j) - target;
    return starting ? over >= 0 : j->missing > 0 && over >= VOICE_FRAME_US;
}

voice_step voice_jitter_step(voice_jitter *j, voice_counts *c, int32_t target, int64_t play)
{
    int starting = !j->started;
    if (!j->started) {
        int64_t from = quickest(j) + j->next * VOICE_FRAME_US + target;
        if (from > play)
            return step_of(VOICE_WAIT, from - play < 1000000 ? from - play : 1000000, NULL);
        j->started = 1;
    }
    /* Time that was filled while waiting stands for the frames that turn out lost. */
    while (j->behind >= VOICE_FRAME_US && !has(j, j->next) && j->newest > j->next) {
        j->behind -= VOICE_FRAME_US;
        j->next++;
        c->lost++;
    }
    while (!has(j, j->next) && j->newest > j->next && skips(j, target, play, starting)) {
        j->next++;
        c->lost++;
    }
    if (has(j, j->next)) {
        j->delay = play - j->next * VOICE_FRAME_US - quickest(j);
        return hand_out(j);
    }
    if (j->newest > j->next) {
        j->next++;
        c->lost++;
        j->missing += VOICE_FRAME_US;
        return step_of(VOICE_LOST, VOICE_FRAME_US, NULL);
    }
    if (j->end != 0)
        return step_of(VOICE_OVER, 0, NULL);
    if (j->missing >= VOICE_GONE_US) {
        j->timed_out = 1;
        return step_of(VOICE_OVER, 0, NULL);
    }
    j->behind += STEP_US;
    j->missing += STEP_US;
    return step_of(VOICE_LATE, STEP_US, NULL);
}

void voice_jitter_skip(voice_jitter *j, voice_counts *c, int32_t target, int64_t play)
{
    int64_t from = quickest(j) + target;
    if (!j->any)
        return;
    while (j->next <= j->newest && from + j->next * VOICE_FRAME_US < play) {
        slot_of(j, j->next)->waiting = 0;
        j->next++;
        c->dropped++;
    }
    j->started = 0;
    j->behind = j->missing = 0;
}

voice_step voice_jitter_take(voice_jitter *j, voice_counts *c, int32_t hold_us, int64_t now)
{
    int64_t since = now, left, i;
    j->started = 1;
    if (has(j, j->next))
        return hand_out(j);
    if (j->newest > j->next) {
        for (i = j->next + 1; i <= j->newest; i++)
            if (has(j, i) && slot_of(j, i)->at < since)
                since = slot_of(j, i)->at;
        left = since + hold_us - now;
        if (left > 0)
            return step_of(VOICE_WAIT, left, NULL);
        j->next++;
        c->lost++;
        return step_of(VOICE_LOST, VOICE_FRAME_US, NULL);
    }
    if (j->end != 0)
        return step_of(VOICE_OVER, 0, NULL);
    left = j->last_at + VOICE_GONE_US - now;
    if (left > 0)
        return step_of(VOICE_WAIT, left, NULL);
    j->timed_out = 1;
    return step_of(VOICE_OVER, 0, NULL);
}
