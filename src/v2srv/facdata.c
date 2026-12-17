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
#include "v2srv/internal.h"

#define REFRESH_MS 60000
#define FACDATA_MAX 8192u      /* records on one server */
#define FACDATA_PER_FAC 1024u  /* records of one facility */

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

static void copy_slice(char *dst, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

static v2s_frec *find(v2srv *v, slice facility, uint8_t kind, slice key)
{
    size_t i;
    for (i = 0; i < v->nfrec; i++) {
        v2s_frec *r = &v->frec[i];
        if (r->kind == kind && slice_eq_cstr(facility, r->facility) && slice_eq_cstr(key, r->key))
            return r;
    }
    return NULL;
}

static size_t count_fac(const v2srv *v, slice facility)
{
    size_t i, n = 0;
    for (i = 0; i < v->nfrec; i++)
        n += slice_eq_cstr(facility, v->frec[i].facility) ? 1u : 0u;
    return n;
}

static v2s_frec *create(v2srv *v, slice facility, uint8_t kind, slice key)
{
    v2s_frec *r;
    if (v->nfrec >= FACDATA_MAX || count_fac(v, facility) >= FACDATA_PER_FAC)
        return NULL;
    if (v->nfrec == v->capfrec) {
        size_t nc = v->capfrec ? v->capfrec * 2u : 64u;
        v2s_frec *p = realloc(v->frec, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        v->frec = p;
        v->capfrec = nc;
    }
    r = &v->frec[v->nfrec++];
    memset(r, 0, sizeof *r);
    copy_slice(r->facility, sizeof r->facility, facility);
    r->kind = kind;
    copy_slice(r->key, sizeof r->key, key);
    return r;
}

static void destroy(v2srv *v, v2s_frec *r)
{
    free(r->value);
    *r = v->frec[--v->nfrec];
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

int v2s_facdata_msg(v2s_sess *s, const v2_facility_data *d)
{
    v2srv *v = s->srv;
    v2s_frec *r = find(v, d->facility, d->kind, d->key);
    if (d->flags & V2_FACDATA_DELETE) {
        if (r != NULL)
            changed(v, r, s->id, 1);
        return 0;
    }
    if (r == NULL && (r = create(v, d->facility, d->kind, d->key)) == NULL)
        return -1;
    if (set_value(r, d->value) != 0) {
        if (r->revision == 0)
            destroy(v, r);
        return -1;
    }
    r->subject = d->subject;
    changed(v, r, s->id, 0);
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
    if (r != NULL && (d->revision < r->revision || (d->revision == r->revision && d->writer <= r->writer)))
        return; /* not newer */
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
    if (set_value(r, d->value) != 0) {
        if (r->revision == 0)
            destroy(v, r);
        return;
    }
    r->revision = d->revision;
    r->writer = d->writer;
    r->subject = d->subject;
    r->local = 0;
    deliver(v, r, 0);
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

size_t v2s_facdata_count(const v2srv *v) { return v->nfrec; }

void v2s_facdata_free(v2srv *v)
{
    size_t j;
    for (j = 0; j < v->nfrec; j++)
        free(v->frec[j].value);
    free(v->frec);
    v->frec = NULL;
    v->nfrec = v->capfrec = 0;
}
