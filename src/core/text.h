/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The words people read, in the language each of them chose.
 *
 * No text for people is written in the code. It is in locale/en.toml, by key,
 * and tools/text.c makes a header for each component from it: "text/gui.h"
 * has the keys under [gui...]. The key `sign_in` under [gui.launcher] is
 * gui_launcher_sign_in here. See locale/README.md.
 *
 *   T(key)          the text in this program's own language (one person uses it)
 *   TL(lang, key)   the text in someone's language (the server: a session, a request)
 *   TN(key, n)      with forms for numbers: "1 aircraft is", "2 aircraft are"
 *   TNL(lang, key, n)
 *   TE(key)         the English text, a string literal: log lines, whose sections
 *                   ([server.log]) have no translations
 *   TR(key)         a reference to it, for tables; text_get(lang, ref) reads it
 *
 * A text with placeholders is a printf format, and the compiler checks its
 * arguments against the English one. Give it to text_snprintf, not snprintf:
 * a translation may need the arguments in another order ("%2$s").
 *
 * T and TL are calls, not literals: never put them beside a string literal
 * to join the two, and never join two texts into a sentence.
 */
#ifndef OPENFSD_CORE_TEXT_H
#define OPENFSD_CORE_TEXT_H

#include <stdarg.h>
#include <stddef.h>

#include "core/atomic.h"
#include "text/langs.h" /* generated: TEXT_LANGS */

#if defined(__GNUC__) || defined(__clang__)
#define TEXT_FMT1 __attribute__((format_arg(2)))
#define TEXT_FMT2 __attribute__((format_arg(3))) __attribute__((format_arg(4)))
#define TEXT_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define TEXT_FMT1
#define TEXT_FMT2
#define TEXT_PRINTF(a, b)
#endif

/* An index of text_langs. A value from elsewhere goes through text_lang_ok. */
typedef int text_lang;
#define TEXT_ENGLISH 0

/* The forms of a text with a number, after CLDR's categories. */
enum { TEXT_ZERO, TEXT_ONE, TEXT_TWO, TEXT_FEW, TEXT_MANY, TEXT_OTHER, TEXT_FORMS };
typedef struct {
    const char *f[TEXT_FORMS];
} text_forms;

typedef const char *const *text_ref; /* one text in every language */

typedef struct {
    const char *tag;  /* BCP 47: "en", "pt-BR" */
    const char *name; /* in the language itself: "English" */
    int (*form)(long long n);
} text_lang_info;

extern const text_lang_info text_langs[TEXT_LANGS]; /* English first; generated */

/* This program's own language: English until it is set. It may change at any
 * time and from any thread; who reads a text then gets the old one or the new. */
#define text_lang_now ((text_lang)a32_load(&text_lang_own_))
extern a32 text_lang_own_;
void text_lang_set(text_lang l);
/* What the environment asks for, as programs in a terminal find it: the first
 * of LC_ALL, LC_MESSAGES and LANG that is set. English for "C", without any,
 * and where there is no such language. */
text_lang text_lang_env(void);
/* The same as a tag, as it is there ("de_AT.UTF-8"): "en" for "C", "" without any. */
const char *text_env_tag(void);

/* The language offered for a wanted tag, by RFC 4647 lookup: "de-AT" finds
 * "de", "pt" finds "pt-BR". -1 when there is none ("" and NULL too). */
text_lang text_lang_find(const char *tag);
/* The best one for an Accept-Language header, or -1. */
text_lang text_lang_accept(const char *header);
/* l, or English when it is not the index of a language. */
text_lang text_lang_ok(int l);

/* For the languages (locale/README.md, "plural"). */
int text_form_one_other(long long n);
int text_form_other(long long n);

const char *text_get(text_lang l, text_ref r);

/* printf's functions for texts: they also know "%2$s", on every system. */
int text_snprintf(char *out, size_t cap, const char *fmt, ...) TEXT_PRINTF(3, 4);
int text_vsnprintf(char *out, size_t cap, const char *fmt, va_list ap) TEXT_PRINTF(3, 0);

/* The English text goes in for the compiler alone, which checks arguments against it. */
static inline TEXT_FMT1 const char *text_one_(const char *s, const char *english)
{
    (void)english;
    return s;
}
TEXT_FMT2 const char *text_form_(const text_forms *forms, long long n, const char *one, const char *other, text_lang l);

#define TL(lang, key) text_one_(tx_##key[lang], TXE_##key)
#define T(key) TL(text_lang_now, key)
#define TNL(lang, key, n) text_form_(tx_##key, (long long)(n), TXE_##key##_one, TXE_##key##_other, (lang))
#define TN(key, n) TNL(text_lang_now, key, n)
#define TE(key) TXE_##key
#define TR(key) tx_##key

#endif
