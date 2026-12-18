/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: shared tracks (docs/protocol-v2.md#shared-tracks).
 *
 * The server keeps, per aircraft, the ATC state controllers share: who
 * tracks it, a pending handoff, point-outs, scratchpads, temporary and final
 * altitude, the assigned code, voice type and global data. Every
 * controller's messages feed it, whatever its client: HANDOFF, POINTOUT and
 * ATC_DATA from v2 sessions, and the same FSD lines from plaintext clients
 * (through the FSD server's `atc` hook). Controllers with V2_CAP_ATC_TRACKS
 * get the whole state as TRACK when the aircraft enters their view and after
 * every change, so a client that joins late, or one whose own model is
 * richer than FSD's (the second scratchpad, point-out acceptance), sees what
 * everyone else sees.
 *
 * Semantics are FSD's: the last writer wins, nobody is refused (clients
 * enforce their own rules), and the one rule the server applies is that a
 * track dropped by someone other than its owner stays tracked.
 *
 * Between servers (src/ctl), every change goes to every other edge as a
 * TRACK; each edge keeps a copy of every track and takes a copy with a
 * higher revision (ties: the higher writer). The aircraft's own edge ends
 * the track when the aircraft has left for good (TRACK flag GONE), and the
 * owner's own edge releases tracks whose owner has left for good. A session
 * that drops and resumes keeps both.
 *
 * The assigned code remembers who set it (beacon_by: a BC, or a code the
 * server picked for a CODE_REQUEST), for clients that show it. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "v2/fsdmap.h"
#include "v2srv/auto.h"
#include "v2srv/internal.h"

#define REFRESH_MS 60000 /* home tracks go to the other edges again this often */

struct v2s_track {
    uint64_t target;
    uint32_t revision;
    uint64_t writer;
    uint64_t owner;
    char owner_label[17];
    uint64_t handoff_to;
    uint32_t temp_alt, final_alt;
    uint16_t beacon;
    uint64_t beacon_by;  /* who set the assigned code */
    char voice[9];
    char sp[65], sp2[65];
    char gd[257];
    uint8_t npo;
    v2_track_po po[V2_MAX_POINTOUTS];
    long long refresh_ms;
};

/* A session that left this server, and when it is gone for good (a v2
 * session may resume until then). */
struct v2s_departure {
    uint64_t id;
    long long until;
};

/* ---- helpers --------------------------------------------------------------------------- */

static void copy_text(char *dst, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    /* Keep UTF-8 whole: never end inside a sequence. */
    while (n > 0 && n < s.n && ((unsigned char)s.p[n] & 0xC0u) == 0x80u)
        n--;
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

static long long hold_ms(const v2srv *v) { return (long long)v->cfg.resume_lifetime_s * 1000; }

/* The world slot of any session this server sees. */
static uint32_t slot_of(v2srv *v, uint64_t id)
{
    v2s_sess *s = v2s_find(v, id);
    v2s_fsdc *c;
    if (s != NULL)
        return s->slot;
    if ((c = v2s_idmap_get(&v->fsdc, id)) != NULL)
        return c->slot;
    if (v->cfg.hooks.remote_slot != NULL)
        return v->cfg.hooks.remote_slot(v->cfg.hooks.ud, id);
    return WORLD_NONE;
}

/* Sessions whose home is this server: v2 ones and plaintext clients. */
static int is_home(v2srv *v, uint64_t id) { return v2s_find(v, id) != NULL || v2s_idmap_get(&v->fsdc, id) != NULL; }

static int is_pilot(v2srv *v, uint64_t id)
{
    uint32_t slot = slot_of(v, id);
    world_ent *e = slot != WORLD_NONE ? world_get(v->wd, slot) : NULL;
    return e != NULL && (e->info.kind == V2_ROLE_PILOT || e->info.kind == 0);
}

/* A session's callsign as others know it (the label; a plaintext client's
 * callsign; an absent plan's callsign). */
void v2s_label_of(v2srv *v, uint64_t id, char *out, size_t cap)
{
    v2s_sess *s = v2s_find(v, id);
    uint32_t slot;
    world_ent *e;
    const char *al;
    out[0] = '\0';
    if (id == 0)
        return;
    if (s != NULL) {
        copy_text(out, cap, slice_cstr(s->label));
        return;
    }
    if (v->fsd != NULL) {
        int n = fsd_callsign_of(v->fsd, id, out, cap - 1u);
        if (n > 0) {
            out[n] = '\0';
            return;
        }
        out[0] = '\0';
    }
    slot = slot_of(v, id);
    if (slot != WORLD_NONE && (e = world_get(v->wd, slot)) != NULL)
        copy_text(out, cap, slice_cstr(e->info.label));
    else if ((al = v2s_aplan_label(v, id)) != NULL)
        copy_text(out, cap, slice_cstr(al));
}

static int empty(const v2s_track *t)
{
    return t->owner == 0 && t->handoff_to == 0 && t->temp_alt == 0 && t->final_alt == 0 && t->beacon == V2_CODE_NONE &&
           !t->voice[0] && !t->sp[0] && !t->sp2[0] && !t->gd[0] && t->npo == 0;
}

/* Entry j of the table, NULL if empty (keys 0 and 1 mark free slots). */
static v2s_track *at(const v2srv *v, size_t j) { return v->tracks.k[j] > 1u ? v->tracks.v[j] : NULL; }

static v2s_track *get(v2srv *v, uint64_t target) { return v2s_idmap_get(&v->tracks, target); }

static v2s_track *create(v2srv *v, uint64_t target)
{
    v2s_track *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;
    t->target = target;
    t->beacon = V2_CODE_NONE;
    if (v2s_idmap_add(&v->tracks, target, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

static void destroy(v2srv *v, v2s_track *t)
{
    v2s_idmap_del(&v->tracks, t->target, t);
    free(t);
}

static void to_msg(const v2s_track *t, v2_msg *m)
{
    v2_track *k = &m->u.track;
    v2_msg_init(m, V2_MSG_TRACK);
    k->target = t->target;
    k->revision = t->revision;
    k->writer = t->writer;
    k->owner = t->owner;
    k->owner_label = t->owner ? slice_cstr(t->owner_label) : slice_cstr("");
    k->handoff_to = t->handoff_to;
    k->temp_alt = t->temp_alt;
    k->final_alt = t->final_alt;
    k->beacon = t->beacon;
    k->beacon_by = t->beacon <= 07777u ? t->beacon_by : 0;
    k->voice = slice_cstr(t->voice);
    k->scratchpad = slice_cstr(t->sp);
    k->scratchpad2 = slice_cstr(t->sp2);
    k->global_data = slice_cstr(t->gd);
    k->npo = t->npo;
    memcpy(k->po, t->po, sizeof k->po);
}

static int wants_tracks(const v2s_sess *s)
{
    return v2s_online(s) && s->role != V2_ROLE_PILOT && (s->client_caps & V2_CAP_ATC_TRACKS) && s->slot != WORLD_NONE;
}

/* Does observer s have the target bound (told of it with HANDLE_BIND)? */
static int sees(v2srv *v, v2s_sess *s, uint32_t tslot)
{
    world_ent *e = world_get(v->wd, s->slot);
    world_vis *vis;
    if (e == NULL || e->obs == NULL)
        return 0;
    vis = world_obs_find_slot(e->obs, tslot);
    return vis != NULL && !(vis->flags & (WV_NEW | WV_GONE));
}

/* Controllers here that see the target get the track. */
static void deliver(v2srv *v, const v2s_track *t)
{
    uint32_t tslot = slot_of(v, t->target);
    v2s_sess *s;
    v2_msg m;
    if (tslot == WORLD_NONE)
        return;
    to_msg(t, &m);
    for (s = v->all; s; s = s->all_next)
        if (wants_tracks(s) && sees(v, s, tslot))
            (void)v2s_send(s, &m);
}

static void to_edges(v2srv *v, v2s_track *t, uint8_t flags)
{
    v2_msg m;
    if (v->cfg.hooks.broadcast == NULL)
        return;
    to_msg(t, &m);
    m.u.track.flags = flags;
    v2s_remote_all(v, V2SRV_TO_ATC, &m);
    t->refresh_ms = v2s_wall_ms(v) + REFRESH_MS;
}

/* A change made here: a new revision, to controllers here and elsewhere.
 * An empty track is forgotten once told. */
static void changed(v2srv *v, v2s_track *t, uint64_t writer)
{
    t->revision++;
    t->writer = writer;
    v->st.track_changes++;
    deliver(v, t);
    to_edges(v, t, 0);
    if (empty(t))
        destroy(v, t);
}

static int set_str(char *dst, size_t cap, slice s)
{
    char tmp[257];
    copy_text(tmp, cap < sizeof tmp ? cap : sizeof tmp, s);
    if (strcmp(dst, tmp) == 0)
        return 0;
    memcpy(dst, tmp, strlen(tmp) + 1u);
    return 1;
}

static int set_u32(uint32_t *dst, uint32_t v)
{
    if (*dst == v)
        return 0;
    *dst = v;
    return 1;
}

/* An altitude in feet from FSD text ("23000", "FL230", "0"); 0 if none. */
static uint32_t alt_of(slice s)
{
    uint64_t v = 0;
    if (s.n > 2 && (s.p[0] == 'F' || s.p[0] == 'f') && (s.p[1] == 'L' || s.p[1] == 'l')) {
        if (slice_to_u64(slice_make(s.p + 2, s.n - 2u), 10, &v) != 0 || v > 9999u)
            return 0;
        return (uint32_t)v * 100u;
    }
    if (slice_to_u64(s, 10, &v) != 0 || v > 999999u)
        return 0;
    return (uint32_t)v;
}

/* A code from FSD text: four octal digits ("4601"); V2_CODE_NONE if not. */
static uint16_t code_of(slice s)
{
    unsigned v = 0;
    size_t i;
    if (s.n != 4)
        return V2_CODE_NONE;
    for (i = 0; i < 4; i++) {
        if (s.p[i] < '0' || s.p[i] > '7')
            return V2_CODE_NONE;
        v = v * 8u + (unsigned)(s.p[i] - '0');
    }
    return (uint16_t)v;
}

static int set_owner(v2srv *v, v2s_track *t, uint64_t owner)
{
    char lb[17];
    if (owner == 0) {
        if (t->owner == 0)
            return 0;
        t->owner = 0;
        t->owner_label[0] = '\0';
        return 1;
    }
    v2s_label_of(v, owner, lb, sizeof lb);
    if (t->owner == owner && strcmp(lb, t->owner_label) == 0)
        return 0;
    t->owner = owner;
    memcpy(t->owner_label, lb, sizeof lb);
    return 1;
}

static int set_po(v2s_track *t, uint64_t from, uint64_t to, uint8_t status)
{
    uint8_t i;
    for (i = 0; i < t->npo; i++)
        if (t->po[i].from == from && t->po[i].to == to) {
            if (t->po[i].status == status)
                return 0;
            t->po[i].status = status;
            return 1;
        }
    if (status != V2_PO_PENDING)
        return 0; /* nothing to answer */
    if (t->npo == V2_MAX_POINTOUTS) {
        memmove(&t->po[0], &t->po[1], sizeof t->po[0] * (V2_MAX_POINTOUTS - 1u));
        t->npo--;
    }
    t->po[t->npo].from = from;
    t->po[t->npo].to = to;
    t->po[t->npo].status = status;
    t->npo++;
    return 1;
}

static int drop_po(v2s_track *t, uint64_t from, uint64_t to)
{
    uint8_t i;
    for (i = 0; i < t->npo; i++)
        if (t->po[i].from == from && t->po[i].to == to) {
            memmove(&t->po[i], &t->po[i + 1u], sizeof t->po[0] * (size_t)(t->npo - i - 1u));
            t->npo--;
            return 1;
        }
    return 0;
}

/* The track of a target that is an aircraft seen here (created if new). */
static v2s_track *track_for(v2srv *v, uint64_t target)
{
    v2s_track *t;
    if (target == 0)
        return NULL;
    if ((t = get(v, target)) != NULL)
        return t;
    if (!is_pilot(v, target))
        return NULL;
    return create(v, target);
}

static slice arg0(const v2_atc_data *a) { return a->argc > 0 ? a->argv[0] : slice_cstr(""); }

/* ---- what controllers do ------------------------------------------------------------------ */

void v2s_track_msg(v2srv *v, uint64_t from, const v2_msg *m)
{
    v2s_track *t = NULL;
    int ch = 0;
    uint64_t tg = m->type == V2_MSG_HANDOFF   ? m->u.handoff.target
                  : m->type == V2_MSG_ATC_DATA ? m->u.atc_data.target
                  : m->type == V2_MSG_POINTOUT ? m->u.pointout.target
                                               : 0;
    v2s_track_info before, after;
    (void)v2s_track_view(v, tg, &before);
    switch (m->type) {
    case V2_MSG_HANDOFF: {
        const v2_handoff *h = &m->u.handoff;
        if ((t = track_for(v, h->target)) == NULL)
            return;
        switch (h->op) {
        case V2_HANDOFF_REQUEST:
            if (t->owner == 0)
                ch |= set_owner(v, t, from);
            if (t->handoff_to != h->to) {
                t->handoff_to = h->to;
                ch = 1;
            }
            break;
        case V2_HANDOFF_ACCEPT:
            /* from accepts what to offered */
            ch |= set_owner(v, t, from);
            if (t->handoff_to != 0) {
                t->handoff_to = 0;
                ch = 1;
            }
            break;
        default: /* refuse, cancel */
            if (t->handoff_to != 0) {
                t->handoff_to = 0;
                ch = 1;
            }
            break;
        }
        break;
    }
    case V2_MSG_POINTOUT:
        if ((t = track_for(v, m->u.pointout.target)) == NULL || m->u.pointout.to == 0)
            return;
        ch = set_po(t, from, m->u.pointout.to, V2_PO_PENDING);
        break;
    case V2_MSG_ATC_DATA: {
        const v2_atc_data *a = &m->u.atc_data;
        uint64_t peer = a->to.kind == V2_DEST_SESSION ? a->to.session : 0;
        if (a->target == 0)
            return;
        if (a->op == V2_ATC_WHO_HAS || a->op == V2_ATC_ESTIMATE || a->op == V2_ATC_PUSH_DEP || a->op == V2_ATC_STRIP)
            return; /* nothing kept */
        if (a->op == V2_ATC_DROP_TRACK) {
            /* Only the owner drops; a track nobody has needs no entry. */
            if ((t = get(v, a->target)) == NULL || t->owner != from)
                return;
            ch = set_owner(v, t, 0);
            if (t->handoff_to != 0) {
                t->handoff_to = 0;
                ch = 1;
            }
            break;
        }
        if ((t = track_for(v, a->target)) == NULL)
            return;
        switch (a->op) {
        case V2_ATC_I_HAVE:
        case V2_ATC_INIT_TRACK:
        case V2_ATC_TRACK_ACCEPTED:
            ch = set_owner(v, t, from);
            if (t->handoff_to != 0) {
                t->handoff_to = 0;
                ch = 1;
            }
            break;
        case V2_ATC_TEMP_ALT: ch = set_u32(&t->temp_alt, alt_of(arg0(a))); break;
        case V2_ATC_FINAL_ALT: ch = set_u32(&t->final_alt, alt_of(arg0(a))); break;
        case V2_ATC_BEACON: {
            uint16_t c = code_of(arg0(a));
            uint64_t by = c <= 07777u ? from : 0;
            ch = t->beacon != c || t->beacon_by != by;
            t->beacon = c;
            t->beacon_by = by;
            break;
        }
        case V2_ATC_SCRATCHPAD: ch = set_str(t->sp, sizeof t->sp, arg0(a)); break;
        case V2_ATC_SCRATCHPAD2: ch = set_str(t->sp2, sizeof t->sp2, arg0(a)); break;
        case V2_ATC_VOICE_TYPE: ch = set_str(t->voice, sizeof t->voice, arg0(a)); break;
        case V2_ATC_GLOBAL_DATA: ch = set_str(t->gd, sizeof t->gd, arg0(a)); break;
        case V2_ATC_POINTOUT_ACCEPT: ch = peer ? set_po(t, peer, from, V2_PO_ACCEPTED) : 0; break;
        case V2_ATC_POINTOUT_REJECT: ch = peer ? set_po(t, peer, from, V2_PO_REJECTED) : 0; break;
        case V2_ATC_POINTOUT_RECALL: ch = peer ? drop_po(t, from, peer) : 0; break;
        default: break;
        }
        break;
    }
    default:
        return;
    }
    if (t == NULL)
        return;
    if (ch) {
        /* Deliver the accompanying records first, so the first TRACK
         * showing the new owner also shows its completed handoff. */
        (void)v2s_track_view(v, tg, &after);
        v2s_auto_track(v, tg, from, &before, &after);
        changed(v, t, from);
    } else if (empty(t)) {
        destroy(v, t); /* created for nothing */
    }
}

/* ---- plaintext controllers (the FSD server's atc hook) ------------------------------------- */

static int r_fsd_session(void *user, slice callsign, uint64_t *session)
{
    v2srv *v = user;
    return fsd_id_of(v->fsd, callsign, session);
}

static int r_fsd_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    v2srv *v = user;
    return fsd_callsign_of(v->fsd, session, out, cap);
}

void v2s_track_fsd_line(v2srv *v, uint64_t from, slice line)
{
    v2_resolver r;
    v2_fsdmap map;
    v2_fsd_result res;
    if (v->fsd == NULL || !v2s_is_fsd(v, from))
        return;
    memset(&r, 0, sizeof r);
    r.user = v;
    r.to_session = r_fsd_session;
    r.to_callsign = r_fsd_callsign;
    r.self = from;
    v2_fsdmap_init(&map, &r, NULL);
    if (v2_fsd_to_v2(&map, line, &res) != V2_FSD_MSG)
        return;
    v2s_track_msg(v, from, &res.msg);
}

/* ---- transponder codes ----------------------------------------------------------------- */

/* Codes nobody is given: no discrete meaning (0000, 1200, 2000, 7000) and
 * the emergencies. */
static int reserved_code(unsigned c)
{
    return c == 0u || c == 01200u || c == 02000u || c == 07000u || c == 07500u || c == 07600u || c == 07700u ||
           c == 07777u;
}

/* A code is busy if another aircraft holds it in its plan, is assigned
 * it in its track, or squawks it. Prefer the current code in these banks. */
static uint16_t busy_codes(v2srv *v, uint64_t target, unsigned char used[4096 / 8])
{
    char label[V2_LABEL_MAX + 1];
    uint32_t i, cap = world_cap(v->wd);
    size_t j;
    uint16_t held;
    v2s_label_of(v, target, label, sizeof label);
    held = v2s_auto_codes_held(v, label, used);
    for (j = 0; j < v->tracks.cap; j++) {
        v2s_track *x = at(v, j);
        if (x != NULL && x->target != target && x->beacon <= 07777u)
            used[x->beacon >> 3] = (unsigned char)(used[x->beacon >> 3] | (1u << (x->beacon & 7u)));
    }
    for (i = 0; i < cap; i++) {
        world_ent *e = world_get(v->wd, i);
        const v2_motion *mo;
        if (e == NULL || e->session == target || e->info.kind == V2_ROLE_ATC || (mo = world_latest(v->wd, i)) == NULL)
            continue;
        if (mo->disc.xpdr_code <= 07777u)
            used[mo->disc.xpdr_code >> 3] =
                (unsigned char)(used[mo->disc.xpdr_code >> 3] | (1u << (mo->disc.xpdr_code & 7u)));
    }
    return held;
}

static uint16_t code_pick(v2srv *v, const v2_code_range *r, size_t n, uint64_t target, uint16_t current,
                          const unsigned char *also_busy)
{
    unsigned char used[4096 / 8];
    uint16_t held = busy_codes(v, target, used);
    size_t k;
    if (current == V2_CODE_NONE)
        current = held;
    if (also_busy)
        for (k = 0; k < sizeof used; k++)
            used[k] |= also_busy[k];
    if (current <= 07777u && !(used[current >> 3] & (1u << (current & 7u))))
        for (k = 0; k < n; k++)
            if (current >= r[k].first && current <= r[k].last)
                return current;
    for (k = 0; k < n; k++) {
        unsigned c;
        for (c = r[k].first; c <= r[k].last && c <= 07777u; c++)
            if (!reserved_code(c) && !(used[c >> 3] & (1u << (c & 7u))))
                return (uint16_t)c;
    }
    return V2_CODE_NONE;
}

uint16_t v2s_code_pick(v2srv *v, const v2_code_range *r, size_t n, uint64_t target, uint16_t current)
{
    return code_pick(v, r, n, target, current, NULL);
}

/* A code for a kept plan is picked and reserved together by the ARTCC's
 * lease holder. The requester and holder may see different squawks. */
uint16_t v2s_track_code_issue(v2srv *v, const v2srv_plan_code *request)
{
    const v2_code_request *q = &request->q;
    const char *label = v2s_aplan_label(v, q->target);
    uint16_t code;
    if (!label || v2s_unix_ms(v) >= request->deadline_ms)
        return V2_CODE_NONE;
    code = code_pick(v, q->r, q->nranges, q->target, V2_CODE_NONE, request->busy);
    if (code == V2_CODE_NONE ||
        v2s_auto_plan_code(v, request->artcc, request->by, request->callsign, label, code) != 0)
        return V2_CODE_NONE;
    v->st.codes_assigned++;
    return code;
}

/* Correlate by a server sequence: the client can reuse its request id.
 * Retire on timeout even if the other edge disconnected or is older. */
typedef struct v2s_code_wait {
    struct v2s_code_wait *next;
    uint64_t by, target;
    uint32_t seq, req_id;
    long long due_ms;
} v2s_code_wait;

static int ask_holder(v2s_sess *s, uint16_t holder, v2srv_plan_code *request)
{
    v2srv *v = s->srv;
    v2s_code_wait *w;
    if (!v->cfg.hooks.plan_code || v->ncode_wait >= 4096 || (w = malloc(sizeof *w)) == NULL)
        return -1;
    w->by = s->id;
    w->target = request->q.target;
    w->req_id = request->q.req_id;
    if (++v->code_seq == 0)
        v->code_seq++;
    w->seq = request->q.req_id = v->code_seq;
    w->due_ms = v2s_wall_ms(v) + 5000;
    (void)busy_codes(v, w->target, request->busy);
    if (v->cfg.hooks.plan_code(v->cfg.hooks.ud, holder, request) != 0) {
        free(w);
        return -1;
    }
    w->next = v->code_wait;
    v->code_wait = w;
    v->ncode_wait++;
    return 0;
}

static void answer_code(v2srv *v, v2s_code_wait **at_wait, uint16_t code)
{
    v2s_code_wait *w = *at_wait;
    v2s_sess *s = v2s_find(v, w->by);
    *at_wait = w->next;
    v->ncode_wait--;
    if (s && v2s_online(s)) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_CODE_RESULT);
        m.u.code_result.req_id = w->req_id;
        m.u.code_result.target = w->target;
        m.u.code_result.code = code;
        (void)v2s_send(s, &m);
    }
    free(w);
}

void v2s_track_code_result(v2s_sess *s, const v2_code_result *result)
{
    v2s_code_wait **p;
    for (p = &s->srv->code_wait; *p; p = &(*p)->next)
        if ((*p)->by == s->id && (*p)->seq == result->req_id && (*p)->target == result->target) {
            answer_code(s->srv, p, result->code);
            return;
        }
}

void v2s_track_code_request(v2s_sess *s, const v2_code_request *q)
{
    v2srv *v = s->srv;
    uint16_t code = V2_CODE_NONE;
    v2s_track *t = track_for(v, q->target);
    const char *label = t == NULL ? v2s_aplan_label(v, q->target) : NULL;
    v2_msg m;
    if (t != NULL)
        code = v2s_code_pick(v, q->r, q->nranges, q->target, t->beacon);
    if (label != NULL) {
        uint16_t holder;
        const char *artcc = v2s_auto_code_artcc(v, s->id, label, &holder);
        if (artcc != NULL) {
            v2srv_plan_code request;
            memset(&request, 0, sizeof request);
            request.by = s->id;
            request.q = *q;
            request.deadline_ms = v2s_unix_ms(v) + 4000;
            copy_text(request.artcc, sizeof request.artcc, slice_cstr(artcc));
            copy_text(request.callsign, sizeof request.callsign, slice_cstr(s->label));
            if (!holder)
                code = v2s_track_code_issue(v, &request);
            else if (ask_holder(s, holder, &request) == 0)
                return;
        }
    }
    v2_msg_init(&m, V2_MSG_CODE_RESULT);
    m.u.code_result.req_id = q->req_id;
    m.u.code_result.target = q->target;
    m.u.code_result.code = code;
    (void)v2s_send(s, &m);
    if (code == V2_CODE_NONE) {
        if (t != NULL && empty(t))
            destroy(v, t);
        return;
    }
    if (t == NULL)
        return;
    v->st.codes_assigned++;
    if (t->beacon != code || t->beacon_by != s->id) {
        char txt[5];
        v2_msg a;
        t->beacon = code;
        t->beacon_by = s->id;
        changed(v, t, s->id);
        /* Everyone else learns it as the requester's BC. */
        txt[0] = (char)('0' + (code >> 9 & 7u));
        txt[1] = (char)('0' + (code >> 6 & 7u));
        txt[2] = (char)('0' + (code >> 3 & 7u));
        txt[3] = (char)('0' + (code & 7u));
        txt[4] = '\0';
        v2_msg_init(&a, V2_MSG_ATC_DATA);
        a.u.atc_data.from = s->id;
        a.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        a.u.atc_data.op = V2_ATC_BEACON;
        a.u.atc_data.target = q->target;
        a.u.atc_data.argc = 1;
        a.u.atc_data.argv[0] = slice_make(txt, 4);
        v2s_route_atc_data(s, &a);
    }
}

/* ---- the server acting for a controller --------------------------------------------------------- */

int v2s_track_set_beacon(v2srv *v, uint64_t target, uint16_t code, uint64_t by)
{
    v2s_track *t;
    char txt[5];
    if (code > 07777u)
        return -1;
    txt[0] = (char)('0' + (code >> 9 & 7u));
    txt[1] = (char)('0' + (code >> 6 & 7u));
    txt[2] = (char)('0' + (code >> 3 & 7u));
    txt[3] = (char)('0' + (code & 7u));
    txt[4] = '\0';
    /* as whoever assigned it, if they are online: everyone learns it as their BC */
    if (by != 0 && v2s_atc_as(v, by, V2_ATC_BEACON, target, txt) == 0)
        return 0;
    if ((t = track_for(v, target)) == NULL)
        return -1;
    if (t->beacon == code)
        return 0;
    t->beacon = code;
    t->beacon_by = by;
    changed(v, t, 0);
    return 0;
}

int v2s_track_view(v2srv *v, uint64_t target, v2s_track_info *out)
{
    const v2s_track *t = get(v, target);
    memset(out, 0, sizeof *out);
    out->beacon = V2_CODE_NONE;
    if (t == NULL)
        return 0;
    out->writer = t->writer;
    out->owner = t->owner;
    v2s_strcpy(out->owner_label, sizeof out->owner_label, t->owner_label);
    out->handoff_to = t->handoff_to;
    out->temp_alt = t->temp_alt;
    out->final_alt = t->final_alt;
    out->beacon = t->beacon;
    out->beacon_by = t->beacon_by;
    v2s_strcpy(out->voice, sizeof out->voice, t->voice);
    v2s_strcpy(out->sp, sizeof out->sp, t->sp);
    v2s_strcpy(out->sp2, sizeof out->sp2, t->sp2);
    return 1;
}

int v2s_sees_target(v2srv *v, v2s_sess *s, uint64_t target)
{
    uint32_t tslot = slot_of(v, target);
    return tslot != WORLD_NONE && sees(v, s, tslot);
}

/* Controllers here (but from) that see the target get an ATC_DATA. */
void v2s_atc_deliver_seeing(v2srv *v, const v2_msg *m)
{
    uint32_t tslot = slot_of(v, m->u.atc_data.target);
    v2s_sess *s;
    if (tslot == WORLD_NONE)
        return;
    for (s = v->all; s; s = s->all_next)
        if (s->id != m->u.atc_data.from && v2s_online(s) && s->role != V2_ROLE_PILOT && sees(v, s, tslot))
            (void)v2s_send(s, m);
}

int v2s_atc_as(v2srv *v, uint64_t from, uint8_t op, uint64_t target, const char *text)
{
    v2s_sess *s = v2s_find(v, from);
    v2_msg m;
    if (from == 0 || target == 0)
        return -1;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.from = from;
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = op;
    m.u.atc_data.target = target;
    if (text != NULL) {
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr(text);
    }
    if (s != NULL) {
        /* a v2 controller here: as if it sent it */
        if (!v2s_online(s) || s->role == V2_ROLE_PILOT)
            return -1;
        v2s_track_msg(v, from, &m);
        v2s_atc_deliver_seeing(v, &m);
        v2s_remote_all(v, V2SRV_TO_ATC, &m);
        v2s_bridge_send(s, &m);
        (void)v2s_send(s, &m); /* it did not send it: it is told too */
        return 0;
    }
    if (v->fsd != NULL && v2s_is_fsd(v, from)) {
        /* a plaintext controller: the line it would have sent, through the
         * FSD server, which relays it and keeps the track (hooks.atc) */
        v2_resolver r;
        v2_fsdmap map;
        int rc;
        v2s_fsd_resolver(v, &r);
        r.self = from;
        v2_fsdmap_init(&map, &r, &v->vb);
        buf_reset(&v->lb);
        rc = v2_fsd_from_v2(&map, &m, &v->lb);
        if (rc != 1 || v->lb.err)
            return -1;
        while (v->lb.len > 0 && (v->lb.p[v->lb.len - 1u] == '\n' || v->lb.p[v->lb.len - 1u] == '\r'))
            v->lb.len--;
        return fsd_input_as(v->fsd, from, slice_make(v->lb.p, v->lb.len));
    }
    if (v->cfg.hooks.broadcast != NULL && v->cfg.hooks.remote_slot != NULL &&
        v->cfg.hooks.remote_slot(v->cfg.hooks.ud, from) != WORLD_NONE) {
        /* a controller on another edge: the track here (and from here to
         * every edge), the message to whoever sees the target anywhere */
        v2s_track_msg(v, from, &m);
        v2s_atc_deliver_seeing(v, &m);
        v2s_remote_all(v, V2SRV_TO_ATC, &m);
        return 0;
    }
    return -1;
}

/* ---- views, sessions coming and going --------------------------------------------------------- */

void v2s_track_bound(v2s_sess *obs, uint64_t target)
{
    v2s_track *t;
    v2_msg m;
    if (!wants_tracks(obs) || (t = get(obs->srv, target)) == NULL)
        return;
    to_msg(t, &m);
    m.u.track.flags = V2_TRACK_SNAPSHOT;
    (void)v2s_send(obs, &m);
}

void v2s_track_session_up(v2srv *v, uint64_t id)
{
    size_t i;
    for (i = 0; i < v->ndeps; i++)
        if (v->deps[i].id == id) {
            v->deps[i] = v->deps[--v->ndeps];
            return;
        }
}

static void departed(v2srv *v, uint64_t id);

void v2s_track_session_down(v2srv *v, uint64_t id, int may_resume)
{
    if (may_resume) {
        if (v->ndeps == v->capdeps) {
            size_t nc = v->capdeps ? v->capdeps * 2u : 16u;
            struct v2s_departure *d = realloc(v->deps, nc * sizeof *d);
            if (d != NULL) {
                v->deps = d;
                v->capdeps = nc;
            }
        }
        if (v->ndeps < v->capdeps) {
            v->deps[v->ndeps].id = id;
            v->deps[v->ndeps].until = v2s_wall_ms(v) + hold_ms(v);
            v->ndeps++;
            return;
        }
    }
    departed(v, id);
}

/* id is gone for good: its track ends (everywhere), and tracks it owned,
 * handoffs offered to it and its point-outs are let go. */
static void departed(v2srv *v, uint64_t id)
{
    size_t j;
    v2s_facdata_departed(v, id);
    v2s_fp_withdrawn(v, id, NULL, 1); /* its plan is no longer anyone's */
    for (j = 0; j < v->tracks.cap; j++) {
        v2s_track *t = at(v, j);
        int ch = 0;
        uint8_t i;
        if (t == NULL)
            continue;
        if (t->target == id) {
            t->revision++;
            t->writer = 0;
            to_edges(v, t, V2_TRACK_GONE);
            destroy(v, t);
            continue;
        }
        if (t->owner == id) {
            ch |= set_owner(v, t, 0);
            if (t->handoff_to != 0) {
                t->handoff_to = 0;
                ch = 1;
            }
        }
        if (t->handoff_to == id) {
            t->handoff_to = 0;
            ch = 1;
        }
        for (i = 0; i < t->npo;) {
            if (t->po[i].from == id || t->po[i].to == id)
                ch |= drop_po(t, t->po[i].from, t->po[i].to);
            else
                i++;
        }
        if (ch)
            changed(v, t, 0);
    }
}

void v2s_track_housekeep(v2srv *v)
{
    long long now = v2s_wall_ms(v);
    size_t i, j;
    v2s_code_wait **p = &v->code_wait;
    while (*p) {
        if (now >= (*p)->due_ms)
            answer_code(v, p, V2_CODE_NONE);
        else
            p = &(*p)->next;
    }
    for (i = 0; i < v->ndeps;) {
        uint64_t id = v->deps[i].id;
        if (now < v->deps[i].until) {
            i++;
            continue;
        }
        v->deps[i] = v->deps[--v->ndeps];
        /* Back here, or resumed on another edge (that edge decides when
         * it is gone): not gone. */
        if (!is_home(v, id) && !(v->cfg.hooks.elsewhere && v->cfg.hooks.elsewhere(v->cfg.hooks.ud, id)))
            departed(v, id);
    }
    if (v->cfg.hooks.broadcast == NULL)
        return;
    for (j = 0; j < v->tracks.cap; j++) {
        v2s_track *t = at(v, j);
        if (t != NULL && is_home(v, t->target) && now >= t->refresh_ms)
            to_edges(v, t, 0);
    }
}

/* ---- other edges ---------------------------------------------------------------------- */

void v2s_track_remote(v2srv *v, const v2_track *k)
{
    v2s_track *t = get(v, k->target);
    v2s_track_info before, after;
    if (t != NULL && (k->revision < t->revision || (k->revision == t->revision && k->writer <= t->writer)))
        return; /* not newer */
    if (k->flags & V2_TRACK_GONE) {
        if (t != NULL && !is_home(v, k->target))
            destroy(v, t);
        return;
    }
    if (t == NULL && (t = create(v, k->target)) == NULL)
        return;
    (void)v2s_track_view(v, k->target, &before);
    t->revision = k->revision;
    t->writer = k->writer;
    t->owner = k->owner;
    copy_text(t->owner_label, sizeof t->owner_label, k->owner_label);
    t->handoff_to = k->handoff_to;
    t->temp_alt = k->temp_alt;
    t->final_alt = k->final_alt;
    t->beacon = k->beacon;
    t->beacon_by = k->beacon_by; /* 0 from an edge that predates it */
    copy_text(t->voice, sizeof t->voice, k->voice);
    copy_text(t->sp, sizeof t->sp, k->scratchpad);
    copy_text(t->sp2, sizeof t->sp2, k->scratchpad2);
    copy_text(t->gd, sizeof t->gd, k->global_data);
    t->npo = k->npo <= V2_MAX_POINTOUTS ? k->npo : V2_MAX_POINTOUTS;
    memcpy(t->po, k->po, sizeof t->po);
    (void)v2s_track_view(v, k->target, &after);
    v2s_auto_track(v, k->target, k->writer, &before, &after);
    deliver(v, t);
    if (empty(t))
        destroy(v, t);
}

/* ---- lifecycle ----------------------------------------------------------------------- */

size_t v2s_track_count(const v2srv *v) { return v->tracks.n; }

void v2s_track_free(v2srv *v)
{
    size_t j;
    for (j = 0; j < v->tracks.cap; j++)
        free(at(v, j));
    v2s_idmap_free(&v->tracks);
    while (v->code_wait) {
        v2s_code_wait *w = v->code_wait;
        v->code_wait = w->next;
        free(w);
    }
    v->ncode_wait = 0;
    free(v->deps);
    v->deps = NULL;
    v->ndeps = v->capdeps = 0;
}
