/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS display: every pilot in view as a STARS track, built from its
 * motion and its shared v2 track (owner, handoff, point-outs, scratchpads,
 * temporary altitude, assigned code); the consolidation of the facility's
 * TCPs from who is online; and the commands the client hands to the server,
 * sent as the v2 ATC messages every controller uses (so plaintext FSD
 * controllers see the usual lines).
 *
 * Tracks reach the client over the hub when they appear or their shared
 * state changes, and once a scan (NAS_STARS_SCAN_US) with a new position:
 * over the UDP side channel when the client registered it, else the hub.
 *
 * Positions and TCPs: a controller works the facility position whose
 * callsign (and frequency) it uses; a STARS position's TCP is its STARS
 * identity. Controllers on no STARS position are owners of type Other.
 */
#include "nas/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "nas/starsint.h"

#define NAS_STARS_SCAN_US 1000000ull /* one update of the fused display */
#define CM_PER_100FT 3048.0
#define CMS_PER_KT 51.4444

/* ---- lookups --------------------------------------------------------------------------- */

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static uint64_t me(nas *e) { return e->c ? v2c_session(e->c) : 0; }

static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a, y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

/* An active controller in view, by its first frequency in Hz (0: none). */
uint32_t nas_atc_freq(const v2c_aircraft *a)
{
    const nas_ac *x = acx(a);
    if (x == NULL || a->kind == V2_ROLE_PILOT || !x->have_atc || x->facility == 0 || x->nfreq == 0 ||
        x->freq_khz[0] == 199998u)
        return 0;
    return x->freq_khz[0] * 1000u;
}

/* The facility position a session works (for target: the one target is
 * owned on), and its callsign. hint: the callsign when the session is out
 * of view (a track's owner label). A session with a position record is
 * known by it wherever it is; NULL when that position is another ARTCC's. */
const nas_pos *nas_pos_of_t(nas *e, uint64_t s, uint64_t target, const char *hint, const char **label)
{
    const nas_artcc *a = art(e);
    const nas_posrec *r;
    v2c_aircraft *c;
    const char *cs = hint;
    uint32_t f = 0;
    if (label)
        *label = "";
    if (s == 0 || a == NULL)
        return NULL;
    if (s == me(e)) {
        if (label)
            *label = e->callsign;
        return target ? nas_own_pos_for(e, target) : e->pos;
    }
    if ((r = nas_pr_of(e, s)) != NULL) {
        const nas_pr_pos *pp = nas_posrec_owner_pos(r, target);
        const nas_pos *p = pp ? nas_artcc_position(a, pp->position) : NULL;
        if (label)
            *label = r->callsign;
        return p != NULL && strcmp(a->fac[p->fac].id, pp->facility) == 0 ? p : NULL;
    }
    c = e->c ? v2c_find_session(e->c, s) : NULL;
    if (c != NULL && c->kind != V2_ROLE_PILOT) {
        cs = c->label;
        f = nas_atc_freq(c);
    } else if (cs == NULL || cs[0] == '\0') {
        cs = lnk_alias_name(&e->al, s);
    }
    if (cs == NULL || cs[0] == '\0')
        return NULL;
    if (label)
        *label = cs;
    return nas_artcc_by_callsign(a, cs, f);
}

const nas_pos *nas_pos_of(nas *e, uint64_t s, const char *hint, const char **label)
{
    return nas_pos_of_t(e, s, 0, hint, label);
}

int ns_tcp_of_pos(const nas_artcc *a, const nas_pos *p)
{
    return a != NULL && p != NULL && p->has_stars ? nas_artcc_tcp_index(a, p->tcp) : -1;
}

void ns_tcp_rec(const nas_artcc *a, int i, nas_stars_tcp *t)
{
    const nas_tcp *x = &a->tcp[i];
    t->subset = x->subset;
    t->sector = x->sector;
    t->id = x->id;
    t->parent = x->parent[0] ? x->parent : NULL;
    t->terminal = x->terminal[0] ? x->terminal : NULL;
}

/* The display's own TCP (-1: the position has none). */
int ns_own_tcp(nas *e) { return ns_tcp_of_pos(art(e), e->pos); }

void nas_owner_of(nas *e, uint64_t s, const char *hint, nas_owner_buf *b) { nas_owner_of_t(e, s, 0, hint, b); }

void nas_owner_of_t(nas *e, uint64_t s, uint64_t target, const char *hint, nas_owner_buf *b)
{
    const nas_artcc *a = art(e);
    const char *label;
    const nas_pos *p = nas_pos_of_t(e, s, target, hint, &label);
    int ti = ns_tcp_of_pos(a, p);
    const nas_pr_pos *pp = p == NULL && s != me(e) ? nas_pr_owner_pos(e, s, target) : NULL;
    memset(&b->o, 0, sizeof b->o);
    copy_str(b->cs, sizeof b->cs, label[0] ? label : (hint && hint[0] ? hint : "UNKNOWN"));
    b->o.callsign = b->cs;
    b->o.type = NAS_OWNER_OTHER;
    if (pp != NULL && pp->sector[0]) {
        /* a position of another ARTCC, as its controller's record says */
        copy_str(b->fac, sizeof b->fac, pp->radar_facility[0] ? pp->radar_facility : pp->facility);
        copy_str(b->sec, sizeof b->sec, pp->sector);
        b->o.facility = b->fac;
        b->o.sector = b->sec;
        b->o.type = pp->has_subset ? NAS_OWNER_STARS : NAS_OWNER_ERAM;
        b->o.has_subset = pp->has_subset;
        b->o.subset = pp->subset;
        return;
    }
    if (ti >= 0) {
        b->o.type = NAS_OWNER_STARS;
        b->o.facility = a->fac[a->tcp[ti].fac].id;
        b->o.has_subset = 1;
        b->o.subset = a->tcp[ti].subset;
        b->o.sector = a->tcp[ti].sector;
    } else if (p != NULL && p->has_eram) {
        b->o.type = NAS_OWNER_ERAM;
        b->o.facility = a->id;
        b->o.sector = p->eram_sector;
    } else if (e->c != NULL) {
        v2c_aircraft *ac = v2c_find_session(e->c, s);
        const nas_foreign *f = ac ? nas_foreign_position(a, ac->label, nas_atc_freq(ac)) : NULL;
        if (f != NULL) {
            b->o.type = NAS_OWNER_CAATS;
            b->o.facility = f->facility;
            b->o.sector = f->sector;
        }
    }
}

/* A point-out party as a TCP: its own, or one made up for a controller on
 * no STARS position (subset 0, no sector, the session as its id). */
void ns_party_tcp(nas *e, uint64_t s, nas_stars_tcp *t, char id[17])
{
    const nas_artcc *a = art(e);
    int ti = ns_tcp_of_pos(a, nas_pos_of(e, s, NULL, NULL));
    if (ti >= 0) {
        ns_tcp_rec(a, ti, t);
        return;
    }
    nas_hex64(id, s);
    memset(t, 0, sizeof *t);
    t->sector = "";
    t->id = id;
}

/* ---- consolidation ------------------------------------------------------------------------ */

typedef struct {
    nas *e;
    ns_consol *k;
} staff_ctx;

static void staff(ns_consol *k, const nas_artcc *a, int ti, uint64_t session)
{
    if (ti < 0 || a->tcp[ti].fac != k->sf)
        return;
    /* several on one TCP: the lowest session (every engine picks the same) */
    if (!k->open[ti] || session < k->sess[ti]) {
        k->open[ti] = 1;
        k->sess[ti] = session;
    }
}

/* Controllers in view with no position record, by callsign. */
static void staff_one(void *ctx, v2c_aircraft *c)
{
    staff_ctx *s = ctx;
    const nas_artcc *a = art(s->e);
    uint32_t f = nas_atc_freq(c);
    if (f == 0 || nas_pr_of(s->e, c->session) != NULL)
        return;
    staff(s->k, a, ns_tcp_of_pos(a, nas_artcc_by_callsign(a, c->label, f)), c->session);
}

/* A TCP of STARS facility sf by its text ("1A"): its index, or -1. */
int ns_tcp_by_text(const nas_artcc *a, int sf, const char *text)
{
    size_t i;
    for (i = 0; a != NULL && i < a->ntcp; i++) {
        char t[24];
        if (a->tcp[i].fac != sf)
            continue;
        nas_tcp_text(&a->tcp[i], t);
        if (strcmp(t, text) == 0)
            return (int)i;
    }
    return -1;
}

typedef struct {
    nas *e;
    const nas_artcc *a;
    int ti;
    int found;
} owns_ctx;

static void owns_one(void *ctx, v2c_aircraft *a)
{
    owns_ctx *k = ctx;
    nas_ac *x = acx(a);
    if (k->found || x == NULL || a->kind != V2_ROLE_PILOT || !x->have_track || x->trk.owner == 0)
        return;
    k->found = ns_tcp_of_pos(k->a, nas_pos_of_t(k->e, x->trk.owner, a->session, x->trk.owner_label, NULL)) == k->ti;
}

/* Does a track in view belong to TCP ti? */
static int tcp_owns_tracks(nas *e, int ti)
{
    owns_ctx k;
    k.e = e;
    k.a = art(e);
    k.ti = ti;
    k.found = 0;
    if (e->c != NULL)
        v2c_each(e->c, owns_one, &k);
    return k.found;
}

/* TCPs consolidated by hand (STARS_CONSOL records) go to their receiving
 * TCP's controller, before (and instead of) the automatic tree. */
static void consol_manual(nas *e, ns_consol *k)
{
    const nas_artcc *a = art(e);
    int *fin;
    size_t i, j;
    if (a == NULL || k->n == 0 || k->sf < 0)
        return;
    for (j = 0; j < nas_frec_count(e); j++) {
        const nas_frec *r = nas_frec_at(e, j);
        nas_consolrec cr;
        int send, recv;
        if (r->kind != NAS_FK_STARS_CONSOL || strcmp(r->fac, a->fac[k->sf].id) != 0 ||
            nas_read_consolrec(slice_make((const char *)r->val, r->len), &cr) != 0)
            continue;
        send = ns_tcp_by_text(a, k->sf, r->key);
        recv = ns_tcp_by_text(a, k->sf, cr.to);
        if (send < 0 || recv < 0 || send == recv)
            continue;
        k->manual[send] = 1;
        k->to[send] = recv;
        k->basic[send] = cr.basic;
    }
    if ((fin = malloc(k->n * sizeof *fin)) == NULL)
        return;
    /* where each TCP ends up: through manual consolidations, staffed TCPs
     * and the automatic tree, hop by hop */
    for (i = 0; i < k->n; i++) {
        int cur = (int)i, hops = 0, last = -1;
        fin[i] = -1;
        if (a->tcp[i].fac != k->sf)
            continue;
        while (hops++ <= (int)k->n) {
            if (k->manual[cur]) {
                last = cur = k->to[cur];
                continue;
            }
            if (k->open[cur]) {
                fin[i] = cur;
                break;
            }
            if (k->owner[cur] >= 0 && k->owner[cur] != cur) {
                cur = k->owner[cur];
                continue;
            }
            fin[i] = last; /* consolidated into a TCP nobody works */
            break;
        }
    }
    for (i = 0; i < k->n; i++) {
        if (a->tcp[i].fac != k->sf)
            continue;
        k->owner[i] = fin[i] == (int)i ? -1 : fin[i];
        if (k->manual[i] && k->basic[i])
            k->basic[i] = (unsigned char)tcp_owns_tracks(e, (int)i);
        else
            k->basic[i] = 0;
    }
    free(fin);
}

int ns_consol_build(nas *e, int sf, ns_consol *k)
{
    const nas_artcc *a = art(e);
    staff_ctx sc;
    int ti;
    memset(k, 0, sizeof *k);
    k->sf = sf;
    if (a == NULL || a->ntcp == 0)
        return 0;
    k->n = a->ntcp;
    k->open = calloc(k->n, 1);
    k->owner = calloc(k->n, sizeof *k->owner);
    k->sess = calloc(k->n, sizeof *k->sess);
    k->manual = calloc(k->n, 1);
    k->to = calloc(k->n, sizeof *k->to);
    k->basic = calloc(k->n, 1);
    if (k->open == NULL || k->owner == NULL || k->sess == NULL || k->manual == NULL || k->to == NULL ||
        k->basic == NULL)
        return -1;
    ti = ns_own_tcp(e);
    if (e->state == NAS_S_ONLINE) {
        size_t i;
        staff(k, a, ti, me(e));
        for (i = 0; i < NAS_SEC_MAX; i++)
            if (e->sec[i].pos != NULL && e->sec[i].active && e->active)
                staff(k, a, ns_tcp_of_pos(a, e->sec[i].pos), me(e));
    }
    {
        /* everyone's positions, primary and active secondary, from their records */
        size_t i;
        uint8_t j;
        for (i = 0; i < e->ps.n; i++) {
            const nas_pr_ent *x = &e->ps.e[i];
            if (x->session == me(e) || !x->r.active)
                continue;
            for (j = 0; j < x->r.npos; j++) {
                const nas_pr_pos *pp = &x->r.pos[j];
                const nas_pos *p = (pp->primary || pp->active) ? nas_artcc_position(a, pp->position) : NULL;
                if (p != NULL && strcmp(a->fac[p->fac].id, pp->facility) == 0)
                    staff(k, a, ns_tcp_of_pos(a, p), x->session);
            }
        }
    }
    sc.e = e;
    sc.k = k;
    if (e->c != NULL)
        v2c_each(e->c, staff_one, &sc);
    if (sf >= 0 && a->fac[sf].autoconsol) {
        nas_consolidate(a, sf, k->open, k->owner);
    } else {
        /* manual mode: a position has only its own TCP */
        size_t i;
        for (i = 0; i < k->n; i++)
            k->owner[i] = -1;
    }
    consol_manual(e, k);
    return 0;
}

void ns_consol_free(ns_consol *k)
{
    free(k->open);
    free(k->owner);
    free(k->sess);
    free(k->manual);
    free(k->to);
    free(k->basic);
    memset(k, 0, sizeof *k);
}

/* Who to hand a TCP's traffic to: whoever staffs it or has it consolidated. */
uint64_t ns_consol_session(const ns_consol *k, int ti)
{
    if (ti < 0 || (size_t)ti >= k->n)
        return 0;
    if (k->owner[ti] >= 0)
        return k->open[k->owner[ti]] ? k->sess[k->owner[ti]] : 0;
    return k->open[ti] ? k->sess[ti] : 0;
}

uint64_t nas_stars_tcp_session(nas *e, int ti)
{
    const nas_artcc *a = art(e);
    ns_consol k;
    uint64_t s = 0;
    if (a == NULL || ti < 0 || (size_t)ti >= a->ntcp)
        return 0;
    if (ns_consol_build(e, a->tcp[ti].fac, &k) == 0)
        s = ns_consol_session(&k, ti);
    ns_consol_free(&k);
    return s;
}

/* Does TCP j's default consolidation chain lead to TCP i? */
static int defaults_to(const nas_artcc *a, int j, int i)
{
    int cur = j, hops = 0;
    while (hops++ < (int)a->ntcp) {
        int p = nas_artcc_tcp_index(a, a->tcp[cur].parent);
        if (p < 0 || p == j)
            return 0;
        if (p == i)
            return 1;
        cur = p;
    }
    return 0;
}

int ns_stars_fac_of(const nas_artcc *a, const char *facility)
{
    int f = a ? nas_artcc_facility(a, facility) : -1;
    return f >= 0 ? nas_artcc_stars_facility(a, f) : -1;
}

static uint32_t consol_sig_add(uint32_t h, const ns_consol *k)
{
    size_t i;
    h = (h ^ (uint32_t)(k->sf + 1)) * 16777619u;
    for (i = 0; i < k->n; i++) {
        h = (h ^ k->open[i]) * 16777619u;
        h = (h ^ (uint32_t)(k->owner[i] + 1)) * 16777619u;
        h = (h ^ (uint32_t)(k->manual[i] | k->basic[i] << 1)) * 16777619u;
    }
    return h;
}

static void put_consolidation(nas *e, buf *b, const ns_consol *k)
{
    const nas_artcc *a = art(e);
    nas_stars_tcp *list;
    size_t i, j, n = 0;
    if (a == NULL || k->n == 0) {
        mp_array(b, 0);
        return;
    }
    for (i = 0; i < k->n; i++)
        n += a->tcp[i].fac == k->sf;
    list = calloc(k->n * 2u + 1u, sizeof *list);
    if (list == NULL) {
        mp_array(b, 0);
        return;
    }
    mp_array(b, (uint32_t)n);
    for (i = 0; i < k->n; i++) {
        nas_stars_tcp self, owner, *children = list, *defaults = list + k->n;
        size_t nc = 0, nd = 0;
        if (a->tcp[i].fac != k->sf)
            continue;
        ns_tcp_rec(a, (int)i, &self);
        if (k->owner[i] >= 0)
            ns_tcp_rec(a, k->owner[i], &owner);
        for (j = 0; j < k->n; j++) {
            if (j == i || a->tcp[j].fac != k->sf)
                continue;
            if (k->owner[j] == (int)i)
                ns_tcp_rec(a, (int)j, &children[nc++]);
            if (defaults_to(a, (int)j, (int)i))
                ns_tcp_rec(a, (int)j, &defaults[nd++]);
        }
        nas_put_stars_consolidation(b, &self, k->owner[i] >= 0 ? &owner : NULL, children, nc, k->basic[i], defaults,
                                    nd);
    }
    free(list);
}

static void send_consolidation(nas *e, nas_conn *c, const nas_topic *t)
{
    ns_consol k;
    buf *b;
    if (ns_consol_build(e, ns_stars_fac_of(art(e), t->facility), &k) != 0) {
        ns_consol_free(&k);
        return;
    }
    b = nas_call(c, "ReceiveStarsConsolidationItems", 2);
    nas_topic_put(b, t);
    put_consolidation(e, b, &k);
    nas_call_send(c);
    ns_consol_free(&k);
}

/* The consolidation of every subscribed facility, as a signature. */
static uint32_t consol_sig(nas *e, int *any)
{
    nas_conn *c = e->owner;
    uint32_t h = 2166136261u;
    size_t i;
    *any = 0;
    if (c == NULL)
        return h;
    for (i = 0; i < c->nsubs; i++) {
        ns_consol k;
        if (strcmp(c->subs[i].category, "StarsConsolidation") != 0)
            continue;
        *any = 1;
        if (ns_consol_build(e, ns_stars_fac_of(art(e), c->subs[i].facility), &k) == 0)
            h = consol_sig_add(h, &k);
        ns_consol_free(&k);
    }
    return h;
}

/* Push the consolidation again if who is online changed it. */
static void consol_check(nas *e)
{
    nas_conn *c = e->owner;
    int any;
    uint32_t h;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    h = consol_sig(e, &any);
    if (!any || (e->stars.consol_sent && h == e->stars.consol_sig))
        return;
    e->stars.consol_sig = h;
    e->stars.consol_sent = 1;
    for (i = 0; i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, "StarsConsolidation") == 0)
            send_consolidation(e, c, &c->subs[i]);
}

void nas_stars_push_consolidation(nas *e, nas_conn *c, const nas_topic *t)
{
    int any;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    send_consolidation(e, c, t);
    e->stars.consol_sig = consol_sig(e, &any);
    e->stars.consol_sent = 1;
}

/* ---- tracks --------------------------------------------------------------------------------- */

static double lat_deg(uint32_t v) { return (double)v * (360.0 / 4294967296.0) - 90.0; }
static double lon_deg(uint32_t v) { return (double)(int32_t)v * (360.0 / 4294967296.0); }

/* Is the code discrete (not ending in 00) and not a special one? */
static int discrete(uint16_t code)
{
    return (code & 077u) != 0 && code != 07777u && code != 07400u && code != 07500u && code != 07600u &&
           code != 07700u;
}

typedef struct {
    const v2c_aircraft *self;
    uint16_t code;
    int dup;
} dup_ctx;

static void dup_one(void *ctx, v2c_aircraft *a)
{
    dup_ctx *d = ctx;
    if (a != d->self && is_pilot(a) && a->have_state && a->m.disc.xpdr_mode != V2_XPDR_STANDBY &&
        a->m.disc.xpdr_code == d->code)
        d->dup = 1;
}

int nas_voice_of(const nas_ac *x)
{
    const char *v = x->have_track ? x->trk.voice : "";
    if (v[0] == 'v' || v[0] == 'V')
        return NAS_VOICE_FULL;
    if (v[0] == 'r' || v[0] == 'R')
        return NAS_VOICE_RECEIVE;
    if (v[0] == 't' || v[0] == 'T')
        return NAS_VOICE_TEXT;
    if (x->fp != NULL) {
        v2_msg m;
        if (v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK) {
            slice r = m.u.fp.plan.remarks;
            size_t i;
            for (i = 0; i + 2 < r.n; i++)
                if (r.p[i] == '/' && r.p[i + 2] == '/') {
                    char c = r.p[i + 1];
                    if (c == 'V' || c == 'v')
                        return NAS_VOICE_FULL;
                    if (c == 'R' || c == 'r')
                        return NAS_VOICE_RECEIVE;
                    if (c == 'T' || c == 't')
                        return NAS_VOICE_TEXT;
                }
        }
    }
    return NAS_VOICE_UNKNOWN;
}

/* Which point-out to show: the newest involving us, else the newest. */
static int pick_po(nas *e, const nas_track *t)
{
    uint64_t s = me(e);
    int i, any = -1;
    for (i = (int)t->npo - 1; i >= 0; i--) {
        if (t->po[i].from == s || t->po[i].to == s)
            return i;
        if (any < 0)
            any = i;
    }
    return any;
}

typedef struct {
    nas_stars_track t;
    nas_owner_buf owner, peer, rd;
    char po_to[17], po_from[17];
    nas_stars_shared sh[NAS_STARS_SHARED];
    nas_trackrec rec;
    nas_stars_tcp forced[NAS_FQL_MAX];
    ns_auto_buf ab;
} trk_buf;

/* VFR: the plan's rules, or a code from a VFR bank (MSAW is inhibited). */
static int vfr_track(nas *e, const nas_ac *x, uint16_t squawk)
{
    const nas_artcc *a = art(e);
    int sf = a && e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    size_t i;
    if (x->fp != NULL) {
        v2_msg m;
        if (v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK &&
            m.u.fp.plan.rules.n > 0 && m.u.fp.plan.rules.p[0] == 'V')
            return 1;
    }
    for (i = 0; a != NULL && i < a->nbank; i++)
        if (!a->bank[i].eram && a->bank[i].fac == sf && a->bank[i].type == NAS_BANK_VFR && squawk >= a->bank[i].first &&
            squawk <= a->bank[i].last)
            return 1;
    return 0;
}

/* The STARS fields of the shared NAS_TRACK record. */
static void fill_6d(nas *e, v2c_aircraft *a, trk_buf *s)
{
    nas_ac *x = acx(a);
    nas_stars_track *t = &s->t;
    const nas_trackrec *r = &s->rec;
    const nas_artcc *ar = art(e);
    uint8_t i;
    int modec = a->m.disc.xpdr_mode != V2_XPDR_STANDBY;
    t->modec_off = r->modec_off;
    t->ca_off = r->ca_off;
    t->gleader = r->gleader;
    t->req_shown = r->req_shown;
    t->spcs = r->spcs;
    if (r->rep_alt > 0 && (!modec || r->modec_off)) {
        t->has_rep = 1;
        t->rep = r->rep_alt;
    }
    t->dup_off = modec && r->dup_ok >= 0 && (int)a->m.disc.xpdr_code == r->dup_ok;
    t->msaw_off = vfr_track(e, x, a->m.disc.xpdr_code);
    for (i = 0; i < r->nfql && ar != NULL; i++) {
        int ti = nas_artcc_tcp_index(ar, r->fql[i]);
        if (ti >= 0)
            ns_tcp_rec(ar, ti, &s->forced[t->nforced++]);
    }
    t->forced = s->forced;
    if (x->have_track && x->trk.handoff_to != 0 && r->rd_by != 0 && r->rd_to == x->trk.handoff_to) {
        nas_owner_of(e, r->rd_by, NULL, &s->rd);
        t->redirected_by = &s->rd.o;
    }
}

/* ---- shared track state (STARS_TCP records) --------------------------------------------- */

/* A STARS_TCP record's key: the TCP's id "/" the track's. -1 if it does
 * not fit a record key. */
static int tcp_key(const char *tcp_id, const char *track_id, char key[NAS_FREC_KEY_MAX + 1])
{
    size_t a = strlen(tcp_id), b = strlen(track_id), i;
    if (a == 0 || b == 0 || a + 1u + b > NAS_FREC_KEY_MAX)
        return -1;
    for (i = 0; i < a; i++)
        if (tcp_id[i] <= ' ' || tcp_id[i] > '~' || tcp_id[i] == ':' || tcp_id[i] == '/')
            return -1;
    memcpy(key, tcp_id, a);
    key[a] = '/';
    memcpy(key + a + 1u, track_id, b + 1u);
    return 0;
}

/* The STARS facility (its id) a TCP is in ("" none). */
static const char *tcp_facility(const nas_artcc *a, const char *tcp_id)
{
    int ti = a != NULL ? nas_artcc_tcp_index(a, tcp_id) : -1;
    return ti >= 0 && a->tcp[ti].fac >= 0 ? a->fac[a->tcp[ti].fac].id : "";
}

/* One TCP's state on a track (the defaults when it has none). */
void ns_tcp_state(nas *e, const char *tcp_id, const nas_ac *x, nas_stars_shared *out, nas_rec_tail *tail)
{
    char key[NAS_FREC_KEY_MAX + 1];
    const nas_frec *r = NULL;
    if (tcp_key(tcp_id, x->id, key) == 0)
        r = nas_frec_get(e, tcp_facility(art(e), tcp_id), NAS_FK_STARS_TCP, key);
    if (r == NULL || nas_read_tcprec(slice_make((const char *)r->val, r->len), out, tail) != 0) {
        memset(out, 0, sizeof *out);
        memset(tail, 0, sizeof *tail);
        copy_str(out->tcp_id, sizeof out->tcp_id, tcp_id);
        out->leader = 5;
    }
}

int ns_tcp_state_put(nas *e, const nas_stars_shared *st, const v2c_aircraft *a, const nas_rec_tail *tail)
{
    const char *fac = tcp_facility(art(e), st->tcp_id);
    char key[NAS_FREC_KEY_MAX + 1];
    buf b;
    int rc;
    if (fac[0] == '\0' || tcp_key(st->tcp_id, acx(a)->id, key) != 0)
        return -1;
    buf_init(&b, 256);
    nas_put_tcprec(&b, st, tail);
    rc = nas_rec_put(e, fac, NAS_FK_STARS_TCP, key, a->session, &b);
    buf_free(&b);
    return rc;
}

/* Mark one flag of a TCP's state on a track. */
void ns_tcp_mark(nas *e, int ti, const v2c_aircraft *a, int prev_owned, int recent_po)
{
    nas_stars_shared st;
    nas_rec_tail tail;
    const nas_artcc *ar = art(e);
    if (ar == NULL || ti < 0 || (size_t)ti >= ar->ntcp)
        return;
    ns_tcp_state(e, ar->tcp[ti].id, acx(a), &st, &tail);
    if (prev_owned)
        st.prev_owned = 1;
    if (recent_po)
        st.recent_po = 1;
    if (ns_tcp_state_put(e, &st, a, &tail) != 0)
        log_warn("nas: %s: the state of TCP %s on %s was not kept", e->callsign, ar->tcp[ti].id, a->label);
}

/* Every TCP's state on a track (the newest NAS_STARS_SHARED). */
static size_t tcp_states(nas *e, const nas_ac *x, nas_stars_shared *out)
{
    size_t i, n = 0, idn = strlen(x->id);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        size_t kn;
        nas_rec_tail tail;
        if (r->kind != NAS_FK_STARS_TCP)
            continue;
        kn = strlen(r->key);
        if (kn <= idn + 1u || r->key[kn - idn - 1u] != '/' || strcmp(r->key + kn - idn, x->id) != 0)
            continue;
        if (n == NAS_STARS_SHARED) {
            memmove(&out[0], &out[1], sizeof out[0] * (NAS_STARS_SHARED - 1u));
            n--;
        }
        if (nas_read_tcprec(slice_make((const char *)r->val, r->len), &out[n], &tail) == 0)
            n++;
    }
    return n;
}

/* The record of a pilot in view. -1 before its first state. */
static int fill(nas *e, v2c_aircraft *a, trk_buf *s)
{
    nas_ac *x = acx(a);
    nas_stars_track *t = &s->t;
    v2_pose p;
    const v2_discrete *d = &a->m.disc;
    double vn, ve, gs;
    memset(s, 0, sizeof *s);
    if (x == NULL || e->c == NULL || v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return -1;
    t->id = x->id;
    t->aircraft_id = x->name;
    t->hist = x->stars.hist;
    t->nhist = x->stars.nhist;
    t->lat = lat_deg(p.lat);
    t->lon = lon_deg(p.lon);
    if (d->xpdr_mode == V2_XPDR_STANDBY) {
        t->xpdr = NAS_XPDR_STANDBY;
    } else {
        dup_ctx dc;
        t->xpdr = NAS_XPDR_A | NAS_XPDR_C | (d->xpdr_mode == V2_XPDR_IDENT ? NAS_XPDR_IDENT : 0u);
        t->has_alt = 1;
        t->alt = (int)floor((double)p.alt / CM_PER_100FT + 0.5);
        t->has_beacon = 1;
        t->beacon = nas_code_decimal(d->xpdr_code);
        if (discrete(d->xpdr_code)) {
            dc.self = a;
            dc.code = d->xpdr_code;
            dc.dup = 0;
            v2c_each(e->c, dup_one, &dc);
            t->dup_beacon = dc.dup;
        }
    }
    vn = (double)p.vn;
    ve = (double)p.ve;
    gs = sqrt(vn * vn + ve * ve) / CMS_PER_KT;
    t->has_gs = 1;
    t->gs = (int)floor(gs + 0.5);
    if (gs >= 1.0) {
        double h = atan2(ve, vn) * (180.0 / 3.14159265358979323846);
        t->has_trk = 1;
        t->trk = h < 0 ? h + 360.0 : h;
    }
    t->voice = nas_voice_of(x);
    t->shared = s->sh;
    t->nshared = tcp_states(e, x, s->sh);
    t->sp1_cleared = nas_trk_get(e, a->label, &s->rec) && s->rec.sp1_cleared;
    fill_6d(e, a, s);
    ns_auto_fill(e, a, t, &s->ab);
    if (!x->have_track)
        return 0;
    if (x->trk.temp_alt > 0) {
        t->has_temp = 1;
        t->temp = (int)((x->trk.temp_alt + 50u) / 100u);
    }
    t->sp1 = nas_sp1_visible(x->trk.scratchpad, &s->rec);
    if (t->sp1[0] == '\0')
        t->sp1 = NULL;
    if (t->sp1)
        t->sp1_cleared = 0;
    t->sp2 = x->trk.scratchpad2[0] ? x->trk.scratchpad2 : NULL;
    if (x->trk.owner != 0) {
        nas_owner_of_t(e, x->trk.owner, a->session, x->trk.owner_label, &s->owner);
        t->owner = &s->owner.o;
    }
    if (x->trk.handoff_to != 0) {
        nas_owner_of(e, x->trk.handoff_to, NULL, &s->peer);
        t->peer = &s->peer.o;
    }
    {
        int i = pick_po(e, &x->trk);
        if (i >= 0) {
            const v2_track_po *po = &x->trk.po[i];
            t->has_po = 1;
            ns_party_tcp(e, po->to, &t->po_to, s->po_to);
            ns_party_tcp(e, po->from, &t->po_from, s->po_from);
            t->po_status = po->status == V2_PO_ACCEPTED   ? NAS_PO_ACCEPTED
                           : po->status == V2_PO_REJECTED ? NAS_PO_REJECTED
                                                          : NAS_PO_PENDING;
        }
    }
    return 0;
}

static int has_tracks_sub(const nas_conn *c)
{
    size_t i;
    for (i = 0; c != NULL && i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, "StarsTracks") == 0)
            return 1;
    return 0;
}

static uint32_t new_gen(nas *e)
{
    if (++e->stars.gen == 0)
        e->stars.gen = 1;
    return e->stars.gen;
}

/* One track to every StarsTracks subscription, over the hub. */
void ns_push_one(nas *e, v2c_aircraft *a)
{
    nas_conn *c = e->owner;
    nas_ac *x = acx(a);
    trk_buf tb;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || !is_pilot(a) || !has_tracks_sub(c))
        return;
    if (fill(e, a, &tb) != 0)
        return;
    if (e->stars.gen == 0)
        (void)new_gen(e);
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "ReceiveStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        nas_put_stars_track(b, &tb.t, NAS_ENC_HUB);
        nas_call_send(c);
    }
    x->stars.gen = e->stars.gen;
}

static void push_delete(nas *e, v2c_aircraft *a)
{
    nas_conn *c = e->owner;
    nas_ac *x = acx(a);
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || x == NULL || x->stars.gen == 0 ||
        x->stars.gen != e->stars.gen)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "DeleteStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        mp_str(b, x->id);
        nas_call_send(c);
    }
    x->stars.gen = 0;
}

typedef struct {
    nas *e;
    buf *b;
    uint32_t n;
    int only_new;      /* the scan: those the client does not have yet */
    int udp;           /* the scan: those it has go over UDP */
    nas_conn *c;
    const nas_topic *topic;
    buf *dgram;
} walk_ctx;

static int wants(const walk_ctx *w, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a) || !a->have_state)
        return 0;
    if (!w->only_new)
        return 1;
    return x->stars.gen != w->e->stars.gen || !w->udp;
}

static void count_tracks(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    if (wants(w, a))
        w->n++;
}

static void put_tracks(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    trk_buf tb;
    if (!wants(w, a) || w->n == 0)
        return;
    if (fill(w->e, a, &tb) != 0) {
        /* keep the count right: a nil never happens (have_state), but be safe */
        mp_nil(w->b);
    } else {
        nas_put_stars_track(w->b, &tb.t, NAS_ENC_HUB);
    }
    acx(a)->stars.gen = w->e->stars.gen;
    w->n--;
}

/* The scan's position refresh of a track the client has, over UDP. */
static void udp_one(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    nas_ac *x = acx(a);
    trk_buf tb;
    const nas_topic *t = w->topic;
    udp_msg m;
    if (!is_pilot(a) || !a->have_state || x->stars.gen != w->e->stars.gen || fill(w->e, a, &tb) != 0)
        return;
    buf_reset(w->dgram);
    nas_put_udp_entity_head(w->dgram, NAS_TOPIC_STARS_TRACKS, t->facility, t->has_subset, t->subset,
                            t->has_sector ? t->sector : NULL, NAS_ENTITY_STARS_TRACK);
    nas_put_stars_track(w->dgram, &tb.t, NAS_ENC_UDP);
    if (w->dgram->err)
        return;
    memset(&m, 0, sizeof m);
    m.buf = (uint8_t *)w->dgram->p;
    m.cap = m.len = w->dgram->len;
    m.addr = w->c->udp;
    (void)udp_send_batch(&w->e->udp, &m, 1);
}

static void send_tracks(nas *e, nas_conn *c, const nas_topic *t, int only_new, int udp)
{
    walk_ctx w;
    buf *b;
    size_t nu, nc;
    memset(&w, 0, sizeof w);
    w.e = e;
    w.only_new = only_new;
    w.udp = udp;
    nu = only_new ? 0 : ns_unsup_count(e);
    nc = only_new ? 0 : ns_coast_count(e);
    v2c_each(e->c, count_tracks, &w);
    if (w.n == 0 && nu == 0 && nc == 0 && only_new)
        return;
    b = nas_call(c, "ReceiveStarsTracks", 2);
    nas_topic_put(b, t);
    mp_array(b, w.n + (uint32_t)nu + (uint32_t)nc);
    w.b = b;
    v2c_each(e->c, put_tracks, &w);
    if (nu)
        ns_unsup_put_tracks(e, b);
    if (nc)
        ns_coast_put_tracks(e, b);
    nas_call_send(c);
}

void nas_stars_push_tracks(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || e->c == NULL)
        return;
    (void)new_gen(e);
    send_tracks(e, c, t, 0, 0);
}

/* ---- full consolidation ------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    const nas_artcc *a;
    const ns_consol *k;
} full_ctx;

/* A track owned on a TCP fully consolidated into one we work: ours now. */
static void full_one(void *ctx, v2c_aircraft *a)
{
    full_ctx *f = ctx;
    nas_ac *x = acx(a);
    int ti;
    if (!is_pilot(a) || !x->have_track || x->trk.owner == 0 || nas_mine(f->e, x->trk.owner, a->session))
        return;
    ti = ns_tcp_of_pos(f->a, nas_pos_of_t(f->e, x->trk.owner, a->session, x->trk.owner_label, NULL));
    if (ti < 0 || ti >= (int)f->k->n || !f->k->manual[ti] || f->k->basic[ti] || f->k->owner[ti] < 0 ||
        ns_consol_session(f->k, ti) != me(f->e))
        return;
    if (nas_send_atc_data(f->e, V2_ATC_INIT_TRACK, a->session, NULL) == 0)
        log_info("nas: %s takes %s: its TCP is fully consolidated here", f->e->callsign, a->label);
}

static void full_consol(nas *e)
{
    const nas_artcc *a = art(e);
    int sf = a && e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    ns_consol k;
    size_t i;
    int any = 0;
    if (sf < 0 || e->state != NAS_S_ONLINE || !e->active || strcmp(e->role, "Observer") == 0 || e->c == NULL)
        return;
    for (i = 0; i < nas_frec_count(e) && !any; i++)
        any = nas_frec_at(e, i)->kind == NAS_FK_STARS_CONSOL;
    if (!any)
        return;
    if (ns_consol_build(e, sf, &k) == 0) {
        /* full consolidations are records without the basic mark */
        size_t j;
        for (j = 0; j < k.n; j++)
            if (k.manual[j]) {
                char t[24];
                const nas_frec *r;
                nas_consolrec cr;
                nas_tcp_text(&a->tcp[j], t);
                r = nas_frec_get(e, a->fac[sf].id, NAS_FK_STARS_CONSOL, t);
                k.basic[j] = (unsigned char)(r == NULL ||
                                             nas_read_consolrec(slice_make((const char *)r->val, r->len), &cr) != 0 ||
                                             cr.basic);
            }
        {
            full_ctx f;
            f.e = e;
            f.a = a;
            f.k = &k;
            v2c_each(e->c, full_one, &f);
        }
    }
    ns_consol_free(&k);
}

/* ---- the scan ----------------------------------------------------------------------------------- */

static void hist_one(void *ctx, v2c_aircraft *a)
{
    nas *e = ctx;
    nas_ac *x = acx(a);
    v2_pose p;
    if (!is_pilot(a) || v2c_pose(e->c, a, e->now, &p) != 0)
        return;
    if (x->stars.nhist == NAS_STARS_HIST)
        x->stars.nhist--;
    memmove(&x->stars.hist[1], &x->stars.hist[0], sizeof x->stars.hist[0] * x->stars.nhist);
    x->stars.hist[0].s = nas_unix_s(e);
    x->stars.hist[0].lat = lat_deg(p.lat);
    x->stars.hist[0].lon = lon_deg(p.lon);
    x->stars.nhist++;
}

static void scan(nas *e)
{
    nas_conn *c = e->owner;
    size_t i;
    v2c_each(e->c, hist_one, e);
    if (!nas_can_call(c) || !has_tracks_sub(c))
        return;
    if (e->stars.gen == 0)
        (void)new_gen(e);
    for (i = 0; i < c->nsubs; i++) {
        const nas_topic *t = &c->subs[i];
        if (strcmp(t->category, "StarsTracks") != 0)
            continue;
        if (c->udp_ok) {
            /* refreshes over UDP; tracks the client lacks over the hub */
            walk_ctx w;
            buf d;
            memset(&w, 0, sizeof w);
            buf_init(&d, 1400);
            w.e = e;
            w.c = c;
            w.topic = t;
            w.dgram = &d;
            v2c_each(e->c, udp_one, &w);
            buf_free(&d);
            send_tracks(e, c, t, 1, 1);
        } else {
            send_tracks(e, c, t, 0, 0);
        }
    }
    consol_check(e);
}

static uint64_t v_poll(nas *e, uint64_t now)
{
    uint64_t c;
    if (e->c == NULL)
        return UINT64_MAX;
    if (e->stars.next_scan == 0 || now >= e->stars.next_scan) {
        e->now = now;
        if (e->stars.next_scan != 0) {
            scan(e);
            full_consol(e);
        }
        e->stars.next_scan = now + NAS_STARS_SCAN_US;
    }
    c = ns_coord_poll(e, now);
    if (c > e->stars.next_scan)
        c = e->stars.next_scan;
    {
        uint64_t d = ns_auto_poll(e, now);
        if (d < c)
            c = d;
    }
    return c;
}

/* ---- the view ------------------------------------------------------------------------------------ */

static void v_bind(nas *e, v2c_aircraft *a)
{
    if (is_pilot(a)) {
        if (a->have_state)
            ns_push_one(e, a);
    } else {
        consol_check(e);
    }
}

static void v_unbind(nas *e, v2c_aircraft *a)
{
    if (is_pilot(a)) {
        if (ns_auto_unbind(e, a))
            acx(a)->stars.gen = 0; /* the display keeps the track: it coasts */
        else
            push_delete(e, a);
    }
    else if (acx(a) != NULL)
        consol_check(e);
}

static void v_state(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a))
        return;
    if (x->stars.gen != e->stars.gen || x->stars.gen == 0)
        ns_push_one(e, a); /* the first state: the client gets the track now */
}

static void v_track(nas *e, v2c_aircraft *a, const nas_track *before)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a))
        return;
    /* A handoff from a TCP was accepted: it owned the track before (the
     * engine of the controller who had it says so, for every display; the
     * server, for a controller with no engine). */
    if (e->state == NAS_S_ONLINE && before->owner != 0 && before->owner == e->self && x->trk.owner != 0 &&
        x->trk.owner != before->owner && before->handoff_to == x->trk.owner)
        ns_tcp_mark(e, ns_tcp_of_pos(art(e), nas_pos_of_t(e, before->owner, a->session, before->owner_label, NULL)), a, 1,
                 0);
    ns_push_one(e, a);
}

static void v_plan(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (is_pilot(a) && x->stars.gen != 0 && x->stars.gen == e->stars.gen)
        ns_push_one(e, a);
}

static void v_message(nas *e, const v2_msg *m)
{
    if (m->type == V2_MSG_ATC_CONFIG)
        consol_check(e);
}

static void v_session(nas *e) { consol_check(e); }

const nas_view_hooks nas_stars_view = {v_bind, v_unbind, v_state, v_track, v_plan, v_message, v_session, v_poll};

static v2c_aircraft *pilot_named(nas *e, const char *cs)
{
    v2c_aircraft *a = cs && cs[0] ? nas_find_name(e, cs) : NULL;
    return is_pilot(a) ? a : NULL;
}

/* ---- controllers by callsign ------------------------------------------------------------------------ */

/* A controller in view by callsign (not ourselves). */
typedef struct {
    const char *cs;
    v2c_aircraft *found;
} atc_ctx;

static void atc_one(void *ctx, v2c_aircraft *a)
{
    atc_ctx *k = ctx;
    if (k->found == NULL && a->kind != V2_ROLE_PILOT && ieq(a->label, k->cs))
        k->found = a;
}

uint64_t nas_atc_named(nas *e, const char *cs)
{
    atc_ctx k;
    k.cs = cs;
    k.found = NULL;
    if (e->c != NULL && cs[0])
        v2c_each(e->c, atc_one, &k);
    return k.found ? k.found->session : 0;
}

void nas_stars_shared_state(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    nas_stars_shared_update u;
    nas_stars_shared cur;
    nas_rec_tail tail;
    v2c_aircraft *a;
    if (nas_read_stars_shared(r, &u) != 0 || u.st.tcp_id[0] == '\0') {
        nas_fail(c, inv, method, "Malformed track state.");
        return;
    }
    if (e->owner != c || e->state != NAS_S_ONLINE) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    if (strcmp(e->role, "Observer") == 0) {
        nas_fail(c, inv, method, "Observers cannot do that.");
        return;
    }
    a = nas_find_id(e, u.track_id);
    if (!is_pilot(a))
        a = pilot_named(e, u.aircraft_id);
    if (!is_pilot(a)) {
        nas_fail(c, inv, method, "No such track.");
        return;
    }
    if (nas_artcc_tcp_index(art(e), u.st.tcp_id) < 0) {
        nas_fail(c, inv, method, "No such TCP.");
        return;
    }
    /* shared with every display of the facility (fields a later version
     * added are kept) */
    ns_tcp_state(e, u.st.tcp_id, acx(a), &cur, &tail);
    if (ns_tcp_state_put(e, &u.st, a, &tail) != 0) {
        nas_fail(c, inv, method, "The track state could not be kept.");
        return;
    }
    ns_push_one(e, a);
    nas_hub_complete_void(c->h, inv);
}

/* ---- shared records ---------------------------------------------------------------------- */

void nas_stars_frec(nas *e, const nas_frec *r, int del)
{
    (void)del;
    if (r->kind == NAS_FK_STARS_TCP) {
        const char *slash = strrchr(r->key, '/');
        v2c_aircraft *a = slash != NULL ? nas_find_id(e, slash + 1) : NULL;
        if (is_pilot(a))
            ns_push_one(e, a);
    } else if (r->kind == NAS_FK_STARS_CONSOL) {
        consol_check(e);
        full_consol(e);
    } else if (r->kind == NAS_FK_STARS_UNSUP) {
        ns_unsup_push(e, r, del);
    } else if (r->kind == NAS_FK_STARS_COORD) {
        ns_coord_frec(e, r, del);
    } else {
        ns_auto_frec(e, r, del);
    }
}

void nas_stars_metar(nas *e, slice station, const char *text) { ns_auto_metar(e, station, text); }

void nas_stars_reset(nas *e) { ns_auto_reset(e); }
