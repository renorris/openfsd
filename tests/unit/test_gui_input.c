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

void suite_gui_input(void)
{
    test_frames();
    test_repeat();
    test_full();
}
