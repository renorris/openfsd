/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Unique callsigns for one client (docs/adapters.md).
 *
 * Clients know everyone by callsign and assume callsigns are unique; v2
 * labels are not. This table holds, for one client, the sessions it knows
 * and the name it knows each by:
 *
 *   - a label nobody else in the table uses is shown as it is;
 *   - a duplicate gets <label>_<n> (n = 2, 3, ...), cut so the whole name
 *     stays within the callsign rule (2..10 of A-Z 0-9 - _), the same form
 *     openfsd's plaintext listener uses for server-side aliases;
 *   - the client's own callsign is always its own: another session with the
 *     same label gets an alias;
 *   - a name is stable: a session keeps it while it is in view, and for
 *     known_ms after it leaves (it gets the same name back if it returns);
 *   - a released name is held for hold_ms before another session may take
 *     it, so the client has dropped the old one before a different one
 *     appears under that name. Who logged off does not come back under
 *     that session, so their name is free at once (alias_gone).
 *
 * Sessions enter the table from a bind (in view), from a label search
 * (addressed by the client but out of view) or when a message arrives from
 * a session never seen (named by the server, or by a placeholder if it says
 * no name, see alias_stranger).
 * No I/O; time is passed in (ms, any monotonic clock).
 */
#ifndef OPENFSD_ADAPTER_ALIAS_H
#define OPENFSD_ADAPTER_ALIAS_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define ALIAS_NAME_MAX 10u

enum { LA_VIEW = 1, LA_KNOWN = 2 };

typedef struct {
    uint64_t session;
    char label[ALIAS_NAME_MAX + 1]; /* the v2 label */
    char name[ALIAS_NAME_MAX + 1];  /* what the client calls it; "" = none (lost to another session) */
    uint8_t state;                /* LA_VIEW, LA_KNOWN */
    uint8_t kind;                 /* V2_ROLE_* */
    uint8_t seen;                 /* has been in view */
    uint8_t gone;                 /* LA_KNOWN: the session has ended */
    uint32_t since;               /* LA_KNOWN: when it left the view, or was last heard of */
} alias;

typedef struct {
    alias *e;
    size_t n, cap;
    char own[ALIAS_NAME_MAX + 1];
    uint64_t own_session;
    uint32_t hold_ms;  /* a released name is held this long from other sessions (60 s) */
    uint32_t known_ms; /* a session out of view keeps its name this long (10 min) */
} aliases;

void alias_init(aliases *t, uint32_t hold_ms, uint32_t known_ms);
void alias_free(aliases *t);
/* The client's own callsign and (once known) session. */
void alias_set_own(aliases *t, const char *callsign, uint64_t session);

/* Results of alias_bind. */
enum {
    LA_SAME = 0,    /* already in view under this name: nothing to tell the client */
    LA_NEW = 1,     /* new to the client (or back in view): announce it */
    LA_RENAMED = 2, /* its label changed: *old_name (if set) leaves, the new name enters */
    LA_FAIL = -1    /* no valid name (out of memory, or no free suffix) */
};

/* A session is in view with this label. *name is set to its name. */
int alias_bind(aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now, const char **name,
                   char old_name[ALIAS_NAME_MAX + 1]);
/* It left the view: its name is kept (LA_KNOWN). */
void alias_unbind(aliases *t, uint64_t session, uint32_t now);
/* The same, and the session has ended. */
void alias_gone(aliases *t, uint64_t session, uint32_t now);
/* Learned from a label search: known by this label, not in view. Returns
 * its name or NULL. */
const char *alias_learn(aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now);
/* A session never seen sent something: UNKNOWN, UNKNOWN_2, ... (unique in the
 * table, so an answer reaches it). Returns the name. */
const char *alias_stranger(aliases *t, uint64_t session, uint32_t now);

/* The same person under a new session id (it logged in again, not resumed). */
void alias_move(aliases *t, uint64_t from, uint64_t to);
/* Sessions out of view are gone (we logged in again, not resumed: after a
 * server restart nobody keeps their id): their names stay held for hold_ms,
 * but address nobody. */
void alias_forget_away(aliases *t);

/* Name -> session (the own callsign included). 0 and *session, or -1. */
int alias_session(const aliases *t, slice name, uint64_t *session);
/* Session -> name, NULL if the client has no name for it. */
const char *alias_name(const aliases *t, uint64_t session);
alias *alias_find(aliases *t, uint64_t session);

/* Forget out-of-view sessions older than known_ms. */
void alias_expire(aliases *t, uint32_t now);

/* The alias form, for tests: label with suffix k (k >= 2), within the rule.
 * Returns the length written to out (NUL-terminated), 0 if impossible. */
size_t alias_form(const char *label, unsigned k, char out[ALIAS_NAME_MAX + 1]);

#endif
