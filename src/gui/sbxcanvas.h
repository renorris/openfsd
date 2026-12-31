/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's map, used by every tab: an airport true to scale, from the
 * whole region around it down to a few feet, and what a tab draws on it.
 *
 * A frame of a tab:
 *
 *     sbc_block(c, r);                  parts of the map a panel covers
 *     sbc_begin(c, ctx, area, f, scale, now, live);
 *     m = sbc_mouse_of(c);              what the mouse does on the map
 *     sbc_line / sbc_symbol / sbc_tag   in places on the plane (sbc_xy)
 *     sbc_end(c);                       draws all of it into the window
 *
 * Everything is kept as floats and drawn by one Nuklear command (Nuklear's
 * own are whole units, which would make slow aircraft and zooming jerk). The
 * list is read when the frame is rendered: the canvas has to live until then.
 *
 * The mouse: the wheel zooms about the cursor; dragging with any button moves
 * the map, the left one only if the tab did not take the press (sbc_grab). A
 * click is a press and a release at the same place.
 */
#ifndef OPENFSD_GUI_SBXCANVAS_H
#define OPENFSD_GUI_SBXCANVAS_H

#include "gui/sbxview.h"
#include "gui/widgets.h"

typedef struct sbc sbc;

sbc *sbc_new(void); /* NULL: no memory */
void sbc_free(sbc *c);

/* ---- what it shows -------------------------------------------------------------------- */

/* The one airport to draw (copied; NULL: none). Call it when the document has
 * changed, as often as an editor likes: outlines of pavement are cut into
 * triangles again only if they changed. The view stays where it is, unless it is another
 * airport than before: then all of it is shown. 0, or -1 (no memory). */
int sbc_airport(sbc *c, const sbx_apt *a);

/* Or as many as a session has. The first one that was put is the one that "" means everywhere below. As soon as there are two, the map is
 * about all of them: its plane goes along with the view, so that north is up at each; from far away each is a ring with its code; and
 * what is said of one with sbc_mark, sbc_runway and sbc_fit_airport is about the airport of sbc_about. */
/* The layout of this one (copied); NULL: only a ring, at the place of sbc_ring. gen: a number of the caller's, not 0, which
 * sbc_airport_gen gives back: to put it only when it is another one. The view stays where it is, but for the first. 0 or -1 (no memory). */
int sbc_airport_put(sbc *c, const char *icao, const sbx_apt *a, uint32_t gen);
void sbc_airport_drop(sbc *c, const char *icao);
uint32_t sbc_airport_gen(const sbc *c, const char *icao); /* 0: it is not there, or from sbc_airport */
/* How it is seen from far away: where it is, for one without a layout; what stands below its code (copied, short; NULL: there is
 * nothing to say, and a small airport is left out of a wide map; ""); how many wait there; and whether its layout is still to come.
 * Not for the only airport of a session. */
void sbc_ring(sbc *c, const char *icao, sbx_pt at, const char *below, int waiting, int hollow);
/* sbc_mark, sbc_runway, sbc_fit_airport and the names of stands, taxiways and runways are about this one. "": about the one that the map is at. */
void sbc_about(sbc *c, const char *icao);
/* The airport that the map is at, "" none. It is another one once the one before is out of the view and that one is about the middle, or the
 * middle is on an approach to it; never while a button of the mouse is down. */
const char *sbc_at(const sbc *c);
size_t sbc_airports(const sbc *c);
const char *sbc_airport_no(const sbc *c, size_t i);       /* 0 the first */
/* The copy of its layout, good until another one is put, and the ways on that: worked out when they are asked for the first time (make), which
 * takes a moment for a large airport. NULL: it has none (make 0: not yet), or it is from sbc_airport. */
const sbx_apt *sbc_apt(const sbc *c, const char *icao);
struct sbr *sbc_ways(sbc *c, const char *icao, int make);
int sbc_is_ring(const sbc *c, const char *icao);          /* it is one of several, and drawn as a ring now */
int sbc_is_drawn(const sbc *c, const char *icao);         /* it is on the map with its runways, not as a ring */
/* There are places all over the world on the map, also while the session has one airport: its plane goes along with the view, and so it can go
 * anywhere. After the airports were put. */
void sbc_everywhere(sbc *c);
/* The wheel of the mouse has brought the map closer, or farther away, in this frame: 1 and what is under the mouse, which stayed there. */
int sbc_by_wheel(const sbc *c, sbx_pt *at);
const char *sbc_ring_at(const sbc *c, float x, float y);  /* whose ring, or code, is there in the window, NULL: none */

/* What of the airport is drawn (all of it at first). */
enum {
    SBC_SHOW_PAVEMENT = 1, SBC_SHOW_RUNWAYS = 2, SBC_SHOW_TAXIWAYS = 4, SBC_SHOW_STANDS = 8, SBC_SHOW_HOLDS = 16,
    SBC_SHOW_NAMES = 32, SBC_SHOW_COAST = 64, SBC_SHOW_ALL = 127,
    SBC_SHOW_POINTS = 128, /* every point of runways and taxiways, for editing */
    /* The ground under aircraft, not a drawing to work on: calmer than they are. Names of taxiways once for each stretch;
     * stands are dots, and holding points have no names, but from near and under the mouse. */
    SBC_SHOW_QUIET = 256,
    SBC_SHOW_DETAIL = 512 /* and on that all the same: a way there, or a place on it, is being chosen */
};
void sbc_show(sbc *c, unsigned what);
/* The number at this runway's end is in this colour: somebody was told it. NULL: none is. One on the whole map. */
void sbc_runway(sbc *c, const char *name, struct nk_color col);

/* A stand or hold drawn in another colour, by its surface: taken, selected.
 * Kept until sbc_airport or sbc_mark_none. */
enum { SBC_MARK_NONE = 0, SBC_MARK_TAKEN, SBC_MARK_SELECTED, SBC_MARK_WRONG };
void sbc_mark(sbc *c, int surface, int mark);
void sbc_mark_none(sbc *c);

/* ---- the view ------------------------------------------------------------------------- */

/* A place on the plane that is drawn. It is good for this frame; keep it only for as long as sbc_plane says the same number: with several
 * airports the plane moves (in sbc_begin, sbc_look, sbc_fit_airport and so on). */
sbv_xy sbc_xy(const sbc *c, sbx_pt at);
uint32_t sbc_plane(const sbc *c);
sbx_pt sbc_pt(const sbc *c, sbv_xy at);
double sbc_dir(const sbc *c, sbx_pt at, double true_deg); /* a true heading as one on the plane */
const sbv_view *sbc_view(const sbc *c);
void sbc_look(sbc *c, sbx_pt at, double across_nm); /* the middle, and how much is seen (<= 0: as now) */
void sbc_fit_airport(sbc *c);
void sbc_fit_points(sbc *c, const sbx_pt *p, size_t n);
void sbc_step(sbc *c, int in); /* one step closer (1) or farther (-1), for keys and buttons */
/* Bring a place into view if it is not: moves the map as little as needed. */
void sbc_reveal(sbc *c, sbx_pt at, float margin);
/* The same in a third of a second, in which it can be seen where it goes. What the user does with the map ends it. */
void sbc_glide(sbc *c, sbx_pt at, float margin);
void sbc_glide_mid(sbc *c, sbx_pt at); /* and to the middle, also from where it can be seen */
int sbc_gliding(const sbc *c); /* draw on */
/* Before sbc_begin: its area is another one because something was put over a side of the map, or went. Nothing of the
 * picture moves, also when all of the airport was in view, which else is fitted to a new area. */
void sbc_keep(sbc *c);

/* ---- a frame -------------------------------------------------------------------------- */

int sbc_blocked(const sbc *c, struct nk_rect r); /* is a part that takes the mouse there? */
int sbc_covered(const sbc *c, struct nk_rect r); /* can it not be seen there? As that, but one over all of the map only takes the mouse; and the scale */
void sbc_block(sbc *c, struct nk_rect r); /* before sbc_begin, every frame */
/* now: seconds, for double clicks. live: 0 when a question or a dialog is over
 * the window: the mouse does nothing. */
void sbc_begin(sbc *c, struct nk_context *ctx, struct nk_rect area, const gui_fonts *f, float scale, double now,
               int live);
void sbc_end(sbc *c);

typedef struct {
    int over;        /* the mouse is on the map, not on something above it */
    float x, y;      /* where, in the window */
    sbv_xy at;       /* and on the plane */
    int press;       /* the left button went down on the map: sbc_grab if it is on something of yours */
    int click;       /* it was let go where it went down (x, y and at are that place) */
    int twice;       /* the second click of two */
    int menu;        /* a click of the right button */
    int drag;        /* grabbed and held; from_x, from_y where it was pressed */
    int moved;       /* ... and it has moved since: not a click any more */
    int drop;        /* grabbed and let go in this frame, after moving */
    float from_x, from_y;
    sbv_xy from;
    int shift, ctrl;
} sbc_mouse;
sbc_mouse sbc_mouse_of(const sbc *c);
/* The press belongs to the tab: the map does not move with it. */
void sbc_grab(sbc *c);

/* ---- what is under the mouse ---------------------------------------------------------- */

enum { SBC_ON_STAND = 1, SBC_ON_HOLD = 2, SBC_ON_TAXIWAY = 4, SBC_ON_RUNWAY = 8, SBC_ON_ANY = 15 };
typedef struct {
    int on;           /* SBC_ON_* */
    int surface;
    int point;        /* a point of it that is as near as `within`, or -1 */
    int seg;          /* runway, taxiway: between point seg and seg + 1 */
    double t;         /* how far along that */
    sbv_xy at;        /* the nearest place on it */
    double units;     /* how far that is on the screen; 0 on a runway's pavement */
    char icao[8];     /* whose surface it is */
} sbc_hit;
/* The best thing of an airport within so many units of (x, y): what the mouse
 * is on as it is drawn, a stand's symbol, a line; else what is nearest. So a
 * line under the mouse comes before a stand that is only near, and a runway,
 * which is the ground below, after both. A runway's number counts as that end
 * of the runway, before all else. 1, or 0. */
int sbc_pick(const sbc *c, float x, float y, double within, unsigned what, sbc_hit *out);
int sbc_pick_of(const sbc *c, const char *icao, float x, float y, double within, unsigned what, sbc_hit *out); /* of this airport alone */

/* ---- drawing on it -------------------------------------------------------------------- */

/* From the bottom up. The airport is in the first two, names and tags are above SBC_OVER. */
enum { SBC_GROUND = 0, SBC_LINES, SBC_UNDER, SBC_OVER, SBC_NAMES, SBC_TOP, SBC_LAYERS };

/* Widths in units; dash: length of a dash and of the gap, 0 a full line. Ends and corners of a wide line that is not
 * see-through are round. */
void sbc_line(sbc *c, int layer, const sbv_xy *p, size_t n, float width, float dash, struct nk_color col);
void sbc_dashed(sbc *c, int layer, const sbv_xy *p, size_t n, float width, float dash, float gap, struct nk_color col);
/* Labels go beside this line (sbv_lines_add). flight: it is what an aircraft flies, no label may lie on it. */
void sbc_beside(sbc *c, const sbv_xy *p, size_t n, float half, int flight);
/* Did one of those lines go through this part of the window, in the last frame or in this one so far? */
int sbc_line_in(const sbc *c, struct nk_rect r);
/* A band `feet` wide, never thinner than least units. */
void sbc_band(sbc *c, int layer, const sbv_xy *p, size_t n, double feet, float least, struct nk_color col);
/* Dots, rings and squares of a size on the screen (r: half of it), at a place. */
enum { SBC_DOT = 0, SBC_RING, SBC_SQUARE, SBC_BOX, SBC_DIAMOND, SBC_CROSS, SBC_TRIANGLE, SBC_HEXAGON }; /* the last two: outlines, as charts have them */
void sbc_symbol(sbc *c, int layer, sbv_xy at, int shape, float r, float width, struct nk_color col);
/* Many small ones at once, up to 5 units (r) each: rings with a width, else dots. */
void sbc_dots(sbc *c, int layer, const sbx_pt *at, size_t n, float r, float width, struct nk_color col);
/* A chart's symbol (sbxsign.h: SBN_SIGN_*): dir on the plane (sbc_dir), 0 where it does not matter. */
void sbc_sign(sbc *c, int layer, sbv_xy at, int sign, float r, double dir, float width, struct nk_color line, struct nk_color fill);
void sbc_circle(sbc *c, int layer, sbv_xy at, double feet, float width, float dash, struct nk_color col);
/* An aircraft from above: as large as it is, but at least `least` units long.
 * dir on the plane (sbc_dir). engine: 'p', 't', 'j', 'h'; edge: an outline
 * around it that keeps it readable on pavement. */
void sbc_aircraft(sbc *c, int layer, sbv_xy at, double dir, char engine, double feet, float least,
                  struct nk_color col, struct nk_color edge);
/* Text at a place in the window. */
void sbc_text(sbc *c, int layer, float x, float y, const char *z, const struct nk_user_font *f, struct nk_color col);
void sbc_fill(sbc *c, int layer, struct nk_rect r, float rounding, struct nk_color col);

/* A label placed so that it covers no other (sbv_place): around a place, gap
 * units from it. key: the same thing in every frame, not 0, below 1 << 48.
 * prio: 0..99 before those with less; the airport's own names are 10..40.
 * must: always shown, over others if there is no room (the selection). */
#define SBC_TAG_LINES 4
enum { SBC_BAR_OVER = 1, SBC_BAR_UNDER = 2 };
typedef struct {
    uint64_t key;
    int prio, must;
    sbv_xy at;
    float gap;
    const char *line[SBC_TAG_LINES]; /* copied; NULL: no more */
    struct nk_color col[SBC_TAG_LINES];
    struct nk_color back, edge;      /* a == 0: none */
    int leader;                      /* a thin line from the place to it */
    float far_out;                   /* with no room beside it, it may go so much farther away, where nothing else is */
    int below;                       /* a name of something fixed: below it first */
    /* labels without a box, as on a chart: */
    struct nk_color halo;            /* around the letters; a == 0: none */
    unsigned char bar[SBC_TAG_LINES];/* SBC_BAR_*: a line over and under the text, "at or below" and "at or above" */
    const char *tail[SBC_TAG_LINES]; /* small, behind the text of that line; copied */
    struct nk_color tail_col[SBC_TAG_LINES];
    int less;                        /* so many lines are enough when there is no room for all; 0: all or nothing */
    int stays;                       /* the mouse is on it: it stays where it is, with `less` lines if need be */
    float to_x, to_y;                /* the side where it goes first, as a direction in the window; 0 0: any */
    int small;                       /* in the small letters */
    int on_it;                       /* its middle on the place: a name that belongs on a line */
    int lines;                       /* SBV_LINES_* */
} sbc_tag_def;
void sbc_tag(sbc *c, const sbc_tag_def *t);
/* A part of the window no name or tag may cover: symbols of yours. Leave a tag's
 * gap 5 units more than its own symbol reaches. */
void sbc_avoid(sbc *c, struct nk_rect r);
/* The tag under a point of the window, as they were drawn last: its key, or 0. */
uint64_t sbc_tag_at(const sbc *c, float x, float y);

/* How many things the last frame drew, for the tests. */
typedef struct {
    size_t items, points, labels, shown;
} sbc_stats;
sbc_stats sbc_stat(const sbc *c);
/* Which map a command of a window's drawing list is, NULL: something else that is drawn by hand (sbxsign.h). */
const sbc *sbc_of(const struct nk_command_custom *k);
/* The lines of flights (sbc_beside) of the last frame, piece by piece in the window; and the tags without a box. */
void sbc_each_beside(const sbc *c, void (*fn)(void *ud, float x0, float y0, float x1, float y1), void *ud);
void sbc_each_line(const sbc *c, void (*fn)(void *ud, float x0, float y0, float x1, float y1, float width, struct nk_color col), void *ud);
void sbc_each_tag(const sbc *c, void (*fn)(void *ud, uint64_t key, struct nk_rect r, int boxed), void *ud);
void sbc_each_cover(const sbc *c, void (*fn)(void *ud, struct nk_rect r), void *ud); /* what hung over it (sbc_block), and the scale */
void sbc_each_text(const sbc *c, void (*fn)(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col),
                   void *ud);

#endif
