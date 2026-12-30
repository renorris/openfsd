/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The command language of the sweatbox, as data: one table for the server
 * that obeys it, the help, and what completes and explains commands in the
 * window and the terminal. PURE.
 *
 * Every way in speaks this language: the frequency and private messages of a
 * controller client, the sweatbox window (each button sends the line it
 * shows), the terminal and the adapters' windows. The words and their meaning
 * are TWRTrainer's; what openfsd adds is marked SBX_C_EXT.
 *
 *   [CALLSIGN,] command [parameters] [; command ...]
 *
 * And it understands the words of the radio for them: "EIN123, turn left heading 200, descend and maintain 4000" (phrase.c).
 */
#ifndef OPENFSD_SWEATBOX_CMD_H
#define OPENFSD_SWEATBOX_CMD_H

#include <stddef.h>

#include "core/text.h"

enum { /* groups, for help and menus */
    SBX_G_ADD = 1, SBX_G_GROUND, SBX_G_TAKEOFF, SBX_G_AIR, SBX_G_NAV, SBX_G_APPROACH, SBX_G_PATTERN, SBX_G_XPDR,
    SBX_G_PLAN, SBX_G_SIM, SBX_G_SESSION, SBX_G_FILES, SBX_G_DEBUG, SBX_G_COUNT
};
enum { /* flags */
    SBX_C_AIRCRAFT = 1,  /* needs an aircraft */
    SBX_C_DESK = 2,      /* obeyed by the server (sessions, files, access), not by a session's simulation */
    SBX_C_EXT = 4,       /* openfsd's, not TWRTrainer's */
    SBX_C_ADMIN = 8,     /* administrators */
    SBX_C_HIDDEN = 16,   /* sent by programs: not for help, menus or completion */
    SBX_C_LISTS = 32,    /* lists what is in the navigation data, which can be private (sbx_sim_nav_private). Never done later
                          * (`in`, `at`, the commands of a scenario): everybody would get what comes then */
    SBX_C_LOOKS = 64,    /* says what is in it at one place */
    SBX_C_PLACES = 128   /* names a place at an airport, and takes another airport in front of it: ksfo/28r (prefix.c) */
};

#define SBX_HELP_MAX 120

typedef struct {
    const char *name;     /* "taxi" */
    const char *aliases;  /* "ph" or "ds is slow sl speed", "" */
    const char *params;   /* "PATH [hs POINTS]", "": capitals stand for a value, the rest is typed as it is, */
                          /* [ ] can be left out, | is one or the other. FIX, SID, STAR, APPROACH and AIRWAY are names in the */
                          /* navigation data: what completes a line looks there */
    text_ref what;        /* what it does, one line of at most SBX_HELP_MAX bytes: sbx_cmd_what */
    const char *example;  /* "taxi k c d 27 hs 33l": a whole command. Never empty */
    unsigned char group, flags;
} sbx_cmd;

size_t sbx_cmd_count(void);
const sbx_cmd *sbx_cmd_at(size_t i);
/* By name or alias, in any case (n: length of word). NULL if there is none. */
const sbx_cmd *sbx_cmd_find(const char *word, size_t n);
/* The command that a line begins with, and what is behind its name (args, may be NULL): by name or alias, or as it is said on the
 * radio in several words: "on course", "turn left heading 250" (of these, only sbx_cmd_plain has the parameters). for_aircraft: the line
 * goes to one, so that `resume nav` is its own navigation; else that is the desk's `resume`, and a saved session "nav". NULL: there is
 * none, or it is not clear which (sbx_cmd_why), and args is behind the first word. */
const sbx_cmd *sbx_cmd_read(const char *line, int for_aircraft, const char **args);
/* Behind those words, if p begins with them for that command ("rejoin", "asfiled"): p + ..., or NULL. */
const char *sbx_cmd_said(const char *p, const char *command);
/* As controllers say it on the radio, as a command: "turn left heading 250" -> "tl 250", "at DUB descend and maintain 5000" -> "at DUB cm
 * 5000". One instruction. 1: out has the command; 0: it is not said like that, and out is the line as it is; -1: it is, but not clear, or
 * more than one: sbx_cmd_why says it. out: at least SBX_PLAIN_MAX. */
#define SBX_PLAIN_MAX 1100u
int sbx_cmd_plain(const char *line, char *out, size_t cap);
/* Why nobody understands that line, for people: "Is 250 a speed or a flight level?" 0: there is no more to say than that there is no
 * such command. */
int sbx_cmd_why(const char *line, text_lang lang, char *out, size_t cap);
const char *sbx_cmd_what(const sbx_cmd *c, text_lang lang);  /* "Taxi via taxiways and runways, ..." */
const char *sbx_group_name(int group, text_lang lang);       /* "On the ground" */

/* "CALLSIGN, rest" -> 1, cs filled (capitals) and *rest set to what follows,
 * perhaps nothing; 0: no callsign there. As controller clients send to a
 * selected aircraft. A callsign is 2 to 10 letters, digits, '-' and '_'. */
int sbx_cmd_address(const char *line, char *cs, size_t cap, const char **rest);
/* The first of several commands separated by ';', trimmed, into out. Returns
 * what comes after it, NULL after the last one. What is said as on the radio comes as commands, one after the other: "turn left
 * heading 200, descend and maintain 4000" is "tl 200" and then "cm 4000". If one part of it is not understood, all of it up to the ';'
 * comes as it was written, and sbx_cmd_read says NULL to it. "Radar contact" and the like is "": there is nothing to do. Text to the end of the line
 * belongs to `say`, `remarks`, `fp` and `vp`, also behind a callsign, `in 30` or `at DUB`.
 * out can be "" (nothing between two ';'): go on with the next. It is "" too
 * when the command does not fit: make out as long as the line may be.
 * A callsign before the first command is not repeated: it is up to the caller
 * that the others are for the same aircraft. */
const char *sbx_cmd_split(const char *line, char *out, size_t cap);
/* What `at` waits for can be several words: "fl 120", "5 nm from dub". p: behind the word `at`. Returns where the
 * command for then begins ("" there is none), never past a ';'. */
const char *sbx_cmd_behind_when(const char *p);

/* An approach as people say it: "ILS 28L", "RNAV Z 28L", "VOR-A". type, id, rwy: of its sbx_nav_route. Without the blanks it is
 * what `app` takes too: "ils28l". */
void sbx_app_words(char *out, size_t cap, char type, const char *id, const char *rwy);

#endif
