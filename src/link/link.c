/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* liblink's C ABI (see link.h) around the link core (core.h): sockets, the
 * event loop, the in-process inbox, the state directory. */
#include "link/link.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/keys.h"
#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/crypto.h"
#include "link/core.h"
#include "link/state.h"
#include "net/loop.h"
#include "net/sock.h"
#include "transport/driver.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define OUT_LIMIT (1024u * 1024u)  /* bytes queued for a slow FSD client */
#define INBOX_LIMIT (1024u * 1024u)
#define MAX_V2C 4
#define CLOSE_GRACE_US 2000000ull  /* time to drain what is queued before closing */

enum { IN_OPEN = 1, IN_DATA = 2, IN_CLOSE = 3 };

struct olink {
    olink_config cfg;
    loop *lp;
    lnk *core;
    lnk_config lc;
    lnk_state st;
    int have_state;
    char resume_file[1024];
    char login_pw[1024]; /* ABI 3: the account the link logs in with (wiped at free) */
    char login_name[65];
    lnk_resume saved;
    uint8_t dev[64];
    char network[2 * 32 + 1];
    /* socket mode */
    sock_t listener;
    sock_t client;
    buf cout;
    int client_writing;
    int closing;
    uint64_t close_at;
    /* in-process mode */
    int inproc_open;
    /* the inbox: [type][u32 len][bytes]..., from any thread */
    mutex_t mu;
    buf inbox;
    int inbox_open;           /* client attached, as the callers see it */
    sock_t wake[2];
    int stopped;
    thread_t thr;
    int threaded;
    olink_status status;
    /* the v2 sessions' drivers */
    v2c *v2[MAX_V2C];
    size_t nv2;
};

static int g_sock_init;

void olink_config_init(olink_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->abi = OLINK_ABI;
    cfg->p2p = OLINK_P2P_UNSET;
    cfg->log_level = OLINK_LOG_INFO;
    cfg->hold_s = 60;
}

const char *olink_version(void) { return "openfsd-link " OPENFSD_VERSION; }

static void set_err(char *err, size_t cap, const char *msg)
{
    size_t n;
    if (err == NULL || cap == 0)
        return;
    n = strlen(msg);
    if (n >= cap)
        n = cap - 1u;
    memcpy(err, msg, n);
    err[n] = '\0';
}

static olink *g_log_owner;

static void log_to_host(void *ud, log_level lvl, const char *line)
{
    olink *k = ud;
    if (k->cfg.log)
        k->cfg.log(k->cfg.ud, (int)lvl, line);
}

/* ---- socket-mode client output ----------------------------------------------- */

static void client_drop(olink *k);

static void try_send(olink *k)
{
    while (k->cout.len > 0 && k->client != SOCK_INVALID) {
        long w = sock_send(k->client, k->cout.p, k->cout.len);
        if (w == -1)
            break;
        if (w < 0) {
            client_drop(k);
            return;
        }
        buf_consume(&k->cout, (size_t)w);
    }
    if (k->client == SOCK_INVALID)
        return;
    if (k->cout.len == 0 && k->closing) {
        client_drop(k);
        return;
    }
    if ((k->cout.len > 0) != k->client_writing) {
        k->client_writing = k->cout.len > 0;
        (void)loop_set_events(k->lp, k->client, LOOP_READ | (k->client_writing ? LOOP_WRITE : 0u));
    }
}

static void to_client(void *ud, const char *p, size_t n)
{
    olink *k = ud;
    if (k->client != SOCK_INVALID) {
        buf_put(&k->cout, p, n);
        if (k->cout.err) {
            log_warn("link: the FSD client does not read; disconnecting it");
            buf_reset(&k->cout);
            client_drop(k);
            return;
        }
        try_send(k);
    } else if (k->inproc_open && k->cfg.to_client) {
        k->cfg.to_client(k->cfg.ud, p, n);
    }
}

static void close_from_core(void *ud, const char *why)
{
    olink *k = ud;
    if (k->client != SOCK_INVALID) {
        k->closing = 1;
        k->close_at = tp_driver_now() + CLOSE_GRACE_US;
        try_send(k);
    } else if (k->inproc_open) {
        k->inproc_open = 0;
        mutex_lock(&k->mu);
        k->inbox_open = 0;
        mutex_unlock(&k->mu);
        if (k->cfg.client_closed)
            k->cfg.client_closed(k->cfg.ud, why);
    }
}

static void client_drop(olink *k)
{
    sock_t s = k->client;
    if (s == SOCK_INVALID)
        return;
    k->client = SOCK_INVALID;
    loop_remove(k->lp, s);
    sock_close(s);
    buf_reset(&k->cout);
    k->client_writing = 0;
    k->closing = 0;
    lnk_client_close(k->core, tp_driver_now());
}

static void on_client(loop *l, sock_t s, unsigned events, void *ud)
{
    olink *k = ud;
    char tmp[4096];
    (void)l;
    if (events & LOOP_WRITE)
        try_send(k);
    if (k->client != s)
        return;
    if (events & (LOOP_READ | LOOP_ERROR)) {
        int i;
        for (i = 0; i < 16 && k->client == s; i++) {
            long r = sock_recv(s, tmp, sizeof tmp);
            if (r == -1)
                break;
            if (r <= 0) {
                client_drop(k);
                return;
            }
            if (!k->closing)
                lnk_client_input(k->core, tmp, (size_t)r, tp_driver_now());
        }
    }
}

static void on_listener(loop *l, sock_t s, unsigned events, void *ud)
{
    olink *k = ud;
    char ip[64];
    sock_t c;
    (void)events;
    while ((c = sock_accept(s, ip, sizeof ip)) != SOCK_INVALID) {
        if (k->client != SOCK_INVALID || k->inproc_open) {
            static const char busy[] = "$ERserver:unknown:012::This link serves one client at a time\r\n";
            (void)sock_send(c, busy, sizeof busy - 1u);
            sock_close(c);
            continue;
        }
        if (loop_add(l, c, LOOP_READ, on_client, k) != 0) {
            sock_close(c);
            continue;
        }
        k->client = c;
        log_info("link: FSD client connected from %s", ip);
        lnk_client_open(k->core, tp_driver_now());
    }
}

static int loopback_addr(const char *addr, char *out, size_t cap)
{
    const char *colon = strrchr(addr, ':');
    size_t hl;
    char host[64];
    if (colon == NULL)
        return -1;
    hl = (size_t)(colon - addr);
    if (hl == 0 || hl >= sizeof host)
        return -1;
    memcpy(host, addr, hl);
    host[hl] = '\0';
    if (strcmp(host, "localhost") == 0) {
        size_t pn = strlen(colon);
        if (10u + pn >= cap)
            return -1;
        memcpy(out, "127.0.0.1", 9);
        memcpy(out + 9, colon, pn + 1u);
        return 0;
    }
    if (strcmp(host, "[::1]") != 0) {
        /* 127.0.0.0/8 only */
        const char *p = host;
        int part, i;
        for (i = 0; i < 4; i++) {
            const char *e = p;
            while (*e >= '0' && *e <= '9')
                e++;
            if (e == p || slice_to_int(slice_make(p, (size_t)(e - p)), 0, 255, &part) != 0)
                return -1;
            if (i == 0 && part != 127)
                return -1;
            if ((i < 3 && *e != '.') || (i == 3 && *e != '\0'))
                return -1;
            p = e + 1;
        }
    }
    if (strlen(addr) >= cap)
        return -1;
    memcpy(out, addr, strlen(addr) + 1u);
    return 0;
}

int olink_listen(olink *k, const char *addr)
{
    char a[96];
    int port = -1;
    if (k->listener != SOCK_INVALID)
        return -1;
    if (addr == NULL || loopback_addr(addr, a, sizeof a) != 0) {
        log_error("link: refusing to listen on %s: loopback addresses only (127.0.0.1, [::1])",
                  addr ? addr : "(null)");
        return -1;
    }
    k->listener = sock_listen(a, 4, &port);
    if (k->listener == SOCK_INVALID) {
        log_error("link: cannot listen on %s", a);
        return -1;
    }
    if (loop_add(k->lp, k->listener, LOOP_READ, on_listener, k) != 0) {
        sock_close(k->listener);
        k->listener = SOCK_INVALID;
        return -1;
    }
    log_info("link: waiting for the FSD client on %s", a);
    return port;
}

/* ---- the v2 sessions ------------------------------------------------------------- */

static void v2_created(void *ud, v2c *c)
{
    olink *k = ud;
    if (k->nv2 < MAX_V2C)
        k->v2[k->nv2++] = c;
    if (v2c_attach(c, k->lp) != 0)
        log_error("link: cannot open a UDP socket");
}

static void v2_freeing(void *ud, v2c *c)
{
    olink *k = ud;
    size_t i;
    for (i = 0; i < k->nv2; i++)
        if (k->v2[i] == c) {
            k->v2[i] = k->v2[--k->nv2];
            return;
        }
}

static int dev_registered(void *ud, const char *network, uint32_t cid)
{
    olink *k = ud;
    return k->have_state && lnk_state_device_registered(&k->st, network, cid);
}

static void dev_remember(void *ud, const char *network, uint32_t cid, int registered)
{
    olink *k = ud;
    if (!k->have_state)
        return;
    if (lnk_state_device_registered(&k->st, network, cid) == registered)
        return;
    if (lnk_state_set_device(&k->st, network, cid, registered) == 0)
        (void)lnk_state_save(&k->st);
    if (registered)
        log_info("link: device key registered; the next logins send no password");
}

/* ---- the resume state file ------------------------------------------------------- */

static void resume_save(void *ud, const lnk_resume *r)
{
    olink *k = ud;
    char text[LNK_RESUME_MAX];
    int n;
    if (k->resume_file[0] == '\0')
        return;
    if (r == NULL) {
        (void)keys_private_remove(k->resume_file);
        return;
    }
    n = lnk_resume_format(r, text, sizeof text);
    if (n > 0)
        (void)keys_private_write(k->resume_file, text, (size_t)n);
    crypto_wipe_mem(text, sizeof text);
}

/* A token saved by an earlier run: used once if still valid, else the
 * file goes. 1 if *out holds one. */
static int resume_load(olink *k, lnk_resume *out)
{
    char text[LNK_RESUME_MAX];
    size_t n = 0;
    int r = keys_private_read(k->resume_file, text, sizeof text, &n), ok = 0;
    if (r == 0) {
        ok = lnk_resume_parse(text, n, out) == 0 && out->r.expires > (long long)time(NULL);
        if (!ok) {
            log_info("link: the saved session in %s has expired or is unreadable; logging in afresh",
                     k->resume_file);
            crypto_wipe_mem(out, sizeof *out);
            (void)keys_private_remove(k->resume_file);
        }
    }
    crypto_wipe_mem(text, sizeof text);
    return ok;
}

static void on_wake(loop *l, sock_t s, unsigned events, void *ud);

/* ---- lifecycle -------------------------------------------------------------------- */

olink *olink_new(const olink_config *cfg, char *err, size_t err_cap)
{
    olink *k;
    v2c_config vc;
    if (cfg == NULL || cfg->abi < 1u) {
        set_err(err, err_cap, "bad config");
        return NULL;
    }
    if (!g_sock_init) {
        if (sock_global_init() != 0) {
            set_err(err, err_cap, "socket setup failed");
            return NULL;
        }
        g_sock_init = 1;
    }
    k = calloc(1, sizeof *k);
    if (k == NULL) {
        set_err(err, err_cap, "out of memory");
        return NULL;
    }
    /* An older caller's config ends before the fields of later ABIs. */
    memcpy(&k->cfg, cfg,
           cfg->abi >= 3u   ? sizeof *cfg
           : cfg->abi >= 2u ? offsetof(olink_config, login_cid)
                            : offsetof(olink_config, resume_file));
    if (cfg->abi < 2u) {
        k->cfg.resume_file = NULL;
        k->cfg.hold_s = 60;
    }
    if (cfg->abi < 3u) {
        k->cfg.login_cid = 0;
        k->cfg.login_password = k->cfg.login_name = k->cfg.p2p_group = NULL;
    }
    if ((k->cfg.login_password != NULL && strlen(k->cfg.login_password) >= sizeof k->login_pw) ||
        (k->cfg.login_name != NULL && strlen(k->cfg.login_name) >= sizeof k->login_name) ||
        (k->cfg.p2p_group != NULL && strlen(k->cfg.p2p_group) >= sizeof k->st.p2p_group) ||
        k->cfg.login_cid > 2147483647u) {
        set_err(err, err_cap, "the login account or group code is too long");
        free(k);
        return NULL;
    }
    if (k->cfg.login_password != NULL)
        memcpy(k->login_pw, k->cfg.login_password, strlen(k->cfg.login_password) + 1u);
    if (k->cfg.login_name != NULL)
        memcpy(k->login_name, k->cfg.login_name, strlen(k->cfg.login_name) + 1u);
    if (k->cfg.resume_file != NULL) {
        size_t rn = strlen(k->cfg.resume_file);
        if (rn >= sizeof k->resume_file) {
            set_err(err, err_cap, "the resume file path is too long");
            free(k);
            return NULL;
        }
        memcpy(k->resume_file, k->cfg.resume_file, rn + 1u);
    }
    k->cfg.join_link = k->cfg.server = k->cfg.server_key = k->cfg.state_dir = k->cfg.device_name = NULL;
    k->cfg.resume_file = k->cfg.login_password = k->cfg.login_name = NULL; /* p2p_group: read below */
    k->listener = k->client = SOCK_INVALID;
    k->wake[0] = k->wake[1] = SOCK_INVALID;
    mutex_init(&k->mu);
    buf_init(&k->inbox, INBOX_LIMIT);
    buf_init(&k->cout, OUT_LIMIT);
    if (cfg->log) {
        g_log_owner = k;
        log_set_sink(log_to_host, k);
    }
    log_set_level(cfg->log_level <= OLINK_LOG_DEBUG   ? LOG_DEBUG
                  : cfg->log_level == OLINK_LOG_INFO ? LOG_INFO
                  : cfg->log_level == OLINK_LOG_WARN ? LOG_WARN
                                                     : LOG_ERROR);
    v2c_config_defaults(&vc);
    if (cfg->join_link != NULL) {
        if (v2c_config_link(&vc, cfg->join_link) != 0) {
            set_err(err, err_cap, "the join link is malformed or its host does not resolve");
            olink_free(k);
            return NULL;
        }
    } else if (cfg->server != NULL && cfg->server_key != NULL) {
        if (v2c_config_server(&vc, cfg->server, cfg->server_key) != 0) {
            set_err(err, err_cap, "bad server address or key");
            olink_free(k);
            return NULL;
        }
    } else {
        set_err(err, err_cap, "no server: give a join link, or a server and its key");
        olink_free(k);
        return NULL;
    }
    hex_encode(vc.servers[0].pub, 32, k->network);
    k->network[64] = '\0';
    lnk_config_defaults(&k->lc);
    memcpy(k->lc.servers, vc.servers, sizeof k->lc.servers);
    k->lc.nservers = vc.nservers;
    k->lc.network = k->network;
    k->lc.p2p = cfg->p2p;
    if (cfg->state_dir != NULL) {
        if (lnk_state_load(&k->st, cfg->state_dir) != 0 || lnk_state_device_key(&k->st, k->dev) != 0) {
            set_err(err, err_cap, "cannot use the state directory");
            olink_free(k);
            return NULL;
        }
        k->have_state = 1;
        k->lc.device_secret = k->dev;
        k->lc.device_name = cfg->device_name ? cfg->device_name : "openfsd link";
        if (k->cfg.p2p_group != NULL && strcmp(k->st.p2p_group, k->cfg.p2p_group) != 0) {
            memcpy(k->st.p2p_group, k->cfg.p2p_group, strlen(k->cfg.p2p_group) + 1u);
            (void)lnk_state_save(&k->st);
        }
        k->lc.p2p_group = k->st.p2p_group;
        if (cfg->p2p == OLINK_P2P_UNSET)
            k->lc.p2p = k->st.p2p;
        else if (k->st.p2p != cfg->p2p) {
            k->st.p2p = cfg->p2p;
            (void)lnk_state_save(&k->st);
        }
        k->lc.dev_registered = dev_registered;
        k->lc.dev_remember = dev_remember;
    }
    k->lc.to_client = to_client;
    k->lc.close_client = close_from_core;
    k->lc.ud = k;
    k->lc.v2c_created = v2_created;
    k->lc.v2c_freeing = v2_freeing;
    if (k->cfg.p2p_group != NULL && !k->have_state && k->cfg.p2p_group[0]) {
        memcpy(k->st.p2p_group, k->cfg.p2p_group, strlen(k->cfg.p2p_group) + 1u); /* the caller's goes */
        k->lc.p2p_group = k->st.p2p_group;
    }
    k->cfg.p2p_group = NULL;
    if (k->cfg.login_cid != 0) {
        k->lc.login_cid = (uint32_t)k->cfg.login_cid;
        k->lc.login_secret = k->login_pw;
        k->lc.login_name = k->login_name[0] ? k->login_name : NULL;
    }
    k->lc.hold_ms = k->cfg.hold_s > 0 ? (uint32_t)(k->cfg.hold_s > 86400 ? 86400 : k->cfg.hold_s) * 1000u : 0u;
    if (k->resume_file[0] != '\0') {
        k->lc.resume_save = resume_save;
        if (resume_load(k, &k->saved))
            k->lc.resume = &k->saved;
    }
    k->lp = loop_new();
    if (k->lp == NULL || sock_pair(k->wake) != 0) {
        set_err(err, err_cap, "event loop setup failed");
        olink_free(k);
        return NULL;
    }
    (void)sock_set_nonblocking(k->wake[0]);
    (void)sock_set_nonblocking(k->wake[1]);
    if (loop_add(k->lp, k->wake[0], LOOP_READ, on_wake, k) != 0) {
        set_err(err, err_cap, "event loop setup failed");
        olink_free(k);
        return NULL;
    }
    k->core = lnk_new(&k->lc);
    crypto_wipe_mem(k->dev, sizeof k->dev); /* the core keeps its own copy */
    crypto_wipe_mem(&k->saved, sizeof k->saved);
    k->lc.resume = NULL;
    if (k->core == NULL) {
        set_err(err, err_cap, "out of memory");
        olink_free(k);
        return NULL;
    }
    return k;
}

void olink_free(olink *k)
{
    if (k == NULL)
        return;
    olink_stop(k);
    if (k->threaded) {
        thread_join(k->thr);
        k->threaded = 0;
    }
    if (k->core != NULL) {
        uint64_t now = tp_driver_now();
        size_t i;
        lnk_logoff(k->core, now); /* LOGOFF, also of a held session */
        for (i = 0; i < k->nv2; i++)
            v2c_service(k->v2[i]);
        lnk_free(k->core);
    }
    if (k->client != SOCK_INVALID) {
        loop_remove(k->lp, k->client);
        sock_close(k->client);
    }
    if (k->listener != SOCK_INVALID) {
        loop_remove(k->lp, k->listener);
        sock_close(k->listener);
    }
    if (k->wake[0] != SOCK_INVALID) {
        if (k->lp)
            loop_remove(k->lp, k->wake[0]);
        sock_close(k->wake[0]);
        sock_close(k->wake[1]);
    }
    if (k->lp)
        loop_free(k->lp);
    if (g_log_owner == k) {
        log_set_sink(NULL, NULL);
        g_log_owner = NULL;
    }
    buf_free(&k->inbox);
    buf_free(&k->cout);
    mutex_destroy(&k->mu);
    crypto_wipe_mem(k->dev, sizeof k->dev);
    crypto_wipe_mem(k->login_pw, sizeof k->login_pw);
    free(k);
}

/* ---- the inbox (any thread) ------------------------------------------------------- */

static int inbox_put(olink *k, int type, const char *p, size_t n)
{
    unsigned char h[5];
    int was_empty, r = 0;
    h[0] = (unsigned char)type;
    h[1] = (unsigned char)(n >> 24);
    h[2] = (unsigned char)(n >> 16);
    h[3] = (unsigned char)(n >> 8);
    h[4] = (unsigned char)n;
    mutex_lock(&k->mu);
    if (k->stopped) {
        mutex_unlock(&k->mu);
        return -1;
    }
    if (type == IN_OPEN) {
        if (k->inbox_open)
            r = -1;
        else
            k->inbox_open = 1;
    } else if (!k->inbox_open) {
        r = -1;
    } else if (type == IN_CLOSE) {
        k->inbox_open = 0;
    }
    if (r == 0) {
        was_empty = k->inbox.len == 0;
        if (buf_reserve(&k->inbox, sizeof h + n) != 0) {
            k->inbox.err = 0;
            r = -1; /* the link is not keeping up: the caller may retry */
        } else {
            buf_put(&k->inbox, h, sizeof h);
            buf_put(&k->inbox, p, n);
            if (was_empty)
                (void)sock_send(k->wake[1], "w", 1);
        }
    }
    mutex_unlock(&k->mu);
    return r;
}

int olink_client_open(olink *k) { return inbox_put(k, IN_OPEN, NULL, 0); }
int olink_client_write(olink *k, const char *data, size_t len)
{
    return len == 0 ? 0 : inbox_put(k, IN_DATA, data, len);
}
int olink_client_close(olink *k) { return inbox_put(k, IN_CLOSE, NULL, 0); }

void olink_stop(olink *k)
{
    mutex_lock(&k->mu);
    if (!k->stopped) {
        k->stopped = 1;
        (void)sock_send(k->wake[1], "s", 1);
    }
    mutex_unlock(&k->mu);
}

static void drain_inbox(olink *k)
{
    buf mine;
    size_t off = 0;
    buf_init(&mine, INBOX_LIMIT);
    mutex_lock(&k->mu);
    {
        buf t = mine;
        mine = k->inbox;
        k->inbox = t;
    }
    mutex_unlock(&k->mu);
    while (off + 5u <= mine.len) {
        const unsigned char *h = (const unsigned char *)mine.p + off;
        size_t n = (size_t)h[1] << 24 | (size_t)h[2] << 16 | (size_t)h[3] << 8 | (size_t)h[4];
        uint64_t now = tp_driver_now();
        off += 5u;
        switch (h[0]) {
        case IN_OPEN:
            if (k->client != SOCK_INVALID) {
                /* a socket client holds the link */
                if (k->cfg.client_closed)
                    k->cfg.client_closed(k->cfg.ud, "the link serves another client");
                mutex_lock(&k->mu);
                k->inbox_open = 0;
                mutex_unlock(&k->mu);
                break;
            }
            k->inproc_open = 1;
            lnk_client_open(k->core, now);
            break;
        case IN_DATA:
            if (k->inproc_open)
                lnk_client_input(k->core, mine.p + off, n, now);
            break;
        case IN_CLOSE:
            if (k->inproc_open) {
                k->inproc_open = 0;
                lnk_client_close(k->core, now);
            }
            break;
        default: break;
        }
        off += n;
    }
    buf_free(&mine);
}

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    char tmp[64];
    (void)l;
    (void)events;
    (void)ud;
    while (sock_recv(s, tmp, sizeof tmp) > 0) {
    }
}

/* ---- running ----------------------------------------------------------------------- */

static void update_status(olink *k)
{
    olink_status st;
    lnk_stats ls;
    const char *cs = lnk_callsign(k->core);
    size_t n = strlen(cs);
    v2c *c = lnk_v2c(k->core);
    memset(&st, 0, sizeof st);
    st.client_connected = lnk_client_connected(k->core);
    st.online = lnk_online(k->core);
    st.reconnecting = st.client_connected && c != NULL && !v2c_online(c);
    if (n >= sizeof st.callsign)
        n = sizeof st.callsign - 1u;
    memcpy(st.callsign, cs, n);
    lnk_get_stats(k->core, &ls);
    st.lines_in = ls.lines_in;
    st.lines_out = ls.lines_out;
    st.positions_in = ls.positions_in;
    st.positions_out = ls.positions_out;
    st.aliases = ls.aliases;
    st.resumes = ls.resumes;
    mutex_lock(&k->mu);
    k->status = st;
    mutex_unlock(&k->mu);
}

void olink_get_status(olink *k, olink_status *out)
{
    mutex_lock(&k->mu);
    *out = k->status;
    mutex_unlock(&k->mu);
}

int olink_run(olink *k, int timeout_ms)
{
    uint64_t now = tp_driver_now(), next;
    size_t i;
    int t = timeout_ms < 0 ? 1000 : timeout_ms, stopped;
    next = lnk_poll(k->core, now);
    if (next != UINT64_MAX) {
        uint64_t w = next > now ? (next - now + 999u) / 1000u : 0u;
        if (w < (uint64_t)t)
            t = (int)w;
    }
    for (i = 0; i < k->nv2; i++)
        t = v2c_timeout_ms(k->v2[i], t);
    if (k->closing) {
        uint64_t w = k->close_at > now ? (k->close_at - now + 999u) / 1000u : 0u;
        if (w < (uint64_t)t)
            t = (int)w;
    }
    if (loop_run_once(k->lp, t) < 0)
        return -1;
    drain_inbox(k);
    for (i = 0; i < k->nv2; i++)
        v2c_service(k->v2[i]);
    now = tp_driver_now();
    (void)lnk_poll(k->core, now);
    for (i = 0; i < k->nv2; i++)
        v2c_service(k->v2[i]);
    if (k->closing && now >= k->close_at)
        client_drop(k);
    update_status(k);
    mutex_lock(&k->mu);
    stopped = k->stopped;
    mutex_unlock(&k->mu);
    return stopped ? -1 : 0;
}

static void run_thread(void *arg)
{
    olink *k = arg;
    while (olink_run(k, 1000) == 0) {
    }
}

int olink_start(olink *k)
{
    if (k->threaded)
        return -1;
    if (thread_start(&k->thr, run_thread, k) != 0)
        return -1;
    k->threaded = 1;
    return 0;
}
