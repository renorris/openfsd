/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STARS state shared through facility records beyond tracks: unsupported
 * data blocks, coordination (rundown) lists and configuration plans.
 *
 * Unsupported data blocks are STARS_UNSUP records in the STARS facility's
 * channel (key: the block's track id, subject: its owner, so a block goes
 * when its owner leaves). Every display of the facility shows them as
 * tracks with no target.
 *
 * Coordination lists are STARS_COORD records (key: list "/" aircraft id),
 * one per entry, written by the engine of the controller who typed the
 * command; a command decides by the entry's state as the records say. The
 * timed states (an acknowledgement's expiry and the warning before it, a
 * recall shown for a while) come from the times stored in the record and
 * network time, the same at every engine. The facility's leader removes
 * entries of flights radar has acquired (departed and tracked). A
 * receiver's automatic acknowledgement is a record too (key: list "/#"
 * TCP id).
 *
 * Configuration plans: no command changes them (none is documented), so a
 * terminal sector's plan is the facility's first, at every engine.
 */
#include "nas/starsint.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#define ACK_LIFE_MS 180000u   /* an acknowledgement (a release) lasts 3 minutes */
#define WARN_MS 60000u        /* the warning comes a minute before it ends */
#define RECALL_MS 10000u      /* RECALL shows 10 s */
#define COORD_POLL_US 1000000u

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static uint64_t me(nas *e) { return e->c ? v2c_session(e->c) : 0; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_slice(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    if (n)
        memcpy(dst, v.p, n);
    dst[n] = '\0';
}

static uint32_t ack_life(nas *e) { return e->cfg.coord_ack_ms ? (uint32_t)e->cfg.coord_ack_ms : ACK_LIFE_MS; }
static uint32_t warn_ms(nas *e) { return e->cfg.coord_warn_ms ? (uint32_t)e->cfg.coord_warn_ms : WARN_MS; }
static uint32_t recall_ms(nas *e) { return e->cfg.coord_recall_ms ? (uint32_t)e->cfg.coord_recall_ms : RECALL_MS; }

static int has_sub(const nas_conn *c, const char *category)
{
    size_t i;
    for (i = 0; c != NULL && i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, category) == 0)
            return 1;
    return 0;
}

/* ---- unsupported data blocks ------------------------------------------------------------- */

static int unsup_of(const nas_frec *r, ns_unsup *out)
{
    if (r->kind != NAS_FK_STARS_UNSUP || nas_read_unsuprec(slice_make((const char *)r->val, r->len), &out->u) != 0)
        return 0;
    out->r = r;
    return 1;
}

int ns_unsup_get(nas *e, const char *id, ns_unsup *out)
{
    size_t i;
    for (i = 0; id != NULL && id[0] && i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (r->kind == NAS_FK_STARS_UNSUP && strcmp(r->key, id) == 0 && unsup_of(r, out))
            return 1;
    }
    return 0;
}

int ns_unsup_by_aid(nas *e, const char *aid, size_t *i, ns_unsup *out)
{
    for (; *i < nas_frec_count(e); (*i)++) {
        const nas_frec *r = nas_frec_at(e, *i);
        if (unsup_of(r, out) && strcmp(out->u.aid, aid) == 0) {
            (*i)++;
            return 0;
        }
    }
    return -1;
}

int ns_unsup_put(nas *e, const char *fac, const char *id, const nas_unsuprec *u)
{
    buf b;
    int rc;
    buf_init(&b, 256);
    nas_put_unsuprec(&b, u);
    rc = nas_rec_put(e, fac, NAS_FK_STARS_UNSUP, id, u->owner, &b);
    buf_free(&b);
    return rc;
}

int ns_unsup_delete(nas *e, const ns_unsup *b)
{
    char fac[NAS_FREC_FAC_MAX + 1], key[NAS_FREC_KEY_MAX + 1];
    copy_str(fac, sizeof fac, b->r->fac);
    copy_str(key, sizeof key, b->r->key);
    nas_frec_del(e, fac, NAS_FK_STARS_UNSUP, key);
    return 0;
}

/* Blocks of the STARS facilities the client displays. */
static int unsup_shown(nas *e, const nas_frec *r)
{
    const nas_artcc *a = art(e);
    int sf = a && e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    return r->kind == NAS_FK_STARS_UNSUP && sf >= 0 && strcmp(r->fac, a->fac[sf].id) == 0;
}

typedef struct {
    nas_stars_track t;
    nas_owner_buf owner, peer;
} unsup_trk;

static void unsup_fill(nas *e, const ns_unsup *b, unsup_trk *s)
{
    nas_stars_track *t = &s->t;
    memset(s, 0, sizeof *s);
    t->id = b->r->key;
    t->aircraft_id = b->u.aid;
    t->unsupported = 1;
    t->lat = b->u.lat;
    t->lon = b->u.lon;
    t->has_gs = 1;
    t->gs = 0;
    t->voice = NAS_VOICE_UNKNOWN;
    t->xpdr = 0;
    if (b->u.temp_alt > 0) {
        t->has_temp = 1;
        t->temp = b->u.temp_alt;
    }
    t->sp1 = b->u.sp1[0] ? b->u.sp1 : NULL;
    t->sp2 = b->u.sp2[0] ? b->u.sp2 : NULL;
    t->msaw_off = 1; /* a VFR plan's */
    if (b->u.owner != 0) {
        nas_owner_of(e, b->u.owner, b->u.owner_label, &s->owner);
        t->owner = &s->owner.o;
    }
    if (b->u.handoff_to != 0) {
        nas_owner_of(e, b->u.handoff_to, NULL, &s->peer);
        t->peer = &s->peer.o;
    }
}

size_t ns_unsup_count(nas *e)
{
    size_t i, n = 0;
    ns_unsup b;
    for (i = 0; i < nas_frec_count(e); i++)
        if (unsup_shown(e, nas_frec_at(e, i)) && unsup_of(nas_frec_at(e, i), &b))
            n++;
    return n;
}

void ns_unsup_put_tracks(nas *e, buf *b)
{
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        ns_unsup u;
        unsup_trk s;
        if (!unsup_shown(e, r) || !unsup_of(r, &u))
            continue;
        unsup_fill(e, &u, &s);
        nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
    }
}

void ns_unsup_push(nas *e, const nas_frec *r, int del)
{
    nas_conn *c = e->owner;
    ns_unsup u;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || !unsup_shown(e, r))
        return;
    if (!del && !unsup_of(r, &u))
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, del ? "DeleteStarsTracks" : "ReceiveStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        if (del) {
            mp_str(b, r->key);
        } else {
            unsup_trk s;
            unsup_fill(e, &u, &s);
            nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
        }
        nas_call_send(c);
    }
}

/* ---- facility adaptation ------------------------------------------------------------------- */

static int internal_apt(nas *e, int sf, const char *id)
{
    const nas_artcc *a = art(e);
    size_t i;
    if (a == NULL || sf < 0 || id[0] == '\0')
        return 0;
    for (i = 0; i < a->fac[sf].niapt; i++)
        if (nas_same_airport(e, a->ids[a->fac[sf].iapt0 + i], id))
            return 1;
    return 0;
}

int ns_flight_type(nas *e, int sf, const char *dep, const char *dest)
{
    if (internal_apt(e, sf, dep))
        return NAS_FT_DEPARTURE;
    if (internal_apt(e, sf, dest))
        return NAS_FT_ARRIVAL;
    return NAS_FT_OVERFLIGHT;
}

const char *ns_config_plan(nas *e, int sf, const char *terminal_sector)
{
    (void)terminal_sector; /* every terminal sector starts with the facility's first plan */
    return nas_artcc_default_plan(art(e), sf);
}

/* The route's elements, one at a time (dots and spaces split them). */
static int next_elem(const char **p, char *out, size_t cap)
{
    const char *s = *p, *b;
    while (*s == ' ' || *s == '.')
        s++;
    if (*s == '\0')
        return 0;
    b = s;
    while (*s && *s != ' ' && *s != '.')
        s++;
    copy_slice(out, cap, slice_make(b, (size_t)(s - b)));
    *p = s;
    return 1;
}

static int route_has(const char *route, const char *elem)
{
    char w[48];
    const char *p = route;
    while (next_elem(&p, w, sizeof w)) {
        char *slash = strchr(w, '/');
        if (slash)
            *slash = '\0';
        if (strcmp(w, elem) == 0)
            return 1;
    }
    return 0;
}

void ns_coord_fix(nas *e, int sf, const char *route, int departure, char out[8])
{
    const nas_artcc *a = art(e);
    char w[48];
    const char *p = route;
    size_t i, j;
    out[0] = '\0';
    if (a == NULL || route == NULL)
        return;
    /* route-based coordination: the SID (or STAR) on the route */
    while (next_elem(&p, w, sizeof w)) {
        char *slash = strchr(w, '/');
        if (slash)
            *slash = '\0';
        for (i = 0; i < a->nrbc; i++) {
            const nas_rbc *r = &a->rbc[i];
            if (r->fac != sf || r->star == departure || !nas_route_pattern(r->route, w))
                continue;
            for (j = 0; j < r->nfix; j++) {
                const nas_rbc_fix *f = &a->rbcfix[r->fix0 + j];
                if (f->ref[0] == '\0' || route_has(route, f->ref)) {
                    copy_str(out, 8, f->fix);
                    return;
                }
            }
        }
    }
    /* else the first (departures) or last (arrivals) fix with an abbreviation */
    p = route;
    while (next_elem(&p, w, sizeof w))
        for (i = 0; i < a->nsfix; i++) {
            const nas_stars_fix *f = &a->sfix[i];
            const char *ab = departure ? f->exit : f->entry;
            if (f->fac == sf && ab[0] && strcmp(f->id, w) == 0) {
                copy_str(out, 8, ab);
                if (departure)
                    return;
            }
        }
}

/* ---- coordination entries ------------------------------------------------------------------ */

typedef struct {
    const nas_frec *r;
    nas_coordrec c;
    char aid[16];
} entry;

static int entry_of(const nas_frec *r, const char *fac, const char *list, entry *out)
{
    size_t ln = strlen(list);
    if (r->kind != NAS_FK_STARS_COORD || strcmp(r->fac, fac) != 0 || strncmp(r->key, list, ln) != 0 ||
        r->key[ln] != '/' || r->key[ln + 1] == '#' || r->key[ln + 1] == '\0')
        return 0;
    if (nas_read_coordrec(slice_make((const char *)r->val, r->len), &out->c) != 0)
        return 0;
    out->r = r;
    copy_str(out->aid, sizeof out->aid, r->key + ln + 1);
    return 1;
}

static int by_seq(const void *x, const void *y)
{
    const entry *a = x, *b = y;
    if (a->c.seq != b->c.seq)
        return a->c.seq < b->c.seq ? -1 : 1;
    return strcmp(a->aid, b->aid);
}

/* A list's entries in order; the caller frees *out. */
static size_t entries(nas *e, const char *fac, const char *list, entry **out)
{
    size_t i, n = 0, cap = 0;
    entry *v = NULL;
    for (i = 0; i < nas_frec_count(e); i++) {
        entry x;
        if (!entry_of(nas_frec_at(e, i), fac, list, &x))
            continue;
        if (n == cap) {
            size_t nc = cap ? cap * 2u : 8u;
            entry *p = realloc(v, nc * sizeof *v);
            if (p == NULL)
                break;
            v = p;
            cap = nc;
        }
        v[n++] = x;
    }
    if (n > 1)
        qsort(v, n, sizeof *v, by_seq);
    *out = v;
    return n;
}

static int departed(nas *e, const char *aid)
{
    v2c_aircraft *a = nas_find_name(e, aid);
    nas_ac *x = acx(a);
    char dep[9] = "";
    v2_msg m;
    if (!is_pilot(a))
        return 0;
    if (x->fp != NULL && v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK)
        copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    return nas_plan_activated(e, a, aid, dep);
}

static int status_of(nas *e, const entry *x, uint32_t *expire)
{
    return nas_coord_status(&x->c, nas_net_ms(e), departed(e, x->aid), ack_life(e), warn_ms(e), recall_ms(e), expire);
}

/* A receiver's automatic acknowledgement: its record, else the adaptation. */
static int auto_ack(nas *e, const char *fac, const nas_slist *l, const nas_coord_recv *cr)
{
    char key[NAS_FREC_KEY_MAX + 1];
    const nas_frec *r;
    nas_cat(key, sizeof key, l->id, "/#", cr->tcp, (const char *)NULL);
    r = nas_frec_get(e, fac, NAS_FK_STARS_COORD, key);
    if (r != NULL && r->len >= 3) {
        /* [version, on] */
        mp_reader m;
        uint32_t n;
        int64_t v;
        int on;
        mp_reader_init(&m, r->val, r->len);
        if (mp_read_array(&m, &n) == 0 && n >= 2 && mp_read_int(&m, 0, 255, &v) == 0 && mp_read_bool(&m, &on) == 0)
            return on;
    }
    return cr->auto_ack;
}

static int64_t unix_of_net(nas *e, uint32_t t)
{
    int32_t d = (int32_t)(t - nas_net_ms(e));
    return nas_unix_s(e) + (int64_t)d / 1000;
}

static void put_list(nas *e, buf *b, const nas_slist *l)
{
    const nas_artcc *a = art(e);
    const char *fac = a->fac[l->fac].id;
    nas_stars_coord_recv *rv = calloc(l->nrecv ? l->nrecv : 1u, sizeof *rv);
    nas_stars_coord_item *it;
    entry *v;
    size_t n = entries(e, fac, l->id, &v), i, nr = 0;
    char (*ids)[NAS_FREC_KEY_MAX + 1] = calloc(n ? n : 1u, sizeof *ids);
    it = calloc(n ? n : 1u, sizeof *it);
    if (rv == NULL || it == NULL || ids == NULL) {
        free(rv);
        free(it);
        free(ids);
        free(v);
        mp_array(b, 3);
        mp_str(b, l->id);
        mp_array(b, 0);
        mp_array(b, 0);
        return;
    }
    for (i = 0; i < l->nrecv; i++) {
        const nas_coord_recv *cr = &a->crecv[l->recv0 + i];
        int ti = nas_artcc_tcp_index(a, cr->tcp);
        if (ti < 0)
            continue;
        ns_tcp_rec(a, ti, &rv[nr].tcp);
        rv[nr].auto_ack = auto_ack(e, fac, l, cr);
        nr++;
    }
    for (i = 0; i < n; i++) {
        uint32_t exp;
        int ti = nas_artcc_tcp_index(a, v[i].c.origin);
        copy_str(ids[i], sizeof ids[i], v[i].r->key);
        it[i].id = ids[i];
        it[i].aircraft_id = v[i].aid;
        it[i].status = status_of(e, &v[i], &exp);
        it[i].message = v[i].c.text;
        it[i].expire_s = exp ? unix_of_net(e, exp) : 0;
        if (ti >= 0)
            ns_tcp_rec(a, ti, &it[i].origin);
        else
            it[i].origin.sector = it[i].origin.id = "";
        it[i].exit_fix = v[i].c.exit_fix;
        it[i].auto_release = v[i].c.auto_ack;
    }
    nas_put_stars_coord_list(b, l->id, rv, nr, it, n, NAS_ENC_HUB);
    free(rv);
    free(it);
    free(ids);
    free(v);
}

static void send_lists(nas *e, nas_conn *c, const nas_topic *t)
{
    const nas_artcc *a = art(e);
    int sf = a ? ns_stars_fac_of(a, t->facility) : -1;
    size_t i, n = 0;
    buf *b;
    if (sf < 0)
        return;
    for (i = 0; i < a->nslist; i++)
        n += a->slist[i].fac == sf && a->slist[i].channel;
    b = nas_call(c, "ReceiveStarsCoordinationLists", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < a->nslist; i++)
        if (a->slist[i].fac == sf && a->slist[i].channel)
            put_list(e, b, &a->slist[i]);
    nas_call_send(c);
}

/* Everything a subscription shows, as a signature: the lists change when
 * their records or their timed states do. */
static uint32_t coord_sig(nas *e)
{
    const nas_artcc *a = art(e);
    uint32_t h = 2166136261u;
    size_t i, j;
    if (a == NULL)
        return h;
    for (i = 0; i < a->nslist; i++) {
        const nas_slist *l = &a->slist[i];
        entry *v;
        size_t n;
        if (!l->channel)
            continue;
        n = entries(e, a->fac[l->fac].id, l->id, &v);
        for (j = 0; j < n; j++) {
            uint32_t exp;
            const char *k = v[j].r->key;
            h = (h ^ (uint32_t)status_of(e, &v[j], &exp)) * 16777619u;
            h = (h ^ v[j].r->rev) * 16777619u;
            while (*k)
                h = (h ^ (unsigned char)*k++) * 16777619u;
        }
        free(v);
        for (j = 0; j < l->nrecv; j++)
            h = (h ^ (uint32_t)auto_ack(e, a->fac[l->fac].id, l, &a->crecv[l->recv0 + j])) * 16777619u;
    }
    return h;
}

static void coord_check(nas *e, int force)
{
    nas_conn *c = e->owner;
    uint32_t h;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || !has_sub(c, "StarsCoordination"))
        return;
    h = coord_sig(e);
    if (!force && e->stars.coord_sent && h == e->stars.coord_sig)
        return;
    e->stars.coord_sig = h;
    e->stars.coord_sent = 1;
    for (i = 0; i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, "StarsCoordination") == 0)
            send_lists(e, c, &c->subs[i]);
}

void nas_stars_push_coordination(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    send_lists(e, c, t);
    e->stars.coord_sig = coord_sig(e);
    e->stars.coord_sent = 1;
}

void nas_stars_push_configuration(nas *e, nas_conn *c, const nas_topic *t)
{
    const nas_artcc *a = art(e);
    int sf = a ? ns_stars_fac_of(a, t->facility) : -1;
    size_t i, n = 0;
    buf *b;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    if (sf >= 0 && ns_config_plan(e, sf, "")[0])
        n = a->fac[sf].nts;
    b = nas_call(c, "ReceiveStarsConfigurationItems", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++) {
        const char *ts = a->ids[a->fac[sf].ts0 + i];
        nas_put_stars_config_item(b, ns_config_plan(e, sf, ts), ts);
    }
    nas_call_send(c);
}

/* The leader removes entries of flights radar has acquired. */
static void coord_cleanup(nas *e)
{
    const nas_artcc *a = art(e);
    size_t i;
    if (a == NULL)
        return;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        const char *slash;
        const nas_slist *l;
        v2c_aircraft *ac;
        char list[8], fac[NAS_FREC_FAC_MAX + 1], key[NAS_FREC_KEY_MAX + 1];
        int sf;
        if (r->kind != NAS_FK_STARS_COORD || (slash = strchr(r->key, '/')) == NULL || slash[1] == '#' ||
            (size_t)(slash - r->key) >= sizeof list)
            continue;
        copy_slice(list, sizeof list, slice_make(r->key, (size_t)(slash - r->key)));
        sf = nas_artcc_facility(a, r->fac);
        l = sf >= 0 ? nas_artcc_list(a, sf, list) : NULL;
        if (l != NULL && l->persistent)
            continue;
        ac = nas_find_name(e, slash + 1);
        if (l != NULL && !(is_pilot(ac) && acx(ac)->have_track && acx(ac)->trk.owner != 0 && departed(e, slash + 1)))
            continue;
        if (nas_leader_of(e, r->fac) != me(e))
            continue;
        copy_str(fac, sizeof fac, r->fac);
        copy_str(key, sizeof key, r->key);
        nas_frec_del(e, fac, NAS_FK_STARS_COORD, key);
        return;
    }
}

uint64_t ns_coord_poll(nas *e, uint64_t now)
{
    if (e->stars.next_coord != 0 && now < e->stars.next_coord)
        return e->stars.next_coord;
    e->stars.next_coord = now + COORD_POLL_US;
    if (e->state != NAS_S_ONLINE)
        return e->stars.next_coord;
    coord_cleanup(e);
    coord_check(e, 0);
    return e->stars.next_coord;
}

void ns_coord_frec(nas *e, const nas_frec *r, int del)
{
    (void)del;
    if (r->kind == NAS_FK_STARS_COORD)
        coord_check(e, 1);
}

/* ---- commands ----------------------------------------------------------------------------- */

/* The TCPs this display works: its own and those consolidated to it. */
typedef struct {
    const nas_artcc *a;
    int sf;
    unsigned char *ours;
} our_tcps;

static int ours_build(nas *e, nas_secondary *sec, our_tcps *o)
{
    const nas_artcc *a = art(e);
    const nas_pos *p = sec != NULL ? sec->pos : e->pos;
    int ti = ns_tcp_of_pos(a, p);
    ns_consol k;
    size_t i;
    memset(o, 0, sizeof *o);
    o->a = a;
    o->sf = a != NULL && p != NULL ? nas_artcc_stars_facility(a, p->fac) : -1;
    if (o->sf < 0)
        return -1;
    o->ours = calloc(a->ntcp ? a->ntcp : 1u, 1);
    if (o->ours == NULL)
        return -1;
    if (ns_consol_build(e, o->sf, &k) == 0)
        for (i = 0; i < a->ntcp; i++)
            if (a->tcp[i].fac == o->sf && ns_consol_session(&k, (int)i) == me(e))
                o->ours[i] = 1;
    ns_consol_free(&k);
    if (ti >= 0)
        o->ours[ti] = 1;
    return 0;
}

static int is_ours(const our_tcps *o, const char *tcp_id)
{
    int ti = nas_artcc_tcp_index(o->a, tcp_id);
    return ti >= 0 && o->ours[ti];
}

static int sender_of(const our_tcps *o, const nas_slist *l, char origin[NAS_ID_MAX + 1])
{
    size_t i;
    for (i = 0; i < l->nsend; i++)
        if (is_ours(o, o->a->ids[l->send0 + i])) {
            if (origin)
                copy_str(origin, NAS_ID_MAX + 1, o->a->ids[l->send0 + i]);
            return 1;
        }
    return 0;
}

static int receiver_of(const our_tcps *o, const nas_slist *l)
{
    size_t i;
    for (i = 0; i < l->nrecv; i++)
        if (is_ours(o, o->a->crecv[l->recv0 + i].tcp))
            return 1;
    return 0;
}

static int put_entry(nas *e, const char *fac, const char *list, const char *aid, const nas_coordrec *c)
{
    char key[NAS_FREC_KEY_MAX + 1];
    buf b;
    int rc;
    nas_cat(key, sizeof key, list, "/", aid, (const char *)NULL);
    buf_init(&b, 256);
    nas_put_coordrec(&b, c);
    rc = nas_rec_put(e, fac, NAS_FK_STARS_COORD, key, 0, &b);
    buf_free(&b);
    return rc;
}

/* The order value for line `line` (1-based; 0 the end) of a list, with
 * `skip` (an entry being moved) left out. */
static int64_t seq_at(nas *e, const char *fac, const nas_slist *l, int line, const char *skip)
{
    entry *v;
    size_t n = entries(e, fac, l->id, &v), i, k = 0;
    int64_t prev = 0, out;
    entry *w = calloc(n ? n : 1u, sizeof *w);
    if (w == NULL) {
        free(v);
        return 0;
    }
    for (i = 0; i < n; i++)
        if (skip == NULL || strcmp(v[i].aid, skip) != 0)
            w[k++] = v[i];
    if (line <= 0 || (size_t)line > k) {
        out = (k ? w[k - 1].c.seq : 0) + 1024;
    } else {
        int64_t next = w[line - 1].c.seq;
        prev = line >= 2 ? w[line - 2].c.seq : next - 2048;
        if (next - prev >= 2) {
            out = prev + (next - prev) / 2;
        } else {
            /* no room: number the list again */
            for (i = 0; i < k; i++) {
                nas_coordrec c = w[i].c;
                c.seq = (int64_t)(i + 1u) * 1024 + ((size_t)line - 1u <= i ? 1024 : 0);
                (void)put_entry(e, fac, l->id, w[i].aid, &c);
            }
            out = (int64_t)line * 1024;
        }
    }
    free(w);
    free(v);
    return out;
}

typedef struct {
    uint16_t code;
    v2c_aircraft *found;
} code_ctx;

static void code_one(void *ctx, v2c_aircraft *a)
{
    code_ctx *k = ctx;
    if (k->found == NULL && is_pilot(a) && acx(a)->have_track && acx(a)->trk.beacon == k->code)
        k->found = a;
}

/* The aircraft a FLID names: an aircraft id, or its assigned code (line
 * numbers are the STARS automation's). */
int ns_flid_aid(nas *e, const char *flid, char aid[16])
{
    size_t i, n = strlen(flid);
    if (n == 4 && flid[0] >= '0' && flid[0] <= '7') {
        code_ctx k;
        k.code = 0;
        k.found = NULL;
        for (i = 0; i < 4; i++) {
            if (flid[i] < '0' || flid[i] > '7')
                return 0;
            k.code = (uint16_t)((unsigned)k.code << 3 | (unsigned)(flid[i] - '0'));
        }
        if (e->c != NULL)
            v2c_each(e->c, code_one, &k);
        if (k.found == NULL)
            return 0;
        copy_str(aid, 16, acx(k.found)->name);
        return 1;
    }
    if (n >= 1 && n <= 2 && flid[0] >= '0' && flid[0] <= '9' && (n == 1 || (flid[1] >= '0' && flid[1] <= '9')))
        return ns_line_aid(e, n == 1 ? flid[0] - '0' : (flid[0] - '0') * 10 + (flid[1] - '0'), aid);
    copy_str(aid, 16, flid);
    return 1;
}

/* The plan of an aircraft id (decoded into m): 1, or 0 none. */
static int plan_of(nas *e, const char *aid, v2_msg *m)
{
    v2c_aircraft *a = nas_find_name(e, aid);
    const nas_plan *p;
    if (is_pilot(a) && acx(a)->fp != NULL)
        return v2_msg_decode(slice_make((const char *)acx(a)->fp, acx(a)->fp_len), m) == V2_MSG_OK;
    p = nas_plan_by_label(e, aid);
    return p != NULL && v2_msg_decode(slice_make((const char *)p->msg, p->len), m) == V2_MSG_OK;
}

/* May the flight go on this list (the channel's airport and flight type)? */
static int eligible(nas *e, const nas_slist *l, const v2_msg *m)
{
    char dep[9], dest[9];
    int ft;
    copy_slice(dep, sizeof dep, m->u.fp.plan.dep);
    copy_slice(dest, sizeof dest, m->u.fp.plan.dest);
    if (l->airport[0] && !nas_same_airport(e, l->airport, dep) && !nas_same_airport(e, l->airport, dest))
        return 0;
    ft = ns_flight_type(e, l->fac, dep, dest);
    return l->ftype == NAS_FT_ANY || l->ftype == ft;
}

static void send_entry(nas *e, const nas_slist *l, const char *fac, nas_coordrec *c)
{
    size_t i;
    c->status = NAS_CO_UNACK;
    c->auto_ack = 0;
    c->ack_ms = 0;
    if (c->text[0] == '\0')
        for (i = 0; i < l->nrecv; i++)
            if (auto_ack(e, fac, l, &art(e)->crecv[l->recv0 + i])) {
                c->status = NAS_CO_ACK;
                c->auto_ack = 1;
                c->ack_ms = nas_net_ms(e) ? nas_net_ms(e) : 1u;
                break;
            }
}

const char *ns_coord_command(nas *e, nas_secondary *sec, const nas_sx *x, const char **log)
{
    const nas_artcc *a = art(e);
    our_tcps o;
    const nas_slist *l = NULL;
    const char *fac, *err = NULL;
    char aid[16], origin[NAS_ID_MAX + 1] = "";
    size_t i;
    if (a == NULL || ours_build(e, sec, &o) != 0) {
        *log = "This position has no STARS facility.";
        return NAS_E_ILL_FNCT;
    }
    fac = a->fac[o.sf].id;
    if (x->list[0]) {
        l = nas_artcc_list(a, o.sf, x->list);
        if (l == NULL || !l->channel || (!sender_of(&o, l, NULL) && !receiver_of(&o, l))) {
            free(o.ours);
            *log = "No such coordination list here.";
            return NAS_E_FORMAT;
        }
    } else if (x->act != NAS_SX_COORD_AUTO) {
        /* the position's only list */
        size_t n = 0;
        for (i = 0; i < a->nslist; i++)
            if (a->slist[i].fac == o.sf && a->slist[i].channel &&
                (sender_of(&o, &a->slist[i], NULL) || receiver_of(&o, &a->slist[i]))) {
                l = &a->slist[i];
                n++;
            }
        if (n != 1 && x->flid[0]) {
            free(o.ours);
            *log = n ? "Name the list: this position has several." : "This position has no coordination list.";
            return n ? NAS_E_FORMAT : NAS_E_ILL_FNCT;
        }
        if (n != 1)
            l = NULL;
    }
    if (x->act == NAS_SX_COORD_AUTO) {
        /* our receiving TCPs acknowledge on their own, or no more */
        int any = 0;
        if (l == NULL || !receiver_of(&o, l)) {
            free(o.ours);
            *log = "This position receives no such list.";
            return l == NULL ? NAS_E_FORMAT : NAS_E_ILL_FNCT;
        }
        for (i = 0; i < l->nrecv; i++) {
            const nas_coord_recv *cr = &a->crecv[l->recv0 + i];
            char key[NAS_FREC_KEY_MAX + 1];
            buf b;
            if (!is_ours(&o, cr->tcp))
                continue;
            nas_cat(key, sizeof key, l->id, "/#", cr->tcp, (const char *)NULL);
            buf_init(&b, 16);
            mp_array(&b, 2);
            mp_int(&b, 1);
            mp_bool(&b, x->all);
            if (nas_rec_put(e, fac, NAS_FK_STARS_COORD, key, 0, &b) != 0)
                err = NAS_E_ILL_FNCT;
            buf_free(&b);
            any = 1;
        }
        free(o.ours);
        (void)any;
        return err;
    }
    if (x->flid[0] == '\0') {
        /* acknowledge the only pending entry of the lists we receive */
        entry hit;
        const nas_slist *hl = NULL;
        int found = 0;
        for (i = 0; i < a->nslist && found < 2; i++) {
            const nas_slist *li = &a->slist[i];
            entry *v;
            size_t n, j;
            if (li->fac != o.sf || !li->channel || !receiver_of(&o, li) || (l != NULL && li != l))
                continue;
            n = entries(e, fac, li->id, &v);
            for (j = 0; j < n; j++) {
                uint32_t exp;
                int st = status_of(e, &v[j], &exp);
                if (st == NAS_CO_UNACK || st == NAS_CO_VOID) {
                    hit = v[j];
                    hl = li;
                    found++;
                }
            }
            free(v);
        }
        free(o.ours);
        if (found != 1) {
            *log = found ? "More than one entry waits: name it." : "No entry waits for an acknowledgement.";
            return found ? NAS_E_FORMAT : NAS_E_NO_FLIGHT;
        }
        hit.c.status = NAS_CO_ACK;
        hit.c.ack_ms = nas_net_ms(e) ? nas_net_ms(e) : 1u;
        hit.c.auto_ack = 0;
        return put_entry(e, fac, hl->id, hit.aid, &hit.c) == 0 ? NULL : NAS_E_ILL_FNCT;
    }
    if (l == NULL || !ns_flid_aid(e, x->flid, aid)) {
        free(o.ours);
        *log = "No such flight.";
        return NAS_E_NO_FLIGHT;
    }
    {
        char key[NAS_FREC_KEY_MAX + 1];
        const nas_frec *r;
        entry cur;
        int have, st = NAS_CO_UNSENT;
        int sender = sender_of(&o, l, origin), receiver = receiver_of(&o, l);
        uint32_t exp;
        nas_cat(key, sizeof key, l->id, "/", aid, (const char *)NULL);
        r = nas_frec_get(e, fac, NAS_FK_STARS_COORD, key);
        have = r != NULL && entry_of(r, fac, l->id, &cur);
        if (have)
            st = status_of(e, &cur, &exp);
        free(o.ours);
        if (!sender) {
            /* a receiver acknowledges */
            if (!receiver || !have || st == NAS_CO_UNSENT || st == NAS_CO_RECALLED) {
                *log = "No such entry to acknowledge.";
                return NAS_E_NO_FLIGHT;
            }
            if (x->hold || x->reorder || x->has_text) {
                *log = "A receiver only acknowledges.";
                return NAS_E_FORMAT;
            }
            if (st == NAS_CO_ACK) {
                *log = "Already acknowledged.";
                return NAS_E_ILL_FNCT;
            }
            cur.c.status = NAS_CO_ACK;
            cur.c.ack_ms = nas_net_ms(e) ? nas_net_ms(e) : 1u;
            cur.c.auto_ack = 0;
            return put_entry(e, fac, l->id, aid, &cur.c) == 0 ? NULL : NAS_E_ILL_FNCT;
        }
        if (!have) {
            nas_coordrec c;
            v2_msg m;
            char route[1024];
            if (x->reorder || (x->has_text && !x->hold)) {
                *log = "No such entry.";
                return NAS_E_NO_FLIGHT;
            }
            if (!plan_of(e, aid, &m)) {
                *log = "No flight plan.";
                return NAS_E_NO_FLIGHT;
            }
            if (!eligible(e, l, &m)) {
                *log = "The flight does not belong on this list.";
                return NAS_E_ILL_FNCT;
            }
            memset(&c, 0, sizeof c);
            copy_str(c.origin, sizeof c.origin, origin);
            copy_str(c.text, sizeof c.text, x->val);
            copy_slice(route, sizeof route, m.u.fp.plan.route);
            ns_coord_fix(e, o.sf, route, 1, c.exit_fix);
            c.seq = seq_at(e, fac, l, x->hold ? x->line : 0, NULL);
            c.status = NAS_CO_UNSENT;
            if (!x->hold)
                send_entry(e, l, fac, &c);
            return put_entry(e, fac, l->id, aid, &c) == 0 ? NULL : NAS_E_ILL_FNCT;
        }
        if (x->reorder) {
            cur.c.seq = seq_at(e, fac, l, x->line, aid);
            return put_entry(e, fac, l->id, aid, &cur.c) == 0 ? NULL : NAS_E_ILL_FNCT;
        }
        if (x->has_text && !x->hold) {
            if (st != NAS_CO_UNSENT) {
                *log = "The entry was sent: recall it first.";
                return NAS_E_ILL_FNCT;
            }
            copy_str(cur.c.text, sizeof cur.c.text, x->val);
            return put_entry(e, fac, l->id, aid, &cur.c) == 0 ? NULL : NAS_E_ILL_FNCT;
        }
        if (x->hold) {
            if (st == NAS_CO_UNSENT) {
                if (x->has_text)
                    copy_str(cur.c.text, sizeof cur.c.text, x->val);
                if (x->line > 0)
                    cur.c.seq = seq_at(e, fac, l, x->line, aid);
                send_entry(e, l, fac, &cur.c);
            } else if (st == NAS_CO_RECALLED) {
                *log = "The entry is being recalled.";
                return NAS_E_ILL_FNCT;
            } else {
                cur.c.status = NAS_CO_RECALLED;
                cur.c.recall_ms = nas_net_ms(e);
                cur.c.ack_ms = 0;
                cur.c.auto_ack = 0;
            }
            return put_entry(e, fac, l->id, aid, &cur.c) == 0 ? NULL : NAS_E_ILL_FNCT;
        }
        /* the same entry again: delete it */
        nas_frec_del(e, fac, NAS_FK_STARS_COORD, key);
        return NULL;
    }
}
