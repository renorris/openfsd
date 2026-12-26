/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: names for sessions a client has no handle bound to.
 *
 * Messages carry session ids. A client knows the ids of whoever is in its
 * view (HANDLE_BIND), but a supervisor or a distant controller may write to
 * it too. So before v2s_send hands a client a message that names a session
 * it has no current binding for, it sends SESSION_NAME: once per client and
 * session, again after a label change, to clients that set
 * V2_CAP_SESSION_NAMES.
 *
 * Bounded: a client's "told" ring holds V2_SESSION_NAMES entries; whoever
 * drops out of it is named again the next time. Sessions of other edges are
 * known by their world entity, or by the name their edge sent ahead of the
 * message (hooks.name, v2srv_name_in), kept in a fixed table.
 *
 * Nothing new is disclosed: the receiver holds the session id already, may
 * address it, and labels are public (LABEL_SEARCH). What only echoes the
 * receiver's own words (ERROR, a REPLY from the server) is not named. */
#include <stdlib.h>
#include <string.h>

#include "v2srv/internal.h"

/* What this server knows a session by. */
typedef struct {
    uint32_t slot; /* its world entity, WORLD_NONE if it is not in the world here */
    uint8_t kind;  /* V2_ROLE_* */
    char label[V2_LABEL_MAX + 1];
} name_info;

struct v2s_names {
    struct {
        uint64_t id;
        uint8_t kind;
        char label[V2_LABEL_MAX + 1];
    } e[V2S_NAMES]; /* by hash of the id: a newer name replaces an older one */
};

struct v2s_told {
    uint64_t id[V2_SESSION_NAMES];
    uint32_t sig[V2_SESSION_NAMES]; /* of the name told */
    unsigned next;                  /* the oldest entry */
};

static size_t name_slot(uint64_t id) { return (size_t)((id * 0x9E3779B97F4A7C15ull) >> 32) % V2S_NAMES; }

static int find_name(v2srv *v, uint64_t id, name_info *out)
{
    const v2s_sess *t = v2s_find(v, id);
    const v2s_fsdc *c;
    const world_ent *x;
    uint32_t slot = WORLD_NONE;
    if (t != NULL) {
        out->slot = t->slot;
        out->kind = t->role;
        memcpy(out->label, t->label, sizeof out->label);
        return 0;
    }
    if ((c = v2s_idmap_get(&v->fsdc, id)) != NULL)
        slot = c->slot;
    else if (v->cfg.hooks.remote_slot != NULL)
        slot = v->cfg.hooks.remote_slot(v->cfg.hooks.ud, id);
    if (slot != WORLD_NONE && (x = world_get(v->wd, slot)) != NULL && x->session == id) {
        out->slot = slot;
        out->kind = x->info.kind;
        memcpy(out->label, x->info.label, sizeof out->label);
        return 0;
    }
    if (v->names != NULL && v->names->e[name_slot(id)].id == id) {
        out->slot = WORLD_NONE;
        out->kind = v->names->e[name_slot(id)].kind;
        memcpy(out->label, v->names->e[name_slot(id)].label, sizeof out->label);
        return 0;
    }
    return -1;
}

void v2srv_name_in(v2srv *v, uint64_t session, uint8_t kind, const char *label)
{
    size_t n = strlen(label), i = name_slot(session);
    if (session == 0 || kind < V2_ROLE_PILOT || kind > V2_ROLE_OBSERVER || n > V2_LABEL_MAX ||
        !v2_label_valid(slice_make(label, n)))
        return;
    if (v->names == NULL && (v->names = calloc(1, sizeof *v->names)) == NULL)
        return;
    v->names->e[i].id = session;
    v->names->e[i].kind = kind;
    memcpy(v->names->e[i].label, label, n + 1u);
}

/* The sessions a message is from or about: at most NAMED_MAX, 0 for none. */
#define NAMED_MAX 3u
static size_t named(const v2_msg *m, uint64_t id[NAMED_MAX])
{
    size_t n = 0;
    switch (m->type) {
    case V2_MSG_KILL:
        id[n++] = m->u.kill.from;
        id[n++] = m->u.kill.target;
        break;
    case V2_MSG_TEXT: id[n++] = m->u.text.from; break;
    case V2_MSG_REPLY:
        if (m->u.query.from == 0)
            break; /* the server's answer: the client named the target itself */
        /* fall through */
    case V2_MSG_QUERY:
        id[n++] = m->u.query.from;
        id[n++] = m->u.query.target;
        break;
    case V2_MSG_PLANE_INFO_REQUEST: id[n++] = m->u.pir.from; break;
    case V2_MSG_PLANE_INFO: id[n++] = m->u.plane_info.from; break;
    case V2_MSG_ATIS: id[n++] = m->u.atis.from; break;
    case V2_MSG_ATC_CONFIG: id[n++] = m->u.atc_config.from; break;
    case V2_MSG_SECTOR_RESULT: id[n++] = m->u.sector_result.owner; break;
    case V2_MSG_HANDOFF:
        id[n++] = m->u.handoff.from;
        id[n++] = m->u.handoff.target;
        break;
    case V2_MSG_POINTOUT:
        id[n++] = m->u.pointout.from;
        id[n++] = m->u.pointout.target;
        break;
    case V2_MSG_ATC_DATA:
        id[n++] = m->u.atc_data.from;
        id[n++] = m->u.atc_data.target;
        break;
    case V2_MSG_SQUAWK_ASSIGN: id[n++] = m->u.squawk.from; break;
    case V2_MSG_FLIGHT_PLAN:
        id[n++] = m->u.fp.from;
        id[n++] = m->u.fp.subject;
        break;
    case V2_MSG_FLIGHT_PLAN_QUERY:
        id[n++] = m->u.fp_query.from;
        id[n++] = m->u.fp_query.subject;
        break;
    case V2_MSG_TUNNEL: id[n++] = m->u.tunnel.from; break;
    case V2_MSG_VOICE_TALK: id[n++] = m->u.voice_talk.session; break;
    default: break; /* no session, or one it named itself (ERROR), or its own binding (HANDLE_*) */
    }
    return n;
}

/* Whether s was told of the session by HANDLE_BIND, as it is now. */
static int is_bound(const v2s_sess *s, uint32_t slot)
{
    const world_ent *o, *x;
    const world_vis *vis;
    if (slot == WORLD_NONE || s->slot == WORLD_NONE || (o = world_get(s->srv->wd, s->slot)) == NULL ||
        o->obs == NULL || (x = world_get(s->srv->wd, slot)) == NULL ||
        (vis = world_obs_find_slot(o->obs, slot)) == NULL)
        return 0;
    return vis->gen == x->gen && !(vis->flags & (WV_NEW | WV_GONE)) && vis->info_gen == x->info_gen;
}

static uint32_t sig_of(const name_info *ni)
{
    uint32_t h = (2166136261u ^ ni->kind) * 16777619u;
    size_t i;
    for (i = 0; ni->label[i]; i++)
        h = (h ^ (unsigned char)ni->label[i]) * 16777619u;
    return h;
}

/* 1 if s must be told (now noted as told). */
static int take_turn(v2s_sess *s, uint64_t id, uint32_t sig)
{
    struct v2s_told *t = s->told;
    size_t i;
    if (t == NULL && (t = s->told = calloc(1, sizeof *t)) == NULL)
        return 1;
    for (i = 0; i < V2_SESSION_NAMES; i++)
        if (t->id[i] == id) {
            if (t->sig[i] == sig)
                return 0;
            t->id[i] = 0; /* a new name: told anew, as the newest */
            break;
        }
    t->id[t->next] = id;
    t->sig[t->next] = sig;
    t->next = (t->next + 1u) % V2_SESSION_NAMES;
    return 1;
}

void v2s_names_before(v2s_sess *s, const v2_msg *m)
{
    uint64_t id[NAMED_MAX];
    size_t n, i;
    if (!(s->client_caps & V2_CAP_SESSION_NAMES) || s->state != VS_ONLINE)
        return;
    n = named(m, id);
    for (i = 0; i < n; i++) {
        name_info ni;
        v2_msg nm;
        if (id[i] == 0 || id[i] == s->id || find_name(s->srv, id[i], &ni) != 0 || is_bound(s, ni.slot) ||
            !take_turn(s, id[i], sig_of(&ni)))
            continue;
        v2_msg_init(&nm, V2_MSG_SESSION_NAME);
        nm.u.name.session = id[i];
        nm.u.name.kind = ni.kind;
        nm.u.name.label = slice_cstr(ni.label);
        (void)v2s_send(s, &nm);
    }
}

void v2s_names_ahead(v2srv *v, uint64_t to, const v2_msg *m)
{
    uint64_t id[NAMED_MAX];
    size_t n, i;
    if (v->cfg.hooks.name == NULL)
        return;
    n = named(m, id);
    for (i = 0; i < n; i++) {
        name_info ni;
        if (id[i] != 0 && id[i] != to && find_name(v, id[i], &ni) == 0)
            v->cfg.hooks.name(v->cfg.hooks.ud, to, id[i], ni.kind, ni.label, ni.slot);
    }
}

void v2s_names_forget(v2s_sess *s)
{
    free(s->told);
    s->told = NULL;
}
