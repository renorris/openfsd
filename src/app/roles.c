/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server roles: flags, and the control plane wired into the server. See
 * roles.h and docs/deployment.md. */
#include "app/roles.h"

#include <stdlib.h>
#include <string.h>

#include "cluster/cnet.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "net/svc.h"
#include "net/udp.h"
#include "transport/driver.h"

#define MAX_EDGE_KEYS 256u

struct roles {
    roles_opts o;
    ctl *c;
    ctl_keys keys;
    group *grp;
    uint8_t (*edge_keys)[32];
    size_t n_edge_keys;
    char host[128];
};

const char roles_usage[] =
    "Roles (docs/deployment.md):\n"
    "  --role R          all (default: core and edge in one process), core, edge or relay\n"
    "                    (env OPENFSD_ROLE)\n"
    "  --core LINK       edge, relay: the core's join link; repeat for each node of a core\n"
    "                    group, in failover order (env OPENFSD_CORE, comma-separated)\n"
    "  --edge-keys KEYS  core: the keys of the edges and relays that may register,\n"
    "                    comma-separated key texts, or \"any\" (labs only; env OPENFSD_EDGE_KEYS)\n"
    "  --region NAME     edge, relay: a relay serves the edges of its region (env OPENFSD_REGION)\n"
    "  --relay-policy P  edge: never, auto (to edges of other regions, default) or always\n"
    "                    (env OPENFSD_RELAY_POLICY)\n"
    "  --margin-nm N     edge: subscribe this far beyond what clients see (default 30;\n"
    "                    env OPENFSD_MARGIN_NM)\n"
    "  --edge-id N names an edge or relay (unique in the network); --v2-public-host is what\n"
    "  clients and other edges connect to.\n";

static const char *env(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && v[0] ? v : def;
}

static int add_core(roles_opts *o, const char *link)
{
    if (o->ncores == CTL_MAX_CORES) {
        log_error("too many --core links (at most %u)", (unsigned)CTL_MAX_CORES);
        return -1;
    }
    o->cores[o->ncores++] = link;
    return 0;
}

static int set_role(roles_opts *o, const char *v)
{
    o->role_text = v;
    if (strcmp(v, "all") == 0 || strcmp(v, "all-in-one") == 0)
        o->role = ROLE_ALL;
    else if (strcmp(v, "core") == 0)
        o->role = ROLE_CORE;
    else if (strcmp(v, "edge") == 0)
        o->role = ROLE_EDGE;
    else if (strcmp(v, "relay") == 0)
        o->role = ROLE_RELAY;
    else {
        log_error("bad --role %s (all, core, edge or relay)", v);
        return -1;
    }
    return 0;
}

void roles_opts_env(roles_opts *o)
{
    static char cores_env[2048];
    const char *cores = env("OPENFSD_CORE", "");
    memset(o, 0, sizeof *o);
    o->role = ROLE_ALL;
    o->role_text = "all";
    if (env("OPENFSD_ROLE", NULL))
        (void)set_role(o, env("OPENFSD_ROLE", "all"));
    o->edge_keys = env("OPENFSD_EDGE_KEYS", "");
    o->region = env("OPENFSD_REGION", "");
    o->relay_policy = env("OPENFSD_RELAY_POLICY", "auto");
    o->canary = env("OPENFSD_CANARY", "off");
    o->margin_nm = env("OPENFSD_MARGIN_NM", "");
    if (cores[0] && strlen(cores) < sizeof cores_env) {
        char *p, *q;
        memcpy(cores_env, cores, strlen(cores) + 1u);
        for (p = cores_env; p != NULL && *p; p = q) {
            q = strchr(p, ',');
            if (q != NULL)
                *q++ = '\0';
            if (*p && add_core(o, p) != 0)
                break;
        }
    }
}

int roles_flag(roles_opts *o, const char *arg, const char *val)
{
    if (val == NULL)
        return 0;
    if (strcmp(arg, "--role") == 0)
        return set_role(o, val) == 0 ? 2 : -1;
    if (strcmp(arg, "--core") == 0)
        return add_core(o, val) == 0 ? 2 : -1;
    if (strcmp(arg, "--edge-keys") == 0) {
        o->edge_keys = val;
        return 2;
    }
    if (strcmp(arg, "--region") == 0) {
        o->region = val;
        return 2;
    }
    if (strcmp(arg, "--relay-policy") == 0) {
        o->relay_policy = val;
        return 2;
    }
    if (strcmp(arg, "--canary") == 0) {
        o->canary = val;
        return 2;
    }
    if (strcmp(arg, "--margin-nm") == 0) {
        o->margin_nm = val;
        return 2;
    }
    return 0;
}

static int relay_policy(const char *s)
{
    if (strcmp(s, "never") == 0)
        return CTL_RELAY_NEVER;
    if (strcmp(s, "always") == 0)
        return CTL_RELAY_ALWAYS;
    if (strcmp(s, "auto") == 0)
        return CTL_RELAY_AUTO;
    return -1;
}

int roles_check(const roles_opts *o)
{
    int m;
    if ((o->role == ROLE_EDGE || o->role == ROLE_RELAY) && o->ncores == 0) {
        log_error("--role %s needs --core (the core's join link)", o->role_text);
        return -1;
    }
    if ((o->role == ROLE_ALL || o->role == ROLE_CORE) && o->ncores > 0) {
        log_error("--core is for edges and relays (this node is a core)");
        return -1;
    }
    if (relay_policy(o->relay_policy) < 0) {
        log_error("bad --relay-policy %s (never, auto or always)", o->relay_policy);
        return -1;
    }
    if (strlen(o->region) > CTL_REGION_MAX) {
        log_error("--region is at most %u characters", (unsigned)CTL_REGION_MAX);
        return -1;
    }
    if (o->margin_nm[0] && slice_to_int(slice_cstr(o->margin_nm), 0, 1000, &m) != 0) {
        log_error("bad --margin-nm %s (0..1000)", o->margin_nm);
        return -1;
    }
    return 0;
}

/* A join link, resolved. */
static int link_peer(const char *link, tp_peer *p)
{
    joinlink jl;
    udp_addr ua;
    if (joinlink_parse(slice_cstr(link), &jl) != 0) {
        log_error("bad --core link: %s", link);
        return -1;
    }
    if (udp_resolve(&ua, jl.host, jl.port) != 0) {
        log_error("--core: cannot resolve %s", jl.host);
        return -1;
    }
    memset(p, 0, sizeof *p);
    tp_addr_from_udp(&p->addr, &ua);
    memcpy(p->pub, jl.pub, 32);
    return 0;
}

static int parse_edge_keys(roles *r, const char *spec, ctl_config *cc)
{
    const char *p = spec;
    if (strcmp(spec, "any") == 0) {
        log_warn("ctl: --edge-keys any: any server may join as an edge (labs only)");
        cc->allow_any_edge = 1;
        return 0;
    }
    if (spec[0] == '\0')
        return 0;
    r->edge_keys = calloc(MAX_EDGE_KEYS, 32);
    if (r->edge_keys == NULL)
        return -1;
    while (*p) {
        const char *q = strchr(p, ',');
        size_t n = q ? (size_t)(q - p) : strlen(p);
        if (n > 0) {
            if (r->n_edge_keys == MAX_EDGE_KEYS || key_text_parse(slice_make(p, n), r->edge_keys[r->n_edge_keys]) != 0) {
                log_error("bad --edge-keys entry: %.*s", (int)n, p);
                return -1;
            }
            r->n_edge_keys++;
        }
        p += n;
        if (*p == ',')
            p++;
    }
    cc->edge_keys = (const uint8_t(*)[32])r->edge_keys;
    cc->n_edge_keys = r->n_edge_keys;
    return 0;
}

static int group_is_leader(void *ud, uint64_t *term)
{
    uint64_t t = group_lease_term(ud);
    if (t == 0)
        return 0;
    *term = t;
    return 1;
}

static void public_address(roles *r, const v2srv_config *vc, const char *listen, ctl_config *cc)
{
    char host[128];
    uint16_t port = 6810;
    host[0] = '\0';
    if (listen != NULL)
        (void)cnet_parse_hostport(listen, strlen(listen), host, sizeof host, &port);
    if (vc != NULL && vc->join_host != NULL && vc->join_host[0])
        memcpy(r->host, vc->join_host, strlen(vc->join_host) < sizeof r->host ? strlen(vc->join_host) + 1u : 1u);
    else if (host[0] && strcmp(host, "0.0.0.0") != 0 && strcmp(host, "::") != 0)
        memcpy(r->host, host, strlen(host) + 1u);
    else if (udp_guess_local_ip(r->host, sizeof r->host) != 0)
        r->host[0] = '\0';
    cc->public_host = r->host[0] ? r->host : NULL;
    cc->public_port = port;
}

static int base_config(roles *r, const roles_opts *o, ctl_config *cc, unsigned id, const noise_keypair *key)
{
    size_t i;
    int m;
    ctl_config_defaults(cc);
    cc->id = (uint16_t)id;
    cc->key = *key;
    cc->region = o->region;
    cc->keys = &r->keys;
    cc->relay_policy = relay_policy(o->relay_policy);
    if (o->margin_nm[0] && slice_to_int(slice_cstr(o->margin_nm), 0, 1000, &m) == 0)
        cc->margin_nm = (uint32_t)m;
    for (i = 0; i < o->ncores; i++)
        if (link_peer(o->cores[i], &cc->cores[i]) != 0)
            return -1;
    cc->ncores = o->ncores;
    return 0;
}

roles *roles_new(const roles_opts *o, v2srv_config *vc, store *d, workers *w, group *grp, fsd_auth_fn auth,
                 void *auth_ctx)
{
    roles *r = calloc(1, sizeof *r);
    ctl_config cc;
    if (r == NULL)
        return NULL;
    r->o = *o;
    r->grp = grp;
    if (base_config(r, o, &cc, vc->edge_id, &vc->key) != 0) {
        roles_free(r);
        return NULL;
    }
    public_address(r, vc, vc->listen, &cc);
    cc.core = o->role == ROLE_ALL || o->role == ROLE_CORE;
    cc.edge = o->role == ROLE_ALL || o->role == ROLE_EDGE;
    if (cc.core) {
        cc.db = d;
        cc.w = w;
        cc.auth = auth;
        cc.auth_ctx = auth_ctx;
        cc.auth_gate = vc->auth_gate; /* the one FSD and v2 logins share */
        cc.token_keys = vc->token_keys; /* a group's, handed out to edges */
        cc.token_keys_ud = vc->token_keys_ud;
        cc.network = vc->network;
        cc.network_ctx = vc->network_ctx;
        if (grp != NULL) {
            cc.is_leader = group_is_leader;
            cc.leader_ud = grp;
        }
        if (parse_edge_keys(r, o->edge_keys, &cc) != 0) {
            roles_free(r);
            return NULL;
        }
    }
    r->c = ctl_new(&cc);
    crypto_wipe_mem(&cc.key, sizeof cc.key);
    if (r->c == NULL) {
        roles_free(r);
        return NULL;
    }
    ctl_v2srv_config(r->c, vc);
    if (o->role == ROLE_EDGE)
        log_info("ctl: edge %u (%s) of core %s", vc->edge_id, o->region[0] ? o->region : "no region", o->cores[0]);
    else if (o->role == ROLE_CORE)
        log_info("ctl: core (no clients here)%s", grp ? ", leading while this node leads the group" : "");
    return r;
}

int roles_attach(roles *r, v2srv *v) { return r ? ctl_attach(r->c, v) : 0; }

void roles_stop(roles *r)
{
    if (r && r->c)
        ctl_stop(r->c);
}

void roles_free(roles *r)
{
    if (r == NULL)
        return;
    if (r->c)
        ctl_free(r->c);
    free(r->edge_keys);
    crypto_wipe_mem(&r->keys, sizeof r->keys);
    free(r);
}

void roles_drain(roles *r)
{
    if (r && r->c && (r->o.role == ROLE_EDGE || r->o.role == ROLE_ALL))
        ctl_drain(r->c);
}

size_t roles_to_move(roles *r)
{
    return r && r->c && (r->o.role == ROLE_EDGE || r->o.role == ROLE_ALL) ? ctl_to_move(r->c) : 0;
}

ctl *roles_ctl(roles *r) { return r ? r->c : NULL; }

void roles_tick(roles *r, long long now_ms)
{
    (void)r;
    (void)now_ms;
}

int roles_ready_cb(void *ctx, char *why, size_t cap)
{
    roles *r = ctx;
    return r == NULL || r->c == NULL || ctl_ready(r->c, why, cap);
}

void roles_json_cb(void *ctx, buf *out)
{
    roles *r = ctx;
    if (r && r->c)
        ctl_ready_json(r->c, out);
    else
        buf_puts(out, "null");
}

void roles_metrics_cb(void *ctx, buf *out)
{
    roles *r = ctx;
    if (r && r->c)
        ctl_metrics(r->c, out);
}

/* ---- relay ------------------------------------------------------------------------------------ */

typedef struct {
    ctl *c;
    tp_driver *drv;
} relay_voice;

static void relay_voice_out(void *ud, const v2srv_voice_out *o, size_t n)
{
    relay_voice *rv = ud;
    uint64_t now = tp_driver_now();
    size_t i;
    for (i = 0; rv->drv != NULL && i < n; i++) {
        tp_voice_to to;
        to.conn = o[i].conn;
        to.head_len = 0;
        tp_driver_voice_fan(rv->drv, now, o[i].type, &to, 1, o[i].body, o[i].len);
    }
}

static void relay_round(void *ud, tp_driver *d, uint64_t now)
{
    (void)d;
    (void)now;
    ctl_voice_flush(((relay_voice *)ud)->c);
}

int roles_relay_main(const roles_opts *o, const char *listen, const noise_keypair *key, const char *public_host,
                     unsigned id, volatile sig_atomic_t *stop)
{
    roles *r = calloc(1, sizeof *r);
    ctl_config cc;
    tp_config tc;
    tp_endpoint *ep = NULL;
    tp_driver *drv = NULL;
    loop *l = NULL;
    udp_sock sock;
    char host[128];
    uint16_t port = 6810;
    int rc = 1, sock_open = 0;
    v2srv_config fake;
    relay_voice rv = {NULL, NULL};
    if (r == NULL)
        return 1;
    r->o = *o;
    memset(&fake, 0, sizeof fake);
    fake.join_host = public_host;
    if (base_config(r, o, &cc, id, key) != 0)
        goto out;
    public_address(r, &fake, listen, &cc);
    cc.relay = 1;
    cc.voice_out = relay_voice_out;
    cc.voice_ud = &rv;
    r->c = ctl_new(&cc);
    crypto_wipe_mem(&cc.key, sizeof cc.key);
    if (r->c == NULL)
        goto out;
    host[0] = '\0';
    if (cnet_parse_hostport(listen, strlen(listen), host, sizeof host, &port) != 0) {
        log_error("relay: bad listen address %s", listen);
        goto out;
    }
    l = loop_new();
    if (l == NULL)
        goto out;
    if (udp_open(&sock, host[0] ? host : NULL, port, 0) != 0) {
        log_error("relay: cannot listen on %s", listen);
        goto out;
    }
    sock_open = 1;
    tp_config_default(&tc);
    tc.static_key = *key;
    tc.accept_incoming = 1;
    tc.on_event = ctl_tp_event;
    tc.on_accept = ctl_tp_accept;
    tc.on_voice = ctl_tp_voice;
    tc.ud = r->c;
    ep = tp_endpoint_new(&tc, tp_driver_now());
    crypto_wipe_mem(&tc.static_key, sizeof tc.static_key);
    if (ep == NULL)
        goto out;
    drv = tp_driver_new(l, sock, ep);
    if (drv == NULL)
        goto out;
    sock_open = 0; /* the driver's now */
    rv.c = r->c;
    rv.drv = drv;
    if (tp_driver_on_round(drv, relay_round, &rv) != 0)
        goto out;
    if (ctl_attach_endpoint(r->c, ep) != 0)
        goto out;
    log_info("relay %u (%s) listening on %s", id, o->region[0] ? o->region : "no region", listen);
    while (!*stop) {
        uint64_t now = tp_driver_now(), next = ctl_poll(r->c, now);
        int wait = tp_driver_timeout_ms(drv);
        /* systemd's watchdog: pinged from this loop, so a stuck loop is restarted */
        int wd = svc_watchdog(loop_now_ms());
        if (next > now && (next - now) / 1000u < (uint64_t)wait)
            wait = (int)((next - now + 999u) / 1000u);
        else if (next <= now)
            wait = 0;
        if (wd >= 0 && (wait < 0 || wd < wait))
            wait = wd;
        if (loop_run_once(l, wait) < 0) {
            log_error("relay: event loop failed");
            goto out;
        }
        tp_driver_service(drv);
        (void)ctl_poll(r->c, tp_driver_now());
        tp_driver_flush(drv);
    }
    rc = 0;
out:
    if (r->c)
        ctl_stop(r->c);
    rv.drv = NULL;
    tp_driver_free(drv);
    if (sock_open)
        udp_close(&sock);
    if (ep)
        tp_endpoint_free(ep);
    if (l)
        loop_free(l);
    roles_free(r);
    return rc;
}
