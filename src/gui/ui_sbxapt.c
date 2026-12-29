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

#include "core/text.h"
#include "gui/aptedit.h"
#include "gui/airedit.h"
#include "gui/eddoc.h"
#include "gui/platform.h"
#include "gui/sbxcanvas.h"
#include "gui/sbxeds.h"
#include "gui/ui_sbxaptxp.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/native.h"
#include "text/gui.h"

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

static const char *in_words(text_ref r) { return text_get(text_lang_now, r); }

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
static void course3(double deg, char out[16])
{
    int v = (int)floor(sbx_norm360(deg) + 0.5) % 360;
    gm_str s;
    gm_str_init(&s, out, 16);
    gm_str_zpad(&s, (unsigned)(v == 0 ? 360 : v), 3);
    gm_str_puts(&s, "\xc2\xb0");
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
static int doc_tangled(void *ud) { return !ape_fits(&((tab *)ud)->e); }
static int doc_old(void *ud, buf *out, sbx_issues *lost) { return sbx_apt_write(&((tab *)ud)->e.now.d, out, lost); }

static int doc_load(void *ud, slice text, const char *path, int saved, sbx_issues *bad, char *why, size_t cap)
{
    tab *t = ud;
    sbx_apt a;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    (void)path;
    if (sbx_airport_read(text, &a, bad, &fmt) != 0) {
        gw_copy(why, cap, bad->n > 0 ? bad->v[bad->n - 1u].text : T(gui_airport_not_an_airport));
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

static const edd_ops OPS = {"airport", V2_SBX_F_AIRPORT, SBW_EXT_AIRPORT, SBX_AIRPORT_EXT, ".apt",
                            doc_write, doc_old, doc_load, doc_fresh, doc_dirty, doc_rev, doc_saved, doc_changes, doc_label, doc_undo, doc_suggest, NULL,
                            ours, NULL, NULL, doc_tangled};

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
        if (id == F_FIRST && text[0] && numeric(text, 0, 9999, &v, T(gui_airport_why_first_number), why, cap) != 0)
            return -1;
        if (commit)
            gw_copy(id == F_PREFIX ? t->prefix : t->first, id == F_PREFIX ? sizeof t->prefix : sizeof t->first, text);
        return 0;
    }
    if (id == F_NEW_CODE || id == F_NEW_PLACE) {
        sbx_pt p;
        if (id == F_NEW_PLACE && text[0] && ape_parse_pt(text, &p) != 0) {
            gw_copy(why, cap, T(gui_airport_why_new_place));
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
        (void)text_snprintf(why, cap, T(gui_airport_why_freq_waits), text);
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
        gw_copy(why, cap, T(gui_edit_field_gone));
        return EDK_GONE;
    }
    switch (id) {
    case F_NAME:
        if (!commit)
            return ape_name_check(e, e->now.d.s[s].kind, text, s, why, cap) < 0 ? -1 : 0;
        return ape_rename(e, s, text, 1, why, cap);
    case F_DISP0:
    case F_DISP1:
        if (numeric(text[0] ? text : "0", 0, 20000, &v, T(gui_airport_why_displaced_number), why, cap) != 0)
            return -1;
        return commit ? ape_set_displaced(e, s, id - F_DISP0, (int)(v + 0.5), why, cap) : 0;
    case F_WIDTH:
        if (text[0] && numeric(text, 10, 500, &v, T(gui_airport_why_width), why, cap) != 0)
            return -1;
        return commit ? ape_set_width(e, s, v) : 0;
    case F_NOTES: return commit ? ape_set_notes(e, s, text) : 0;
    case F_HEADING:
        v = -1.0;
        if (text[0] && numeric(text, 0, 360, &v, T(gui_airport_why_heading), why, cap) != 0)
            return -1;
        if (commit)
            rc = ape_set_heading(e, v < 0.0 ? v : sbx_norm360(v));
        break;
    case F_AIRLINES: return commit ? ape_set_airlines(e, text, why, cap) : 0;
    case F_POINT: {
        sbx_pt p;
        if (ape_parse_pt(text, &p) != 0) {
            gw_copy(why, cap, T(gui_airport_why_place));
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
            refuse(t, at, T(gui_airport_why_split));
        break;
    case M_JOIN:
        if (ape_join_lines(e, why, sizeof why) != 0)
            refuse(t, at, why);
        break;
    case M_REVERSE: (void)ape_reverse(e); break;
    case M_STRAIGHTEN:
        if (ape_straighten(e) != 0)
            refuse(t, at, T(gui_airport_why_straighten));
        break;
    case M_SIMPLIFY:
        if (ape_simplify(e, 3.0) != 0)
            refuse(t, at, T(gui_airport_why_simplify));
        break;
    case M_CONNECT:
        n = ape_connect(e, q != NULL && e->now.nsel == 1 ? s : -1);
        if (n > 0) {
            char z[240];
            (void)text_snprintf(z, sizeof z, TN(gui_airport_map_connected, n), n);
            sbw_say(t->w, SBW_GOOD, z);
        } else
            refuse(t, at, T(gui_airport_why_connected));
        break;
    case M_DUPLICATE: (void)ape_duplicate(e); break;
    case M_DELETE:
        if (e->ring >= 0) {
            (void)ape_drop_pavement(e, e->ring);
            break;
        }
        if (ape_delete(e) != 0)
            refuse(t, at, T(gui_airport_why_nothing));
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
            refuse(t, at, T(gui_airport_why_no_taxiway));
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
    text_ref name, tip;
    const char *key;
    int code;
} TOOL[APE_TOOLS] = {
    {TR(gui_airport_tool_select), TR(gui_airport_tool_select_tip), "V", 'V'},
    {TR(gui_airport_tool_taxiway), TR(gui_airport_tool_taxiway_tip), "T", 'T'},
    {TR(gui_airport_tool_runway), TR(gui_airport_tool_runway_tip), "R", 'R'},
    {TR(gui_airport_tool_stand), TR(gui_airport_tool_stand_tip), "P", 'P'},
    {TR(gui_airport_tool_hold), TR(gui_airport_tool_hold_tip), "H", 'H'},
    {TR(gui_airport_tool_route), TR(gui_airport_tool_route_tip), "W", 'W'},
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
    char names[300];
    gm_str s;
    if (e->tool == APE_T_HOLD) {
        int on = (e->snap.kind == APE_S_LINE || e->snap.kind == APE_S_POINT) && (size_t)e->snap.s < e->now.d.ns;
        if (on)
            (void)text_snprintf(out, cap, T(gui_airport_map_on), e->now.d.s[e->snap.s].name);
        else
            gw_copy(out, cap, T(gui_airport_map_on_nothing));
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
    if (k == 0) {
        gw_copy(out, cap, T(gui_airport_map_meets_nothing));
        return 0;
    }
    gm_str_init(&s, names, sizeof names);
    for (i = from; i < end && i < from + 4u; i++) {
        const sbx_surface *q = &e->now.d.s[n[i].s];
        char name[2 * SBX_NAME_MAX + 2], ft[16], near_by[80];
        words(name, sizeof name, q->name, q->kind == SBX_RUNWAY ? "/" : "", q->kind == SBX_RUNWAY ? q->name2 : "");
        number(ft, sizeof ft, n[i].ft, 0);
        (void)text_snprintf(near_by, sizeof near_by, T(gui_airport_map_meets_near), name, ft);
        gm_str_puts(&s, i > from ? ", " : "");
        gm_str_puts(&s, n[i].ft >= 1.0 ? near_by : name);
    }
    (void)text_snprintf(out, cap, T(gui_airport_map_meets), names);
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
    char a[400], b[240], way[16];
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
            char one[24], sum[24];
            number(one, sizeof one, leg, 0);
            number(sum, sizeof sum, all, 0);
            course3(course, way);
            (void)text_snprintf(b, sizeof b, T(gui_airport_map_drawn), one, way, sum);
        }
        /* the ring in which points of two lines are one intersection */
        sbc_circle(t->c, SBC_OVER, sbc_xy(t->c, e->snap.at), SBX_JOIN_FT, 1.0f, 5.0f, joined ? GW_OK : GW_FAINT);
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, e->snap.at), e->snap.kind == APE_S_NONE || e->snap.kind == APE_S_ANGLE ? SBC_DOT : SBC_DIAMOND,
                   e->snap.kind == APE_S_NONE || e->snap.kind == APE_S_ANGLE ? 3.0f : 6.0f, 1.5f, joined ? GW_OK : GW_ACCENT);
        tag(t, 2, e->snap.at, a, b[0] ? b : NULL, joined ? GW_OK : GW_TEXT);
    } else if (moving && e->grab.kind == APE_H_HEADING && prime(t) != NULL) {
        course3(prime(t)->heading, way);
        (void)text_snprintf(a, sizeof a, T(gui_airport_map_heading), way);
        tag(t, 3, prime(t)->pt[0], a, T(gui_airport_map_heading_steps), GW_TEXT);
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
    const ape_hit *h = &t->e.over;
    int i;
    if (t->e.tool != APE_T_ROUTE)
        return;
    if (h->kind != APE_H_NONE && (r->path[0] || t->e.now.d.s[h->s].kind != SBX_PARKING) && ape_route_try(&t->e, h->s, h->at) &&
        r->next_r.npt > 1) { /* what a click there would make of it */
        struct nk_color c = GW_OK;
        c.a = 130;
        line_of(t, SBC_OVER, r->next_r.pt, r->next_r.npt, 3.0f, 0.0f, c);
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, r->next_r.pt[r->next_r.npt - 1u]), SBC_RING, 5.0f, 2.0f, GW_OK);
    }
    if (r->ok && r->r.npt > 1) {
        line_of(t, SBC_OVER, r->r.pt, r->r.npt, 4.0f, 0.0f, GW_OK);
        for (i = 0; i < (int)r->r.nhold; i++) {
            char z[160];
            (void)text_snprintf(z, sizeof z, T(gui_airport_map_holds_short), r->r.hold[i].name);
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
            it[0].text = T(gui_airport_menu_choose_all), it[0].note = T(gui_airport_menu_choose_all_key), it[0].id = M_ALL;
            it[1].text = T(gui_airport_menu_see_all), it[1].note = "0", it[1].id = M_FIT;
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
        ITEM(T(gui_airport_menu_extend_first), "", M_EXTEND0, 0);
        ITEM(T(gui_airport_menu_extend_last), "", M_EXTEND1, 0);
    }
    if (taxiway) {
        ITEM(T(gui_airport_menu_branch), "", M_BRANCH, 0);
        ITEM(T(gui_airport_menu_split), mid ? "" : T(gui_airport_menu_split_why), M_SPLIT, EDK_LINE | (mid ? 0 : EDK_OFF));
        ITEM(T(gui_airport_menu_split_new), mid ? "" : T(gui_airport_menu_split_why), M_SPLIT_NEW, mid ? 0 : EDK_OFF);
        ITEM(T(gui_airport_menu_join), ape_selected_whole(e) == 2 ? "" : T(gui_airport_menu_join_why), M_JOIN,
             ape_selected_whole(e) == 2 ? 0 : EDK_OFF);
    }
    if (line) {
        ITEM(T(gui_airport_menu_connect), "", M_CONNECT, EDK_LINE);
        ITEM(T(gui_airport_menu_reverse), "", M_REVERSE, 0);
    }
    if (q->kind == SBX_PARKING) {
        ITEM(T(gui_airport_menu_nose_away), "", M_AWAY, 0);
        ITEM(T(gui_airport_menu_route), "", M_TRY, 0);
    }
    ITEM(T(gui_airport_menu_duplicate), T(gui_airport_menu_duplicate_key), M_DUPLICATE, EDK_LINE);
    ITEM(T(gui_airport_menu_close_up), "F", M_FIT, 0);
    ITEM(T(gui_airport_menu_delete), T(gui_airport_menu_delete_key), M_DELETE, EDK_LINE | EDK_RISK);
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

/* The box of the tools is as wide as the longest name wants. */
static float tools_w(const edk *k)
{
    float w = 130.0f;
    int i;
    for (i = 0; i < (int)APE_TOOLS; i++)
        w = fmaxf(w, ceilf(gw_text_w(k->f.f->ui, in_words(TOOL[i].name))) + 42.0f);
    return w;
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
        edk_label(k, nk_rect(b.x + 10.0f, b.y, b.w - 32.0f, b.h), in_words(TOOL[i].name), k->f.f->ui, on || over ? GW_TEXT : GW_DIM, 0);
        edk_label(k, nk_rect(b.x + b.w - 24.0f, b.y, 15.0f, b.h), TOOL[i].key, k->f.f->small, GW_FAINT, 1);
        edk_tip(k, b, in_words(TOOL[i].tip));
        if (edk_pressed(k, b))
            ape_set_tool(&t->e, (ape_tool)i);
    }
}

/* What the tool in use needs to know, and what to do with it: always there, always the same size. */
static void card(tab *t, struct nk_rect r)
{
    static const text_ref USAGE[APE_TOOLS] = {
        TR(gui_airport_card_help_select), TR(gui_airport_card_help_taxiway), TR(gui_airport_card_help_runway),
        TR(gui_airport_card_help_stand),  TR(gui_airport_card_help_hold),    TR(gui_airport_card_help_route),
    };
    edk *k = &t->k;
    ape *e = &t->e;
    struct nk_rect a = nk_rect(r.x + 12.0f, r.y + 8.0f, r.w - 24.0f, 28.0f);
    const char *line = in_words(USAGE[e->tool]);
    struct nk_color col = GW_DIM;
    char z[400];
    float lx, bw;
    nk_fill_rect(k->cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 8.0f, 1.0f, GW_LINE);
    k->about = 0;
    if (e->tool == APE_T_ROUTE) {
        struct nk_rect from;
        lx = fmaxf(38.0f, ceilf(gw_text_w(k->f.f->ui, T(gui_airport_card_from))) + 6.0f);
        from = nk_rect(a.x + lx, a.y, 106.0f, a.h);
        edk_label(k, nk_rect(a.x, a.y, lx, a.h), T(gui_airport_card_from), k->f.f->ui, GW_DIM, 0);
        if (edk_drop_button(k, from,
                            !e->route.have_start ? T(gui_airport_card_from_none) : e->route.from[0] ? e->route.from : T(gui_airport_card_from_map),
                            EDK_PLAIN, 1, T(gui_airport_card_from_tip))) {
            edk_item *it = calloc(e->now.d.ns + 1u, sizeof *it);
            size_t i, n = 0;
            for (i = 0; it != NULL && i < e->now.d.ns; i++)
                if (e->now.d.s[i].kind == SBX_PARKING) {
                    it[n].text = e->now.d.s[i].name;
                    it[n].flags = strcmp(e->route.from, e->now.d.s[i].name) == 0 ? EDK_MARK : 0;
                    it[n++].id = (int)i + 1;
                }
            if (n > 0)
                edk_menu(k, O_FROM, from, it, n, 140.0f);
            else
                refuse(t, from, T(gui_airport_why_no_stands_yet));
            free(it);
        }
        lx += from.w + 10.0f;
        edk_label(k, nk_rect(a.x + lx, a.y, a.w - lx, a.h), T(gui_airport_card_taxi), k->f.f->ui, GW_DIM, 0);
        lx += fmaxf(32.0f, ceilf(gw_text_w(k->f.f->ui, T(gui_airport_card_taxi))) + 6.0f);
        bw = edk_fit(k, T(gui_airport_card_clear), 0, 62.0f);
        (void)edk_field(k, F_WAY, nk_rect(a.x + lx, a.y, a.w - lx - bw - EDK_GAP, a.h), e->route.path, "A B 27", 0);
        if (edk_button(k, nk_rect(a.x + a.w - bw, a.y, bw, a.h), T(gui_airport_card_clear), EDK_PLAIN,
                       e->route.have_start || e->route.path[0], T(gui_airport_card_clear_tip))) {
            edk_focus(k, 0);
            ape_route_clear(e);
        }
        if (e->route.ok) {
            char miles[24], minutes[24];
            number(miles, sizeof miles, e->route.r.length_ft / SBV_FT_PER_NM, 1);
            number(minutes, sizeof minutes, e->route.r.length_ft / SBV_FT_PER_NM / 15.0 * 60.0, 0);
            (void)text_snprintf(z, sizeof z, T(gui_airport_card_route_works), miles, minutes);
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
        lx = gw_text_w(k->f.f->ui, T(gui_airport_card_next_name)) + 10.0f;
        edk_label(k, nk_rect(a.x, a.y, lx, a.h), T(gui_airport_card_next_name), k->f.f->ui, GW_DIM, 0);
        (void)edk_field(k, F_NEXT, nk_rect(a.x + lx, a.y, 100.0f, a.h), next, T(gui_airport_card_next_by_course), 0);
        if (e->tool == APE_T_TAXIWAY || e->tool == APE_T_RUNWAY) {
            bw = edk_fit(k, T(gui_airport_card_done), 0, 70.0f);
            if (edk_check(k, nk_rect(a.x + lx + 114.0f, a.y, fminf(260.0f, a.w - lx - 114.0f - bw - EDK_GAP), a.h), T(gui_airport_card_connect), e->connect,
                          T(gui_airport_card_connect_tip)))
                e->connect = !e->connect;
            if (edk_button(k, nk_rect(a.x + a.w - bw, a.y, bw, a.h), T(gui_airport_card_done), EDK_PRIMARY, e->ndraft > 1u,
                           T(gui_airport_card_done_tip)))
                (void)ape_finish(e);
        }
    } else {
        const sbx_surface *q = prime(t);
        int any = e->now.nsel > 0 || e->ring >= 0;
        bw = fminf(edk_fit(k, T(gui_airport_card_close_up), 0, edk_fit(k, T(gui_airport_card_duplicate), 0, edk_fit(k, T(gui_airport_card_delete), 0, 74.0f))),
                   a.w / 4.0f - 6.0f);
        if (e->now.nsel > 1)
            (void)text_snprintf(z, sizeof z, TN(gui_airport_card_chosen, e->now.nsel), (int)e->now.nsel);
        else if (q != NULL)
            ape_title(e, e->now.prime.s, z, sizeof z);
        else
            gw_copy(z, sizeof z, e->ring >= 0 ? T(gui_airport_card_pavement) : T(gui_airport_card_nothing_chosen));
        edk_label(k, nk_rect(a.x, a.y, a.w - 3.0f * (bw + 6.0f), a.h), z, k->f.f->bold, any ? GW_TEXT : GW_FAINT, 0);
        if (edk_button(k, nk_rect(a.x + a.w - 3.0f * bw - 12.0f, a.y, bw, a.h), T(gui_airport_card_close_up), EDK_PLAIN, q != NULL,
                       T(gui_airport_card_close_up_tip)))
            do_it(t, M_FIT, a);
        if (edk_button(k, nk_rect(a.x + a.w - 2.0f * bw - 6.0f, a.y, bw, a.h), T(gui_airport_card_duplicate), EDK_PLAIN,
                       ape_selected_whole(e) > 0, T(gui_airport_card_duplicate_tip)))
            do_it(t, M_DUPLICATE, a);
        if (edk_button(k, nk_rect(a.x + a.w - bw, a.y, bw, a.h), T(gui_airport_card_delete), EDK_PLAIN, any, T(gui_airport_card_delete_tip)))
            do_it(t, M_DELETE, nk_rect(a.x + a.w - bw, a.y, bw, a.h));
    }
    (void)edk_wrap(k->cv, k->f.f->small, line, r.x + 12.0f, r.y + 42.0f, r.w - 24.0f, 2, col, 1);
}

static void map(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    const float tw = tools_w(k), cw = r.w - tw - 30.0f < 600.0f ? r.w - tw - 30.0f : 600.0f, zw = edk_fit(k, T(gui_airport_map_all), 0, 40.0f),
                sw = edk_fit(k, T(gui_airport_map_show), 1, 78.0f);
    struct nk_rect tr = nk_rect(r.x + GW_EDGE, r.y + GW_EDGE, tw, 8.0f + 31.0f * (float)APE_TOOLS - 2.0f),
                   cr = nk_rect(tr.x + tr.w + EDK_GAP, r.y + GW_EDGE, cw, 78.0f),
                   zr = nk_rect(r.x + r.w - GW_EDGE - zw - 4.0f, r.y + r.h - GW_EDGE - 103.0f, zw + 4.0f, 103.0f),
                   sr = nk_rect(zr.x - EDK_GAP - sw, r.y + r.h - GW_EDGE - 28.0f, sw, 28.0f);
    const sbv_view *v = sbc_view(t->c);
    int moved = t->fitted && (v->cx != t->fit.cx || v->cy != t->fit.cy || v->ppf != t->fit.ppf);
    int i;
    const struct {
        const char *z, *tip;
    } Z[3] = {{"+", T(gui_airport_map_closer)}, {"-", T(gui_airport_map_farther)}, {T(gui_airport_map_all), T(gui_airport_map_all_tip)}};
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
        if (edk_button(k, nk_rect(zr.x + 2.0f, zr.y + 2.0f + 33.0f * (float)i, zw, 33.0f), Z[i].z, EDK_QUIET, 1, Z[i].tip)) {
            if (i < 2)
                sbc_step(t->c, i == 0 ? 1 : -1);
            else
                all_of_it(t);
        }
    if (edk_drop_button(k, sr, T(gui_airport_map_show), EDK_PLAIN, 1, T(gui_airport_map_show_tip))) {
        static const struct {
            text_ref z;
            unsigned bit;
        } S[] = {{TR(gui_airport_map_show_pavement), SBC_SHOW_PAVEMENT}, {TR(gui_airport_map_show_runways), SBC_SHOW_RUNWAYS},
                 {TR(gui_airport_map_show_taxiways), SBC_SHOW_TAXIWAYS}, {TR(gui_airport_map_show_stands), SBC_SHOW_STANDS},
                 {TR(gui_airport_map_show_holds), SBC_SHOW_HOLDS},       {TR(gui_airport_map_show_names), SBC_SHOW_NAMES},
                 {TR(gui_airport_map_show_coast), SBC_SHOW_COAST}};
        edk_item it[8];
        memset(it, 0, sizeof it);
        for (i = 0; i < 7; i++) {
            it[i].text = in_words(S[i].z);
            it[i].id = i + 1;
            it[i].flags = t->show & S[i].bit ? EDK_MARK : 0;
        }
        it[7].text = T(gui_airport_map_show_xplane);
        it[7].id = 8;
        it[7].flags = EDK_LINE | (!t->behind.there ? EDK_OFF : !t->behind_off ? EDK_MARK : 0);
        it[7].note = t->behind.there ? NULL : T(gui_airport_map_show_xplane_none);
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

/* With several things chosen, the name of the one that is meant: "Notes of 209". Else NULL. */
static const char *of_one(const tab *t)
{
    const sbx_surface *q = prime(t);
    return ape_selected_whole(&t->e) < 2 ? NULL : q != NULL ? q->name : NULL;
}

static void notes(tab *t, int id, const char *value)
{
    edk *k = &t->k;
    const char *of = id == F_NOTES ? of_one(t) : NULL;
    char z[160];
    if (of != NULL)
        (void)text_snprintf(z, sizeof z, T(gui_airport_chosen_notes_of), of);
    edk_label(k, edk_line(k, 18.0f), of != NULL ? z : id == F_NOTES ? T(gui_airport_chosen_notes) : T(gui_airport_head_notes), k->f.f->ui, GW_DIM, 0);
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
    char z[160], ft[24];
    number(ft, sizeof ft, length_of(q), 0);
    (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_length_value, q->npt), ft, (int)q->npt);
    fact(t, T(gui_airport_chosen_length), z);
}

static void field_width(tab *t, const sbx_surface *q)
{
    char z[24];
    z[0] = '\0';
    if (q->width_ft > 0.0)
        number(z, sizeof z, q->width_ft, 0);
    (void)edk_field(&t->k, F_WIDTH, edk_row(&t->k, T(gui_airport_chosen_width)), z, T(gui_airport_chosen_not_said), 0);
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
    const char *const side[] = {T(gui_airport_runway_exit_either), T(gui_airport_runway_exit_left), T(gui_airport_runway_exit_right)};
    edk *k = &t->k;
    ape *e = &t->e;
    char name[2 * SBX_NAME_MAX + 2], z[200], fits[2 * SBX_NAME_MAX + 2], b[16], mag[16], why[APE_WHY];
    double course = sbx_bearing(q->pt[0], q->pt[q->npt - 1u]);
    struct nk_rect r;
    int n;
    words(name, sizeof name, q->name, "/", q->name2);
    (void)edk_field(k, F_NAME, edk_row(k, T(gui_airport_runway_numbers)), name, "9L/27R", 0);
    ape_runway_name(e, q->pt[0], q->pt[q->npt - 1u], s, fits, sizeof fits);
    (void)text_snprintf(z, sizeof z, T(gui_airport_runway_by_course), fits);
    if (edk_button(k, edk_row(k, ""), z, EDK_PLAIN, strcmp(fits, name) != 0,
                   strcmp(fits, name) != 0 ? T(gui_airport_runway_by_course_tip) : T(gui_airport_runway_by_course_same))) {
        if (ape_rename(e, s, fits, 0, why, sizeof why) != 0)
            refuse(t, nk_rect(k->px, k->py - 34.0f, k->pw, 28.0f), why);
        return;
    }
    course3(course + e->now.d.magvar, mag);
    course3(course, b);
    (void)text_snprintf(z, sizeof z, T(gui_airport_runway_course_value), mag, b);
    fact(t, T(gui_airport_runway_course), z);
    line_facts(t, q);
    field_width(t, q);
    edk_space(k, 4.0f);
    (void)text_snprintf(z, sizeof z, T(gui_airport_runway_threshold), q->name);
    number(b, sizeof b, q->displaced_ft[0], 0);
    r = edk_row(k, z);
    (void)edk_field(k, F_DISP0, edk_part(r, 0, 2), b, "0", 0);
    edk_label_fit(k, edk_part(r, 1, 2), T(gui_airport_runway_displaced), k->f.f->ui, GW_DIM);
    (void)text_snprintf(z, sizeof z, T(gui_airport_runway_threshold), q->name2);
    number(b, sizeof b, q->displaced_ft[1], 0);
    r = edk_row(k, z);
    (void)edk_field(k, F_DISP1, edk_part(r, 0, 2), b, "0", 0);
    edk_label_fit(k, edk_part(r, 1, 2), T(gui_airport_runway_displaced), k->f.f->ui, GW_DIM);
    (void)text_snprintf(z, sizeof z, T(gui_airport_runway_landing), q->name);
    r = edk_row(k, z);
    n = edk_choices(k, r, side, 3, q->turnoff);
    edk_tip(k, r, T(gui_airport_runway_exit_tip));
    if (n >= 0) {
        (void)ape_set_turnoff(e, s, n);
        return;
    }
    {
        static const int W[] = {M_REVERSE, M_CONNECT};
        const char *const label[] = {T(gui_airport_runway_reverse), T(gui_airport_runway_connect)};
        const char *const tip[] = {T(gui_airport_runway_reverse_tip), T(gui_airport_runway_connect_tip)};
        static const int on[] = {1, 1};
        actions(t, W, label, on, tip, 2);
    }
    k->about = about(t, e->now.prime.s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static void chosen_taxiway(tab *t, int s, const sbx_surface *q)
{
    edk *k = &t->k;
    ape *e = &t->e;
    char z[120];
    int nth = 1, parts = ape_parts(e, s, &nth), p = e->now.prime.p, mid = p > 0 && (size_t)p + 1u < q->npt, on[10];
    struct nk_rect r;
    static const int W[] = {M_EXTEND0, M_EXTEND1, M_BRANCH, M_CONNECT, M_SPLIT, M_SPLIT_NEW, M_JOIN, M_REVERSE, M_STRAIGHTEN, M_SIMPLIFY};
    const char *const label[] = {T(gui_airport_taxiway_extend_first), T(gui_airport_taxiway_extend_last), T(gui_airport_taxiway_branch),
                                 T(gui_airport_taxiway_connect),      T(gui_airport_taxiway_split),       T(gui_airport_taxiway_split_new),
                                 T(gui_airport_taxiway_join),         T(gui_airport_taxiway_reverse),     T(gui_airport_taxiway_straighten),
                                 T(gui_airport_taxiway_simplify)};
    const char *tip[10];
    (void)edk_field(k, F_NAME, edk_row(k, T(gui_airport_chosen_name)), q->name, "A", 0);
    if (parts > 1)
        (void)text_snprintf(z, sizeof z, T(gui_airport_taxiway_part), nth, parts);
    else
        gw_copy(z, sizeof z, T(gui_airport_taxiway_one_piece));
    r = edk_row(k, T(gui_airport_taxiway_parts));
    edk_label_fit(k, edk_part(r, 0, 2), z, k->f.f->ui, GW_TEXT);
    if (edk_button(k, edk_part(r, 1, 2), T(gui_airport_taxiway_choose_parts), EDK_PLAIN, parts > 1,
                   parts > 1 ? T(gui_airport_taxiway_choose_parts_tip) : T(gui_airport_taxiway_choose_parts_none))) {
        ape_select_parts(e, s);
        return;
    }
    line_facts(t, q);
    field_width(t, q);
    edk_space(k, 4.0f);
    tip[0] = T(gui_airport_taxiway_extend_first_tip);
    tip[1] = T(gui_airport_taxiway_extend_last_tip);
    tip[2] = T(gui_airport_taxiway_branch_tip);
    tip[3] = T(gui_airport_taxiway_connect_tip);
    tip[4] = mid ? T(gui_airport_taxiway_split_tip) : T(gui_airport_taxiway_split_why);
    tip[5] = mid ? T(gui_airport_taxiway_split_new_tip) : T(gui_airport_taxiway_split_why);
    tip[6] = ape_selected_whole(e) == 2 ? T(gui_airport_taxiway_join_tip) : T(gui_airport_taxiway_join_why);
    tip[7] = T(gui_airport_taxiway_reverse_tip);
    tip[8] = e->now.nsel > 2 && p >= 0 ? T(gui_airport_taxiway_straighten_tip) : T(gui_airport_taxiway_straighten_why);
    tip[9] = T(gui_airport_taxiway_simplify_tip);
    on[0] = on[1] = on[2] = on[3] = on[7] = on[9] = 1;
    on[4] = on[5] = mid;
    on[6] = ape_selected_whole(e) == 2;
    on[8] = e->now.nsel > 2 && p >= 0;
    actions(t, W, label, on, tip, 10);
    k->about = about(t, e->now.prime.s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static const text_ref USE_NAME[] = {TR(gui_airport_stand_use_none),    TR(gui_airport_stand_use_airlines), TR(gui_airport_stand_use_cargo),
                                    TR(gui_airport_stand_use_general), TR(gui_airport_stand_use_military), TR(gui_airport_stand_use_helicopters)};
static const text_ref SIZE_NAME[] = {TR(gui_airport_stand_size_none), TR(gui_airport_stand_size_a), TR(gui_airport_stand_size_b),
                                     TR(gui_airport_stand_size_c),    TR(gui_airport_stand_size_d), TR(gui_airport_stand_size_e),
                                     TR(gui_airport_stand_size_f)};
static const text_ref HOLD_NAME[] = {TR(gui_airport_hold_kind_none), TR(gui_airport_hold_kind_runway), TR(gui_airport_hold_kind_ils),
                                     TR(gui_airport_hold_kind_between)};

static void chosen_stand(tab *t, int s, const sbx_surface *q)
{
    edk *k = &t->k;
    ape *e = &t->e;
    char z[80];
    int i, many = ape_selected_whole(e) > 1, id;
    struct nk_rect r, b;
    edk_item it[8];
    if (!many)
        (void)edk_field(k, F_NAME, edk_row(k, T(gui_airport_chosen_name)), q->name, "101", 0);
    else {
        fact(t, T(gui_airport_chosen_name), T(gui_airport_chosen_name_each));
    }
    z[0] = '\0';
    if (q->have_heading)
        number(z, sizeof z, q->heading, 0);
    r = edk_row(k, T(gui_airport_stand_heading));
    (void)edk_field(k, F_HEADING, edk_part(r, 0, 2), z, T(gui_airport_chosen_not_said), 0);
    b = edk_part(r, 1, 2);
    if (edk_button(k, b, T(gui_airport_stand_nose_in), EDK_PLAIN, 1, T(gui_airport_stand_nose_in_tip)))
        do_it(t, M_AWAY, b);
    r = edk_row(k, T(gui_airport_stand_size));
    memset(it, 0, sizeof it);
    i = q->size >= 'A' && q->size <= 'F' ? q->size - 'A' + 1 : 0;
    if (edk_drop_button(k, r, in_words(SIZE_NAME[i]), EDK_PLAIN, 1, T(gui_airport_stand_size_tip))) {
        for (id = 0; id < 7; id++) {
            it[id].text = in_words(SIZE_NAME[id]);
            it[id].id = id + 1;
            it[id].flags = id == i ? EDK_MARK : 0;
        }
        edk_menu(k, O_SIZE, r, it, 7, r.w);
    }
    r = edk_row(k, T(gui_airport_stand_use));
    if (edk_drop_button(k, r, in_words(USE_NAME[q->use >= 0 && q->use <= 5 ? q->use : 0]), EDK_PLAIN, 1, T(gui_airport_stand_use_tip))) {
        memset(it, 0, sizeof it);
        for (id = 0; id < 6; id++) {
            it[id].text = in_words(USE_NAME[id]);
            it[id].id = id + 1;
            it[id].flags = id == q->use ? EDK_MARK : 0;
        }
        edk_menu(k, O_USE, r, it, 6, r.w);
    }
    (void)edk_field(k, F_AIRLINES, edk_row(k, T(gui_airport_stand_airlines)), q->airlines, "EIN,RYR", 0);
    edk_space(k, 4.0f);
    r = edk_line(k, 28.0f);
    if (edk_button(k, edk_part(r, 0, 2), T(gui_airport_stand_route), EDK_PLAIN, !many,
                   many ? T(gui_airport_stand_route_why) : T(gui_airport_stand_route_tip)))
        do_it(t, M_TRY, r);
    if (edk_button(k, edk_part(r, 1, 2), T(gui_airport_stand_duplicate), EDK_PLAIN, 1, T(gui_airport_stand_duplicate_tip)))
        do_it(t, M_DUPLICATE, r);
    edk_head(k, T(gui_airport_stand_number_head));
    r = edk_line(k, 28.0f);
    (void)edk_field(k, F_PREFIX, edk_part(r, 0, 3), t->prefix, T(gui_airport_stand_number_letters), 0);
    (void)edk_field(k, F_FIRST, edk_part(r, 1, 3), t->first, T(gui_airport_stand_number_first), 0);
    b = edk_part(r, 2, 3);
    if (edk_button(k, b, T(gui_airport_stand_number), EDK_PLAIN, many, many ? T(gui_airport_stand_number_tip) : T(gui_airport_stand_number_why)))
        do_it(t, M_NUMBER, b);
    k->about = about(t, s);
    notes(t, F_NOTES, prime(t) != NULL ? prime(t)->lead : NULL);
}

static void runway_menu(tab *t, int owner, struct nk_rect r, const char *now)
{
    edk_item it[64];
    size_t i, n = 0;
    memset(it, 0, sizeof it);
    it[n].text = T(gui_airport_hold_no_runway), it[n].id = 1, it[n++].flags = now[0] ? 0 : EDK_MARK;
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
        (void)edk_field(k, F_NAME, edk_row(k, T(gui_airport_chosen_name)), q->name, "A1", 0);
    else
        fact(t, T(gui_airport_chosen_name), T(gui_airport_chosen_name_each));
    r = edk_row(k, T(gui_airport_hold_kind));
    if (edk_drop_button(k, r, in_words(HOLD_NAME[q->hold >= 0 && q->hold <= 3 ? q->hold : 0]), EDK_PLAIN, 1, NULL)) {
        memset(it, 0, sizeof it);
        for (i = 0; i < 4; i++) {
            it[i].text = in_words(HOLD_NAME[i]);
            it[i].id = i + 1;
            it[i].flags = i == q->hold ? EDK_MARK : 0;
        }
        edk_menu(k, O_HOLD, r, it, 4, r.w);
    }
    r = edk_row(k, T(gui_airport_hold_runway));
    if (edk_drop_button(k, r, q->hold_runway[0] ? q->hold_runway : T(gui_airport_hold_no_runway), EDK_PLAIN, 1,
                        T(gui_airport_hold_runway_tip)))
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
    char z[240];
    int s = e->now.prime.s;
    picks(t);
    q = prime(t);
    if (e->ring >= 0) {
        edk_head(k, T(gui_airport_chosen_pavement));
        edk_words(k, T(gui_airport_chosen_pavement_text), GW_DIM, 0);
        if (edk_button(k, edk_line(k, 28.0f), T(gui_airport_chosen_pavement_remove), EDK_PLAIN, 1, NULL))
            (void)ape_drop_pavement(e, e->ring);
        return;
    }
    if (q == NULL) {
        edk_head(k, T(gui_airport_chosen_nothing));
        edk_words(k, T(gui_airport_chosen_nothing_click), GW_DIM, 0);
        edk_words(k, T(gui_airport_chosen_nothing_shift), GW_DIM, 0);
        edk_words(k, T(gui_airport_chosen_nothing_menu), GW_DIM, 0);
        return;
    }
    k->about = about(t, s);
    ape_title(e, s, z, sizeof z);
    if (ape_selected_whole(e) > 1) {
        int i, alike = 0, all = (int)ape_selected_whole(e);
        for (i = 0; (size_t)i < e->now.nsel; i++)
            alike += e->now.sel[i].p < 0 && e->now.d.s[e->now.sel[i].s].kind == q->kind;
        if (alike < all && marks_any(q))
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_things, all), all);
        else if (alike < all)
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_things_here, all), all, q->name);
        else if (q->kind == SBX_RUNWAY)
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_runways, all), all, q->name);
        else if (q->kind == SBX_TAXIWAY)
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_taxiways, all), all, q->name);
        else if (q->kind == SBX_PARKING)
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_stands, all), all);
        else
            (void)text_snprintf(z, sizeof z, TN(gui_airport_chosen_holds, all), all);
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
        if (of_one(t) != NULL)
            (void)text_snprintf(z, sizeof z, T(gui_airport_chosen_place_of), of_one(t));
        else
            gw_copy(z, sizeof z, T(gui_airport_chosen_place));
        edk_head(k, z);
        z[0] = '\0';
        if (p >= 0 && (size_t)p < q->npt)
            ape_put_pt(q->pt[p], z, sizeof z);
        if (p >= 0)
            (void)edk_field(k, F_POINT, edk_line(k, 28.0f), z, "", EDK_MONO);
        else
            edk_label(k, edk_line(k, 28.0f), T(gui_airport_chosen_place_none), k->f.f->small, GW_DIM, 0);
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
    char z[200], y[24];
    double west;
    size_t i;
    int n;
    struct nk_rect r;
    k->about = 0;
    edk_head(k, T(gui_airport_head_head));
    head_field(t, APE_F_ICAO, T(gui_airport_head_code), "EIDW", NULL);
    head_field(t, APE_F_NAME, T(gui_airport_head_name), "Dublin", NULL);
    head_field(t, APE_F_FIELD, T(gui_airport_head_elevation), "0", T(gui_airport_head_elevation_unit));
    head_field(t, APE_F_REGISTRATION, T(gui_airport_head_registration), "EI", T(gui_airport_head_registration_unit));
    edk_head(k, T(gui_airport_head_variation_head));
    head_field(t, APE_F_MAGVAR, T(gui_airport_head_variation), "2.4W", NULL);
    if (ape_model_variation(e, &west) == 0) {
        double off = fabs(west - e->now.d.magvar);
        variation(west, y, sizeof y);
        (void)text_snprintf(z, sizeof z, T(gui_airport_head_variation_use), y);
        if (edk_button(k, edk_row(k, ""), z, off > 1.0 ? EDK_PRIMARY : EDK_PLAIN, off >= 0.05,
                       off >= 0.05 ? T(gui_airport_head_variation_use_tip) : T(gui_airport_head_variation_same)))
            (void)ape_set_magvar(e, west);
    } else
        (void)edk_button(k, edk_row(k, ""), T(gui_airport_head_variation_no_place), EDK_PLAIN, 0, T(gui_airport_head_variation_no_place_why));
    edk_words(k, T(gui_airport_head_variation_text), GW_DIM, 0);
    edk_head(k, T(gui_airport_head_flying_head));
    head_field(t, APE_F_PATTERN, T(gui_airport_head_pattern), "1200", T(gui_airport_head_pattern_unit));
    head_field(t, APE_F_PATTERN_NM, T(gui_airport_head_pattern_size), "1", T(gui_airport_head_pattern_size_unit));
    head_field(t, APE_F_JETS, T(gui_airport_head_climb_jets), "5000", T(gui_airport_head_climb_unit));
    head_field(t, APE_F_PROPS, T(gui_airport_head_climb_props), "3000", T(gui_airport_head_climb_unit));
    head_field(t, APE_F_AIR_JETS, T(gui_airport_head_jets), "EIN,RYR", NULL);
    head_field(t, APE_F_AIR_PROPS, T(gui_airport_head_turboprops), "EAI", NULL);
    edk_head(k, T(gui_airport_head_freq_head));
    for (i = 0; i < e->now.d.nfreq && i < (size_t)F_FREQS; i++) {
        r = edk_line(k, 28.0f);
        (void)edk_field(k, F_FREQ + (int)i, nk_rect(r.x, r.y, r.w - 114.0f, r.h), e->now.d.freq[i].name, T(gui_airport_head_freq_name), 0);
        number(z, sizeof z, (double)e->now.d.freq[i].khz / 1000.0, 3);
        (void)edk_field(k, F_MHZ + (int)i, nk_rect(r.x + r.w - 108.0f, r.y, 78.0f, r.h), z, "118.600", 0);
        if (edk_icon_button(k, nk_rect(r.x + r.w - 24.0f, r.y, 24.0f, r.h), EDK_CROSS, 1, T(gui_airport_head_freq_remove_tip))) {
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
        (void)edk_field(k, F_FREQ_NEW, nk_rect(r.x, r.y, r.w - 114.0f, r.h), "", T(gui_airport_head_freq_add), 0);
        (void)edk_field(k, F_MHZ_NEW, nk_rect(r.x + r.w - 108.0f, r.y, 78.0f, r.h), "", "118.600", 0);
    }
    t->freq_added = 0;
    edd_server(&t->d, F_SERVER);
    edk_head(k, T(gui_airport_head_pavement_head));
    if (e->now.d.nring > 0)
        (void)text_snprintf(z, sizeof z, TN(gui_airport_head_pavement, e->now.d.nring), (int)e->now.d.nring);
    else
        gw_copy(z, sizeof z, T(gui_airport_head_pavement_none));
    r = edk_line(k, 28.0f);
    edk_label_fit(k, edk_part(r, 0, 2), z, k->f.f->ui, GW_TEXT);
    if (edk_button(k, edk_part(r, 1, 2), T(gui_airport_head_pavement_remove), EDK_PLAIN, e->now.d.nring > 0,
                   T(gui_airport_head_pavement_remove_tip)))
        (void)ape_drop_pavement(e, -1);
    if (edk_check(k, edk_line(k, 24.0f), T(gui_airport_head_pavement_choose), e->pave_open, T(gui_airport_head_pavement_choose_tip)))
        e->pave_open = !e->pave_open;
    notes(t, F_APT_NOTES, e->now.d.lead);
}

static int listed(const tab *t, size_t i, const char *want)
{
    const sbx_surface *q = &t->e.now.d.s[i];
    char name[2 * SBX_NAME_MAX + 2], z[160];
    if (want[0] == '\0')
        return 1;
    words(name, sizeof name, q->name, q->name2[0] ? "/" : "", q->name2);
    ape_title_of(q->kind, name, z, sizeof z);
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

/* The heading of a kind in the list (kind_rank), with how many there are. */
static void list_head(int rank, int n, char *z, size_t cap)
{
    switch (rank) {
    case 0: (void)text_snprintf(z, cap, T(gui_airport_list_runways), n); return;
    case 1: (void)text_snprintf(z, cap, T(gui_airport_list_taxiways), n); return;
    case 2: (void)text_snprintf(z, cap, T(gui_airport_list_stands), n); return;
    default: (void)text_snprintf(z, cap, T(gui_airport_list_holds), n); return;
    }
}

static void panel_list(tab *t, struct nk_rect r)
{
    edk *k = &t->k;
    ape *e = &t->e;
    const char *want = edk_typing(k, F_FIND) != NULL ? edk_typing(k, F_FIND) : t->find;
    struct nk_rect list = nk_rect(r.x, r.y + 44.0f, r.w, r.h - 44.0f), clip = k->cv->clip;
    float y = list.y - t->list_top, all = 0.0f;
    int g, reveal_it = t->reveal || t->list_to, seen_any = 0;
    t->list_to = 0;
    sort_list(t);
    k->about = 0;
    (void)edk_field(k, F_FIND, nk_rect(r.x + GW_EDGE, r.y + 8.0f, r.w - 2.0f * GW_EDGE, 28.0f), t->find, T(gui_airport_list_find), 0);
    if (edk_over(k, list)) {
        t->list_top -= k->ctx->input.mouse.scroll_delta.y * 48.0f;
        k->ctx->input.mouse.scroll_delta.y = 0.0f;
    }
    nk_push_scissor(k->cv, list);
    for (g = 0; g < 4; g++) {
        size_t i, n = 0;
        char z[160], ft[24];
        for (i = 0; i < t->norder; i++)
            n += kind_rank(e->now.d.s[i].kind) == g && listed(t, i, want);
        if (n == 0)
            continue;
        seen_any = 1;
        list_head(g, (int)n, z, sizeof z);
        edk_label(k, nk_rect(r.x + GW_EDGE, y + all, r.w - 2.0f * GW_EDGE, 28.0f), z, k->f.f->bold, GW_TEXT, 0);
        all += 28.0f;
        for (i = 0; i < t->norder; i++) {
            int si = t->order[i];
            const sbx_surface *q = &e->now.d.s[si];
            struct nk_rect b = nk_rect(r.x + GW_EDGE, y + all, r.w - 2.0f * GW_EDGE, 24.0f);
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
            edk_label(k, nk_rect(b.x + 10.0f, b.y, 114.0f, b.h), z, k->f.f->ui, GW_TEXT, 0);
            parts = q->kind == SBX_TAXIWAY ? ape_parts(e, si, &nth) : 1;
            number(ft, sizeof ft, length_of(q), 0);
            if (parts > 1)
                (void)text_snprintf(z, sizeof z, T(gui_airport_list_part_length), nth, parts, ft);
            else if (q->kind == SBX_RUNWAY || q->kind == SBX_TAXIWAY)
                (void)text_snprintf(z, sizeof z, T(gui_airport_list_length), ft);
            else if (q->kind == SBX_PARKING)
                gw_copy(z, sizeof z, q->airlines[0] ? q->airlines : q->use ? in_words(USE_NAME[q->use]) : "");
            else
                gw_copy(z, sizeof z, q->hold_runway);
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
        edk_label(k, nk_rect(r.x + GW_EDGE, list.y + 4.0f, r.w - 2.0f * GW_EDGE, 24.0f), want[0] ? T(gui_airport_list_none_found) : T(gui_airport_list_nothing_yet),
                  k->f.f->ui, GW_DIM, 0);
    edk_scroll(k, O_LIST_BAR, nk_rect(r.x + r.w - 10.0f, list.y, 9.0f, list.h), 0, all + 8.0f, list.h, &t->list_top);
    nk_push_scissor(k->cv, clip);
}

static int fix_label(void *ud, const sbx_issue *i, char *label, size_t cap) { return ape_fix_label(&((tab *)ud)->e, i, label, cap); }

static void panel_problems(tab *t, struct nk_rect r)
{
    ape *e = &t->e;
    size_t which = 0, i;
    int did;
    char z[240];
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
        ape_check(e);
        n = n <= 0 ? n : had > e->issues.n ? (int)(had - e->issues.n) : 1; /* a point can settle several */
        n = n > 0 ? n : 0;
        (void)text_snprintf(z, sizeof z, TN(gui_airport_problems_fixed, n), n);
        sbw_say(t->w, n > 0 ? SBW_GOOD : SBW_NOTE, z);
    } else if (did == EDK_FIX || did == EDK_SHOW) {
        sbx_issue x = e->issues.v[which];
        sbx_pt lo, hi;
        if (did == EDK_FIX) {
            int rc = ape_fix(e, &x);
            if (rc < 0)
                sbw_say(t->w, SBW_WARN, T(gui_airport_problems_gone));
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
    const char *const name[PANELS] = {T(gui_airport_panel_chosen), T(gui_airport_panel_airport), T(gui_airport_panel_list),
                                      T(gui_airport_panel_problems)};
    struct nk_rect in = nk_rect(r.x + 1.0f, r.y + 38.0f, r.w - 1.0f, r.h - 38.0f);
    struct nk_color dot[PANELS];
    int i;
    memset(dot, 0, sizeof dot);
    if (t->e.issues.n > 0)
        dot[P_PROBLEMS] = t->e.issues.errors ? GW_ERR : GW_WARN;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x + 0.5f, r.y, r.x + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    nk_stroke_line(k->cv, r.x, r.y + 37.5f, r.x + r.w, r.y + 37.5f, 1.0f, GW_LINE);
    i = edk_tabs(k, nk_rect(r.x + 4.0f, r.y, r.w - 8.0f, 38.0f), name, dot, PANELS, t->panel);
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
        sbw_say(t->w, SBW_ERROR, T(gui_airport_no_memory));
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
    char z[400];
    if (t->xp == NULL || sxp_made(t->xp) == NULL || xpd_take(sxp_data(t->xp), &a, &raw) != 0)
        return;
    doc_fresh(t);
    (void)text_snprintf(z, sizeof z, T(gui_xplane_used), a.icao[0] ? a.icao : raw.info.id);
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
    char z[400];
    if (xpd_take(sxp_data(t->xp), NULL, &raw) != 0)
        return;
    (void)text_snprintf(z, sizeof z, T(gui_xplane_behind), raw.info.icao[0] ? raw.info.icao : raw.info.id);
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
    char miles[24];
    out[0] = '\0';
    if (!t->d.open || (ape_blank(&t->e) && !t->drawing)) {
        gw_copy(out, cap, T(gui_xplane_take_trace_no_airport));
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
    number(miles, sizeof miles, nm, 0);
    (void)text_snprintf(out, cap, T(gui_xplane_take_trace_far), miles);
}

static void xp_page(tab *t, struct nk_rect r)
{
    char why[EDK_WHY];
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
    struct nk_rect b, in; /* in: where the controls of a card are */
    int lib = edd_has_library(&t->d), can;
    sbx_pt p;
    k->about = 0;
    gw_text(k->cv, x, y, T(gui_airport_begin_title), k->f.f->title, GW_TEXT);
    y += 40.0f;
    b = nk_rect(x, y, w, 92.0f);
    in = nk_rect(b.x + 16.0f, b.y + 56.0f, w - 32.0f, 28.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), T(gui_airport_begin_file), k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), T(gui_airport_begin_file_text), k->f.f->small, GW_DIM, 0);
    if (edk_button(k, edk_part(in, 0, 2), T(gui_airport_begin_file_open), EDK_PRIMARY, 1,
                   T(gui_airport_begin_file_open_tip))) {
        filebox_ask a;
        memset(&a, 0, sizeof a);
        a.title = T(gui_airport_begin_dialog_title);
        a.what = T(gui_airport_begin_dialog_files);
        a.exts = SBW_EXT_AIRPORT;
        a.done = ask_open;
        a.ud = t;
        sbw_file(t->w, &a);
    }
    if (edk_drop_button(k, edk_part(in, 1, 2), T(gui_airport_begin_server), EDK_PLAIN, lib,
                        lib ? T(gui_airport_begin_server_tip) : sbw_can_send(t->w) ? T(gui_airport_begin_server_none) : T(gui_airport_begin_server_offline)))
        edd_library(&t->d, edk_part(in, 1, 2));
    y += 104.0f;
    b = nk_rect(x, y, w, 92.0f);
    in = nk_rect(b.x + 16.0f, b.y + 56.0f, w - 32.0f, 28.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), T(gui_airport_begin_xplane), k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), T(gui_airport_begin_xplane_text), k->f.f->small, GW_DIM, 0);
    if (edk_button(k, in, T(gui_airport_begin_xplane_find), EDK_PLAIN, 1,
                   T(gui_airport_begin_xplane_find_tip)))
        xplane(t);
    y += 104.0f;
    b = nk_rect(x, y, w, 92.0f);
    in = nk_rect(b.x + 16.0f, b.y + 56.0f, w - 32.0f, 28.0f);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), T(gui_airport_begin_draw), k->f.f->bold, GW_TEXT, 0);
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), T(gui_airport_begin_draw_text), k->f.f->small, GW_DIM, 0);
    (void)edk_field(k, F_NEW_CODE, edk_part(in, 0, 3), t->new_code, "EIDW", 0);
    (void)edk_field(k, F_NEW_PLACE, edk_part(in, 1, 3), t->new_place, "53.42 -6.27", 0);
    can = ape_parse_pt(t->new_place, &p) == 0;
    if (edk_button(k, edk_part(in, 2, 3), T(gui_airport_begin_draw_begin), EDK_PLAIN, can,
                   can ? NULL : T(gui_airport_begin_draw_why)))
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
    edk_item more;
    memset(&more, 0, sizeof more);
    more.text = T(gui_xplane_menu);
    more.id = M_XPLANE;
    edk_begin(k, f);
    keys(t);
    if (t->e.now.rev != t->seen) {
        t->seen = t->e.now.rev;
        t->changed_at = f->now;
    }
    (void)edd_bar(&t->d, bar, &more, 1, 0.0f);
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
    t->problems.none = T(gui_airport_nothing_wrong);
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
static int named(void *p, char *name, size_t cap) { return edd_named(&((tab *)p)->d, name, cap); }
static void poll(void *p) { edd_transfers(&((tab *)p)->d); }

static const text_ref HELP[] = {
    TR(gui_sweatbox_key_v), TR(gui_sweatbox_help_airport_select), TR(gui_sweatbox_key_t), TR(gui_sweatbox_help_airport_taxiway),
    TR(gui_sweatbox_key_r), TR(gui_sweatbox_help_airport_runway), TR(gui_sweatbox_key_p), TR(gui_sweatbox_help_airport_stands),
    TR(gui_sweatbox_key_h), TR(gui_sweatbox_help_airport_holds), TR(gui_sweatbox_key_w), TR(gui_sweatbox_help_airport_route),
    TR(gui_sweatbox_key_enter), TR(gui_sweatbox_help_airport_enter), TR(gui_sweatbox_key_f2), TR(gui_sweatbox_help_airport_rename),
    TR(gui_sweatbox_key_del), TR(gui_sweatbox_help_airport_del), TR(gui_sweatbox_key_ctrl_d), TR(gui_sweatbox_help_airport_duplicate),
    TR(gui_sweatbox_key_ctrl_a), TR(gui_sweatbox_help_airport_all), TR(gui_sweatbox_key_arrows), TR(gui_sweatbox_help_airport_arrows),
    TR(gui_sweatbox_key_f), TR(gui_sweatbox_help_airport_look), TR(gui_sweatbox_key_zoom), TR(gui_sweatbox_help_airport_zoom),
    TR(gui_sweatbox_key_ctrl_z), TR(gui_sweatbox_help_airport_undo), TR(gui_sweatbox_key_ctrl_s), TR(gui_sweatbox_help_airport_save),
    TR(gui_sweatbox_key_ctrl_n), TR(gui_sweatbox_help_airport_new), NULL};

const sbw_tab sbx_tab_airport = {TR(gui_sweatbox_tab_airport), open_tab, close_tab, frame, next, unsaved, save, file, HELP, poll, waits, named, NULL, 0};
