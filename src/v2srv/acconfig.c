/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft configuration (lights, gear, flaps, spoilers, engines) between
 * plaintext FSD pilots, who send it as JSON (ACC client queries), and v2,
 * where it is part of an aircraft's motion state. Rules:
 * docs/protocol-v2.md, "Aircraft configuration".
 *
 * FSD to v2: every configuration a plaintext pilot sends anyone is read on
 * its way past (FSD relays the line as always) and put into the pilot's
 * motion state. As between FSD clients, changes count only once a whole
 * configuration has come; until then the server asks for it, in its own
 * name, a few times.
 *
 * v2 to FSD: the server speaks for a v2 pilot (and for demo aircraft): it
 * answers requests for the configuration and for the capabilities that tell
 * FSD clients to ask, and sends changes to whoever is in range. The v2
 * client hears nothing of it. One that does not set
 * V2_CAP_AIRCRAFT_CONFIG gets the queries and answers them itself.
 *
 * The hooks here run inside the FSD server's handling and must not call it,
 * so what is to be sent waits in v->acc until the tick. */
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "text/server.h"
#include "v2srv/internal.h"

#define CHANGE_MS 2000u /* at most one line of changes per aircraft in this time */
#define TELL_MS 3000u   /* how long a plaintext pilot's change waits for its sender filter */
#define ASKS 4u

/* Ask again after this long, if no answer came. */
static const uint32_t ask_again_ms[ASKS] = {10000u, 60000u, 300000u, 300000u};

enum { DO_CONFIG = 1, DO_CAPS = 2, DO_ASK = 3, DO_TELL = 4 };

/* Remember to do it at the next tick, once however often it is asked for. */
static int later(v2srv *v, uint8_t what, uint64_t id, slice to)
{
    v2s_acc_job *j;
    unsigned i;
    if (to.n > sizeof j->to)
        return -1;
    for (i = 0; i < v->nacc; i++) {
        j = &v->acc[i];
        if (j->id == id && j->what == what && j->nto == to.n && memcmp(j->to, to.p, to.n) == 0)
            return 0;
    }
    if (v->nacc == V2S_ACC_JOBS)
        return -1;
    j = &v->acc[v->nacc++];
    j->id = id;
    j->what = what;
    j->nto = (uint8_t)to.n;
    if (to.n > 0)
        memcpy(j->to, to.p, to.n);
    return 0;
}

/* ---- FSD to v2 ---------------------------------------------------------------- */

/* Put what is known of c's configuration into its truth. */
void v2s_acc_apply(v2s_fsdc *c)
{
    if (c->acc_known)
        v2_acc_to_discrete(&c->acc, &c->truth.disc);
    else if (c->truth.flags & V2_MF_ON_GROUND)
        c->truth.disc.config = V2_CFG_GEAR_DOWN; /* it does not lie on its belly */
    else
        c->truth.disc.config = 0;
}

void v2s_acc_client(v2srv *v, v2s_fsdc *c, slice json)
{
    v2_acc a = c->acc;
    int rc = v2_acc_read(json, &a);
    if (rc != V2_ACC_FULL && !(rc == V2_ACC_CHANGE && c->acc_known)) {
        if (rc < 0)
            log_debug(TE(server_v2_log_bad_aircraft_config), (unsigned long long)c->id);
        return;
    }
    c->acc = a;
    c->acc_known = 1;
    v2s_acc_apply(c);
    c->acc_until = v->now_ms + TELL_MS;
    (void)later(v, DO_TELL, c->id, slice_make(NULL, 0));
}

void v2s_acc_want(v2srv *v, v2s_fsdc *c, const world_ent *e)
{
    if (c->acc_known || c->acc_asks >= ASKS || (c->acc_asks > 0 && v2_time_diff(v->now_ms, c->acc_next) < 0))
        return;
    if (v->nonline == 0 && e->ext_tier == V2_TIER_NOBODY && !e->ext_atc)
        return; /* no v2 client here, and none elsewhere sees it */
    if (later(v, DO_ASK, c->id, slice_make(NULL, 0)) != 0)
        return;
    c->acc_next = v->now_ms + ask_again_ms[c->acc_asks++];
}

/* ---- v2 to FSD ---------------------------------------------------------------- */

int v2s_acc_query(v2srv *v, uint64_t id, slice line)
{
    fsd_packet p;
    slice from, to, type;
    if (fsd_type_of(line) != FSD_CLIENT_QUERY || fsd_parse(line, &p) != 0)
        return 0;
    from = fsd_field(&p, 0);
    to = fsd_field(&p, 1);
    type = fsd_field(&p, 2);
    if (slice_eq_cstr(type, "CAPS")) {
        if (to.n > 0 && to.p[0] != '@' && to.p[0] != '*')
            (void)later(v, DO_CAPS, id, from);
        return 1;
    }
    if (!slice_eq_cstr(type, "ACC"))
        return 0;
    /* Its configuration came by in v2s_acc_client; only a request, and only
     * one to this aircraft alone, is for us. */
    if (p.nf > 3 && to.n > 0 && to.p[0] != '@' && to.p[0] != '*') {
        v2_acc none;
        const char *json = fsd_field(&p, 3).p;
        memset(&none, 0, sizeof none);
        if (v2_acc_read(slice_make(json, (size_t)(p.line.p + p.line.n - json)), &none) == V2_ACC_REQUEST)
            (void)later(v, DO_CONFIG, id, from);
    }
    return 1;
}

static void put_query(buf *b, const char *kind, const fsd_peer *peer, slice to, const char *type)
{
    buf_reset(b);
    buf_puts(b, kind);
    buf_puts(b, fsd_peer_alias(peer));
    buf_putc(b, ':');
    buf_put(b, to.p, to.n);
    buf_putc(b, ':');
    buf_puts(b, type);
    buf_putc(b, ':');
}

static void send_line(v2srv *v, fsd_peer *peer)
{
    if (!v->lb.err)
        v2s_bridge_lines(peer, v->lb.p, v->lb.len);
}

static void answer(v2srv *v, const v2s_acc_job *j)
{
    fsd_peer *peer = NULL;
    uint32_t slot = WORLD_NONE;
    v2s_sess *s = v2s_find(v, j->id);
    slice to = slice_make(j->to, j->nto);
    if (s != NULL && s->state == VS_ONLINE) {
        peer = s->peer;
        slot = s->slot;
    } else if (s == NULL) {
        peer = v2s_demo_peer(v, j->id, &slot);
    }
    if (peer == NULL)
        return;
    if (j->what == DO_CAPS) {
        put_query(&v->lb, "$CR", peer, to, "CAPS");
        buf_puts(&v->lb, "VERSION=1:ATCINFO=1:MODELDESC=1:ACCONFIG=1:VISUPDATE=1");
    } else {
        const v2_motion *m = slot != WORLD_NONE ? world_latest(v->wd, slot) : NULL;
        v2_acc a;
        if (m == NULL)
            return; /* nobody has seen it yet; all of it goes out with its first state */
        v2_acc_from_motion(m, &a);
        put_query(&v->lb, "$CQ", peer, to, "ACC");
        (void)v2_acc_write(&v->lb, &a, NULL);
    }
    send_line(v, peer);
}

/* What changed on a v2 aircraft, to the plaintext clients in range. */
static void changes(v2srv *v, v2s_sess *s)
{
    const v2_motion *m;
    v2_acc a;
    if (s->state != VS_ONLINE || s->role != V2_ROLE_PILOT || s->peer == NULL || s->slot == WORLD_NONE ||
        !(s->client_caps & V2_CAP_AIRCRAFT_CONFIG))
        return;
    if (s->acc_told && v2_time_diff(v->now_ms, s->acc_next) < 0)
        return;
    if ((m = world_latest(v->wd, s->slot)) == NULL)
        return;
    v2_acc_from_motion(m, &a);
    put_query(&v->lb, "$CQ", s->peer, slice_cstr("@94836"), "ACC");
    if (v2_acc_write(&v->lb, &a, s->acc_told ? &s->acc_sent : NULL) == 0)
        return;
    s->acc_sent = a;
    s->acc_told = 1;
    s->acc_next = v->now_ms + CHANGE_MS;
    send_line(v, s->peer);
}

void v2s_acc_step(v2srv *v)
{
    unsigned i, keep = 0, n = v->nacc;
    v2s_sess *s;
    if (v->fsd == NULL)
        return;
    /* What a line sent here brings about (nothing does today) is appended
     * and waits for the next tick, behind what stays. */
    for (i = 0; i < n; i++) {
        const v2s_acc_job j = v->acc[i];
        if (j.what == DO_ASK) {
            fsd_ask_config(v->fsd, j.id);
        } else if (j.what == DO_TELL) {
            v2s_fsdc *c = v2s_idmap_get(&v->fsdc, j.id);
            if (c != NULL && !v2s_bridge_client_now(v, c) && v2_time_diff(v->now_ms, c->acc_until) < 0)
                v->acc[keep++] = j;
        } else {
            answer(v, &j);
        }
    }
    memmove(v->acc + keep, v->acc + n, (v->nacc - n) * sizeof v->acc[0]);
    v->nacc -= n - keep;
    if (fsd_real_online(v->fsd) == 0) {
        /* Whoever comes next gets all of it. */
        for (s = v->all; s; s = s->all_next)
            s->acc_told = 0;
        return;
    }
    for (s = v->all; s; s = s->all_next)
        changes(v, s);
}
