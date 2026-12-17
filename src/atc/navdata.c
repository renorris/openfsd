/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* NavData.dat (navdata.h): a protocol buffer read field by field.
 *
 *   NavDataSet { 1 Airport; 2 Fix; 3 Airway; 4 Sid; 5 Star }    (repeated)
 *   Airport    { 1 faaId; 2 icaoId; 3 artccId; 4 name; 5 double elevation;
 *                6 GeoPoint location; 7 repeated Runway }
 *   Runway     { 1 id; 2 double trueHeading; 3 int32 landingDistance;
 *                4 int32 width; 5 GeoPoint start; 6 GeoPoint end }
 *   Fix        { 1 id; 2 GeoPoint location }
 *   Airway     { 1 id; 2 repeated string fixes }
 *   Sid        { 1 id; 2 repeated string body; 3 repeated Transition }
 *   Star       { 1 id; 2 repeated Transition; 3 repeated string body }
 *   Transition { 1 repeated string fixes }
 *   GeoPoint   { 1 double lat; 2 double lon }
 *
 * Unknown fields are skipped; a field of a known number with another wire
 * type makes the file invalid. */
#include "atc/navdata.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atc/magvar.h"

#define MAX_ITEMS 4000000u

typedef struct {
    const uint8_t *p, *end;
} pb;

enum { WT_VARINT = 0, WT_FIXED64 = 1, WT_LEN = 2, WT_FIXED32 = 5 };

static int pb_varint(pb *r, uint64_t *out)
{
    uint64_t v = 0;
    unsigned shift = 0;
    while (r->p < r->end && shift < 64) {
        uint8_t b = *r->p++;
        v |= (uint64_t)(b & 0x7fu) << shift;
        if (!(b & 0x80u)) {
            *out = v;
            return 0;
        }
        shift += 7;
    }
    return -1;
}

/* The next field: its number, wire type, and its bytes (WT_LEN, the eight
 * of WT_FIXED64) or value (WT_VARINT, in sub->iv). */
typedef struct {
    const uint8_t *p, *end;
    uint64_t iv;
} pbv;

static int pb_field(pb *r, uint32_t *num, unsigned *wt, pbv *sub)
{
    uint64_t k, len;
    if (pb_varint(r, &k) != 0 || (k >> 3) == 0 || (k >> 3) > 0x1fffffffu)
        return -1;
    *num = (uint32_t)(k >> 3);
    *wt = (unsigned)(k & 7u);
    sub->p = sub->end = r->p;
    sub->iv = 0;
    switch (*wt) {
    case WT_VARINT: return pb_varint(r, &sub->iv);
    case WT_FIXED64:
        if (r->end - r->p < 8)
            return -1;
        sub->p = r->p;
        sub->end = r->p + 8;
        r->p += 8;
        return 0;
    case WT_FIXED32:
        if (r->end - r->p < 4)
            return -1;
        r->p += 4;
        return 0;
    case WT_LEN:
        if (pb_varint(r, &len) != 0 || len > (uint64_t)(r->end - r->p))
            return -1;
        sub->p = r->p;
        sub->end = r->p + len;
        r->p += len;
        return 0;
    default: return -1;
    }
}

static double pb_double(const pbv *s)
{
    uint64_t u = 0;
    double d;
    int i;
    for (i = 7; i >= 0; i--)
        u = u << 8 | s->p[i];
    memcpy(&d, &u, sizeof d);
    return d;
}

static int pb_str(const pbv *s, char *out, size_t cap)
{
    size_t n = (size_t)(s->end - s->p), i;
    if (n >= cap)
        return -1;
    for (i = 0; i < n; i++)
        if (s->p[i] < 0x20 || s->p[i] == 0x7f)
            return -1;
    memcpy(out, s->p, n);
    out[n] = '\0';
    return 0;
}

typedef struct {
    nas_navdata *nav;
    size_t capt, crw, cfix, cawy, csid, cstar, ctrans, cnames;
    char *err;
    size_t cap;
    int bad;
} rd;

static void fail(rd *r, const char *what)
{
    size_t n;
    if (r->bad)
        return;
    r->bad = 1;
    if (r->cap == 0)
        return;
    n = strlen(what);
    if (n >= r->cap)
        n = r->cap - 1u;
    memcpy(r->err, what, n);
    r->err[n] = '\0';
}

static void *grow(rd *r, void *p, size_t *cap, size_t n, size_t sz)
{
    size_t c;
    void *q;
    if (n < *cap)
        return p;
    if (n >= MAX_ITEMS) {
        fail(r, "too many items");
        return NULL;
    }
    c = *cap ? *cap * 2u : 64u;
    q = realloc(p, c * sz);
    if (q == NULL) {
        fail(r, "out of memory");
        return NULL;
    }
    *cap = c;
    return q;
}

static int read_geo(rd *r, pbv sv, nas_geo *g)
{
    uint32_t num;
    unsigned wt;
    pbv v;
    pb s;
    s.p = sv.p;
    s.end = sv.end;
    g->lat = g->lon = 0.0;
    while (s.p < s.end) {
        if (pb_field(&s, &num, &wt, &v) != 0) {
            fail(r, "bad location");
            return 0;
        }
        if ((num == 1 || num == 2) && wt != WT_FIXED64) {
            fail(r, "bad location");
            return 0;
        }
        if (num == 1)
            g->lat = pb_double(&v);
        else if (num == 2)
            g->lon = pb_double(&v);
    }
    if (!(g->lat >= -90.0 && g->lat <= 90.0 && g->lon >= -180.0 && g->lon <= 180.0)) {
        fail(r, "location out of range");
        return 0;
    }
    return 1;
}

static int add_name(rd *r, pbv s)
{
    nas_navdata *nav = r->nav;
    void *q = grow(r, nav->names, &r->cnames, nav->nnames, sizeof *nav->names);
    if (q == NULL)
        return -1;
    nav->names = q;
    if (pb_str(&s, nav->names[nav->nnames], sizeof nav->names[0]) != 0) {
        fail(r, "fix id too long");
        return -1;
    }
    nav->nnames++;
    return 0;
}

static void read_runway(rd *r, pbv sv)
{
    pb s;
    nas_navdata *nav = r->nav;
    nas_runway w;
    uint32_t num;
    unsigned wt;
    void *q;
    memset(&w, 0, sizeof w);
    s.p = sv.p;
    s.end = sv.end;
    while (s.p < s.end && !r->bad) {
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0) {
            fail(r, "bad runway");
            return;
        }
        if ((num == 1 || num == 5 || num == 6) && wt != WT_LEN) {
            fail(r, "bad runway");
            return;
        }
        if (num == 2 && wt != WT_FIXED64) {
            fail(r, "bad runway");
            return;
        }
        if ((num == 3 || num == 4) && wt != WT_VARINT) {
            fail(r, "bad runway");
            return;
        }
        switch (num) {
        case 1:
            if (pb_str(&v, w.id, sizeof w.id) != 0)
                fail(r, "runway id too long");
            break;
        case 2: w.true_heading = pb_double(&v); break;
        case 3: w.lda_ft = (int32_t)(uint32_t)v.iv; break;
        case 4: w.width_ft = (int32_t)(uint32_t)v.iv; break;
        case 5: w.has_start = read_geo(r, v, &w.start); break;
        case 6: w.has_end = read_geo(r, v, &w.end); break;
        default: break;
        }
    }
    if (r->bad)
        return;
    q = grow(r, nav->rw, &r->crw, nav->nrw, sizeof *nav->rw);
    if (q == NULL)
        return;
    nav->rw = q;
    nav->rw[nav->nrw++] = w;
}

static void read_airport(rd *r, pbv sv)
{
    pb s;
    nas_navdata *nav = r->nav;
    nas_airport a;
    uint32_t num;
    unsigned wt;
    void *q;
    memset(&a, 0, sizeof a);
    a.rw0 = nav->nrw;
    s.p = sv.p;
    s.end = sv.end;
    while (s.p < s.end && !r->bad) {
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0) {
            fail(r, "bad airport");
            return;
        }
        if (((num >= 1 && num <= 4) || num == 6 || num == 7) && wt != WT_LEN) {
            fail(r, "bad airport");
            return;
        }
        if (num == 5 && wt != WT_FIXED64) {
            fail(r, "bad airport");
            return;
        }
        switch (num) {
        case 1:
            if (pb_str(&v, a.faa, sizeof a.faa) != 0)
                fail(r, "airport id too long");
            break;
        case 2:
            if (pb_str(&v, a.icao, sizeof a.icao) != 0)
                fail(r, "airport id too long");
            break;
        case 3:
            if (pb_str(&v, a.artcc, sizeof a.artcc) != 0)
                fail(r, "ARTCC id too long");
            break;
        case 4:
            if (pb_str(&v, a.name, sizeof a.name) != 0)
                fail(r, "airport name too long");
            break;
        case 5: a.elevation_ft = pb_double(&v); break;
        case 6: a.has_loc = read_geo(r, v, &a.loc); break;
        case 7: read_runway(r, v); break;
        default: break;
        }
    }
    if (r->bad)
        return;
    a.nrw = nav->nrw - a.rw0;
    q = grow(r, nav->apt, &r->capt, nav->napt, sizeof *nav->apt);
    if (q == NULL)
        return;
    nav->apt = q;
    nav->apt[nav->napt++] = a;
}

static void read_fix(rd *r, pbv sv)
{
    pb s;
    nas_navdata *nav = r->nav;
    nas_fix f;
    uint32_t num;
    unsigned wt;
    void *q;
    memset(&f, 0, sizeof f);
    s.p = sv.p;
    s.end = sv.end;
    while (s.p < s.end && !r->bad) {
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0 || ((num == 1 || num == 2) && wt != WT_LEN)) {
            fail(r, "bad fix");
            return;
        }
        if (num == 1 && pb_str(&v, f.id, sizeof f.id) != 0)
            fail(r, "fix id too long");
        else if (num == 2)
            (void)read_geo(r, v, &f.loc);
    }
    if (r->bad || f.id[0] == '\0')
        return; /* a fix without an id: nothing can name it */
    q = grow(r, nav->fix, &r->cfix, nav->nfix, sizeof *nav->fix);
    if (q == NULL)
        return;
    nav->fix = q;
    nav->fix[nav->nfix++] = f;
}

/* A list of strings (field strf) and an id (field 1, when idf): an airway
 * or a transition. */
static void read_list(rd *r, pbv sv, int idf, uint32_t strf, nas_fixlist *out)
{
    pb s;
    uint32_t num;
    unsigned wt;
    memset(out, 0, sizeof *out);
    out->f0 = r->nav->nnames;
    s.p = sv.p;
    s.end = sv.end;
    while (s.p < s.end && !r->bad) {
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0 || ((num == strf || (idf && num == 1)) && wt != WT_LEN)) {
            fail(r, "bad fix list");
            return;
        }
        if (idf && num == 1) {
            if (pb_str(&v, out->id, sizeof out->id) != 0)
                fail(r, "id too long");
        } else if (num == strf) {
            (void)add_name(r, v);
        }
    }
    out->nf = r->nav->nnames - out->f0;
}

static void read_airway(rd *r, pbv sv)
{
    nas_fixlist a;
    void *q;
    read_list(r, sv, 1, 2, &a);
    if (r->bad)
        return;
    q = grow(r, r->nav->awy, &r->cawy, r->nav->nawy, sizeof *r->nav->awy);
    if (q == NULL)
        return;
    r->nav->awy = q;
    r->nav->awy[r->nav->nawy++] = a;
}

/* A SID (body 2, transitions 3) or a STAR (transitions 2, body 3). The body
 * strings and transitions may come in any order: transitions go to their
 * own array, so the body is read in a first pass and the transitions in a
 * second. */
static void read_proc(rd *r, pbv sv, int star)
{
    pb s;
    nas_navdata *nav = r->nav;
    uint32_t bodyf = star ? 3u : 2u, transf = star ? 2u : 3u, num;
    unsigned wt;
    nas_proc p;
    pb t;
    void *q;
    memset(&p, 0, sizeof p);
    p.b0 = nav->nnames;
    s.p = sv.p;
    s.end = sv.end;
    while (s.p < s.end && !r->bad) {
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0 || ((num >= 1 && num <= 3) && wt != WT_LEN)) {
            fail(r, "bad procedure");
            return;
        }
        if (num == 1) {
            if (pb_str(&v, p.id, sizeof p.id) != 0)
                fail(r, "procedure id too long");
        } else if (num == bodyf) {
            (void)add_name(r, v);
        }
    }
    p.nb = nav->nnames - p.b0;
    p.t0 = nav->ntrans;
    t.p = sv.p;
    t.end = sv.end;
    while (t.p < t.end && !r->bad) {
        pbv v;
        if (pb_field(&t, &num, &wt, &v) != 0)
            return;
        if (num == transf) {
            nas_fixlist x;
            read_list(r, v, 0, 1, &x);
            if (r->bad)
                return;
            q = grow(r, nav->trans, &r->ctrans, nav->ntrans, sizeof *nav->trans);
            if (q == NULL)
                return;
            nav->trans = q;
            nav->trans[nav->ntrans++] = x;
        }
    }
    p.nt = nav->ntrans - p.t0;
    if (r->bad)
        return;
    if (star) {
        q = grow(r, nav->star, &r->cstar, nav->nstar, sizeof *nav->star);
        if (q == NULL)
            return;
        nav->star = q;
        nav->star[nav->nstar++] = p;
    } else {
        q = grow(r, nav->sid, &r->csid, nav->nsid, sizeof *nav->sid);
        if (q == NULL)
            return;
        nav->sid = q;
        nav->sid[nav->nsid++] = p;
    }
}

/* ---- indexes ----------------------------------------------------------------------- */

/* Sorting by a key, file order kept among equal keys. */
typedef struct {
    const char *key;
    size_t i;
} skey;

static int cmp_skey(const void *x, const void *y)
{
    const skey *a = x, *b = y;
    int c = strcmp(a->key, b->key);
    if (c != 0)
        return c;
    return a->i < b->i ? -1 : a->i > b->i;
}

static int build_index(nas_navdata *nav)
{
    size_t n = nav->nfix > nav->napt ? nav->nfix : nav->napt, i;
    skey *k;
    if (n == 0)
        return 0;
    k = malloc(n * sizeof *k);
    if (k == NULL)
        return -1;
    if (nav->nfix > 1) {
        nas_fix *f = malloc(nav->nfix * sizeof *f);
        if (f == NULL) {
            free(k);
            return -1;
        }
        for (i = 0; i < nav->nfix; i++) {
            k[i].key = nav->fix[i].id;
            k[i].i = i;
        }
        qsort(k, nav->nfix, sizeof *k, cmp_skey);
        for (i = 0; i < nav->nfix; i++)
            f[i] = nav->fix[k[i].i];
        free(nav->fix);
        nav->fix = f;
    }
    if (nav->napt > 0) {
        nav->by_faa = malloc(nav->napt * sizeof *nav->by_faa);
        nav->by_icao = malloc(nav->napt * sizeof *nav->by_icao);
        if (nav->by_faa == NULL || nav->by_icao == NULL) {
            free(k);
            return -1;
        }
        for (i = 0; i < nav->napt; i++) {
            k[i].key = nav->apt[i].faa;
            k[i].i = i;
        }
        qsort(k, nav->napt, sizeof *k, cmp_skey);
        for (i = 0; i < nav->napt; i++)
            nav->by_faa[i] = k[i].i;
        for (i = 0; i < nav->napt; i++) {
            k[i].key = nav->apt[i].icao;
            k[i].i = i;
        }
        qsort(k, nav->napt, sizeof *k, cmp_skey);
        for (i = 0; i < nav->napt; i++)
            nav->by_icao[i] = k[i].i;
    }
    free(k);
    return 0;
}

int nas_navdata_parse(nas_navdata *nav, const uint8_t *p, size_t n, char *err, size_t cap)
{
    rd r;
    pb s;
    memset(nav, 0, sizeof *nav);
    memset(&r, 0, sizeof r);
    r.nav = nav;
    r.err = err;
    r.cap = cap;
    if (cap > 0)
        err[0] = '\0';
    s.p = p;
    s.end = p + n;
    while (s.p < s.end && !r.bad) {
        uint32_t num;
        unsigned wt;
        pbv v;
        if (pb_field(&s, &num, &wt, &v) != 0) {
            fail(&r, "not a navigation data file");
            break;
        }
        if (num >= 1 && num <= 5 && wt != WT_LEN) {
            fail(&r, "not a navigation data file");
            break;
        }
        switch (num) {
        case 1: read_airport(&r, v); break;
        case 2: read_fix(&r, v); break;
        case 3: read_airway(&r, v); break;
        case 4: read_proc(&r, v, 0); break;
        case 5: read_proc(&r, v, 1); break;
        default: break;
        }
    }
    if (!r.bad && build_index(nav) != 0)
        fail(&r, "out of memory");
    if (r.bad) {
        nas_navdata_free(nav);
        return -1;
    }
    return 0;
}

void nas_navdata_free(nas_navdata *nav)
{
    free(nav->apt);
    free(nav->rw);
    free(nav->fix);
    free(nav->awy);
    free(nav->sid);
    free(nav->star);
    free(nav->trans);
    free(nav->names);
    free(nav->by_faa);
    free(nav->by_icao);
    memset(nav, 0, sizeof *nav);
}

/* ---- lookups ----------------------------------------------------------------------- */

static const nas_airport *apt_search(const nas_navdata *nav, const size_t *ix, int icao, const char *id)
{
    size_t lo = 0, hi = nav->napt;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const nas_airport *a = &nav->apt[ix[mid]];
        int c = strcmp(icao ? a->icao : a->faa, id);
        if (c == 0)
            return a;
        if (c < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

const nas_airport *nas_navdata_airport(const nas_navdata *nav, const char *id)
{
    const nas_airport *a;
    if (nav == NULL || nav->napt == 0 || id == NULL || id[0] == '\0')
        return NULL;
    a = apt_search(nav, nav->by_faa, 0, id);
    return a ? a : apt_search(nav, nav->by_icao, 1, id);
}

const nas_runway *nas_navdata_runway(const nas_navdata *nav, const nas_airport *a, const char *id)
{
    size_t i;
    for (i = 0; nav != NULL && a != NULL && i < a->nrw; i++)
        if (strcmp(nav->rw[a->rw0 + i].id, id) == 0)
            return &nav->rw[a->rw0 + i];
    return NULL;
}

/* The first fix with this id (sorted): its index, or nfix. */
static size_t fix_first(const nas_navdata *nav, const char *id)
{
    size_t lo = 0, hi = nav->nfix;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (strcmp(nav->fix[mid].id, id) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo < nav->nfix && strcmp(nav->fix[lo].id, id) == 0 ? lo : nav->nfix;
}

const nas_fix *nas_navdata_fix(const nas_navdata *nav, const char *id, const nas_geo *near)
{
    size_t i, best = SIZE_MAX;
    double bd = 0;
    if (nav == NULL || id == NULL || id[0] == '\0')
        return NULL;
    i = fix_first(nav, id);
    if (i == nav->nfix)
        return NULL;
    if (near == NULL)
        return &nav->fix[i];
    for (; i < nav->nfix && strcmp(nav->fix[i].id, id) == 0; i++) {
        double d = nas_dist_nm(near->lat, near->lon, nav->fix[i].loc.lat, nav->fix[i].loc.lon);
        if (best == SIZE_MAX || d < bd) {
            best = i;
            bd = d;
        }
    }
    return &nav->fix[best];
}

static const nas_fixlist *list_find(const nas_fixlist *l, size_t n, const char *id)
{
    size_t i;
    for (i = 0; id != NULL && i < n; i++)
        if (strcmp(l[i].id, id) == 0)
            return &l[i];
    return NULL;
}

static const nas_proc *proc_find(const nas_proc *l, size_t n, const char *id)
{
    size_t i;
    for (i = 0; id != NULL && i < n; i++)
        if (strcmp(l[i].id, id) == 0)
            return &l[i];
    return NULL;
}

const nas_fixlist *nas_navdata_airway(const nas_navdata *nav, const char *id)
{
    return nav ? list_find(nav->awy, nav->nawy, id) : NULL;
}
const nas_proc *nas_navdata_sid(const nas_navdata *nav, const char *id)
{
    return nav ? proc_find(nav->sid, nav->nsid, id) : NULL;
}
const nas_proc *nas_navdata_star(const nas_navdata *nav, const char *id)
{
    return nav ? proc_find(nav->star, nav->nstar, id) : NULL;
}

static int navaid_id(const char *id)
{
    size_t n = strlen(id), i;
    if (n < 2 || n > 3)
        return 0;
    for (i = 0; i < n; i++)
        if (!(id[i] >= 'A' && id[i] <= 'Z'))
            return 0;
    return 1;
}

const nas_fix *nas_navdata_navaid_near(const nas_navdata *nav, nas_geo p, double max_nm)
{
    const nas_fix *best = NULL;
    double bd = max_nm;
    size_t i;
    for (i = 0; nav != NULL && i < nav->nfix; i++) {
        double d;
        if (!navaid_id(nav->fix[i].id))
            continue;
        d = nas_dist_nm(p.lat, p.lon, nav->fix[i].loc.lat, nav->fix[i].loc.lon);
        if (d <= bd) {
            bd = d;
            best = &nav->fix[i];
        }
    }
    return best;
}

int nas_navdata_frd(const nas_navdata *nav, nas_geo p, double max_nm, double year, char *out, size_t cap)
{
    const nas_fix *f = nas_navdata_navaid_near(nav, p, max_nm);
    if (cap > 0)
        out[0] = '\0';
    if (f == NULL)
        return -1;
    nas_frd_text(out, cap, f->id, f->loc.lat, f->loc.lon, p.lat, p.lon, nas_magvar(f->loc.lat, f->loc.lon, year));
    return 0;
}

/* ---- distances and FRDs ---- */

static void frd_copy(char *dst, size_t cap, const char *src)
{
    size_t k = src ? strlen(src) : 0;
    if (k >= cap)
        k = cap - 1u;
    if (k)
        memcpy(dst, src, k);
    dst[k] = '\0';
}

double nas_dist_nm(double lat1, double lon1, double lat2, double lon2)
{
    double dlat = (lat2 - lat1) * 60.0;
    double dlon = (lon2 - lon1);
    double c = cos((lat1 + lat2) * 0.5 * (3.14159265358979323846 / 180.0));
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    dlon *= 60.0 * c;
    return sqrt(dlat * dlat + dlon * dlon);
}

void nas_frd_text(char *out, size_t cap, const char *fix, double flat, double flon, double lat, double lon, double var)
{
    const double pi = 3.14159265358979323846;
    double dlat = (lat - flat) * 60.0, dlon = lon - flon, d, brg;
    int ib, id;
    char num[8];
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    dlon *= 60.0 * cos((lat + flat) * 0.5 * (pi / 180.0));
    d = sqrt(dlat * dlat + dlon * dlon);
    brg = fmod(atan2(dlon, dlat) * (180.0 / pi) - var, 360.0);
    if (brg < 0.0)
        brg += 360.0;
    ib = (int)floor(brg + 0.5) % 360;
    if (ib == 0)
        ib = 360;
    id = (int)floor(d + 0.5);
    if (id > 999)
        id = 999;
    frd_copy(out, cap, fix);
    num[0] = (char)('0' + ib / 100);
    num[1] = (char)('0' + ib / 10 % 10);
    num[2] = (char)('0' + ib % 10);
    num[3] = (char)('0' + id / 100);
    num[4] = (char)('0' + id / 10 % 10);
    num[5] = (char)('0' + id % 10);
    num[6] = '\0';
    {
        size_t n = strlen(out);
        if (n < cap)
            frd_copy(out + n, cap - n, num);
    }
}

int nas_navdata_same_airport(const nas_navdata *nav, const char *x, const char *y)
{
    const nas_airport *p, *q;
    if (x[0] == '\0' || y[0] == '\0')
        return 0;
    if (strcmp(x, y) == 0)
        return 1;
    p = nas_navdata_airport(nav, x);
    q = nas_navdata_airport(nav, y);
    if (p != NULL && q != NULL)
        return p == q;
    /* without the navigation data: a US airport's ICAO form of its FAA id */
    if (strlen(x) == strlen(y) + 1u && x[0] == 'K' && strcmp(x + 1, y) == 0)
        return 1;
    return strlen(y) == strlen(x) + 1u && y[0] == 'K' && strcmp(y + 1, x) == 0;
}
