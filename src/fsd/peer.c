/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 interop: peers, session ids and the hooks to the v2 server. See
 * fsd/peer.h. Loop thread only. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/internal.h"
#include "proto/build.h"
#include "text/server.h"

/* ---- session ids -------------------------------------------------------------- */

/* Open addressing, linear probing, tombstones; at most half full. Keys 0
 * and 1 mark empty and deleted slots: no session id is 0 or 1. */
struct id_map {
    uint64_t *k;
    session **v;
    size_t cap, n, used;
};

#define ID_EMPTY 0u
#define ID_TOMB 1u

static size_t id_hash(uint64_t id, size_t cap)
{
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdull;
    id ^= id >> 33;
    return (size_t)id & (cap - 1u);
}

static int ids_grow(struct id_map *m)
{
    size_t ncap = m->cap ? m->cap * 2u : 256u, i;
    uint64_t *nk;
    session **nv;
    if (m->n * 4u < m->cap) /* mostly tombstones: rehash at the same size */
        ncap = m->cap;
    nk = calloc(ncap, sizeof *nk);
    nv = calloc(ncap, sizeof *nv);
    if (nk == NULL || nv == NULL) {
        free(nk);
        free(nv);
        return -1;
    }
    for (i = 0; i < m->cap; i++) {
        size_t j;
        if (m->k[i] <= ID_TOMB)
            continue;
        for (j = id_hash(m->k[i], ncap); nk[j] != ID_EMPTY; j = (j + 1u) & (ncap - 1u)) {
        }
        nk[j] = m->k[i];
        nv[j] = m->v[i];
    }
    free(m->k);
    free(m->v);
    m->k = nk;
    m->v = nv;
    m->cap = ncap;
    m->used = m->n;
    return 0;
}

int peer_ids_add(fsd_server *srv, session *s)
{
    struct id_map *m = srv->ids;
    size_t j;
    if (m == NULL) {
        m = srv->ids = calloc(1, sizeof *m);
        if (m == NULL)
            return -1;
    }
    if (s->id <= ID_TOMB)
        return -1;
    if ((m->used + 1u) * 2u > m->cap && ids_grow(m) != 0)
        return -1;
    for (j = id_hash(s->id, m->cap); m->k[j] > ID_TOMB; j = (j + 1u) & (m->cap - 1u))
        if (m->k[j] == s->id)
            return -1;
    if (m->k[j] == ID_EMPTY)
        m->used++;
    m->k[j] = s->id;
    m->v[j] = s;
    m->n++;
    return 0;
}

static size_t ids_slot(const struct id_map *m, uint64_t id)
{
    size_t j;
    if (m == NULL || m->cap == 0 || id <= ID_TOMB)
        return (size_t)-1;
    for (j = id_hash(id, m->cap); m->k[j] != ID_EMPTY; j = (j + 1u) & (m->cap - 1u))
        if (m->k[j] == id)
            return j;
    return (size_t)-1;
}

void peer_ids_remove(fsd_server *srv, session *s)
{
    size_t j = ids_slot(srv->ids, s->id);
    if (j == (size_t)-1 || srv->ids->v[j] != s)
        return;
    srv->ids->k[j] = ID_TOMB;
    srv->ids->v[j] = NULL;
    srv->ids->n--;
}

session *peer_ids_find(fsd_server *srv, uint64_t id)
{
    size_t j = ids_slot(srv->ids, id);
    return j == (size_t)-1 ? NULL : srv->ids->v[j];
}

void peer_ids_free(fsd_server *srv)
{
    if (srv->ids == NULL)
        return;
    free(srv->ids->k);
    free(srv->ids->v);
    free(srv->ids);
    srv->ids = NULL;
}

uint64_t peer_new_id(fsd_server *srv)
{
    unsigned edge = srv->cfg.edge_id & 0xffffu;
    int tries;
    for (tries = 0; tries < 16; tries++) {
        unsigned char r[6];
        uint64_t id = (uint64_t)edge << 48;
        size_t i;
        if (crypto_random(r, sizeof r) != 0)
            break;
        for (i = 0; i < sizeof r; i++)
            id |= (uint64_t)r[i] << (8u * i);
        if (id > ID_TOMB && peer_ids_find(srv, id) == NULL)
            return id;
    }
    /* No randomness: a counter still gives unique ids. */
    {
        uint64_t id;
        do
            id = (uint64_t)edge << 48 | (srv->id_ctr++ & 0xffffffffffffull);
        while (id <= ID_TOMB || peer_ids_find(srv, id) != NULL);
        return id;
    }
}

/* ---- hooks ---------------------------------------------------------------------- */

void fsd_set_peer_hooks(fsd_server *srv, const fsd_peer_hooks *h)
{
    if (h)
        srv->hooks = *h;
    else
        memset(&srv->hooks, 0, sizeof srv->hooks);
}

void fsd_peer_position_hook(fsd_server *srv, session *from, slice line)
{
    if (srv->hooks.client_position && from->state == SESS_ONLINE)
        srv->hooks.client_position(srv->hooks.ud, from->id, line);
}

void fsd_peer_config_hook(fsd_server *srv, session *from, slice json)
{
    if (srv->hooks.client_config && from->state == SESS_ONLINE)
        srv->hooks.client_config(srv->hooks.ud, from->id, json);
}

/* Hand the peer's queued lines to its owner, then forget them. */
void peer_drain(fsd_server *srv, session *s)
{
    size_t off = s->out_off;
    while (off < s->out.len) {
        const char *p = s->out.p + off, *nl = memchr(p, '\n', s->out.len - off);
        size_t n = nl ? (size_t)(nl - p) : s->out.len - off;
        size_t line = n;
        if (line > 0 && p[line - 1u] == '\r')
            line--;
        if (line > 0 && srv->hooks.line && !s->dead)
            srv->hooks.line(srv->hooks.ud, s->peer_user, p, line);
        off += n + (nl ? 1u : 0u);
    }
    s->out_off = 0;
    buf_reset(&s->out);
    s->overflow = 0;
    if (s->state == SESS_CLOSING && !s->peer_closing && !s->dead) {
        s->peer_closing = 1;
        s->peer_next = srv->peer_close;
        srv->peer_close = s;
    }
}

/* Why a peer is being closed, as its user will read it: UTF-8, or Latin-1
 * from an FSD line. Control bytes are left out and it is cut at a character. */
void peer_set_why(session *s, slice text, int latin1)
{
    enum { WHY_MAX = 200 };
    char *o = malloc(WHY_MAX + 1u);
    size_t i, n = 0;
    if (o == NULL)
        return;
    for (i = 0; i < text.n; i++) {
        unsigned char b = (unsigned char)text.p[i];
        size_t more = b < 0x80 ? 0 : latin1 ? 1u : b >= 0xF0 ? 3u : b >= 0xE0 ? 2u : b >= 0xC0 ? 1u : 0u;
        if (b < 0x20 || b == 0x7F)
            continue;
        if (n + 1u + more > WHY_MAX)
            break;
        if (latin1 && b >= 0x80) {
            o[n++] = (char)(0xC0u | (b >> 6));
            o[n++] = (char)(0x80u | (b & 0x3Fu));
        } else {
            o[n++] = (char)b;
        }
    }
    o[n] = '\0';
    free(s->peer_why);
    s->peer_why = o;
}

void peer_close_pending(fsd_server *srv)
{
    while (srv->peer_close) {
        session *s = srv->peer_close;
        srv->peer_close = s->peer_next;
        s->peer_next = NULL;
        if (s->dead)
            continue;
        if (s->peer_why != NULL)
            sess_close(s, s->peer_why);
        else
            sess_close_told(s, TR(server_fsd_closed_unknown));
    }
}

/* ---- peers ------------------------------------------------------------------------ */

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (src)
        for (; src[n] && n < cap - 1u; n++)
            dst[n] = (unsigned char)src[n] >= 0x20 && src[n] != 0x7f ? src[n] : ' ';
    dst[n] = '\0';
}

static void announce(fsd_server *srv, session *s)
{
    if (srv->n_real_online == 0)
        return;
    buf_reset(&srv->scratch);
    if (s->is_atc)
        fsd_build_add_atc(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_cstr(s->real_name), s->cid,
                          s->rating, s->proto_rev);
    else
        fsd_build_add_pilot(&srv->scratch, slice_make(s->callsign, s->callsign_len), s->cid, s->rating,
                            s->proto_rev, s->sim_type, slice_cstr(s->real_name));
    route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);
}

/* Register s under label, or label with a suffix if taken. */
static int register_alias(fsd_server *srv, session *s, const char *label)
{
    size_t ln = strlen(label);
    unsigned k;
    if (ln < 2 || ln > CALLSIGN_MAX)
        return -1;
    for (k = 1; k < 1000u; k++) {
        char cs[CALLSIGN_MAX + 1];
        size_t n = ln;
        if (k == 1) {
            memcpy(cs, label, ln);
        } else {
            char suf[8];
            size_t sn = 0, i;
            unsigned v = k;
            char tmp[8];
            while (v) {
                tmp[sn++] = (char)('0' + v % 10u);
                v /= 10u;
            }
            suf[0] = '_';
            for (i = 0; i < sn; i++)
                suf[1 + i] = tmp[sn - 1u - i];
            sn++;
            n = ln + sn <= CALLSIGN_MAX ? ln : CALLSIGN_MAX - sn;
            memcpy(cs, label, n);
            memcpy(cs + n, suf, sn);
            n += sn;
        }
        cs[n] = '\0';
        if (!fsd_callsign_valid(slice_make(cs, n)))
            continue;
        memcpy(s->callsign, cs, n + 1u);
        s->callsign_len = n;
        switch (registry_add(srv->reg, s)) {
        case 0: return 0;
        case REG_ERR_IN_USE: continue;
        default: return -1;
        }
    }
    return -1;
}

void fsd_peer_set_language(fsd_peer *p, text_lang lang) { p->lang = lang; }

fsd_peer *fsd_peer_add(fsd_server *srv, const fsd_peer_info *in)
{
    session *s;
    if (srv->stopping || srv->draining)
        return NULL;
    s = sess_new_peer(srv);
    if (s == NULL)
        return NULL;
    s->id = in->id;
    s->cid = in->cid;
    copy_str(s->real_name, sizeof s->real_name, in->real_name);
    copy_str(s->label, sizeof s->label, in->label);
    copy_str(s->client_name, sizeof s->client_name, in->client_name);
    copy_str(s->ip, sizeof s->ip, in->ip);
    s->lang = in->lang;
    s->rating = in->rating;
    s->max_rating = in->max_rating;
    s->is_atc = in->is_atc != 0;
    s->sim_type = in->sim_type;
    s->proto_rev = FSD_PROTO_REV_VATSIM2022;
    s->peer_user = in->user;
    s->range_m = srv->cfg.pilot_range_nm * METERS_PER_NM;
    if (register_alias(srv, s, s->label) != 0) {
        s->peer_quiet = 1;
        sess_close(s, TE(server_fsd_log_closed_no_alias));
        return NULL;
    }
    if (peer_ids_add(srv, s) != 0) {
        s->peer_quiet = 1;
        sess_close(s, TE(server_fsd_log_closed_duplicate_id));
        return NULL;
    }
    s->state = SESS_ONLINE;
    s->logon_unix = s->last_update_unix = (long long)time(NULL);
    fsd_emit(srv, FSD_EVENT_LOGIN, s);
    announce(srv, s);
    return s;
}

void fsd_peer_remove(fsd_peer *s, const char *why)
{
    if (s == NULL || s->dead)
        return;
    s->peer_quiet = 1;
    sess_close(s, why ? why : TE(server_fsd_log_closed_peer_logoff));
}

const char *fsd_peer_alias(const fsd_peer *s) { return s->callsign; }

int fsd_peer_relabel(fsd_peer *s, const char *label)
{
    fsd_server *srv = s->srv;
    char old[CALLSIGN_MAX + 1];
    size_t oldn = s->callsign_len;
    if (s->dead || s->state != SESS_ONLINE)
        return -1;
    memcpy(old, s->callsign, sizeof old);
    registry_remove(srv->reg, s);
    peer_ids_remove(srv, s);
    if (srv->n_real_online > 0) {
        buf_reset(&srv->scratch);
        fsd_build_delete(&srv->scratch, s->is_atc, slice_make(old, oldn), s->cid);
        route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);
    }
    copy_str(s->label, sizeof s->label, label);
    if (register_alias(srv, s, s->label) != 0 && register_alias(srv, s, old) != 0) {
        sess_close_told(s, TR(server_fsd_closed_relabel_failed));
        return -1;
    }
    if (peer_ids_add(srv, s) != 0) {
        sess_close_told(s, TR(server_fsd_closed_relabel_failed));
        return -1;
    }
    {
        double lat = s->lat, lon = s->lon;
        if (s->has_position)
            (void)registry_update_position(srv->reg, s, lat, lon, s->range_m);
    }
    announce(srv, s);
    fsd_emit(srv, FSD_EVENT_UPDATE, s);
    return 0;
}

void fsd_peer_input(fsd_peer *s, slice line) { sess_input_line(s, line); }

void fsd_peer_set_atc(fsd_peer *s, int facility, const char *frequency)
{
    s->facility = facility;
    copy_str(s->frequency, sizeof s->frequency, frequency);
}

uint64_t fsd_new_session_id(fsd_server *srv) { return peer_new_id(srv); }

size_t fsd_real_online(fsd_server *srv) { return srv->n_real_online; }
size_t fsd_peer_count(fsd_server *srv) { return srv->n_peers; }

int fsd_id_of(fsd_server *srv, slice callsign, uint64_t *id)
{
    session *s = registry_find(srv->reg, callsign);
    if (s == NULL || s->state != SESS_ONLINE)
        return -1;
    *id = s->id;
    return 0;
}

int fsd_callsign_of(fsd_server *srv, uint64_t id, char *out, size_t cap)
{
    session *s = peer_ids_find(srv, id);
    if (s == NULL || s->state != SESS_ONLINE || s->callsign_len > cap)
        return -1;
    memcpy(out, s->callsign, s->callsign_len);
    return (int)s->callsign_len;
}

int fsd_tell(fsd_server *srv, uint64_t id, slice line)
{
    session *s = peer_ids_find(srv, id);
    if (s == NULL || s->is_peer || s->state != SESS_ONLINE)
        return -1;
    buf_reset(&srv->scratch);
    buf_put_slice(&srv->scratch, line);
    buf_puts(&srv->scratch, "\r\n");
    sess_send_buf(s, &srv->scratch);
    return 0;
}

void fsd_ask_config(fsd_server *srv, uint64_t id)
{
    session *s = peer_ids_find(srv, id);
    if (s == NULL || s->is_peer || s->is_atc || s->state != SESS_ONLINE)
        return;
    buf_reset(&srv->scratch);
    fsd_build_config_request(&srv->scratch, slice_make(s->callsign, s->callsign_len));
    sess_send_buf(s, &srv->scratch);
}

int fsd_id_is_real(fsd_server *srv, uint64_t id)
{
    session *s = peer_ids_find(srv, id);
    return s != NULL && !s->is_peer && s->state == SESS_ONLINE;
}

