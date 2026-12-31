/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Back in time: the session is as it was at a moment near the one that was asked for, with all that had been told until the one
 * that was asked for and nothing that was told later. In the invented world of nav_world.h. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_names.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

#define STEPS 3000u          /* ten minutes */

static sbx_sim *world(uint64_t seed)
{
    const sbx_nav *n = nav_world();
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    T_ASSERT(n != NULL);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    return s;
}

static uint32_t dice(uint32_t *v, uint32_t n)
{
    *v = *v * 1664525u + 1013904223u;
    return (*v >> 8) % n;
}

/* The whole session as it would be saved, paused or not. Without what counts on when it goes back, so that others see that it has: how
 * often an aircraft has jumped, and changed its flight plan. */
static uint64_t digest(sbx_sim *s)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    const int paused = s->st.paused;
    buf b;
    size_t i;
    buf_init(&b, 1u << 22);
    sbx_sim_set_paused(s, 1);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    sbx_sim_set_paused(s, paused);
    for (i = 0; i < b.len; i++) {
        if (b.p[i] == ' ' && b.len - i > 7u && (memcmp(b.p + i, " jumps=", 7) == 0 || memcmp(b.p + i, " rev=", 5) == 0))
            for (i++; i < b.len && b.p[i] != ' '; i++) {}
        h = (h ^ (unsigned char)b.p[i]) * UINT64_C(0x100000001b3);
    }
    buf_free(&b);
    return h;
}

/* What was told, and what the session was after everything of that moment. */
typedef struct {
    uint64_t was[STEPS + 1u];
    uint32_t told[STEPS + 1u]; /* the number of the last command that was told until then */
    uint32_t told_ms[STEPS + 1u];
} past;

static void test_any_time(void)
{
    static const char *const SAY[] = {"dct tevka", "fh 180", "dct lumix", "rejoin", "cm 9000", "spd 230", "tl 090", "dct dorun", "cm 6000", "tr 270"};
    past *p = calloc(1, sizeof *p);
    uint32_t seed;
    unsigned backs = 0, kept = 0;
    T_ASSERT(p != NULL);
    for (seed = 1; seed <= 8; seed++) {
        sbx_sim *s = world(seed);
        uint32_t d = seed * 7919u, n = 0, who[2], i;
        T_CASE("back to any time");
        who[0] = play_add(s, "i l j -40 25 12000 A320");
        who[1] = play_add(s, "i l j -200 30 9000 DH8D");
        OK(who[0], "fp a320 350 xxdb lumix dct xxfa");
        for (i = 0; s->st.ms / SBX_STEP_MS < STEPS && i < 2u * STEPS; i++) {
            uint32_t at = s->st.ms / SBX_STEP_MS;
            if (dice(&d, 60) == 0 && play_cmd(s, who[dice(&d, 2)], SAY[dice(&d, 10)]) == 0) {
                n++;
                p->told_ms[at] = 1;
            } else
                p->told_ms[at] = 0;
            p->told[at] = n;
            p->was[at] = digest(s);
            play_step(s);
            if (at > 200u && dice(&d, 150) == 0) {
                const uint32_t now = s->st.ms, secs = 1u + dice(&d, 90), to = now > secs * 1000u ? now - secs * 1000u : 0;
                uint32_t there;
                T_ASSERT(sbx_sim_rewind(s, (int)secs) > 0);
                there = s->st.ms / SBX_STEP_MS;
                T_ASSERT(s->st.ms <= to + 5000u && s->st.ms + 10000u >= to);
                T_ASSERT(p->told[there] == p->told[to / SBX_STEP_MS]); /* all that was told until then, and no more */
                T_ASSERT(digest(s) == p->was[there]);
                kept += s->st.ms % SNAP_MS != 0;
                n = p->told[there];
                sbx_sim_set_paused(s, 0);
                sbx_check_init(&play_check);
                backs++;
            }
        }
        sbx_sim_free(s);
    }
    T_ASSERT(backs > 60 && kept > 5);
    free(p);
}

/* As it was found: told 33 seconds ago, half a minute back, and it flew the way of before. */
static void test_a_little_more(void)
{
    unsigned ago, at;
    for (at = 0; at < 10; at++)
        for (ago = 25; ago < 40; ago++) {
            sbx_sim *s = world(3);
            const uint32_t id = play_add(s, "i l j -40 25 12000 A320");
            const ac *c;
            T_CASE("told a little before that time");
            OK(id, "fh 270");
            play_run(s, 40.0 + at);
            OK(id, "fh 100");
            play_run(s, ago);
            OK(0, "back 30");
            c = sim_get(s, id);
            t_checks++;
            if ((fabs(sbx_angle(c->want, sbx_norm360(100.0 - s->f->apt.magvar))) < 1.0) != (ago >= 30u))
                t_fail(__FILE__, __LINE__, "told %u s ago, at %u s: its heading is %.0f", ago, 40u + at, c->want);
            sbx_sim_free(s);
        }
}

/* Told while it is paused, also at the beginning, and back again to that moment. */
static void test_paused(void)
{
    sbx_sim *s = world(4);
    const uint32_t id = play_add(s, "i l j -40 25 12000 A320");
    double heading;
    T_CASE("told while it is paused");
    play_run(s, 47.0);
    OK(0, "back 20");
    OK(id, "fh 100");
    heading = sim_get(s, id)->want;
    OK(0, "un");
    play_run(s, 31.0);
    OK(0, "back 30");
    T_ASSERT(sim_get(s, id)->want == heading);
    OK(0, "un");
    play_run(s, 3.0);
    OK(id, "fh 200");
    play_run(s, 10.0);
    OK(0, "back 11");
    T_ASSERT(sim_get(s, id)->want == heading);
    sbx_sim_free(s);
}

/* So many commands that the oldest moments go: still right, only less far. */
static void test_many(void)
{
    sbx_sim *s = world(5);
    const uint32_t id = play_add(s, "i l j -40 25 12000 A320");
    char line[24];
    unsigned i;
    int got;
    T_CASE("many commands");
    for (i = 0; i < 400; i++) {
        snprintf(line, sizeof line, "fh %u", 1u + (i * 7u) % 360u);
        OK(id, line);
        play_run(s, 1.0);
        T_ASSERT(s->nsnap <= SNAPS);
    }
    got = sbx_sim_rewind(s, 900);
    T_ASSERT(got > 120 && got < 400);
    sbx_sim_free(s);
}

void suite_sbx_back(void)
{
    test_any_time();
    test_a_little_more();
    test_paused();
    test_many();
}
