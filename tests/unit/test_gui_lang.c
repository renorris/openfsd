/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's language (src/gui/lang.c), and how client.conf keeps it. */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/lang.h"
#include "gui/settings.h"

#define OTHER (TEXT_LANGS - 1) /* English again in a build with one language */

static void test_order(void)
{
    const char *other = text_langs[OTHER].tag;
    int chosen = -1;
    T_CASE("gui_lang: the choice, the account's, the computer's, English");
    glang_init("");
    glang_set("", "");
    T_EQ_INT(text_lang_now, TEXT_ENGLISH);
    T_EQ_STR(glang_tag(&chosen), "");
    T_EQ_INT(chosen, 0);
    glang_init(other);
    T_EQ_INT(text_lang_now, OTHER);
    T_EQ_STR(glang_tag(&chosen), other);
    T_EQ_INT(chosen, 0);
    glang_account("en");
    T_EQ_INT(text_lang_now, TEXT_ENGLISH);
    T_EQ_STR(glang_tag(&chosen), other); /* a server is told the computer's: it knows the account's itself */
    T_EQ_INT(chosen, 0);
    glang_set(other, "en");
    T_EQ_INT(text_lang_now, OTHER);
    T_EQ_INT(glang_automatic(), TEXT_ENGLISH);
    T_EQ_STR(glang_tag(&chosen), other);
    T_EQ_INT(chosen, 1);
    glang_account("");
    T_EQ_INT(text_lang_now, OTHER);
    T_EQ_INT(glang_automatic(), OTHER);

    T_CASE("gui_lang: tags without texts here");
    glang_set("xx-Newer", "xx"); /* a server may have it */
    T_EQ_INT(text_lang_now, OTHER);
    T_EQ_STR(glang_tag(&chosen), "xx-Newer");
    T_EQ_INT(chosen, 1);
    glang_init("a-tag-that-is-longer-than-any-language-has");
    T_EQ_INT(text_lang_now, TEXT_ENGLISH);
    glang_set("", "");
    T_EQ_STR(glang_tag(&chosen), "");
}

static void test_settings(void)
{
    static gset a, b;
    char text[4096];
    static const char bad[] = "language two words\nlanguage-account a-tag-that-is-longer-than-any-language-has\n";
    T_CASE("gui_lang: client.conf");
    gset_defaults(&a);
    T_ASSERT(gset_format(&a, text, sizeof text) > 0 && strstr(text, "language") == NULL);
    memcpy(a.language, "pt-BR", sizeof "pt-BR");
    memcpy(a.account_language, "de", sizeof "de");
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    T_ASSERT(strstr(text, "\nlanguage pt-BR\n") != NULL && strstr(text, "\nlanguage-account de\n") != NULL);
    gset_defaults(&b);
    T_EQ_INT(gset_parse(&b, text, strlen(text)), 0);
    T_EQ_STR(b.language, "pt-BR");
    T_EQ_STR(b.account_language, "de");
    gset_defaults(&b);
    T_EQ_INT(gset_parse(&b, bad, sizeof bad - 1u), 0);
    T_ASSERT(b.language[0] == '\0' && b.account_language[0] == '\0');
}

void suite_gui_lang(void)
{
    const text_lang was = text_lang_now;
    test_order();
    test_settings();
    text_lang_set(was);
}
