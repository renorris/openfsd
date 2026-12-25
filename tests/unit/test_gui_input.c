/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Input between two frames (src/gui/input.c): what may share a frame, what
 * waits, and a queue that is full. tests/gui/input.c has the widgets' side. */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/input.h"

static gin g;

static void put(gin_kind kind, int code, int down)
{
    gin_event e;
    memset(&e, 0, sizeof e);
    e.kind = kind;
    e.code = code;
    e.down = down;
    e.x = code;
    gin_put(&g, &e);
}

/* The events this frame takes. */
static int take(gin_event *last)
{
    gin_event e;
    int n = 0;
    memset(&e, 0, sizeof e);
    while (gin_next(&g, &e))
        n++;
    if (last != NULL)
        *last = e;
    return n;
}

static void test_frames(void)
{
    gin_event e;
    int i;
    T_CASE("gui_input frames");
    memset(&g, 0, sizeof g);
    T_EQ_INT(take(NULL), 0);
    put(GIN_MOVE, 5, 0);
    put(GIN_BUTTON, 0, 1);
    put(GIN_BUTTON, 0, 0);
    put(GIN_MOVE, 9, 0);
    T_EQ_INT(take(&e), 2); /* the press; its release waits */
    T_EQ_INT(e.kind, GIN_BUTTON);
    T_EQ_INT(e.down, 1);
    T_EQ_INT(take(NULL), 0);
    gin_frame(&g);
    T_EQ_INT(take(&e), 2);
    T_EQ_INT(e.x, 9);
    gin_frame(&g);
    /* text runs together, up to a frame's worth in bytes */
    for (i = 0; i < 20; i++)
        put(GIN_TEXT, 'a', 0);
    T_EQ_INT(take(NULL), GIN_TEXT_BYTES);
    gin_frame(&g);
    T_EQ_INT(take(NULL), 20 - GIN_TEXT_BYTES);
    gin_frame(&g);
    for (i = 0; i < 6; i++)
        put(GIN_TEXT, 0x1F6E9, 0); /* four bytes each */
    T_EQ_INT(take(NULL), 3);
    gin_frame(&g);
    T_EQ_INT(take(NULL), 3);
    gin_frame(&g);
    /* Shift stays down for the key it belongs to */
    put(GIN_MOD, 1, 1);
    put(GIN_KEY, 5, 1);
    put(GIN_MOD, 1, 0);
    T_EQ_INT(take(&e), 2);
    T_EQ_INT(e.kind, GIN_KEY);
    gin_frame(&g);
    T_EQ_INT(take(&e), 1);
    T_EQ_INT(e.kind, GIN_MOD);
}

static void test_repeat(void)
{
    int i;
    T_CASE("gui_input a held key stops when it goes up");
    memset(&g, 0, sizeof g);
    put(GIN_KEY, 6, 1);
    T_EQ_INT(take(NULL), 1);
    for (i = 0; i < 50; i++)
        put(GIN_REPEAT, 6, 1); /* all within one long frame */
    T_EQ_INT((int)g.n, 0);
    gin_frame(&g);
    put(GIN_REPEAT, 6, 1);
    T_EQ_INT(take(NULL), 1);
}

static void test_full(void)
{
    gin_event e;
    int i, ups = 0;
    T_CASE("gui_input full");
    memset(&g, 0, sizeof g);
    put(GIN_BUTTON, 0, 1);
    T_EQ_INT(take(NULL), 1);
    for (i = 0; i < 1000; i++)
        put(GIN_TEXT, 'a', 0);
    T_ASSERT(g.n < GIN_MAX);
    put(GIN_BUTTON, 0, 0); /* there is still room for the release */
    for (i = 0; i < 1000 && g.n > 0; i++) {
        gin_frame(&g);
        while (gin_next(&g, &e))
            ups += e.kind == GIN_BUTTON && !e.down;
    }
    T_EQ_INT(ups, 1);
    T_EQ_INT((int)g.n, 0);
    for (i = 0; i < 1000; i++)
        put(GIN_MOVE, i, 0); /* moves take one place */
    T_EQ_INT((int)g.n, 1);
    T_EQ_INT(take(&e), 1);
    T_EQ_INT(e.x, 999);
}

/* The keys Q W E ... of a layout, in the order of a US keyboard's three rows. */
static void layout(const char *keys[26], const char *const row[26])
{
    static const char us[] = "QWERTYUIOPASDFGHJKLZXCVBNM";
    int i;
    for (i = 0; i < 26; i++)
        keys[us[i] - 'A'] = row[i];
}

static void test_layouts(void)
{
    static const char *const azerty[26] = {"a", "z", "e", "r", "t", "y", "u", "i", "o", "p", "q", "s", "d",
                                           "f", "g", "h", "j", "k", "l", "w", "x", "c", "v", "b", "n", ","};
    static const char *const dvorak[26] = {"'", ",", ".", "p", "y", "f", "g", "c", "r", "l", "a", "o", "e",
                                           "u", "i", "d", "h", "t", "n", ";", "q", "j", "k", "x", "b", "m"};
    static const char *const turkish_f[26] = {"f", "g", "ğ", "ı", "o", "d", "r", "n", "h", "p", "u", "i", "e",
                                              "a", "ü", "t", "k", "m", "l", "j", "ö", "v", "c", "ç", "z", "s"};
    static const char *const russian[26] = {"й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", "ф", "ы", "в",
                                            "а", "п", "р", "о", "л", "д", "я", "ч", "с", "м", "и", "т", "ь"};
    static const char *const greek[26] = {";", "ς", "ε", "ρ", "τ", "υ", "θ", "ι", "ο", "π", "α", "σ", "δ",
                                          "φ", "γ", "η", "ξ", "κ", "λ", "ζ", "χ", "ψ", "ω", "β", "ν", "μ"};
    static const char *const hebrew[26] = {"/", "'", "ק", "ר", "א", "ט", "ו", "ן", "ם", "פ", "ש", "ד", "ג",
                                           "כ", "ע", "י", "ח", "ל", "ך", "ז", "ס", "ב", "ה", "נ", "מ", "צ"};
    static const char *const arabic[26] = {"ض", "ص", "ث", "ق", "ف", "غ", "ع", "ه", "خ", "ح", "ش", "س", "ي",
                                           "ب", "ل", "ا", "ت", "ن", "م", "ئ", "ء", "ؤ", "ر", "لا", "ى", "ة"};
    static const char *const *const others[4] = {russian, greek, hebrew, arabic};
    const char *k[26], *none[26];
    int i, j;
    T_CASE("gui_input layouts");
    layout(k, azerty);
    T_ASSERT(gin_latin(k));
    T_EQ_INT(gin_key_char('Q', k['Q' - 'A'], 1), 'A');
    T_EQ_INT(gin_key_char('W', k['W' - 'A'], 1), 'Z');
    T_EQ_INT(gin_key_char('Z', k['Z' - 'A'], 1), 'W');
    T_EQ_INT(gin_key_char(';', "m", 1), 'M');
    layout(k, dvorak);
    T_ASSERT(gin_latin(k));
    T_EQ_INT(gin_key_char('S', k['S' - 'A'], 1), 'O');
    T_EQ_INT(gin_key_char(';', "s", 1), 'S');
    T_EQ_INT(gin_key_char('Q', k['Q' - 'A'], 1), '\'');
    layout(k, turkish_f); /* a Latin letter we have no use for is not the one of a US keyboard */
    T_ASSERT(gin_latin(k));
    T_EQ_INT(gin_key_char('X', k['X' - 'A'], 1), 0);
    T_EQ_INT(gin_key_char('E', k['E' - 'A'], 1), 0);
    for (i = 0; i < 4; i++) {
        layout(k, others[i]);
        T_ASSERT(!gin_latin(k));
        for (j = 0; j < 26; j++)
            T_EQ_INT(gin_key_char('A' + j, k[j], 0), 'A' + j);
        T_EQ_INT(gin_key_char(',', "б", 0), ',');
    }
    memset(none, 0, sizeof none); /* the system does not say */
    T_ASSERT(gin_latin(none));
    T_EQ_INT(gin_key_char('S', NULL, 1), 'S');
    T_EQ_INT(gin_key_char(';', NULL, 1), 0);
    T_EQ_INT(gin_key_char(300, NULL, 0), 0);
    T_EQ_INT(gin_key_char(334, "+", 0), '+'); /* on the number pad */
}

void suite_gui_input(void)
{
    test_layouts();
    test_frames();
    test_repeat();
    test_full();
}
