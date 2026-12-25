/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's session: one v2 client core (src/client) on a UDP socket
 * and an event loop (src/net), feeding the view model (model.h), and the
 * actions the window offers (text, flight plan queries, label search, peer
 * to peer). No window or GL code: the integration test runs it headless.
 *
 * Single thread, like the client core: the window's thread pumps the loop
 * (gs_pump, a short wait per frame) and calls gs_frame before drawing. With
 * an external loop (tests: a server on the same loop) the owner runs the
 * loop and calls gs_service after each pass.
 */
#ifndef OPENFSD_GUI_SESSION_H
#define OPENFSD_GUI_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"
#include "gui/model.h"
#include "net/loop.h"

typedef struct gs gs;

typedef struct {
    const char *link;            /* openfsd://host:port#key: the server, pinned by its key */
    uint32_t cid;
    const char *password;        /* NULL or "": log in with the device key only */
    const char *label;           /* callsign shown to others */
    const char *real_name;
    uint8_t role;                /* V2_ROLE_OBSERVER (default) */
    uint8_t rating;              /* requested rating (1) */
    const uint8_t *device_secret; /* Ed25519 seed || public key (64), or NULL */
    const char *device_name;
    int look;                    /* no login: only what the server says of itself (gs_looked) */
    int device_login;            /* the key is registered for this account: log in with it */
    uint8_t p2p_mode;            /* V2_P2P_* */
    const char *p2p_group;
    loop *l;                     /* NULL: the session runs its own */
    /* the device key became registered (1) or was refused (0): remember it */
    void (*on_device)(void *ud, int registered);
    /* every event of the client core, after the model has it, and what else
     * the owner can do with them (V2_CAP_*): the sweatbox window's */
    void (*on_event)(void *ud, v2c *c, const v2c_event *ev);
    uint64_t caps;
    void *ud;
} gs_config;

void gs_config_defaults(gs_config *c);

/* Resolve the link (blocking), connect and log in. NULL with a reason in
 * err. Nothing secret is logged. */
gs *gs_new(const gs_config *cfg, gm_model *m, char *err, size_t err_cap);
/* Log off and free. */
void gs_free(gs *s);

loop *gs_loop(gs *s);
v2c *gs_client(gs *s);
int gs_online(const gs *s);
/* With look: 1 once the server has said what it is, which is then in the
 * model's status (p2p_offered and network). */
int gs_looked(gs *s);
/* Network time now, ms. */
uint32_t gs_net_ms(const gs *s);

/* Own loop: wait for the network up to max_ms, then gs_service. 0 or -1. */
int gs_pump(gs *s, int max_ms);
/* How long the loop may wait (at most max_ms). */
int gs_timeout_ms(gs *s, int max_ms);
/* After each loop pass: the transport, timers, deferred work. */
void gs_service(gs *s);
/* Before drawing: shown positions into the model at this instant, status
 * (round trip, loss, peers), and the observer's position and range from
 * the map (so the server shows what the map shows). */
void gs_frame(gs *s, const gm_view *v);

/* Actions. 0, or -1 (offline, invalid, or nowhere to send). */
int gs_send_text(gs *s, int channel, const char *text);
int gs_query_plan(gs *s, uint64_t session);
int gs_search(gs *s, const char *label);
int gs_set_p2p(gs *s, uint8_t mode, const char *group);

#endif
