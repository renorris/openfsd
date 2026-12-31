/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation in the Control tab of the sweatbox window, shared by its files:
 *   ui_sbxnavdata.c  the page "Navigation data": the user's files are read (navimport.h), made into one set, kept on this
 *                    computer (navkeep.h) and sent to the server, for everybody; and which data the window itself uses
 *   ui_sbxnavmap.c   the map: fixes, navaids, airways, procedures; the flight plan of the aircraft selected; fixes by clicking
 *   ui_sbxalong.c    aircraft that begin on a route: what the form for new ones shows on the map before they are added
 *   ui_sbxplan.c     the flight plan panel: its legs, departures, arrivals and approaches to choose from
 * What needs no window is in sbxnav.h and sbxtry.h. Everything the user does here becomes a command line, as everywhere in
 * the tab (ui_sbxctl.h).
 */
#ifndef OPENFSD_GUI_UI_SBXNAV_H
#define OPENFSD_GUI_UI_SBXNAV_H

#include "gui/navimport.h"
#include "gui/navkeep.h"
#include "gui/sbxnav.h"
#include "gui/sbxsign.h"
#include "gui/sbxtry.h"
#include "gui/ui_sbxctl.h"

#define NAV_SOURCES 10

/* Where the data comes from that the window's map and lists use. */
enum { NAV_NOWHERE = 0,
       NAV_OWN,              /* imported on this computer: the cycle that the session has, or it has none */
       NAV_SERVER,           /* the session's file, sent by the server */
       NAV_OTHER_CYCLE };    /* imported here, but the session flies by another cycle */
/* What an import that is under way does next. */
enum { GO_NOWHERE = 0, GO_MAKE, GO_KEEP };
/* What a procedure is chosen for. */
enum { PICK_NONE = 0, PICK_SID, PICK_STAR, PICK_APPROACH };

#define NAV_PROCS 160
#define NAV_SIGNS (V2_SBX_FMS_LEGS + 8u)

/* A flight is green when it is given, blue while it is only looked at: as the way that an aircraft taxies along. All its lines are
 * mixed from one of them and what is behind (ctl_nav_mix), never see-through: a line that crosses itself stays one line. */
#define NAV_GIVEN nk_rgb(104, 226, 172)
#define NAV_LOOKED nk_rgb(122, 184, 255)
#define NAV_VECTORS nk_rgb(240, 184, 84)  /* nothing leads on: it needs a heading */
#define NAV_TOLD nk_rgb(255, 206, 112)    /* a limit that the instructor gave */
#define NAV_LIMIT nk_rgb(176, 188, 206)
/* How bright what comes later is, an approach that it is not cleared for, a missed approach, and what is over. */
#define NAV_NEXT 0.62f
#define NAV_EXPECTED 0.5f
#define NAV_MISSED 0.4f
#define NAV_OLD 0.24f

/* The line of a flight on the map's plane, and where each leg of the plan ends on it. Worked out again when one of them changes. */
#define NAV_SPANS 24         /* stretches that two lines have in common: more would be a scribble */
typedef struct {
    uint64_t of;             /* what it was made of */
    sbv_xy p[V2_SBX_FMS_POINTS + 1u];
    size_t n;
    sbv_xy fix[V2_SBX_FMS_LEGS];
    double end[V2_SBX_FMS_LEGS]; /* sbn_ends; < 0: the line does not lead there, or it is flown */
    int around;              /* it flies the missed approach */
    size_t over;             /* sbn_over */
    int lands;               /* sbn_lands: it flies the first leg that is not over, though no leg says so */
} nav_course;

/* What the form for new aircraft would put on its route: tried in the window's own simulation. */
typedef struct {
    char command[SBX_LINE_MAX + 2u]; /* what adds them, with their callsigns when they are known */
    char line[SBX_LINE_MAX + 2u]; /* what was tried last, when, and what came of it (sbt_add; -2: too long) */
    double at;
    size_t others;           /* so many aircraft were there then */
    int is;
    int shows;               /* it is good, and on the map */
    sbt_adds adds;
    v2_sbx_fms plan;         /* of the first one */
    nav_course course;
    char names[SBX_LINE_MAX + 2u]; /* "EIN123/A320,RYR4/B738": the same ones until they are added */
    char names_for[SBA_WAY + 32u];
    char looked[SBA_PLACE], looked_route[SBA_WAY]; /* where the map went to by itself */
    double typed_at;
} nav_along;

typedef struct ctl_nav {
    /* the user's files */
    nvk *keep;
    nvi *imp;                /* NULL until it is needed */
    char source[NAV_SOURCES][FL_PATH];
    int own[NAV_SOURCES];    /* came with X-Plane, added to it, or chosen here */
    int nsource, looked;
    char path[FL_PATH];      /* the one to use */
    int go;                  /* GO_* */
    char why[NVI_WHY];       /* what the last import did not do */
    char done[24];           /* the set that the last one made, "" none */
    uint32_t sent;           /* a set on its way to the server: its upload, 0 none, and its name */
    char sent_name[24];
    size_t notes;            /* what was left out of it, and the first few */
    char note[4][400];
    char rm_line[V2_SBX_FILENAME_MAX + 32]; /* the command that a question is about */
    int rm_kept;
    /* the data in use */
    const sbx_nav *set;
    int from;                /* NAV_* */
    sbx_nav_about about;
    char for_icao[8], for_cycle[8];
    uint32_t for_gen;        /* sbxc_view.navdata_gen */
    unsigned for_kept;
    int picked;              /* the choice of the set was made once */
    char coming[160];        /* the session's data is on its way, and there is none to be shown until then: that, in words. "": it is not so */
    sbn *map;                /* of set, on the map's plane */
    sbt *tries;
    const sbx_nav *try_set;  /* what tries has (no reference: only compared) */
    uint32_t map_apt, try_apt;
    /* the map */
    unsigned layers;         /* SBN_* */
    int layers_open;
    const sbn_pt *const *pt; /* the points drawn in this frame */
    size_t npt;
    struct { char name[12]; sbv_xy at; } said[2u * V2_SBX_FMS_LEGS]; /* fixes that a flight has on the map already */
    size_t nsaid;
    nav_course now, next;    /* what the aircraft selected flies, and what a command would make of it */
    float lead_x, lead_y;    /* the way its line leaves it, in the window; 0 0: none */
    int trans_ft;            /* the transition altitude for its limits, */
    uint32_t trans_fms;      /* of this plan */
    sbv_xy top_at;           /* the top of descent of that plan, on that plane of the map: it moves only when it is somewhere else, */
    uint32_t top_fms, top_plane; /* not with every tenth of a mile that is rounded. 0: none */
    int hot, hot_next;       /* the leg under the mouse in the panel, + 1 */
    char on[12];             /* the fix under the mouse, "" none */
    sbx_pt on_at;
    int menu;                /* a menu is open: for this fix, here */
    char menu_fix[12];
    sbx_pt menu_at;
    float menu_x, menu_y;
    struct nk_rect menu_box;
    int drag;                /* the aircraft selected is dragged */
    int click_ok;            /* the last click put a fix into the line, and made it this: a double click sends it */
    char click_line[V2_SBX_LINE_MAX + 1];
    /* what a command would do: worked out for this line, aircraft and place */
    char try_line[V2_SBX_LINE_MAX + 1];
    uint64_t try_ac;
    double try_at;
    int try_is;              /* sbt_try: 1, 0, -1 */
    char try_why[300];
    sbx_fms try_fms;
    v2_sbx_fms try_plan;     /* its legs, as the server tells those of a real one */
    sbn_span try_kept[NAV_SPANS]; /* of its line: where it goes as the plan goes that the aircraft has (sbn_same) */
    size_t try_nkept;
    sbn_span try_stays[NAV_SPANS]; /* the same of that plan's line: the rest of that has something else in its place */
    size_t try_nstays;
    uint64_t try_of;         /* nav_course.of of that line then */
    size_t try_same;         /* from this leg on both plans are the same */
    char preview[V2_SBX_LINE_MAX + 1]; /* the command that the panel's mouse is on, for the map of the next frame */
    char preview_next[V2_SBX_LINE_MAX + 1];
    int preview_kind;        /* and the procedure: PICK_*, with its name */
    char preview_id[8];
    int preview_kind_next;
    char preview_id_next[8];
    /* the panel */
    int pick;                /* PICK_*: the list that is open */
    char pick_rwy[4];
    char pick_apt[8];        /* its airport: the session's, or in the air the one that the plan leads to */
    int flown_open;          /* in the list of legs also those that are flown */
    int missed_shut;         /* and not the missed approach */
    unsigned named;          /* the procedures that have a button above it in this frame, 1 << PICK_* */
    int around;              /* it was on the missed approach when the list was last drawn */
    sgn sign[NAV_SIGNS];     /* the symbols of this frame in the list */
    size_t nsign;
    int pick_clear;          /* a click on an approach clears the aircraft for it, not only tells it to expect it */
    int pick_open;           /* in it: the procedure whose transitions are shown, 1 the first */
    char top[12];            /* the field for how high aircraft climb on this departure: what counts now, or what is typed */
    double top_said;         /* sent then, when it was this: until that changes the field keeps what was typed, for a moment */
    uint32_t top_ft;
    int top_by;
    int leg_open;            /* the leg that was clicked, + 1 */
    uint32_t leg_fms;        /* of this plan */
    int leg_new;             /* it was opened just now: all of what is under it has to be in view */
    float leg_end;           /* where that ends, once it is drawn */
    uint64_t panel_ac;
    sbn_proc proc[NAV_PROCS];
    size_t nproc;
    nav_along along;
} ctl_nav;

/* ---- ui_sbxnavdata.c ---- */
int ctl_nav_open(ctl *t);                      /* 0, or -1: no memory */
void ctl_nav_close(ctl *t);
void ctl_nav_poll(ctl *t);                     /* also while another tab is in front: an import goes on */
void ctl_nav_frame(ctl *t);                    /* before anything is drawn */
float ctl_nav_page(ctl *t, float x, float y, float w);  /* the desk's page: its height */
/* What there is to do when the session has no data, "" nothing; the button for it. Returns the height. */
float ctl_nav_offer(ctl *t, float x, float y, float w);
float ctl_nav_offer_h(ctl *t, float w);        /* the same without drawing it */
int ctl_nav_drop(void *t, const char *path);   /* dropped on the window: 1, it is for this */
int ctl_nav_busy(const ctl *t);
/* May the user pass this data on? sbx_nav_may_share, as on the server. PURE */
int ctl_nav_may_share(const char *source);

/* ---- ui_sbxnavmap.c ---- */
enum { NAV_MODE_NONE = 0, NAV_MODE_FIX /* a fix is wanted for the line */, NAV_MODE_ROUTE };
int ctl_nav_mode(const ctl *t);
/* So much of a colour, the rest is what is behind it. */
struct nk_color ctl_nav_mix(struct nk_color c, struct nk_color behind, float k);
/* In ctl_map: parts that take the mouse (before sbc_begin), the map itself (1: the mouse is
 * used, nothing else may act on it), and what is above it (after sbc_end). */
void ctl_nav_block(ctl *t, struct nk_rect map);
/* how: a click can be for a fix; or it is for something else, and only what the line would do is shown; or not even that. */
enum { NAV_MAP_NOTHING = 0, NAV_MAP_SHOWS, NAV_MAP_TAKES };
/* What the map says while a command needs a fix: what to click, in few words too, and why that cannot be done here ("" it can). */
const char *ctl_nav_banner(const ctl *t, const char **brief, const char **why);
int ctl_nav_map(ctl *t, struct nk_rect map, int how, uint64_t over);
void ctl_nav_over(ctl *t, struct nk_rect map);
int ctl_nav_esc(ctl *t);                       /* Esc: 1, something of this was closed */
/* The commands for a fix, as buttons: two rows for "direct to", then rows of two: `leg` NULL, or the leg of the plan that ends there. Returns the
 * height; draw 0: only that. */
float ctl_nav_actions(ctl *t, float x, float y, float w, const char *fix, const v2_sbx_leg *leg, int draw);

/* ---- ui_sbxalong.c ---- */
int ctl_along(ctl *t);                         /* once a frame while the form asks for a route: works it out; nav_along.is */
void ctl_along_new(ctl *t);                    /* it was sent: the next ones have other callsigns */
void ctl_along_look(ctl *t);
void ctl_along_click(ctl *t);                  /* in ctl_map */
void ctl_along_words(const char *place, char *out, size_t cap); /* "10 NM before LUMIX" */
int ctl_along_used(const ctl *t, int i, char *out, size_t cap); /* a route that was used before, the newest first: 1, or 0 */
void ctl_along_keep(ctl *t);

#endif
