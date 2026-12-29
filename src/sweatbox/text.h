/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: text and numbers of the airport and scenario
 * files, the same way for every format, so that a value read from one and
 * written to another stays the same value. PURE. */
#ifndef OPENFSD_SWEATBOX_TEXT_H
#define OPENFSD_SWEATBOX_TEXT_H

#include "core/buf.h"
#include "core/slice.h"
#include "sweatbox/apt.h"

#define SBX_DEC_PT 7     /* decimals of a coordinate: about a centimetre */
#define SBX_DEC_VAR 4    /* of a variation */
#define SBX_DEC_NUM 1    /* of feet, knots, headings */
#define SBX_DEC_NM 3     /* of a distance in miles */

/* A file as UTF-8 text without a byte order mark: bytes that are not UTF-8 are
 * taken as Latin-1, control characters are blanks (not tabs and line ends).
 * malloc'd, NUL-terminated; *n its length. NULL with a reason
 * in issues: more than max bytes, a NUL in it (not text), or no memory. */
char *sbxt_load(slice in, size_t max, size_t *n, sbx_issues *issues);

/* Bytes of the UTF-8 character at s, 0 when there is none (RFC 3629). */
size_t sbxt_char(slice s);
/* UTF-8, and no control characters but tabs and line ends. */
int sbxt_is_text(slice s);
/* After snprintf into cap bytes: when that cut it, no part of a character is left at the end, and no blank or comma. */
void sbxt_mend(char *text, size_t cap);
#define SBXT_MORE "\xe2\x80\xa6" /* ... as one character: something was left out here */
/* Copies a line for people; when it has no room, whole words of it and SBXT_MORE. */
void sbxt_fit(char *out, size_t cap, const char *text);

/* The next line, also an empty one, without its end (LF, CRLF or CR). 0: none left. */
int sbxt_line(slice *rest, slice *line);
slice sbxt_trim(slice s);                       /* blanks and tabs at both ends */
int sbxt_ieq(slice a, const char *b);           /* equal in any case (ASCII) */
int sbxt_iprefix(slice a, const char *lower);
int sbxt_icmp(const char *a, const char *b);
char sbxt_up(char c);
/* Copy s to dst: control characters become blanks, those at the ends are left
 * out, and it is cut at a whole character.
 * Returns 1 when it was cut. */
int sbxt_copy(char *dst, size_t cap, slice s);
int sbxt_copy_up(char *dst, size_t cap, slice s);   /* and in capitals (ASCII) */
char *sbxt_dup(const char *s, size_t n);            /* malloc'd, or NULL */
int sbxt_same(const char *a, const char *b);        /* NULL is "" */
int sbxt_blank(const char *text);                   /* nothing in it but blanks and line ends, or NULL */

/* v as it will be written with that many decimals: every reader rounds with
 * this, so reading what was written gives the same number again. */
double sbxt_round(double v, int decimals);
sbx_pt sbxt_round_pt(sbx_pt p);
/* v with at most max_dec decimals, without trailing zeros past min_dec. */
void sbxt_put_num(buf *b, double v, int min_dec, int max_dec);

/* Comment lines: one that begins with ';' for each line of text (NULL: none). */
void sbxt_put_comment(buf *b, const char *text, const char *eol);
void sbxt_put_comment_line(buf *b, slice line, const char *eol);
/* What a comment line says: without the ';' and one blank after it. */
slice sbxt_comment(slice line);

/* A list of airlines, "AAL,ACA": capitals, only codes of two or three letters
 * or digits, each once is not asked for. Returns how many entries were left out. */
int sbxt_airlines(char *dst, size_t cap, slice s);

/* The surfaces of an airport in the order openfsd's format has them: runways,
 * taxiways with their parts together, holds, parking; within that as in the
 * document. out: ns indices. 0, or -1 (no memory). */
int sbxt_order(const sbx_apt *a, int *out);
/* `base` made into a name of that kind that nothing has yet (apt: as an .apt
 * wants it). 0, or -1. */
int sbxt_free_name(const sbx_apt *a, sbx_kind kind, const char *base, int apt, char *out, size_t cap);

/* The language of an issue's text: is may be NULL (nobody reads it then). */
text_lang sbxt_lang(const sbx_issues *is);

/* The issue text for something of the user's: at most 40 characters of it. */
const char *sbxt_quote(slice s, char *out, size_t cap);

#endif
