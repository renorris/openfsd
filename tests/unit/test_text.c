/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Texts by language (core/text.h). The generator, tools/text.c, is tested by
 * tests/locale/check.py. */
#include "harness.h"
#include "suites.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"

static void set_env(const char *name, const char *v)
{
#ifdef _WIN32
    char z[400];
    (void)snprintf(z, sizeof z, "%s=%s", name, v);
    (void)_putenv(z);
#else
    (void)setenv(name, v, 1);
#endif
}

static const char *const tx_t_hello[TEXT_LANGS] = {"Hello, %s"};
static const text_forms tx_t_planes[TEXT_LANGS] = {{{"", "%d plane", "", "", "", "%d planes"}}};
#define TXE_t_hello "Hello, %s"
#define TXE_t_planes_one "%d plane"
#define TXE_t_planes_other "%d planes"

/* Formats as a translation has them: the compiler has nothing to say about these. */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-security"
#endif
static int fmt(char *out, size_t cap, const char *f, ...)
{
    va_list ap;
    int n;
    va_start(ap, f);
    n = text_vsnprintf(out, cap, f, ap);
    va_end(ap);
    return n;
}

void suite_text(void)
{
    char b[128];
    size_t i;

    T_CASE("text: by key");
    text_snprintf(b, sizeof b, T(t_hello), "Aoife");
    T_ASSERT(strcmp(b, "Hello, Aoife") == 0);
    text_snprintf(b, sizeof b, TN(t_planes, 1), 1);
    T_ASSERT(strcmp(b, "1 plane") == 0);
    text_snprintf(b, sizeof b, TN(t_planes, 0), 0);
    T_ASSERT(strcmp(b, "0 planes") == 0);
    T_ASSERT(strcmp(text_get(TEXT_ENGLISH, TR(t_hello)), TE(t_hello)) == 0);

    T_CASE("text: numbered arguments");
    T_ASSERT(fmt(b, sizeof b, "%2$s, %1$d%%", 42, "yes") == 8 && strcmp(b, "yes, 42%") == 0);
    T_ASSERT(fmt(b, sizeof b, "%3$.1f|%1$-4s|%2$04d|%1$4s", "ab", 7, 2.25) == 18);
    T_ASSERT(strcmp(b, "2.2|ab  |0007|  ab") == 0);
    T_ASSERT(fmt(b, sizeof b, "%4$s %3$llu %2$ld %1$lld", -5000000000LL, -7L, 18446744073709551615ULL, "x") > 0);
    T_ASSERT(strcmp(b, "x 18446744073709551615 -7 -5000000000") == 0);
    T_ASSERT(fmt(b, sizeof b, "%3$x <%2$.*1$s>", 3, "callsign", 255u) == 8 && strcmp(b, "ff <cal>") == 0);
    T_ASSERT(fmt(b, sizeof b, "%2$c%1$.2f", 1.0, 'z') == 5 && strcmp(b, "z1.00") == 0);

    T_CASE("text: numbered arguments that do not fit, or are not right");
    T_ASSERT(fmt(b, 6, "%2$s-%1$s", "right", "left") == 10 && strcmp(b, "left-") == 0);
    T_ASSERT(fmt(b, 3, "%2$s-%1$s", "right", "left") == 10 && strcmp(b, "le") == 0);
    T_ASSERT(fmt(NULL, 0, "%2$s-%1$s", "right", "left") == 10);
    T_ASSERT(fmt(b, sizeof b, "%2$s", "right", "left") == -1); /* what is the first one? */
    T_ASSERT(fmt(b, sizeof b, "%1$s %s", "right", "left") == -1);
    T_ASSERT(fmt(b, sizeof b, "%s %s 100%%", "as", "ever") == 12 && strcmp(b, "as ever 100%") == 0);

    T_CASE("text: the environment's language");
    {
        static const char *const NAMES[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
        static const char *const CASES[][4] = {
            {"", "", "", ""},           {"", "", "de_AT.UTF-8", "de_AT.UTF-8"}, {"", "pt_BR", "de_AT.UTF-8", "pt_BR"},
            {"C", "pt_BR", "de", "en"}, {"", "", "C.UTF-8", "en"},              {"", "", "POSIX", "en"},
        };
        char was[3][100];
        size_t k;
        for (i = 0; i < 3; i++)
            (void)snprintf(was[i], sizeof was[i], "%s", getenv(NAMES[i]) ? getenv(NAMES[i]) : "");
        for (k = 0; k < sizeof CASES / sizeof CASES[0]; k++) {
            for (i = 0; i < 3; i++)
                set_env(NAMES[i], CASES[k][i]);
            T_EQ_STR(text_env_tag(), CASES[k][3]);
            T_EQ_INT(text_lang_env(), text_lang_ok(text_lang_find(CASES[k][3])));
        }
        for (i = 0; i < 3; i++)
            set_env(NAMES[i], was[i]);
    }

    T_CASE("text: which language");
    T_ASSERT(text_lang_find("en") == TEXT_ENGLISH && text_lang_find("EN") == TEXT_ENGLISH);
    T_ASSERT(text_lang_find("en-IE") == TEXT_ENGLISH && text_lang_find("en_US.UTF-8") == TEXT_ENGLISH);
    T_ASSERT(text_lang_find("xx") == -1 && text_lang_find("") == -1 && text_lang_find(NULL) == -1);
    T_ASSERT(text_lang_find("e") == -1 && text_lang_find("eng") == -1 && text_lang_find("C") == -1);
    T_ASSERT(text_lang_accept("xx, en-GB;q=0.5") == TEXT_ENGLISH && text_lang_accept("xx;q=1") == -1);
    T_ASSERT(text_lang_accept("en;q=0") == -1 && text_lang_accept("*") == -1 && text_lang_accept(NULL) == -1);
    T_ASSERT(text_lang_accept(",,, ;;q=,en;q=x,") >= -1); /* whatever it says, it ends */
    T_ASSERT(text_lang_ok(-1) == TEXT_ENGLISH && text_lang_ok(TEXT_LANGS) == TEXT_ENGLISH);
    for (i = 0; i < TEXT_LANGS; i++) { /* every language there is, and before English when somebody wants it more */
        char want[64];
        T_EQ_INT(text_lang_find(text_langs[i].tag), i);
        snprintf(want, sizeof want, "en;q=0.4, %.40s;q=0.9", text_langs[i].tag);
        T_EQ_INT(text_lang_accept(want), i);
    }
}
