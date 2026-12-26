/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/lang.h"

#include <string.h>

#include "v2/msg.h"

typedef char tag_z[V2_LANGUAGE_MAX + 1u];

static tag_z want, said, computers;

static void put(tag_z out, const char *tag)
{
    size_t n = strlen(tag);
    if (n >= sizeof(tag_z)) /* no language's tag is as long */
        n = 0;
    memcpy(out, tag, n);
    out[n] = '\0';
}

text_lang glang_automatic(void)
{
    text_lang l = text_lang_find(said);
    return text_lang_ok(l >= 0 ? l : text_lang_find(computers));
}

static void settle(void)
{
    text_lang l = text_lang_find(want);
    text_lang_set(l >= 0 ? l : glang_automatic());
}

void glang_init(const char *computer)
{
    put(computers, computer);
    settle();
}

void glang_set(const char *chosen, const char *account)
{
    put(want, chosen);
    put(said, account);
    settle();
}

void glang_account(const char *tag)
{
    put(said, tag);
    settle();
}

const char *glang_tag(int *chosen)
{
    *chosen = want[0] != '\0';
    return *chosen ? want : computers;
}
