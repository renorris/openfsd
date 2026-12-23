/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Loopback FSD server and wire-level test clients, shared by the FSD test
 * suites (defined in test_fsd.c). */
#ifndef OPENFSD_TEST_FSD_CLIENT_H
#define OPENFSD_TEST_FSD_CLIENT_H

#include <stddef.h>

#include "fsd/server.h"
#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"

typedef struct {
    loop *l;
    workers *w;
    fsd_server *srv;
    int port;
} env;

typedef struct {
    sock_t s;
    char in[16384];
    size_t n;
} tclient;

/* The fsd suite's configuration: loopback, test auth (CID 1000 rating 12,
 * 1001 observer, 1002 suspended; password "pw"), two-line MOTD. */
void env_config(fsd_config *c);
int env_start_cfg(env *e, const fsd_config *c);
int env_start(env *e);
void env_stop(env *e);
void pump(env *e, int rounds);

void tc_connect(env *e, tclient *c);
void tc_send(env *e, tclient *c, const char *line);
void tc_drain(tclient *c);
int tc_expect(env *e, tclient *c, const char *prefix, char *out, size_t cap);
int tc_none(env *e, tclient *c, const char *prefix);
int tc_closed(env *e, tclient *c);
void tc_close(tclient *c);
void login_pilot(env *e, tclient *c, const char *cs, int cid, int rev);
void login_atc(env *e, tclient *c, const char *cs, int cid, int rating);

#endif
