/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The link core: one FSD client on one side, one v2 session on the other.
 *
 * This is the engine behind the public C ABI (link.h), `openfsd link` and
 * the tests. It is single-threaded and time-injected like the client core
 * (src/client): `now` is the v2 endpoint's clock in microseconds, and the
 * owner calls lnk_poll at the time it returns. It owns no socket: the FSD
 * client's bytes come in through lnk_client_* and leave through
 * cfg.to_client; the v2 side is a v2c (src/client) whose endpoint the owner
 * runs (a tp_driver on a real socket, or the simulated network in tests).
 *
 * Toward the FSD client it behaves as openfsd's FSD server does (src/fsd):
 * $DI with a random challenge, $ID and #AP/#AA checks with the same $ER
 * codes and texts, the client's VATSIM-auth challenge ($ZC -> $ZR), ping,
 * MOTD, $SF, errors and kills. docs/link.md lists every difference.
 */
#ifndef OPENFSD_LINK_CORE_H
#define OPENFSD_LINK_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"
#include "link/state.h"

typedef struct lnk lnk;

typedef struct {
    /* the network */
    tp_peer servers[V2C_MAX_SERVERS];
    size_t nservers;
    const char *network;         /* key for device-key bookkeeping (the join link); may be NULL */
    /* device key (Ed25519 seed || public, 64 bytes; NULL: passwords every time) */
    const uint8_t *device_secret;
    const char *device_name;
    /* Is the device key registered for this account on this network? And
     * remember that it is (or no longer is). NULL: never assumed. */
    int (*dev_registered)(void *ud, const char *network, uint32_t cid);
    void (*dev_remember)(void *ud, const char *network, uint32_t cid, int registered);
    int p2p;                     /* V2_P2P_*, or -1: not chosen (nothing is sent) */
    const char *p2p_group;       /* group code for V2_P2P_GROUP (docs/p2p.md); NULL: none */
    const char *server_version;  /* $DI version text ("openfsd") */
    /* The account to log in with, in place of the FSD client's CID and
     * password (0: the client's); its real name (NULL: the client's). The
     * strings stay the caller's and must outlive the link. */
    uint32_t login_cid;
    const char *login_secret;
    const char *login_name;
    /* the FSD client */
    void (*to_client)(void *ud, const char *p, size_t n);
    void (*close_client)(void *ud, const char *why); /* the link ends the FSD connection */
    void *ud;
    /* v2 endpoint hooks (tests and the socket owner) */
    const tp_config *tp;
    void (*random)(void *ud, void *out, size_t n);
    void *random_ud;
    void (*v2c_created)(void *ud, v2c *c); /* attach its endpoint (v2c_attach, or a simulated network) */
    void (*v2c_freeing)(void *ud, v2c *c);
    /* alias timing (0: defaults, 60 s and 10 min) */
    uint32_t alias_hold_ms, alias_known_ms;
    /* Hold: when the FSD client disconnects without logging off, keep the v2
     * session this long for it to come back (the same CID, callsign and
     * password reattach to it). 0: log off at once. */
    uint32_t hold_ms;
    /* Resume after a restart of the link: a saved token (NULL: none; used
     * once, for the same CID, callsign, role and password), and where to
     * keep the current one (NULL: nowhere). save(ud, NULL): forget it (the
     * session ended). The token is a secret: never log it. */
    const lnk_resume *resume;
    void (*resume_save)(void *ud, const lnk_resume *r);
    long long (*unix_s)(void *ud); /* the wall clock in seconds (NULL: time()) */
} lnk_config;

void lnk_config_defaults(lnk_config *c);

lnk *lnk_new(const lnk_config *cfg);
void lnk_free(lnk *l);

/* The FSD client connected: the link sends $DI. */
void lnk_client_open(lnk *l, uint64_t now);
/* Bytes from the FSD client (any split; lines end in CRLF or LF). */
void lnk_client_input(lnk *l, const char *p, size_t n, uint64_t now);
/* The FSD client went away: the v2 session logs off, or (cfg.hold_ms) is
 * held for it: the own aircraft stops where it is (a STATE paused in
 * place), and an FSD client that logs in with the same CID, callsign and
 * password within the hold gets the session back as on a fresh connect
 * (everyone in view, its own flight plan). */
void lnk_client_close(lnk *l, uint64_t now);
/* Log off now, held session or not (the link shuts down). */
void lnk_logoff(lnk *l, uint64_t now);
/* Run what is due; returns when to call again (us). */
uint64_t lnk_poll(lnk *l, uint64_t now);

/* The v2 session (NULL before the client's add packet). */
v2c *lnk_v2c(lnk *l);
int lnk_client_connected(const lnk *l);
int lnk_online(const lnk *l);
/* The v2 session is held for a client that left (cfg.hold_ms). */
int lnk_holding(const lnk *l);
const char *lnk_callsign(const lnk *l);

typedef struct {
    unsigned long long lines_in, lines_out, positions_in, positions_out, states_sent;
    unsigned long long messages_out, messages_in, errors_out, searches, aliases;
    unsigned long long tracks_replayed; /* TRACK snapshots replayed as FSD lines */
    unsigned long long resumes, device_logins, password_logins;
    unsigned long long holds, reattaches;   /* sessions held for a client that left; taken back */
} lnk_stats;
void lnk_get_stats(const lnk *l, lnk_stats *out);

/* The name the client knows session by (tests). NULL if none. */
const char *lnk_name_of(lnk *l, uint64_t session);

#endif
