/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A sweatbox to give commands to, step by step, on the example airport. The
 * checks of sbx_check.h hold after every step. */
#ifndef OPENFSD_TEST_SBX_PLAY_H
#define OPENFSD_TEST_SBX_PLAY_H

#include "harness.h"
#include "sbx_check.h"
#include "text/sweatbox.h"

#define EIDW "tests/fixtures/sweatbox/EIDW.apt"

extern char play_said[SAY_MAX];  /* the last line a command answered */
extern unsigned play_lines;      /* and how many */
extern char play_answer[4u * SAY_MAX]; /* all of them, with a line feed behind each */
extern char play_heard[4000];    /* what was reported since the last time it was cleared */
extern uint32_t play_khz;
extern sbx_check play_check;
/* Which commands and aliases (0: the command's name) were done, and refused to an aircraft. */
extern unsigned char play_done[200][8], play_refused[200];

/* The commands of flying by navigation data: test_sbx_nav_cmd.c does them all, test_sbx_obey.c the others. */
int play_of_nav(const sbx_cmd *c);
void play_none_forgotten(int nav); /* every command of those was done by every name, and refused once */
/* What the table says of a parameter is what the command does: the first one can be left out where it is in brackets,
 * and only there. */
void play_parameters(sbx_sim *s, uint32_t ground, uint32_t air, int nav);

void play_hear(void *ud, int kind, uint32_t id, uint32_t khz, const char *text); /* sbx_sim_config.say */
int play_cmd(sbx_sim *s, uint32_t id, const char *line);
int play_say(sbx_sim *s, uint32_t id, const char *line);       /* all that is said in one line, as a window sends it: how many commands were refused */
void play_airport(const char *file, sbx_apt *a);
void play_manual_airport(sbx_apt *a);                         /* the one of the sweatbox's manual */
sbx_sim *play_start_on(const sbx_apt *a, uint64_t seed);
sbx_sim *play_start(uint64_t seed);
void play_step(sbx_sim *s);
void play_run(sbx_sim *s, double secs);
int play_until(sbx_sim *s, uint32_t id, int st, double secs); /* until it is in that state: 1, or 0 after so many seconds */
/* `while (cond)` around one step of the simulation, for so many seconds of its time at most: then the test has failed. */
#define PLAY_WHILE(cond, secs) for (double left_ = (secs); (cond) && play_goes_on(&left_, __FILE__, __LINE__, #cond);)
int play_goes_on(double *left, const char *file, int line, const char *cond);
uint32_t play_add(sbx_sim *s, const char *args);              /* `add`, and which one that was */
const sbx_ac *play_at(const sbx_sim *s, uint32_t id);         /* never NULL */

/* What was said is compared with the texts of locale/en.toml: TE(key) is any sentence that
 * text can be, play_text(TE(key), ...) the one with these values. "" is anything at all. */
int play_like(const char *got, const char *sentence);
const char *play_text(const char *fmt, ...) TEXT_PRINTF(1, 2); /* kept until sixteen more were made */
int play_was_heard(const char *sentence);                      /* a whole line of play_heard */

/* Done, or refused with that sentence ("" any), with or without what the aircraft is doing in front. */
#define OK(id, line)                                                             \
    do {                                                                         \
        t_checks++;                                                              \
        if (play_cmd(s, (id), (line)) != 0)                                           \
            t_fail(__FILE__, __LINE__, "\"%s\" was refused: %s", (line), play_said);  \
    } while (0)
#define NO(id, line, why)                                                        \
    do {                                                                         \
        t_checks++;                                                              \
        if (play_cmd(s, (id), (line)) == 0)                                           \
            t_fail(__FILE__, __LINE__, "\"%s\" was done", (line));               \
        else if (play_lines != 1 || !(play_like(play_said, (why)) ||               \
                                      play_like(play_said, play_text(TE(sweatbox_refused_now), "%s", (why))))) \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\" (%u lines), want \"%s\"", (line), play_said, play_lines, (why)); \
    } while (0)

#define UNTIL(id, state, secs)                                                                             \
    do {                                                                                                   \
        t_checks++;                                                                                        \
        if (!play_until(s, (id), (state), (secs)))                                                              \
            t_fail(__FILE__, __LINE__, "not " #state " within %g s, but \"%s\"", (double)(secs), \
                   sbx_sim_get(s, (id)) != NULL ? sbx_sim_get(s, (id))->status : "gone");                  \
    } while (0)

#endif
