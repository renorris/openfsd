/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data as a file (docs/sweatbox-files.md, "Navigation data").
 *
 *     magic (8 bytes), version, length of the file, sections, CRC-32 of all before it
 *     a section: its name (4 letters), the length of what follows, that
 *
 * Fixed numbers are 32 bits, the lowest byte first. The others are varints: seven bits in a
 * byte, the lowest first, the top bit says that more come; "signed" ones have their sign in the
 * lowest bit. A text is its length in one byte, and its bytes. Coordinates are 1e-7 degrees in 32
 * bits: a centimetre.
 *
 * Room to grow: a reader skips sections that it does not know, and what follows in ABOU behind the
 * fields it knows. The version goes up only when an older reader would get it wrong.
 *
 * What is read comes from other people. Counts are held against the bytes that are left before
 * anything is allocated, and nothing is used that nav_*_ok (navrule.c) has not seen. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/navset.h"
#include "text/sweatbox.h"

#define VERSION 1u
#define HEAD 16u             /* magic, version, length */
#define TAIL 4u
#define SECTION 8u           /* before what is in it */

/* As PNG has it: no text, and not the same after a transfer that changes line ends. */
static const unsigned char magic[8] = {0x8F, 'O', 'F', 'N', 'V', 0x0D, 0x0A, 0x1A};

static uint32_t crc32(const unsigned char *p, size_t n)
{
    static const uint32_t t[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
                                   0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFu;
    while (n-- > 0) {
        c ^= *p++;
        c = c >> 4 ^ t[c & 15u];
        c = c >> 4 ^ t[c & 15u];
    }
    return ~c;
}

/* ---- what is said about a point, a leg, a hold: bit by bit --------------------------------- */

enum { PF_VAR = 1, PF_NAME = 2, PF_KHZ = 4, PF_ELEV = 8, PF_DME = 16, PF_TA = 32, PF_TL = 64, /* one byte is enough for most */
       PF_COURSE = 128, PF_GS = 256, PF_LENGTH = 512, PF_TCH = 1024, PF_GLIDE = 2048, PF_ALL = 4095 };
enum { L_FIX = 1, L_ALT = 2, L_COURSE = 4, L_DIST = 8, L_FLAGS = 16, L_SPD = 32, L_VANGLE = 64,
       L_REC = 128, L_THETA = 256, L_RHO = 512, L_CENTER = 1024, L_RADIUS = 2048, L_RNP = 4096, L_ALL = 8191 };
enum { H_LEFT = 1, H_MILES = 2, H_MIN = 4, H_MAX = 8, H_KT = 16, H_ALL = 31 };
enum { A_KIND = 7, A_GROUND = 8, A_APT = 16, A_ALL = 31 };
enum { W_DIR = 3, W_END = 4, W_MIN = 8, W_MAX = 16, W_ALL = 31 }; /* min, max: another one than of the piece before */

/* ---- writing ------------------------------------------------------------------------------- */

static void put_u32(buf *b, uint32_t v)
{
    char c[4];
    c[0] = (char)(v & 0xFFu);
    c[1] = (char)(v >> 8 & 0xFFu);
    c[2] = (char)(v >> 16 & 0xFFu);
    c[3] = (char)(v >> 24);
    buf_put(b, c, sizeof c);
}

static void put_v(buf *b, uint64_t v)
{
    char c[10];
    size_t n = 0;
    for (; v >= 0x80u; v >>= 7)
        c[n++] = (char)(0x80u | (v & 0x7Fu));
    c[n++] = (char)v;
    buf_put(b, c, n);
}

static void put_s(buf *b, int64_t v) { put_v(b, v < 0 ? ((uint64_t)(-(v + 1)) << 1 | 1u) : (uint64_t)v << 1); }

static void put_fixed(buf *b, double v, double per) { put_s(b, nav_fixed(v, per)); }

static void put_text(buf *b, const char *s)
{
    size_t n = strlen(s);
    buf_putc(b, (char)n);
    buf_put(b, s, n);
}

static size_t begin(buf *b, const char *name)
{
    buf_put(b, name, 4);
    put_u32(b, 0);
    return b->len;
}

static void put_at(buf *b, size_t at, uint32_t v)
{
    size_t i;
    for (i = 0; !b->err && i < 4; i++)
        b->p[at + i] = (char)(v >> (8u * i) & 0xFFu);
}

static void end(buf *b, size_t from) { put_at(b, from - 4u, (uint32_t)(b->len - from)); }

/* Regions and airports are named again and again: once in a list, and then by their number there. */
typedef struct {
    char s[5];
} code;

static int by_code(const void *a, const void *b) { return strcmp(((const code *)a)->s, ((const code *)b)->s); }

static uint32_t code_no(const code *v, size_t n, const char *s)
{
    size_t lo = 0, hi = n;
    if (s[0] == '\0')
        return 0;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (strcmp(v[mid].s, s) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return (uint32_t)lo + 1u;
}

static code *codes(const sbx_nav *n, size_t *count)
{
    code *v = calloc(2u * n->npt + 1u, sizeof *v);
    size_t i, m = 0, k = 0;
    if (v == NULL)
        return NULL;
    for (i = 0; i < n->npt; i++) {
        /* most are the same as those of the point before */
        if (n->pt[i].region[0] != '\0' && (i == 0 || strcmp(n->pt[i].region, n->pt[i - 1u].region) != 0))
            memcpy(v[m++].s, n->pt[i].region, sizeof n->pt[i].region);
        if (n->pt[i].apt[0] != '\0' && (i == 0 || strcmp(n->pt[i].apt, n->pt[i - 1u].apt) != 0))
            memcpy(v[m++].s, n->pt[i].apt, sizeof n->pt[i].apt);
    }
    qsort(v, m, sizeof *v, by_code);
    for (i = 0; i < m; i++)
        if (k == 0 || strcmp(v[k - 1u].s, v[i].s) != 0)
            v[k++] = v[i];
    *count = k;
    return v;
}

static void put_point(buf *b, const sbx_nav_pt *p, const char *before, const code *v, size_t nv)
{
    size_t same = 0, len = strlen(p->id);
    unsigned m = 0;
    while (same < len && before[same] == p->id[same])
        same++;
    m |= p->var != 0 ? PF_VAR : 0u;
    m |= p->name[0] != '\0' ? PF_NAME : 0u;
    m |= p->khz != 0 ? PF_KHZ : 0u;
    m |= p->elev_ft != 0 ? PF_ELEV : 0u;
    m |= p->has_dme ? PF_DME : 0u;
    m |= p->trans_alt != 0 ? PF_TA : 0u;
    m |= p->trans_level != 0 ? PF_TL : 0u;
    m |= p->course != 0 ? PF_COURSE : 0u;
    m |= p->gs != 0 ? PF_GS : 0u;
    m |= p->length_ft != 0 ? PF_LENGTH : 0u;
    m |= p->tch_ft != 0 ? PF_TCH : 0u;
    m |= p->has_gs ? PF_GLIDE : 0u;
    buf_putc(b, (char)(p->kind | same << 4));
    put_text(b, p->id + same);
    put_v(b, code_no(v, nv, p->region));
    put_v(b, code_no(v, nv, p->apt));
    put_u32(b, (uint32_t)(int32_t)nav_fixed(p->pos.lat, NAV_PER_DEG));
    put_u32(b, (uint32_t)(int32_t)nav_fixed(p->pos.lon, NAV_PER_DEG));
    put_v(b, m);
    if (m & PF_VAR)
        put_fixed(b, p->var, nav_per_angle(p->kind));
    if (m & PF_NAME)
        put_text(b, p->name);
    if (m & PF_KHZ)
        put_v(b, p->khz);
    if (m & PF_ELEV)
        put_fixed(b, p->elev_ft, 1);
    if (m & PF_TA)
        put_v(b, (uint64_t)p->trans_alt);
    if (m & PF_TL)
        put_v(b, (uint64_t)p->trans_level);
    if (m & PF_COURSE)
        put_fixed(b, p->course, nav_per_angle(p->kind));
    if (m & PF_GS)
        put_fixed(b, p->gs, NAV_PER_ANGLE);
    if (m & PF_LENGTH)
        put_fixed(b, p->length_ft, 1);
    if (m & PF_TCH)
        put_fixed(b, p->tch_ft, 1);
}

static void put_airway(buf *b, const sbx_nav_airway *w)
{
    int32_t min = 0, max = 0;
    int64_t last = 0;
    size_t i;
    put_text(b, w->id);
    put_v(b, w->n);
    for (i = 0; i < w->n; i++) {
        const sbx_nav_awpt *p = &w->p[i];
        unsigned m = p->dir | (p->end ? W_END : 0u);
        if (!p->end)
            m |= (p->min_ft != min ? W_MIN : 0u) | (p->max_ft != max ? W_MAX : 0u);
        buf_putc(b, (char)m);
        put_s(b, (int64_t)p->pt - last);
        last = p->pt;
        if (m & W_MIN)
            put_v(b, (uint64_t)(min = p->min_ft));
        if (m & W_MAX)
            put_v(b, (uint64_t)(max = p->max_ft));
    }
}

static void put_leg(buf *b, const sbx_nav_leg *l)
{
    unsigned m = 0;
    m |= l->fix != SBX_NAV_NONE ? L_FIX : 0u;
    m |= l->alt != SBX_ALT_NONE ? L_ALT : 0u;
    m |= l->course >= 0 ? L_COURSE : 0u;
    m |= l->dist >= 0 ? L_DIST : 0u;
    m |= l->flags != 0 ? L_FLAGS : 0u;
    m |= l->spd != SBX_SPD_NONE ? L_SPD : 0u;
    m |= l->vangle != 0 ? L_VANGLE : 0u;
    m |= l->rec != SBX_NAV_NONE ? L_REC : 0u;
    m |= l->theta >= 0 ? L_THETA : 0u;
    m |= l->rho >= 0 ? L_RHO : 0u;
    m |= l->center != SBX_NAV_NONE ? L_CENTER : 0u;
    m |= l->radius != 0 ? L_RADIUS : 0u;
    m |= l->rnp != 0 ? L_RNP : 0u;
    buf_putc(b, (char)(l->term | (l->turn == 'L' ? 1u : l->turn == 'R' ? 2u : 0u) << 5));
    put_v(b, m);
    if (m & L_FIX)
        put_v(b, l->fix);
    if (m & L_ALT) {
        buf_putc(b, (char)l->alt);
        put_s(b, l->alt1);
        if (l->alt == SBX_ALT_BETWEEN || l->alt == SBX_ALT_GLIDE)
            put_s(b, l->alt2);
    }
    if (m & L_COURSE)
        put_fixed(b, l->course, NAV_PER_ANGLE);
    if (m & L_DIST)
        put_fixed(b, l->dist, NAV_PER_NM);
    if (m & L_FLAGS)
        put_v(b, l->flags);
    if (m & L_SPD) {
        buf_putc(b, (char)l->spd);
        put_v(b, (uint64_t)l->kt);
    }
    if (m & L_VANGLE)
        put_fixed(b, l->vangle, NAV_PER_ANGLE);
    if (m & L_REC)
        put_v(b, l->rec);
    if (m & L_THETA)
        put_fixed(b, l->theta, NAV_PER_ANGLE);
    if (m & L_RHO)
        put_fixed(b, l->rho, NAV_PER_NM);
    if (m & L_CENTER)
        put_v(b, l->center);
    if (m & L_RADIUS)
        put_fixed(b, l->radius, NAV_PER_RADIUS);
    if (m & L_RNP)
        put_fixed(b, l->rnp, NAV_PER_RNP);
}

static void put_hold(buf *b, const sbx_nav_hold *h, uint32_t before)
{
    unsigned m = (h->turn == 'L' ? H_LEFT : 0u) | (h->miles > 0 ? H_MILES : 0u) | (h->min_ft != 0 ? H_MIN : 0u) |
                 (h->max_ft != 0 ? H_MAX : 0u) | (h->kt != 0 ? H_KT : 0u);
    buf_putc(b, (char)m);
    put_v(b, h->fix - before);
    put_fixed(b, h->inbound, NAV_PER_ANGLE);
    put_fixed(b, h->miles > 0 ? h->miles : h->minutes, NAV_PER_NM);
    if (m & H_MIN)
        put_v(b, (uint64_t)h->min_ft);
    if (m & H_MAX)
        put_v(b, (uint64_t)h->max_ft);
    if (m & H_KT)
        put_v(b, (uint64_t)h->kt);
}

/* The corners: each from the one before it, in 1e-4 degrees. */
static void put_space(buf *b, const sbx_nav_space *a)
{
    int64_t lat = 0, lon = 0;
    size_t i;
    buf_putc(b, (char)(a->kind | (a->ground ? A_GROUND : 0u) | (a->apt != SBX_NAV_NONE ? A_APT : 0u)));
    if (!a->ground)
        put_s(b, a->low_ft);
    put_s(b, a->high_ft);
    if (a->apt != SBX_NAV_NONE)
        put_v(b, a->apt);
    put_v(b, a->n);
    for (i = 0; i < a->n; i++) {
        int64_t la = nav_fixed(a->p[i].lat, NAV_PER_CORNER), lo = nav_fixed(a->p[i].lon, NAV_PER_CORNER);
        put_s(b, la - lat);
        put_s(b, lo - lon);
        lat = la;
        lon = lo;
    }
}

static void put_about(buf *b, const sbx_nav_about *a)
{
    put_text(b, a->icao);
    put_text(b, a->cycle);
    put_text(b, a->from);
    put_text(b, a->to);
    put_text(b, a->source);
    put_v(b, a->radius_nm);
    put_v(b, a->apt_nm);
    put_v(b, a->points);
    put_v(b, a->airways);
    put_v(b, a->routes);
    put_v(b, a->legs);
    put_v(b, a->holds);
    put_v(b, a->airports);
}

/* Why b has an error: SBX_TOO_LARGE for its limit, or -1 for the memory. */
static int why_full(buf *b)
{
    b->err = 0;
    return buf_reserve(b, b->limit - b->len) == 0 ? SBX_TOO_LARGE : -1;
}

int nav_put(const sbx_nav *n, buf *b)
{
    const size_t start = b->len;
    size_t s, i, k, nv = 0;
    code *v = codes(n, &nv);
    int rc = 0;
    if (v == NULL) {
        b->err = 1;
        return -1;
    }
    buf_put(b, magic, sizeof magic);
    put_u32(b, VERSION);
    put_u32(b, 0);
    s = begin(b, "ABOU");
    put_about(b, &n->about);
    end(b, s);
    s = begin(b, "CODE");
    put_v(b, nv);
    for (i = 0; i < nv; i++)
        put_text(b, v[i].s);
    end(b, s);
    s = begin(b, "POIN");
    put_v(b, n->npt);
    for (i = 0; i < n->npt; i++)
        put_point(b, &n->pt[i], i > 0 ? n->pt[i - 1u].id : "", v, nv);
    end(b, s);
    s = begin(b, "AIRW");
    put_v(b, n->naw);
    put_v(b, n->nwp);
    for (i = 0; i < n->naw; i++)
        put_airway(b, &n->aw[i]);
    end(b, s);
    s = begin(b, "ROUT");
    put_v(b, n->nrt);
    put_v(b, n->about.legs);
    for (i = 0; i < n->nrt; i++) {
        const sbx_nav_route *r = &n->rt[i], *q = i > 0 ? r - 1 : NULL;
        int same = q != NULL && q->apt == r->apt && strcmp(q->id, r->id) == 0;
        put_v(b, r->apt - (q != NULL ? q->apt : 0u));
        buf_putc(b, (char)((unsigned)r->kind | (unsigned)r->part << 2 | (same ? 0x20u : 0u)));
        if (!same)
            put_text(b, r->id);
        put_text(b, r->trans);
        put_text(b, r->rwy);
        buf_putc(b, r->type);
        put_v(b, r->nleg);
        for (k = 0; k < r->nleg; k++)
            put_leg(b, &r->leg[k]);
    }
    end(b, s);
    s = begin(b, "HOLD");
    put_v(b, n->nhold);
    for (i = 0; i < n->nhold; i++)
        put_hold(b, &n->hold[i], i > 0 ? n->hold[i - 1u].fix : 0u);
    end(b, s);
    if (n->mora != NULL) {
        s = begin(b, "MORA");
        put_s(b, n->mora_lat);
        put_s(b, n->mora_lon);
        put_v(b, (uint64_t)n->mora_nlat);
        put_v(b, (uint64_t)n->mora_nlon);
        for (i = 0; i < (size_t)(n->mora_nlat * n->mora_nlon); i++)
            put_v(b, n->mora[i]);
        end(b, s);
    }
    if (n->about.have_spaces) {
        s = begin(b, "AIRS");
        put_v(b, n->nspace);
        put_v(b, n->ncorner);
        for (i = 0; i < n->nspace; i++)
            put_space(b, &n->space[i]);
        end(b, s);
    }
    free(v);
    put_at(b, start + 12u, (uint32_t)(b->len - start + TAIL));
    if (!b->err)
        put_u32(b, crc32((const unsigned char *)b->p + start, b->len - start));
    if (b->err) {
        b->len = start;
        rc = why_full(b);
        b->err = 1;
    }
    return rc;
}

int sbx_nav_write(const sbx_nav *n, buf *out)
{
    const size_t start = out->len;
    int rc = nav_put(n, out);
    if (rc == 0 && out->len - start > SBX_NAV_FILE_MAX) {
        out->len = start;
        out->err = 1;
        rc = SBX_TOO_LARGE;
    }
    return rc;
}

/* ---- reading: the bytes ----------------------------------------------------------------------- */

typedef struct {
    const unsigned char *p;
    size_t n;                /* that are left */
    int bad;                 /* there was less than was asked for, or it was not what it has to be */
} in;

static unsigned get_byte(in *r)
{
    if (r->n == 0) {
        r->bad = 1;
        return 0;
    }
    r->n--;
    return *r->p++;
}

static uint32_t get_u32(in *r)
{
    uint32_t v = get_byte(r);
    v |= (uint32_t)get_byte(r) << 8;
    v |= (uint32_t)get_byte(r) << 16;
    return v | (uint32_t)get_byte(r) << 24;
}

/* At most `most`: everything else is wrong. */
static uint64_t get_v(in *r, uint64_t most)
{
    uint64_t v = 0;
    unsigned shift = 0, c;
    do {
        c = get_byte(r);
        v |= (uint64_t)(c & 0x7Fu) << shift;
        shift += 7;
    } while ((c & 0x80u) && shift < 56 && !r->bad);
    if ((c & 0x80u) || v > most) {
        r->bad = 1;
        return 0;
    }
    return v;
}

static int64_t get_s(in *r)
{
    uint64_t v = get_v(r, (uint64_t)1 << 50);
    return v & 1u ? -(int64_t)(v >> 1) - 1 : (int64_t)(v >> 1);
}

static float get_fixed(in *r, double per) { return (float)((double)get_s(r) / per); }

/* Into cap bytes, with the NUL; what is in it is looked at later. */
static void get_text(in *r, char *out, size_t cap)
{
    size_t n = get_byte(r);
    if (n >= cap || n > r->n || (n > 0 && memchr(r->p, '\0', n) != NULL)) {
        r->bad = 1;
        n = 0;
    }
    if (n > 0)
        memcpy(out, r->p, n);
    out[n] = '\0';
    r->p += n;
    r->n -= n;
}

/* So many things of at least `size` bytes each: only if so many can still come. */
static size_t get_count(in *r, size_t most, size_t size)
{
    uint64_t v = get_v(r, most);
    if (v * size > r->n) {
        r->bad = 1;
        return 0;
    }
    return (size_t)v;
}

/* An altitude or a speed: what does not fit is no altitude. */
static int32_t get_int(in *r)
{
    int64_t v = get_s(r);
    if (v < -1000000 || v > 1000000) {
        r->bad = 1;
        return 0;
    }
    return (int32_t)v;
}

/* ---- reading: the sections ----------------------------------------------------------------------- */

static int get_about(in *r, sbx_nav_about *a)
{
    get_text(r, a->icao, sizeof a->icao);
    get_text(r, a->cycle, sizeof a->cycle);
    get_text(r, a->from, sizeof a->from);
    get_text(r, a->to, sizeof a->to);
    get_text(r, a->source, sizeof a->source);
    a->radius_nm = (unsigned)get_v(r, 10800);
    a->apt_nm = (unsigned)get_v(r, 10800);
    a->points = (size_t)get_v(r, NAV_POINTS_MAX);
    a->airways = (size_t)get_v(r, NAV_WAYPTS_MAX);
    a->routes = (size_t)get_v(r, NAV_ROUTES_MAX);
    a->legs = (size_t)get_v(r, NAV_LEGS_MAX);
    a->holds = (size_t)get_v(r, NAV_HOLDS_MAX);
    a->airports = (size_t)get_v(r, NAV_ROUTES_MAX);
    return !r->bad && nav_name_ok(a->icao, 1) && nav_text_ok(a->cycle) && nav_text_ok(a->from) && nav_text_ok(a->to) &&
                   nav_text_ok(a->source) ? 0 : -1;
}

enum { S_ABOU, S_CODE, S_POIN, S_AIRW, S_ROUT, S_HOLD, S_MORA, S_AIRS, S_COUNT };
#define OPTIONAL (1u << S_MORA | 1u << S_AIRS) /* not there: the source had none, or it is from an older openfsd */
static const char *const names[S_COUNT] = {"ABOU", "CODE", "POIN", "AIRW", "ROUT", "HOLD", "MORA", "AIRS"};

/* 0; 1: it goes on behind the end of what there is; -1: not one of ours; 2: newer. */
static int head(slice file, in *r, uint32_t *length)
{
    r->p = (const unsigned char *)file.p;
    r->n = file.n;
    r->bad = 0;
    if (file.n < sizeof magic || memcmp(file.p, magic, sizeof magic) != 0)
        return -1;
    r->p += sizeof magic;
    r->n -= sizeof magic;
    if (r->n < HEAD - sizeof magic)
        return 1;
    if (get_u32(r) != VERSION)
        return 2;
    *length = get_u32(r);
    return 0;
}

/* The next section: 1, 0 at the end, or -1. */
static int section(in *r, char name[5], in *s)
{
    size_t len;
    if (r->n == 0)
        return 0;
    if (r->n < SECTION)
        return -1;
    memcpy(name, r->p, 4);
    name[4] = '\0';
    r->p += 4;
    r->n -= 4;
    len = get_u32(r);
    if (len > r->n)
        return -1;
    s->p = r->p;
    s->n = len;
    s->bad = 0;
    r->p += len;
    r->n -= len;
    return 1;
}

static int get_code(in *r, const code *v, size_t nv, char *out, size_t cap)
{
    size_t k = (size_t)get_v(r, nv);
    if (r->bad || strlen(k > 0 ? v[k - 1u].s : "") >= cap)
        return -1;
    memset(out, 0, cap);
    if (k > 0)
        memcpy(out, v[k - 1u].s, strlen(v[k - 1u].s));
    return 0;
}

static int32_t signed32(uint32_t v) { return v <= INT32_MAX ? (int32_t)v : -(int32_t)(UINT32_MAX - v) - 1; }

static int get_point(in *r, sbx_nav_pt *p, const char *before, const code *v, size_t nv)
{
    unsigned c = get_byte(r), m;
    size_t same = c >> 4;
    p->kind = c & 15u;
    if (same >= sizeof p->id || same > strlen(before))
        return -1;
    memcpy(p->id, before, same);
    get_text(r, p->id + same, sizeof p->id - same);
    if (get_code(r, v, nv, p->region, sizeof p->region) != 0 || get_code(r, v, nv, p->apt, sizeof p->apt) != 0)
        return -1;
    p->pos.lat = (double)signed32(get_u32(r)) / NAV_PER_DEG;
    p->pos.lon = (double)signed32(get_u32(r)) / NAV_PER_DEG;
    m = (unsigned)get_v(r, PF_ALL);
    p->has_dme = (m & PF_DME) != 0;
    p->has_gs = (m & PF_GLIDE) != 0;
    if (m & PF_VAR)
        p->var = get_fixed(r, nav_per_angle(p->kind));
    if (m & PF_NAME)
        get_text(r, p->name, sizeof p->name);
    if (m & PF_KHZ)
        p->khz = (uint32_t)get_v(r, UINT32_MAX);
    if (m & PF_ELEV)
        p->elev_ft = get_fixed(r, 1);
    if (m & PF_TA)
        p->trans_alt = (int32_t)get_v(r, 1000000);
    if (m & PF_TL)
        p->trans_level = (int32_t)get_v(r, 1000000);
    if (m & PF_COURSE)
        p->course = get_fixed(r, nav_per_angle(p->kind));
    if (m & PF_GS)
        p->gs = get_fixed(r, NAV_PER_ANGLE);
    if (m & PF_LENGTH)
        p->length_ft = get_fixed(r, 1);
    if (m & PF_TCH)
        p->tch_ft = get_fixed(r, 1);
    return r->bad || !nav_pt_ok(p) ? -1 : 0;
}

/* These return 0, 1 (no memory) or -1 (wrong). */

static int read_codes(in *r, code **out, size_t *nv)
{
    size_t n = get_count(r, 2u * NAV_POINTS_MAX, 2), i;
    code *v = *out = calloc(n + 1u, sizeof *v);
    if (v == NULL)
        return 1;
    for (i = 0; i < n; i++) {
        get_text(r, v[i].s, sizeof v[i].s);
        if (r->bad || !nav_name_ok(v[i].s, 0) || (i > 0 && strcmp(v[i - 1u].s, v[i].s) >= 0))
            return -1;
    }
    *nv = n;
    return r->bad || r->n > 0 ? -1 : 0;
}

static int read_points(in *r, sbx_nav *n, const code *v, size_t nv)
{
    size_t m = get_count(r, NAV_POINTS_MAX, 13);
    n->pt = calloc(m + 1u, sizeof *n->pt);
    if (n->pt == NULL)
        return 1;
    for (; n->npt < m; n->npt++) {
        sbx_nav_pt *p = &n->pt[n->npt];
        if (get_point(r, p, n->npt > 0 ? p[-1].id : "", v, nv) != 0 || (n->npt > 0 && nav_pt_cmp(p - 1, p) >= 0))
            return -1;
    }
    return r->bad || r->n > 0 || !nav_points_ok(n) ? -1 : 0;
}

static int read_airways(in *r, sbx_nav *n)
{
    size_t m = get_count(r, NAV_WAYPTS_MAX, 6), all = get_count(r, NAV_WAYPTS_MAX, 2), i;
    n->aw = calloc(m + 1u, sizeof *n->aw);
    n->wp = calloc(all + 1u, sizeof *n->wp);
    if (n->aw == NULL || n->wp == NULL)
        return 1;
    for (; n->naw < m; n->naw++) {
        sbx_nav_airway *w = &n->aw[n->naw];
        int32_t min = 0, max = 0;
        int64_t last = 0;
        get_text(r, w->id, sizeof w->id);
        w->n = get_count(r, all - n->nwp, 2);
        w->p = n->wp + n->nwp;
        if (r->bad || !nav_name_ok(w->id, 0) || (n->naw > 0 && strcmp(w[-1].id, w->id) >= 0))
            return -1;
        for (i = 0; i < w->n; i++) {
            sbx_nav_awpt *p = &n->wp[n->nwp++];
            unsigned c = get_byte(r);
            last += get_s(r);
            if (r->bad || c > W_ALL || last < 0 || last >= (int64_t)n->npt || ((c & W_END) && c != W_END))
                return -1;
            p->pt = (uint32_t)last;
            p->dir = c & W_DIR;
            p->end = (c & W_END) != 0;
            if (c & W_MIN)
                min = (int32_t)get_v(r, 1000000);
            if (c & W_MAX)
                max = (int32_t)get_v(r, 1000000);
            p->min_ft = p->end ? 0 : min;
            p->max_ft = p->end ? 0 : max;
        }
        if (r->bad || !nav_airway_ok(w->p, w->n))
            return -1;
    }
    return r->bad || r->n > 0 || n->nwp != all || !nav_airways_ok(n) ? -1 : 0;
}

static uint32_t get_index(in *r, const sbx_nav *n)
{
    uint64_t v = get_v(r, NAV_POINTS_MAX);
    if (v >= n->npt)
        r->bad = 1;
    return (uint32_t)v;
}

static int get_leg(in *r, sbx_nav_leg *l, const sbx_nav *n)
{
    static const unsigned char turns[4] = {0, 'L', 'R', '?'};
    unsigned c = get_byte(r), m = (unsigned)get_v(r, L_ALL);
    l->term = c & 31u;
    l->turn = turns[c >> 5 & 3u];
    l->fix = m & L_FIX ? get_index(r, n) : SBX_NAV_NONE;
    if (m & L_ALT) {
        l->alt = (unsigned char)get_byte(r);
        l->alt1 = get_int(r);
        if (l->alt == SBX_ALT_BETWEEN || l->alt == SBX_ALT_GLIDE)
            l->alt2 = get_int(r);
    }
    l->course = m & L_COURSE ? get_fixed(r, NAV_PER_ANGLE) : -1.0f;
    l->dist = m & L_DIST ? get_fixed(r, NAV_PER_NM) : -1.0f;
    if (m & L_FLAGS)
        l->flags = (uint16_t)get_v(r, UINT16_MAX);
    if (m & L_SPD) {
        l->spd = (unsigned char)get_byte(r);
        l->kt = (int32_t)get_v(r, 1000000);
    }
    if (m & L_VANGLE)
        l->vangle = get_fixed(r, NAV_PER_ANGLE);
    l->rec = m & L_REC ? get_index(r, n) : SBX_NAV_NONE;
    l->theta = m & L_THETA ? get_fixed(r, NAV_PER_ANGLE) : -1.0f;
    l->rho = m & L_RHO ? get_fixed(r, NAV_PER_NM) : -1.0f;
    l->center = m & L_CENTER ? get_index(r, n) : SBX_NAV_NONE;
    if (m & L_RADIUS)
        l->radius = get_fixed(r, NAV_PER_RADIUS);
    if (m & L_RNP)
        l->rnp = get_fixed(r, NAV_PER_RNP);
    return r->bad || c > 127u || !nav_leg_ok(l) ? -1 : 0;
}

static int read_routes(in *r, sbx_nav *n)
{
    size_t m = get_count(r, NAV_ROUTES_MAX, 7), all = get_count(r, NAV_LEGS_MAX, 3), i;
    n->rt = calloc(m + 1u, sizeof *n->rt);
    n->leg = calloc(all + 1u, sizeof *n->leg);
    if (n->rt == NULL || n->leg == NULL)
        return 1;
    for (; n->nrt < m; n->nrt++) {
        sbx_nav_route *t = &n->rt[n->nrt], *q = n->nrt > 0 ? t - 1 : NULL;
        uint64_t apt = get_v(r, NAV_POINTS_MAX) + (q != NULL ? q->apt : 0u);
        unsigned c = get_byte(r);
        if (r->bad || apt >= n->npt || n->pt[apt].kind != SBX_NV_AIRPORT || c > 0x3Fu || ((c & 0x20u) && q == NULL))
            return -1;
        t->apt = (uint32_t)apt;
        t->kind = c & 3u;
        t->part = c >> 2 & 7u;
        if (c & 0x20u)
            memcpy(t->id, q->id, sizeof t->id);
        else
            get_text(r, t->id, sizeof t->id);
        get_text(r, t->trans, sizeof t->trans);
        get_text(r, t->rwy, sizeof t->rwy);
        c = get_byte(r);
        t->type = c < 128u ? (char)c : '?';
        t->nleg = get_count(r, all - n->nleg, 3);
        t->leg = n->leg + n->nleg;
        if (r->bad || t->nleg == 0 || t->nleg > NAV_ROUTE_LEGS_MAX || !nav_route_ok(t) || (q != NULL && nav_route_cmp(q, t) >= 0))
            return -1;
        for (i = 0; i < t->nleg; i++)
            if (get_leg(r, &n->leg[n->nleg++], n) != 0)
                return -1;
    }
    return r->bad || r->n > 0 || n->nleg != all || !nav_routes_ok(n) ? -1 : 0;
}

static int read_holds(in *r, sbx_nav *n)
{
    size_t m = get_count(r, NAV_HOLDS_MAX, 4);
    n->hold = calloc(m + 1u, sizeof *n->hold);
    if (n->hold == NULL)
        return 1;
    for (; n->nhold < m; n->nhold++) {
        sbx_nav_hold *h = &n->hold[n->nhold];
        unsigned c = get_byte(r);
        uint64_t fix = get_v(r, NAV_POINTS_MAX) + (n->nhold > 0 ? h[-1].fix : 0u);
        float len;
        if (r->bad || c > H_ALL || fix >= n->npt)
            return -1;
        h->fix = (uint32_t)fix;
        h->turn = c & H_LEFT ? 'L' : 'R';
        h->inbound = get_fixed(r, NAV_PER_ANGLE);
        len = get_fixed(r, NAV_PER_NM);
        h->miles = c & H_MILES ? len : 0.0f;
        h->minutes = c & H_MILES ? 0.0f : len;
        h->min_ft = c & H_MIN ? (int32_t)get_v(r, 1000000) : 0;
        h->max_ft = c & H_MAX ? (int32_t)get_v(r, 1000000) : 0;
        h->kt = c & H_KT ? (int32_t)get_v(r, 1000000) : 0;
        if (r->bad || !nav_hold_ok(h))
            return -1;
    }
    return r->bad || r->n > 0 ? -1 : 0;
}

static int read_mora(in *r, sbx_nav *n)
{
    int64_t la = get_s(r), lo = get_s(r);
    size_t rows = (size_t)get_v(r, 180), cols = (size_t)get_v(r, 360), i;
    if (r->bad || la < -90 || la + (int64_t)rows > 90 || lo < -180 || lo > 179 || rows * cols == 0 || rows * cols > r->n)
        return -1;
    n->mora = malloc(rows * cols * sizeof *n->mora);
    if (n->mora == NULL)
        return 1;
    for (i = 0; i < rows * cols; i++)
        n->mora[i] = (uint16_t)get_v(r, 1000);
    n->mora_lat = (int)la;
    n->mora_lon = (int)lo;
    n->mora_nlat = (int)rows;
    n->mora_nlon = (int)cols;
    return r->bad || r->n > 0 ? -1 : 0;
}

static int read_spaces(in *r, sbx_nav *n)
{
    size_t m = get_count(r, NAV_SPACES_MAX, 3), all = get_count(r, NAV_CORNERS_MAX, 2), i;
    n->space = calloc(m + 1u, sizeof *n->space);
    n->corner = calloc(all + 1u, sizeof *n->corner);
    if (n->space == NULL || n->corner == NULL)
        return 1;
    for (; n->nspace < m; n->nspace++) {
        sbx_nav_space *a = &n->space[n->nspace];
        unsigned c = get_byte(r);
        int64_t lat = 0, lon = 0;
        sbx_pt *p = n->corner + n->ncorner;
        a->kind = c & A_KIND;
        a->ground = (c & A_GROUND) != 0;
        a->low_ft = a->ground ? 0 : get_int(r);
        a->high_ft = get_int(r);
        a->apt = c & A_APT ? (uint32_t)get_v(r, NAV_POINTS_MAX) : SBX_NAV_NONE;
        a->n = get_count(r, all - n->ncorner, 2);
        a->p = p;
        for (i = 0; i < a->n; i++) {
            lat += get_s(r);
            lon += get_s(r);
            if (lat < -900000 || lat > 900000 || lon < -1800000 || lon > 1800000)
                return -1;
            p[i].lat = (double)lat / NAV_PER_CORNER;
            p[i].lon = (double)lon / NAV_PER_CORNER;
        }
        n->ncorner += a->n;
        if (r->bad || c > A_ALL || !nav_space_ok(n, a) || (n->nspace > 0 && nav_space_cmp(a - 1, a) >= 0))
            return -1;
        nav_space_box(a);
    }
    n->about.have_spaces = 1;
    return r->bad || r->n > 0 || n->ncorner != all ? -1 : 0;
}

static const char *wrong(int which, text_lang lang)
{
    switch (which) {
    case S_POIN: return TL(lang, sweatbox_nav_wrong_points);
    case S_AIRW: return TL(lang, sweatbox_nav_wrong_airways);
    case S_ROUT: return TL(lang, sweatbox_nav_wrong_routes);
    case S_HOLD: return TL(lang, sweatbox_nav_wrong_holds);
    case S_MORA: return TL(lang, sweatbox_nav_wrong_altitudes);
    case S_AIRS: return TL(lang, sweatbox_nav_wrong_airspaces);
    default: return TL(lang, sweatbox_nav_damaged);
    }
}

/* Everything between the head and the checksum. NULL, or what is wrong with it. */
static const char *read_all(in *r, sbx_nav *n, text_lang lang)
{
    in s, part[S_COUNT];
    char name[5];
    unsigned have = 0;
    code *v = NULL;
    size_t nv = 0;
    sbx_nav_about said;
    const char *why = NULL;
    int i, rc;
    while ((rc = section(r, name, &s)) > 0) {
        for (i = 0; i < S_COUNT && strcmp(names[i], name) != 0; i++)
            ;
        if (i == S_COUNT)
            continue; /* from a newer openfsd */
        if (have >> i & 1u)
            return wrong(-1, lang);
        have |= 1u << i;
        part[i] = s;
    }
    if (rc < 0 || (have | OPTIONAL) != (1u << S_COUNT) - 1u || get_about(&part[S_ABOU], &n->about) != 0)
        return wrong(-1, lang);
    for (i = S_CODE; i < S_COUNT && why == NULL; i++) {
        if (!(have >> i & 1u))
            continue;
        switch (i) {
        case S_CODE: rc = read_codes(&part[i], &v, &nv); break;
        case S_POIN: rc = read_points(&part[i], n, v, nv); break;
        case S_AIRW: rc = read_airways(&part[i], n); break;
        case S_ROUT: rc = read_routes(&part[i], n); break;
        case S_HOLD: rc = read_holds(&part[i], n); break;
        case S_MORA: rc = read_mora(&part[i], n); break;
        default: rc = read_spaces(&part[i], n); break;
        }
        why = rc == 0 ? NULL : rc > 0 ? TL(lang, sweatbox_nav_no_memory) : wrong(i, lang);
    }
    free(v);
    if (why != NULL)
        return why;
    if (nav_index(n) != 0)
        return TL(lang, sweatbox_nav_no_memory);
    said = n->about;
    nav_count(n);
    if (said.points != n->about.points || said.airways != n->about.airways || said.routes != n->about.routes ||
        said.legs != n->about.legs || said.holds != n->about.holds || said.airports != n->about.airports ||
        (n->about.icao[0] != '\0' && nav_airport(n, n->about.icao) == SBX_NAV_NONE))
        return wrong(-1, lang);
    return NULL;
}

int sbx_nav_is_file(slice file) { return file.n >= sizeof magic && memcmp(file.p, magic, sizeof magic) == 0; }

int sbx_nav_read(slice file, const sbx_nav **out, text_lang lang, char *err, size_t cap)
{
    in r, last;
    uint32_t length = 0;
    sbx_nav *n;
    const char *why = NULL;
    int rc = head(file, &r, &length);
    *out = NULL;
    if (rc < 0)
        why = TL(lang, sweatbox_nav_not_nav);
    else if (rc == 2)
        why = TL(lang, sweatbox_nav_newer);
    else if (file.n > SBX_NAV_FILE_MAX) {
        text_snprintf(err, cap, TL(lang, sweatbox_nav_too_large), SBX_NAV_FILE_MAX / 1024u);
        return -1;
    } else if (rc == 1 || file.n < length || file.n < HEAD + TAIL)
        why = TL(lang, sweatbox_nav_not_complete);
    else {
        last = r;
        last.p = (const unsigned char *)file.p + file.n - TAIL;
        last.n = TAIL;
        if (file.n > length || get_u32(&last) != crc32((const unsigned char *)file.p, file.n - TAIL))
            why = TL(lang, sweatbox_nav_damaged);
    }
    if (why == NULL) {
        r.n -= TAIL;
        n = nav_new();
        why = n == NULL ? TL(lang, sweatbox_nav_no_memory) : read_all(&r, n, lang);
        if (why == NULL) {
            *out = n;
            return 0;
        }
        sbx_nav_drop(n);
    }
    text_snprintf(err, cap, "%s", why);
    return -1;
}

int sbx_nav_peek(slice file, sbx_nav_about *out)
{
    in r, s;
    uint32_t length = 0;
    char name[5];
    memset(out, 0, sizeof *out);
    if (head(file, &r, &length) != 0 || length < HEAD + TAIL || length > SBX_NAV_FILE_MAX)
        return -1;
    if (section(&r, name, &s) <= 0 || strcmp(name, names[S_ABOU]) != 0 || get_about(&s, out) != 0) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    return 0;
}
