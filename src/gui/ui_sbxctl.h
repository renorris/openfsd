/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab of the sweatbox window, shared by its files:
 *   ui_sbxctl.c   the tab: what was sent and answered, the session's bar, the command line
 *   ui_sbxmap.c   the map: aircraft, taxi routes and new aircraft by clicking
 *   ui_sbxside.c  the list, the aircraft selected, adding aircraft, the conversation
 *   ui_sbxdesk.c  sessions, files, settings; and what is shown when there is nothing to steer
 *   ui_sbxnav.h   navigation: its data, the map's fixes and procedures, flight plans (three files)
 * What it knows without a window is in sbxctl.h and sbxroute.h.
 */
#ifndef OPENFSD_GUI_UI_SBXCTL_H
#define OPENFSD_GUI_UI_SBXCTL_H

#include "gui/sbxcanvas.h"
#include "gui/sbxctl.h"
#include "gui/sbxpose.h"
#include "gui/sbxroute.h"
#include "gui/sbxwin.h"
#include "sweatbox/sim.h"

/* Text fields (sbw_edit): the keyboard stays where it is by these. */
enum { EDIT_CMD = 1, EDIT_FILTER, EDIT_HDG, EDIT_ALT, EDIT_SPD, EDIT_ADD_TYPE = 20, EDIT_ADD_MILES, EDIT_ADD_BEARING, EDIT_ADD_ALT, EDIT_ARR_N, EDIT_ARR_NM,
       EDIT_ARR_MIX, EDIT_DEP_N, EDIT_DEP_MIX, EDIT_NEW_NAME = 40, EDIT_SAVE_NAME, EDIT_FREQ, EDIT_ALLOW, EDIT_RATING, EDIT_TAXI };

/* What an answer is waited for, beyond showing it. */
enum { FOR_NOTHING = 0, FOR_BRIEFING, FOR_EDIT, FOR_USE };

enum { HELD_NOTHING = 0, HELD_AIRCRAFT, HELD_END, HELD_TAXIWAY, HELD_MARK };

typedef struct {
    uint32_t cmd;            /* its number, 0: free */
    uint64_t ac;
    int why;                 /* FOR_* */
    int file;                /* V2_SBX_F_*, of a file */
    char line[200];          /* as typed; or the file's name */
} ctl_sent;
#define SENT_MAX 64

typedef struct {
    uint64_t ac;             /* 0: about none */
    char who[11];
    char text[300];
    char line[200];          /* what was refused, to try again */
} ctl_error;
#define ERRORS_MAX 32

typedef sbp_pose ctl_pose;  /* where an aircraft is drawn: sbxpose.h */
#define CTL_POSES 500       /* SBX_SIM_MAX_AIRCRAFT */

/* When a line came, by the session's clock. */
typedef struct {
    uint64_t seq;
    uint32_t s;
} ctl_stamp;

enum { ADD_STAND = 0, ADD_FINAL, ADD_RADIAL };
#define PRESS_S 0.35       /* a button that changed this short a time ago is not what was meant */
enum { SIDE_AIRCRAFT = 0, SIDE_ADD };
enum { LOG_ALL = 0, LOG_THIS, LOG_REPORTS, LOG_ERRORS, LOG_FILTERS };
enum { DESK_SHUT = 0, DESK_SESSIONS, DESK_AIRPORTS, DESK_SCENARIOS, DESK_SAVED, DESK_SETTINGS, DESK_COMMANDS, DESK_NAVDATA };

typedef struct {
    sbw *w;
    sbc *c;
    /* this frame's */
    const sbw_frame *f;
    const sbxc_view *v;
    const v2_sbx_session *s;
    const sbx_apt *apt;
    uint32_t apt_gen, seen_gen, marks_gen;
    int can;                 /* commands can be sent */
    /* aircraft */
    uint64_t sel;            /* 0 none */
    char sel_cs[11];
    double sel_miss;         /* since when it is not there, < 0: it is */
    ctl_pose pose[CTL_POSES];
    int npose;
    double pose_at;          /* of the frame before */
    int moving;              /* something moves: draw on */
    sct_list list;
    nk_uint list_x, list_y;
    int list_over;           /* the mouse was over it in the last frame */
    uint64_t list_top;       /* the row at its top, and how far it is scrolled off */
    float list_top_off;
    int list_show;           /* bring the selection into view */
    char filter[64];
    float list_w, log_h;     /* sizes the user drags */
    int split;               /* which edge is held: 1 list, 2 conversation */
    float split_from, split_was;
    /* what was sent and said */
    uint64_t seen_line;
    ctl_sent sent[SENT_MAX];
    int sent_at;
    ctl_error err[ERRORS_MAX];
    int nerr;
    ctl_error toast;         /* the newest, until it is dismissed */
    int toast_on;
    /* the command line */
    char line[V2_SBX_LINE_MAX + 1];
    char draft[V2_SBX_LINE_MAX + 1];
    char *hist[100];
    int nhist, hist_at;      /* hist_at == nhist: not in the history */
    sct_hint hint;
    int offer, offer_shut;   /* the one chosen; Esc closed the offers until the line changes */
    int put;                 /* the line was not typed, but put there (ctl_write) */
    char hint_line[V2_SBX_LINE_MAX + 1]; /* what the hint was worked out for */
    size_t hint_cursor;
    char tip[200];           /* the command of the button under the mouse, for the hint line */
    int why, why_next;       /* the grey thing under the mouse: OFF_*, 0 none */
    struct nk_rect why_at, why_at_next;
    double why_since;
    int unsaid;              /* grey things of this frame that do not say why: a mistake */
    char tip_next[200];
    /* taxi by clicking and drawing */
    sbr *ways;
    sbr_route route;         /* what was clicked, for as long as the line is as it made it */
    uint64_t way_ac;         /* whose it is, and where that was */
    sbx_pt way_from;
    uint32_t way_told;       /* the way it was told already by then, or its exit: when that is another one, the route can begin elsewhere */
    int held;                /* the button went down on: HELD_*, or HELD_MARK + the number of a place that was clicked */
    int pen;                 /* ... and it was moved since: it draws */
    sbr_place seen;          /* what the mouse is on, and what a click there would add */
    int seen_is;             /* 0 not worked out, 1 near enough, 2 exactly as it will be; < 0: a click there changes nothing, SBR_* */
    double seen_at;          /* since when it is there */
    sbr_piece ahead;
    int on_mark;             /* the place that was clicked which the mouse is on, 1 the first; 0: none; since when */
    double mark_at;
    int click_ok;            /* the last click put a place into the route: a double click sends it */
    char push_line[64];      /* the same for a push back: its line, whose it is, and its way */
    uint64_t push_ac;
    sbx_route push_way;
    int push_ok;
    uint64_t route_ac;
    int points;              /* a click is a point, not the taxiway there */
    char plan_line[SBX_LINE_MAX + 1]; /* what `plan` is the way of */
    sbx_route plan;
    int planned;             /* 1 there, -1 it cannot go that way (plan_err) */
    char plan_err[400];
    double plan_at;
    sbx_pt plan_from;
    uint32_t plan_told;      /* as way_told */
    sbr_cross cross[12];
    size_t ncross;
    /* the side */
    int side;                /* SIDE_* */
    nk_uint side_y, side_x;
    char hdg[8], alt[8], spd[8];
    char runway[SBX_NAME_MAX + 1]; /* for joining a pattern */
    uint64_t guard_ac;       /* what the buttons are for, and since when: a press on one that */
    int guard_st;            /* has just changed is not meant for it */
    double guard_at;
    uint32_t under, under_next; /* the button under the mouse, 0 none; and since when, if it came to a mouse that stood still */
    double under_at, hit_at;
    float under_x, under_y;
    int under_still;         /* the mouse is where it was a frame ago */
    int add_how, add_rules, add_weight, add_engine;
    char add_type[8], add_miles[8], add_bearing[8], add_alt[8];
    int add_runway;          /* which of the runway ends */
    char arr_n[8], arr_nm[8], arr_mix[12], dep_n[8], dep_mix[12];
    /* the conversation */
    int log;                 /* LOG_* */
    nk_uint log_x, log_y;
    int log_follow;          /* the newest is in view: stay there */
    struct {
        uint64_t seq;
        float w, h;
    } tall[SBXC_LINES];      /* heights of lines, by seq */
    ctl_stamp stamp[SBXC_LINES];
    unsigned char result[1024]; /* of our own commands by number: 1 done, 2 refused */
    /* the desk */
    int desk;                /* DESK_* */
    int desk_auto;           /* open because no session was joined: it closes with one */
    nk_uint desk_x, desk_y;
    float desk_tall;         /* what the page needed last */
    uint32_t up_cmd;         /* a file on its way to the server */
    int up_kind, up_mine;
    char *up_text;           /* chosen, and waiting for an answer about its name */
    size_t up_n;
    char up_name[V2_SBX_FILENAME_MAX + 1], rm_line[80];
    char *edit_text;         /* fetched for an editor, which opens with this tab in front */
    size_t edit_n;
    int edit_file;
    char edit_name[V2_SBX_FILENAME_MAX + 1];
    char new_name[33], save_name[V2_SBX_FILENAME_MAX + 1], freq[12], allow[12], rating[4], taxi_kt[8];
    /* the scenario's briefing */
    char brief_title[80];
    char *brief;             /* NULL: none */
    int brief_open;
    nk_uint brief_x, brief_y;
    struct ctl_nav *nav;     /* ui_sbxnav.h */
} ctl;

/* ---- ui_sbxctl.c ---- */
/* Send a line as if it had been typed for this aircraft (0 none); it can be several commands. */
void ctl_say(ctl *t, uint64_t ac, const char *line);
uint32_t ctl_send(ctl *t, uint64_t ac, const char *line, int why, int file, const char *name);
void ctl_select(ctl *t, uint64_t ac, int show); /* show: bring it into view on the list */
const v2_sbx_aircraft *ctl_sel(const ctl *t);
/* Put a line into the command line, the cursor at its end. */
void ctl_write(ctl *t, const char *line);
const ctl_error *ctl_error_of(const ctl *t, uint64_t ac);
void ctl_forgive(ctl *t, uint64_t ac);         /* its error was seen */
int ctl_taxiing(const ctl *t);                 /* the command line is a taxi instruction for the aircraft selected */
int ctl_pushing(const ctl *t);                 /* or one to push it back */
int ctl_exiting(const ctl *t);                 /* or says where it leaves the runway */
void ctl_send_line(ctl *t);                    /* send what is in the command line */
/* A button: what it says, and the command it stands for. look: SCT_*. Between
 * nk_layout_space_begin and _end, r in the window. */
/* or'ed to look: red; it cannot be pressed; a dialog follows ("…"); it stays where it is whatever it says (a switch, "Add" with the
 * next stand), so a second press is meant for it too */
enum { LOOK_DANGER = 8, LOOK_OFF = 16, LOOK_ASK = 32, LOOK_STAYS = 64 };
/* A button that is grey says why, on hover and in the status line when it is clicked all the same: LOOK_WHY(OFF_*) in its
 * look. Of two reasons the first one counts: `a ? a : b`, never `a | b`. */
enum { OFF_NOTHING = 0, OFF_NET, OFF_JOIN, OFF_WATCH, OFF_GROUND, OFF_HDG, OFF_LINE, OFF_BACK, OFF_NAME, OFF_BAD_NAME, OFF_OWNER,
       OFF_VALUE, OFF_AIRPORT, OFF_RUNWAY, OFF_STAND, OFF_MILES, OFF_WHERE, OFF_COUNT, OFF_EMPTY, OFF_SOURCE, OFF_BUSY,
       OFF_OLD_SERVER, OFF_OTHER_AIRPORT, OFF_REASONS };
#define LOOK_WHY(n) (LOOK_OFF | (n) << 8)
int ctl_off(const ctl *t);     /* 0, or why the session takes no command from here now */
int ctl_off_net(const ctl *t); /* 0, or why the server takes none */
void ctl_grey(ctl *t, struct nk_rect r, int look); /* something else that is grey, for the same reasons */
int ctl_button(ctl *t, struct nk_rect r, const char *label, const char *cmd, int look);
void ctl_text(ctl *t, float x, float y, float w, const char *z, const struct nk_user_font *f, struct nk_color c);
void ctl_text_right(ctl *t, float right, float y, const char *z, const struct nk_user_font *f, struct nk_color c);
void ctl_num(char *out, size_t cap, long long v, int width); /* width: with zeros in front, 0 none */
void ctl_time(char *out, size_t cap, unsigned long s);       /* "0:30:34" */
void ctl_date(char *out, size_t cap, uint64_t s);            /* "2026-12-03", of a time in seconds since 1970 */

/* ---- ui_sbxmap.c ---- */
void ctl_poses(ctl *t);
const ctl_pose *ctl_pose_of(const ctl *t, uint64_t id);
void ctl_map(ctl *t, struct nk_rect r);
void ctl_ring(ctl *t, sbx_pt at, float size, struct nk_color col);
void ctl_beside(ctl *t, const char *z, struct nk_color col); /* a note beside the mouse */
void ctl_fit_all(ctl *t);
void ctl_look(ctl *t);                         /* the map goes to the aircraft selected */
void ctl_plan(ctl *t);                         /* work out the way of the line in the command line */
void ctl_way_free(ctl *t);                     /* the airport is another one, or the tab closes */
int ctl_way_back(ctl *t);                      /* take back what was clicked or drawn last: 1, or 0: the line was written by hand */

/* ---- ui_sbxside.c ---- */
/* A part that scrolls, `content` high, its offset kept by the tab. origin: its
 * upper left corner on the screen, scrolled; width: without the bar. 1: draw it
 * with gw_at, then ctl_scroll_end. */
int ctl_scroll_begin(ctl *t, const char *id, struct nk_rect r, nk_uint *sx, nk_uint *sy, float content, struct nk_color bg,
                     struct nk_vec2 *origin, float *width);
void ctl_scroll_end(ctl *t);
/* A row of choices, one of them on: 1 when another was taken. And of runway ends, six in a row: the height it takes. */
int ctl_choices(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel);
float ctl_runways(ctl *t, float x, float y, float w, char names[][SBX_NAME_MAX + 1], int n, int *sel);
void ctl_list(ctl *t, struct nk_rect r);
void ctl_side(ctl *t, struct nk_rect r);
void ctl_log(ctl *t, struct nk_rect r);
void ctl_runway_ends(const sbx_apt *a, char names[][SBX_NAME_MAX + 1], int cap, int *n);
/* The line that adds an aircraft at a place given by the map: "add i l j " and the form's type. */
void ctl_add_line(const ctl *t, const char *where, char *out, size_t cap);

/* ---- ui_sbxdesk.c ---- */
/* 1: there is nothing to steer, and it has drawn what to do about it. */
int ctl_nothing(ctl *t, struct nk_rect r);
void ctl_desk(ctl *t, struct nk_rect r);
void ctl_fetched(ctl *t, const ctl_sent *s);   /* a file that was asked for has come */
void ctl_expect_use(ctl *t, uint32_t cmd, int file, const char *name); /* a file on its way: the session gets it once it is stored */
void ctl_edit(ctl *t);                         /* one for an editor opens there, if it has come */
struct nk_rect ctl_briefing_at(const ctl *t, struct nk_rect map);
void ctl_briefing(ctl *t, struct nk_rect r);
void ctl_lost(ctl *t, struct nk_rect r);       /* over what was, while there is no connection */
void ctl_close_session(void *ud, int answer);

#endif
