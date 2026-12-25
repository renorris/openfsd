/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Airport tab of the sweatbox window (sbxwin.h, docs/sweatbox-editors.md):
 * the airport builder's screen. What it does to the airport is in aptedit.h;
 * here are the bar, the tools on the map, the map itself (sbxcanvas.h) with
 * what is chosen and being drawn, and the panel at the right.
 *
 * Every part has its fixed place and size, whatever is chosen: the bar, the
 * tools, the card of the tool in use, the panel. What a panel has to say
 * changes inside it. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gui/aptedit.h"
#include "gui/airedit.h"
#include "gui/eddoc.h"
#include "gui/platform.h"
#include "gui/sbxcanvas.h"
#include "gui/sbxeds.h"
#include "gui/ui_sbxaptxp.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/native.h"

#define BAR 40.0f
#define GRAB 7.0           /* units: how far off the mouse still takes something */
#define CHECK_S 0.2        /* after the last change */
#define BEHIND_NM 20.0     /* X-Plane's airport farther away than that is another one */

enum { P_CHOSEN = 0, P_AIRPORT, P_LIST, P_PROBLEMS, PANELS };
enum { O_MORE = 1, O_CONTEXT, O_SIZE, O_USE, O_HOLD, O_HOLD_RWY, O_SHOW, O_LIST_BAR, O_ISSUE_BAR, O_FROM, O_LIBRARY };
/* fields */
enum { F_HEAD = 1 /* + ape_field */, F_NAME = 20, F_DISP0, F_DISP1, F_WIDTH, F_NOTES, F_HEADING, F_AIRLINES, F_POINT, F_PREFIX,
       F_FIRST, F_FIND, F_NEXT, F_WAY, F_SERVER, F_APT_NOTES, F_NEW_CODE, F_NEW_PLACE, F_FREQ = 40, F_MHZ = 70, F_FREQS = 25,
       F_FREQ_NEW = 96, F_MHZ_NEW };
enum { M_XPLANE = 100 }; /* of the File menu */
enum { M_EXTEND0 = 1, M_EXTEND1, M_BRANCH, M_SPLIT, M_SPLIT_NEW, M_JOIN, M_REVERSE, M_STRAIGHTEN, M_SIMPLIFY, M_CONNECT, M_DUPLICATE,
       M_DELETE, M_PARTS, M_ALL, M_FIT, M_AWAY, M_NUMBER, M_TRY };

typedef struct {
    sbw *w;
    sbc *c;
    edk k;
    edd d;
    ape e;
    int panel, wanted;       /* the panel shown; what a choice on the map brings up */
    float height[PANELS];
    float list_top;
    int list_to;             /* bring what is chosen into view in it */
    int *order;              /* the list: surfaces by kind and name */
    size_t norder;
    unsigned long ordered;   /* of this rev */
    char find[40], prefix[SBX_NAME_MAX + 1], first[8];
    char new_code[8], new_place[60];
    edk_problems problems;
    unsigned long can_of;    /* the check that `can` counts the fixes of */
    int can;
    /* what the canvas and the other tabs have */
    unsigned long shown, told;
    int marked;
    unsigned show;
    /* the checks wait until nothing changes any more */
    unsigned long seen;
    double changed_at;
    int reveal;              /* bring what is chosen into view, and in the list */
    sbx_pt menu_at;
    int looked;              /* the map was put where the airport is */
    struct nk_rect map;      /* where it is in the window */
    int follow;              /* a new airport: its first runway is brought to a good size, once */
    int drawing;             /* a new airport was begun: the map and not the page with the ways to begin */
    int freq_added;          /* the next one can be typed */
    int fitted;              /* all of the airport is shown, also when the window changes its size */
    sbv_view fit;            /* and this is how */
    /* X-Plane's data */
    sxp *xp;                 /* NULL until it is asked for */
    int xp_page;             /* it is shown instead of the map */
    unsigned long xp_rev;    /* the document when it was brought up */
    sxb behind;
    int behind_off;          /* the map does not show it */
} tab;

/* ---- small things ------------------------------------------------------------------------- */

static void words(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    gm_str_puts(&s, c);
}

static const sbx_surface *prime(const tab *t)
{
    int s = t->e.now.prime.s;
    return s >= 0 && (size_t)s < t->e.now.d.ns ? &t->e.now.d.s[s] : NULL;
}

/* What a field is about: a surface by its name, so that text that was refused
 * still belongs to it when others are added or removed. */
static unsigned long about(const tab *t, int s)
{
    unsigned long h = 2166136261ul;
    const sbx_surface *q;
    const char *z;
    int nth = 0;
    if (s < 0 || (size_t)s >= t->e.now.d.ns)
        return 0;
    q = &t->e.now.d.s[s];
    (void)ape_parts(&t->e, s, &nth);
    for (z = q->name; *z; z++)
        h = ((h ^ (unsigned char)*z) * 16777619ul) & 0xfffffffful;
    return ((h ^ (unsigned)q->kind) * 31ul + (unsigned)nth) | 1ul;
}

static int surface_of(const tab *t, unsigned long a)
{
    size_t i;
    for (i = 0; i < t->e.now.d.ns; i++)
        if (about(t, (int)i) == a)
            return (int)i;
    return -1;
}

static void number(char *out, size_t cap, double v, int decimals)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, v, decimals);
}

/* A course as controllers say it: three digits, north is 360. */
static void course3(gm_str *s, double deg)
{
    int v = (int)floor(sbx_norm360(deg) + 0.5) % 360;
    gm_str_zpad(s, (unsigned)(v == 0 ? 360 : v), 3);
    gm_str_puts(s, "\xc2\xb0");
}

static double length_of(const sbx_surface *q)
{
    double ft = 0.0;
    size_t i;
    for (i = 1; i < q->npt; i++)
        ft += sbx_dist_ft(q->pt[i - 1u], q->pt[i]);
    return ft;
}

/* "2.4W" */
static void variation(double west, char *out, size_t cap)
{
    gm_str s;
    double a = floor(fabs(west) * 10.0 + 0.5) / 10.0;
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, a, 1);
    if (a > 0.0)
        gm_str_putc(&s, west > 0.0 ? 'W' : 'E');
}

static void refuse(tab *t, struct nk_rect at, const char *why)
{
    edk_say_at(&t->k, at, why);
}

/* ---- the document -------------------------------------------------------------------------- */

static int doc_write(void *ud, buf *out) { return sbx_airport_write(&((tab *)ud)->e.now.d, out); }
static const char *doc_too_much(void *ud)
{
    return ape_fits(&((tab *)ud)->e) ? NULL : "runways and taxiways have too many points, or lie on each other. Undo what was done last.";
}
static int doc_old(void *ud, buf *out, sbx_issues *lost) { return sbx_apt_write(&((tab *)ud)->e.now.d, out, lost); }

static int doc_load(void *ud, slice text, const char *path, int saved, sbx_issues *bad, char *why, size_t cap)
{
    tab *t = ud;
    sbx_apt a;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    (void)path;
    if (sbx_airport_read(text, &a, bad, &fmt) != 0) {
        gw_copy(why, cap, bad->n > 0 ? bad->v[bad->n - 1u].text : "this is not an airport.");
        return -1;
    }
    ape_reset(&t->e, &a, saved);
    ape_set_tool(&t->e, APE_T_SELECT);
    t->looked = t->follow = 0;
    t->panel = P_CHOSEN;
    t->shown = 0;
    return 0;
}

static void doc_fresh(void *ud)
{
    tab *t = ud;
    sbx_apt a;
    sbx_apt_init(&a);
    ape_reset(&t->e, &a, 1);
    ape_set_tool(&t->e, APE_T_SELECT);
    t->looked = 0;
    t->shown = 0;
    t->drawing = t->follow = 0;
    sxb_set(&t->behind, NULL, 0);
    t->xp_page = 0;
}

static int doc_dirty(void *ud) { return ape_dirty(&((tab *)ud)->e); }
static unsigned long doc_rev(void *ud) { return ((tab *)ud)->e.now.rev; }
static void doc_saved(void *ud) { ape_mark_saved(&((tab *)ud)->e); }
static int doc_changes(void *ud) { return ape_changes(&((tab *)ud)->e); }
static const char *doc_label(void *ud, int redo) { return redo ? ape_redo_label(&((tab *)ud)->e) : ape_undo_label(&((tab *)ud)->e); }

static void doc_undo(void *ud, int redo)
{
    tab *t = ud;
    if ((redo ? ape_redo(&t->e) : ape_undo(&t->e)) == 0)
        t->reveal = 1;
}

static void doc_suggest(void *ud, char *out, size_t cap)
{
    const char *z = ((tab *)ud)->e.now.d.icao;
    gw_copy(out, cap, strcmp(z, "DFLT") == 0 ? "" : z);
}

/* The fields that are of the airport, and not of the window. */
static int ours(int id)
{
    return (id >= F_HEAD && id < F_HEAD + (int)APE_FIELDS) || (id >= F_NAME && id <= F_POINT) || id == F_APT_NOTES ||
           (id >= F_FREQ && id < F_FREQ + F_FREQS) || (id >= F_MHZ && id < F_MHZ + F_FREQS) || id == F_FREQ_NEW || id == F_MHZ_NEW;
}

static const edd_ops OPS = {"airport", "An airport", V2_SBX_F_AIRPORT, "Airports", SBW_EXT_AIRPORT, SBX_AIRPORT_EXT, ".apt",
                            doc_write, doc_old, doc_load, doc_fresh, doc_dirty, doc_rev, doc_saved, doc_changes, doc_label, doc_undo, doc_suggest, NULL,
                            ours, NULL, NULL, "Simplify the taxiways, or remove the pavement.", doc_too_much};

/* ---- fields --------------------------------------------------------------------------------- */

static int numeric(const char *text, double lo, double hi, double *v, const char *say, char *why, size_t cap)
{
    size_t n;
    while (*text == ' ')
        text++;
    for (n = strlen(text); n > 0 && text[n - 1u] == ' '; n--)
        ;
    if (slice_to_double(slice_make(text, n), v) == 0 && *v >= lo && *v <= hi)
        return 0;
    gw_copy(why, cap, say);
    return -1;
}

static int apply(void *ud, int id, unsigned long of, const char *text, int commit, char *why, size_t cap)
{
    tab *t = ud;
    ape *e = &t->e;
    double v = 0.0;
    int s = -1, rc = 0;
    if (id == F_SERVER)
        return edd_server_name(&t->d, text, commit, why, cap);
    if (id == F_FIND) {
        gw_copy(t->find, sizeof t->find, text);
        t->list_top = 0.0f;
        return 0;
    }
    if (id == F_WAY) {
        ape_route_path(e, text);
        return 0;
    }
    if (id == F_PREFIX || id == F_FIRST) {
        if (id == F_FIRST && text[0] && numeric(text, 0, 9999, &v, "A number to begin with.", why, cap) != 0)
            return -1;
        if (commit)
            gw_copy(id == F_PREFIX ? t->prefix : t->first, id == F_PREFIX ? sizeof t->prefix : sizeof t->first, text);
        return 0;
    }
    if (id == F_NEW_CODE || id == F_NEW_PLACE) {
        sbx_pt p;
        if (id == F_NEW_PLACE && text[0] && ape_parse_pt(text, &p) != 0) {
            gw_copy(why, cap, "Latitude and longitude, such as 53.42 -6.27 or N53.42 W6.27.");
            return -1;
        }
        gw_copy(id == F_NEW_CODE ? t->new_code : t->new_place, id == F_NEW_CODE ? sizeof t->new_code : sizeof t->new_place, text);
        return 0;
    }
    if (id == F_NEXT) {
        sbx_kind kind = e->tool == APE_T_TAXIWAY ? SBX_TAXIWAY : e->tool == APE_T_RUNWAY ? SBX_RUNWAY : e->tool == APE_T_HOLD ? SBX_HOLD : SBX_PARKING;
        if (text[0] && ape_name_check(e, kind, text, -1, why, cap) < 0)
            return -1;
        if (commit) {
            gw_copy(e->next[e->tool], sizeof e->next[0], text);
            if (kind == SBX_RUNWAY)
                e->numbers_auto = text[0] == '\0';
        }
        return 0;
    }
    if (id == F_XP_FIND) {
        if (commit && t->xp != NULL)
            sxp_find(t->xp, text);
        return 0;
    }
    if (id >= F_HEAD && id < F_HEAD + (int)APE_FIELDS)
        return commit ? ape_set(e, (ape_field)(id - F_HEAD), text, why, cap) : 0;
    if (id == F_APT_NOTES)
        return commit ? ape_set_notes(e, -1, text) : 0;
    if (id >= F_FREQ && id < F_FREQ + F_FREQS)
        return commit ? ape_set_freq(e, id - F_FREQ, text, NULL, why, cap) : 0;
    if (id >= F_MHZ && id < F_MHZ + F_FREQS)
        return commit ? ape_set_freq(e, id - F_MHZ, NULL, text, why, cap) : 0;
    if (id == F_FREQ_NEW) {
        if (text[strspn(text, " ")] == '\0' || !commit)
            return strlen(text) < sizeof e->now.d.freq[0].name ? 0 : ape_set_freq(e, (int)e->now.d.nfreq, text, "118", why, cap);
        words(why, cap, text, " is added with its number.", "");
        return EDK_WAITS;
    }
    if (id == F_MHZ_NEW) {
        const edk_kept *name = edk_refused(&t->k, F_FREQ_NEW, 0);
        if (!commit || text[strspn(text, " ")] == '\0')
            return 0;
        if (ape_set_freq(e, (int)e->now.d.nfreq, name != NULL ? name->text : "", text, why, cap) != 0)
            return -1;
        edk_forget(&t->k, F_FREQ_NEW, 0);
        t->freq_added = 1;
        return 0;
    }
    /* the rest is of a surface */
    s = surface_of(t, of);
    if (s < 0) {
        gw_copy(why, cap, EDK_GONE);
        return -1;
    }
    switch (id) {
    case F_NAME:
        if (!commit)
            return ape_name_check(e, e->now.d.s[s].kind, text, s, why, cap) < 0 ? -1 : 0;
        return ape_rename(e, s, text, 1, why, cap);
    case F_DISP0:
    case F_DISP1:
        if (numeric(text[0] ? text : "0", 0, 20000, &v, "Feet from the end of the pavement to the threshold.", why, cap) != 0)
            return -1;
        return commit ? ape_set_displaced(e, s, id - F_DISP0, (int)(v + 0.5), why, cap) : 0;
    case F_WIDTH:
        if (text[0] && numeric(text, 10, 500, &v, "Feet, from 10 to 500; empty when it is not known.", why, cap) != 0)
            return -1;
        return commit ? ape_set_width(e, s, v) : 0;
    case F_NOTES: return commit ? ape_set_notes(e, s, text) : 0;
    case F_HEADING:
        v = -1.0;
        if (text[0] && numeric(text, 0, 360, &v, "Degrees from 0 to 360, true; empty when it is not known.", why, cap) != 0)
            return -1;
        if (commit)
            rc = ape_set_heading(e, v < 0.0 ? v : sbx_norm360(v));
        break;
    case F_AIRLINES: return commit ? ape_set_airlines(e, text, why, cap) : 0;
    case F_POINT: {
        sbx_pt p;
        if (ape_parse_pt(text, &p) != 0) {
            gw_copy(why, cap, "Latitude and longitude, such as 53.4213 -6.2701 or N53.4213 W6.2701.");
            return -1;
        }
        if (commit)
            rc = ape_set_point(e, s, e->now.prime.p >= 0 ? e->now.prime.p : 0, p);
        break;
    }
    default: break;
    }
    return rc;
}

/* ---- what can be done ------------------------------------------------------------------------- */

static void reveal(tab *t)
{
    sbx_pt lo, hi;
    if (ape_bounds(&t->e, 0, &lo, &hi) != 0)
        return;
    sbc_reveal(t->c, lo, 60.0f);
    sbc_reveal(t->c, hi, 60.0f);
}

/* What of the map nothing is above: the tools are at the left, their card at the top. */
#define FREE_L 152.0f
#define FREE_T 100.0f
#define FREE_R 62.0f
#define FREE_B 46.0f

/* A box in the middle of that, as large as fits, but not closer than some 300 ft across. */
static void frame_box(tab *t, sbx_pt lo, sbx_pt hi)
{
    float w = t->map.w - FREE_L - FREE_R, h = t->map.h - FREE_T - FREE_B, least = t->map.w < t->map.h ? t->map.w : t->map.h;
    sbv_xy a = sbc_xy(t->c, lo), b = sbc_xy(t->c, hi), mid;
    double wide, high, ppf;
    if (w < 60.0f || h < 60.0f)
        return;
    wide = fabs(b.x - a.x) * 1.06 + 300.0;
    high = fabs(b.y - a.y) * 1.06 + 300.0;
    ppf = (double)w / wide < (double)h / high ? (double)w / wide : (double)h / high;
    mid.x = (a.x + b.x) / 2.0 - (double)(FREE_L + w / 2.0f - t->map.w / 2.0f) / ppf;
    mid.y = (a.y + b.y) / 2.0 + (double)(FREE_T + h / 2.0f - t->map.h / 2.0f) / ppf;
    sbc_look(t->c, sbc_pt(t->c, mid), (double)least / ppf / SBV_FT_PER_NM);
}

static void all_of_it(tab *t)
{
    sbx_pt lo, hi;
    if (ape_bounds(&t->e, 1, &lo, &hi) != 0)
        return;
    frame_box(t, lo, hi);
    t->fitted = 1;
}

static void look_at(tab *t, sbx_pt lo, sbx_pt hi)
{
    double pad = 0.06; /* nm: something small is seen with what is around it */
    frame_box(t, sbx_offset(sbx_offset(lo, 180.0, pad), 270.0, pad), sbx_offset(sbx_offset(hi, 0.0, pad), 90.0, pad));
    t->fitted = 0;
}

static void do_it(tab *t, int what, struct nk_rect at)
{
    ape *e = &t->e;
    int s = e->now.prime.s, p = e->now.prime.p, n;
    char why[APE_WHY];
    sbx_pt lo, hi;
    const sbx_surface *q = prime(t);
    why[0] = '\0';
    switch (what) {
    case M_EXTEND0:
    case M_EXTEND1:
        if (q != NULL)
            (void)ape_extend(e, s, what == M_EXTEND1);
        break;
    case M_BRANCH:
        if (q != NULL)
            (void)ape_branch(e, s, p >= 0 ? p : 0);
        break;
    case M_SPLIT:
    case M_SPLIT_NEW:
        if (ape_split(e, s, p, what == M_SPLIT_NEW) != 0)
            refuse(t, at, "Choose a point between the two ends of a taxiway first.");
        break;
    case M_JOIN:
        if (ape_join_lines(e, why, sizeof why) != 0)
            refuse(t, at, why);
        break;
    case M_REVERSE: (void)ape_reverse(e); break;
    case M_STRAIGHTEN:
        if (ape_straighten(e) != 0)
            refuse(t, at, "Choose three points of one line or more: those between the outer two are put in line.");
        break;
    case M_SIMPLIFY:
        if (ape_simplify(e, 3.0) != 0)
            refuse(t, at, "There is no point that could go without changing the line by more than 3 ft.");
        break;
    case M_CONNECT:
        n = ape_connect(e, q != NULL && e->now.nsel == 1 ? s : -1);
        if (n > 0) {
            char z[80];
            gm_str g;
            gm_str_init(&g, z, sizeof z);
            gm_str_u64(&g, (uint64_t)n);
            gm_str_puts(&g, n == 1 ? " point added where lines meet." : " points added where lines meet.");
            sbw_say(t->w, SBW_GOOD, z);
        } else
            refuse(t, at, "It has all the points it needs already.");
        break;
    case M_DUPLICATE: (void)ape_duplicate(e); break;
    case M_DELETE:
        if (e->ring >= 0) {
            (void)ape_drop_pavement(e, e->ring);
            break;
        }
        if (ape_delete(e) != 0)
            refuse(t, at, "Choose something first.");
        break;
    case M_PARTS: ape_select_parts(e, s); break;
    case M_ALL: ape_select_all(e); break;
    case M_FIT:
        if (ape_bounds(e, 0, &lo, &hi) == 0)
            look_at(t, lo, hi);
        else
            all_of_it(t);
        break;
    case M_AWAY:
        if (ape_face_away(e) != 0)
            refuse(t, at, "There is no taxiway near enough to tell.");
        break;
    case M_NUMBER: {
        double v = 1.0;
        if (t->first[0])
            (void)slice_to_double(slice_cstr(t->first), &v);
        if (ape_renumber(e, t->prefix, (int)v, why, sizeof why) != 0)
            refuse(t, at, why);
        break;
    }
    case M_TRY:
        if (q != NULL && q->kind == SBX_PARKING) {
            char name[SBX_NAME_MAX + 1];
            gw_copy(name, sizeof name, q->name);
            ape_route_clear(e);
            ape_set_tool(e, APE_T_ROUTE);
            (void)ape_route_from(e, name);
            edk_focus(&t->k, F_WAY);
        }
        break;
    default: break;
    }
}

/* ---- the map ------------------------------------------------------------------------------------ */

static const struct {
    const char *name, *key, *tip;
    int code;
} TOOL[APE_TOOLS] = {
    {"Select", "V", "Choose, move, turn (V)", 'V'},
    {"Taxiway", "T", "Draw a taxiway (T)", 'T'},
    {"Runway", "R", "Draw a runway: its two ends (R)", 'R'},
    {"Stand", "P", "Put parking spaces, one with each click (P)", 'P'},
    {"Hold point", "H", "Put hold points on taxiways (H)", 'H'},
    {"Try a route", "W", "See which way aircraft would taxi (W)", 'W'},
};

static double feet(const tab *t, double units) { return units / sbc_view(t->c)->ppf; }

static void line_of(tab *t, int layer, const sbx_pt *pt, size_t n, float width, float dash, struct nk_color col)
{
    sbv_xy v[64];
    size_t i = 0, k;
    while (i + 1u < n || (n == 1 && i == 0)) {
        for (k = 0; k < 64u && i + k < n; k++)
            v[k] = sbc_xy(t->c, pt[i + k]);
        sbc_line(t->c, layer, v, k, width, dash, col);
        i += k - 1u;
        if (n == 1)
            break;
    }
}

static void tag(tab *t, uint64_t key, sbx_pt at, const char *a, const char *b, struct nk_color col)
{
    sbc_tag_def g;
    memset(&g, 0, sizeof g);
    g.key = key;
    g.prio = 95;
    g.must = 1;
    g.at = sbc_xy(t->c, at);
    g.gap = 14.0f;
    g.line[0] = a;
    g.line[1] = b;
    g.col[0] = col;
    g.col[1] = GW_DIM;
    g.back = GW_CARD;
    g.edge = GW_LINE;
    sbc_tag(t->c, &g);
}

/* Which surfaces aircraft could turn to from where a click would land, in words; how many. A line that is
 * snapped to between two of its points gets one there with the click. */
static size_t meets(const tab *t, int skip, char *out, size_t cap)
{
    const ape *e = &t->e;
    ape_near n[5];
    size_t k = ape_near_at(e, e->snap.at, skip, n + 1, 4), i, from = 1, end;
    gm_str s;
    gm_str_init(&s, out, cap);
    if (e->tool == APE_T_HOLD) {
        int on = (e->snap.kind == APE_S_LINE || e->snap.kind == APE_S_POINT) && (size_t)e->snap.s < e->now.d.ns;
        gm_str_puts(&s, on ? "on " : "not on a taxiway");
        gm_str_puts(&s, on ? e->now.d.s[e->snap.s].name : "");
        return on ? 1u : 0u;
    }
    if (e->snap.kind == APE_S_LINE && e->snap.s != skip) {
        for (i = 1; i <= k && n[i].s != e->snap.s; i++)
            ;
        if (i > k) {
            n[0].s = e->snap.s;
            n[0].p = -1;
            n[0].ft = 0.0;
            from = 0;
        }
    }
    end = k + 1u;
    k = end - from;
    gm_str_puts(&s, k ? "meets " : "meets nothing within 100 ft");
    for (i = from; i < end && i < from + 4u; i++) {
        const sbx_surface *q = &e->now.d.s[n[i].s];
        gm_str_puts(&s, i > from ? ", " : "");
        gm_str_puts(&s, q->name);
        if (q->kind == SBX_RUNWAY) {
            gm_str_putc(&s, '/');
            gm_str_puts(&s, q->name2);
        }
        if (n[i].ft >= 1.0) {
            gm_str_puts(&s, " (");
            gm_str_fixed(&s, n[i].ft, 0);
            gm_str_puts(&s, " ft)");
        }
    }
    return k;
}

static int marks_any(const sbx_surface *q) { return q->kind == SBX_PARKING || q->kind == SBX_HOLD; }

static void draw_chosen(tab *t)
{
    const ape *e = &t->e;
    size_t i, k;
    int s = -1, marks = 0;
    double ppf = sbc_view(t->c)->ppf;
    for (i = 0; i < e->now.nsel; i++) {
        const ape_ref *r = &e->now.sel[i];
        const sbx_surface *q = &e->now.d.s[r->s];
        if (marks_any(q)) {
            sbc_mark(t->c, r->s, SBC_MARK_SELECTED);
            marks = 1;
            if (e->now.nsel < 400u)
                sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, q->pt[0]), SBC_RING, 9.0f, 1.5f, GW_ACCENT);
            continue;
        }
        if (r->s != s) {
            s = r->s;
            if (r->p < 0)
                line_of(t, SBC_OVER, q->pt, q->npt, 3.0f, 0.0f, GW_ACCENT);
            if (e->now.nsel < 40u || ppf > 0.05)
                for (k = 0; k < q->npt; k++) {
                    int on = ape_selected(e, s, (int)k);
                    sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, q->pt[k]), on && r->p >= 0 ? SBC_SQUARE : SBC_BOX, on && r->p >= 0 ? 5.0f : 3.5f, 1.5f,
                               GW_ACCENT);
                    if (r->p < 0 && k + 1u < q->npt && sbx_dist_ft(q->pt[k], q->pt[k + 1u]) * ppf > 44.0) { /* a point can be drawn out of here */
                        sbv_xy a = sbc_xy(t->c, q->pt[k]), b = sbc_xy(t->c, q->pt[k + 1u]);
                        a.x = (a.x + b.x) / 2.0;
                        a.y = (a.y + b.y) / 2.0;
                        sbc_symbol(t->c, SBC_OVER, a, SBC_RING, 3.0f, 1.0f, GW_ACCENT);
                    }
                }
        }
    }
    t->marked = marks;
    if (e->now.nsel == 1 && prime(t) != NULL && prime(t)->kind == SBX_PARKING) { /* its handle */
        const sbx_surface *q = prime(t);
        double turn = q->have_heading ? q->heading : 0.0;
        sbx_pt h = sbx_offset(q->pt[0], turn, APE_HANDLE * feet(t, GRAB) / SBV_FT_PER_NM);
        sbv_xy l[2];
        l[0] = sbc_xy(t->c, q->pt[0]);
        l[1] = sbc_xy(t->c, h);
        sbc_line(t->c, SBC_OVER, l, 2, 1.5f, q->have_heading ? 0.0f : 4.0f, GW_ACCENT);
        sbc_symbol(t->c, SBC_OVER, l[1], SBC_DOT, 5.0f, 1.0f, GW_ACCENT);
    }
}

static void draw_drawing(tab *t)
{
    ape *e = &t->e;
    char a[120], b[80];
    gm_str s;
    size_t i;
    double all, leg, course;
    int drawing = e->tool == APE_T_TAXIWAY || e->tool == APE_T_RUNWAY || e->tool == APE_T_HOLD, moving = e->drag == APE_D_MOVE;
    sbc_mouse m = sbc_mouse_of(t->c);
    if (e->ndraft > 0) {
        sbv_xy l[2];
        for (i = 0; i < e->ndraft; i++) {
            if (i > 0) {
                l[0] = sbc_xy(t->c, e->draft[i - 1u].at);
                l[1] = sbc_xy(t->c, e->draft[i].at);
                sbc_line(t->c, SBC_OVER, l, 2, 2.5f, 0.0f, GW_ACCENT);
            }
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, e->draft[i].at), SBC_SQUARE, 4.0f, 1.0f, GW_ACCENT);
        }
        if (m.over) {
            l[0] = sbc_xy(t->c, e->draft[e->ndraft - 1u].at);
            l[1] = sbc_xy(t->c, e->snap.at);
            sbc_line(t->c, SBC_OVER, l, 2, 2.0f, 6.0f, GW_ACCENT);
        }
    }
    if ((drawing && m.over) || (moving && e->grab.kind == APE_H_POINT && prime(t) != NULL && !marks_any(prime(t)))) {
        int skip = moving ? e->grab.s : -1;
        int joined = meets(t, skip, a, sizeof a) > 0;
        b[0] = '\0';
        if (ape_draft_measure(e, &all, &leg, &course) == 0) {
            gm_str_init(&s, b, sizeof b);
            gm_str_fixed(&s, leg, 0);
            gm_str_puts(&s, " ft at ");
            course3(&s, course);
            gm_str_puts(&s, " true, ");
            gm_str_fixed(&s, all, 0);
            gm_str_puts(&s, " ft in all");
        }
        /* the ring in which points of two lines are one intersection */
        sbc_circle(t->c, SBC_OVER, sbc_xy(t->c, e->snap.at), SBX_JOIN_FT, 1.0f, 5.0f, joined ? GW_OK : GW_FAINT);
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, e->snap.at), e->snap.kind == APE_S_NONE || e->snap.kind == APE_S_ANGLE ? SBC_DOT : SBC_DIAMOND,
                   e->snap.kind == APE_S_NONE || e->snap.kind == APE_S_ANGLE ? 3.0f : 6.0f, 1.5f, joined ? GW_OK : GW_ACCENT);
        tag(t, 2, e->snap.at, a, b[0] ? b : NULL, joined ? GW_OK : GW_TEXT);
    } else if (moving && e->grab.kind == APE_H_HEADING && prime(t) != NULL) {
        gm_str_init(&s, a, sizeof a);
        course3(&s, prime(t)->heading);
        gm_str_puts(&s, " true");
        tag(t, 3, prime(t)->pt[0], a, "Shift: steps of 15", GW_TEXT);
    } else if (e->tool == APE_T_PARKING && m.over)
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, e->snap.at), SBC_RING, 7.0f, 1.5f, GW_ACCENT);
    if (e->drag == APE_D_BOX) {
        sbv_xy l[5], p = sbc_xy(t->c, e->from), q = sbc_xy(t->c, e->to);
        l[0] = l[4] = p;
        l[1].x = q.x, l[1].y = p.y;
        l[2] = q;
        l[3].x = p.x, l[3].y = q.y;
        sbc_line(t->c, SBC_OVER, l, 5, 1.0f, 4.0f, GW_ACCENT);
    }
}

static void draw_route(tab *t)
{
    const ape_route *r = &t->e.route;
    int i;
    if (t->e.tool != APE_T_ROUTE)
        return;
    if (r->ok && r->r.npt > 1) {
        line_of(t, SBC_OVER, r->r.pt, r->r.npt, 4.0f, 0.0f, GW_OK);
        for (i = 0; i < (int)r->r.nhold; i++) {
            char z[40];
            words(z, sizeof z, "holds short of ", r->r.hold[i].name, "");
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, r->r.pt[r->r.hold[i].at]), SBC_BOX, 6.0f, 2.0f, GW_WARN);
            tag(t, 100u + (uint64_t)i, r->r.pt[r->r.hold[i].at], z, NULL, GW_WARN);
        }
    }
    if (r->have_start)
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, r->start), SBC_DOT, 6.0f, 1.0f, GW_OK);
}

/* Where lines meet, when it can be told apart. */
static void draw_joins(tab *t)
{
    ape *e = &t->e;
    size_t i;
    if (sbc_view(t->c)->ppf < 0.06 || !(t->show & SBC_SHOW_TAXIWAYS))
        return;
    ape_find_crossings(e); /* quick, also in the middle of a drag */
    for (i = 0; i < e->ncross; i++) {
        const ape_cross *x = &e->cross[i];
        sbx_pt a = e->now.d.s[x->a.s].pt[x->a.p];
        sbc_symbol(t->c, SBC_UNDER, sbc_xy(t->c, a), SBC_DOT, 3.5f, 1.0f, GW_OK);
    }
}

static int mods_of(const sbc_mouse *m) { return (m->shift ? APE_M_ADD : 0) | (m->ctrl ? APE_M_FREE : 0); }

static void context(tab *t, const sbc_mouse *m)
{
    ape *e = &t->e;
    ape_hit h = ape_hit_test(e, sbc_pt(t->c, m->at), feet(t, GRAB));
    edk_item it[16];
    size_t n = 0;
    const sbx_surface *q;
    int line, taxiway, mid;
    if (h.kind == APE_H_NONE || h.kind == APE_H_RING) {
        if (e->now.nsel == 0 && h.kind == APE_H_NONE) {
            memset(it, 0, sizeof it);
            it[0].text = "Choose everything", it[0].note = "Ctrl+A", it[0].id = M_ALL;
            it[1].text = "See all of the airport", it[1].note = "0", it[1].id = M_FIT;
            edk_menu(&t->k, O_CONTEXT, nk_rect(m->x, m->y, 1.0f, 1.0f), it, 2, 0.0f);
            return;
        }
    } else if (ape_touched(e, h.s) == 0 || (h.kind == APE_H_POINT && !ape_selected(e, h.s, h.p)))
        ape_select(e, h.s, h.kind == APE_H_POINT ? h.p : -1, 0);
    q = prime(t);
    if (q == NULL)
        return;
    t->menu_at = sbc_pt(t->c, m->at);
    line = !marks_any(q);
    taxiway = q->kind == SBX_TAXIWAY;
    mid = taxiway && e->now.prime.p > 0 && (size_t)e->now.prime.p + 1u < q->npt;
    memset(it, 0, sizeof it);
#define ITEM(z, nt, i, fl) (it[n].text = (z), it[n].note = (nt), it[n].id = (i), it[n].flags = (fl), n++)
    if (line) {
        ITEM("Go on at its first point", "", M_EXTEND0, 0);
        ITEM("Go on at its last point", "", M_EXTEND1, 0);
    }
    if (taxiway) {
        ITEM("Draw a branch from here", "", M_BRANCH, 0);
        ITEM("Split here", mid ? "" : "choose a point in it", M_SPLIT, EDK_LINE | (mid ? 0 : EDK_OFF));
        ITEM("Split here, with a new name", mid ? "" : "choose a point in it", M_SPLIT_NEW, mid ? 0 : EDK_OFF);
        ITEM("Join the two chosen", ape_selected_whole(e) == 2 ? "" : "choose two", M_JOIN, ape_selected_whole(e) == 2 ? 0 : EDK_OFF);
    }
    if (line) {
        ITEM("Connect where it meets others", "", M_CONNECT, EDK_LINE);
        ITEM("Turn its direction around", "", M_REVERSE, 0);
    }
    if (q->kind == SBX_PARKING) {
        ITEM("Turn the nose away from the taxiway", "", M_AWAY, 0);
        ITEM("Try a route from here", "", M_TRY, 0);
    }
    ITEM("Duplicate", "Ctrl+D", M_DUPLICATE, EDK_LINE);
    ITEM("See it close up", "F", M_FIT, 0);
    ITEM("Delete", "Del", M_DELETE, EDK_LINE | EDK_RISK);
#undef ITEM
    edk_menu(&t->k, O_CONTEXT, nk_rect(m->x, m->y, 1.0f, 1.0f), it, n, 0.0f);
}

static void pointer(tab *t)
{
    ape *e = &t->e;
    sbc_mouse m = sbc_mouse_of(t->c);
    sbx_pt at = sbc_pt(t->c, m.at);
    double tol = feet(t, GRAB);
    int mods = mods_of(&m), chosen = e->now.prime.s;
    if (m.press) {
        if (ape_press(e, at, tol, mods) != APE_D_PAN)
            sbc_grab(t->c);
    } else if (m.drag && m.moved)
        (void)ape_drag(e, at, tol, mods);
    else if (m.drop) {
        (void)ape_drag(e, at, tol, mods);
        ape_release(e, at, tol, mods);
    } else if (m.click) {
        ape_release(e, at, tol, mods);
        if (m.twice)
            ape_double(e, at, tol, mods);
        if (e->now.prime.s != chosen && e->now.prime.s >= 0 && t->panel != P_LIST)
            t->panel = P_CHOSEN;
        t->list_to = 1;
    } else if (e->drag != APE_D_NONE && !t->k.ctx->input.mouse.buttons[NK_BUTTON_LEFT].down) {
        (void)ape_drag(e, e->to, tol, mods); /* the map was moved, or a dialog came over it */
        ape_release(e, e->to, tol, mods);
    }
    if (m.menu)
        context(t, &m);
    if (m.over && e->drag == APE_D_NONE)
        ape_hover(e, at, tol, mods);
    else if (!m.over && e->drag == APE_D_NONE)
        e->over.kind = APE_H_NONE;
}

/* The airport on the canvas is the document's, and typing another code does not move the map. */
static void show_doc(tab *t)
{
    const sbv_view *v = sbc_view(t->c);
    double least = (double)(v->w < v->h ? v->w : v->h), nm = v->ppf > 0.0 ? least / (v->ppf * SBV_FT_PER_NM) : 0.0;
    sbx_pt mid, lo, hi;
    int was = t->looked, fit = 0;
    sbv_xy c;
    if (t->shown == t->e.now.rev && t->shown != 0)
        return;
    c.x = v->cx;
    c.y = v->cy;
    mid = sbc_pt(t->c, c);
    (void)sbc_airport(t->c, &t->e.now.d);
    if (was && nm > 0.0)
        sbc_look(t->c, mid, nm);
    else if (ape_bounds(&t->e, 1, &lo, &hi) == 0)
        fit = 1;
    t->looked = 1;
    t->shown = t->e.now.rev;
    t->marked = 0;
    if (t->follow && t->e.now.d.ns > 0) {
        t->follow = 0;
        all_of_it(t);
        t->fitted = 0;
    } else if (fit)
        all_of_it(t);
}

static void tools(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    int i;
    nk_fill_rect(k->cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 8.0f, 1.0f, GW_LINE);
    for (i = 0; i < (int)APE_TOOLS; i++) {
        struct nk_rect b = nk_rect(r.x + 4.0f, r.y + 4.0f + 31.0f * (float)i, r.w - 8.0f, 29.0f);
        int on = t->e.tool == (ape_tool)i, over = edk_over(k, b);
        if (on || over)
            nk_fill_rect(k->cv, b, 5.0f, on ? GW_ACCENT_DIM : GW_HOVER);
        edk_label(k, nk_rect(b.x + 10.0f, b.y, b.w - 32.0f, b.h), TOOL[i].name, k->f.f->ui, on || over ? GW_TEXT : GW_DIM, 0);
        edk_label(k, nk_rect(b.x + b.w - 24.0f, b.y, 15.0f, b.h), TOOL[i].key, k->f.f->small, GW_FAINT, 1);
        edk_tip(k, b, TOOL[i].tip);
        if (edk_pressed(k, b))
            ape_set_tool(&t->e, (ape_tool)i);
    }
}

/* What the tool in use needs to know, and what to do with it: always there, always the same size. */
static void card(tab *t, struct nk_rect r)
{
    static const char *const HELP[APE_TOOLS] = {
        "Click to choose, drag a chosen point or line to move it. Shift adds to the choice or draws a box; double-click a line for a new point.",
        "Click point after point; Enter or a double-click ends it. A click on another taxiway makes an intersection. Shift: steps of 15\xc2\xb0.",
        "Click one end, then the other. The number comes from the course and the variation.",
        "Each click puts a stand, numbered on from the last one. Drag one to move it, its handle to turn it.",
        "Click on a taxiway where aircraft wait. The nearest runway becomes the one it is for.",
        "Click a stand, then taxiways and the runway in the order to take them, or type the way.",
    };
    edk *k = &t->k;
    ape *e = &t->e;
    struct nk_rect a = nk_rect(r.x + 12.0f, r.y + 8.0f, r.w - 24.0f, 28.0f);
    const char *line = HELP[e->tool];
    struct nk_color col = GW_DIM;
    char z[300];
    float lx;
    nk_fill_rect(k->cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 8.0f, 1.0f, GW_LINE);
    k->about = 0;
    if (e->tool == APE_T_ROUTE) {
        edk_label(k, nk_rect(a.x, a.y, 34.0f, a.h), "From", k->f.f->ui, GW_DIM, 0);
        if (edk_drop_button(k, nk_rect(a.x + 38.0f, a.y, 106.0f, a.h), !e->route.have_start ? "a stand" : e->route.from[0] ? e->route.from : "the map",
                            EDK_PLAIN, 1, "Where the aircraft is")) {
            edk_item *it = calloc(e->now.d.ns + 1u, sizeof *it);
            size_t i, n = 0;
            for (i = 0; it != NULL && i < e->now.d.ns; i++)
                if (e->now.d.s[i].kind == SBX_PARKING) {
                    it[n].text = e->now.d.s[i].name;
                    it[n].flags = strcmp(e->route.from, e->now.d.s[i].name) == 0 ? EDK_MARK : 0;
                    it[n++].id = (int)i + 1;
                }
            if (n > 0)
                edk_menu(k, O_FROM, nk_rect(a.x + 38.0f, a.y, 106.0f, a.h), it, n, 140.0f);
            else
                refuse(t, nk_rect(a.x + 38.0f, a.y, 106.0f, a.h), "This airport has no stands yet. Click any place on a taxiway instead.");
            free(it);
        }
        edk_label(k, nk_rect(a.x + 154.0f, a.y, 28.0f, a.h), "taxi", k->f.f->ui, GW_DIM, 0);
        (void)edk_field(k, F_WAY, nk_rect(a.x + 186.0f, a.y, a.w - 186.0f - 70.0f, a.h), e->route.path, "A B 27", 0);
        if (edk_button(k, nk_rect(a.x + a.w - 62.0f, a.y, 62.0f, a.h), "Clear", EDK_PLAIN, e->route.have_start || e->route.path[0], "Begin again")) {
            edk_focus(k, 0);
            ape_route_clear(e);
        }
        if (e->route.ok) {
            gm_str s;
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, "That works: ");
            gm_str_fixed(&s, e->route.r.length_ft / SBV_FT_PER_NM, 1);
            gm_str_puts(&s, " nm, about ");
            gm_str_fixed(&s, e->route.r.length_ft / SBV_FT_PER_NM / 15.0 * 60.0, 0);
            gm_str_puts(&s, " min at 15 kt.");
            line = z;
            col = GW_OK;
        } else if (e->route.err[0]) {
            line = e->route.err;
            col = GW_ERR;
        }
    } else if (e->tool != APE_T_SELECT) {
        char next[2 * SBX_NAME_MAX + 2];
        sbx_kind kind = e->tool == APE_T_TAXIWAY ? SBX_TAXIWAY : e->tool == APE_T_HOLD ? SBX_HOLD : SBX_PARKING;
        next[0] = '\0';
        if (e->tool == APE_T_RUNWAY) {
            if (e->ndraft > 0 && e->numbers_auto)
                ape_runway_name(e, e->draft[0].at, e->snap.at, -1, next, sizeof next);
            else if (!e->numbers_auto)
                gw_copy(next, sizeof next, e->next[APE_T_RUNWAY]);
        } else if (e->tool == APE_T_TAXIWAY && e->next[APE_T_TAXIWAY][0])
            gw_copy(next, sizeof next, e->next[APE_T_TAXIWAY]);
        else
            ape_next_name(e, kind, e->next[e->tool], next);
        lx = gw_text_w(k->f.f->ui, "Next name") + 10.0f;
        edk_label(k, nk_rect(a.x, a.y, lx, a.h), "Next name", k->f.f->ui, GW_DIM, 0);
        (void)edk_field(k, F_NEXT, nk_rect(a.x + lx, a.y, 100.0f, a.h), next, "by its course", 0);
        if (e->tool == APE_T_TAXIWAY || e->tool == APE_T_RUNWAY) {
            if (edk_check(k, nk_rect(a.x + lx + 114.0f, a.y, 160.0f, a.h), "Connect crossings", e->connect,
                          "What is drawn gets a point where it crosses others, so that aircraft can turn there"))
                e->connect = !e->connect;
            if (edk_button(k, nk_rect(a.x + a.w - 70.0f, a.y, 70.0f, a.h), "Done", EDK_PRIMARY, e->ndraft > 1u, "End the line (Enter)"))
                (void)ape_finish(e);
        }
    } else {
        const sbx_surface *q = prime(t);
        int any = e->now.nsel > 0 || e->ring >= 0;
        float bw = 74.0f;
        if (e->now.nsel > 1) {
            gm_str s;
            gm_str_init(&s, z, sizeof z);
            gm_str_u64(&s, (uint64_t)e->now.nsel);
            gm_str_puts(&s, " chosen");
        } else if (q != NULL)
            ape_title(e, e->now.prime.s, z, sizeof z);
        else
            gw_copy(z, sizeof z, e->ring >= 0 ? "Pavement" : "Nothing chosen");
        edk_label(k, nk_rect(a.x, a.y, a.w - 3.0f * (bw + 6.0f), a.h), z, k->f.f->bold, any ? GW_TEXT : GW_FAINT, 0);
        if (edk_button(k, nk_rect(a.x + a.w - 3.0f * bw - 12.0f, a.y, bw, a.h), "Close up", EDK_PLAIN, q != NULL, "See it close up (F)"))
            do_it(t, M_FIT, a);
        if (edk_button(k, nk_rect(a.x + a.w - 2.0f * bw - 6.0f, a.y, bw, a.h), "Duplicate", EDK_PLAIN, ape_selected_whole(e) > 0, "Another one like it beside it (Ctrl+D)"))
            do_it(t, M_DUPLICATE, a);
        if (edk_button(k, nk_rect(a.x + a.w - bw, a.y, bw, a.h), "Delete", EDK_PLAIN, any, "Delete what is chosen (Del)"))
            do_it(t, M_DELETE, nk_rect(a.x + a.w - bw, a.y, bw, a.h));
    }
    (void)edk_wrap(k->cv, k->f.f->small, line, r.x + 12.0f, r.y + 42.0f, r.w - 24.0f, 2, col, 1);
}

static void map(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    float cw = r.w - 160.0f < 600.0f ? r.w - 160.0f : 600.0f;
    struct nk_rect tr = nk_rect(r.x + 10.0f, r.y + 10.0f, 130.0f, 8.0f + 31.0f * (float)APE_TOOLS - 2.0f),
                   cr = nk_rect(r.x + 150.0f, r.y + 10.0f, cw, 78.0f), zr = nk_rect(r.x + r.w - 54.0f, r.y + r.h - 113.0f, 44.0f, 103.0f),
                   sr = nk_rect(r.x + r.w - 140.0f, r.y + r.h - 40.0f, 78.0f, 30.0f);
    const sbv_view *v = sbc_view(t->c);
    int moved = t->fitted && (v->cx != t->fit.cx || v->cy != t->fit.cy || v->ppf != t->fit.ppf);
    int i;
    static const struct {
        const char *z, *tip;
    } Z[3] = {{"+", "Closer (+)"}, {"-", "Farther (-)"}, {"All", "All of the airport (0)"}};
    if (moved)
        t->fitted = 0;
    if (r.w != t->map.w || r.h != t->map.h) {
        t->map = r;
        if (t->fitted)
            all_of_it(t);
    }
    t->map = r;
    show_doc(t);
    if (t->marked) {
        sbc_mark_none(t->c);
        t->marked = 0;
    }
    sbc_show(t->c, t->show | SBC_SHOW_POINTS);
    sbc_block(t->c, tr);
    sbc_block(t->c, cr);
    sbc_block(t->c, zr);
    sbc_block(t->c, sr);
    sbc_begin(t->c, k->ctx, r, k->f.f, k->f.scale, k->f.now, k->f.live && !(k->mute.used));
    pointer(t);
    if (t->reveal) {
        reveal(t);
        t->reveal = 0;
    }
    show_doc(t); /* what the mouse did is on the map in the same frame */
    if (t->behind.there && !t->behind_off)
        sxb_draw(&t->behind.a, t->behind.routes, t->c, &t->e.now.d, (t->show & SBC_SHOW_NAMES) != 0);
    draw_joins(t);
    if (t->e.ndraft == 0)
        draw_chosen(t);
    draw_drawing(t);
    draw_route(t);
    if (t->fitted == 1) { /* asked for in this frame, or as it was */
        t->fit = *sbc_view(t->c);
    }
    sbc_end(t->c);
    tools(t, tr);
    card(t, cr);
    nk_fill_rect(k->cv, zr, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, zr, 8.0f, 1.0f, GW_LINE);
    for (i = 0; i < 3; i++)
        if (edk_button(k, nk_rect(zr.x + 2.0f, zr.y + 2.0f + 33.0f * (float)i, 40.0f, 33.0f), Z[i].z, EDK_QUIET, 1, Z[i].tip)) {
            if (i < 2)
                sbc_step(t->c, i == 0 ? 1 : -1);
            else
                all_of_it(t);
        }
    if (edk_drop_button(k, sr, "Show", EDK_PLAIN, 1, "What the map shows")) {
        static const struct {
            const char *z;
            unsigned bit;
        } S[] = {{"Pavement", SBC_SHOW_PAVEMENT}, {"Runways", SBC_SHOW_RUNWAYS}, {"Taxiways", SBC_SHOW_TAXIWAYS},
                 {"Stands", SBC_SHOW_STANDS}, {"Hold points", SBC_SHOW_HOLDS}, {"Names", SBC_SHOW_NAMES}, {"Coast", SBC_SHOW_COAST}};
        edk_item it[8];
        memset(it, 0, sizeof it);
        for (i = 0; i < 7; i++) {
            it[i].text = S[i].z;
            it[i].id = i + 1;
            it[i].flags = t->show & S[i].bit ? EDK_MARK : 0;
        }
        it[7].text = "X-Plane's data";
        it[7].id = 8;
        it[7].flags = EDK_LINE | (!t->behind.there ? EDK_OFF : !t->behind_off ? EDK_MARK : 0);
        it[7].note = t->behind.there ? NULL : "none behind it";
        edk_menu(k, O_SHOW, sr, it, 8, 130.0f);
    }
    i = edk_picked(k, O_SHOW);
    if (i > 0) {
        static const unsigned bit[] = {SBC_SHOW_PAVEMENT, SBC_SHOW_RUNWAYS, SBC_SHOW_TAXIWAYS, SBC_SHOW_STANDS, SBC_SHOW_HOLDS, SBC_SHOW_NAMES, SBC_SHOW_COAST};
        if (i <= 7)
            t->show ^= bit[i - 1];
        else
            t->behind_off = !t->behind_off;
    }
    i = edk_picked(k, O_CONTEXT);
    if (i > 0) {
        double x, y;
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->menu_at), &x, &y);
        do_it(t, i, nk_rect((float)x, (float)y, 1.0f, 1.0f));
    }
    i = edk_picked(k, O_FROM);
    if (i > 0 && (size_t)i <= t->e.now.d.ns) {
        (void)ape_route_from(&t->e, t->e.now.d.s[i - 1].name);
        edk_focus(k, F_WAY);
    }
}

/* ---- the panel ---------------------------------------------------------------------------------- */

/* "Notes"; with several things chosen "Notes of stand 209", for only that one is meant. */
static const char *of_one(const tab *t, const char *what, char *z, size_t cap)
{
    const sbx_surface *q = prime(t);
    if (ape_selected_whole(&t->e) < 2 || q == NULL)
        return what;
    words(z, cap, what, " of ", q->name);
    return z;
}

static void notes(tab *t, int id, const char *value)
{
    edk *k = &t->k;
    char z[80];
    edk_label(k, edk_line(k, 18.0f), id == F_NOTES ? of_one(t, "Notes", z, sizeof z) : "Notes", k->f.f->ui, GW_DIM, 0);
    (void)edk_field(k, id, edk_line(k, 76.0f), value != NULL ? value : "", "", EDK_MULTI);
}

static void fact(tab *t, const char *label, const char *value)
{
    edk *k = &t->k;
    struct nk_rect r = edk_row(k, label);
    edk_label(k, r, value, k->f.f->ui, GW_TEXT, 0);
}

static void line_facts(tab *t, const sbx_surface *q)
{
    char z[80];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_fixed(&s, length_of(q), 0);
    gm_str_puts(&s, " ft, ");
    gm_str_u64(&s, (uint64_t)q->npt);
    gm_str_puts(&s, " points");
    fact(t, "Length", z);
}

static void field_width(tab *t, const sbx_surface *q)
{
    char z[24];
    z[0] = '\0';
    if (q->width_ft > 0.0)
        number(z, sizeof z, q->width_ft, 0);
    (void)edk_field(&t->k, F_WIDTH, edk_row(&t->k, "Width, ft"), z, "not said", 0);
}

static void actions(tab *t, const int *what, const char *const *label, const int *on, const char *const *tip, int n)
{
    edk *k = &t->k;
    int i;
    for (i = 0; i < n; i += 2) {
        struct nk_rect r = edk_line(k, 28.0f);
        int j;
        for (j = i; j < i + 2 && j < n; j++) {
            struct nk_rect b = edk_part(r, j - i, 2);
            if (edk_button(k, b, label[j], EDK_PLAIN, on[j], tip[j]))
                do_it(t, what[j], b);
        }
    }
}

static void chosen_runway(tab *t, int s, const sbx_surface *q)
{
    static const char *const EXIT[] = {"Either", "Left", "Right"};
    edk *k = &t->k;
    ape *e = &t->e;
    char name[2 * SBX_NAME_MAX + 2], z[80], fits[2 * SBX_NAME_MAX + 2], b[60];
    double course = sbx_bearing(q->pt[0], q->pt[q->npt - 1u]);
    struct nk_rect r;
    int n;
    gm_str g;
    words(name, sizeof name, q->name, "/", q->name2);
    (void)edk_field(k, F_NAME, edk_row(k, "Numbers"), name, "9L/27R", 0);
    ape_runway_name(e, q->pt[0], q->pt[q->npt - 1u], s, fits, sizeof fits);
    words(z, sizeof z, "By its course: ", fits, "");
    if (edk_button(k, edk_row(k, ""), z, EDK_PLAIN, strcmp(fits, name) != 0, strcmp(fits, name) != 0 ? "Give it the numbers of its course" : "Its numbers fit its course")) {
        if (ape_rename(e, s, fits, 0, b, sizeof b) != 0)
            refuse(t, nk_rect(k->px, k->py - 34.0f, k->pw, 28.0f), b);
        return;
    }
    gm_str_init(&g, z, sizeof z);
    course3(&g, course + e->now.d.magvar);
    gm_str_puts(&g, " magnetic, ");
    course3(&g, course);
    gm_str_puts(&g, " true");
    fact(t, "Course", z);
    line_facts(t, q);
    field_width(t, q);
    edk_space(k, 4.0f);
    words(z, sizeof z, "Threshold ", q->name, "");
    number(b, sizeof b, q->displaced_ft[0], 0);
    r = edk_row(k, z);
    (void)edk_field(k, F_DISP0, edk_part(r, 0, 2), b, "0", 0);
    edk_label(k, edk_part(r, 1, 2), "ft displaced", k->f.f->ui, GW_DIM, 0);
    words(z, sizeof z, "Threshold ", q->name2, "");
    number(b, sizeof b, q->displaced_ft[1], 0);
    r = edk_row(k, z);
    (void)edk_field(k, F_DISP1, edk_part(r, 0, 2), b, "0", 0);
    edk_label(k, edk_part(r, 1, 2), "ft displaced", k->f.f->ui, GW_DIM, 0);
    words(z, sizeof z, "Landing ", q->name, "");
    r = edk_row(k, z);
    n = edk_choices(k, r, EXIT, 3, q->turnoff);
    edk_tip(k, r, "To which side aircraft leave the runway when they are not told");
    if (n >= 0) {
        (void)ape_set_turnoff(e, s, n);
        return;
    }
    {
        static const int W[] = {M_REVERSE, M_CONNECT};
        static const char *const L[] = {"Turn around", "Connect"};
        static const char *const T[] = {"The other end becomes the first one", "Add the points missing where taxiways meet it"};
        static const int on[] = {1, 1};
        actions(t, W, L, on, T, 2);
    }
    k->about = about(t, e->now.prime.s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static void chosen_taxiway(tab *t, int s, const sbx_surface *q)
{
    edk *k = &t->k;
    ape *e = &t->e;
    char z[80];
    int nth = 1, parts = ape_parts(e, s, &nth), p = e->now.prime.p, mid = p > 0 && (size_t)p + 1u < q->npt, on[10];
    struct nk_rect r;
    gm_str g;
    static const int W[] = {M_EXTEND0, M_EXTEND1, M_BRANCH, M_CONNECT, M_SPLIT, M_SPLIT_NEW, M_JOIN, M_REVERSE, M_STRAIGHTEN, M_SIMPLIFY};
    static const char *const L[] = {"Extend its start", "Extend its end", "Add a branch", "Connect", "Split at point", "Split, new name",
                                    "Join two", "Turn around", "Straighten", "Fewer points"};
    const char *T[10];
    (void)edk_field(k, F_NAME, edk_row(k, "Name"), q->name, "A", 0);
    gm_str_init(&g, z, sizeof z);
    if (parts > 1) {
        gm_str_puts(&g, "part ");
        gm_str_u64(&g, (uint64_t)nth);
        gm_str_puts(&g, " of ");
        gm_str_u64(&g, (uint64_t)parts);
    } else
        gm_str_puts(&g, "in one piece");
    r = edk_row(k, "Parts");
    edk_label(k, edk_part(r, 0, 2), z, k->f.f->ui, GW_TEXT, 0);
    if (edk_button(k, edk_part(r, 1, 2), "Choose all", EDK_PLAIN, parts > 1, parts > 1 ? "All parts of this taxiway" : "It has no other parts")) {
        ape_select_parts(e, s);
        return;
    }
    line_facts(t, q);
    field_width(t, q);
    edk_space(k, 4.0f);
    T[0] = "Go on drawing at its first point";
    T[1] = "Go on drawing at its last point";
    T[2] = "Draw another part of it, from the point that is chosen or from its start";
    T[3] = "Add the points missing where it meets others";
    T[4] = mid ? "Two parts of the same name that meet here" : "Choose a point between its ends first";
    T[5] = mid ? "The rest from here on becomes a taxiway of its own" : "Choose a point between its ends first";
    T[6] = ape_selected_whole(e) == 2 ? "The two taxiways become one line" : "Choose two taxiways first (Shift and a click)";
    T[7] = "Its last point becomes the first";
    T[8] = e->now.nsel > 2 && p >= 0 ? "The points between the outer two are put in line" : "Choose three of its points or more first";
    T[9] = "Remove points that change the line by less than 3 ft";
    on[0] = on[1] = on[2] = on[3] = on[7] = on[9] = 1;
    on[4] = on[5] = mid;
    on[6] = ape_selected_whole(e) == 2;
    on[8] = e->now.nsel > 2 && p >= 0;
    actions(t, W, L, on, T, 10);
    k->about = about(t, e->now.prime.s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static const char *const USE_NAME[] = {"Not said", "Airlines", "Cargo", "General aviation", "Military", "Helicopters"};
static const char *const SIZE_NAME[] = {"Not said", "A  very small", "B  regional", "C  A320, B738", "D  B767", "E  A330, B777", "F  A380"};
static const char *const HOLD_NAME[] = {"Not said", "For a runway", "ILS critical area", "Between taxiways"};

static void chosen_stand(tab *t, int s, const sbx_surface *q)
{
    edk *k = &t->k;
    ape *e = &t->e;
    char z[80];
    int i, many = ape_selected_whole(e) > 1, id;
    struct nk_rect r, b;
    edk_item it[8];
    if (!many)
        (void)edk_field(k, F_NAME, edk_row(k, "Name"), q->name, "101", 0);
    else {
        fact(t, "Name", "each its own");
    }
    z[0] = '\0';
    if (q->have_heading)
        number(z, sizeof z, q->heading, 0);
    r = edk_row(k, "Heading, true");
    (void)edk_field(k, F_HEADING, edk_part(r, 0, 2), z, "not said", 0);
    b = edk_part(r, 1, 2);
    if (edk_button(k, b, "Nose in", EDK_PLAIN, 1, "Turn it with the nose away from the nearest taxiway"))
        do_it(t, M_AWAY, b);
    r = edk_row(k, "Largest type");
    memset(it, 0, sizeof it);
    i = q->size >= 'A' && q->size <= 'F' ? q->size - 'A' + 1 : 0;
    if (edk_drop_button(k, r, SIZE_NAME[i], EDK_PLAIN, 1, "The largest aircraft that fits, by its ICAO code letter")) {
        for (id = 0; id < 7; id++) {
            it[id].text = SIZE_NAME[id];
            it[id].id = id + 1;
            it[id].flags = id == i ? EDK_MARK : 0;
        }
        edk_menu(k, O_SIZE, r, it, 7, r.w);
    }
    r = edk_row(k, "Used by");
    if (edk_drop_button(k, r, USE_NAME[q->use >= 0 && q->use <= 5 ? q->use : 0], EDK_PLAIN, 1, "Scenarios made by the dozen take it for those")) {
        memset(it, 0, sizeof it);
        for (id = 0; id < 6; id++) {
            it[id].text = USE_NAME[id];
            it[id].id = id + 1;
            it[id].flags = id == q->use ? EDK_MARK : 0;
        }
        edk_menu(k, O_USE, r, it, 6, r.w);
    }
    (void)edk_field(k, F_AIRLINES, edk_row(k, "Airlines"), q->airlines, "EIN,RYR", 0);
    edk_space(k, 4.0f);
    r = edk_line(k, 28.0f);
    if (edk_button(k, edk_part(r, 0, 2), "Try a route", EDK_PLAIN, !many, many ? "Choose one stand" : "See which way aircraft would taxi from here"))
        do_it(t, M_TRY, r);
    if (edk_button(k, edk_part(r, 1, 2), "Duplicate", EDK_PLAIN, 1, "The next number, beside it (Ctrl+D)"))
        do_it(t, M_DUPLICATE, r);
    edk_head(k, "Number them");
    r = edk_line(k, 28.0f);
    (void)edk_field(k, F_PREFIX, edk_part(r, 0, 3), t->prefix, "Letters", 0);
    (void)edk_field(k, F_FIRST, edk_part(r, 1, 3), t->first, "From 1", 0);
    b = edk_part(r, 2, 3);
    if (edk_button(k, b, "Number", EDK_PLAIN, many, many ? "Names of these letters and a number, along their row" : "Choose several stands first"))
        do_it(t, M_NUMBER, b);
    k->about = about(t, s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static void runway_menu(tab *t, int owner, struct nk_rect r, const char *now)
{
    edk_item it[64];
    size_t i, n = 0;
    memset(it, 0, sizeof it);
    it[n].text = "None", it[n].id = 1, it[n++].flags = now[0] ? 0 : EDK_MARK;
    for (i = 0; i < t->e.now.d.ns && n + 2u < 64u; i++) {
        const sbx_surface *q = &t->e.now.d.s[i];
        int end;
        for (end = 0; q->kind == SBX_RUNWAY && end < 2; end++) {
            it[n].text = end ? q->name2 : q->name;
            it[n].id = 2 + (int)i * 2 + end;
            it[n].flags = strcmp(now, it[n].text) == 0 ? EDK_MARK : 0;
            n++;
        }
    }
    edk_menu(&t->k, owner, r, it, n, r.w);
}

static void chosen_hold(tab *t, int s, const sbx_surface *q)
{
    edk *k = &t->k;
    edk_item it[4];
    struct nk_rect r;
    int i;
    (void)s;
    if (ape_selected_whole(&t->e) < 2)
        (void)edk_field(k, F_NAME, edk_row(k, "Name"), q->name, "A1", 0);
    else
        fact(t, "Name", "each its own");
    r = edk_row(k, "Kind");
    if (edk_drop_button(k, r, HOLD_NAME[q->hold >= 0 && q->hold <= 3 ? q->hold : 0], EDK_PLAIN, 1, NULL)) {
        memset(it, 0, sizeof it);
        for (i = 0; i < 4; i++) {
            it[i].text = HOLD_NAME[i];
            it[i].id = i + 1;
            it[i].flags = i == q->hold ? EDK_MARK : 0;
        }
        edk_menu(k, O_HOLD, r, it, 4, r.w);
    }
    r = edk_row(k, "Runway");
    if (edk_drop_button(k, r, q->hold_runway[0] ? q->hold_runway : "None", EDK_PLAIN, 1,
                        "Aircraft told to hold short of this runway stop here when they come along the taxiway it is on"))
        runway_menu(t, O_HOLD_RWY, r, q->hold_runway);
    k->about = about(t, s);
    notes(t, F_NOTES, q->lead);
}

static void picks(tab *t)
{
    edk *k = &t->k;
    ape *e = &t->e;
    const sbx_surface *q = prime(t);
    struct nk_rect at = nk_rect(k->px, k->p0, k->pw, 20.0f);
    char why[APE_WHY];
    int id = edk_picked(k, O_SIZE);
    if (id > 0)
        (void)ape_set_size(e, id == 1 ? 0 : (char)('A' + id - 2));
    id = edk_picked(k, O_USE);
    if (id > 0)
        (void)ape_set_use(e, id - 1);
    id = edk_picked(k, O_HOLD);
    if (id > 0 && q != NULL && ape_set_hold(e, id - 1, q->hold_runway, why, sizeof why) != 0)
        refuse(t, at, why);
    id = edk_picked(k, O_HOLD_RWY);
    if (id > 0 && q != NULL) {
        size_t i = (size_t)(id - 2) / 2u;
        const char *name = id == 1 || i >= e->now.d.ns ? "" : (id - 2) % 2 ? e->now.d.s[i].name2 : e->now.d.s[i].name;
        if (ape_set_hold(e, name[0] && q->hold == 0 ? SBX_HOLD_RUNWAY : q->hold, name, why, sizeof why) != 0)
            refuse(t, at, why);
    }
}

static void panel_chosen(tab *t)
{
    edk *k = &t->k;
    ape *e = &t->e;
    const sbx_surface *q;
    char z[80];
    int s = e->now.prime.s;
    picks(t);
    q = prime(t);
    if (e->ring >= 0) {
        edk_head(k, "Pavement");
        edk_words(k, "Only drawn: aircraft follow the lines of runways and taxiways, not the pavement. Without it the file is smaller.", GW_DIM, 0);
        if (edk_button(k, edk_line(k, 28.0f), "Remove this piece", EDK_PLAIN, 1, NULL))
            (void)ape_drop_pavement(e, e->ring);
        return;
    }
    if (q == NULL) {
        edk_head(k, "Nothing is chosen");
        edk_words(k, "Click a runway, a taxiway or a stand on the map to see and change what is known about it.", GW_DIM, 0);
        edk_words(k, "With Shift a click adds to the choice, and dragging draws a box around several things.", GW_DIM, 0);
        edk_words(k, "The right button has what can be done with a thing where it is.", GW_DIM, 0);
        return;
    }
    k->about = about(t, s);
    ape_title(e, s, z, sizeof z);
    if (ape_selected_whole(e) > 1) {
        size_t i, alike = 0, all = ape_selected_whole(e);
        gm_str g;
        for (i = 0; i < e->now.nsel; i++)
            alike += e->now.sel[i].p < 0 && e->now.d.s[e->now.sel[i].s].kind == q->kind;
        gm_str_init(&g, z, sizeof z);
        gm_str_u64(&g, (uint64_t)all);
        gm_str_puts(&g, alike < all ? " things" : q->kind == SBX_RUNWAY ? " runways" : q->kind == SBX_TAXIWAY ? " taxiways" : q->kind == SBX_PARKING ? " stands" : " hold points");
        gm_str_puts(&g, marks_any(q) ? "" : ". Here is ");
        gm_str_puts(&g, marks_any(q) ? "" : q->name);
    }
    edk_head(k, z);
    if (q->kind == SBX_RUNWAY)
        chosen_runway(t, s, q);
    else if (q->kind == SBX_TAXIWAY)
        chosen_taxiway(t, s, q);
    else if (q->kind == SBX_PARKING)
        chosen_stand(t, s, q);
    else
        chosen_hold(t, s, q);
    q = prime(t);
    if (q == NULL)
        return;
    { /* the place of the point that is chosen, or of a stand */
        int p = e->now.prime.p >= 0 ? e->now.prime.p : marks_any(q) || q->npt == 0 ? 0 : -1;
        k->about = about(t, e->now.prime.s);
        edk_head(k, of_one(t, "Place", z, sizeof z));
        z[0] = '\0';
        if (p >= 0 && (size_t)p < q->npt)
            ape_put_pt(q->pt[p], z, sizeof z);
        if (p >= 0)
            (void)edk_field(k, F_POINT, edk_line(k, 28.0f), z, "", EDK_MONO);
        else
            edk_label(k, edk_line(k, 28.0f), "Choose one of its points to see where it is.", k->f.f->small, GW_DIM, 0);
    }
}

static void head_field(tab *t, ape_field f, const char *label, const char *hint, const char *unit)
{
    char z[SBX_AIRLINES_MAX + 1];
    struct nk_rect r = edk_row(&t->k, label);
    ape_get(&t->e, f, z, sizeof z);
    if (unit != NULL) {
        (void)edk_field(&t->k, F_HEAD + (int)f, edk_part(r, 0, 2), z, hint, 0);
        edk_label(&t->k, edk_part(r, 1, 2), unit, t->k.f.f->ui, GW_DIM, 0);
    } else
        (void)edk_field(&t->k, F_HEAD + (int)f, r, z, hint, 0);
}

static void panel_airport(tab *t)
{
    edk *k = &t->k;
    ape *e = &t->e;
    char z[120], y[24];
    double west;
    size_t i;
    int n;
    gm_str g;
    struct nk_rect r;
    k->about = 0;
    edk_head(k, "Airport");
    head_field(t, APE_F_ICAO, "Code", "EIDW", NULL);
    head_field(t, APE_F_NAME, "Name", "Dublin", NULL);
    head_field(t, APE_F_FIELD, "Elevation", "0", "ft");
    head_field(t, APE_F_REGISTRATION, "Registration", "EI", "of aircraft here");
    edk_head(k, "Magnetic variation");
    head_field(t, APE_F_MAGVAR, "Variation", "2.4W", NULL);
    if (ape_model_variation(e, &west) == 0) {
        double off = fabs(west - e->now.d.magvar);
        variation(west, y, sizeof y);
        words(z, sizeof z, "Use ", y, " (model)");
        if (edk_button(k, edk_row(k, ""), z, off > 1.0 ? EDK_PRIMARY : EDK_PLAIN, off >= 0.05,
                       off >= 0.05 ? "What the World Magnetic Model has for this place" : "It is what the World Magnetic Model has for this place"))
            (void)ape_set_magvar(e, west);
    } else
        (void)edk_button(k, edk_row(k, ""), "Use the magnetic model", EDK_PLAIN, 0, "Draw something first: it depends on the place");
    edk_words(k, "W: the compass needle points west of true north there, and headings on the compass are larger than true ones. In Ireland it is W, in most of "
                 "Florida too; in California it is E.", GW_DIM, 0);
    edk_head(k, "Flying here");
    head_field(t, APE_F_PATTERN, "Pattern", "1200", "ft MSL");
    head_field(t, APE_F_PATTERN_NM, "Its size", "1", "nm away");
    head_field(t, APE_F_JETS, "Jets climb to", "5000", "ft after take-off");
    head_field(t, APE_F_PROPS, "Others climb to", "3000", "ft after take-off");
    head_field(t, APE_F_AIR_JETS, "Airlines, jets", "EIN,RYR", NULL);
    head_field(t, APE_F_AIR_PROPS, "Turboprops", "EAI", NULL);
    edk_head(k, "Frequencies");
    for (i = 0; i < e->now.d.nfreq && i < (size_t)F_FREQS; i++) {
        r = edk_line(k, 28.0f);
        (void)edk_field(k, F_FREQ + (int)i, nk_rect(r.x, r.y, r.w - 116.0f, r.h), e->now.d.freq[i].name, "Name", 0);
        number(z, sizeof z, (double)e->now.d.freq[i].khz / 1000.0, 3);
        (void)edk_field(k, F_MHZ + (int)i, nk_rect(r.x + r.w - 110.0f, r.y, 78.0f, r.h), z, "118.600", 0);
        if (edk_button(k, nk_rect(r.x + r.w - 26.0f, r.y, 26.0f, r.h), "x", EDK_QUIET, 1, "Remove it")) {
            for (n = 0; n < F_FREQS; n++) { /* what was refused is of rows that move up now */
                edk_forget(k, F_FREQ + n, 0);
                edk_forget(k, F_MHZ + n, 0);
            }
            (void)ape_drop_freq(e, (int)i);
            break;
        }
    }
    if (e->now.d.nfreq < sizeof e->now.d.freq / sizeof e->now.d.freq[0]) {
        r = edk_line(k, 28.0f);
        if (t->freq_added)
            edk_focus(k, F_FREQ_NEW);
        (void)edk_field(k, F_FREQ_NEW, nk_rect(r.x, r.y, r.w - 116.0f, r.h), "", "Add: Tower", 0);
        (void)edk_field(k, F_MHZ_NEW, nk_rect(r.x + r.w - 110.0f, r.y, 78.0f, r.h), "", "118.600", 0);
    }
    t->freq_added = 0;
    edd_server(&t->d, F_SERVER);
    edk_head(k, "Pavement");
    gm_str_init(&g, z, sizeof z);
    gm_str_u64(&g, (uint64_t)e->now.d.nring);
    gm_str_puts(&g, e->now.d.nring == 1 ? " outline" : " outlines");
    r = edk_line(k, 28.0f);
    edk_label(k, edk_part(r, 0, 2), e->now.d.nring ? z : "None", k->f.f->ui, GW_TEXT, 0);
    if (edk_button(k, edk_part(r, 1, 2), "Remove all", EDK_PLAIN, e->now.d.nring > 0, "It is only drawn; aircraft do not need it"))
        (void)ape_drop_pavement(e, -1);
    if (edk_check(k, edk_line(k, 24.0f), "Pavement can be chosen on the map", e->pave_open, "To remove single pieces. Off, a click goes through it"))
        e->pave_open = !e->pave_open;
    notes(t, F_APT_NOTES, e->now.d.lead);
}

static int listed(const tab *t, size_t i, const char *want)
{
    const sbx_surface *q = &t->e.now.d.s[i];
    char z[80];
    if (want[0] == '\0')
        return 1;
    words(z, sizeof z, ape_kind_name(q->kind), " ", q->name);
    if (q->name2[0]) {
        size_t n = strlen(z);
        words(z + n, sizeof z - n, "/", q->name2, "");
    }
    return fl_has(z, want);
}

static const tab *sorting; /* qsort has no argument for it; one thread, one list at a time */

static int kind_rank(sbx_kind k) { return k == SBX_RUNWAY ? 0 : k == SBX_TAXIWAY ? 1 : k == SBX_PARKING ? 2 : 3; }

static int by_name(const void *a, const void *b)
{
    int i = *(const int *)a, j = *(const int *)b, c;
    const sbx_surface *p = &sorting->e.now.d.s[i], *q = &sorting->e.now.d.s[j];
    c = kind_rank(p->kind) - kind_rank(q->kind);
    if (c == 0)
        c = aed_natural(p->name, q->name);
    return c != 0 ? c : i - j;
}

static void sort_list(tab *t)
{
    size_t n = t->e.now.d.ns, i;
    int *v;
    if (t->ordered == t->e.now.rev && t->norder == n)
        return;
    t->norder = 0;
    v = realloc(t->order, (n + 1u) * sizeof *v);
    if (v == NULL)
        return;
    t->order = v;
    for (i = 0; i < n; i++)
        v[i] = (int)i;
    sorting = t;
    if (n > 1u)
        qsort(v, n, sizeof *v, by_name);
    t->norder = n;
    t->ordered = t->e.now.rev;
}

/* A click with Shift: everything between what was chosen last and this one, as the list has it. */
static void choose_between(tab *t, const char *want, int to)
{
    size_t i, a = t->norder, b = t->norder;
    for (i = 0; i < t->norder; i++) {
        a = t->order[i] == t->e.now.prime.s ? i : a;
        b = t->order[i] == to ? i : b;
    }
    if (a >= t->norder || b >= t->norder) {
        ape_select(&t->e, to, -1, 0);
        return;
    }
    for (i = a;;) {
        if (listed(t, (size_t)t->order[i], want) && !ape_selected(&t->e, t->order[i], -1))
            ape_select(&t->e, t->order[i], -1, 1);
        if (i == b)
            break;
        i = a < b ? i + 1u : i - 1u;
    }
}

static void panel_list(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    ape *e = &t->e;
    static const char *const HEAD[] = {"Runways", "Taxiways", "Stands", "Hold points"};
    const char *want = edk_typing(k, F_FIND) != NULL ? edk_typing(k, F_FIND) : t->find;
    struct nk_rect list = nk_rect(r.x, r.y + 44.0f, r.w, r.h - 44.0f), clip = k->cv->clip;
    float y = list.y - t->list_top, all = 0.0f;
    int g, reveal_it = t->reveal || t->list_to, seen_any = 0;
    t->list_to = 0;
    sort_list(t);
    k->about = 0;
    (void)edk_field(k, F_FIND, nk_rect(r.x + 14.0f, r.y + 8.0f, r.w - 28.0f, 28.0f), t->find, "Find by name", 0);
    if (edk_over(k, list)) {
        t->list_top -= k->ctx->input.mouse.scroll_delta.y * 48.0f;
        k->ctx->input.mouse.scroll_delta.y = 0.0f;
    }
    nk_push_scissor(k->cv, list);
    for (g = 0; g < 4; g++) {
        size_t i, n = 0;
        char z[80];
        gm_str s;
        for (i = 0; i < t->norder; i++)
            n += kind_rank(e->now.d.s[i].kind) == g && listed(t, i, want);
        if (n == 0)
            continue;
        seen_any = 1;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, HEAD[g]);
        gm_str_puts(&s, "  ");
        gm_str_u64(&s, (uint64_t)n);
        edk_label(k, nk_rect(r.x + 14.0f, y + all, r.w - 40.0f, 28.0f), z, k->f.f->bold, GW_TEXT, 0);
        all += 28.0f;
        for (i = 0; i < t->norder; i++) {
            int si = t->order[i];
            const sbx_surface *q = &e->now.d.s[si];
            struct nk_rect b = nk_rect(r.x + 8.0f, y + all, r.w - 26.0f, 24.0f);
            int on, parts, nth = 1;
            if (kind_rank(q->kind) != g || !listed(t, (size_t)si, want))
                continue;
            all += 24.0f;
            on = ape_touched(e, si);
            if (on && si == e->now.prime.s && reveal_it) {
                float at = b.y - list.y + t->list_top;
                t->list_top = at < t->list_top ? at : at + 24.0f > t->list_top + list.h ? at + 24.0f - list.h : t->list_top;
            }
            if (b.y + b.h < list.y || b.y > list.y + list.h)
                continue;
            if (on || edk_over(k, b))
                nk_fill_rect(k->cv, b, 4.0f, on ? GW_ACCENT_DIM : GW_HOVER);
            words(z, sizeof z, q->name, q->name2[0] ? "/" : "", q->name2);
            edk_label(k, nk_rect(b.x + 14.0f, b.y, 110.0f, b.h), z, k->f.f->ui, GW_TEXT, 0);
            gm_str_init(&s, z, sizeof z);
            parts = q->kind == SBX_TAXIWAY ? ape_parts(e, si, &nth) : 1;
            if (parts > 1) {
                gm_str_puts(&s, "part ");
                gm_str_u64(&s, (uint64_t)nth);
                gm_str_puts(&s, " of ");
                gm_str_u64(&s, (uint64_t)parts);
                gm_str_puts(&s, ",  ");
            }
            if (q->kind == SBX_RUNWAY || q->kind == SBX_TAXIWAY) {
                gm_str_fixed(&s, length_of(q), 0);
                gm_str_puts(&s, " ft");
            } else if (q->kind == SBX_PARKING)
                gm_str_puts(&s, q->airlines[0] ? q->airlines : q->use ? USE_NAME[q->use] : "");
            else
                gm_str_puts(&s, q->hold_runway);
            edk_label(k, nk_rect(b.x + 130.0f, b.y, b.w - 140.0f, b.h), z, k->f.f->small, GW_DIM, 1);
            if (edk_pressed(k, b)) {
                if (k->ctx->input.keyboard.keys[NK_KEY_SHIFT].down && e->now.prime.s >= 0)
                    choose_between(t, want, si);
                else
                    ape_select(e, si, -1, k->ctx->input.keyboard.keys[NK_KEY_CTRL].down != 0);
                reveal(t);
            }
        }
        all += 6.0f;
    }
    if (!seen_any)
        edk_label(k, nk_rect(r.x + 14.0f, list.y + 4.0f, r.w - 28.0f, 24.0f), want[0] ? "Nothing is called that." : "Nothing is drawn yet.", k->f.f->ui, GW_DIM, 0);
    edk_scroll(k, O_LIST_BAR, nk_rect(r.x + r.w - 10.0f, list.y, 9.0f, list.h), 0, all + 8.0f, list.h, &t->list_top);
    nk_push_scissor(k->cv, clip);
}

static int fix_label(void *ud, const sbx_issue *i, char *label, size_t cap) { return ape_fix_label(&((tab *)ud)->e, i, label, cap); }

static void panel_problems(tab *t, struct nk_rect r)
{
    ape *e = &t->e;
    size_t which = 0, i;
    int did;
    char z[80];
    if (t->can_of != e->checked) { /* how many "Fix all" would do: once for each check */
        t->can_of = e->checked;
        t->can = 0;
        for (i = 0; i < e->issues.n; i++)
            t->can += e->issues.v[i].code != SBX_I_FAR_AWAY && ape_fix_label(e, &e->issues.v[i], z, sizeof z) == APE_FIX_DO;
    }
    did = edk_issues(&t->k, O_ISSUE_BAR, r, &t->problems, &e->issues, t->can, &which);
    if (did == EDK_FIX_ALL || did == EDK_FIX_KIND) {
        size_t had = e->issues.n;
        int n = did == EDK_FIX_ALL ? ape_fix_all(e) : ape_fix_kind(e, e->issues.v[which].code);
        gm_str s;
        ape_check(e);
        n = n <= 0 ? n : had > e->issues.n ? (int)(had - e->issues.n) : 1; /* a point can settle several */
        gm_str_init(&s, z, sizeof z);
        gm_str_u64(&s, (uint64_t)(n > 0 ? n : 0));
        gm_str_puts(&s, n == 1 ? " problem fixed." : " problems fixed.");
        sbw_say(t->w, n > 0 ? SBW_GOOD : SBW_NOTE, z);
    } else if (did == EDK_FIX || did == EDK_SHOW) {
        sbx_issue x = e->issues.v[which];
        sbx_pt lo, hi;
        if (did == EDK_FIX) {
            int rc = ape_fix(e, &x);
            if (rc < 0)
                sbw_say(t->w, SBW_WARN, "That problem is gone already, or it cannot be fixed this way.");
            else if (rc == 1 && x.surface < 0) {
                t->panel = P_AIRPORT;
                if (x.code == SBX_I_ICAO)
                    sbw_focus(t->w, F_HEAD + (int)APE_F_ICAO, 1);
            }
        }
        if (x.surface >= 0 && (size_t)x.surface < e->now.d.ns) {
            const sbx_surface *q = &e->now.d.s[x.surface];
            if (did == EDK_SHOW)
                ape_select(e, x.surface, x.point >= 0 && !marks_any(q) && (size_t)x.point < q->npt ? x.point : -1, 0);
            if (x.point >= 0 && (size_t)x.point < q->npt)
                lo = hi = q->pt[x.point];
            else if (ape_bounds_of(e, x.surface, &lo, &hi) != 0)
                return;
            look_at(t, lo, hi);
        } else if (did == EDK_SHOW)
            t->panel = P_AIRPORT;
    }
}

static void panel(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    static const char *const NAME[PANELS] = {"Chosen", "Airport", "List", "Problems"};
    struct nk_rect in = nk_rect(r.x + 1.0f, r.y + 38.0f, r.w - 1.0f, r.h - 38.0f);
    struct nk_color dot[PANELS];
    int i;
    memset(dot, 0, sizeof dot);
    if (t->e.issues.n > 0)
        dot[P_PROBLEMS] = t->e.issues.errors ? GW_ERR : GW_WARN;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x + 0.5f, r.y, r.x + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    nk_stroke_line(k->cv, r.x, r.y + 37.5f, r.x + r.w, r.y + 37.5f, 1.0f, GW_LINE);
    i = edk_tabs(k, nk_rect(r.x + 4.0f, r.y, r.w - 8.0f, 38.0f), NAME, dot, PANELS, t->panel);
    if (i >= 0) {
        t->panel = i;
        t->list_to = i == P_LIST;
    }
    if (t->panel == P_LIST) {
        panel_list(t, in);
        return;
    }
    if (t->panel == P_PROBLEMS) {
        panel_problems(t, in);
        return;
    }
    if (edk_panel(k, t->panel == P_CHOSEN ? "apt-chosen" : "apt-head", in, &t->height[t->panel])) {
        if (t->panel == P_CHOSEN)
            panel_chosen(t);
        else
            panel_airport(t);
        edk_panel_end(k);
    }
}

/* ---- how to begin -------------------------------------------------------------------------------- */

static void begin_empty(void *ud)
{
    tab *t = ud;
    sbx_pt p;
    char why[APE_WHY];
    sbx_apt a;
    if (ape_parse_pt(t->new_place, &p) != 0)
        return;
    doc_fresh(t);
    edd_made(&t->d);
    sbx_apt_init(&a);
    a.magvar = floor(sbx_magvar_west(p.lat, p.lon, 0.0, APE_MODEL_YEAR) * 10.0 + 0.5) / 10.0;
    if (t->new_code[0] && ape_set(&t->e, APE_F_ICAO, t->new_code, why, sizeof why) == 0)
        gw_copy(a.icao, sizeof a.icao, t->e.now.d.icao); /* as the editor writes it */
    ape_reset(&t->e, &a, 1); /* so far there is nothing to lose, or to undo */
    (void)sbc_airport(t->c, NULL); /* the map of the airport before ends */
    sbc_look(t->c, p, 3.0);
    t->looked = 1;
    t->fitted = 0;
    t->drawing = t->follow = 1;
    t->panel = P_CHOSEN;
    ape_set_tool(&t->e, APE_T_RUNWAY);
}

static void ask_open(void *ud, const char *path)
{
    if (path != NULL)
        sbw_open(((tab *)ud)->w, path);
}

/* ---- X-Plane's data ------------------------------------------------------------------------------------ */

static void xplane(tab *t)
{
    if (t->xp == NULL)
        t->xp = sxp_new(t->w, &t->k);
    if (t->xp == NULL) {
        sbw_say(t->w, SBW_ERROR, "Out of memory.");
        return;
    }
    (void)edk_flush(&t->k);
    (void)ape_cancel(&t->e); /* a line that is being drawn */
    sxp_show(t->xp);
    t->xp_page = 1;
    t->xp_rev = t->e.now.rev;
}

/* The airport found takes the place of the one that is open. */
static void xp_use(void *ud)
{
    tab *t = ud;
    sbx_apt a;
    aptdat_airport raw;
    char z[160];
    if (t->xp == NULL || sxp_made(t->xp) == NULL || xpd_take(sxp_data(t->xp), &a, &raw) != 0)
        return;
    doc_fresh(t);
    words(z, sizeof z, a.icao[0] ? a.icao : raw.info.id, " of X-Plane's data is here to be edited. It is not saved yet.", "");
    ape_reset(&t->e, &a, 0);
    edd_made(&t->d);
    sxb_set(&t->behind, &raw, 0);
    t->behind_off = 0;
    t->panel = P_CHOSEN;
    sbw_say(t->w, SBW_GOOD, z);
}

static void xp_behind(tab *t)
{
    aptdat_airport raw;
    char z[160];
    if (xpd_take(sxp_data(t->xp), NULL, &raw) != 0)
        return;
    words(z, sizeof z, "What X-Plane has of ", raw.info.icao[0] ? raw.info.icao : raw.info.id, " is behind the airport now. \"Show\" on the map hides it.");
    sxb_set(&t->behind, &raw, 1);
    t->behind_off = 0;
    t->xp_page = 0;
    all_of_it(t);
    sbw_say(t->w, SBW_GOOD, z);
}

/* Why the airport found cannot go behind the one that is open; "" when it can. */
static void xp_why_not(tab *t, char *out, size_t cap)
{
    const xpd_result *m = sxp_made(t->xp);
    sbx_pt lo, hi, here, there;
    double nm;
    gm_str s;
    out[0] = '\0';
    if (!t->d.open || (ape_blank(&t->e) && !t->drawing)) {
        gw_copy(out, cap, "This is for an airport that is open already, or begun: there is none");
        return;
    }
    if (m == NULL || !m->have_raw)
        return;
    if (ape_bounds(&t->e, 1, &lo, &hi) == 0) {
        here.lat = (lo.lat + hi.lat) / 2.0;
        here.lon = (lo.lon + hi.lon) / 2.0;
    } else { /* nothing is drawn yet: where the map is */
        sbv_xy c;
        c.x = sbc_view(t->c)->cx;
        c.y = sbc_view(t->c)->cy;
        here = sbc_pt(t->c, c);
    }
    there.lat = (double)m->raw.info.lat;
    there.lon = (double)m->raw.info.lon;
    nm = sbx_dist_nm(here, there);
    if (nm <= BEHIND_NM)
        return;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, "It is ");
    gm_str_fixed(&s, nm, 0);
    gm_str_puts(&s, " nm from the airport that is open");
}

static void xp_page(tab *t, struct nk_rect r)
{
    char why[120];
    int did;
    xp_why_not(t, why, sizeof why);
    did = sxp_page(t->xp, r, why[0] ? why : NULL);
    if (did == SXP_BACK)
        t->xp_page = 0;
    else if (did == SXP_USE)
        edd_then(&t->d, xp_use);
    else if (did == SXP_BEHIND)
        xp_behind(t);
    if (!t->xp_page)
        edk_focus(&t->k, 0);
}

static void begin(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    float w = 560.0f, x = (float)(int)(r.x + (r.w - w) / 2.0f), y = r.y + 40.0f;
    struct nk_rect b;
    int lib = edd_has_library(&t->d), can;
    sbx_pt p;
    k->about = 0;
    gw_text(k->cv, x, y, "Begin with an airport", k->f.f->title, GW_TEXT);
    y += 40.0f;
    b = nk_rect(x, y, w, 92.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), "A file", k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), "openfsd's own (.airport.json) or TWRTrainer's (.apt). You can also drop it on this window.", k->f.f->small, GW_DIM, 0);
    if (edk_button(k, nk_rect(b.x + 16.0f, b.y + 56.0f, 130.0f, 28.0f), "Open a file", EDK_PRIMARY, 1, "Open an airport (Ctrl+O)")) {
        filebox_ask a;
        memset(&a, 0, sizeof a);
        a.title = "Open an airport";
        a.what = "Airports";
        a.exts = SBW_EXT_AIRPORT;
        a.done = ask_open;
        a.ud = t;
        sbw_file(t->w, &a);
    }
    if (edk_drop_button(k, nk_rect(b.x + 154.0f, b.y + 56.0f, 160.0f, 28.0f), "From the server", EDK_PLAIN, lib,
                        lib ? "The airports in the server's library" : sbw_can_send(t->w) ? "The server has no airports yet" : "This window has no connection to a server"))
        edd_library(&t->d, nk_rect(b.x + 154.0f, b.y + 56.0f, 160.0f, 28.0f));
    y += 104.0f;
    b = nk_rect(x, y, w, 92.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), "X-Plane's data", k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), "An airport of the X-Plane on this computer, or of any apt.dat, with its runways, taxiways and stands.", k->f.f->small, GW_DIM, 0);
    if (edk_button(k, nk_rect(b.x + 16.0f, b.y + 56.0f, 130.0f, 28.0f), "Find an airport", EDK_PLAIN, 1, "Look for it by code or name, and see it before anything is changed"))
        xplane(t);
    y += 104.0f;
    b = nk_rect(x, y, w, 92.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), "Nothing: draw it", k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), "Say where it is, and the map opens there. The coast helps to find the place.", k->f.f->small, GW_DIM, 0);
    (void)edk_field(k, F_NEW_CODE, nk_rect(b.x + 16.0f, b.y + 56.0f, 90.0f, 28.0f), t->new_code, "EIDW", 0);
    (void)edk_field(k, F_NEW_PLACE, nk_rect(b.x + 114.0f, b.y + 56.0f, 230.0f, 28.0f), t->new_place, "53.42 -6.27", 0);
    can = ape_parse_pt(t->new_place, &p) == 0;
    if (edk_button(k, nk_rect(b.x + 352.0f, b.y + 56.0f, 110.0f, 28.0f), "Begin", EDK_PLAIN, can, can ? NULL : "Say where it is first: latitude and longitude"))
        edd_then(&t->d, begin_empty);
}

/* ---- the frame -------------------------------------------------------------------------------------- */

/* Nothing is open, or only a new airport nobody has begun to draw. */
static int beginning(const tab *t) { return !t->d.open || (ape_blank(&t->e) && !t->drawing); }

static void keys(tab *t)
{
    edk *k = &t->k;
    ape *e = &t->e;
    const struct nk_input *in = &k->ctx->input;
    double by = k->ctx->input.keyboard.keys[NK_KEY_SHIFT].down ? 10.0 : 1.0;
    struct nk_rect at = nk_rect(k->f.area.x + 160.0f, k->f.area.y + BAR + 90.0f, 1.0f, 1.0f);
    int i, c = 0;
    if (!k->f.live)
        return;
    edd_keys(&t->d);
    if (t->xp_page) {
        if (k->f.chord == GK_ESC) {
            t->xp_page = 0;
            k->f.chord = 0;
        }
        return;
    }
    if (beginning(t))
        return;
    if ((k->f.mods & GK_MOD_CMD) && k->f.chord == 'D') {
        do_it(t, M_DUPLICATE, at);
        k->f.chord = 0;
    }
    if (k->f.chord == GK_ESC) {
        (void)ape_cancel(e);
        k->f.chord = 0;
    }
    if (k->f.chord == GK_F1 + 1 && prime(t) != NULL && !k->ed) { /* F2: its name */
        t->panel = P_CHOSEN;
        edk_focus(k, F_NAME);
        k->f.chord = 0;
    }
    if (k->ed || k->f.typing)
        return;
    if (edk_key(k, NK_KEY_DEL) || edk_key(k, NK_KEY_BACKSPACE))
        do_it(t, M_DELETE, at);
    if (edk_key(k, NK_KEY_TEXT_SELECT_ALL))
        ape_select_all(e);
    if (edk_key(k, NK_KEY_ENTER))
        (void)ape_finish(e);
    if (e->now.nsel > 0 && e->tool == APE_T_SELECT) {
        if (edk_key(k, NK_KEY_UP))
            (void)ape_move(e, by, 0.0);
        if (edk_key(k, NK_KEY_DOWN))
            (void)ape_move(e, -by, 0.0);
        if (edk_key(k, NK_KEY_LEFT))
            (void)ape_move(e, 0.0, -by);
        if (edk_key(k, NK_KEY_RIGHT))
            (void)ape_move(e, 0.0, by);
    }
    for (i = 0; i < in->keyboard.text_len; i++) {
        c = (unsigned char)in->keyboard.text[i];
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (c == '+' || c == '=')
            sbc_step(t->c, 1);
        else if (c == '-')
            sbc_step(t->c, -1);
        else if (c == '0')
            all_of_it(t);
        else if (c == 'F')
            do_it(t, M_FIT, at);
        else {
            int j;
            for (j = 0; j < (int)APE_TOOLS; j++)
                if (c == TOOL[j].code)
                    ape_set_tool(e, (ape_tool)j);
        }
    }
    k->ctx->input.keyboard.text_len = 0;
}

static void frame(void *p, const sbw_frame *f)
{
    char grey[EDK_WHY];
    tab *t = p;
    edk *k = &t->k;
    struct nk_rect a = f->area, bar = nk_rect(a.x, a.y, a.w, BAR), rest;
    float side = a.w < 1100.0f ? 300.0f : 330.0f, off;
    static const edk_item MORE = {.text = "From X-Plane's data", .id = M_XPLANE};
    edk_begin(k, f);
    keys(t);
    if (t->e.now.rev != t->seen) {
        t->seen = t->e.now.rev;
        t->changed_at = f->now;
    }
    (void)edd_bar(&t->d, bar, &MORE, 1);
    if (edd_picked(&t->d) == M_XPLANE)
        xplane(t);
    if (t->xp_page && t->e.now.rev != t->xp_rev)
        t->xp_page = 0; /* undone, or another one opened: that is to be seen */
    off = edd_offer(&t->d, nk_rect(a.x, a.y + BAR, a.w, a.h - BAR));
    rest = nk_rect(a.x, a.y + BAR + off, a.w, a.h - BAR - off);
    if (t->xp_page)
        xp_page(t, rest);
    else if (beginning(t))
        begin(t, rest);
    else {
        const char *way = edk_typing(k, F_WAY);
        if (way != NULL && strcmp(way, t->e.route.path) != 0)
            ape_route_path(&t->e, way);
        ape_route_update(&t->e);
        panel(t, nk_rect(rest.x + rest.w - side, rest.y, side, rest.h));
        nk_push_scissor(k->cv, a);
        map(t, nk_rect(rest.x, rest.y, rest.w - side, rest.h));
        nk_push_scissor(k->cv, a);
        if (t->e.checked != t->e.now.rev && t->e.drag == APE_D_NONE && f->now - t->changed_at >= CHECK_S) {
            ape_check(&t->e);
            k->again = 1;
        }
        if (t->told != t->e.now.rev && t->e.drag == APE_D_NONE) {
            t->told = t->e.now.rev;
            sbw_apt_set(t->w, SBW_APT_EDITOR, &t->e.now.d);
        }
    }
    if (t->e.refused[0]) { /* more than an airport can have: this is the reason, whatever was tried */
        refuse(t, nk_rect(a.x + 160.0f, a.y + BAR + 90.0f, 1.0f, 1.0f), t->e.refused);
        t->e.refused[0] = '\0';
    }
    edd_poll(&t->d, t->e.drag != APE_D_NONE);
    edk_end(k);
    if (edk_grey(k, grey)[0])
        sbw_say(t->w, SBW_NOTE, grey);
}

static double next(void *p, double now)
{
    tab *t = p;
    double a = edk_next(&t->k, now), b = edd_next(&t->d), c = -1.0;
    if (t->d.open && t->e.checked != t->e.now.rev)
        c = t->changed_at + CHECK_S;
    if (t->xp != NULL && t->xp_page) {
        double x = sxp_next(t->xp, now);
        c = c < 0.0 || (x >= 0.0 && x < c) ? x : c;
    }
    a = a < 0.0 || (b >= 0.0 && b < a) ? b : a;
    return a < 0.0 || (c >= 0.0 && c < a) ? c : a;
}

static void *open_tab(sbw *w)
{
    tab *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;
    t->w = w;
    t->c = sbc_new();
    if (t->c == NULL || edk_init(&t->k, apply, t) != 0) {
        sbc_free(t->c);
        free(t);
        return NULL;
    }
    ape_init(&t->e);
    t->show = SBC_SHOW_ALL;
    t->problems.fix = fix_label;
    t->problems.ud = t;
    t->problems.none = "Nothing is wrong with it.";
    edd_init(&t->d, w, &t->k, &OPS, t);
    return t;
}

static void close_tab(void *p)
{
    tab *t = p;
    sbw_apt_set(t->w, SBW_APT_EDITOR, NULL);
    edd_free(&t->d);
    sxp_free(t->xp);
    sxb_set(&t->behind, NULL, 0);
    edk_free(&t->k);
    ape_free(&t->e);
    sbc_free(t->c);
    free(t->order);
    free(t);
}

const ape *sbx_apt_model(const void *t) { return &((const tab *)t)->e; }
const edk *sbx_apt_kit(const void *t) { return &((const tab *)t)->k; }
const sbc *sbx_apt_map(const void *t) { return ((const tab *)t)->c; }
const sxb *sbx_apt_behind(const void *t) { return &((const tab *)t)->behind; }
sxp *sbx_apt_xplane(const void *t) { return ((const tab *)t)->xp; }

static int file(void *p, const char *path, const char *name, slice text) { return edd_file(&((tab *)p)->d, path, name, text); }
static int unsaved(void *p, char *name, size_t cap) { return edd_unsaved(&((tab *)p)->d, name, cap); }
static int save(void *p)
{
    int rc = edd_save_to_close(&((tab *)p)->d);
    ((tab *)p)->d.asked_save = rc == 1;
    return rc;
}

static int waits(void *p) { return edd_waits(&((tab *)p)->d); }
static void poll(void *p) { edd_transfers(&((tab *)p)->d); }

static const char *const HELP[] = {"V", "Select", "T", "Draw a taxiway", "R", "Draw a runway", "P", "Put stands", "H", "Put hold points",
                                   "W", "Try a route", "Enter", "End the line being drawn", "F2", "Rename what is chosen",
                                   "Del", "Delete what is chosen", "Ctrl+D", "Duplicate it", "Ctrl+A", "Choose everything",
                                   "Arrows", "Move it by a foot, with Shift by ten", "F", "See what is chosen close up", "0 + -", "All, closer, farther",
                                   "Ctrl+Z", "Undo, with Shift do again", "Ctrl+S", "Save, with Shift under a new name", "Ctrl+N", "A new airport", NULL};

const sbw_tab sbx_tab_airport = {"Airport", open_tab, close_tab, frame, next, unsaved, save, file, HELP, poll, waits};
