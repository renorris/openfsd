/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What is said to an aircraft, in the Control tab: the panel of the one
 * selected (ui_sbxpanel.c), the menu with every instruction (ui_sbxmenu.c), and
 * what the list and the map take from them. What can be said, and the words of
 * it, is in sbxact.h.
 */
#ifndef OPENFSD_GUI_UI_SBXACT_H
#define OPENFSD_GUI_UI_SBXACT_H

#include "gui/sbxact.h"
#include "gui/sbxclear.h"
#include "gui/sbxfiled.h"
#include "gui/ui_sbxctl.h"

/* The last instruction that an aircraft took. */
typedef struct {
    uint64_t ac;             /* 0: free */
    uint32_t s;              /* when, by the session's clock */
    uint32_t say;            /* ctl_sent.say: what was said in one breath is one instruction */
    char line[200];
} ctl_told;
#define TOLD_MAX 512

/* A runway that somebody was told to land on. */
typedef struct {
    char rw[SBX_NAME_MAX + 1];
    uint32_t s;              /* when, by the session's clock */
    int small;               /* a small aircraft was: that says nothing to a jet */
} ctl_landing;
#define LANDINGS 16

/* A flight plan that is being written (ui_sbxfiled.c). */
typedef struct {
    uint64_t ac;             /* 0: none */
    sbf_plan was, now;       /* when it was begun, and as it is */
    char line[SBX_LINE_MAX + 1]; /* the command that was sent for it, */
    double sent;             /* and when; 0: it is still being written */
    double used;
    int away;                /* frames without the keyboard; below 0 until its field is there */
} ctl_filing;
#define DRAFTS 8

/* An IFR clearance that is being filled in (ui_sbxclear.c). */
typedef struct {
    uint64_t ac;             /* 0: none */
    scl_form was, now;       /* as it would be by itself, and as it is */
    int open, more, list;    /* it is shown; with the restrictions to cancel; and the list of SIDs hangs over it */
    int tried;               /* it was to be given, and something is wrong with it */
    char line[SBX_LINE_MAX + 1]; /* the command that was sent, */
    char clr[SBX_CLR_MAX + 1u];  /* what the aircraft was cleared for then, */
    double sent;             /* and when; 0: it was not */
    double used;
} ctl_clearing;

typedef struct ctl_act {
    ctl_told told[TOLD_MAX];
    uint32_t told_of, told_s; /* of this session, up to this time */
    ctl_landing landing[LANDINGS]; /* the last ones, the oldest first: going back in time takes the later ones away */
    int nlanding;
    char in_use[2][SBX_NAME_MAX + 1]; /* the runway that arrivals are for, in this frame; [1] for small aircraft */
    double in_use_at;
    /* the panel */
    int form;                /* the small form for the pattern is open */
    char form_rwy[SBX_NAME_MAX + 1];
    int form_side, form_part;
    uint64_t form_ac;
    int folded;              /* the flight plan is closed */
    ctl_filing draft[DRAFTS];
    ctl_clearing clearing[DRAFTS];
    struct nk_rect clear_over; /* where the list of SIDs hangs */
    nk_uint clear_x, clear_y;
    unsigned clear_seed;     /* another free squawk code each time */
    int clears;              /* clearances are given here: the list says who has none */
    int choosing;            /* in a low window: a list of procedures, or the flight plan being changed, has the panel nearly for itself */
    int cell;                /* SCA_*: the number that is being changed */
    int cell_new;            /* so many frames until its field has the keyboard */
    int controls;            /* what there is to press or type into in this frame, a row of choices as one, */
    int singles;             /* and each for itself */
    int take_off;            /* Enter in the field for the heading after it, in this frame */
    int words;               /* texts that can be clicked, too: the squawk, the last instruction */
    /* the menu */
    int menu;                /* 1 open, 2 opened in this frame */
    int at_mouse;            /* it has the buttons of the panel on top */
    float menu_x, menu_y;
    struct nk_rect menu_box;
    uint64_t menu_ac;        /* whose it is */
    char find[40];
    int row;                 /* the instruction that Enter gives, from 0 */
    char row_line[200];      /* its command: what can be said changes while the menu is open */
    char row_label[96], row_was[96]; /* its words, and of the one before when that went by itself */
    double row_since;        /* another one has come there by itself, then; < 0: it was chosen */
    int row_show;            /* bring it into view */
    float mouse_x, mouse_y;
    nk_uint menu_sx, menu_sy;
    float menu_tall;
    /* the line asks for the aircraft to follow in the air: what is known of the one selected, in this frame */
    int follows;
    sca_seen seen;
} ctl_act;

int ctl_act_open(ctl *t);                      /* 0, or -1: no memory */
void ctl_act_close(ctl *t);
/* It took this line, one of what ctl_say number `say` sent. */
void ctl_was_told(ctl *t, uint64_t ac, const char *line, uint32_t say);
const ctl_told *ctl_told_of(const ctl *t, uint64_t ac); /* NULL: nothing */
void ctl_told_frame(ctl *t);                            /* in each frame: what was undone by going back in time was not said */

/* All that sbxact.h wants to know about an aircraft, for this frame. */
void ctl_seen(ctl *t, const v2_sbx_aircraft *a, sca_seen *s);
/* The instruction that it most likely waits for, "Cleared for take-off 28L", when it can be sent as it is, without another word: 1.
 * 0: none is likelier than others, or it needs a word ("Push back..."). For its row in the list. */
int ctl_first(ctl *t, uint64_t ac, sca_action *out);
/* Say it; or, when something is still missing, select the aircraft and put it into the command line. */
void ctl_do(ctl *t, uint64_t ac, const sca_action *a);
/* The menu with every instruction for this aircraft, which gets selected, at the mouse. */
void ctl_menu_open(ctl *t, uint64_t ac, float x, float y);

/* For the tab (ui_sbxctl.c): before the parts are drawn (1: the mouse is the menu's), and after them. */
int ctl_menu_begin(ctl *t, struct nk_rect area);
void ctl_menu(ctl *t);
int ctl_act_esc(ctl *t);                       /* Esc: 1, something of this was closed or emptied */

/* Shared by the panel's files. The flight plan's part (ui_sbxplan.c) takes all of r, pad at both sides of what it draws. */
void ctl_plan_part(ctl *t, const v2_sbx_aircraft *a, const sca_seen *s, struct nk_rect r);
int ctl_say_button(ctl *t, struct nk_rect r, const sca_action *a, int look);
/* The words of a route that it cannot fly to, in a line for the instructor: the height that takes. */
float ctl_plan_unknown(ctl *t, const char *route, const char *dep, const char *arr, const v2_sbx_fms *f, float x, float y, float w);
/* ui_sbxfiled.c. A field for a route, id: EDIT_*, over as many rows as it needs, least..most: the height it takes. open: somebody
 * writes in it, else it is cut to fit. What is typed comes back in capital letters. */
float ctl_route_field(ctl *t, int id, char *text, size_t cap, const char *hint, int open, int bad, float x, float y, float w, int least, int most, nk_flags *flags);
/* The flight plan as a text, in `room` at most: the height it takes. */
float ctl_filed(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w, float room);
int ctl_filed_open(const ctl *t, uint64_t ac); /* it is being changed */
void ctl_filed_begin(ctl *t, uint64_t ac);     /* select it, and into the field */
int ctl_filed_esc(ctl *t);                     /* Esc: 1, what was begun is dropped */
int ctl_filed_refused(ctl *t, uint64_t ac, const char *line); /* 1: that came from here, and is in the field again */
/* ui_sbxclear.c: the IFR clearance. While the form is closed a button or a line; and the form, in `room` at most: the height they take. */
float ctl_clear_row(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w);
float ctl_clear_form(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w, float room);
int ctl_clear_open(const ctl *t, uint64_t ac);
void ctl_clear_begin(ctl *t, uint64_t ac);     /* select it, and into the form */
int ctl_clear_esc(ctl *t);                     /* Esc: 1, the form is closed, what is in it is kept */
void ctl_clear_shut(ctl *t);                   /* its place is needed: what is in it is kept */
int ctl_clear_refused(ctl *t, uint64_t ac, const char *line); /* 1: that came from here, and the form is open again */
/* The numbers of the panel as they are typed; and these were said: their fields are empty again. */
void ctl_numbers(const ctl *t, sca_numbers *n);
void ctl_numbers_said(ctl *t, int which);
void ctl_count(ctl *t, int singles);           /* one more control, of so many parts */

#endif
