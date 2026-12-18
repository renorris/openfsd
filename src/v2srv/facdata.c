/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: shared facility records (docs/protocol-v2.md#shared-facility-data).
 *
 * Controllers of one facility share state the server does not model: a
 * surface display's track annotations, temporary map data, strip bays,
 * clearances. Clients write it as FACILITY_DATA records (facility, kind,
 * key, opaque value); the server numbers each change, keeps the newest
 * copy (the last writer wins) and sends it to every session subscribed to
 * the facility (FACILITY_SUBSCRIBE), the writer included, so every client
 * ends up with the server's order. A record about a session (subject) ends
 * when that session leaves for good.
 *
 * Between servers (src/ctl), every change goes to every other edge; each
 * edge keeps a copy and takes one with a higher revision (ties: the higher
 * writer). The edge that made the latest change sends it again every
 * minute, so an edge that starts later catches up. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "atc/kinds.h"
#include "v2srv/internal.h"

#define REFRESH_MS 60000

struct v2s_frec {
    char facility[V2S_FACID_MAX + 1];
    uint8_t kind;
    char key[65];
    uint32_t revision;
    uint64_t writer, subject;
    uint8_t *value;
    size_t len;
    int local;                 /* the latest change was made here */
    long long refresh_ms;
};

/* Records per facility (the per-facility limit). */
struct v2s_faccount {
    char facility[V2S_FACID_MAX + 1];
    size_t n;
};

static void copy_slice(char *dst, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

static size_t max_records(const v2srv *v) { return v->cfg.facility_records ? v->cfg.facility_records : V2S_FACDATA_RECORDS; }

static size_t max_per_fac(const v2srv *v)
{
    return v->cfg.facility_records_per_facility ? v->cfg.facility_records_per_facility : V2S_FACDATA_PER_FAC;
}

/* ---- the index: open addressing by (facility, kind, key), linear probing,
 * entry + 1 (0 empty), at least twice as many slots as records ---- */

static uint32_t hash_of(slice facility, uint8_t kind, slice key)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < facility.n; i++)
        h = (h ^ (unsigned char)facility.p[i]) * 16777619u;
    h = (h ^ 0x100u ^ kind) * 16777619u;
    for (i = 0; i < key.n; i++)
        h = (h ^ (unsigned char)key.p[i]) * 16777619u;
    return h;
}

static uint32_t hash_rec(const v2s_frec *r) { return hash_of(slice_cstr(r->facility), r->kind, slice_cstr(r->key)); }

static int ix_build(v2srv *v, size_t cap)
{
    uint32_t *ix = calloc(cap, sizeof *ix);
    size_t i;
    if (ix == NULL)
        return -1;
    free(v->frec_ix);
    v->frec_ix = ix;
    v->frec_ixcap = cap;
    for (i = 0; i < v->nfrec; i++) {
        size_t j = hash_rec(&v->frec[i]) & (cap - 1u);
        while (ix[j] != 0)
            j = (j + 1u) & (cap - 1u);
        ix[j] = (uint32_t)i + 1u;
    }
    return 0;
}

/* The slot holding entry i (frec_ixcap if none). */
static size_t ix_slot_of(const v2srv *v, size_t i)
{
    size_t j = hash_rec(&v->frec[i]) & (v->frec_ixcap - 1u);
    while (v->frec_ix[j] != 0) {
        if (v->frec_ix[j] == i + 1u)
            return j;
        j = (j + 1u) & (v->frec_ixcap - 1u);
    }
    return v->frec_ixcap;
}

/* Remove the slot j (backward-shift deletion keeps every probe chain whole). */
static void ix_remove_slot(v2srv *v, size_t j)
{
    size_t mask = v->frec_ixcap - 1u, k = j;
    v->frec_ix[j] = 0;
    for (;;) {
        size_t home;
        k = (k + 1u) & mask;
        if (v->frec_ix[k] == 0)
            return;
        home = hash_rec(&v->frec[v->frec_ix[k] - 1u]) & mask;
        /* Move it into the hole unless its home lies between the hole and it. */
        if ((j <= k) ? (home <= j || home > k) : (home <= j && home > k)) {
            v->frec_ix[j] = v->frec_ix[k];
            v->frec_ix[k] = 0;
            j = k;
        }
    }
}

static v2s_frec *find(v2srv *v, slice facility, uint8_t kind, slice key)
{
    size_t j;
    if (v->frec_ix == NULL)
        return NULL;
    j = hash_of(facility, kind, key) & (v->frec_ixcap - 1u);
    while (v->frec_ix[j] != 0) {
        v2s_frec *r = &v->frec[v->frec_ix[j] - 1u];
        if (r->kind == kind && slice_eq_cstr(facility, r->facility) && slice_eq_cstr(key, r->key))
            return r;
        j = (j + 1u) & (v->frec_ixcap - 1u);
    }
    return NULL;
}

static struct v2s_faccount *fac_count(v2srv *v, const char *facility, int make)
{
    size_t i;
    for (i = 0; i < v->nfaccount; i++)
        if (strcmp(v->faccount[i].facility, facility) == 0)
            return &v->faccount[i];
    if (!make)
        return NULL;
    if (v->nfaccount == v->capfaccount) {
        size_t nc = v->capfaccount ? v->capfaccount * 2u : 16u;
        struct v2s_faccount *p = realloc(v->faccount, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        v->faccount = p;
        v->capfaccount = nc;
    }
    v2s_strcpy(v->faccount[v->nfaccount].facility, sizeof v->faccount[0].facility, facility);
    v->faccount[v->nfaccount].n = 0;
    return &v->faccount[v->nfaccount++];
}

static v2s_frec *create(v2srv *v, slice facility, uint8_t kind, slice key)
{
    v2s_frec *r;
    struct v2s_faccount *fc;
    char fac[V2S_FACID_MAX + 1];
    size_t j;
    copy_slice(fac, sizeof fac, facility);
    fc = fac_count(v, fac, 0);
    if (v->nfrec >= max_records(v) || (fc != NULL && fc->n >= max_per_fac(v)))
        return NULL;
    if (v->nfrec == v->capfrec) {
        size_t nc = v->capfrec ? v->capfrec * 2u : 64u;
        v2s_frec *p = realloc(v->frec, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        v->frec = p;
        v->capfrec = nc;
    }
    if (2u * (v->nfrec + 1u) > v->frec_ixcap) {
        size_t cap = v->frec_ixcap ? v->frec_ixcap * 2u : 128u;
        while (cap < 2u * (v->nfrec + 1u))
            cap *= 2u;
        if (ix_build(v, cap) != 0)
            return NULL;
    }
    if (fc == NULL && (fc = fac_count(v, fac, 1)) == NULL)
        return NULL;
    r = &v->frec[v->nfrec];
    memset(r, 0, sizeof *r);
    memcpy(r->facility, fac, sizeof fac);
    r->kind = kind;
    copy_slice(r->key, sizeof r->key, key);
    j = hash_rec(r) & (v->frec_ixcap - 1u);
    while (v->frec_ix[j] != 0)
        j = (j + 1u) & (v->frec_ixcap - 1u);
    v->frec_ix[j] = (uint32_t)v->nfrec + 1u;
    v->nfrec++;
    fc->n++;
    return r;
}

static void destroy(v2srv *v, v2s_frec *r)
{
    size_t i = (size_t)(r - v->frec), last = v->nfrec - 1u, j;
    struct v2s_faccount *fc = fac_count(v, r->facility, 0);
    if (fc != NULL && fc->n > 0 && --fc->n == 0)
        *fc = v->faccount[--v->nfaccount];
    free(r->value);
    if ((j = ix_slot_of(v, i)) < v->frec_ixcap)
        ix_remove_slot(v, j);
    if (i != last) {
        /* The last entry moves into i: its slot now says i. */
        if ((j = ix_slot_of(v, last)) < v->frec_ixcap)
            v->frec_ix[j] = (uint32_t)i + 1u;
        v->frec[i] = v->frec[last];
    }
    v->nfrec--;
}

static int set_value(v2s_frec *r, slice value)
{
    uint8_t *p = malloc(value.n ? value.n : 1u);
    if (p == NULL)
        return -1;
    memcpy(p, value.p, value.n);
    free(r->value);
    r->value = p;
    r->len = value.n;
    return 0;
}

static void to_msg(const v2s_frec *r, uint8_t flags, v2_msg *m)
{
    v2_msg_init(m, V2_MSG_FACILITY_DATA);
    m->u.facdata.facility = slice_cstr(r->facility);
    m->u.facdata.kind = r->kind;
    m->u.facdata.key = slice_cstr(r->key);
    m->u.facdata.revision = r->revision;
    m->u.facdata.writer = r->writer;
    m->u.facdata.subject = r->subject;
    m->u.facdata.flags = flags;
    m->u.facdata.value = (flags & V2_FACDATA_DELETE) ? slice_cstr("") : slice_make((const char *)r->value, r->len);
}

static int subscribed(const v2s_sess *s, const char *facility)
{
    uint8_t i;
    for (i = 0; s->facsub != NULL && i < s->nfacsub; i++)
        if (strcmp(s->facsub[i], facility) == 0)
            return 1;
    return 0;
}

/* Sessions here subscribed to the record's facility get it. */
static void deliver(v2srv *v, const v2s_frec *r, uint8_t flags)
{
    v2s_sess *s;
    v2_msg m;
    to_msg(r, flags, &m);
    for (s = v->all; s; s = s->all_next)
        if (s->facsub != NULL && v2s_online(s) && subscribed(s, r->facility))
            (void)v2s_send(s, &m);
}

static void to_edges(v2srv *v, v2s_frec *r, uint8_t flags)
{
    v2_msg m;
    if (v->cfg.hooks.broadcast == NULL)
        return;
    to_msg(r, flags, &m);
    v2s_remote_all(v, V2SRV_TO_ATC, &m);
    r->refresh_ms = v2s_wall_ms(v) + REFRESH_MS;
}

/* A change made here: to subscribers here and to the other edges. A
 * deleted record is forgotten once told. */
static void changed(v2srv *v, v2s_frec *r, uint64_t writer, int del)
{
    uint8_t flags = del ? V2_FACDATA_DELETE : 0;
    r->revision++;
    r->writer = writer;
    r->local = 1;
    v->st.facdata_changes++;
    deliver(v, r, flags);
    to_edges(v, r, flags);
    if (del)
        destroy(v, r);
}

int v2s_facdata_own(v2s_sess *s, const v2_facility_data *d)
{
    const v2s_frec *r;
    if (d->subject != s->id)
        return 0;
    r = find(s->srv, d->facility, d->kind, d->key);
    return r == NULL || r->subject == s->id;
}

/* A session's POSITION record before a change (NULL: not one, or new). */
static uint8_t *position_before(const v2s_frec *r, size_t *n)
{
    uint8_t *p;
    if (r == NULL || r->kind != NAS_FK_POSITION || r->len == 0 || (p = malloc(r->len)) == NULL)
        return NULL;
    memcpy(p, r->value, r->len);
    *n = r->len;
    return p;
}

static void position_after(v2srv *v, const v2s_frec *r, uint8_t *old, size_t n)
{
    if (old == NULL)
        return;
    v2s_auto_position(v, r->facility, r->subject, slice_make((const char *)old, n),
                      slice_make((const char *)r->value, r->len));
    free(old);
}

int v2s_facdata_msg(v2s_sess *s, const v2_facility_data *d)
{
    v2srv *v = s->srv;
    v2s_frec *r = find(v, d->facility, d->kind, d->key);
    uint8_t *old;
    size_t oldn = 0;
    if (d->flags & V2_FACDATA_DELETE) {
        if (r != NULL)
            changed(v, r, s->id, 1);
        return 0;
    }
    if (r == NULL && (r = create(v, d->facility, d->kind, d->key)) == NULL)
        return -1;
    old = position_before(r, &oldn);
    if (set_value(r, d->value) != 0) {
        free(old);
        if (r->revision == 0)
            destroy(v, r);
        return -1;
    }
    r->subject = d->subject;
    changed(v, r, s->id, 0);
    if ((r = find(v, d->facility, d->kind, d->key)) != NULL)
        position_after(v, r, old, oldn);
    else
        free(old);
    return 0;
}

void v2s_facdata_subscribe(v2s_sess *s, const v2_facility_subscribe *q)
{
    v2srv *v = s->srv;
    char (*set)[V2S_FACID_MAX + 1] = NULL;
    uint8_t i, n = 0;
    size_t j;
    if (q->n > 0) {
        set = calloc(V2_MAX_FACILITIES, sizeof *set);
        if (set == NULL)
            return;
        for (i = 0; i < q->n && i < V2_MAX_FACILITIES; i++) {
            uint8_t k;
            int dup = 0;
            copy_slice(set[n], sizeof set[n], q->facility[i]);
            for (k = 0; k < n; k++)
                dup |= strcmp(set[k], set[n]) == 0;
            if (!dup)
                n++;
        }
    }
    /* the state so far of each facility new to the set */
    for (i = 0; i < n; i++) {
        if (subscribed(s, set[i]))
            continue;
        for (j = 0; j < v->nfrec; j++)
            if (strcmp(v->frec[j].facility, set[i]) == 0) {
                v2_msg m;
                to_msg(&v->frec[j], V2_FACDATA_SNAPSHOT, &m);
                (void)v2s_send(s, &m);
            }
    }
    free(s->facsub);
    s->facsub = set;
    s->nfacsub = n;
}

void v2s_facdata_departed(v2srv *v, uint64_t id)
{
    size_t j;
    for (j = 0; j < v->nfrec;) {
        v2s_frec *r = &v->frec[j];
        if (r->subject == id && id != 0)
            changed(v, r, 0, 1); /* the last one moved here: look at j again */
        else
            j++;
    }
}

void v2s_facdata_remote(v2srv *v, const v2_facility_data *d)
{
    v2s_frec *r = find(v, d->facility, d->kind, d->key);
    uint8_t *old;
    size_t oldn = 0;
    if (r != NULL && (d->revision < r->revision || (d->revision == r->revision && d->writer < r->writer)))
        return; /* not newer */
    if (r != NULL && d->revision == r->revision && d->writer == r->writer) {
        /* The same revision twice (two servers wrote it as writer 0 across
         * a handover): every edge keeps the same one, the greater value
         * (a delete the least). */
        size_t n = d->value.n < r->len ? d->value.n : r->len;
        int c = n ? memcmp(d->value.p, r->value, n) : 0;
        if ((d->flags & V2_FACDATA_DELETE) || c < 0 || (c == 0 && d->value.n <= r->len))
            return;
    }
    if (d->flags & V2_FACDATA_DELETE) {
        if (r != NULL) {
            r->revision = d->revision;
            r->writer = d->writer;
            deliver(v, r, V2_FACDATA_DELETE);
            destroy(v, r);
        }
        return;
    }
    if (r == NULL && (r = create(v, d->facility, d->kind, d->key)) == NULL)
        return;
    old = position_before(r, &oldn);
    if (set_value(r, d->value) != 0) {
        free(old);
        if (r->revision == 0)
            destroy(v, r);
        return;
    }
    r->revision = d->revision;
    r->writer = d->writer;
    r->subject = d->subject;
    r->local = 0;
    deliver(v, r, 0);
    position_after(v, r, old, oldn);
}

void v2s_facdata_housekeep(v2srv *v)
{
    long long now = v2s_wall_ms(v);
    size_t j;
    if (v->cfg.hooks.broadcast == NULL)
        return;
    for (j = 0; j < v->nfrec; j++)
        if (v->frec[j].local && now >= v->frec[j].refresh_ms)
            to_edges(v, &v->frec[j], 0);
}

int v2s_facdata_server_put(v2srv *v, const char *facility, uint8_t kind, const char *key, slice value)
{
    return v2s_facdata_server_put_s(v, facility, kind, key, 0, value);
}

int v2s_facdata_server_put_s(v2srv *v, const char *facility, uint8_t kind, const char *key, uint64_t subject,
                             slice value)
{
    v2s_frec *r = find(v, slice_cstr(facility), kind, slice_cstr(key));
    if (r != NULL && r->writer == 0 && r->subject == subject && r->len == value.n &&
        (value.n == 0 || memcmp(r->value, value.p, value.n) == 0))
        return 0; /* already so */
    if (r == NULL && (r = create(v, slice_cstr(facility), kind, slice_cstr(key))) == NULL)
        return -1;
    if (set_value(r, value) != 0) {
        if (r->revision == 0)
            destroy(v, r);
        return -1;
    }
    r->subject = subject;
    changed(v, r, 0, 0);
    return 0;
}

int v2s_facdata_at(const v2srv *v, size_t i, v2s_frec_view *out)
{
    const v2s_frec *r;
    if (i >= v->nfrec)
        return -1;
    r = &v->frec[i];
    out->facility = r->facility;
    out->kind = r->kind;
    out->key = r->key;
    out->revision = r->revision;
    out->writer = r->writer;
    out->subject = r->subject;
    out->value = slice_make((const char *)r->value, r->len);
    return 0;
}

void v2s_facdata_server_del(v2srv *v, const char *facility, uint8_t kind, const char *key)
{
    v2s_frec *r = find(v, slice_cstr(facility), kind, slice_cstr(key));
    if (r != NULL)
        changed(v, r, 0, 1);
}

int v2s_facdata_peek(v2srv *v, const char *facility, uint8_t kind, const char *key, uint64_t *writer, slice *value)
{
    const v2s_frec *r = find(v, slice_cstr(facility), kind, slice_cstr(key));
    if (r == NULL)
        return -1;
    *writer = r->writer;
    *value = slice_make((const char *)r->value, r->len);
    return 0;
}

size_t v2s_facdata_count(const v2srv *v) { return v->nfrec; }

void v2s_facdata_free(v2srv *v)
{
    size_t j;
    for (j = 0; j < v->nfrec; j++)
        free(v->frec[j].value);
    free(v->frec);
    v->frec = NULL;
    v->nfrec = v->capfrec = 0;
    free(v->frec_ix);
    v->frec_ix = NULL;
    v->frec_ixcap = 0;
    free(v->faccount);
    v->faccount = NULL;
    v->nfaccount = v->capfaccount = 0;
}

int v2srv_facility_record(v2srv *v, const char *facility, uint8_t kind, const char *key, uint64_t *writer, uint8_t *out,
                          size_t cap, size_t *n)
{
    slice val;
    uint64_t w;
    if (v2s_facdata_peek(v, facility, kind, key, &w, &val) != 0)
        return -1;
    if (writer != NULL)
        *writer = w;
    if (n != NULL)
        *n = val.n;
    if (out != NULL && cap > 0)
        memcpy(out, val.p, val.n < cap ? val.n : cap);
    return 0;
}
