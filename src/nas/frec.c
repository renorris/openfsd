/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Shared facility records: the state the tower displays, flight strips and
 * clearances share with every controller of a facility (v2 FACILITY_DATA).
 *
 * The engine keeps a copy of each record of the facilities it subscribes to
 * (the ARTCC, the position's facility, and every facility a tower or strip
 * topic of the client names). A write is applied here at once and sent to
 * the server, which numbers it among everyone's and sends it back to each
 * subscriber, the writer included: applying whatever the server sends, in
 * its order, leaves every engine with the same records. Without a server
 * that keeps records the copy here is all there is.
 *
 * A write the server refuses (too many too fast) leaves the copy here
 * ahead of the server's: the engine then subscribes again from nothing, so
 * the server sends every record it has, and drops the records it did not
 * send once the resync has had time to arrive.
 *
 * The modules hear of every change (tower.c, strips.c, tdls.c).
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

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

static long find_i(const nas *e, const char *fac, uint8_t kind, const char *key)
{
    size_t i;
    for (i = 0; i < e->fr.n; i++) {
        const nas_frec *r = &e->fr.r[i];
        if (r->kind == kind && strcmp(r->key, key) == 0 && strcmp(r->fac, fac) == 0)
            return (long)i;
    }
    return -1;
}

const nas_frec *nas_frec_get(nas *e, const char *fac, uint8_t kind, const char *key)
{
    long i = find_i(e, fac, kind, key);
    return i >= 0 ? &e->fr.r[i] : NULL;
}

size_t nas_frec_count(const nas *e) { return e->fr.n; }
const nas_frec *nas_frec_at(const nas *e, size_t i) { return i < e->fr.n ? &e->fr.r[i] : NULL; }

static void tell(nas *e, const nas_frec *r, int del)
{
    nas_tower_frec(e, r, del);
    nas_strips_frec(e, r, del);
    nas_tdls_frec(e, r, del);
    nas_pos_frec(e, r, del);
    nas_shared_frec(e, r, del);
    nas_stars_frec(e, r, del);
    nas_eram_frec(e, r, del);
}

static nas_frec *add(nas *e, const char *fac, uint8_t kind, const char *key)
{
    nas_frec *r;
    if (e->fr.n >= NAS_FREC_MAX)
        return NULL;
    if (e->fr.n == e->fr.cap) {
        size_t nc = e->fr.cap ? e->fr.cap * 2u : 32u;
        nas_frec *p = realloc(e->fr.r, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        e->fr.r = p;
        e->fr.cap = nc;
    }
    r = &e->fr.r[e->fr.n++];
    memset(r, 0, sizeof *r);
    copy_str(r->fac, sizeof r->fac, fac);
    r->kind = kind;
    copy_str(r->key, sizeof r->key, key);
    return r;
}

/* Remove record i and tell the modules (they see it once more). */
static void drop(nas *e, size_t i, uint64_t writer)
{
    nas_frec gone = e->fr.r[i];
    gone.writer = writer;
    e->fr.r[i] = e->fr.r[--e->fr.n];
    tell(e, &gone, 1);
    free(gone.val);
}

/* Set a record's value; tell the modules when something changed. */
static int apply(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, uint64_t writer,
                 uint32_t rev, const void *val, size_t n)
{
    long i = find_i(e, fac, kind, key);
    nas_frec *r;
    uint8_t *v;
    if (i >= 0) {
        r = &e->fr.r[i];
        r->rev = rev;
        r->stale = 0;
        if (r->len == n && r->subject == subject && (n == 0 || memcmp(r->val, val, n) == 0))
            return 0; /* our own write coming back, or nothing new */
    } else if ((r = add(e, fac, kind, key)) == NULL) {
        return -1;
    }
    v = malloc(n ? n : 1u);
    if (v == NULL) {
        if (r->val == NULL)
            e->fr.n--;
        return -1;
    }
    if (n)
        memcpy(v, val, n);
    free(r->val);
    r->val = v;
    r->len = n;
    r->subject = subject;
    r->writer = writer;
    r->rev = rev;
    r->stale = 0;
    {
        nas_frec copy = *r; /* the modules may write records (the array may move) */
        tell(e, &copy, 0);
    }
    return 0;
}

static int server_keeps(nas *e)
{
    return e->c != NULL && e->state == NAS_S_ONLINE && (v2c_server_caps(e->c) & V2_CAP_FACILITY_DATA) != 0;
}

static void send_rec(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, const void *val,
                     size_t n, int del)
{
    v2_msg m;
    if (!server_keeps(e))
        return;
    v2_msg_init(&m, V2_MSG_FACILITY_DATA);
    m.u.facdata.facility = slice_cstr(fac);
    m.u.facdata.kind = kind;
    m.u.facdata.key = slice_cstr(key);
    m.u.facdata.subject = subject;
    m.u.facdata.flags = del ? V2_FACDATA_DELETE : 0;
    m.u.facdata.value = slice_make(del ? "" : (const char *)val, del ? 0 : n);
    if (v2c_send(e->c, &m) != 0)
        log_warn("nas: a shared record (%s kind %u) was not sent", fac, (unsigned)kind);
}

int nas_frec_put(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, const void *val, size_t n)
{
    const nas_frec *r;
    if (fac == NULL || fac[0] == '\0' || strlen(fac) > NAS_FREC_FAC_MAX || strlen(key) > NAS_FREC_KEY_MAX ||
        n > V2_FACDATA_VALUE_MAX || kind == 0)
        return -1;
    r = nas_frec_get(e, fac, kind, key);
    if (apply(e, fac, kind, key, subject, e->self, r ? r->rev : 0u, val, n) != 0)
        return -1;
    send_rec(e, fac, kind, key, subject, val, n, 0);
    return 0;
}

void nas_frec_del(nas *e, const char *fac, uint8_t kind, const char *key)
{
    long i = find_i(e, fac, kind, key);
    uint64_t subject = 0;
    if (i >= 0) {
        subject = e->fr.r[i].subject;
        drop(e, (size_t)i, e->self);
    }
    send_rec(e, fac, kind, key, subject, NULL, 0, 1);
}

static int subscribed(const nas *e, const char *fac)
{
    uint8_t i;
    for (i = 0; i < e->fr.nsub; i++)
        if (strcmp(e->fr.sub[i], fac) == 0)
            return 1;
    return 0;
}

void nas_frec_on_msg(nas *e, const v2_facility_data *d)
{
    char fac[NAS_FREC_FAC_MAX + 1], key[NAS_FREC_KEY_MAX + 1];
    long i;
    copy_slice(fac, sizeof fac, d->facility);
    copy_slice(key, sizeof key, d->key);
    if (!subscribed(e, fac))
        return; /* a facility we just let go */
    i = find_i(e, fac, d->kind, key);
    if (d->flags & V2_FACDATA_DELETE) {
        if (i >= 0)
            drop(e, (size_t)i, d->writer);
        return;
    }
    (void)apply(e, fac, d->kind, key, d->subject, d->writer, d->revision, d->value.p, d->value.n);
}

/* ---- subscriptions ---------------------------------------------------------------------- */

typedef struct {
    char f[V2_MAX_FACILITIES][NAS_FREC_FAC_MAX + 1];
    uint8_t n;
} fset;

static void fset_add(fset *s, const char *id)
{
    uint8_t i;
    if (id == NULL || id[0] == '\0' || strlen(id) > NAS_FREC_FAC_MAX || s->n >= V2_MAX_FACILITIES)
        return;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->f[i], id) == 0)
            return;
    copy_str(s->f[s->n], sizeof s->f[s->n], id);
    s->n++;
}

static int shared_category(const char *cat)
{
    return strncmp(cat, "Asdex", 5) == 0 || strncmp(cat, "SaabSaid", 8) == 0 || strcmp(cat, "FlightStrips") == 0;
}

static int stars_category(const char *cat) { return strncmp(cat, "Stars", 5) == 0; }

/* The STARS facility a facility's STARS adaptation is (itself, or the
 * terminal facility above it). */
static void add_stars(fset *s, const nas_artcc *a, int fi)
{
    int sf = fi >= 0 ? nas_artcc_stars_facility(a, fi) : -1;
    if (sf >= 0)
        fset_add(s, a->fac[sf].id);
}

/* The ARTCC a facility id belongs to among those this engine has the data
 * of; an id none knows is taken as an ARTCC of its own. */
static const char *artcc_of(nas *e, const char *id)
{
    size_t k;
    for (k = 0; k < e->nartcc; k++)
        if (nas_artcc_facility(&e->artcc[k], id) >= 0)
            return e->artcc[k].id;
    return id;
}

/* The ARTCC, the position's facility, the facilities of the client's
 * tower and strip topics (and the bays a strip facility shows of others),
 * and the neighbouring facilities that are not the ARTCC's own (other
 * ARTCCs: their controllers' positions). */
static void wanted(nas *e, fset *s)
{
    const nas_artcc *a = e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL;
    nas_conn *c = e->owner;
    size_t i, j;
    memset(s, 0, sizeof *s);
    if (a == NULL)
        return;
    fset_add(s, a->id);
    if (e->fac_i >= 0 && (size_t)e->fac_i < a->nfac)
        fset_add(s, a->fac[e->fac_i].id);
    for (j = 0; j < a->nxbay; j++)
        if (a->xbay[j].fac == e->fac_i)
            fset_add(s, a->xbay[j].facility);
    /* the STARS facilities of the positions worked (their TCPs' state) */
    if (e->pos != NULL && e->pos->has_stars)
        add_stars(s, a, e->pos->fac);
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && e->sec[i].pos->has_stars)
            add_stars(s, a, e->sec[i].pos->fac);
    /* the surface facilities of secondary positions (their safety logic) */
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && e->sec[i].pos->fac >= 0 && (size_t)e->sec[i].pos->fac < a->nfac &&
            (a->fac[e->sec[i].pos->fac].has_asdex || a->fac[e->sec[i].pos->fac].has_said))
            fset_add(s, a->fac[e->sec[i].pos->fac].id);
    for (i = 0; c != NULL && i < c->nsubs; i++) {
        if (stars_category(c->subs[i].category))
            add_stars(s, a, nas_artcc_facility(a, c->subs[i].facility));
        if (!shared_category(c->subs[i].category) || nas_artcc_facility(a, c->subs[i].facility) < 0)
            continue;
        fset_add(s, c->subs[i].facility);
        if (strcmp(c->subs[i].category, "FlightStrips") == 0) {
            int fi = nas_artcc_facility(a, c->subs[i].facility);
            for (j = 0; j < a->nxbay; j++)
                if (a->xbay[j].fac == fi)
                    fset_add(s, a->xbay[j].facility);
        }
    }
    /* last (a facility the displays need comes first): the ARTCCs of the
     * neighbours of the ARTCC and of the session's facilities, whose
     * controllers' records are kept there */
    for (i = 0; i < a->nfac; i++) {
        int mine = i == 0 || i == (size_t)e->fac_i;
        for (j = 0; !mine && j < NAS_SEC_MAX; j++)
            mine = e->sec[j].pos != NULL && e->sec[j].pos->fac == (int)i;
        for (j = 0; mine && j < a->fac[i].nnbr; j++)
            fset_add(s, artcc_of(e, a->ids[a->fac[i].nbr0 + j]));
    }
}

void nas_frec_sync(nas *e, int force)
{
    fset s;
    uint8_t i;
    size_t j;
    int same;
    v2_msg m;
    wanted(e, &s);
    same = s.n == e->fr.nsub;
    for (i = 0; same && i < s.n; i++)
        same = subscribed(e, s.f[i]);
    if (same && !force && e->fr.sub_sent)
        return;
    /* records of facilities let go are dropped quietly: no topic shows them */
    memcpy(e->fr.sub, s.f, sizeof s.f);
    e->fr.nsub = s.n;
    for (j = 0; j < e->fr.n;) {
        if (!subscribed(e, e->fr.r[j].fac)) {
            free(e->fr.r[j].val);
            e->fr.r[j] = e->fr.r[--e->fr.n];
        } else {
            j++;
        }
    }
    e->fr.sub_sent = 0;
    if (!server_keeps(e))
        return;
    v2_msg_init(&m, V2_MSG_FACILITY_SUBSCRIBE);
    m.u.facsub.n = s.n;
    for (i = 0; i < s.n; i++)
        m.u.facsub.facility[i] = slice_cstr(e->fr.sub[i]);
    if (v2c_send(e->c, &m) == 0)
        e->fr.sub_sent = 1;
}

#define RESYNC_US 3000000u  /* time for the server's records to arrive */
#define QUIET_US 500000u    /* refusals come in runs: start after the last */

void nas_frec_refused(nas *e)
{
    if (!server_keeps(e))
        return;
    e->fr.refused_at = nas_now(e);
    e->fr.resync_pending = 1;
}

static void resync_start(nas *e, uint64_t now)
{
    v2_msg m;
    size_t i;
    e->fr.resync_pending = 0;
    if (!server_keeps(e))
        return;
    log_info("nas: %s: shared records were refused; fetching them again", e->callsign);
    for (i = 0; i < e->fr.n; i++)
        e->fr.r[i].stale = 1;
    v2_msg_init(&m, V2_MSG_FACILITY_SUBSCRIBE);
    m.u.facsub.n = 0;
    if (v2c_send(e->c, &m) != 0)
        return;
    nas_frec_sync(e, 1);
    e->fr.resync_until = now + RESYNC_US;
}

uint64_t nas_frec_poll(nas *e, uint64_t now)
{
    size_t i;
    if (e->fr.resync_until != 0) {
        if (now < e->fr.resync_until)
            return e->fr.resync_until;
        e->fr.resync_until = 0;
        for (i = 0; i < e->fr.n;) {
            if (e->fr.r[i].stale)
                drop(e, i, 0); /* the last record moves here: look at i again */
            else
                i++;
        }
    }
    if (!e->fr.resync_pending)
        return UINT64_MAX;
    if (now < e->fr.refused_at + QUIET_US)
        return e->fr.refused_at + QUIET_US;
    resync_start(e, now); /* refused during the last one too: again */
    return e->fr.resync_until ? e->fr.resync_until : UINT64_MAX;
}

void nas_frec_reset(nas *e)
{
    size_t i;
    for (i = 0; i < e->fr.n; i++)
        free(e->fr.r[i].val);
    free(e->fr.r);
    memset(&e->fr, 0, sizeof e->fr);
}
