/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab of the sweatbox window, shared by its files:
 *   ui_sbxctl.c   the tab: its parts, what was sent and answered, the command field and what hangs over it
 *   ui_sbxbar.c   the row at the top, and the small menus
 *   ui_sbxwind.c  the wind, under its button in that row
 *   ui_sbxground.c the airports of the session: where the map is, and which one the rest is about
 *   ui_sbxplace.c the airports that one can go to: the list under the airport button, and the field a session begins with
 *   ui_sbxdots.c  all airports of the world as circles on the map
 *   ui_sbxwait.c  what was asked of the server and is not here yet, and how that looks
 *   ui_sbxmap.c   the map: aircraft, taxi routes and new aircraft by clicking
 *   ui_sbxlist.c  the list of aircraft
 *   ui_sbxpanel.c the aircraft selected; ui_sbxmenu.c every instruction for one (ui_sbxact.h)
 *   ui_sbxclear.c its IFR clearance (without a window: sbxclear.h)
 *   ui_sbxadd.c   the form for new aircraft (without a window: sbxadd.h)
 *   ui_sbxlog.c   the conversation
 *   ui_sbxside.c  what these share
 *   ui_sbxdesk.c  sessions, files, settings; and what is shown when there is nothing to steer
 *   ui_sbxnav.h   navigation: its data, the map's fixes and procedures, flight plans (three files)
 * What it knows without a window is in sbxctl.h and sbxroute.h.
 */
#ifndef OPENFSD_GUI_UI_SBXCTL_H
#define OPENFSD_GUI_UI_SBXCTL_H

#include "gui/sbxadd.h"
#include "gui/sbxcanvas.h"
#include "gui/sbxctl.h"
#include "gui/sbxdots.h"
#include "gui/sbxplace.h"
#include "gui/sbxpose.h"
#include "gui/sbxroute.h"
#include "gui/sbxwin.h"
#include "sweatbox/sim.h"

/* Text fields (sbw_edit): the keyboard stays where it is by these. */
enum { EDIT_CMD = 1, EDIT_FILTER, EDIT_HDG, EDIT_ALT, EDIT_SPD, EDIT_ROUTE = 10, EDIT_LEVEL, EDIT_KIND /* of aircraft */, EDIT_TOP, EDIT_ADD_FIND = 20, EDIT_ADD_ALT, EDIT_ADD_ROUTE, EDIT_ADD_LEVEL, EDIT_PLACE = 30, EDIT_NEW_NAME = 40, EDIT_SAVE_NAME, EDIT_FREQ, EDIT_ALLOW, EDIT_RATING, EDIT_TAXI, EDIT_FIND_CMD,
       EDIT_CLEARANCE = 60 /* and SCL_FIELDS - 1 more */,
       EDIT_WIND = 150 /* three for each row of the wind */ };

/* What an answer is waited for, beyond showing it. */
enum { FOR_NOTHING = 0, FOR_BRIEFING, FOR_EDIT, FOR_USE };

enum { HELD_NOTHING = 0, HELD_AIRCRAFT, HELD_END, HELD_TAXIWAY, HELD_MARK };

typedef struct {
    uint32_t cmd;            /* its number, 0: free */
    uint64_t ac;
    uint64_t from;           /* which aircraft was selected for it: that can be another one than it names */
    int why;                 /* FOR_* */
    int file;                /* V2_SBX_F_*, of a file */
    uint32_t say;            /* the same for all that one ctl_say sent */
    double at;               /* when it was sent */
    char line[SBX_LINE_MAX + 1]; /* as typed; or the file's name */
} ctl_sent;
#define SENT_MAX 64

typedef struct {
    uint64_t ac;             /* 0: about none */
    char who[11];
    char text[300];
    char line[SBX_LINE_MAX + 1]; /* what was refused, to be corrected */
} ctl_error;
#define ERRORS_MAX 32

/* A line that was begun for an aircraft and put away when another one was selected. */
typedef struct {
    uint64_t ac;
    char *line;
} ctl_draft;
#define DRAFTS_MAX 64
/* A way that was sent stays on the map until the server shows its own. */
typedef struct {
    uint64_t ac;             /* 0: free */
    uint32_t cmd;            /* which command that was */
    uint32_t routes;         /* sbxc_routes before it was answered */
    double at;               /* when it was sent, and when it was done (0: not yet) */
    double done;
    int push;                /* a push back */
    sbx_route way;
} ctl_gone;
#define GONE_MAX 8

typedef sbp_pose ctl_pose;  /* where an aircraft is drawn: sbxpose.h */
#define CTL_POSES 500       /* SBX_SIM_MAX_AIRCRAFT */

/* When a line came, by the session's clock. */
typedef struct {
    uint64_t seq;
    uint32_t s;
} ctl_stamp;

enum { ADD_STAND = 0, ADD_FINAL, ADD_RADIAL, ADD_ROUTE };
#define PRESS_S 0.3        /* what was shown for less than this was not read yet when a button is pressed */
#define DOUBLE_S 0.5       /* a second press in this time, with the mouse at rest, belongs to the first */
enum { SIDE_AIRCRAFT = 0, SIDE_ADD };
enum { MENU_SHUT = 0, MENU_BACK, MENU_SESSION, MENU_SORT, MENU_PLACES /* ui_sbxplace.c */, MENU_WIND };
enum { FOLD_AUTO = 0, FOLD_SHUT, FOLD_OPEN }; /* the parked in the list: AUTO: shut when there are many */
#define DESK_NAV_W 158.0f   /* the names of the pages, at the left of them */
#define STRIP_H 62.0f      /* the messages as three lines */

/* What could be pressed in a frame, and where. */
typedef struct {
    struct nk_rect r;
    uint32_t is;             /* the command, and for whom */
    char label[60];
} ctl_place;
typedef struct {
    double from;             /* when it was shown first */
    int own;                 /* the person made it so (selected, opened or typed something), and no news */
    int n;
    ctl_place at[160];
} ctl_shown;
#define SHOWN 24             /* a third of a second, also when something moves in each frame */

/* The form for new aircraft while it is open, and what was sent from it. */
typedef struct {
    int shown;               /* it was open in the last frame */
    int used;                /* it has been open before in this session, whose number is */
    uint32_t session;
    char at_icao[8];         /* the airport that its names are of, "" none */
    int own_runway, own_alt; /* chosen by hand */
    int more;                /* the rest is folded out */
    int list;                /* which list hangs down, 0: none; the button it is of, and where it hangs */
    struct nk_rect at, over;
    char find[16];           /* what was typed into it, and whether its field has the keyboard */
    int typing;
    int row;                 /* the row the keys are at, < 0: the one that is chosen */
    nk_uint x, y;
    char level[12];          /* the altitude on a route as it was typed, "": what it has there by its plan */
    int sent_at;             /* so far ctl.sent was looked through */
    uint32_t cmd[SBA_MOST];  /* what was sent and is not over */
    int ncmd, by_button;
    uint64_t seq, sel;       /* the last line of the conversation and the aircraft selected then */
    double since;
} ctl_adding;
/* The wind on the ground (ft 0) or at an altitude: direction, speed, gusts. */
#define CTL_WIND_ROWS (V2_SBX_WINDS + 1u)
#define CTL_WIND_CAP 5
typedef struct {
    uint32_t ft;
    int hand;                /* somebody has set it, so it is not the real one */
    char now[3][CTL_WIND_CAP];  /* what blows there */
    char text[3][CTL_WIND_CAP]; /* what is in the fields, "" the real one; and what was, before somebody typed */
    char was[3][CTL_WIND_CAP];
    double sent;             /* when what is typed was sent, 0: it was not */
} ctl_wind_row;
typedef struct {
    uint32_t session;
    char icao[8];            /* the airport that it is about */
    unsigned n;
    ctl_wind_row row[CTL_WIND_ROWS];
    int show;                /* this one is to be seen */
    nk_uint x, y;
} ctl_wind;

/* The session's airports under the window: ui_sbxground.c. */
typedef struct {
    uint32_t session;        /* of this one */
    char at[8];              /* the airport that the map is at, "" none */
    char first[8];           /* the primary one: when a scenario brings another, the map goes there */
    char go[V2_SBX_FILENAME_MAX + 1]; /* the map goes to this one as soon as its layout is here: a code or a file's name, "" none */
    double go_since;
    int there;               /* it is there, and waits for the layout */
    int more;                /* another layout is to be laid out in the next frame */
    int fit;                 /* it is there: show all of it, in so many frames */
    char form[8];            /* chosen in the form for new aircraft, "" the one that the map is at */
    double cx, cy, ppf, rest_at; /* the view, and since when it is that */
    int looked;              /* the server has heard what is in the middle of it, or there is nothing, */
    char sent[8];            /* which was this */
    sbx_pt eye;              /* what somebody looks at: what was under the mouse when its wheel moved the map to here; */
    int eyed;                /* 0: the middle of it */
    char looks[8];           /* the airport there that is to be loaded, or is on its way, "" none; */
    sbx_pt looks_at;         /* where that is; both 0: not known */
    uint32_t sent_cmd;       /* the number of what the server was sent about it; and when */
    double sent_at;
    char not[8];             /* the server has refused that one, or has no layout of it */
} ctl_ground;

/* The airports that one can go to, while they are listed: ui_sbxplace.c. */
#define PLACES_MAX 120
typedef struct {
    char find[V2_SBX_FILENAME_MAX + 1], searched[V2_SBX_FILENAME_MAX + 1];
    char put[V2_SBX_FILENAME_MAX + 1]; /* the window has written that into the field, "" nothing */
    spl_row row[PLACES_MAX];
    int n, on;               /* the row that the keys are at */
    uint32_t gen;            /* sbxc_view.gen when it was searched */
    double asked;            /* and since when that is looked for */
    int fresh;               /* it was opened */
    nk_uint x, y;
} ctl_places;
/* All airports of the world as circles: ui_sbxdots.c. */
#define CTL_DOT_SIZES 4
typedef struct {
    int read, off;           /* the setting was read; the layer is switched off */
    sdt *list;               /* NULL: not here */
    uint32_t gen;            /* sbxc_view.places_gen of it */
    sdt_dot *seen;           /* those on the map in this frame, the last ones on top; */
    size_t nseen, cap;
    float r;                 /* and how large they are */
} ctl_dots;
/* What is waited for: ui_sbxwait.c. */
enum { WAIT_NOTHING = 0, WAIT_SKIP, WAIT_AIRPORT, WAIT_SCENARIO, WAIT_SAVED, WAIT_JOIN, WAIT_OPEN };
typedef struct {
    int what;                /* WAIT_*: what was asked, until the server's last word about it, or until the session that it begins is here */
    uint32_t cmd;            /* that command, and the name in it */
    char name[SBX_LINE_MAX + 1];
    double since, done;      /* when it was asked; and when the server said yes, 0: not yet */
    char at[V2_SBX_FILENAME_MAX + 1]; /* the layout of this airport is on its way to the map, "" none; and since when */
    double at_since;
    uint32_t said;           /* sbw_say_no of what a grey button said about it, 0 nothing */
    double wake;             /* something is to be said then, 0: nothing */
    int spins;               /* something goes round: draw on */
} ctl_wait;
enum { LOG_ALL = 0, LOG_THIS, LOG_REPORTS, LOG_ERRORS, LOG_FILTERS };
enum { DESK_SHUT = 0, DESK_SESSIONS, DESK_SCENARIOS, DESK_SAVED, DESK_SETTINGS, DESK_COMMANDS, DESK_NAVDATA };

typedef struct {
    sbw *w;
    sbc *c;
    /* this frame's */
    const sbw_frame *f;      /* only while one is drawn */
    double now;              /* its time */
    const sbxc_view *v;
    const v2_sbx_session *s;
    const sbx_apt *apt;      /* the airport that everything is about: that of the aircraft selected, else the one the map is at. NULL: not here */
    char icao[8];            /* its code, "" none */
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
    int fold, folded;        /* FOLD_*; and what that is now */
    char filter[64];
    int panel;               /* the panel lay over the map in the last frame */
    int bring;               /* BRING_*: where the aircraft selected goes on the map in the next frame */
    float list_w, log_h;     /* sizes the user drags; 0: the usual ones. log_h STRIP_H: three lines */
    float log_under;         /* so much of the messages lies under what hangs over the command field, from below */
    float log_full;          /* as large as the messages were when they were open */
    int split;               /* which edge is held: 1 list, 2 conversation */
    float split_from, split_was;
    /* what was sent and said */
    uint64_t seen_line;
    ctl_sent sent[SENT_MAX];
    int sent_at;
    uint32_t say;            /* so many ctl_say yet */
    ctl_error err[ERRORS_MAX];
    int nerr;
    uint64_t say_from;       /* ctl_sent.from of what is being sent */
    ctl_error toast;         /* the refusal over the command field */
    int toast_on;
    char bad[V2_SBX_LINE_MAX + 1]; /* the refused line that was put into the field: gone with the next instruction */
    uint64_t bad_ac;         /* whom it was for, 0: the session */
    ctl_draft kept[DRAFTS_MAX];
    int nkept;
    uint32_t kept_of;        /* of this session */
    ctl_ground ground;
    ctl_places places;
    ctl_dots dots;
    ctl_wait wait;
    float col_list, col_side; /* how wide the list and the panel are in this frame, or would be: the row at the top has the same edges */
    /* the menus */
    int menu, menu_on;       /* MENU_*; the item chosen with the keys */
    struct nk_rect menu_at;  /* what it hangs on */
    struct nk_rect airport_at; /* the airport button */
    ctl_wind wind;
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
    char tip[600];           /* the command of the button under the mouse, said after a moment */
    struct nk_rect tip_at, tip_at_next;
    struct nk_rect side_at;  /* the panel, while there is one */
    double tip_since;
    int tip_done;               /* the button under the mouse was clicked: no hint until the mouse comes to one again */
    int why, why_next;       /* the grey thing under the mouse: OFF_*, 0 none */
    struct nk_rect why_at, why_at_next;
    double why_since;
    int unsaid;              /* grey things of this frame that do not say why: a mistake */
    char tip_next[600];
    int tip_whole;           /* it is no command, but words that are cut there: said as they are */
    /* taxi by clicking and drawing */
    sbr *ways;               /* of the airport where the aircraft selected is: the map's (sbc_ways) */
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
    int nose;                /* a push back: a click there says where the nose points, `ahead` is all of the way then; and that heading */
    int nose_hdg;
    uint64_t route_ac;
    struct nk_rect banner;   /* what a click on the map does now is said there, w 0: a click only selects */
    float click_x, click_y;  /* the last click that selected an aircraft, and which: another one there takes the next */
    uint64_t click_ac;
    uint64_t other_ac;       /* the other aircraft that the line names, 0 none; and when a click put it there */
    double other_at;
    int naming;              /* it is being chosen: a click on a row or an aircraft is for that */
    char plan_line[SBX_LINE_MAX + 1]; /* what `plan` is the way of */
    sbx_route plan;
    int planned;             /* 1 there, -1 it cannot go that way (plan_err) */
    char plan_err[400];
    double plan_at;
    sbx_pt plan_from;
    uint32_t plan_told;      /* as way_told */
    ctl_gone gone[GONE_MAX];
    /* the side */
    int side;                /* SIDE_* */
    nk_uint side_y, side_x;
    char hdg[8], alt[8], spd[8];
    char runway[SBX_NAME_MAX + 1]; /* for joining a pattern */
    /* what a press was for: see meant() */
    ctl_shown shown[SHOWN];  /* [0] is this frame, the others what was on the screen before it, the last first */
    uint32_t shown_gen;      /* sbxc_view.gen of the frame before, */
    uint64_t shown_sel;      /* and at its end the aircraft selected, */
    uint32_t shown_open;     /* and what was open in its panel, or typed there; */
    int other, away;         /* the person has changed one of the two, which is still to be seen; the tab was not in front */
    double drawn_at, lag;    /* the frame before; and so long a press can have waited for its frame, on a slow machine */
    uint64_t whom;           /* the next button is for this aircraft, 0: for the one selected */
    double hit_at;           /* the last press, */
    float hit_x, hit_y;      /* there; x < 0: the mouse has moved since then */
    uint32_t hit;            /* and on what, 0: it did not count */
    /* the form for new aircraft: ui_sbxadd.c. The map takes the first two */
    int add_how;             /* ADD_* */
    char add_alt[8];         /* feet, of one that is inbound */
    sba_form add;            /* the rest of what is chosen */
    ctl_adding adding;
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
    int desk, desk_was;      /* DESK_*; and in the frame before */
    float desk_nav;          /* how wide the names of the pages are */
    int start_shown;         /* the page that a session begins with was there in the last frame */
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
    char new_name[33], save_name[V2_SBX_FILENAME_MAX + 1], allow[12];
    char taxi_kt[12], freq[12], rating[12]; /* fields that show what is set, */
    char set[3][12];         /* and what that was when they were filled */
    char cmd_find[32];       /* of the page of commands: what is looked for, and which groups are folded out (1 << SBX_G_*) */
    unsigned cmd_open;
    int starting;            /* a session begins with an airport or a scenario: to the map as soon as it is joined */
    char first_at[V2_SBX_FILENAME_MAX + 1]; /* this airport is being loaded: the form for the first aircraft follows */
    /* the scenario's briefing */
    char brief_title[80];
    char *brief;             /* NULL: none */
    char air_to[2][SBX_NAME_MAX + 1]; /* where its arrivals land, those by VFR and by IFR; and the session it was loaded into */
    uint32_t air_session;
    int brief_open, brief_paused; /* paused: the session was, in the last frame */
    nk_uint brief_x, brief_y;
    struct ctl_nav *nav;     /* ui_sbxnav.h */
    struct ctl_act *act;     /* ui_sbxact.h */
} ctl;

/* ---- ui_sbxctl.c ---- */
/* Send a line as if it had been typed for this aircraft (0 none); it can be several commands. */
void ctl_say(ctl *t, uint64_t ac, const char *line);
uint32_t ctl_send(ctl *t, uint64_t ac, const char *line, int why, int file, const char *name);
/* show: bring it into view on the list. What was being typed for the one before is put away until that is selected again. */
void ctl_select(ctl *t, uint64_t ac, int show);
const v2_sbx_aircraft *ctl_sel(const ctl *t);
/* Put a line into the command line, the cursor at its end. */
void ctl_write(ctl *t, const char *line);
void ctl_begin(ctl *t, const char *line);       /* the same for a button: what was being written is not lost */
const ctl_error *ctl_error_of(const ctl *t, uint64_t ac);
void ctl_forgive(ctl *t, uint64_t ac);         /* its error was seen */
int ctl_taxiing(const ctl *t);                 /* the command line is a taxi instruction for the aircraft selected, also behind the one that goes first */
int ctl_pushing(const ctl *t);                 /* or one to push it back */
int ctl_exiting(const ctl *t);                 /* or says where it leaves the runway */
int ctl_crossing(const ctl *t);                /* or what it may cross */
int ctl_naming(const ctl *t);                  /* or ends where another aircraft's callsign belongs: SCT_GIVES_WAY and so on */
const char *ctl_way_line(const ctl *t);        /* the line from its "taxi" or "push" on */
void ctl_send_line(ctl *t);                    /* send what is in the command line */
/* A button: what it says, and the command it stands for. look: SCT_*. Between
 * nk_layout_space_begin and _end, r in the window. */
/* or'ed to look: red; it cannot be pressed; a dialog follows ("…"); it stays where it is whatever it says (a switch, "Add" with the
 * next stand), so a second press is meant for it too */
/* QUIET: its command is only in the hint, not on it; SMALL: in the small letters; DROP: something hangs down from it, which an arrow
 * behind its words says; WAIT: it was pressed, and what it does takes a while: something goes round in place of its words */
enum { LOOK_DANGER = 8, LOOK_OFF = 16, LOOK_ASK = 32, LOOK_STAYS = 64, LOOK_QUIET = 128, LOOK_SMALL = 1 << 16, LOOK_DROP = 1 << 17, LOOK_WAIT = 1 << 18 };
#define CTL_DROP_W 15.0f /* what the arrow takes */
/* A button that is grey says why, on hover and in the status line when it is clicked all the same: LOOK_WHY(OFF_*) in its
 * look. Of two reasons the first one counts: `a ? a : b`, never `a | b`. */
enum { OFF_NOTHING = 0, OFF_NET, OFF_JOIN, OFF_WATCH, OFF_HDG, OFF_LINE, OFF_BACK, OFF_NAME, OFF_BAD_NAME, OFF_OWNER,
       OFF_VALUE, OFF_AIRPORT, OFF_RUNWAY, OFF_STAND, OFF_ALTITUDE, OFF_EMPTY, OFF_BUSY, OFF_SENDING,
       OFF_OLD_SERVER, OFF_OTHER_AIRPORT, OFF_ROUTE, OFF_LEVEL, OFF_TYPE, OFF_LONG, OFF_SAME, OFF_WRONG, OFF_CODE, OFF_WIND, OFF_CLEARANCE, OFF_CLEARED, OFF_LOADING, OFF_DESTINATION, OFF_APPROACHES, OFF_REASONS };
#define LOOK_WHY(n) (LOOK_OFF | (n) << 8)
int ctl_off(const ctl *t);     /* 0, or why the session takes no command from here now */
int ctl_off_net(const ctl *t); /* 0, or why the server takes none */
const char *ctl_reason(int look); /* the reason in it, as a sentence; "" none */
void ctl_grey(ctl *t, struct nk_rect r, int look); /* something else that is grey, for the same reasons */
int ctl_button(ctl *t, struct nk_rect r, const char *label, const char *cmd, int look);
#define CTL_IN 8.0f        /* the words of a button are at least so far from its sides */
#define CTL_GAP 6.0f       /* between buttons, and between what one chooses from: halves are the same halves everywhere */
#define CTL_CHOICE_H 27.0f /* a row of choices */
#define CTL_STEP (CTL_CHOICE_H + CTL_GAP)
void ctl_tip(ctl *t, struct nk_rect r, const char *cmd); /* the mouse is on r, and that stands for this command: said beside it after a moment */
void ctl_tip_words(ctl *t, struct nk_rect r, const char *z); /* the mouse is where these words are cut: all of them, below r */
/* For what can be pressed and is none of those: in each frame, hit: it was. 1: and this is what the person had read there. */
int ctl_meant(ctl *t, struct nk_rect r, const char *label, const char *cmd, int hit);
void ctl_changed(ctl *t, const char *before, const char *now); /* that a press was not taken: these are the words of what was there, "" nothing, and of what is */
void ctl_text(ctl *t, float x, float y, float w, const char *z, const struct nk_user_font *f, struct nk_color c);
void ctl_text_right(ctl *t, float right, float y, const char *z, const struct nk_user_font *f, struct nk_color c);
void ctl_num(char *out, size_t cap, long long v, int width); /* width: with zeros in front, 0 none */
void ctl_time(char *out, size_t cap, unsigned long s);       /* "0:30:34" */
void ctl_date(char *out, size_t cap, uint64_t s);            /* "2026-12-03", of a time in seconds since 1970 */

/* As ctl_send, for what the window asks for by itself: it is not in the conversation, and nobody hears when it is refused. Its number, or 0. */
uint32_t ctl_quietly(ctl *t, const char *line);
int ctl_quiet(const ctl *t, uint32_t cmd);

/* ---- ui_sbxground.c ---- */
void ctl_ground_frame(ctl *t);                 /* once in a frame, before its parts */
/* This one was selected; seen: it is on the map. One at another airport brings the map there: 1, 0 nothing to do. */
int ctl_ground_bring(ctl *t, const v2_sbx_aircraft *a, int seen);
void ctl_ground_go(ctl *t, const char *name);  /* the map goes to this airport, a code or a file's name, as soon as its layout is here */
void ctl_ground_told(ctl *t, const char *line); /* a line was sent: "airport KSFO" takes the map there, too */
void ctl_ground_to(ctl *t, const char *icao, sbx_pt at); /* somebody wants to go to this airport of the world, which is there */
/* The airport that the map looks at is being loaded, or will be in a moment: its code, "" none; and where it is (0, 0: not known). */
const char *ctl_ground_loads(const ctl *t, sbx_pt *at);
void ctl_ground_refused(ctl *t, uint32_t cmd, const char *why); /* something that was asked for quietly was refused */
void ctl_ground_fit(ctl *t);                   /* all of the airport that the map is at */
const char *ctl_airport_of(const ctl *t, const v2_sbx_aircraft *a); /* the code of the one that an aircraft belongs to */
const char *ctl_airport_name(const ctl *t, const char *icao); /* "San Diego Intl", "" not known */
const sbxc_airport *ctl_airport_named(const ctl *t, const char *name); /* the one in the session that this is the code or the file's name of */
int ctl_airport_here(const ctl *t, const char *name); /* the session has it, and its layout is here */
int ctl_airports_known(const ctl *t);          /* 0: the server knows one airport in a session, as older ones do */

/* ---- ui_sbxwait.c ---- */
void ctl_wait_frame(ctl *t);                   /* once in a frame, behind ctl_ground_frame */
int ctl_waits_for(const ctl *t, int what, const char *name); /* this is what was asked: WAIT_*, and the name in the command */
int ctl_fetches(const ctl *t, int kind, const char *name); /* this file of the server is on its way to an editor */
int ctl_off_load(const ctl *t);                /* 0, or why no session can begin and no scenario be loaded now */
int ctl_wait_shown(ctl *t, double since);      /* it takes longer than a moment, so it is shown; else there is another frame when it is */
void ctl_spinner(ctl *t, float cx, float cy, float r, struct nk_color c);
void ctl_wait_words(ctl *t, char *z, size_t cap); /* what was asked, for the page that a session begins with */
const char *ctl_wait_long(ctl *t, double since); /* how long it can be, once it has been long. "": it has not */
/* What the map waits for, in words; how much of it is here, < 0 not known; and since when. 0: nothing, 1: it is too early to say so, 2. */
int ctl_wait_map(ctl *t, char *z, size_t cap, int *percent, double *since);

/* ---- ui_sbxdots.c ---- */
int ctl_dots_on(ctl *t);                       /* the layer is switched on, as at first */
void ctl_dots_switch(ctl *t);
void ctl_dots_frame(ctl *t);                   /* once in a frame, when the map has the airports of the session */
void ctl_dots_draw(ctl *t);                    /* after sbc_begin */
const sdt_dot *ctl_dot_at(const ctl *t, float x, float y); /* whose circle is there in the window, NULL: none */
const char *ctl_dots_lack(const ctl *t, char *z, size_t cap); /* why there are none though they are switched on, "": they are there */
void ctl_dots_free(ctl *t);

/* ---- ui_sbxplace.c ---- */
/* Why there are not all airports of the world: the server has them once an administrator has added them. NULL: it has. */
const char *ctl_source_lack(const ctl *t, char *z, size_t cap);
void ctl_places_open(ctl *t, struct nk_rect under); /* the list hangs from there */
void ctl_places_draw(ctl *t);                  /* while t->menu is MENU_PLACES */
void ctl_airport_facts(uint32_t aircraft, uint32_t waiting, int worked, char *out, size_t cap); /* "17, 1 waiting" */
#define CTL_CONF_AIRPORT "control.airport" /* what was gone to the last time */
/* The page that a session begins with: it is shown from now on; its field with "Start", which is returned, and what is below that; the
 * airports found, over what is under the field, and whether they are there. */
void ctl_start_shown(ctl *t);
struct nk_rect ctl_start_field(ctl *t, float x, float *y, float w);
int ctl_start_listed(const ctl *t);
void ctl_start_list(ctl *t, struct nk_rect field);

/* ---- ui_sbxbar.c ---- */
/* Over the list, the map and the panel, with their edges: Pause and the clock; the airport, what comes next, the network; Back,
 * Add, Session. Session is a part of its own: it can be used also while there is no connection. */
void ctl_row(ctl *t, struct nk_rect r);
void ctl_row_session(ctl *t, struct nk_rect r);
void ctl_drop_open(ctl *t, int menu, struct nk_rect under);
void ctl_drop_keys(ctl *t);                    /* the arrows and Enter are the menu's while one is open */
void ctl_drop_draw(ctl *t);                    /* above everything else, with the mouse its own */
void ctl_card(struct nk_command_buffer *cv, struct nk_rect r); /* what hangs over other parts: its ground */
void ctl_arrow(struct nk_command_buffer *cv, float x, float y, int dir, struct nk_color c); /* about its middle: 0 down, 1 up, 2 right */
int ctl_key_taken(struct nk_context *ctx, enum nk_keys k); /* pressed: then nobody else gets it */

/* ---- ui_sbxwind.c ---- */
/* On the ground at an airport, "270/15G25". "": calm, or not known: an older server says it only of the session's first airport. */
const char *ctl_wind_at(const ctl *t, const char *icao);
/* The runways in use there, "28L 28R 34", the active one first: for sct_in_use. "": not known, as from an older server. from (NULL: no matter):
 * V2_SBX_RUNWAY_*, 0. ctl_active: the active one alone, "". */
const char *ctl_in_use(const ctl *t, const char *icao, int *from);
void ctl_active(const ctl *t, const char *icao, char out[SBX_NAME_MAX + 1]);
void ctl_wind_open(ctl *t);                    /* its button was pressed */
void ctl_wind_esc(ctl *t);                     /* Esc: it goes, and what was typed and not sent with it */
int ctl_wind_keys(ctl *t);                     /* Tab and the arrows go from field to field. 0: something is typed, and not here */
void ctl_wind_draw(ctl *t);

/* ---- ui_sbxmap.c ---- */
void ctl_poses(ctl *t);
const ctl_pose *ctl_pose_of(const ctl *t, uint64_t id);
void ctl_map(ctl *t, struct nk_rect r);
void ctl_ring(ctl *t, sbx_pt at, float size, struct nk_color col);
void ctl_beside(ctl *t, const char *z, struct nk_color col); /* a note beside the mouse */
void ctl_fit_all(ctl *t, int whole); /* all aircraft, and the airports where somebody works; whole: every one of the session */
void ctl_look(ctl *t);                         /* the map goes to the aircraft selected */
void ctl_middle(ctl *t);                       /* the same after a click on its row: it can be seen where the map goes, and how much it shows stays */
enum { BRING_NOT = 0,
       BRING_CLEAR,  /* into the part of the map that is seen, if the panel would cover it */
       BRING_VIEW,   /* into that part, from anywhere */
       BRING_MIDDLE }; /* to the middle of it */
/* What a click on the map is for now: the banner at its top says it, so nothing else has to. */
enum { MAP_SELECTS = 0, MAP_TAXI, MAP_PUSH, MAP_EXIT, MAP_CROSS, MAP_ADD, MAP_FIX, MAP_OTHER };
int ctl_map_mode(const ctl *t);
void ctl_pick(ctl *t, uint64_t ac);            /* a click on its row: it is selected and goes to the middle of the map, or is named in the line where another aircraft belongs there */
void ctl_row_over(ctl *t, const v2_sbx_aircraft *a, struct nk_rect r); /* ... and what the row looks like then, drawn over it */
struct nk_rect ctl_layers_at(const ctl *t, struct nk_rect map); /* the button for the layers */
void ctl_plan(ctl *t);                         /* work out the way of the line in the command line */
void ctl_way_free(ctl *t);                     /* there are other airports, or the window closes */
void ctl_way_leave(ctl *t, const char *icao);  /* the layout of this one goes, or is another one: so does what was worked out on it */
void ctl_way_sent(ctl *t);                     /* the line that `plan` is of was just sent for the aircraft selected */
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
/* snug: each as wide as its word wants, for little room. */
int ctl_choices_snug(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel, int snug);
float ctl_runways(ctl *t, float x, float y, float w, char names[][SBX_NAME_MAX + 1], int n, int *sel);
int ctl_runway_cols(int n, float w); /* so many are in a row there */
void ctl_runway_ends(const sbx_apt *a, char names[][SBX_NAME_MAX + 1], int cap, int *n);
/* A field with a label over it, id: EDIT_*. off: 0, or why it is grey (LOOK_WHY). */
nk_flags ctl_number(ctl *t, int id, struct nk_rect r, const char *label, char *text, int cap, const char *hint, int off);

/* ---- ui_sbxlist.c, ui_sbxpanel.c, ui_sbxlog.c ---- */
void ctl_list(ctl *t, struct nk_rect r);
void ctl_side(ctl *t, struct nk_rect r);
void ctl_log(ctl *t, struct nk_rect r);

/* ---- ui_sbxadd.c ---- */
/* Before each frame's parts, whether the form is open or not: what was added is selected as soon as it is there. */
void ctl_add_frame(ctl *t);
void ctl_add_side(ctl *t, struct nk_rect r);
/* The line that adds an aircraft at a place given by the map: "add i l j " and the form's type. */
void ctl_add_line(const ctl *t, const char *icao, const char *where, char *out, size_t cap); /* icao: at this airport of the session */

/* ---- ui_sbxdesk.c ---- */
/* 1: there is nothing to steer, and it has drawn what to do about it. */
int ctl_nothing(ctl *t, struct nk_rect r);
void ctl_desk(ctl *t, struct nk_rect r);
void ctl_desk_go(ctl *t, int page);            /* DESK_*; DESK_SHUT: to the map */
int ctl_desk_esc(ctl *t);                      /* Esc on a page: 1 when it was for it */
void ctl_brief_frame(ctl *t);                  /* once in a frame: the briefing goes when the exercise begins */
/* How wide a button is with this on it, at least so wide: another language may have longer words. asks: "..." follows (LOOK_ASK). */
float ctl_fit(const ctl *t, const char *label, int asks, float least);
/* The pages: a title and what it is about, headings over their parts (all > 0: only a few of so many are below it, and `page` has the
 * others), and rows. y goes on to what is below. */
#define CTL_ROW_H 32.0f
void ctl_heading(ctl *t, float x, float *y, float w, const char *title, const char *text);
void ctl_section(ctl *t, float x, float *y, float w, const char *name, int all, int page);
float ctl_row_button_w(const ctl *t);          /* the buttons at the right of all pages stand in one column, as wide as the widest */
typedef struct {
    const char *name, *facts;
    const char *button;                        /* beside the row, in that column; NULL: none */
    int look;                                  /* the button's */
    int on;                                    /* it is the one that is chosen */
    int used;                                  /* it says "in use" where the others have their button */
    float name_w;                              /* where the facts begin; 0: as on the other pages */
    float more;                                /* so much is needed at its end for buttons while the mouse is there */
    float button_w;                            /* 0: ctl_row_button_w */
    const struct nk_color *tint;               /* the facts'; NULL: dim */
} ctl_item;
int ctl_entry(ctl *t, float x, float *y, float w, const ctl_item *r); /* 1: its button was pressed */
int ctl_over_row(const ctl *t, float x, float y, float w); /* is the mouse in the row at y, or at its button? */
/* A field to search in. It has the keyboard as soon as it is there, so its hint stays until something is typed. */
nk_flags ctl_find(ctl *t, struct nk_rect r, int id, char *text, int cap, const char *hint, nk_flags flags);
void ctl_fetched(ctl *t, const ctl_sent *s);   /* a file that was asked for has come */
void ctl_expect_use(ctl *t, uint32_t cmd, int file, const char *name); /* a file on its way: the session gets it once it is stored */
void ctl_edit(ctl *t);                         /* one for an editor opens there, if it has come */
/* The briefing has the place of the panel, at the right of the map, while no aircraft is selected and the form for new ones is
 * shut. w 0: it is not shown now. */
struct nk_rect ctl_briefing_at(const ctl *t, struct nk_rect map);
void ctl_briefing(ctl *t, struct nk_rect r);
void ctl_lost(ctl *t, struct nk_rect r);       /* over what was, while there is no connection */
void ctl_close_session(void *ud, int answer);

#endif
