/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: JSON as openfsd's own files need it (native.h):
 * reading that names the line and keeps what it does not know, and the one
 * layout for writing. PURE. */
#ifndef OPENFSD_SWEATBOX_NJSON_H
#define OPENFSD_SWEATBOX_NJSON_H

#include "core/buf.h"
#include "core/json.h"
#include "sweatbox/native.h"

/* ---- reading ---------------------------------------------------------------- */

typedef struct {
    slice text;
    json_tok *t;
    int n;
    sbx_issues *is;
    text_lang lang;          /* its */
    char where[100];         /* what is being read, for the issues: "stand 101", in that language */
    size_t at;               /* the line of a place in the text: found so far */
    int line;
} nj_doc;

/* text: UTF-8 without control characters (sbxt_load), kept by the caller. 0 or
 * -1 with an issue: not JSON, or not an object. */
int nj_open(nj_doc *d, slice text, sbx_issues *is);
void nj_close(nj_doc *d);
int nj_line(nj_doc *d, int tok);

/* Below, `member` is the name of the value at tok in the file, for the issue when
 * the value is wrong. NULL: no issue, the caller has one of its own. */

/* Sort the members of an object: at[k] becomes the value of names[k], or -1. The
 * others are appended to extra as "name":value,... (may be NULL: dropped with an
 * issue). A name that is there twice: the first counts, with an issue. Returns 0,
 * or -1 when tok is not an object (all at[] -1, with an issue about `member`). */
int nj_members(nj_doc *d, int tok, const char *member, const char *const *names, int n, int *at, buf *extra);
/* Append `"name":{inner}` to extra when inner has something. */
void nj_nest(buf *extra, const char *name, const buf *inner);
/* extra as a JSON object text: malloc'd, or NULL when there is nothing. */
char *nj_extra(const buf *extra);

/* Values. 0, or -1 with an issue that says what it must be; tok < 0: -1 without one. */
int nj_number(nj_doc *d, int tok, const char *member, double lo, double hi, int decimals, double *out);
/* One line; cut with an issue, or without a member with 1. */
int nj_text(nj_doc *d, int tok, const char *member, char *out, size_t cap);
int nj_word(nj_doc *d, int tok, const char *member, const char *const *words, int n, int *out); /* one of these: its index */
int nj_point(nj_doc *d, int tok, const char *member, sbx_pt *out);            /* [latitude, longitude] */
int nj_array(nj_doc *d, int tok, const char *member);
/* Lines of text, "one" or ["one", "two"]: malloc'd, joined with LF. NULL when it is
 * not there or wrong. */
char *nj_lines(nj_doc *d, int tok, const char *member);
/* A number as an issue has it: "0.001", "60000". Returns out. */
#define NJ_NUMBER_MAX 24
const char *nj_plain(double v, char *out);
/* An issue at a token: "stand 101: ..." */
#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
void nj_say(nj_doc *d, int severity, int tok, const char *fmt, ...);

/* ---- writing ---------------------------------------------------------------- */

/* First plain JSON into a buf, where these put the commas. */
void nj_key(buf *b, const char *name);
void nj_open_in(buf *b, char bracket);           /* '{' or '[' as an element of an array */
void nj_put_text(buf *b, const char *name, const char *s);
void nj_put_number(buf *b, const char *name, double v, int decimals);
void nj_put_point(buf *b, sbx_pt p);             /* an element of an array */
void nj_put_lines(buf *b, const char *name, const char *text); /* as nj_lines reads it */
void nj_put_list(buf *b, const char *name, const char *list);  /* "AAL,ACA" as an array */
/* Members of an extra (nj_extra), or of the object `section` in it (NULL: those
 * of the extra itself apart from `nested`, names separated by blanks). */
void nj_put_extra(buf *b, const char *extra, const char *section, const char *nested);
/* Those of `name` in the object `section`. */
void nj_put_extra_of(buf *b, const char *extra, const char *section, const char *name);
/* Those of a runway's ends ("0" and "1" in "ends") change places. */
void nj_swap_ends(char **extra);
int nj_has_extra(const char *extra, const char *section);

/* Then in the one layout; dense: one record to a line, no blanks. compact is JSON
 * written by the functions above. 0 or -1. */
int nj_layout(slice compact, int dense, buf *out);
/* More than any text of a document can have: what is read, all of it Latin-1. */
#define NJ_TEXT_MAX (2u * SBX_COPY_MAX)

#endif
