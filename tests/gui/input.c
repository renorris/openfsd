/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Input that comes faster than frames, on the real widgets: a click and its
 * release within one frame, text with a Tab in it, more text than one frame
 * takes. `direct` gives the events to the widgets as they come, which must
 * lose them: it shows that the test sees what the queue (gui/input.h) is for.
 * No window: make clients-check runs it anywhere. */
#include <stdio.h>
#include <string.h>

#include "gui/widgets.h"

static struct nk_context ctx;
static gin in;
static int direct;
static char field[2][64];
static int to = 0, clicks, fails, checks;

static float width(nk_handle h, float height, const char *s, int n)
{
    (void)h;
    (void)height;
    (void)s;
    return 7.0f * (float)n;
}

/* As the launcher's account fields do: Tab in one goes to the other. */
static void frame(void)
{
    int i, now = to;
    to = 0;
    nk_input_end(&ctx);
    if (nk_begin(&ctx, "w", nk_rect(0, 0, 400, 300), NK_WINDOW_NO_SCROLLBAR)) {
        for (i = 0; i < 2; i++) {
            nk_flags fl;
            nk_layout_row_dynamic(&ctx, 30, 1);
            if (now == i + 1)
                nk_edit_focus(&ctx, NK_EDIT_FIELD);
            fl = nk_edit_string_zero_terminated(&ctx, NK_EDIT_FIELD, field[i], (int)sizeof field[i], nk_filter_default);
            if ((fl & NK_EDIT_ACTIVE) && nk_input_is_key_pressed(&ctx.input, NK_KEY_TAB)) {
                nk_edit_unfocus(&ctx);
                to = 2 - i;
            }
        }
        nk_layout_row_dynamic(&ctx, 30, 1);
        clicks += gw_button(&ctx, "Open map", 1);
    }
    nk_end(&ctx);
    nk_clear(&ctx);
    nk_input_begin(&ctx);
    gin_frame(&in);
    gw_input(&ctx, &in);
}

static void ev(gin_kind kind, int code, int down, int x, int y)
{
    gin_event e;
    e.kind = kind;
    e.code = code;
    e.down = down;
    e.x = x;
    e.y = y;
    gin_put(&in, &e);
    if (direct)
        gin_frame(&in); /* no limits: everything goes to the frame that is there */
    gw_input(&ctx, &in);
}

static void type(const char *s)
{
    for (; *s; s++) {
        if (*s == '\t' || *s == '\b') {
            int k = *s == '\t' ? (int)NK_KEY_TAB : (int)NK_KEY_BACKSPACE;
            ev(GIN_KEY, k, 1, 0, 0);
            ev(GIN_KEY, k, 0, 0, 0);
        } else {
            ev(GIN_TEXT, *s, 0, 0, 0);
        }
    }
}

static void click(int x, int y)
{
    ev(GIN_MOVE, 0, 0, x, y);
    ev(GIN_BUTTON, NK_BUTTON_LEFT, 1, x, y);
    ev(GIN_BUTTON, NK_BUTTON_LEFT, 0, x, y);
}

static void frames(int n)
{
    while (n-- > 0)
        frame();
}

static void begin(void)
{
    memset(field, 0, sizeof field);
    to = 0;
    ev(GIN_MOVE, 0, 0, 390, 290); /* nothing is there */
    frames(20);
    clicks = 0;
}

static void is(const char *what, int ok)
{
    checks++;
    if (ok == direct) { /* without the queue each of these goes wrong */
        printf("FAIL  %s%s: \"%s\", \"%s\", %d clicks\n", direct ? "without the queue: " : "", what, field[0], field[1], clicks);
        fails++;
    }
}

static void all(void)
{
    begin();
    click(200, 95);
    frames(6);
    is("a click within one frame", clicks == 1);

    begin();
    click(200, 95);
    ev(GIN_MOVE, 0, 0, 390, 290);
    frames(6);
    is("a click, and the pointer away at once", clicks == 1);

    begin();
    click(200, 95);
    click(200, 95);
    frames(8);
    is("two clicks within one frame", clicks == 2);

    begin();
    to = 1;
    frames(2);
    type("1000001\tcorrect horse battery staple");
    frames(12);
    is("a CID, Tab and a password within one frame",
       strcmp(field[0], "1000001") == 0 && strcmp(field[1], "correct horse battery staple") == 0);

    begin();
    to = 1;
    frames(2);
    type("EIDX\bW");
    frames(8);
    is("a slip and its correction within one frame", strcmp(field[0], "EIDW") == 0);
}

int main(void)
{
    struct nk_user_font font;
    memset(&font, 0, sizeof font);
    font.height = 14.0f;
    font.width = width;
    if (!nk_init_default(&ctx, &font))
        return 1;
    nk_input_begin(&ctx);
    all();
    direct = 1;
    all();
    nk_free(&ctx);
    printf("input: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
