/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The library thread's half of the sweatbox (adapter.h): it runs the
 * operator's side of the protocol (client/sweatbox.h) on the session's client
 * core, obeys the calls the hub hands over, and publishes what there is to
 * see. Pure and time-injected like the session core (core.h) that owns it. */
#ifndef OPENFSD_ADAPTER_SBXLINK_H
#define OPENFSD_ADAPTER_SBXLINK_H

#include <stdint.h>

#include "adapter/hub.h"
#include "client/client.h"

typedef struct sbxlink sbxlink;

typedef struct {
    uint64_t (*id_of)(void *ud, uint64_t sid);    /* a v2 session as the client knows it */
    uint64_t (*sid_of)(void *ud, uint64_t id);    /* and back */
    int (*may_send)(void *ud);                    /* one message now? (the server's limit) */
    long long (*unix_s)(void *ud);
    void *ud;
} sbxlink_config;

sbxlink *sbxlink_new(const sbxlink_config *cfg, hub *h);
void sbxlink_free(sbxlink *l);

/* The session's connection: up (server_caps: SERVER_INFO's), or lost. */
void sbxlink_online(sbxlink *l, v2c *c, uint64_t server_caps, uint64_t now, int quiet); /* v2c_event.quiet */
void sbxlink_offline(sbxlink *l);
int sbxlink_message(sbxlink *l, const v2_msg *m, uint64_t now);  /* 1: it was the sweatbox's */
/* A call of type HUB_SBX_*: taken over. l NULL: there is no session for it,
 * and it is refused at the time unix_s. */
void sbxlink_call(sbxlink *l, hub *h, hub_cmd *c, long long unix_s);
/* Send what waits, unless the connection is down. publish: show the client's
 * threads what changed (some times a second is enough). */
void sbxlink_poll(sbxlink *l, v2c *c, uint64_t now, int publish);
/* The client was away (a hold) and has nothing of it: publish everything. */
void sbxlink_again(sbxlink *l);

#endif
