/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What an adapter keeps between runs, in its state directory:
 *
 *   device.key   the device key (Ed25519; app/keys.h format, 0600 on POSIX)
 *   resume.state the session, to resume after a crash (below)
 *   link.conf    settings, one per line:
 *                  p2p off|group|nearby
 *                  p2p-group CODE             the group code for "group"
 *                  device <network> <cid>     the key is registered there
 *
 * <network> is the first server's static key in hex: the device key is
 * registered per account and network. Unknown lines are kept as they are.
 * Writes go to link.conf.new, synced, then renamed over link.conf.
 */
#ifndef OPENFSD_ADAPTER_STATE_H
#define OPENFSD_ADAPTER_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"

#define ASTATE_MAX 16384u
#define ASTATE_P2P_UNSET (-1)

typedef struct {
    char dir[512];
    int p2p;                  /* V2_P2P_* or ASTATE_P2P_UNSET */
    char p2p_group[33];       /* group code (TOKEN, docs/p2p.md), "" if none */
    char text[ASTATE_MAX]; /* the file's other lines */
    size_t n;
} astate;

/* Read dir/link.conf (missing: defaults). 0, or -1 (unreadable, too long). */
int astate_load(astate *s, const char *dir);
int astate_save(const astate *s);
int astate_device_registered(const astate *s, const char *network, uint32_t cid);
/* 0, or -1 if the line does not fit. */
int astate_set_device(astate *s, const char *network, uint32_t cid, int registered);
/* "off", "group", "nearby" -> V2_P2P_*; -1 otherwise. */
int astate_p2p_parse(const char *s);
const char *astate_p2p_name(int p2p);
/* Load or create dir/device.key (creating dir). 0 or -1. */
int astate_device_key(const astate *s, uint8_t secret[64]);

/* ---- the resume state (a file of its own, owner-only: app/keys.h) ----------------
 *
 * What resumes the v2 session after the process itself restarts (a crash):
 * the server's resume token, its server and expiry, and a check of the
 * password, so only a client that logs in with the same CID, callsign and
 * password resumes it. Text, one field per line:
 *
 *   # openfsd resume state. Secret; expires by itself; deleted at logoff.
 *   openfsd-resume-v1
 *   server <4|6> <address, 32 hex digits> <port> <static key, base64url>
 *   session <16 hex digits>
 *   cid <decimal>
 *   role <decimal V2_ROLE_*>
 *   label <callsign>
 *   expires <unix seconds>
 *   seq <decimal: the own aircraft's newest state then>
 *   check <salt, base64url (16 bytes)> <HMAC-SHA256(salt, password), base64url>
 *   token <base64url>
 *
 * Every line must be there, in any order after the version line; comments
 * and blank lines are ignored. Never logged.
 *
 * It is replaced atomically, but nobody waits until it is on the disk: it is
 * for a program that crashed, and that does not lose what the system has yet
 * to write. After a power cut the file may be old, empty or damaged; all of
 * that is noticed, and costs one login with the password. Deleting does wait,
 * after zeros were written over it: until the server has heard of the logoff
 * the token is as good as the password. */
#define ASTATE_RESUME_MAX 2048u
typedef struct {
    v2c_resume r;
    uint8_t salt[16];
    uint8_t check[32];
} astate_resume;

/* HMAC-SHA256(salt, password) into check. */
void astate_resume_check(const uint8_t salt[16], const char *pw, size_t n, uint8_t check[32]);
/* The file's text; its length, or -1. */
int astate_resume_format(const astate_resume *x, char *out, size_t cap);
/* 0 and *x, or -1 (malformed, unknown version). */
int astate_resume_parse(const char *text, size_t n, astate_resume *x);
/* The file at path: write its text (n 0: delete it, the session ended). */
void astate_resume_put(const char *path, const char *text, size_t n);
/* And read it: 1 if it holds a state still valid at unix_now, 0 if there is
 * none, -1 if it is unreadable or has expired: delete it. The same for a text
 * that is still to be written. */
int astate_resume_read(const char *path, long long unix_now, astate_resume *out);
int astate_resume_valid(const char *text, size_t n, long long unix_now, astate_resume *out);
/* dir/name. 0, or -1 if it does not fit. */
int astate_path(const astate *s, const char *name, char *out, size_t cap);
/* The device key is (or no longer is) registered for this account on this
 * network: note it, and save if that changed. */
void astate_remember(astate *s, const char *network, uint32_t cid, int registered);

#endif
