/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl edge internals: edge.c (control plane) and plane.c (data plane). */
#ifndef OPENFSD_CTL_EDGE_H
#define OPENFSD_CTL_EDGE_H

#include "ctl/internal.h"

typedef struct ctl_voice ctl_voice;

struct ctl_edge {
    ctl *c;
    ctl_voice *voice;            /* NULL: no voice here */
    v2srv *v;
    world *w;
    int remote_core;             /* logins, plans and sectors go to the core */
    int use_remote;              /* reach the core over the network (else the in-process one) */
    /* the core link */
    ctl_link *core;
    int registered;
    tp_peer cores[CTL_MAX_CORES * 2u];
    size_t ncores, core_idx;
    int core_idx_hint;
    uint64_t core_retry_us, core_opened_us, core_down_since_us;
    unsigned long long core_reconnects;
    uint64_t term;
    char network[V2_NETWORK_MAX + 1]; /* its name, from the core; "" not known */
    uint32_t next_load_ms, next_pos_ms;
    int draining;
    /* requests waiting for the core */
    int stopping;                /* nobody will answer any more */
    ctl_pending *pq;
    size_t npq, cappq;
    uint32_t next_req;
    /* where sessions of other edges are (MOVED), when not on their id's edge */
    ctl_map loc;
    ctl_map up_at;               /* our sessions: when they came online (ctl_now_ms) */
    /* our subscriptions */
    uint32_t *want_ms;           /* per cell: when an observer last needed it (| 1) */
    uint8_t *my_cells;           /* what the core has */
    /* peers and relays (directory) */
    ctl_peer *peers[CTL_MAX_PEERS];
    size_t npeers;
    uint32_t dir_serial;
    const ctl_link *rx_link;     /* what is being read came on it */
    /* aircraft of other edges */
    ctl_rent *rents;
    uint32_t nrents, caprents;
    uint32_t *rfree;
    uint32_t nrfree;
    ctl_map rent_by_session;
    buf dg;                      /* datagram scratch */
    uint32_t next_pass_ms;
    unsigned long long states_out, states_in, states_resent, routed_out, routed_in, path_switches;
};

void edge_session(ctl_edge *e, int event, const v2srv_session_info *s);
void edge_subs_full(ctl_edge *e);

/* plane.c */
void plane_on_dir(ctl_edge *e, cr *r);
void plane_on_subs(ctl_edge *e, cr *r);
void plane_on_msg(ctl_edge *e, ctl_link *l, unsigned type, cr *r);
void plane_on_up(ctl_edge *e, ctl_link *l);
void plane_on_down(ctl_edge *e, ctl_link *l);
void plane_tick(ctl_edge *e, uint64_t now_us);
void plane_pass(ctl_edge *e);
void plane_forward_hook(void *ud, uint32_t slot, unsigned tiers);
int plane_route(ctl_edge *e, uint64_t to, int who, const uint8_t *msg, size_t n);
void plane_broadcast(ctl_edge *e, int who, const uint8_t *msg, size_t n);
/* Ahead of either (hooks.name): who a session in the message is. */
void plane_name(ctl_edge *e, uint64_t to, uint64_t session, uint8_t kind, const char *label, uint32_t slot);
int plane_remote_atc(ctl_edge *e, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq,
                     uint32_t *freq_khz);
void plane_session_local(ctl_edge *e, uint64_t id);
void plane_session_gone(ctl_edge *e, uint64_t id);
int plane_remote_info(ctl_edge *e, uint64_t id, uint8_t *role, uint8_t *rating);
uint32_t plane_remote_slot(ctl_edge *e, uint64_t id);
int plane_peer_up(ctl_edge *e, const ctl_peer *p);
void plane_stats(ctl_edge *e, ctl_stats *st);
void plane_free(ctl_edge *e);
void plane_dump(ctl_edge *e);
/* The relay's directory check: is key the registered key of node id? */
int plane_dir_key_ok(ctl_edge *e, uint16_t id, const uint8_t key[32]);
/* What voice.c needs of the data plane. */
int plane_alive(const ctl_peer *p);
uint32_t plane_my_inc(ctl_edge *e, const ctl_peer *p);
ctl_peer *plane_from(ctl_edge *e, ctl_link *l, uint16_t relayed_src); /* whose link it is; NULL: nobody's */
void plane_send(ctl_edge *e, ctl_peer *p, const buf *inner);          /* one reliable message */
ctl_link *plane_voice_link(ctl_edge *e, const ctl_peer *p);           /* where voice for p goes now; NULL: nowhere */
int plane_voice_deaf(const ctl_peer *p);                              /* its link says that it takes no voice */

/* voice.c */
void edge_voice_hooks(v2srv_config *vc);
void edge_voice_attach(ctl_edge *e);
void edge_voice_free(ctl_edge *e);
void edge_voice_tick(ctl_edge *e, uint64_t now_us);
void edge_voice_tx_reset(ctl_edge *e, ctl_peer *p);
void edge_voice_rx_reset(ctl_edge *e, ctl_peer *p);
void edge_voice_on_msg(ctl_edge *e, ctl_peer *p, unsigned type, cr *r);
int edge_voice_ack(ctl_peer *p, uint32_t *got, uint32_t *lost); /* 1: say it */
int edge_voice_ack_due(const ctl_peer *p);
void edge_voice_on_ack(ctl_peer *p, uint32_t got, uint32_t lost);
void edge_voice_stats(const ctl_edge *e, ctl_voice_stats *st);

#endif
