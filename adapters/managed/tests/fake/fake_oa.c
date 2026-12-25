/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* TEST ONLY: a stand-in for the adapter library, built from the same header, for the tests of the
 * .NET binding. It gives back what it was given, field by field, so that a field the binding puts in
 * the wrong place shows. No network, no threads of its own: wake runs on the caller's thread. */
#define OA_BUILD_DLL
#include "../../../../src/adapter/adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_ONE 7u /* the aircraft that is always there */

typedef struct node {
    struct node *next;
    oa_event ev;
    oa_plan plan;
    char *strings[64]; /* freed when the event is done with */
    int nstr;
} node;

struct oa {
    oa_config cfg;
    char seen[1024]; /* what oa_new and oa_connect got */
    node *head, **tail, *out;
    oa_own own;
    int state, holding;
};

static int live; /* sessions not freed */

OA_API int fake_live(void);
OA_API void fake_burst(oa *k, int n);
OA_API const char *fake_seen(oa *k);

static char *dup_str(const char *s)
{
    char *d;
    size_t n;
    if (!s)
        return NULL;
    n = strlen(s) + 1;
    d = malloc(n);
    if (!d)
        exit(9);
    memcpy(d, s, n);
    return d;
}

static node *add(oa *k, int type)
{
    node *n = calloc(1, sizeof *n);
    if (!n)
        exit(9);
    n->ev.size = sizeof n->ev;
    n->ev.type = type;
    n->ev.text = "";
    *k->tail = n;
    k->tail = &n->next;
    return n;
}

static void wake(oa *k)
{
    if (k->cfg.wake)
        k->cfg.wake(k->cfg.ud);
}

/* A copy that the event owns; never NULL. */
static const char *keep(node *n, const char *s)
{
    n->strings[n->nstr] = dup_str(s ? s : "");
    return n->strings[n->nstr++];
}

static void done(node *n)
{
    int i;
    if (!n)
        return;
    for (i = 0; i < n->nstr; i++) {
        memset(n->strings[i], '#', strlen(n->strings[i])); /* a pointer kept too long shows */
        free(n->strings[i]);
    }
    free(n);
}

static void peer(oa_peer *p, uint64_t id)
{
    memset(p, 0, sizeof *p);
    p->session = id;
    p->cid = 1000 + (uint32_t)id;
    p->sim_type = 25;
    p->kind = id % 2 ? OA_PILOT : OA_ATC;
    p->rating = 3;
    p->verified = id % 2 ? 0 : 1;
    snprintf(p->callsign, sizeof p->callsign, "PEER%u", (unsigned)id);
    snprintf(p->label, sizeof p->label, "LABEL%u", (unsigned)id);
    snprintf(p->aircraft, sizeof p->aircraft, "%s", id % 2 ? "A320" : "");
    memset(p->real_name, 'n', sizeof p->real_name); /* full: no terminating zero */
}

void (oa_config_init)(oa_config *cfg)
{
    cfg->size = cfg->abi = 0; /* the adapter's, as in the real library */
    cfg->p2p = OA_P2P_UNSET;
    cfg->hold_s = 60;
    cfg->log_level = OA_LOG_INFO;
}

oa *oa_new(const oa_config *cfg, char *err, size_t err_cap)
{
    oa *k;
    if (cfg->abi != OA_ABI) {
        snprintf(err, err_cap, "ABI %u, not %u", (unsigned)cfg->abi, (unsigned)OA_ABI);
        return NULL;
    }
    if (cfg->size != sizeof *cfg || !cfg->join_link || strncmp(cfg->join_link, "openfsd://", 10)) {
        snprintf(err, err_cap, "bad join link: %s", cfg->join_link ? cfg->join_link : "(null)");
        return NULL;
    }
    k = calloc(1, sizeof *k);
    if (!k)
        return NULL;
    k->cfg = *cfg;
    k->tail = &k->head;
    snprintf(k->seen, sizeof k->seen, "%s|%s|%s|%s|%d|%d|%u|%d", cfg->join_link, cfg->state_dir ? cfg->state_dir : "-",
             cfg->client_name ? cfg->client_name : "-", cfg->p2p_group ? cfg->p2p_group : "-", (int)cfg->p2p,
             (int)cfg->hold_s, (unsigned)cfg->position_ms, (int)cfg->log_level);
    live++;
    if (k->cfg.log)
        k->cfg.log(k->cfg.ud, OA_LOG_WARN, "a line from the library: \xc3\xa9");
    return k;
}

void oa_free(oa *k)
{
    node *n, *next;
    if (!k)
        return;
    if (k->cfg.log)
        k->cfg.log(k->cfg.ud, OA_LOG_DEBUG, "logging off");
    for (n = k->head; n; n = next) {
        next = n->next;
        done(n);
    }
    done(k->out);
    free(k);
    live--;
}

int fake_live(void)
{
    return live;
}

const char *fake_seen(oa *k)
{
    return k->seen;
}

int oa_connect(oa *k, const oa_login *l)
{
    node *n;
    if (l->size != sizeof *l || k->state || !l->callsign[0])
        return -1;
    snprintf(k->seen, sizeof k->seen, "%s|%s|%s|%d|%u|%d|%u", l->callsign, l->password, l->real_name, (int)l->role,
             (unsigned)l->cid, (int)l->rating, (unsigned)l->sim_type);
    k->state = 2;
    k->holding = 0;
    add(k, OA_EV_CONNECTING);
    n = add(k, OA_EV_ONLINE);
    n->ev.session = 0x1122334455667788ull;
    n->ev.flags = 0;
    n = add(k, OA_EV_PEER_APPEAR);
    peer(&n->ev.peer, FAKE_ONE);
    n->ev.session = FAKE_ONE;
    n->ev.pose.lat = 53.42;
    n->ev.pose.age_ms = 77;
    wake(k);
    return 0;
}

static void offline(oa *k, int code, const char *text)
{
    node *n;
    if (!k->state)
        return;
    k->state = 0;
    n = add(k, OA_EV_PEER_LEAVE);
    peer(&n->ev.peer, FAKE_ONE);
    n->ev.code = 2;
    n = add(k, OA_EV_OFFLINE);
    n->ev.code = code;
    n->ev.error = 6;
    n->ev.text = keep(n, text);
    wake(k);
}

void oa_disconnect(oa *k)
{
    offline(k, OA_OFF_REQUESTED, "bye");
}

void oa_abandon(oa *k)
{
    k->holding = k->state != 0;
    offline(k, OA_OFF_ERROR, "abandoned");
}

/* n text messages, numbered, with a wake for each. */
void fake_burst(oa *k, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        char t[16];
        node *e = add(k, OA_EV_MESSAGE);
        snprintf(t, sizeof t, "%d", i);
        e->ev.msg.type = OA_MSG_TEXT;
        e->ev.msg.text = keep(e, t);
        e->ev.msg.from_name = e->ev.msg.to_name = e->ev.msg.target_name = e->ev.msg.name = "";
        wake(k);
    }
}

int oa_next(oa *k, oa_event *out)
{
    done(k->out);
    k->out = NULL;
    if (out->size != sizeof *out || !k->head)
        return 0;
    k->out = k->head;
    k->head = k->head->next;
    if (!k->head)
        k->tail = &k->head;
    *out = k->out->ev;
    return 1;
}

int oa_set_own(oa *k, const oa_own *own)
{
    if (own->size != sizeof *own)
        return -1;
    k->own = *own;
    return 0;
}

int oa_set_controller(oa *k, const oa_controller *c)
{
    node *n;
    uint32_t i;
    int at;
    char t[512];
    if (c->size != sizeof *c)
        return -1;
    at = snprintf(t, sizeof t, "%d|%u", (int)c->facility, (unsigned)c->range_nm);
    for (i = 0; i < c->nfreq; i++)
        at += snprintf(t + at, sizeof t - (size_t)at, "|%u", (unsigned)c->freq_khz[i]);
    for (i = 0; i < c->ncentres; i++)
        at += snprintf(t + at, sizeof t - (size_t)at, "|%.2f,%.2f", c->lat[i], c->lon[i]);
    n = add(k, OA_EV_RECONNECTING);
    n->ev.text = keep(n, t);
    wake(k);
    return 0;
}

/* The message comes back as an event: every field, every string. */
int oa_send(oa *k, const oa_msg *m)
{
    node *n;
    uint32_t i;
    if (m->size != sizeof *m || !k->state)
        return -1;
    n = add(k, OA_EV_MESSAGE);
    n->ev.msg = *m;
    n->ev.msg.from = 99;
    n->ev.msg.from_name = keep(n, "ECHO");
    n->ev.msg.to_name = keep(n, m->to_name);
    n->ev.msg.target_name = keep(n, m->target_name);
    n->ev.msg.name = keep(n, m->name);
    n->ev.msg.text = keep(n, m->text);
    for (i = 0; i < m->argc; i++)
        n->ev.msg.argv[i] = keep(n, m->argv[i]);
    if (m->plan) {
        const char *const *from = &m->plan->rules;
        const char **to = &n->plan.rules;
        for (i = 0; i < sizeof(oa_plan) / sizeof(char *); i++)
            to[i] = keep(n, from[i]);
        n->ev.msg.plan = &n->plan;
    }
    wake(k);
    return 0;
}

/* The own aircraft's fields, each in the pose's field of that name. */
int oa_pose_now(oa *k, uint64_t session, oa_pose *out)
{
    const oa_own *o = &k->own;
    memset(out, 0, sizeof *out);
    if (session != FAKE_ONE)
        return -1;
    out->lat = o->lat;
    out->lon = o->lon;
    out->alt_ft = o->alt_ft;
    out->pressure_alt_ft = o->pressure_alt_ft;
    out->ground_alt_ft = o->ground_alt_ft;
    out->have_ground = o->have_ground;
    out->pitch = o->pitch;
    out->bank = o->bank;
    out->heading = o->heading;
    out->vn = o->vn;
    out->ve = o->ve;
    out->vu = o->vu;
    out->pitch_rate = o->pitch_rate;
    out->bank_rate = o->bank_rate;
    out->yaw_rate = o->yaw_rate;
    out->gs_kt = 250.5;
    out->track = 90.25;
    out->on_ground = o->on_ground;
    out->paused = o->paused;
    out->teleported = o->teleported;
    out->squawk = o->squawk;
    out->xpdr = o->xpdr;
    out->lights = o->lights;
    out->config = o->config;
    out->flaps = o->flaps;
    out->engines = o->engines;
    out->age_ms = (uint32_t)o->have_velocity;
    return 0;
}

size_t oa_peers(oa *k, oa_peer *out, size_t cap)
{
    size_t i;
    (void)k;
    for (i = 0; i < 700 && i < cap; i++)
        peer(&out[i], i + 1);
    return 700;
}

int oa_find(oa *k, const char *callsign, oa_peer *out)
{
    (void)k;
    if (strcmp(callsign, "PEER7"))
        return -1;
    peer(out, FAKE_ONE);
    return 0;
}

void oa_get_status(oa *k, oa_status *out)
{
    out->state = k->state;
    out->holding = k->holding;
    out->device_login = 1;
    out->peers = 11;
    out->peers_direct = 12;
    out->rtt_ms = 13;
    out->demand_hz = 14.5f;
    out->events = 15;
    out->messages_in = 16;
    out->messages_out = 17;
    out->states_in = 18;
    out->states_out = 19;
    out->reconnects = 20;
    out->resumes = 21;
    snprintf(out->callsign, sizeof out->callsign, "VPT123");
}

const char *oa_version(void)
{
    return "openfsd-adapter fake";
}

#include "../../../../tests/adapter/fake_sweatbox.h"
