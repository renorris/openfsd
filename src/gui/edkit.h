/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the two editors of the sweatbox window (ui_sbxapt.c, ui_sbxair.c) are
 * made of, on top of widgets.h: text fields that change the document when they
 * are left, menus, suggestions, hints, panels of rows, scroll bars, a list of
 * problems. One edk for each tab; everything is drawn between edk_begin and
 * edk_end.
 *
 * A field (edk_field) shows a value of the document. What is typed goes to the
 * tab's `apply` at Enter, Tab, a click elsewhere or a shortcut, always before
 * anything else in that frame happens, so no button and no shortcut ever works
 * on a document without the text just typed. What `apply` refuses is not lost:
 * the field keeps the text, red, with the reason beside it, until it is put
 * right or given up with Esc. Fields are of something (`about`: a row, a
 * surface), so text goes where it was typed for, whatever is chosen by then.
 *
 * Menus, suggestions and hints are above everything; what is under them gets no
 * input. No platform code; tests drive it with the window (tests/gui/sbxui.c).
 *
 * `apply` with commit is only called from edk_begin, edk_end, edk_flush and
 * edk_leave, never from a field that is being drawn: what the tab holds of the
 * document while it draws (a value, a row) stays valid.
 */
#ifndef OPENFSD_GUI_EDKIT_H
#define OPENFSD_GUI_EDKIT_H

#include "gui/sbxwin.h"
#include "sweatbox/apt.h"

#define EDK_TEXT 8192u     /* of a field */
#define EDK_WHY 400u       /* a reason, in any language */
#define EDK_TIP 480u       /* a hint: also a reason why a button is off */
#define EDK_KEPT 12        /* refused texts that are remembered */
#define EDK_FIELDS 128

/* commit 0: could it be that? 1: make it so. 0, or -1 and why not. EDK_WAITS and
 * why: it is right, but something else is missing; the field keeps it until then.
 * EDK_GONE and why: the row or surface the field was of is gone; its text is forgotten. */
#define EDK_WAITS 1
#define EDK_GONE (-2)

typedef int (*edk_apply)(void *ud, int id, unsigned long about, const char *text, int commit, char *why, size_t cap);

/* An entry of a menu or of suggestions. */
enum { EDK_OFF = 1,  /* cannot be chosen; the note says why */
       EDK_MARK = 2, /* what it is now */
       EDK_LINE = 4, /* a line above it */
       EDK_RISK = 8, /* red */
       EDK_MORE = 16 /* a suggestion that more text follows: the field stays open */ };
typedef struct {
    const char *text;
    const char *note; /* at the right: a key, a few words. NULL */
    int id;           /* > 0 */
    int flags;
} edk_item;

/* How a field was left (edk_left). */
enum { EDK_ENTER = 1, EDK_TAB, EDK_BACKTAB, EDK_UP, EDK_DOWN, EDK_ESC, EDK_AWAY };

typedef struct {
    int id;
    unsigned long about;
    char *text;
    int waits;            /* EDK_WAITS: not wrong */
    struct nk_rect at;    /* where the field was */
    char why[EDK_WHY];
} edk_kept;

typedef struct {
    char *text, *note;
    int id, flags;
} edk_entry;

typedef struct {
    sbw_frame f; /* the frame's; chord is 0 once it is used */
    struct nk_context *ctx;
    struct nk_command_buffer *cv;
    gw_mute mute;
    edk_apply apply;
    void *ud;
    unsigned long about; /* what the fields drawn next are about: set it before them */
    /* the field with the keyboard */
    int ed, ed_flags;
    unsigned long ed_about;
    char *text, *was, *tried; /* EDK_TEXT each */
    char *shown;
    char *wrapped, *as_is;    /* a field with several lines: with breaks, and without them */
    char why[EDK_WHY];
    int bad, drawn;
    double typed_at;          /* while it is being typed nothing is said against it, only after a moment */
    int sure;                 /* ... or at once when it was to be taken */
    struct nk_rect ed_rect;
    int left, left_id;
    edk_kept kept[EDK_KEPT];
    int nkept;
    edk_kept late[4];        /* fields left while the tab draws: taken in edk_end */
    int nlate;
    int order[EDK_FIELDS], norder, before[EDK_FIELDS], nbefore; /* for Tab */
    int to, to_for;          /* the field that gets the keyboard next, and for how many frames it was not drawn */
    int again;               /* something is right only in the next frame */
    /* a reason beside something */
    char bubble[EDK_WHY];
    struct nk_rect bubble_at;
    double bubble_until;
    int bubble_now, bubble_soft; /* soft: nothing is wrong */
    /* suggestions for it */
    edk_entry *sg;
    size_t nsg, capsg;
    int sg_on, sg_sel, sg_top, sg_offered;
    struct nk_rect sg_rect;
    /* the menu */
    edk_entry *mn;
    size_t nmn, capmn;
    int mn_owner, mn_sel, mn_fresh, mn_down, mn_chord;
    float mn_top;
    struct nk_rect mn_at, mn_rect;
    float mn_wide;
    char mn_find[40];
    int picked_owner, picked;
    /* what cannot be done now: why, said once after a click; and how many buttons of this frame do not say why */
    char grey[EDK_WHY];
    int unsaid;
    /* a hint */
    char tip[EDK_TIP];
    struct nk_rect tip_rect;
    double tip_since;
    int tip_seen;
    float tip_x, tip_y;
    /* something held with the mouse: a splitter, a scroll bar */
    int hold;
    float hold_from, hold_was;
    /* the panel being drawn */
    float px, py, pw, p0;
    float *p_height;
} edk;

int edk_init(edk *k, edk_apply apply, void *ud); /* 0, -1 no memory */
void edk_free(edk *k);
void edk_begin(edk *k, const sbw_frame *f);
void edk_end(edk *k);
double edk_next(const edk *k, double now); /* when it has to be drawn again, < 0 never */

/* ---- fields --------------------------------------------------------------------------- */

enum { EDK_CELL = 1,    /* of a table: Tab and the arrows leave it, and the tab goes on (edk_left) */
       EDK_MULTI = 2,   /* several lines: Enter is one more */
       EDK_MONO = 4,
       EDK_FLAT = 8     /* without a border while it is not used */ };
/* id: 1..250. 1 while it has the keyboard. */
int edk_field(edk *k, int id, struct nk_rect r, const char *value, const char *hint, int flags);
/* Give a field the keyboard: with the text it shows, all of it selected, or
 * with `start` instead of it (a character typed on a cell). */
void edk_edit(edk *k, int id, unsigned long about, const char *value, const char *start);
/* The same for a field that is drawn anyway, with all of its text selected. */
void edk_focus(edk *k, int id);
/* What is typed in it now, NULL while it does not have the keyboard. */
const char *edk_typing(const edk *k, int id);
/* Take what is typed into the document now. 0, or -1: refused. */
int edk_flush(edk *k);
/* The tab is not in front any more: what is typed is taken, menus close. */
void edk_leave(edk *k);
void edk_drop(edk *k);  /* forget the field and refused texts: another document */
/* What is typed and not in the document: the field in use, refused texts. fn
 * gets each of the ids that `ours` is 1 for (NULL: all). How many. */
typedef void (*edk_each)(void *ud, int id, unsigned long about, const char *text, const char *refused); /* why, or "" */
int edk_pending(edk *k, int (*ours)(int id), edk_each fn, void *ud);
/* Such a text again, after a crash: into the document, or into its field if it is refused. */
void edk_retype(edk *k, int id, unsigned long about, const char *text, const char *refused);
void edk_forget(edk *k, int id, unsigned long about); /* a refused text that is not needed any more */
/* How the last field was left in this frame: EDK_*, once. 0: none was. */
int edk_left(edk *k, int *id);
const edk_kept *edk_refused(const edk *k, int id, unsigned long about);
/* Suggestions for the field drawn next, if it has the keyboard. */
void edk_offer(edk *k, const edk_item *it, size_t n);

/* ---- menus ---------------------------------------------------------------------------- */

/* Open one under (or above) anchor. owner: who asked, > 0. More than 14 entries
 * can be narrowed by typing. */
void edk_menu(edk *k, int owner, struct nk_rect anchor, const edk_item *it, size_t n, float wide);
int edk_menu_of(const edk *k, int owner);
/* The id chosen in the owner's menu, once; 0: nothing. */
int edk_picked(edk *k, int owner);

/* ---- what is clicked -------------------------------------------------------------------- */

enum { EDK_PLAIN = 0, EDK_PRIMARY, EDK_QUIET /* text only */, EDK_DANGER, EDK_ON /* a choice that is made */ };
/* tip: what it does, and its key; for one that is off, why. */
enum { EDK_UP_ARROW = 0, EDK_DOWN_ARROW, EDK_CROSS };
int edk_icon_button(edk *k, struct nk_rect r, int icon, int enabled, const char *tip);
/* A button that is off says why: in its tip, and after a click here, once ("": nothing). */
const char *edk_grey(edk *k, char out[EDK_WHY]);
int edk_button(edk *k, struct nk_rect r, const char *label, int look, int enabled, const char *tip);

/* How wide a button is for its word to fit, whole points: at least `least`. drop: with the arrow of a menu. */
float edk_fit(const edk *k, const char *label, int drop, float least);
/* A button that opens a menu: 1 when clicked, call edk_menu then. */
int edk_drop_button(edk *k, struct nk_rect r, const char *label, int look, int enabled, const char *tip);
int edk_check(edk *k, struct nk_rect r, const char *label, int on, const char *tip); /* 1: clicked */
int edk_choices(edk *k, struct nk_rect r, const char *const *names, int n, int now); /* the one clicked, -1 */
/* Tabs above a panel, as wide as their names; dots: a mark on one (a == 0: none), or NULL. The one clicked, -1. */
int edk_tabs(edk *k, struct nk_rect r, const char *const *names, const struct nk_color *dots, int n, int now);
void edk_tip(edk *k, struct nk_rect r, const char *text);
#define EDK_TIP_S 0.5 /* the mouse rests that long before a hint comes */
/* The card of a hint: under r, or above it where there is no room (above 1: above it when it can be; EDK_LEFT: left of it), and all of
 * it in area. */
#define EDK_LEFT 2
void edk_card(struct nk_command_buffer *cv, const struct nk_user_font *f, struct nk_rect area, struct nk_rect r, const char *z,
              struct nk_color edge, int above);
/* A reason beside something, for a few seconds. */
void edk_say_at(edk *k, struct nk_rect r, const char *why);
int edk_over(const edk *k, struct nk_rect r);     /* the mouse is on it, and nothing is above it */
int edk_pressed(const edk *k, struct nk_rect r);  /* the left button went down on it */
int edk_key(edk *k, enum nk_keys key);            /* pressed in this frame; it is used up */

/* pos: how much is scrolled away, of total, with seen in view. */
void edk_scroll(edk *k, int owner, struct nk_rect bar, int across, float total, float seen, float *pos);
/* A line between two parts that can be dragged: *pos within lo..hi. 1: it moves; -1: let go. */
int edk_split(edk *k, int owner, struct nk_rect r, int across, float *pos, float lo, float hi);

/* ---- rows of a panel ---------------------------------------------------------------------- */

/* A part of the tab with rows from the top, scrolled when they do not fit.
 * *height: what it needed, kept by the tab. 1, then edk_panel_end. */
int edk_panel(edk *k, const char *name, struct nk_rect r, float *height);
void edk_panel_end(edk *k);
struct nk_rect edk_line(edk *k, float h);                /* the next row, whole */
struct nk_rect edk_row(edk *k, const char *label);       /* a label, and the place for its control */
struct nk_rect edk_part(struct nk_rect r, int i, int n); /* one of n beside each other, as wide as the others, EDK_GAP between */
struct nk_rect edk_rest(struct nk_rect r, int i, int n); /* that one and all behind it */
#define EDK_GAP 6.0f
void edk_unit(edk *k, struct nk_rect r, const char *z); /* what a number is in, at the end of its field r */
void edk_space(edk *k, float h);
void edk_head(edk *k, const char *z);
void edk_words(edk *k, const char *z, struct nk_color c, int lines); /* a paragraph in exactly so many lines, 0: what it needs */
void edk_label(edk *k, struct nk_rect r, const char *z, const struct nk_user_font *f, struct nk_color c, int right);

/* The same for words that can be longer in another language: smaller where they do not fit, and whole beside the mouse where they
 * do not fit even so. */
void edk_label_fit(edk *k, struct nk_rect r, const char *z, const struct nk_user_font *f, struct nk_color c);
/* Text over several lines: its height. most: lines at most (0 any); the last ends in an ellipsis. */
float edk_wrap(struct nk_command_buffer *cv, const struct nk_user_font *f, const char *z, float x, float y, float w,
               int most, struct nk_color c, int draw);

/* ---- problems ------------------------------------------------------------------------------ */

typedef struct {
    /* What a click on its button would do: 0 there is none, 1 that is all, 2 it leads to where the user does it. */
    int (*fix)(void *ud, const sbx_issue *i, char *label, size_t cap);
    void *ud;
    const char *none;        /* "Nothing is wrong." */
    float scroll;
    unsigned char open[128]; /* by SBX_I_*: the single ones of that kind are shown */
} edk_problems;
enum { EDK_SHOW = 1, EDK_FIX, EDK_FIX_KIND, EDK_FIX_ALL };
/* 1.. and which one, when something was clicked (EDK_FIX_KIND: all of that
 * one's code). Three or more of a kind are one row that opens to them.
 * can_all: how many a click on "Fix all" would do. */
int edk_issues(edk *k, int owner, struct nk_rect r, edk_problems *p, const sbx_issues *l, int can_all, size_t *which);

#endif
