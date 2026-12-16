/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A small v2 world on real sockets for the GUI client: the v2 server
 * (src/v2srv) on a UDP socket with an in-memory store, and simulated pilots
 * on the client core that fly circles, file flight plans and talk on
 * 122.800. Used by the GUI integration test (test_gui_session.c) and by
 * `make build/gui-demo` (tests/gui/demo.c), the traffic for screenshots.
 *
 * Accounts: any CID with the password "demo"; CIDs 2000 to 2099 also have a
 * row in the store, so they can register device keys (observers). Pilots
 * are CIDs 1000 and up. Everything runs on the caller's loop: wait at most
 * gw_timeout_ms, then gw_service.
 */
#ifndef OPENFSD_TEST_GUI_WORLD_H
#define OPENFSD_TEST_GUI_WORLD_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"
#include "net/loop.h"

#define GW_MAX_PILOTS 64
#define GW_PASSWORD "demo"

typedef struct gw gw;

typedef struct {
    const char *listen; /* "127.0.0.1:0" */
    size_t pilots;      /* simulated pilots, at most GW_MAX_PILOTS */
    double lat, lon;    /* where they fly */
    int chatter;        /* a pilot talks on 122.800 every few seconds */
    loop *l;
} gw_config;

gw *gw_start(const gw_config *cfg);
void gw_stop(gw *w);
const char *gw_link(const gw *w);
int gw_timeout_ms(gw *w, int max_ms);
void gw_service(gw *w);

size_t gw_online(const gw *w);   /* pilots online */
size_t gw_planned(const gw *w);  /* pilots whose flight plan the server took */
v2c *gw_pilot(gw *w, size_t i);
const char *gw_pilot_label(const gw *w, size_t i);
/* The newest text pilot i received ("" if none) and who sent it. */
const char *gw_pilot_text(const gw *w, size_t i, uint64_t *from);
/* Pilot i says text to a session (0: on 122.800). 0 or -1. */
int gw_pilot_say(gw *w, size_t i, uint64_t to, const char *text);

#endif
