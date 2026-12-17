/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Open positions (posrec.h): this session's POSITION record, everyone's,
 * the controller list the client shows, and who owns a track on which
 * position.
 *
 * Every engine writes one record in its ARTCC and reads those of its ARTCC
 * and the neighbouring ones, so every engine lists the same controllers
 * whatever is in its view. Ownership stays a session on the network (what
 * plaintext and v2 controllers see); a record says which of the session's
 * positions a track is owned on, so a controller on the same position
 * treats it as its own, and when a position is left the tracks follow the
 * rules of the position:
 *   - a primary position changed: tracks move with the controller, unless
 *     someone else still works the position left; then that controller's
 *     engine takes them (INIT_TRACK).
 *   - a secondary position deactivated or closed: its tracks are dropped,
 *     unless someone else works it; then that controller takes them.
 * The engine that takes them is the one with the lowest session among
 * those on the position, so exactly one acts.
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/msgpack.h"

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }

static int can_call(const nas_conn *c) { return nas_can_call(c); }

const char *nas_pos_type(const nas_artcc *a, const nas_pos *p)
{
    if (a == NULL || p == NULL)
        return "Other";
    switch (a->fac[p->fac].type) {
    case NAS_FAC_ARTCC: return "Artcc";
    case NAS_FAC_ATCT: return "Atct";
    default: return "Tracon";
    }
}

/* ---- this session's record --------------------------------------------------------- */

static void fill_pr_pos(const nas_artcc *a, const nas_pos *p, nas_pr_pos *o)
{
    memset(o, 0, sizeof *o);
    if (a == NULL || p == NULL)
        return;
    copy_str(o->facility, sizeof o->facility, a->fac[p->fac].id);
    copy_str(o->position, sizeof o->position, p->id);
    copy_str(o->name, sizeof o->name, p->name);
    copy_str(o->facility_name, sizeof o->facility_name, a->fac[p->fac].name);
    copy_str(o->type, sizeof o->type, nas_pos_type(a, p));
    copy_str(o->radio_name, sizeof o->radio_name, p->radio_name);
    copy_str(o->callsign, sizeof o->callsign, p->callsign);
    copy_str(o->nas_id, sizeof o->nas_id, a->nas_id);
    o->freq_hz = p->freq_hz;
    if (p->has_stars) {
        const nas_tcp *t = nas_artcc_tcp(a, p->tcp);
        int sf = nas_artcc_stars_facility(a, p->fac);
        if (sf >= 0)
            copy_str(o->radar_facility, sizeof o->radar_facility, a->fac[sf].id);
        if (t != NULL) {
            o->has_subset = 1;
            o->subset = t->subset;
            copy_str(o->sector, sizeof o->sector, t->sector);
            nas_tcp_text(t, o->handoff);
        }
    } else if (p->has_eram) {
        copy_str(o->radar_facility, sizeof o->radar_facility, a->fac[0].id);
        copy_str(o->sector, sizeof o->sector, p->eram_sector);
        nas_cat(o->handoff, sizeof o->handoff, a->nas_id, p->eram_sector, (const char *)NULL);
    }
}

static void build_own(nas *e, nas_posrec *r)
{
    const nas_artcc *a = art(e);
    size_t i;
    memset(r, 0, sizeof *r);
    r->active = (uint8_t)(e->active != 0);
    r->role = (uint8_t)nas_role_of(e->role);
    r->rating = (uint8_t)e->rating;
    copy_str(r->callsign, sizeof r->callsign, e->callsign);
    copy_str(r->real_name, sizeof r->real_name, e->real_name);
    if (e->pos == NULL || a == NULL)
        return;
    r->nshows = (uint8_t)nas_tower_shows(e, r->shows, NAS_PR_MAX_SHOWS);
    fill_pr_pos(a, e->pos, &r->pos[0]);
    r->pos[0].primary = 1;
    r->pos[0].active = r->active;
    r->npos = 1;
    for (i = 0; i < NAS_SEC_MAX && r->npos < NAS_PR_MAX_POS; i++) {
        const nas_secondary *s = &e->sec[i];
        nas_pr_pos *o;
        if (s->pos == NULL)
            continue;
        o = &r->pos[r->npos++];
        fill_pr_pos(a, s->pos, o);
        o->active = (uint8_t)(s->active && e->active);
        o->ntrk = s->ntrk;
        memcpy(o->trk, s->trk, sizeof o->trk);
    }
}

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

void nas_pos_publish(nas *e, int force)
{
    const nas_artcc *a = art(e);
    nas_posrec r;
    char key[17];
    uint32_t sig;
    buf b;
    if (a == NULL || e->state != NAS_S_ONLINE || e->self == 0 || e->dedup_k >= 0 || e->ps.no_write)
        return;
    build_own(e, &r);
    buf_init(&b, V2_FACDATA_VALUE_MAX + 1024u);
    nas_put_posrec(&b, &r); /* without the time: the content */
    sig = fnv(2166136261u, b.p, b.len) | 1u;
    if (!force && sig == e->ps.written_sig && nas_now(e) < e->ps.next_write) {
        buf_free(&b);
        return;
    }
    r.alive_ms = nas_net_ms(e);
    buf_reset(&b);
    nas_put_posrec(&b, &r);
    while (!b.err && b.len > V2_FACDATA_VALUE_MAX && r.npos > 1) {
        r.npos--; /* too many secondaries to say: the last ones go */
        buf_reset(&b);
        nas_put_posrec(&b, &r);
    }
    nas_hex64(key, e->self);
    if (!b.err && nas_frec_put(e, a->id, NAS_FK_POSITION, key, e->self, b.p, b.len) == 0) {
        e->ps.written_sig = sig;
        e->ps.next_write = nas_now(e) + (uint64_t)NAS_PR_ALIVE_MS * 1000u;
    }
    buf_free(&b);
}

void nas_pos_withdraw(nas *e)
{
    const nas_artcc *a = art(e);
    char key[17];
    if (a == NULL || e->self == 0 || e->ps.written_sig == 0)
        return;
    nas_hex64(key, e->self);
    nas_frec_del(e, a->id, NAS_FK_POSITION, key);
    e->ps.written_sig = 0;
}

/* ---- everyone's records ------------------------------------------------------------- */

static nas_pr_ent *ent_of(nas *e, uint64_t s)
{
    size_t i;
    for (i = 0; i < e->ps.n; i++)
        if (e->ps.e[i].session == s)
            return &e->ps.e[i];
    return NULL;
}

const nas_posrec *nas_pr_of(nas *e, uint64_t session)
{
    nas_pr_ent *x = session ? ent_of(e, session) : NULL;
    return x ? &x->r : NULL;
}

static int pos_works(const nas_pr_pos *p) { return p->primary || p->active; }

int nas_works(nas *e, const char *position)
{
    size_t i;
    if (e->pos != NULL && strcmp(e->pos->id, position) == 0)
        return 1;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && e->sec[i].active && strcmp(e->sec[i].pos->id, position) == 0)
            return 1;
    return 0;
}

const nas_pos *nas_own_pos_for(nas *e, uint64_t target)
{
    size_t i;
    uint8_t k;
    for (i = 0; target != 0 && i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL)
            for (k = 0; k < e->sec[i].ntrk; k++)
                if (e->sec[i].trk[k] == target)
                    return e->sec[i].pos;
    return e->pos;
}

const nas_pr_pos *nas_pr_owner_pos(nas *e, uint64_t s, uint64_t target)
{
    const nas_posrec *r = nas_pr_of(e, s);
    return r ? nas_posrec_owner_pos(r, target) : NULL;
}

int nas_mine(nas *e, uint64_t s, uint64_t target)
{
    const nas_pr_pos *p;
    if (s == 0)
        return 0;
    if (s == e->self)
        return 1;
    p = nas_pr_owner_pos(e, s, target);
    return p != NULL && pos_works(p) && nas_works(e, p->position);
}

/* Sessions other than `not` whose record works position; the lowest of
 * them. */
static uint64_t lowest_on(nas *e, const char *position, uint64_t not)
{
    uint64_t best = 0;
    size_t i;
    uint8_t k;
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        if (x->session == not)
            continue;
        for (k = 0; k < x->r.npos; k++)
            if (pos_works(&x->r.pos[k]) && strcmp(x->r.pos[k].position, position) == 0) {
                if (best == 0 || x->session < best)
                    best = x->session;
                break;
            }
    }
    return best;
}

static nas_secondary *sec_of_pos(nas *e, const char *position)
{
    size_t i;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && strcmp(e->sec[i].pos->id, position) == 0)
            return &e->sec[i];
    return NULL;
}

static void sec_add(nas_secondary *s, uint64_t target)
{
    uint8_t k;
    for (k = 0; k < s->ntrk; k++)
        if (s->trk[k] == target)
            return;
    if (s->ntrk < NAS_PR_MAX_TRK)
        s->trk[s->ntrk++] = target;
}

static int sec_remove(nas_secondary *s, uint64_t target)
{
    uint8_t k;
    for (k = 0; k < s->ntrk; k++)
        if (s->trk[k] == target) {
            s->trk[k] = s->trk[--s->ntrk];
            return 1;
        }
    return 0;
}

/* Take target from a session that left position (we work it, and are the
 * lowest of those who do). */
static void take_over(nas *e, uint64_t target, const char *position)
{
    nas_secondary *s;
    if (nas_send_atc_data(e, V2_ATC_INIT_TRACK, target, NULL) != 0)
        return;
    s = e->pos != NULL && strcmp(e->pos->id, position) == 0 ? NULL : sec_of_pos(e, position);
    if (s != NULL) {
        sec_add(s, target);
        nas_pos_publish(e, 0);
    }
}

typedef struct {
    nas *e;
    uint64_t from;
    const nas_posrec *old;
    const char *position;
} primary_ctx;

static void take_primary_one(void *ctx, v2c_aircraft *a)
{
    primary_ctx *k = ctx;
    nas_ac *x = acx(a);
    uint8_t i, j;
    if (x == NULL || !x->have_track || x->trk.owner != k->from)
        return;
    for (i = 1; i < k->old->npos; i++)
        for (j = 0; j < k->old->pos[i].ntrk; j++)
            if (k->old->pos[i].trk[j] == a->session)
                return; /* owned on a secondary */
    take_over(k->e, a->session, k->position);
}

static int rec_works(const nas_posrec *r, const char *position)
{
    uint8_t k;
    for (k = 0; r != NULL && k < r->npos; k++)
        if (pos_works(&r->pos[k]) && strcmp(r->pos[k].position, position) == 0)
            return 1;
    return 0;
}

/* Session s's record went from old to now: the positions it left. */
static void positions_left(nas *e, uint64_t s, const nas_posrec *old, const nas_posrec *now)
{
    uint8_t i, k;
    if (old == NULL || now == NULL || s == e->self || e->self == 0 || e->state != NAS_S_ONLINE || !e->active ||
        strcmp(e->role, "Observer") == 0)
        return;
    for (i = 0; i < old->npos; i++) {
        const nas_pr_pos *p = &old->pos[i];
        if (!pos_works(p) || rec_works(now, p->position) || !nas_works(e, p->position) ||
            lowest_on(e, p->position, s) != e->self)
            continue;
        log_info("nas: %s: %s left a position this controller works; its tracks stay on it", e->callsign,
                 old->callsign);
        if (p->primary) {
            primary_ctx c;
            c.e = e;
            c.from = s;
            c.old = old;
            c.position = p->position;
            if (e->c != NULL)
                v2c_each(e->c, take_primary_one, &c);
        } else {
            for (k = 0; k < p->ntrk; k++) {
                v2c_aircraft *a = e->c ? v2c_find_session(e->c, p->trk[k]) : NULL;
                nas_ac *x = acx(a);
                if (x != NULL && x->have_track && x->trk.owner == s)
                    take_over(e, p->trk[k], p->position);
            }
        }
    }
}

void nas_pos_frec(nas *e, const nas_frec *r, int del)
{
    nas_pr_ent *x;
    nas_posrec rec;
    /* a session's own record only (the server ends it with the session) */
    if (r->kind != NAS_FK_POSITION || r->subject == 0 || (!del && r->writer != r->subject))
        return;
    x = ent_of(e, r->subject);
    if (del || nas_read_posrec(slice_make((const char *)r->val, r->len), &rec) != 0) {
        if (x != NULL) {
            *x = e->ps.e[--e->ps.n];
            nas_owner_changed(e, r->subject);
        }
        nas_pos_changed(e);
        return;
    }
    if (x == NULL) {
        if (e->ps.n == e->ps.cap) {
            size_t nc = e->ps.cap ? e->ps.cap * 2u : 16u;
            nas_pr_ent *p = realloc(e->ps.e, nc * sizeof *p);
            if (p == NULL)
                return;
            e->ps.e = p;
            e->ps.cap = nc;
        }
        x = &e->ps.e[e->ps.n++];
        memset(x, 0, sizeof *x);
        x->session = r->subject;
        copy_str(x->artcc, sizeof x->artcc, r->fac);
        x->r = rec;
    } else {
        nas_posrec *old = malloc(sizeof *old);
        if (old != NULL)
            *old = x->r;
        x->r = rec;
        copy_str(x->artcc, sizeof x->artcc, r->fac);
        if (old != NULL) {
            positions_left(e, r->subject, old, &rec);
            free(old);
        }
    }
    nas_owner_changed(e, r->subject);
    nas_pos_changed(e);
}

/* ---- the controller list ------------------------------------------------------------ */

#define MAX_REL 64

typedef struct {
    char f[MAX_REL][NAS_ID_MAX + 1];
    size_t n;
} relset;

static void rel_add(relset *s, const char *id)
{
    size_t i;
    if (id == NULL || id[0] == '\0' || s->n >= MAX_REL)
        return;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->f[i], id) == 0)
            return;
    copy_str(s->f[s->n++], sizeof s->f[0], id);
}

static int rel_has(const relset *s, const char *id)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->f[i], id) == 0)
            return 1;
    return 0;
}

static int below(const nas_artcc *a, int f, int top)
{
    int hops = 0;
    while (f >= 0 && hops++ < (int)a->nfac) {
        if (f == top)
            return 1;
        f = a->fac[f].parent;
    }
    return 0;
}

/* A neighbour, and the facilities above it that might work it top-down
 * (when some ARTCC this engine has the data of knows it). */
static void rel_neighbour(nas *e, const char *id, relset *s)
{
    size_t k;
    rel_add(s, id);
    for (k = 0; k < e->nartcc; k++) {
        const nas_artcc *o = &e->artcc[k];
        int f = nas_artcc_facility(o, id);
        if (f < 0)
            continue;
        for (f = o->fac[f].parent; f >= 0 && s->n < MAX_REL; f = o->fac[f].parent)
            rel_add(s, o->fac[f].id);
        return;
    }
}

static void rel_facility(nas *e, const nas_artcc *a, int f, relset *s)
{
    size_t i;
    int p;
    if (f < 0 || (size_t)f >= a->nfac)
        return;
    for (p = f; p >= 0; p = a->fac[p].parent) {
        rel_add(s, a->fac[p].id); /* those above (they may work us top-down) */
        if (s->n >= MAX_REL)
            break;
    }
    for (i = 0; i < a->nfac; i++)
        if (below(a, (int)i, f))
            rel_add(s, a->fac[i].id); /* those below (we work them top-down) */
    for (i = 0; i < a->fac[f].nnbr; i++)
        rel_neighbour(e, a->ids[a->fac[f].nbr0 + i], s);
}

/* The facilities whose controllers the list shows: the session's own
 * (the primary's and the secondaries'), those above and below them, their
 * configured neighbours and the facilities above those. */
static void relevant(nas *e, relset *s)
{
    const nas_artcc *a = art(e);
    size_t i;
    memset(s, 0, sizeof *s);
    if (a == NULL || e->pos == NULL)
        return;
    rel_facility(e, a, e->pos->fac, s);
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL)
            rel_facility(e, a, e->sec[i].pos->fac, s);
}

typedef struct {
    char id[NAS_ID_MAX + 20];
    const char *callsign;
    const char *real_name;
    const char *role;
    uint32_t freq_hz;
    int active, primary;
    nas_pr_pos p;            /* facility "" for a controller no facility knows */
    char hs[NAS_HS_MAX][24];
    size_t nhs;
} lent;

typedef struct {
    lent *v;
    size_t n, cap;
} llist;

static lent *ladd(llist *l)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2u : 32u;
        lent *p = realloc(l->v, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        l->v = p;
        l->cap = nc;
    }
    memset(&l->v[l->n], 0, sizeof l->v[0]);
    return &l->v[l->n++];
}

static void add_record(llist *l, const char *sid, const nas_posrec *r, int own)
{
    uint8_t i;
    for (i = 0; i < r->npos; i++) {
        const nas_pr_pos *p = &r->pos[i];
        lent *x;
        if (!p->primary && !p->active)
            continue; /* secondaries are shown while active */
        if ((x = ladd(l)) == NULL)
            return;
        if (p->primary)
            copy_str(x->id, sizeof x->id, sid);
        else
            nas_cat(x->id, sizeof x->id, sid, "-", p->position, (const char *)NULL);
        x->callsign = r->callsign;
        x->real_name = r->real_name;
        x->role = nas_role_name(r->role);
        x->freq_hz = r->pos[0].freq_hz; /* the primary frequency on every position */
        x->active = p->primary ? r->active : p->active;
        x->primary = p->primary;
        x->p = *p;
        (void)own;
    }
}

typedef struct {
    nas *e;
    llist *l;
} view_ctx;

static const char *kind_role(uint8_t kind, uint8_t rating, const char *cs)
{
    size_t n = strlen(cs);
    if (kind == V2_ROLE_OBSERVER || rating <= 1 || (n > 4 && strcmp(cs + n - 4, "_OBS") == 0))
        return "Observer";
    return "Controller";
}

static void add_viewed(void *ctx, v2c_aircraft *a)
{
    view_ctx *k = ctx;
    nas_ac *x = acx(a);
    const nas_artcc *ar = art(k->e);
    const nas_pos *p;
    uint32_t f;
    lent *o;
    if (x == NULL || a->kind == V2_ROLE_PILOT || ent_of(k->e, a->session) != NULL || a->session == k->e->pl.leaving)
        return; /* controllers with a record are listed from it */
    f = x->have_atc && x->nfreq > 0 && x->freq_khz[0] != 199998u ? x->freq_khz[0] * 1000u : 0u;
    if ((o = ladd(k->l)) == NULL)
        return;
    copy_str(o->id, sizeof o->id, x->id);
    o->callsign = x->name;
    o->real_name = a->real_name;
    o->role = kind_role(a->kind, a->rating, a->label);
    o->freq_hz = f;
    o->active = x->have_atc && x->facility > 0 && f != 0;
    o->primary = 1;
    p = ar ? nas_artcc_by_callsign(ar, a->label, f) : NULL;
    if (p != NULL)
        fill_pr_pos(ar, p, &o->p);
    else
        copy_str(o->p.name, sizeof o->p.name, x->name);
}

/* How this session's facility data names STARS facilities. */
static size_t stars_ids(nas *e, nas_hs_stars *ids, size_t cap)
{
    const nas_artcc *a = art(e);
    size_t n = 0, i, j;
    int sf = a && e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    if (a == NULL)
        return 0;
    for (i = 0; i < a->nnbrs && n < cap; i++) {
        ids[n].facility = a->nbrs[i].facility;
        ids[n].stars_id = a->nbrs[i].stars_id;
        ids[n].single = a->nbrs[i].single;
        ids[n].number = -1;
        n++;
    }
    for (i = 0; i < a->nhoid; i++) {
        if (a->hoid[i].fac != sf)
            continue;
        for (j = 0; j < n; j++)
            if (strcmp(ids[j].facility, a->hoid[i].facility) == 0)
                break;
        if (j == n) {
            if (n >= cap)
                continue;
            ids[n].facility = a->hoid[i].facility;
            ids[n].stars_id = NULL;
            ids[n].single = 0;
            n++;
        }
        ids[j].number = a->hoid[i].number;
    }
    return n;
}

static void handoff_strings(nas *e, llist *l)
{
    nas_hs_pos *hp;
    nas_hs_stars ids[64];
    size_t nids = stars_ids(e, ids, 64), i;
    if (l->n == 0 || (hp = calloc(l->n, sizeof *hp)) == NULL)
        return;
    for (i = 0; i < l->n; i++) {
        const nas_pr_pos *p = &l->v[i].p;
        hp[i].stars = p->has_subset && p->sector[0] && p->radar_facility[0];
        hp[i].eram = !p->has_subset && p->sector[0] && p->nas_id[0] && strcmp(p->type, "Artcc") == 0;
        hp[i].facility = hp[i].stars ? p->radar_facility : p->facility;
        hp[i].nas_id = p->nas_id;
        hp[i].subset = p->subset;
        hp[i].sector = p->sector;
        hp[i].active = l->v[i].active && strcmp(l->v[i].role, "Observer") != 0;
    }
    for (i = 0; i < l->n; i++)
        l->v[i].nhs = hp[i].active ? nas_handoff_strings(hp, l->n, i, ids, nids, l->v[i].hs) : 0;
    free(hp);
}

static void build_list(nas *e, llist *l)
{
    relset rel;
    nas_posrec own;
    size_t i;
    view_ctx vc;
    memset(l, 0, sizeof *l);
    relevant(e, &rel);
    build_own(e, &own);
    if (own.npos > 0)
        add_record(l, e->session_id, &own, 1);
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        char sid[17];
        uint8_t k;
        int shown = 0;
        if (x->session == e->self || x->r.npos == 0 || nas_posrec_stale(&x->r, nas_net_ms(e)))
            continue;
        for (k = 0; k < x->r.npos && !shown; k++)
            shown = rel_has(&rel, x->r.pos[k].facility);
        if (!shown)
            continue;
        nas_hex64(sid, x->session);
        add_record(l, sid, &x->r, 0);
    }
    vc.e = e;
    vc.l = l;
    if (e->c != NULL)
        v2c_each(e->c, add_viewed, &vc);
    handoff_strings(e, l);
}

static void put_entry(buf *b, const lent *x)
{
    nas_open_pos o;
    memset(&o, 0, sizeof o);
    o.id = x->id;
    o.callsign = x->callsign;
    o.freq_hz = x->freq_hz;
    o.active = x->active;
    o.primary = x->primary;
    o.role = x->role;
    o.real_name = x->real_name;
    o.name = x->p.name[0] ? x->p.name : x->callsign;
    if (x->p.facility[0]) {
        o.facility_id = x->p.facility;
        o.facility_name = x->p.facility_name[0] ? x->p.facility_name : NULL;
        o.type = x->p.type[0] ? x->p.type : NULL;
        o.radar_facility_id = x->p.radar_facility[0] ? x->p.radar_facility : NULL;
        o.has_subset = x->p.has_subset;
        o.subset = x->p.subset;
        o.sector_id = x->p.sector[0] ? x->p.sector : NULL;
        o.radio_name = x->p.radio_name[0] ? x->p.radio_name : NULL;
        o.handoff = x->p.handoff[0] ? x->p.handoff : (x->nhs ? x->hs[0] : NULL);
        o.position_id = x->p.position;
        o.valid = (const char (*)[24])x->hs;
        o.nvalid = x->nhs;
    } else {
        o.valid = (const char (*)[24])x->hs;
        o.nvalid = 0;
    }
    nas_put_open_position(b, &o);
}

static uint32_t entry_sig(const lent *x)
{
    buf b;
    uint32_t h;
    buf_init(&b, 8192);
    put_entry(&b, x);
    h = fnv(2166136261u, b.p, b.len);
    buf_free(&b);
    return h;
}

static void free_list(llist *l) { free(l->v); }

static int sub_open_positions(const nas_conn *c, size_t *at, size_t from)
{
    size_t i;
    for (i = from; i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, "OpenPositions") == 0) {
            *at = i;
            return 1;
        }
    return 0;
}

static void remember(nas *e, const llist *l, const uint32_t *sig)
{
    size_t i;
    if (l->n > e->ps.capsent) {
        nas_sent_pos *p = realloc(e->ps.sent, l->n * sizeof *p);
        if (p == NULL) {
            e->ps.nsent = 0;
            return;
        }
        e->ps.sent = p;
        e->ps.capsent = l->n;
    }
    for (i = 0; i < l->n; i++) {
        copy_str(e->ps.sent[i].id, sizeof e->ps.sent[i].id, l->v[i].id);
        e->ps.sent[i].sig = sig[i];
    }
    e->ps.nsent = l->n;
}

void nas_push_open_positions(nas *e, nas_conn *c, const nas_topic *t)
{
    llist l;
    uint32_t *sig;
    size_t i;
    buf *b;
    if (!can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || e->dedup_k >= 0)
        return;
    build_list(e, &l);
    sig = calloc(l.n ? l.n : 1u, sizeof *sig);
    b = nas_call(c, "ReceiveOpenPositions", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)l.n);
    for (i = 0; i < l.n; i++) {
        put_entry(b, &l.v[i]);
        if (sig != NULL)
            sig[i] = entry_sig(&l.v[i]);
    }
    nas_call_send(c);
    if (sig != NULL)
        remember(e, &l, sig);
    free(sig);
    free_list(&l);
}

void nas_pos_changed(nas *e)
{
    nas_conn *c = e->owner;
    llist l;
    uint32_t *sig;
    unsigned char *seen;
    size_t i, j, nchg = 0, ndel = 0, at;
    if (!can_call(c) || e->state != NAS_S_ONLINE || e->dedup_k >= 0 || !sub_open_positions(c, &at, 0))
        return;
    build_list(e, &l);
    sig = calloc(l.n ? l.n : 1u, sizeof *sig);
    seen = calloc(e->ps.nsent ? e->ps.nsent : 1u, 1);
    if (sig == NULL || seen == NULL) {
        free(sig);
        free(seen);
        free_list(&l);
        return;
    }
    for (i = 0; i < l.n; i++) {
        int same = 0;
        sig[i] = entry_sig(&l.v[i]);
        for (j = 0; j < e->ps.nsent; j++)
            if (strcmp(e->ps.sent[j].id, l.v[i].id) == 0) {
                seen[j] = 1;
                same = e->ps.sent[j].sig == sig[i];
                break;
            }
        if (!same)
            nchg++;
    }
    for (j = 0; j < e->ps.nsent; j++)
        ndel += !seen[j];
    do {
        const nas_topic *t = &c->subs[at];
        buf *b;
        if (nchg > 0) {
            b = nas_call(c, "ReceiveOpenPositions", 2);
            nas_topic_put(b, t);
            mp_array(b, (uint32_t)nchg);
            for (i = 0; i < l.n; i++) {
                int same = 0;
                for (j = 0; j < e->ps.nsent; j++)
                    if (strcmp(e->ps.sent[j].id, l.v[i].id) == 0) {
                        same = e->ps.sent[j].sig == sig[i];
                        break;
                    }
                if (!same)
                    put_entry(b, &l.v[i]);
            }
            nas_call_send(c);
        }
        if (ndel > 0) {
            b = nas_call(c, "DeleteOpenPositions", 2);
            nas_topic_put(b, t);
            mp_array(b, (uint32_t)ndel);
            for (j = 0; j < e->ps.nsent; j++)
                if (!seen[j])
                    mp_str(b, e->ps.sent[j].id);
            nas_call_send(c);
        }
    } while (sub_open_positions(c, &at, at + 1u));
    remember(e, &l, sig);
    free(sig);
    free(seen);
    free_list(&l);
}

uint64_t nas_pos_poll(nas *e, uint64_t now)
{
    uint64_t next;
    if (e->state != NAS_S_ONLINE || e->dedup_k >= 0)
        return UINT64_MAX;
    if (e->ps.written_sig != 0 && now >= e->ps.next_write)
        nas_pos_publish(e, 1);
    if (now >= e->ps.next_check) {
        /* records that went quiet leave the list (and come back if written) */
        e->ps.next_check = now + 5000000u;
        nas_pos_changed(e);
    }
    next = e->ps.next_check;
    if (e->ps.written_sig != 0 && e->ps.next_write < next)
        next = e->ps.next_write;
    return next;
}

void nas_pos_reset(nas *e)
{
    free(e->ps.e);
    free(e->ps.sent);
    memset(&e->ps, 0, sizeof e->ps);
    memset(e->sec, 0, sizeof e->sec);
    e->old_freq_hz = 0;
}

/* ---- secondary positions ------------------------------------------------------------ */

static const nas_pos *find_position(nas *e, const char *facility, const char *position, char *err, size_t cap)
{
    const nas_artcc *a = art(e);
    const nas_pos *p = a ? nas_artcc_position(a, position) : NULL;
    if (p == NULL || (facility[0] && strcmp(a->fac[p->fac].id, facility) != 0)) {
        nas_cat(err, cap, "Unknown position.", (const char *)NULL);
        return NULL;
    }
    return p;
}

nas_secondary *nas_sec_by_sector(nas *e, const char *facility, int has_subset, int subset, const char *sector)
{
    const nas_artcc *a = art(e);
    size_t i;
    if (a == NULL || sector == NULL || sector[0] == '\0')
        return NULL;
    for (i = 0; i < NAS_SEC_MAX; i++) {
        const nas_pos *p = e->sec[i].pos;
        const nas_tcp *t;
        int sf;
        if (p == NULL)
            continue;
        if (p->has_eram && strcmp(p->eram_sector, sector) == 0)
            return &e->sec[i];
        if (!p->has_stars || (t = nas_artcc_tcp(a, p->tcp)) == NULL)
            continue;
        sf = nas_artcc_stars_facility(a, p->fac);
        if (strcmp(t->sector, sector) == 0 && (!has_subset || t->subset == subset) &&
            (facility == NULL || facility[0] == '\0' || (sf >= 0 && strcmp(a->fac[sf].id, facility) == 0) ||
             strcmp(a->fac[p->fac].id, facility) == 0))
            return &e->sec[i];
    }
    return NULL;
}

void nas_sec_took(nas *e, nas_secondary *sec, uint64_t target)
{
    size_t i;
    int ch = 0;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (&e->sec[i] != sec)
            ch |= sec_remove(&e->sec[i], target);
    if (sec != NULL) {
        uint8_t before = sec->ntrk;
        sec_add(sec, target);
        ch |= sec->ntrk != before;
    }
    if (ch) {
        nas_pos_publish(e, 0);
        if (e->c != NULL)
            nas_track_refresh(e, v2c_find_session(e->c, target));
    }
}

/* A secondary position comes off: its tracks are dropped unless someone
 * else works it (then that controller's engine takes them). */
static void sec_release(nas *e, nas_secondary *s)
{
    uint8_t k;
    int keep = lowest_on(e, s->pos->id, e->self) != 0;
    for (k = 0; k < s->ntrk; k++) {
        v2c_aircraft *a = e->c ? v2c_find_session(e->c, s->trk[k]) : NULL;
        nas_ac *x = acx(a);
        if (!keep && x != NULL && x->have_track && x->trk.owner == e->self)
            (void)nas_send_atc_data(e, V2_ATC_DROP_TRACK, s->trk[k], NULL);
    }
    if (!keep)
        s->ntrk = 0;
}

static int sec_allowed(nas *e, const nas_pos *p, char *err, size_t cap)
{
    const nas_artcc *a = art(e);
    int sfp, sfm;
    if (p == e->pos) {
        nas_cat(err, cap, "That is the primary position.", (const char *)NULL);
        return 0;
    }
    if (!p->has_stars) {
        nas_cat(err, cap, "Only STARS positions can be secondary positions.", (const char *)NULL);
        return 0;
    }
    /* From an ERAM position: any terminal facility of the ARTCC; from a
     * STARS position: the same terminal facility (its towers included). */
    sfp = nas_artcc_stars_facility(a, p->fac);
    sfm = e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    if (e->pos != NULL && !e->pos->has_eram && sfm != sfp) {
        nas_cat(err, cap, "That position is in another facility.", (const char *)NULL);
        return 0;
    }
    return 1;
}

int nas_sec_open(nas *e, const char *facility, const char *position, char *err, size_t cap)
{
    const nas_pos *p = find_position(e, facility, position, err, cap);
    size_t i;
    if (p == NULL || !sec_allowed(e, p, err, cap))
        return -1;
    if (sec_of_pos(e, position) != NULL)
        return 0;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos == NULL) {
            memset(&e->sec[i], 0, sizeof e->sec[i]);
            e->sec[i].pos = p;
            nas_frec_sync(e, 0); /* its facility's neighbours */
            nas_pos_publish(e, 0);
            nas_pos_changed(e);
            return 0;
        }
    nas_cat(err, cap, "Too many secondary positions.", (const char *)NULL);
    return -1;
}

int nas_sec_close(nas *e, const char *facility, const char *position, char *err, size_t cap)
{
    nas_secondary *s;
    if (find_position(e, facility, position, err, cap) == NULL)
        return -1;
    if ((s = sec_of_pos(e, position)) == NULL)
        return 0;
    if (s->active)
        sec_release(e, s);
    memset(s, 0, sizeof *s);
    nas_session_frequencies(e);
    nas_frec_sync(e, 0);
    nas_pos_publish(e, 0);
    nas_pos_changed(e);
    return 0;
}

int nas_sec_activate(nas *e, const char *facility, const char *position, int on, char *err, size_t cap)
{
    nas_secondary *s;
    if (find_position(e, facility, position, err, cap) == NULL)
        return -1;
    if ((s = sec_of_pos(e, position)) == NULL) {
        nas_cat(err, cap, "That position is not open.", (const char *)NULL);
        return -1;
    }
    if (on && (!e->active || strcmp(e->role, "Observer") == 0)) {
        nas_cat(err, cap, "Activate the session first.", (const char *)NULL);
        return -1;
    }
    if (s->active == on)
        return 0;
    if (!on)
        sec_release(e, s);
    s->active = on;
    nas_session_frequencies(e);
    nas_pos_publish(e, 0);
    nas_pos_changed(e);
    return 0;
}

int nas_pos_change(nas *e, const nas_pos *p, char *err, size_t cap)
{
    const nas_pos *old = e->pos;
    if (old == NULL || p->fac != old->fac) {
        nas_cat(err, cap, "Positions can only change within the facility.", (const char *)NULL);
        return -1;
    }
    if (p == old)
        return 0;
    if (sec_of_pos(e, p->id) != NULL) {
        nas_cat(err, cap, "That position is open as a secondary position.", (const char *)NULL);
        return -1;
    }
    /* The callsign stays; the position left is still received. Tracks stay
     * with this session (they follow the controller), unless someone else
     * works the position left: their engine takes them from the record. */
    e->old_freq_hz = old->freq_hz != p->freq_hz ? old->freq_hz : 0u;
    log_info("nas: %s: position %s -> %s", e->callsign, old->id, p->id);
    nas_session_position(e, p);
    nas_frec_sync(e, 0);
    nas_pos_publish(e, 0);
    nas_pos_changed(e);
    nas_owner_changed(e, e->self);
    return 0;
}

/* ---- the leader --------------------------------------------------------------------- */

uint64_t nas_leader_of(nas *e, const char *facility)
{
    nas_leader_cand *c;
    size_t i, n = 0;
    uint64_t r;
    uint32_t now = nas_net_ms(e);
    if (e->ps.n == 0 || (c = calloc(e->ps.n, sizeof *c)) == NULL)
        return 0;
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        uint8_t k;
        c[n].session = x->session;
        for (k = 0; k < x->r.npos; k++)
            if (pos_works(&x->r.pos[k]) &&
                (strcmp(x->r.pos[k].facility, facility) == 0 || strcmp(x->r.pos[k].radar_facility, facility) == 0))
                c[n].works = 1;
        c[n].controls = x->r.active && x->r.role != NAS_ROLE_OBSERVER;
        c[n].alive = !nas_posrec_stale(&x->r, now);
        n++;
    }
    r = nas_leader_pick(c, n);
    free(c);
    return r;
}

uint64_t nas_artcc_leader(nas *e)
{
    const nas_artcc *a = art(e);
    nas_leader_cand *c;
    size_t i, n = 0;
    uint64_t r;
    uint32_t now = nas_net_ms(e);
    if (a == NULL || e->ps.n == 0 || (c = calloc(e->ps.n, sizeof *c)) == NULL)
        return 0;
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        c[n].session = x->session;
        c[n].works = strcmp(x->artcc, a->id) == 0;
        c[n].controls = x->r.active && x->r.role != NAS_ROLE_OBSERVER;
        c[n].alive = !nas_posrec_stale(&x->r, now);
        n++;
    }
    r = nas_leader_pick(c, n);
    free(c);
    return r;
}

int nas_acts_for(nas *e, uint64_t writer)
{
    if (e->self == 0)
        return 0;
    if (writer == e->self)
        return 1;
    if (writer != 0 && nas_pr_of(e, writer) != NULL)
        return 0; /* another engine: it acts for itself */
    return nas_artcc_leader(e) == e->self;
}

/* ---- text senders ------------------------------------------------------------------- */

const char *nas_sender_name(nas *e, uint64_t s, int radio, char *out, size_t cap)
{
    const nas_posrec *r = nas_pr_of(e, s);
    const nas_pr_pos *p;
    if (r == NULL || r->npos == 0)
        return NULL;
    p = &r->pos[0];
    if (radio) {
        copy_str(out, cap, p->radio_name[0] ? p->radio_name : r->callsign);
        return out;
    }
    nas_cat(out, cap, p->facility, " ", p->name[0] ? p->name : r->callsign,
            r->role == NAS_ROLE_STUDENT ? " (S)" : r->role == NAS_ROLE_INSTRUCTOR ? " (I)" : "", (const char *)NULL);
    return out;
}

/* ---- handoff ids ------------------------------------------------------------------- */

static uint64_t sid_of(const char *id)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 16; i++) {
        char c = id[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return 0;
        v = v << 4 | (uint64_t)d;
    }
    return v;
}

uint64_t nas_stars_handoff_target(nas *e, const char *radar_fac, int subset, const char *id, int pointout)
{
    llist l;
    const nas_artcc *a = art(e);
    uint64_t hit = 0;
    size_t i, k;
    int other_c = 0;
    build_list(e, &l);
    /* "C" is the host ARTCC unless another ARTCC open here has NAS id C */
    for (i = 0; i < l.n; i++)
        if (l.v[i].p.nas_id[0] == 'C' && l.v[i].p.nas_id[1] == '\0' && a != NULL && strcmp(l.v[i].p.facility, a->id) != 0)
            other_c = 1;
    for (i = 0; i < l.n && hit == 0; i++) {
        const lent *x = &l.v[i];
        const nas_pr_pos *p = &x->p;
        int stars = p->has_subset && p->sector[0] && p->radar_facility[0];
        int same = stars && strcmp(p->radar_facility, radar_fac) == 0;
        if (!x->active || strcmp(x->role, "Observer") == 0 || x->nhs == 0)
            continue;
        if (same) {
            char tcp[24], sub[12];
            (void)nas_dec(sub, sizeof sub, p->subset, 0);
            nas_cat(tcp, sizeof tcp, sub, p->sector, (const char *)NULL);
            if (strcmp(id, tcp) == 0 || (p->subset == subset && strcmp(id, p->sector) == 0))
                hit = sid_of(x->id);
            continue;
        }
        if (pointout)
            continue; /* point-outs stay in the STARS system */
        for (k = 0; k < x->nhs && hit == 0; k++) {
            /* another facility's bare TCP or sector names nothing here */
            if (stars && (k == 0 || strcmp(x->hs[k], p->sector) == 0))
                continue;
            if (!stars && strcmp(x->hs[k], p->sector) == 0)
                continue;
            if (strcmp(x->hs[k], id) == 0)
                hit = sid_of(x->id);
        }
        if (hit == 0 && !stars && !other_c && a != NULL && strcmp(p->facility, a->id) == 0 && id[0] == 'C') {
            /* the host ARTCC by C */
            size_t open = 0, j;
            for (j = 0; j < l.n; j++)
                open += l.v[j].active && !l.v[j].p.has_subset && strcmp(l.v[j].p.facility, a->id) == 0 &&
                        l.v[j].p.sector[0];
            if (strcmp(id + 1, p->sector) == 0 || (id[1] == '\0' && open == 1))
                hit = sid_of(x->id);
        }
    }
    free_list(&l);
    return hit;
}

uint64_t nas_eram_handoff_target(nas *e, const char *id, int pointout, int *kind)
{
    llist l;
    const nas_artcc *a = art(e);
    uint64_t hit = 0;
    size_t i, k;
    *kind = NAS_HT_NONE;
    if (a == NULL || id[0] == '\0')
        return 0;
    build_list(e, &l);
    for (i = 0; i < l.n && hit == 0; i++) {
        const lent *x = &l.v[i];
        const nas_pr_pos *p = &x->p;
        int stars = p->has_subset && p->sector[0] && p->radar_facility[0];
        int eram = !p->has_subset && p->sector[0] && p->nas_id[0] && strcmp(p->type, "Artcc") == 0;
        int ours = strcmp(p->facility, a->id) == 0;
        if (!x->active || strcmp(x->role, "Observer") == 0)
            continue;
        if (eram) {
            for (k = 0; k < x->nhs && hit == 0; k++) {
                /* another ARTCC's sector only with its NAS id */
                if (!ours && strcmp(x->hs[k], p->sector) == 0)
                    continue;
                if (strcmp(x->hs[k], id) == 0) {
                    hit = sid_of(x->id);
                    *kind = NAS_HT_ERAM;
                }
            }
            continue;
        }
        if (pointout)
            continue; /* point-outs go to ERAM sectors only */
        if (stars) {
            /* a TCP with the facility's ids ("B1A", "BOA1A"): never bare */
            for (k = 1; k < x->nhs && hit == 0; k++)
                if (strcmp(x->hs[k], p->sector) != 0 && strcmp(x->hs[k], id) == 0) {
                    hit = sid_of(x->id);
                    *kind = NAS_HT_STARS;
                }
            continue;
        }
        if (x->callsign != NULL && strcmp(x->callsign, id) == 0) {
            hit = sid_of(x->id);
            *kind = NAS_HT_OTHER;
        }
    }
    free_list(&l);
    return hit;
}
