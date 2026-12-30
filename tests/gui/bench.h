/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window without a display: the real screens (gui/sbxwin.h), the
 * real fonts and widgets, input as the window's queue delivers it, and frames
 * drawn by the processor when a picture is wanted. The server is played by
 * desk.c. tests/gui/sbxui.c has the tests.
 *
 * One bench at a time: it is static.
 */
#ifndef OPENFSD_TESTS_GUI_BENCH_H
#define OPENFSD_TESTS_GUI_BENCH_H

#include "core/text.h"
#include "gui/sbxwin.h"

/* ---- checks ---- */
extern int bn_checks, bn_fails;
void bn_check(int ok, const char *file, int line, const char *what);
#define CHECK(x) bn_check((x) != 0, __FILE__, __LINE__, #x)

/* ---- the window ---- */
extern sbw *bn_w;                 /* the window */
extern struct nk_context bn_ctx;
extern double bn_now;             /* its clock, seconds */
extern gm_model *bn_model;        /* what its session knows of the network */

/* A new window of w x h units at a scale, offline; conf: its settings file or "". */
void bn_open(int w, int h, float scale, const char *conf);
void bn_close(void);
sbw *bn_second(const char *conf); /* another window beside it, never drawn; sbw_free ends it */
void bn_resize(int w, int h);
void bn_net(int net, const char *reason); /* SBW_*; online: the desk answers */
/* Draw frames of 1/60 s: with n == 0, until all input is used up and two more. */
void bn_frames(int n);
void bn_wait(double seconds);     /* frames for that long */
void bn_frame_s(double s);        /* the time between frames, 1/60 at first: a slow machine */
/* One frame of nothing but this canvas, over all of the window. */
struct sbc;
void bn_canvas(struct sbc *c);
void bn_canvas_with(struct sbc *c, void (*draw)(struct sbc *c)); /* and what this puts on it */
/* How wide a white line is that crosses this column between y0 and y1, of the last frame, nothing else being there. */
double bn_ink(float x, float y0, float y1);
/* A picture of the last frame. 0 or -1. */
int bn_shot(const char *path);

/* ---- a person ---- */
void bn_move(float x, float y);
void bn_press(int button, int down);  /* 0 left, 1 right (NK_BUTTON_*) */
void bn_click(float x, float y);      /* move, press, let go; then bn_frames(0) */
void bn_drag(float x0, float y0, float x1, float y1);
void bn_wheel(float by);
void bn_type(const char *z);          /* characters; then bn_frames(0) */
void bn_key(int nk_key);              /* NK_KEY_* */
void bn_chord(int code, int mods);    /* GK_* */
/* The clipboard: what other programs, or the window, put there. */
void bn_clip_put(const char *z);
const char *bn_clip(void);
/* From here (1) on nothing is drawn between what the person does, until 0: a
 * slow machine and quick fingers. */
void bn_rush(int on);
void bn_hold(int nk_key, int down);   /* NK_KEY_SHIFT or NK_KEY_CTRL, until it is let go */

/* ---- what is on the screen: the text of the last frame ---- */
typedef struct {
    struct nk_rect r;   /* where */
    struct nk_rect clip;
    char text[256];
    struct nk_color col;
} bn_text;
/* The nth text that is exactly z (exact 0: has z in it) and in view. 1 or 0. */
int bn_find(const char *z, int exact, int nth, bn_text *out);
int bn_sees(const char *z);           /* has it somewhere, on a part or on the map; also over several lines */
/* Has a text of the program, all of it, also in several lines: T(key), or what text_snprintf made of it.
 * A placeholder in it stands for anything, so "%s" can be given for a value that does not matter. */
int bn_says(const char *text);
int bn_count(const char *z);          /* how many texts are exactly z */
int bn_click_on(const char *z);       /* the last text that is exactly z: 1, or 0 and a failed check */
void bn_control(void);                /* from an editor back to Control, with the button at the left of the bar */
/* The words of the screens are in locale/: a test looks for T(key). With values, bn_fill(T(key), ...): eight at a
 * time. bn_ask: as it is on a button that asks for more, with an ellipsis. */
const char *bn_fill(const char *text, ...) TEXT_PRINTF(1, 2);
const char *bn_ask(const char *text);
int bn_like(const char *z, const char *pattern); /* z is as the pattern says: a '*' in it is anything */
int bn_sees_like(const char *pattern);           /* a text is so, all of it */
/* Text cut off at the side of what it is in, of the last frame: how many (they are printed). */
int bn_cut_text(void);
/* Texts written over each other, on the screens or on the map: how many (they are printed). */
int bn_crossed(void);
/* Text shortened to fit, with an ellipsis: how many (printed). With a test's own short names there should be none. */
int bn_dots(void);
/* Buttons and fields in this part of the window that are not in line, of the last frame: how many rows of them (printed). All in a
 * row are equally high and stand in equal columns, a gap between them, and the row goes from `edge` within one side of the part to
 * `edge` within the other; where it has a hole there is a text in it, their label, or an empty field. A small square at the end of a row has its own
 * width, and so has a button behind a field, or behind the row of a list: but all of these in the part are as wide as each other. Where
 * words stand in the place of that button, others end in front of them. Rows with the same boxes below each other are a table. */
int bn_ragged(struct nk_rect part, float edge);
struct nk_rect bn_window(void);       /* all of it */
/* The buttons and fields whose middle is in this part, from left to right: how many. */
int bn_boxes(struct nk_rect part, struct nk_rect *out, int most);
/* A sum over everything the last frame would draw: the same picture, the same number. */
uint64_t bn_hash(void);
size_t bn_vertices(void);
/* The made-up airports of our tests stand in HOME where X-Plane has its own; 0: they are gone again. Before bn_open. HOME has to be a
 * folder of the test (sbxui.c), never a person's own: X-Plane may be there. */
void bn_xplane(int there);

#endif
