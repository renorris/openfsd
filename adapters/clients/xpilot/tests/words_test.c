/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The marks in the screen edits (native/edits.c): each one becomes its text of locale/, or a name, and none is left. */
#include "../native/rcc.c"

static int fails;
#define OK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int has(const buf *b, const char *s) { return b->p != NULL && find(b->p, b->len, s) != NULL; }

int main(void)
{
    static const ui_names who = {"Caf\xc3\xa9 \"Net\"", "Pat", "1000016"};
    buf all;
    size_t i;
    buf_init(&all, 1 << 20);
    for (i = 0; i < UI_NEDITS; i++)
        put_text(&all, UI_EDITS[i].text, &who);
    OK(!all.err);
    OK(!has(&all, "@"));
    OK(has(&all, "\"xPilot - Caf\\u00e9 \\\"Net\\\"\"") && has(&all, "\"Pat\"") && has(&all, "\"1000016\""));
    for (i = 0; i < UI_NWORDS; i++) {
        buf one;
        size_t k, used = 0;
        for (k = 0; k < UI_NEDITS; k++)
            used += strstr(UI_EDITS[k].text, UI_WORDS[i].mark) != NULL;
        buf_init(&one, 1 << 16);
        put_literal(&one, text_get(text_lang_now, UI_WORDS[i].text), 4096);
        buf_putc(&one, '\0');
        OK(used == 1 && !one.err && has(&all, one.p));
        buf_free(&one);
    }
    buf_free(&all);
    printf("%u edits, %u words, %d failed\n", (unsigned)UI_NEDITS, (unsigned)UI_NWORDS, fails);
    return fails != 0;
}
