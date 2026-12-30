/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter session: what adapter.h promises about logins, reconnects,
 * holds, peers and messages, on top of the v2 client core. It takes the
 * client's calls from the hub and puts events there. Pure and time-injected
 * like the client core: adapter.c runs it on a thread with real sockets, the
 * tests on a simulated network. Single thread. */
#ifndef OPENFSD_ADAPTER_CORE_H
#define OPENFSD_ADAPTER_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/hub.h"
#include "adapter/state.h"
#include "adapter/voice.h"
#include "client/client.h"

typedef struct {
    tp_peer servers[V2C_MAX_SERVERS];
    size_t nservers;
    v2c_home homes[V2C_MAX_SERVERS]; /* v2c_config's */
    size_t nhomes;
    const char *network;           /* names the network in the state directory */
    const char *client_name;
    const uint8_t *device_secret;  /* 64 bytes, copied; NULL: none */
    int p2p;                       /* V2_P2P_* */
    const char *p2p_group;
    const char *language;          /* oa_config's */
    int language_chosen;
    uint32_t hold_ms;              /* 0: oa_abandon logs off */
    uint32_t position_ms;
    /* The device key's registration, kept by the host. */
    int (*dev_registered)(void *ud, const char *network, uint32_t cid);
    void (*dev_remember)(void *ud, const char *network, uint32_t cid, int registered);
    /* The session to resume after a crash, one per role and callsign: saved
     * when it changes (r NULL: it ended), and what a previous run saved (1, or
     * 0 if there is none). */
    void (*resume_save)(void *ud, int role, const char *callsign, const astate_resume *r);
    int (*resume_load)(void *ud, int role, const char *callsign, astate_resume *out);
    /* A client core to drive (sockets): 0, or -1 (then the login fails), and
     * one about to be freed. */
    int (*v2c_created)(void *ud, v2c *c);
    void (*v2c_freeing)(void *ud, v2c *c);
    void *ud;
    /* Voice, polled with the session; outlives the core. NULL: none, and the
     * server is not told that the client has it. */
    avoice *voice;
    /* Tests: how voice leaves without v2c_created's sockets, transport
     * settings, randomness, the wall clock. */
    v2c_out_fn voice_out;
    void *voice_out_ud;
    const tp_config *tp;
    void (*random)(void *ud, void *out, size_t n);
    void *random_ud;
    long long (*unix_s)(void *ud);
} acore_config;

typedef struct acore acore;

/* Strings and the key are copied. h outlives the core. */
acore *acore_new(const acore_config *cfg, hub *h, uint64_t now);
/* Everything due at now: the client's calls, timers. Returns when to call
 * again at the latest (a call of the client's or a datagram comes earlier). */
uint64_t acore_poll(acore *a, uint64_t now);
/* Log off, also a held session; then keep polling for ACORE_LINGER_US so the
 * logoff arrives, and free. */
void acore_logoff(acore *a, uint64_t now);
void acore_free(acore *a);
v2c *acore_v2c(acore *a); /* the session's client core, NULL if none (tests, statistics) */

#define ACORE_LINGER_US 2000000u

#endif
