/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine: a local server for an ATC client of the NAS family, on
 * the user's computer, backed by one v2 session to an openfsd network.
 *
 * Toward the ATC client (on 127.0.0.1 only) it serves:
 *   - the bootstrap documents: the configuration (`/`), a status document,
 *     the newest-version file, the ARTCC list and documents, video maps,
 *     aliases, nav data, aircraft types and wake categories, and METARs
 *     (fetched over v2);
 *   - sign-in (`POST /api/fsd-jwt`): the account's CID and password are
 *     kept here, and the client gets a local token it presents to the hub;
 *   - the hub (`/hubs/client`, SignalR over WebSocket, MessagePack) and a
 *     UDP side channel on the same address.
 * Toward the network it runs a v2 client (src/client): the hub session's
 * start logs in with the position's callsign, activation puts the
 * controller on its frequencies, and everything the client sees (open
 * positions, flight plans, text, tracks) comes from the v2 session.
 *
 * Threads and time: like the FSD link (src/link/core.h), one thread owns
 * it. It runs its HTTP server and UDP socket on the caller's loop (call
 * nas_service after every pass), and its v2 client on an endpoint the owner
 * attaches (cfg.v2c_created: v2c_attach on a real socket, or a simulated
 * network); nas_poll runs the v2 side's timers.
 */
#ifndef OPENFSD_NAS_NAS_H
#define OPENFSD_NAS_NAS_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"
#include "net/loop.h"

typedef struct nas nas;

typedef struct {
    /* the network */
    tp_peer servers[V2C_MAX_SERVERS];
    size_t nservers;
    const tp_config *tp;
    void (*random)(void *ud, void *out, size_t n);
    void *random_ud;
    void (*v2c_created)(void *ud, v2c *c); /* attach its endpoint */
    void (*v2c_freeing)(void *ud, v2c *c);
    void *ud;
    /* The v2 endpoint's clock in microseconds (NULL: tp_driver_now). */
    uint64_t (*clock)(void *ud);
    /* The wall clock in unix seconds (NULL: time()). */
    long long (*unix_s)(void *ud);
    /* The local listener: "127.0.0.1:0" (port 0 picks one). Loopback IPv4
     * only: the client's UDP side channel needs an IPv4 literal. */
    const char *listen;
    /* Facility data: a directory holding ARTCCs/<id>.json (the ids in
     * `artccs`, comma-separated), VideoMaps/<id>/<map>.geojson,
     * Aliases/<id>.txt, NavData.dat, AircraftSpecs.json and AircraftCwt.json;
     * optionally SafetyLogic/<artcc>/<facility>.geojson (an ATCT's runways,
     * alert taxiways and hold bars; else runways from NavData.dat) and
     * TowerCabImages/<artcc>/<airport>-{High,Low}Res.jpg (with EXIF GPS
     * corners). A newer file reaches clients that have an older copy.
     * NULL: the built-in demo set (nas/demo.h). */
    const char *data_dir;
    const char *artccs;
    /* No data_dir: the server's facility data, copied into this directory
     * (made if missing; the engine keeps it in step with the server) and
     * read from there; `artccs` NULL: every ARTCC the server has. The
     * engine answers HTTP once the files it starts with are here. Both
     * NULL: the built-in demo set. */
    const char *cache_dir;
    /* With cache_dir: ask the server for its file list again this often
     * (0: every 5 minutes); changed files are copied and read again. */
    uint32_t sync_ms;
    /* The account to log in with, whatever the client signs in with (a
     * launcher that keeps it): 0, the client's. The strings stay the
     * caller's. */
    uint32_t login_cid;
    const char *login_secret;
    const char *login_name;
    /* hub timing (0: defaults, 10 s pings and a 60 s timeout) */
    int hub_ping_ms, hub_timeout_ms;
    /* STARS coordination timing (0: defaults: a release lasts 3 min, its
     * warning comes 1 min before the end, a recall shows 10 s) */
    int coord_ack_ms, coord_warn_ms, coord_recall_ms;
    /* Display timing, as the server's automation has it (0: defaults:
     * route lines show 30 s after the last one was added; a suspended
     * surface track ends after 1 h; a position's arrival alerts stay
     * inhibited 3 min) */
    int eram_route_ms;
    int asdex_suspend_ms, asdex_inhibit_ms;
} nas_config;

void nas_config_defaults(nas_config *c);

/* Start on loop l: the HTTP listener, the UDP socket and the facility
 * data. NULL on error (err gets a message). */
nas *nas_new(const nas_config *cfg, loop *l, char *err, size_t cap);
/* Log off and free. */
void nas_free(nas *e);

int nas_http_port(const nas *e);
/* Per-process token for the local strip and departure pages. Only pass it
 * to the embedded browser in the fragment of the loopback URL. */
const char *nas_browser_key(const nas *e);
int nas_udp_port(const nas *e);
/* After every loop pass: hub pings and timeouts, finished connections. */
void nas_service(nas *e);
/* The v2 side: run what is due at now; returns when to call again. */
uint64_t nas_poll(nas *e, uint64_t now);

/* The facility data is loaded (with cache_dir: copied from the server). */
int nas_data_ready(const nas *e);
/* The v2 session (NULL when no hub session is started). */
v2c *nas_v2c(nas *e);
/* A hub session is started and online. */
int nas_online(const nas *e);
const char *nas_callsign(const nas *e);
/* The ERAM computer id the session has for a callsign's flight plan ("" none
 * yet; NULL: no plan). */
const char *nas_plan_cid(nas *e, const char *callsign);

typedef struct {
    unsigned long long http_requests, sign_ins, hubs, invocations, calls_out;
    unsigned long long sessions, logins_failed, texts_in, texts_out, plans_out, amendments;
    unsigned long long udp_registered;
} nas_stats;
void nas_get_stats(const nas *e, nas_stats *out);

#endif
