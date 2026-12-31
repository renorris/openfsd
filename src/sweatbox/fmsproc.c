/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Approaches: which one a name means, from where it is flown, and how it is joined
 * to the rest of the plan. */
#include <math.h>
#include <string.h>

#include "sweatbox/cmd.h"
#include "sweatbox/fms.h"
#include "text/sweatbox.h"

/* ---- which one ---------------------------------------------------------------------- */

/* The kinds of approaches (sbx_nav_route.type), the most precise first: the order in which one is chosen for a runway. */
static const char BEST[] = "IJGRHPEFLXUBVDSTQNMWY";

typedef struct {
    const char *word;
    const char *types;
} kindword;
static const kindword KINDS[] = {
    {"ILS", "IG"}, {"IGS", "G"}, {"GLS", "J"}, {"LOCBC", "B"}, {"LBC", "B"}, {"BC", "B"}, {"LOC", "LIXB"}, {"LDA", "X"}, {"SDF", "U"},
    {"RNAV", "RHPE"}, {"RNAVGPS", "RPE"}, {"RNAVRNP", "HR"}, {"RNAVGNSS", "RHPE"}, {"RNPAR", "H"}, {"RNP", "HRPE"}, {"RNV", "RHPE"}, {"GNSS", "RHPE"}, {"GPS", "PRE"}, {"LPV", "RH"},
    {"VORDME", "DVS"}, {"VDM", "DVS"}, {"VOR", "VDS"}, {"NDBDME", "QN"}, {"NDB", "NQ"}, {"TACAN", "T"}, {"TCN", "T"}, {"FMS", "F"},
};

/* The runway in "28L", "R28LZ", "28-Z": its name, and the letter behind it. 0: there is none. */
static int runway_in(const char *w, char rw[4], char *letter)
{
    size_t n = 0;
    *letter = '\0';
    rw[0] = '\0';
    if (w[0] < '0' || w[0] > '9')
        return 0;
    if (w[1] < '0' || w[1] > '9')
        rw[n++] = '0';
    while (*w >= '0' && *w <= '9' && n < 2)
        rw[n++] = *w++;
    if (*w == 'L' || *w == 'R' || *w == 'C')
        rw[n++] = *w++;
    rw[n] = '\0';
    while (*w == '-')
        w++;
    if (*w != '\0' && w[1] == '\0')
        *letter = *w++;
    return *w == '\0';
}

/* Without the "RWY" or "RW" in front of a runway. */
static const char *behind_rwy(const char *w)
{
    size_t n = strncmp(w, "RWY", 3) == 0 ? 3u : strncmp(w, "RW", 2) == 0 ? 2u : 0u;
    return w[n] >= '0' && w[n] <= '9' ? w + n : w;
}

static int rank_of(char type)
{
    const char *p = type != '\0' ? strchr(BEST, type) : NULL;
    return p != NULL ? (int)(p - BEST) : 40;
}

/* Of two letters behind an approach the one that is used more: none, Z, Y, X... */
static int letter_rank(char l) { return l == '\0' ? 0 : l >= 'A' && l <= 'Z' ? 'Z' - l + 1 : 30; }

/* The final of an approach; r, k: all routes of it. NULL: only transitions, which no set has. */
static const sbx_nav_route *final_of(const sbx_nav_route *r, size_t k)
{
    size_t i;
    for (i = 0; i < k; i++)
        if (r[i].part == SBX_NR_FINAL)
            return &r[i];
    return NULL;
}

static const sbx_nav_route *approach_named(sbx_sim *s, const char *apt, const char *name)
{
    const sbx_nav_route *r, *best = NULL;
    size_t i, k, m = 0;
    char w[32], rw[4] = "", letter = '\0', front = '\0', circ = '\0';
    const char *types = NULL, *rest;
    int score = 1 << 20;
    for (i = 0; name[i] != '\0' && m + 1u < sizeof w; i++)
        if (name[i] != ' ' && name[i] != '/' && name[i] != '_' && name[i] != '(' && name[i] != ')')
            w[m++] = upper(name[i]);
    w[m] = '\0';
    k = sbx_nav_procedure(s->nav, apt, SBX_NP_APPROACH, w, &r);
    best = final_of(r, k); /* as the data has it */
    if (best != NULL)
        return best;
    k = sbx_nav_routes_from(s->nav, apt, SBX_NP_APPROACH, "", &r);
    rest = w;
    m = 0;
    for (i = 0; i < sizeof KINDS / sizeof *KINDS; i++) {
        size_t z = strlen(KINDS[i].word);
        if (z > m && strncmp(w, KINDS[i].word, z) == 0) {
            m = z;
            types = KINDS[i].types;
        }
    }
    rest += m;
    while (*rest == '-')
        rest++;
    rest = behind_rwy(rest);
    if (types != NULL && rest[0] >= 'A' && rest[0] <= 'Z') { /* "ILSY28L", "VOR-A" */
        front = rest[0];
        rest++;
        if (*rest == '\0')
            circ = front;
        rest = behind_rwy(rest);
    }
    if (circ == '\0' && !runway_in(rest, rw, &letter))
        return NULL;
    if (front != '\0' && circ == '\0')
        letter = front;
    if (nav_spend(s, 100u + 2u * k))
        return NULL;
    for (i = 0; i < k; i++) {
        char its[4], its_letter;
        const char *t;
        int q;
        if (r[i].part != SBX_NR_FINAL)
            continue;
        t = types != NULL && r[i].type != '\0' ? strchr(types, r[i].type) : NULL;
        if (types != NULL && t == NULL)
            continue;
        if (circ != '\0') {
            if (r[i].rwy[0] != '\0' || r[i].id[strlen(r[i].id) - 1u] != circ)
                continue;
            q = (int)(t - types) * 100;
        } else {
            if (strcmp(r[i].rwy, rw) != 0)
                continue;
            if (!runway_in(r[i].id + 1, its, &its_letter))
                its_letter = '\0';
            if (letter != '\0' && its_letter != letter)
                continue;
            q = (types != NULL ? (int)(t - types) : rank_of(r[i].type)) * 100 + letter_rank(its_letter);
        }
        if (q < score) {
            score = q;
            best = &r[i];
        }
    }
    return best;
}

void fapp_words(sbx_sim *s, const char *apt, const char *name, char *out, size_t cap)
{
    const sbx_nav_route *f = s->nav != NULL ? approach_named(s, apt, name) : NULL;
    copy_str(out, cap, name);
    if (f != NULL)
        sbx_app_words(out, cap, f->type, f->id, f->rwy);
}

const char *fapp_find(sbx_sim *s, const char *apt, const char *name)
{
    const sbx_nav_route *f = s->nav != NULL && apt != NULL && name != NULL && name[0] != '\0' ? approach_named(s, apt, name) : NULL;
    return f != NULL ? f->id : NULL;
}

const char *fapp_airport(sbx_sim *s, const ac *c, const char *name)
{
    const char *home = sim_have(s) && strlen(s->f->apt.icao) < 5u ? s->f->apt.icao : "", *first, *second;
    const fplan *p = c != NULL ? c->plan : NULL;
    if (p == NULL || p->arr[0] == '\0' || s->named)
        return home;
    if (home[0] == '\0' || !fms_not_here(s, p))
        return p->arr;
    first = c->pub.on_ground || (p->there.kind != 0 && sbx_dist_nm(c->pub.pos, p->there.pos) < sbx_dist_nm(c->pub.pos, s->f->g.pl.o)) ? p->arr : home;
    second = first == home ? p->arr : home;
    return name == NULL || fapp_find(s, first, name) != NULL || fapp_find(s, second, name) == NULL ? first : second;
}

/* ---- from where ------------------------------------------------------------------------ */

static const sbx_nav_pt *leg_fix(const sbx_nav *n, const sbx_nav_route *r, size_t i)
{
    const sbx_nav_leg *l = &r->leg[i];
    return fterm_ends_at_fix(l->term) && l->fix != SBX_NAV_NONE ? sbx_nav_point(n, l->fix) : NULL;
}

/* A place on the way of an approach: which transition (NULL: the final), and which leg of it. */
typedef struct {
    const sbx_nav_route *tr;
    size_t at;
    int found;
} entry;

/* How many legs of the final come before its missed approach and before the runway. */
static size_t final_legs(const sbx_nav_route *f)
{
    size_t i;
    for (i = 0; i < f->nleg; i++)
        if (f->leg[i].flags & SBX_NL_MISSED)
            break;
    return i;
}

static size_t final_fix(const sbx_nav_route *f)
{
    size_t i, n = final_legs(f);
    for (i = 0; i < n; i++)
        if (f->leg[i].flags & SBX_NL_FAF)
            return i;
    return n > 1 ? n - 2u : 0;
}

static size_t legs_of(const sbx_nav_route *r, size_t k)
{
    size_t i, n = 0;
    for (i = 0; i < k; i++)
        n += r[i].nleg;
    return n;
}

static entry entry_named(sbx_sim *s, const char *apt, const sbx_nav_route *f, const char *name)
{
    const sbx_nav *n = s->nav;
    const sbx_nav_route *r;
    size_t i, j, k = sbx_nav_procedure(n, apt, SBX_NP_APPROACH, f->id, &r);
    entry e;
    memset(&e, 0, sizeof e);
    if (nav_spend(s, 50u + 2u * legs_of(r, k)))
        return e;
    for (i = 0; i < k; i++)
        if (r[i].part == SBX_NR_TRANSITION && strcmp(r[i].trans, name) == 0) {
            e.tr = &r[i];
            e.found = 1;
            return e;
        }
    for (j = 0; j < final_legs(f); j++) {
        const sbx_nav_pt *q = leg_fix(n, f, j);
        if (q != NULL && strcmp(q->id, name) == 0 && j <= final_fix(f)) {
            e.at = j;
            e.found = 1;
            return e;
        }
    }
    for (i = 0; i < k; i++)
        if (r[i].part == SBX_NR_TRANSITION)
            for (j = 0; j < r[i].nleg; j++) {
                const sbx_nav_pt *q = leg_fix(n, &r[i], j);
                if (q != NULL && strcmp(q->id, name) == 0) {
                    e.tr = &r[i];
                    e.at = j;
                    e.found = 1;
                    return e;
                }
            }
    return e;
}

int fapp_enters(sbx_sim *s, const char *apt, const char *id, const char *fix)
{
    const sbx_nav_route *r, *f;
    char big[8];
    size_t k;
    if (s->nav == NULL || strlen(fix) >= sizeof big)
        return 0;
    copy_upper(big, sizeof big, fix);
    k = sbx_nav_procedure(s->nav, apt, SBX_NP_APPROACH, id, &r);
    f = final_of(r, k);
    return f != NULL && big[0] != '\0' && entry_named(s, apt, f, big).found;
}

/* An entry at that place: the beginning of a transition rather than a fix on the way of one. */
static entry entry_at(sbx_sim *s, const char *apt, const sbx_nav_route *f, const sbx_nav_pt *at)
{
    const sbx_nav *n = s->nav;
    const sbx_nav_route *r;
    size_t i, j, k = sbx_nav_procedure(n, apt, SBX_NP_APPROACH, f->id, &r);
    int pass;
    entry e;
    memset(&e, 0, sizeof e);
    if (nav_spend(s, 50u + 6u * legs_of(r, k)))
        return e;
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < k; i++)
            if (r[i].part == SBX_NR_TRANSITION)
                for (j = 0; j < (pass == 0 && r[i].nleg > 1u ? 1u : r[i].nleg); j++) {
                    const sbx_nav_pt *q = leg_fix(n, &r[i], j);
                    if (q != NULL && fms_same_place(q, at)) {
                        e.tr = &r[i];
                        e.at = j;
                        e.found = 1;
                        return e;
                    }
                }
        for (j = 0; pass == 0 && j <= final_fix(f) && j < f->nleg; j++) {
            const sbx_nav_pt *q = leg_fix(n, f, j);
            if (q != NULL && fms_same_place(q, at)) {
                e.at = j;
                e.found = 1;
                return e;
            }
        }
    }
    return e;
}

/* The way in that is shortest from a place, with the turns it takes. */
static entry entry_near(sbx_sim *s, const char *apt, const sbx_nav_route *f, sbx_pt from, double hdg)
{
    const sbx_nav *n = s->nav;
    const sbx_nav_route *r;
    size_t i, j, k = sbx_nav_procedure(n, apt, SBX_NP_APPROACH, f->id, &r);
    double best = 1e18;
    entry e;
    memset(&e, 0, sizeof e);
    if (nav_spend(s, 50u + 10u * legs_of(r, k)))
        return e;
    for (i = 0; i <= k; i++) {
        const sbx_nav_route *t = i < k ? &r[i] : f;
        const sbx_nav_pt *q, *was = NULL;
        double d = 0.0;
        if (i < k && t->part != SBX_NR_TRANSITION)
            continue;
        if (t->nleg == 0 || (q = leg_fix(n, t, 0)) == NULL)
            continue;
        for (j = 1; j < (i < k ? t->nleg : final_legs(f)); j++) {
            const sbx_nav_pt *z = leg_fix(n, t, j);
            if (z == NULL)
                continue;
            if (was == NULL) /* the turn there */
                d += fabs(sbx_angle(sbx_bearing(from, q->pos), sbx_bearing(q->pos, z->pos))) / 180.0 * 8.0;
            d += sbx_dist_nm((was != NULL ? was : q)->pos, z->pos);
            was = z;
        }
        if (i == k && final_fix(f) == 0 && k > 0) /* it would begin at the final fix */
            d += 6.0;
        d += sbx_dist_nm(from, q->pos) + fabs(sbx_angle(hdg, sbx_bearing(from, q->pos))) / 180.0 * 5.0;
        if (d < best) {
            best = d;
            e.tr = i < k ? t : NULL;
            e.at = 0;
            e.found = 1;
        }
    }
    return e;
}

/* ---- joining it from a heading -------------------------------------------------------------- */

/* The legs of the final from the first one on its line: their course into the first fix in *crs. 0, or -1: it has turns. */
static int final_line(sbx_sim *s, fdraft *d, double *crs)
{
    fplan *p = fdraft_plan(s, d);
    size_t first, map, i;
    fseg g;
    double w, c;
    if (p == NULL)
        return -1;
    map = p->map;
    first = p->faf;
    if (map >= p->n || first >= p->n || p->v[first].fix.kind == 0 || p->v[map].fix.kind == 0 || fms_same_place(&p->v[first].fix, &p->v[map].fix)) {
        fplan_drop(p);
        return -1;
    }
    for (i = first + 1u; i <= map; i++)
        if (p->v[i].d.term == SBX_PT_RF)
            first = i;
    if (first == map) {
        fplan_drop(p);
        return -1;
    }
    /* the leg into the next fix behind it says the course best */
    *crs = p->v[map].crs_true >= 0.0f && map == first + 1u ? (double)p->v[map].crs_true : sbx_bearing(p->v[first].fix.pos, p->v[map].fix.pos);
    memset(&g, 0, sizeof g);
    g.p = p->v[first].fix.pos;
    g.h = *crs;
    while (first > 0) {
        const fleg *l = &p->v[first - 1u];
        double u;
        if (!fleg_ends_at_fix(l) || fleg_is_hold(l) || l->gap || !(p->v[first].d.term == SBX_PT_TF || p->v[first].d.term == SBX_PT_CF))
            break;
        u = fseg_where(&g, l->fix.pos, 0.0, &w, &c);
        if (fabs(w) > 0.12 * NM_FT || u > 0.0)
            break;
        first--;
    }
    fdraft_init(d, p);
    if (!d->err) {
        fseg_where(&g, d->v[first].fix.pos, 0.0, &w, &c);
        fdraft_cut(d, 0, first);
        d->v[0].d.term = SBX_PT_CF;
        d->v[0].d.turn = 0;
        d->v[0].crs_true = (float)c;
        d->v[0].d.course = (float)sbx_norm360(c - fms_sec_var(s, &d->h, d->v[0].sec));
        *crs = c;
    }
    fplan_drop(p);
    return d->err ? -1 : 0;
}

/* Does its heading lead to that line, outside the place on it? */
static int leads_to(const ac *c, sbx_pt at, double crs)
{
    fseg g;
    double w, k, u, psi, sn;
    memset(&g, 0, sizeof g);
    g.p = at;
    g.h = crs;
    u = fseg_where(&g, c->pub.pos, 0.0, &w, &k);
    psi = sbx_angle(k, c->nav == NAV_HEADING ? air_drift(c, c->want) : air_way(c));
    if (fabs(psi) > FMS_JOIN_DEG)
        return 0;
    if (fabs(w) < 1500.0 && fabs(psi) < 20.0)
        return u < 0.0;
    sn = sin(psi * RAD);
    if (w * sn >= 0.0 || fabs(sn) < 0.05)
        return 0;
    u += fabs(w / sn) * cos(psi * RAD);
    return u < 0.5 * NM_FT && u > -60.0 * NM_FT;
}

/* ---- into the plan ------------------------------------------------------------------------------ */

static void add_leg(fdraft *d, const fleg *l)
{
    fleg *z = fdraft_add(d, d->n);
    if (z != NULL)
        *z = *l;
}

/* The approach by itself, from an entry on. */
static void approach_legs(sbx_sim *s, fdraft *d, const sbx_nav_route *f, const entry *e)
{
    size_t before = d->n;
    if (e->tr != NULL) {
        froute_add(s, d, e->tr, e->at, FSEC_APPROACH, 0);
        froute_add(s, d, f, 0, FSEC_APPROACH, 0);
    } else
        froute_add(s, d, f, e->at, FSEC_APPROACH, 0);
    if (!d->err && d->n > before && d->v[before].d.term != SBX_PT_IF && fleg_ends_at_fix(&d->v[before]) && !fleg_is_hold(&d->v[before]) && e->at > 0)
        d->v[before].d.term = SBX_PT_IF; /* it begins there */
}

const sbx_nav_route *fapp_best(sbx_sim *s, const char *apt, const char *name, int *rank)
{
    const sbx_nav_route *f = approach_named(s, apt, name);
    if (f != NULL)
        *rank = rank_of(f->type);
    return f;
}

/* Where the fixes of an approach are: a bit for each square of 0.001 by 0.01 degrees that has one (squares share bits). An arrival has most
 * of its fixes where the approach has none, and then nobody has to compare them one by one. */
#define PLACES 4096u
typedef struct {
    uint32_t bit[PLACES / 32u];
} places;

static uint32_t square(const sbx_nav_pt *q, int up, int right)
{
    int32_t lat = (int32_t)floor(q->pos.lat * 1000.0) + up, lon = (int32_t)floor(q->pos.lon * 100.0) + right;
    lon = ((lon % 36000) + 36000) % 36000;
    return ((uint32_t)lat * 97u + (uint32_t)lon) % PLACES;
}

/* 0: certainly none of them is there (fms_same_place). */
static int may_be_at(const places *b, const sbx_nav_pt *q)
{
    int up, right;
    if (fabs(q->pos.lat) > 80.0) /* a square is too narrow there */
        return 1;
    for (up = -1; up <= 1; up++)
        for (right = -1; right <= 1; right++) {
            uint32_t k = square(q, up, right);
            if (b->bit[k / 32u] >> (k % 32u) & 1u)
                return 1;
        }
    return 0;
}

static void approach_places(sbx_sim *s, const char *apt, const sbx_nav_route *f, places *b)
{
    const sbx_nav_route *r;
    size_t i, j, k = sbx_nav_procedure(s->nav, apt, SBX_NP_APPROACH, f->id, &r);
    memset(b, 0, sizeof *b);
    if (nav_spend(s, 50u + 3u * legs_of(r, k)))
        return;
    for (i = 0; i < k; i++)
        for (j = 0; j < r[i].nleg; j++) {
            const sbx_nav_pt *q = leg_fix(s->nav, &r[i], j);
            if (q != NULL) {
                uint32_t z = square(q, 0, 0);
                b->bit[z / 32u] |= 1u << (z % 32u);
            }
        }
}

/* The leg of d, the last there is, with whose fix the approach begins or can begin; -1: none. Of an arrival, or the end of a route. */
static int joins_at(sbx_sim *s, const char *apt, const sbx_nav_route *f, const fdraft *d, entry *e)
{
    size_t i, few = 0;
    places has;
    approach_places(s, apt, f, &has);
    for (i = d->n; i-- > 0;) {
        if (d->v[i].sec != FSEC_STAR && few++ >= 3u)
            break;
        if (fleg_ends_at_fix(&d->v[i]) && may_be_at(&has, &d->v[i].fix)) {
            *e = entry_at(s, apt, f, &d->v[i].fix);
            if (e->found)
                return (int)i;
        }
    }
    return -1;
}

int fapp_joins(sbx_sim *s, const char *apt, const sbx_nav_route *f, const fdraft *d)
{
    entry e;
    return joins_at(s, apt, f, d, &e) >= 0;
}

void fapp_append(sbx_sim *s, fdraft *d, const char *apt, const sbx_nav_route *f)
{
    entry e;
    int join = joins_at(s, apt, f, d, &e);
    size_t first;
    uint32_t k;
    if (join >= 0) {
        fdraft_cut(d, (size_t)join + 1u, d->n);
        d->v[join].d.flags |= SBX_NL_IF;
    } else {
        /* without what waits for an instructor at its end */
        while (d->n > 0 && (fleg_open(&d->v[d->n - 1u]) || fleg_is_hold(&d->v[d->n - 1u]) || !fleg_ends_at_fix(&d->v[d->n - 1u])))
            fdraft_cut(d, d->n - 1u, d->n);
        if (d->n > 0) {
            const fleg *last = &d->v[d->n - 1u];
            double crs = last->crs_true >= 0.0f ? (double)last->crs_true : d->n > 1u && fleg_ends_at_fix(last - 1) ? sbx_bearing(last[-1].fix.pos, last->fix.pos) : sbx_bearing(last->fix.pos, d->h.there.pos);
            e = entry_near(s, apt, f, last->fix.pos, crs);
        } else
            e = entry_near(s, apt, f, d->h.there.pos, 0.0);
        if (!e.found)
            return;
    }
    first = d->n;
    if (first > 0)
        d->v[first - 1u].gap = 0;
    approach_legs(s, d, f, &e);
    if (!d->err && first > 0 && first < d->n && d->v[first].d.term == SBX_PT_IF)
        d->v[first].d.term = SBX_PT_TF;
    copy_str(d->h.app, sizeof d->h.app, f->id);
    copy_str(d->h.app_trans, sizeof d->h.app_trans, e.tr != NULL ? e.tr->trans : "");
    d->h.app_type = f->type;
    copy_str(d->h.rwy_arr, sizeof d->h.rwy_arr, f->rwy);
    if (f->rwy[0] != '\0' && (k = fnav_find(s, f->rwy, d->h.there.pos, apt, 1u << SBX_NV_RUNWAY)) != SBX_NAV_NONE)
        d->h.rwy = *sbx_nav_point(s->nav, k);
}

/* It keeps its altitude until the approach leads lower. */
static void cleared_to(sbx_sim *s, ac *c, int cleared)
{
    fmsstate *f = &c->fms;
    f->cleared = cleared;
    f->around = 0;
    f->told &= ~(FTOLD_ESTABLISHED | FTOLD_WAITS | FTOLD_JOIN | FTOLD_NO_RUNWAY);
    f->tan_gp = 0.0;
    f->unable = 0;
    if (cleared == 1 && c->nav == NAV_FMS && f->vnav != VNAV_GLIDE) {
        if (f->vnav == VNAV_OFF)
            f->level = c->hold_alt;
        else if (f->level < c->hold_alt)
            f->level = c->hold_alt;
        f->vnav = VNAV_GLIDE;
    } else if (cleared != 1 && f->vnav == VNAV_GLIDE) {
        if (fms_elsewhere(s, c, c->plan))
            c->hold_alt = fms_settled(c);
        f->vnav = VNAV_OFF;
    }
    fms_goal(s, c);
}

/* It was not sent there with the clearance itself, and it is on a departure, or on the way to a fix that is farther from the runway than it is itself, and nothing of its way leads to that approach. */
static int leads_away(sbx_sim *s, const ac *c, const char *apt, const sbx_nav_route *f, const fdraft *d, size_t leg, size_t n, const sbx_nav_pt *rwy)
{
    const fleg *l = &d->v[leg];
    size_t i;
    if (l->sec == FSEC_SID)
        return 1;
    if (l->sec != FSEC_ENROUTE || rwy->kind == 0 || !fleg_ends_at_fix(l) || c->fms.hold_n > 0 || fleg_is_hold(l) ||
        sbx_dist_nm(l->fix.pos, rwy->pos) < sbx_dist_nm(c->pub.pos, rwy->pos) + 1.0)
        return 0;
    for (i = leg; i < n; i++)
        if (d->v[i].sec == FSEC_STAR || (fleg_ends_at_fix(&d->v[i]) && entry_at(s, apt, f, &d->v[i].fix).found))
            return 0;
    return 1;
}

int fapp_leads(const ac *c)
{
    const fplan *p = c->plan;
    size_t i;
    if (!c->fms.join || p == NULL)
        return 1;
    for (i = (size_t)c->fms.leg; i < p->n && i <= p->faf; i++) /* the final may be long: anywhere before the descent begins */
        if (fleg_ends_at_fix(&p->v[i]) && leads_to(c, p->v[i].fix.pos, c->fms.crs))
            return 1;
    return 0;
}

int fapp_load(sbx_sim *s, ac *c, const char *name, const char *from, int cleared, const char *airport, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    const sbx_nav *n = s->nav;
    const sbx_nav_route *f;
    char apt[5], rw[4], from_name[8];
    sbx_nav_pt rwy;
    fdraft d, app;
    fplan *p;
    entry e;
    size_t i, first, join = 0, old_n, cut;
    int joined = 0, vectors, leg = c->fms.leg, was_on = c->nav == NAV_FMS, start, how, other;
    double crs = 0.0;
    uint32_t k;
    memset(&e, 0, sizeof e);
    copy_str(apt, sizeof apt, airport != NULL ? airport : fapp_airport(s, c, name));
    f = approach_named(s, apt, name);
    if (f == NULL)
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_approach), apt, name);
    copy_str(rw, sizeof rw, f->rwy);
    memset(&rwy, 0, sizeof rwy);
    if (rw[0] != '\0' && (k = fnav_find(s, rw, c->pub.pos, apt, 1u << SBX_NV_RUNWAY)) != SBX_NAV_NONE)
        rwy = *sbx_nav_point(n, k);
    copy_upper(from_name, sizeof from_name, from != NULL ? from : "");
    vectors = strcmp(from_name, "VECTORS") == 0 || strcmp(from_name, "VECTOR") == 0 ||
              ((strcmp(from_name, "VEC") == 0 || strcmp(from_name, "V") == 0) && !entry_named(s, apt, f, from_name).found);
    if (from != NULL && strlen(from) >= sizeof from_name)
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_transition), f->id, from);
    if (from_name[0] != '\0' && !vectors) {
        e = entry_named(s, apt, f, from_name);
        if (!e.found)
            return fms_refuse(s, a, TL(l, sweatbox_fms_no_transition), f->id, from_name);
    }

    other = c->plan != NULL && c->plan->arr[0] != '\0' && strcmp(c->plan->arr, apt) != 0; /* not the way to the airport it was to go to */
    fdraft_init(&d, other && !c->pub.on_ground ? NULL : c->plan);
    if (c->plan == NULL || (other && !c->pub.on_ground)) {
        d.h.var = (float)fms_var(s);
        copy_str(d.h.dep, sizeof d.h.dep, c->plan != NULL ? c->plan->dep : "");
        leg = 0;
    }
    if (c->plan == NULL || other || c->plan->arr[0] == '\0')
        fdest_goes_to(s, &d, apt);
    for (i = 0; other && i < d.n; i++) /* on the ground: its departure stays */
        if (d.v[i].sec != FSEC_SID)
            fdraft_cut(&d, i, d.n);
    /* the arrival fits itself to the runway */
    if (rw[0] != '\0' && strcmp(d.h.rwy_arr, rw) != 0 && d.h.star[0] != '\0' && leg < (int)d.n && !d.err && d.v[leg].sec != FSEC_APPROACH && d.v[leg].sec != FSEC_MISSED)
        (void)froute_refit(s, &d, &leg, rw);
    old_n = d.n; /* without the approach that was in it */
    for (i = 0; i < d.n; i++)
        if (d.v[i].sec == FSEC_APPROACH || d.v[i].sec == FSEC_MISSED) {
            old_n = i;
            break;
        }
    if (cleared && !c->pub.on_ground && leg < (int)old_n && !d.err && fdest_is_airport(&d.h, &d.v[old_n - 1u]) &&
        !entry_at(s, apt, f, &d.v[old_n - 1u].fix).found)
        old_n--; /* "to the airport" was all that was known: not over it first */
    if (cleared && !c->pub.on_ground && was_on && !e.found && !d.err && leg < (int)old_n && !sim_same_line(s, &c->way_said) && leads_away(s, c, apt, f, &d, (size_t)leg, old_n, &rwy))
        old_n = (size_t)leg; /* cleared for it now: not out to the end of its departure first */
    if (c->fms.around || leg >= (int)old_n) { /* it is on an approach already, or behind it: from where it is */
        cut = leg < (int)d.n ? (size_t)leg : d.n;
        if (!d.err && cut > 20u) {
            fdraft_cut(&d, 0, cut - 10u);
            cut = 10;
        }
        if (!vectors && e.found == 0 && was_on && !c->fms.around && c->plan != NULL && (size_t)c->fms.leg < c->plan->n &&
            fleg_ends_at_fix(&c->plan->v[c->fms.leg])) {
            entry q = entry_at(s, apt, f, &c->plan->v[c->fms.leg].fix); /* the fix it flies to belongs to this one too */
            if (q.found)
                e = q;
        }
        fdraft_cut(&d, cut, d.n);
        for (i = d.err ? 0 : d.n; i-- > 0;) /* a plan has one approach */
            if (d.v[i].sec == FSEC_APPROACH || d.v[i].sec == FSEC_MISSED)
                fdraft_cut(&d, i, i + 1u);
        old_n = d.n;
        leg = (int)d.n;
    } else
        fdraft_cut(&d, old_n, d.n);

    fdraft_init(&app, NULL);
    app.h = d.h;
    if (!vectors && !e.found && !c->pub.on_ground) {
        /* on the way of the plan */
        if (was_on || cleared == 0)
            for (i = old_n; i-- > (size_t)(leg > 0 ? leg : 0) && !joined;)
                if (fleg_ends_at_fix(&d.v[i])) {
                    e = entry_at(s, apt, f, &d.v[i].fix);
                    if (e.found) {
                        joined = 1;
                        join = i;
                    }
                }
        /* from its heading, if that leads to the final */
        if (!e.found && !was_on && cleared) {
            entry all;
            memset(&all, 0, sizeof all);
            approach_legs(s, &app, f, &all);
            if (final_line(s, &app, &crs) == 0 && leads_to(c, app.v[0].fix.pos, crs))
                vectors = 1;
            fdraft_free(&app);
            memset(&app, 0, sizeof app);
            app.h = d.h;
        }
        if (!e.found && !vectors) {
            const fleg *last = old_n > (size_t)(leg > 0 ? leg : 0) && was_on ? &d.v[old_n - 1u] : NULL;
            e = last != NULL && fleg_ends_at_fix(last) ? entry_near(s, apt, f, last->fix.pos, last->crs_true >= 0.0f ? (double)last->crs_true : air_way(c))
                                                       : entry_near(s, apt, f, c->pub.pos, air_way(c));
        }
    } else if (e.found && !vectors && !c->pub.on_ground) {
        const sbx_nav_pt *q = leg_fix(n, e.tr != NULL ? e.tr : f, e.at);
        for (i = (size_t)(leg > 0 ? leg : 0); q != NULL && i < old_n && !joined; i++)
            if (fleg_ends_at_fix(&d.v[i]) && fms_same_place(&d.v[i].fix, q)) {
                joined = 1;
                join = i;
            }
    } else if (!vectors && !e.found)
        e = entry_near(s, apt, f, old_n > 0 && fleg_ends_at_fix(&d.v[old_n - 1u]) ? d.v[old_n - 1u].fix.pos : c->pub.pos, air_way(c));

    if (vectors) {
        entry all;
        memset(&all, 0, sizeof all);
        approach_legs(s, &app, f, &all);
        app.h.rwy = rwy;
        if (final_line(s, &app, &crs) != 0) {
            fdraft_free(&app);
            fdraft_free(&d);
            return fms_refuse(s, a, TL(l, sweatbox_fms_no_vectors), f->id, f->id);
        }
        /* what it flew is behind it now */
        if (leg < (int)d.n)
            fdraft_cut(&d, (size_t)(leg > 0 ? leg : 0), d.n);
        first = d.n;
        for (i = 0; i < app.n; i++)
            add_leg(&d, &app.v[i]);
        fdraft_free(&app);
    } else {
        if (!e.found) {
            fdraft_free(&d);
            return fms_refuse(s, a, TL(l, sweatbox_fms_no_approach), apt, name);
        }
        if (joined)
            fdraft_cut(&d, join + 1u, d.n);
        else if (cleared && !c->pub.on_ground && from_name[0] != '\0') /* it was said: from there. Straight to it, now */
            fdraft_cut(&d, (size_t)(leg > 0 ? leg : 0), d.n);
        else if (!was_on && !c->pub.on_ground && cleared)
            fdraft_cut(&d, (size_t)(leg > 0 ? leg : 0), d.n);
        first = d.n;
        approach_legs(s, &d, f, &e);
        if (!d.err && first > 0 && !joined && first < d.n) {
            fleg *z = &d.v[first - 1u];
            if (z->sec != FSEC_APPROACH && !fleg_open(z))
                z->gap = cleared || fms_elsewhere(s, c, &d.h) ? FGAP_NONE : FGAP_UNKNOWN;
            if (d.v[first].d.term == SBX_PT_IF)
                d.v[first].d.term = SBX_PT_DF;
        }
        if (!d.err && joined && join < d.n) {
            d.v[join].gap = 0;
            d.v[join].d.flags |= SBX_NL_IF;
        }
    }
    copy_str(d.h.app, sizeof d.h.app, f->id);
    copy_str(d.h.app_trans, sizeof d.h.app_trans, e.tr != NULL ? e.tr->trans : "");
    if (rw[0] != '\0')
        copy_str(d.h.rwy_arr, sizeof d.h.rwy_arr, rw);
    d.h.app_type = f->type;
    d.h.rwy = rwy;
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return fms_refuse(s, a, "%s", d.err == 2 ? TL(l, sweatbox_fms_too_long) : TL(l, sweatbox_fms_no_memory));

    if (c->pub.on_ground) {
        fms_take(s, c, p, 0, FHOW_PLAN, 0.0, 0);
        return 0;
    }
    if (vectors) {
        if (c->nav != NAV_HEADING || c->man != MAN_NONE) {
            if (c->nav != NAV_FMS)
                pattern_leave(c);
            fly_free(c);
        }
        c->pub.st = SBX_ST_FLYING;
        fms_take(s, c, p, (int)first, FHOW_COURSE, crs, 0);
        cleared_to(s, c, cleared);
        c->fms.circle = 0;
        c->fms.join = 1;
        return 0;
    }
    start = leg;
    how = -1;
    if (leg >= (int)first || !was_on) { /* nothing before it to fly along: straight to where it begins */
        start = (int)first < (int)p->n ? (int)first : (int)p->n - 1;
        how = FHOW_DIRECT;
        if (joined)
            start = leg < (int)first ? leg : (int)first - 1;
        if (joined && was_on)
            how = -1;
    }
    if (how >= 0 && joined && !was_on)
        start = (int)join;
    if (how == FHOW_DIRECT && (i = (size_t)fms_beyond(c, p, start)) > (size_t)start) {
        start = (int)i;
        how = FHOW_PLAN;
    }
    c->fms.circle = 0;
    if (was_on && how < 0 && cleared && start < (int)p->n && fleg_is_hold(&p->v[start]) && c->fms.hold_out == 0)
        c->fms.hold_out = 1; /* that ends the hold it waited in */
    fms_take(s, c, p, start, how, 0.0, was_on || cleared);
    cleared_to(s, c, cleared);
    return 0;
}

int fms_approach(sbx_sim *s, ac *c, const char *name, const char *from, int cleared, fms_answer *a)
{
    int to;
    if (fms_has_data(s, a) != 0)
        return -1;
    if (c->pub.on_ground ? cleared != 0 : 1)
        if (fms_flying(s, c, a) != 0)
            return -1;
    if (name == NULL || name[0] == '\0')
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_which_approach));
    to = cleared ? sim_slot(s, fapp_airport(s, c, name)) : -1;
    if (to >= 0) /* it belongs there from now on; or later, if it cannot now */
        (void)sim_rebind(s, c, (unsigned)to);
    return fapp_load(s, c, name, from, cleared, NULL, a);
}

void fms_chosen(sbx_sim *s, ac *c, const char *runway)
{
    const sbx_nav_route *f;
    fms_answer a;
    if (c->chose[0] == '\0' || c->plan == NULL || !c->pub.on_ground)
        return;
    f = strcmp(c->plan->arr, c->chose_to) == 0 ? approach_named(s, c->chose_to, c->chose) : NULL;
    if (f != NULL && (runway[0] == '\0' || strcmp(f->rwy, runway) == 0)) { /* also when it is in the plan: it can begin elsewhere now */
        memset(&a, 0, sizeof a);
        if (fapp_load(s, c, c->chose, c->chose_from[0] != '\0' ? c->chose_from : NULL, 0, c->chose_to, &a) == 0)
            return;
    }
    c->chose[0] = '\0';
}

int fms_straight_in(sbx_sim *s, ac *c, fms_answer *a)
{
    int leg = c->fms.leg, now = 0, cut = 0;
    size_t i;
    fdraft d;
    fplan *p;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    fdraft_init(&d, c->plan);
    for (i = (size_t)leg; i + 1u < d.n && d.v[i].sec != FSEC_MISSED && (c->plan->faf >= c->plan->n || i <= c->plan->faf + (size_t)cut);) {
        fleg *l = &d.v[i], *was = i > (size_t)leg ? l - 1 : NULL, *next = l + 1;
        if (l->sec != FSEC_APPROACH || (l->d.term != SBX_PT_PI && l->d.term != SBX_PT_HF)) {
            i++;
            continue;
        }
        if (i == (size_t)leg)
            now = 1;
        if (was != NULL && fleg_ends_at_fix(was) && l->d.alt != SBX_ALT_NONE && was->d.alt == SBX_ALT_NONE) {
            was->d.alt = l->d.alt;
            was->d.alt1 = l->d.alt1;
            was->d.alt2 = l->d.alt2;
        }
        next->d.flags |= l->d.flags & SBX_NL_FAF;
        fdraft_cut(&d, i, i + 1u);
        cut++;
        /* the way back from the turn ended where it began */
        if (was != NULL && i + 1u < d.n && fleg_ends_at_fix(was) && fleg_ends_at_fix(&d.v[i]) && !fleg_is_hold(&d.v[i]) && fms_same_place(&was->fix, &d.v[i].fix)) {
            const fleg back = d.v[i];
            was->d.flags = (uint16_t)((was->d.flags | back.d.flags) & ~(unsigned)SBX_NL_OVERFLY);
            if (back.d.alt != SBX_ALT_NONE) {
                was->d.alt = back.d.alt;
                was->d.alt1 = back.d.alt1;
                was->d.alt2 = back.d.alt2;
            }
            if (back.d.spd != SBX_SPD_NONE) {
                was->d.spd = back.d.spd;
                was->d.kt = back.d.kt;
            }
            fdraft_cut(&d, i, i + 1u);
        }
    }
    if (cut == 0) {
        fdraft_free(&d);
        return 0;
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return fms_refuse(s, a, "%s", d.err == 2 ? TL(s->cfg.lang, sweatbox_fms_too_long) : TL(s->cfg.lang, sweatbox_fms_no_memory));
    fms_take(s, c, p, leg, now ? FHOW_PLAN : -1, 0.0, c->nav == NAV_FMS);
    return 0;
}

int fms_clear_approach(sbx_sim *s, ac *c, fms_answer *a)
{
    const fplan *p = c->plan;
    size_t i;
    int to;
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    if (p->app[0] == '\0' || c->fms.around)
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_none_expected));
    to = sim_slot(s, p->arr);
    if (to >= 0) /* as in fms_approach */
        (void)sim_rebind(s, c, (unsigned)to);
    if (c->nav == NAV_FMS && (size_t)c->fms.leg + 1u == p->app_at && p->app_at < p->n && fdest_is_airport(p, &p->v[c->fms.leg]) && p->v[c->fms.leg].gap) {
        /* "to the airport" was all that was known: not over it first, but to where the approach begins, as was said */
        char id[8], from[8];
        copy_str(id, sizeof id, p->app);
        copy_str(from, sizeof from, p->app_trans[0] != '\0' ? p->app_trans : fleg_ends_at_fix(&p->v[p->app_at]) ? p->v[p->app_at].fix.id : "");
        return fapp_load(s, c, id, from, 1, p->arr, a);
    }
    if (c->nav != NAV_FMS && !c->fms.join) {
        char id[8];
        copy_str(id, sizeof id, p->app);
        return fapp_load(s, c, id, NULL, 1, p->arr, a);
    }
    for (i = (size_t)c->fms.leg; i < p->app_at && i < p->n; i++)
        if (p->v[i].gap && i + 1u == p->app_at) { /* it knows now how to go on */
            fdraft d;
            fplan *q;
            fdraft_init(&d, p);
            if (!d.err && i > (size_t)c->fms.leg && fdest_is_airport(p, &p->v[i])) { /* the airport itself: not over it first */
                fdraft_cut(&d, i, i + 1u);
                if (i < d.n && d.v[i].d.term == SBX_PT_DF)
                    d.v[i].d.term = SBX_PT_TF;
                i--;
            }
            if (!d.err)
                d.v[i].gap = 0;
            q = fdraft_plan(s, &d);
            if (q == NULL)
                return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_memory));
            fms_take(s, c, q, c->fms.leg, -1, 0.0, 0);
            break;
        }
    if (c->nav == NAV_FMS && (size_t)c->fms.leg < c->plan->n && fleg_is_hold(&c->plan->v[c->fms.leg]) && c->fms.hold_out == 0)
        c->fms.hold_out = 1;
    cleared_to(s, c, 1);
    return 0;
}

int fms_localizer(sbx_sim *s, ac *c, const char *runway, fms_answer *a)
{
    char name[12];
    const char *apt;
    if (fms_has_data(s, a) != 0 || fms_flying(s, c, a) != 0)
        return -1;
    if (runway == NULL || runway[0] == '\0')
        runway = c->plan != NULL ? c->plan->rwy_arr : "";
    if (runway[0] == '\0')
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_which_runway));
    apt = fapp_airport(s, c, runway);
    text_snprintf(name, sizeof name, "LOC%s", runway);
    if (approach_named(s, apt, name) == NULL)
        copy_str(name, sizeof name, runway); /* there is none: the final course of what there is */
    return fapp_load(s, c, name, "VECTORS", 2, apt, a);
}

/* The runway's final has taken over: back to the end of its approach, on the course that it flies. */
static void back_to_plan(sbx_sim *s, ac *c)
{
    pattern_leave(c);
    fly_free(c);
    c->pub.st = SBX_ST_FLYING;
    if (c->plan->map < c->plan->n)
        fms_take(s, c, c->plan, (int)c->plan->map, FHOW_COURSE, air_way(c), 1);
}

int fms_cancel_approach(sbx_sim *s, ac *c, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (c->plan == NULL || c->fms.cleared == 0)
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_not_cleared));
    if (on_final(c))
        back_to_plan(s, c);
    c->fms.cleared = 0;
    c->fms.circle = 0;
    c->fms.tan_gp = 0.0;
    if (c->fms.vnav == VNAV_GLIDE || (fabs(c->pub.vs_fpm) > 200.0 && !c->fms.given)) {
        c->hold_alt = fms_settled(c);
        c->fms.vnav = VNAV_OFF;
    }
    fms_goal(s, c);
    return 0;
}

/* So far from its runway it can still change to another one, feet. */
#define CHANGE_FT (1.6 * NM_FT)

/* Another runway to land on. side: one beside that of the approach. */
static int other_runway(sbx_sim *s, ac *c, const char *runway, int side, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    rwview v, w;
    char rw[4], its[4]; /* its: the one that it comes in to now */
    int final = on_final(c);
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    if (c->plan->app[0] == '\0' || c->fms.around)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_none_expected));
    if (s->nfield > 1u && fms_not_here(s, c->plan)) { /* a runway of the airport that the approach leads to */
        int to = sim_slot(s, c->plan->arr);
        if (to < 0 || sim_rebind(s, c, (unsigned)to) != 0)
            return fms_refuse(s, a, TL(l, sweatbox_fms_no_runway), c->plan->arr, runway);
    }
    fms_rwy(its, final ? rw_name(&s->f->g, c->rw_surf, c->rw_end) : c->plan->rwy_arr);
    fms_rwy(rw, runway);
    if (rw[0] == '\0' || !sim_have(s) || rw_find(&s->f->g, rw, &v) != 0)
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_runway), s->f->apt.icao, rw);
    if (side) {
        if (rw_find(&s->f->g, its, &w) != 0 || fabs(sbx_angle(v.course, w.course)) > 15.0 ||
            fabs(rw_w(&w, rw_at(&v, v.thr, 0.0))) > 1.2 * NM_FT)
            return fms_refuse(s, a, TL(l, sweatbox_fms_not_beside), rw, its, rw);
    }
    if (final && strcmp(rw, its) == 0)
        return 0;
    if (final) { /* off the final of the runway, and on along the approach until it is on the other one's */
        if (rw_view(&s->f->g, c->rw_surf, c->rw_end, &w) != 0 || w.thr - rw_u(&w, c->p) < CHANGE_FT)
            return fms_refuse(s, a, TL(l, sweatbox_fms_too_near_to_change), its, rw);
        c->hold_alt = fmin(c->hold_alt, c->pub.alt_ft);
        back_to_plan(s, c);
        cleared_to(s, c, 1);
    }
    if (strcmp(rw, c->plan->rwy_arr) == 0) {
        c->fms.circle = 0;
        return 0;
    }
    c->fms.circle = v.surf + 1;
    c->fms.circle_end = v.end;
    return 0;
}

int fms_circle(sbx_sim *s, ac *c, const char *runway, fms_answer *a) { return other_runway(s, c, runway, 0, a); }
int fms_sidestep(sbx_sim *s, ac *c, const char *runway, fms_answer *a) { return other_runway(s, c, runway, 1, a); }

int fms_can_miss(const ac *c)
{
    const fplan *p = c->plan;
    if (p == NULL || c->pub.on_ground || p->missed_at >= p->n || c->fms.around)
        return 0;
    return on_final(c) || (c->nav == NAV_FMS && (size_t)c->fms.leg >= p->app_at && (size_t)c->fms.leg < p->missed_at);
}

int fms_missed(sbx_sim *s, ac *c, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0 && !on_final(c))
        return -1;
    a->err[0] = '\0';
    if (!fms_can_miss(c) || !fms_around(s, c))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_missed));
    return 0;
}
