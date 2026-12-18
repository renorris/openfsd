/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 interop in all-in-one mode: how the v2 server (src/v2srv/) and the
 * plaintext FSD server see each other. Loop thread only.
 *
 * Every v2 session has a peer here: a session without a socket, registered
 * under an FSD alias (its label, or the label with a suffix when another
 * client already uses it, so plaintext clients never see two identical
 * callsigns). The v2 server feeds the peer FSD lines it renders from the v2
 * session's messages and model (fsd_peer_input), and FSD routes them as if
 * the peer had sent them, but to plaintext clients only: v2 sessions get
 * every message from the v2 server itself. Lines FSD delivers to a peer
 * (text, flight plans, ATC data from plaintext clients, kills) go to the
 * owner through the `line` hook, which turns them into v2 messages.
 *
 * Every online session, plaintext or peer, has a 64-bit session id: the
 * server's edge number in the top 16 bits and 48 random bits.
 */
#ifndef OPENFSD_FSD_PEER_H
#define OPENFSD_FSD_PEER_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "fsd/control.h"

struct session;
typedef struct session fsd_peer;

/* Hooks the v2 server installs. None may call into the FSD server
 * synchronously except where noted; they run inside FSD handling. */
typedef struct {
    void *ud;
    /* A line FSD delivered to a peer (without CRLF). user: fsd_peer_info.user. */
    void (*line)(void *ud, void *user, const char *line, size_t n);
    /* FSD closed a peer (kill, kick, disconnect by CID). The peer is gone
     * when this returns; the owner closes its v2 session later. */
    void (*closed)(void *ud, void *user, const char *why);
    /* A plaintext client logged in / out (after registration / before the
     * delete is broadcast). */
    void (*client_login)(void *ud, uint64_t id, const fsd_online *o);
    void (*client_logout)(void *ud, uint64_t id);
    /* A plaintext client reported a position (@ ^ #SL #ST %), the line as
     * received without CRLF. */
    void (*client_position)(void *ud, uint64_t id, slice line);
    /* A plaintext controller amended the plan of a peer (a v2 pilot): the
     * $AM fields after the aircraft, as they were relayed. */
    void (*plan)(void *ud, void *user, slice fields);
    /* A plaintext controller's ATC line that FSD accepted and routed:
     * handoffs ($HO $HA), track data ($CQ IT DR HT TA FA BC SC VT GD) and
     * #PC CCP shared state. Once per line, without CRLF. */
    void (*atc)(void *ud, uint64_t id, slice line);
    /* A controller amended the plan of a callsign nobody online uses (the
     * $AM target): 0 if the v2 server keeps a plan for that callsign now
     * (made or changed from this amendment when it came from a plaintext
     * controller, not a peer), so FSD relays the $AM; -1: "No such
     * callsign". */
    int (*plan_absent)(void *ud, uint64_t from, int from_peer, slice callsign, slice fields);
    /* Plaintext controller query for a callsign not in the registry. */
    int (*plan_lookup)(void *ud, slice callsign, buf *fields, char code[5]);
} fsd_peer_hooks;

void fsd_set_peer_hooks(fsd_server *s, const fsd_peer_hooks *h);

typedef struct {
    uint64_t id;            /* the v2 session id (unique, never 0) */
    const char *label;      /* the v2 label (a valid FSD callsign) */
    int cid;
    const char *real_name;
    int rating, max_rating;
    int is_atc;
    int sim_type;
    const char *client_name;
    const char *ip;
    void *user;
} fsd_peer_info;

/* Register a peer and announce it (#AP / #AA) to plaintext clients. NULL if
 * no alias is free or out of memory. */
fsd_peer *fsd_peer_add(fsd_server *s, const fsd_peer_info *info);
/* Unregister (plaintext clients get the delete) and free; no closed hook. */
void fsd_peer_remove(fsd_peer *p, const char *why);
/* The callsign plaintext clients know the peer by. */
const char *fsd_peer_alias(const fsd_peer *p);
/* A new label: a new alias (delete and add for plaintext clients). 0 or -1. */
int fsd_peer_relabel(fsd_peer *p, const char *label);
/* Handle one line (without CRLF, source = the alias) as if the peer sent
 * it. Errors FSD would answer go to the `line` hook. */
void fsd_peer_input(fsd_peer *p, slice line);
/* Update the peer's frequency / position fields without routing anything
 * (used while no plaintext client is online). */
void fsd_peer_set_atc(fsd_peer *p, int facility, const char *frequency);

/* A session id for a new v2 session: this server's edge number and 48
 * random bits, not in use by any online session. */
uint64_t fsd_new_session_id(fsd_server *s);

/* Plaintext clients online (peers excluded). */
size_t fsd_real_online(fsd_server *s);
size_t fsd_peer_count(fsd_server *s);

/* Session id <-> FSD callsign, for every online session. */
int fsd_id_of(fsd_server *s, slice callsign, uint64_t *id);
/* Writes the callsign (no NUL) and returns its length, or -1. */
int fsd_callsign_of(fsd_server *s, uint64_t id, char *out, size_t cap);
/* 1 if id is a plaintext client. */
int fsd_id_is_real(fsd_server *s, uint64_t id);
/* A line handled as if the plaintext client id sent it (the server acting
 * for that controller: its facility automation), and sent to that client
 * too, which did not send it. -1 if no such client. */
int fsd_input_as(fsd_server *s, uint64_t id, slice line);
/* fsd_find_id (the view of one session by id) is in fsd/control.h. */

/* A plan for a plaintext pilot that was kept for its callsign before it
 * connected: it becomes the pilot's plan (replacing one relinked or filed
 * meanwhile), is stored and is announced to every controller as if just
 * filed. 0, or -1 (no such plaintext pilot). Not from inside a hook. */
int fsd_plan_attach(fsd_server *s, uint64_t id, const char *plan);

/* A kept plan from another edge, for local plaintext controllers. */
void fsd_plan_announce(fsd_server *s, slice callsign, slice fields);

/* Internal: the position hook from the FSD handlers. */
void fsd_peer_position_hook(fsd_server *s, struct session *from, slice line);
/* A plaintext controller's accepted ATC line (hooks.atc). */
void fsd_peer_atc_hook(fsd_server *s, struct session *from, slice line);

#endif
