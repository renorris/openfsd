/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's look, shared by the launcher (ui_launcher.c) and the map
 * window (ui_map.c): the palette, Nuklear's theme, and the few widgets
 * Nuklear lacks (buttons in three weights, fields with a hint, a password
 * field, section headings, tabs, cards, status dots). No platform or GL
 * code.
 */
#ifndef OPENFSD_GUI_WIDGETS_H
#define OPENFSD_GUI_WIDGETS_H

#include <stddef.h>

#include "gui/input.h"
#include "gui/nk.h"

/* The fonts the screens use, from the window (backend.h's gb_font). */
typedef struct {
    const struct nk_user_font *ui;    /* Inter 14 */
    const struct nk_user_font *bold;  /* Inter SemiBold 14 */
    const struct nk_user_font *title; /* Inter SemiBold 20 */
    const struct nk_user_font *small; /* Inter 12 */
    const struct nk_user_font *mono;  /* JetBrains Mono 12 */
} gui_fonts;

/* ---- palette -------------------------------------------------------------------------- */

extern const struct nk_color GW_BG;       /* window background */
extern const struct nk_color GW_PANEL;    /* side bars, top bar */
extern const struct nk_color GW_CARD;     /* cards and overlays */
extern const struct nk_color GW_FIELD;    /* text fields */
extern const struct nk_color GW_LINE;     /* borders, separators */
extern const struct nk_color GW_HOVER;    /* rows and flat buttons under the mouse */
extern const struct nk_color GW_TEXT;
extern const struct nk_color GW_DIM;      /* secondary text */
extern const struct nk_color GW_FAINT;    /* hints, disabled */
extern const struct nk_color GW_ACCENT;   /* primary actions, the selection in lists */
extern const struct nk_color GW_ACCENT_DIM;
extern const struct nk_color GW_OK;
extern const struct nk_color GW_WARN;
extern const struct nk_color GW_ERR;

#define GW_ROW 30.0f   /* a row of fields and buttons */
#define GW_EDGE 12.0f  /* what is in a part of the sweatbox window begins and ends so far from its edges; a scroll bar is in that room */
#define GW_LINE_H 18.0f /* a line of text */
#define GW_PAD 16.0f   /* inside a card */

/* The theme: colours, spacing, rounding. */
void gw_style(struct nk_context *ctx);

/* ---- text ----------------------------------------------------------------------------- */

float gw_text_w(const struct nk_user_font *f, const char *z);
void gw_copy(char *dst, size_t cap, const char *src);
int gw_in_rect(struct nk_rect r, float x, float y);
void gw_upper(char *z);
/* Edit filters: callsigns (letters, digits, _ and -) and frequencies. */
nk_bool gw_filter_label(const struct nk_text_edit *box, nk_rune r);
nk_bool gw_filter_freq(const struct nk_text_edit *box, nk_rune r);
/* Text cut to fit w with an ellipsis, into out. */
void gw_fit(const struct nk_user_font *f, const char *z, float w, char *out, size_t cap);

/* Text on the canvas at (x, y) (its top left), in font f. */
void gw_text(struct nk_command_buffer *cv, float x, float y, const char *z, const struct nk_user_font *f,
             struct nk_color c);
/* Text over as many lines as it needs in width w, cut between words: the height
 * it takes. draw 0: only that. */
float gw_lines(struct nk_command_buffer *cv, const struct nk_user_font *f, const char *z, float x, float y, float w,
               struct nk_color c, int draw);
/* A label in a layout slot, in font f. */
void gw_label(struct nk_context *ctx, const char *z, const struct nk_user_font *f, struct nk_color c,
              nk_flags align);
/* Wrapped text across the row, as many lines as it needs. */
void gw_wrapped(struct nk_context *ctx, const char *z, const struct nk_user_font *f, struct nk_color c);
/* Leave n slots of the row empty. (Nuklear's nk_spacing starts a new row
 * when it fills the last slot.) */
void gw_skip(struct nk_context *ctx, int n);
/* A row of height h with nothing in it. */
void gw_space(struct nk_context *ctx, float h);
/* A small upper-case heading over a section ("NETWORKS"). */
void gw_heading(struct nk_context *ctx, const char *z, const struct nk_user_font *small);

/* ---- widgets -------------------------------------------------------------------------- */

/* Buttons: primary (filled with the accent), the default (outlined) and
 * flat (text only, for toolbars and rows). Disabled ones are faint and
 * never return 1. */
int gw_button_primary(struct nk_context *ctx, const char *label, int enabled);
int gw_button(struct nk_context *ctx, const char *label, int enabled);
int gw_button_flat(struct nk_context *ctx, const char *label, struct nk_color c);
int gw_shut(struct nk_context *ctx, float right, float y, struct nk_color c); /* the "x" that shuts or empties something: it ends at `right`, y: of its 26 x 26 */
int gw_button_danger(struct nk_context *ctx, const char *label);

/* A text field with a hint shown while it is empty and not focused. */
nk_flags gw_edit(struct nk_context *ctx, char *text, int cap, nk_plugin_filter filter, const char *hint,
                 nk_flags flags);
/* The field drawn next gets the keyboard, the cursor at the end of its text,
 * or, with select > 0, after its first `select` bytes, which are selected. */
void gw_edit_focus(struct nk_context *ctx, const char *text, size_t select);
/* For a field of several lines: a blank becomes a break where a line is longer than `most`, so that every character keeps its place.
 * And what is over in the first so many rows of that is cut there and ends in dots: 1. */
void gw_wrap(const struct nk_user_font *f, char *z, float most);
int gw_wrap_cut(const struct nk_user_font *f, char *z, size_t cap, float most, int rows);
/* A password field (stars), hint as for gw_edit. */
nk_flags gw_password(struct nk_context *ctx, char *pw, size_t cap, const char *hint);

/* One choice of several, side by side (segmented control): 1 when *sel changed. */
int gw_segmented(struct nk_context *ctx, const char *const *names, int n, int *sel);

/* A slider for whole numbers from 0 to max: 1 when *v changed. */
int gw_slider(struct nk_context *ctx, int *v, int max, int step);
/* A list to choose from, folded into one row: 1 when *sel changed. name(ud, i)
 * is choice i; too long ones are cut. */
int gw_choice(struct nk_context *ctx, const char *(*name)(const void *ud, int i), const void *ud, int n, int *sel);
/* A level from 0 to 1, as a bar in a layout slot. */
void gw_meter(struct nk_context *ctx, float level, struct nk_color c);

/* A tab in a tab strip, with an unread count (0: none): 1 when clicked. */
int gw_tab(struct nk_context *ctx, const char *label, int active, unsigned badge, const struct nk_user_font *small);
/* A row of a list, the whole width: 1 when clicked. *r gets its bounds for
 * the caller to draw the columns. */
int gw_row(struct nk_context *ctx, float h, int selected, struct nk_rect *r);

/* A filled circle: status dots. */
void gw_dot(struct nk_command_buffer *cv, float cx, float cy, float r, struct nk_color c);
/* Something is waited for: a ring with a gap that goes round. now: in seconds. Whoever draws it draws again after GW_SPIN_S. */
#define GW_SPIN_S (1.0 / 30.0)
void gw_spinner(struct nk_command_buffer *cv, float cx, float cy, float r, double now, struct nk_color c);
/* How much of something is done, 0 to 100, as a thin bar. */
void gw_part(struct nk_command_buffer *cv, struct nk_rect r, int percent, struct nk_color c);
/* A rounded pill with text, at (x, y): its width. */
float gw_pill(struct nk_command_buffer *cv, float x, float y, const char *z, const struct nk_user_font *f,
              struct nk_color bg, struct nk_color fg);

/* A part of the window at r (in the window), for content laid out in rows: a
 * group with its own scrolling, `pad` inside. Between nk_layout_space_begin and
 * _end. 1: shown, then call gw_part_end. */
int gw_part_begin(struct nk_context *ctx, const char *id, struct nk_rect r, struct nk_color bg, float pad, int scroll);
void gw_part_end(struct nk_context *ctx);
/* The widget drawn next is at r (in the window), also there. */
void gw_at(struct nk_context *ctx, struct nk_rect r);

/* What is drawn between these sees no input (all: neither mouse nor keys;
 * else no mouse): something is above it. */
typedef struct {
    struct nk_input in;
    int used;
} gw_mute;
void gw_mute_begin(struct nk_context *ctx, gw_mute *m, int all);
void gw_mute_end(struct nk_context *ctx, gw_mute *m);

/* Window backgrounds: push before nk_begin, pop after nk_end. */
void gw_push_bg(struct nk_context *ctx, struct nk_color c);
void gw_pop_bg(struct nk_context *ctx);

/* A card: a group with a background and rounded corners, its content
 * padded. Begin returns 1 when it is shown; then call gw_card_end. h is
 * its height. */
int gw_card_begin(struct nk_context *ctx, const char *id, float h);
void gw_card_end(struct nk_context *ctx);

/* Give this frame the events it can take. */
void gw_input(struct nk_context *ctx, gin *g);

#endif
