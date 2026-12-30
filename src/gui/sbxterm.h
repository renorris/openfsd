/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the sweatbox terminal (sbxcli.c) says and understands, without a
 * terminal: the few words that are its own, how a line of the conversation, an
 * aircraft or a session is written, as text and as JSON, the live list, and
 * what can stand at the cursor. PURE. The commands of the sweatbox are those of
 * sweatbox/cmd.h and are completed by sbxctl.h, as in the window.
 */
#ifndef OPENFSD_GUI_SBXTERM_H
#define OPENFSD_GUI_SBXTERM_H

#include "core/buf.h"
#include "core/text.h"
#include "gui/sbxctl.h"

/* ---- its own words -------------------------------------------------------------- */

enum { ST_PUT = 0, ST_USE, ST_GET, ST_WATCH, ST_WAIT, ST_RUN, ST_QUIT, ST_WORDS };
typedef struct {
    const char *name, *also; /* also: other names, blanks between */
    const char *params;      /* written as in cmd.h */
    text_ref help;
} st_word;
const st_word *st_word_at(int i);         /* 0..ST_WORDS-1 */
int st_word_find(const char *s, size_t n); /* ST_*, or -1. ASCII case ignored */
/* The one a line begins with, or -1. "exit" ends the terminal, but "exit E6" is for an aircraft. */
int st_line_word(const char *line);

typedef struct {
    int word;                /* ST_* */
    int kind;                /* get: V2_SBX_F_* */
    char a[512];             /* put, use, run: the file. get: the name there. watch, wait: words */
    char b[512];             /* put, use: the name there, get: the file. "" not said */
    double seconds;          /* wait */
    int none;                /* watch: off. wait: until no aircraft has the words */
} st_do;
/* A command of its own. 0, or -1 with a reason. */
int st_parse(const char *cmd, st_do *out, char *err, size_t cap);

/* What can stand at the cursor: sct_complete, and the terminal's own words. In
 * a file's name (*file: where it begins in the line, else -1) the caller looks. */
void st_complete(const char *line, size_t cursor, const sct_names *names, sct_hint *out, long *file);
/* What all of the offers begin with goes in (as a shell does it): the new cursor,
 * or 0 when that says no more than what is there. */
size_t st_take_common(char *line, size_t cap, size_t cursor, const sct_hint *h);

/* ---- text ------------------------------------------------------------------------- */

/* As a terminal may have it: what comes from elsewhere moves no cursor and
 * changes no colour. */
void st_clean(buf *out, const char *z, size_t n);
/* A line as lines of at most `width` columns, broken between words, "\n" and two
 * blanks where it goes on. */
void st_wrap(buf *out, const char *z, size_t n, int width);
/* "error: No." */
void st_error(buf *out, const char *z);
/* One line of the conversation, without its end. Nothing for an answer that
 * says nothing. */
void st_line(buf *out, const sbxc_line *l, int colour);
/* "EIDW paused EIN123> ". at: the airport of the session where they work (sbxc_view.at). cs: the aircraft chosen, "" none. */
void st_prompt(char *out, size_t cap, const v2_sbx_session *s, const char *at, const char *cs);
/* The live list: exactly `rows` lines, with "\r\n" between them. */
void st_table(buf *out, const sct_list *l, const v2_sbx_session *s, const char *at, int width, int rows, int colour);
/* "holding short of 28L, taxi F B4 28L": an aircraft's line in a list of changes. */
void st_change(buf *out, const v2_sbx_aircraft *a);

/* ---- JSON: one object each, without the end of the line ----------------------------- */

void st_json_line(buf *out, const sbxc_line *l, const char *source, unsigned line); /* source: where the command is from, "" */
void st_json_error(buf *out, const char *text, const char *source, unsigned line);  /* of the terminal itself */
void st_json_note(buf *out, const char *event, const char *text);
void st_json_aircraft(buf *out, const v2_sbx_aircraft *a);
void st_json_gone(buf *out, uint64_t session, const char *callsign);
/* s NULL: none is joined. still: without what changes by itself every second. */
void st_json_session(buf *out, const v2_sbx_session *s, int still);
void st_json_sessions(buf *out, const sbxc_view *v);
void st_json_files(buf *out, const sbxc_view *v);

#endif
