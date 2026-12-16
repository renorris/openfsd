/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a link keeps between runs, in its state directory:
 *
 *   device.key   the device key (Ed25519; app/keys.h format, 0600 on POSIX)
 *   link.conf    settings, one per line:
 *                  p2p off|group|nearby
 *                  p2p-group CODE             the group code for "group"
 *                  device <network> <cid>     the key is registered there
 *
 * <network> is the first server's static key in hex: the device key is
 * registered per account and network. Unknown lines are kept as they are.
 * Writes go to link.conf.new, synced, then renamed over link.conf.
 */
#ifndef OPENFSD_LINK_STATE_H
#define OPENFSD_LINK_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"

#define LNK_STATE_MAX 16384u
#define LNK_P2P_UNSET (-1)

typedef struct {
    char dir[512];
    int p2p;                  /* V2_P2P_* or LNK_P2P_UNSET */
    char p2p_group[33];       /* group code (TOKEN, docs/p2p.md), "" if none */
    char text[LNK_STATE_MAX]; /* the file's other lines */
    size_t n;
} lnk_state;

/* Read dir/link.conf (missing: defaults). 0, or -1 (unreadable, too long). */
int lnk_state_load(lnk_state *s, const char *dir);
int lnk_state_save(const lnk_state *s);
int lnk_state_device_registered(const lnk_state *s, const char *network, uint32_t cid);
/* 0, or -1 if the line does not fit. */
int lnk_state_set_device(lnk_state *s, const char *network, uint32_t cid, int registered);
/* "off", "group", "nearby" -> V2_P2P_*; -1 otherwise. */
int lnk_p2p_parse(const char *s);
const char *lnk_p2p_name(int p2p);
/* Load or create dir/device.key (creating dir). 0 or -1. */
int lnk_state_device_key(const lnk_state *s, uint8_t secret[64]);

/* ---- the resume state (a file of its own, owner-only: app/keys.h) ----------------
 *
 * What resumes the v2 session after the link itself restarts (a crash):
 * the server's resume token, its server and expiry, and a check of the FSD
 * password, so only a client that logs in with the same CID, callsign and
 * password resumes it. Text, one field per line:
 *
 *   # openfsd link resume state. Secret; expires by itself; deleted at logoff.
 *   openfsd-resume-v1
 *   server <4|6> <address, 32 hex digits> <port> <static key, base64url>
 *   session <16 hex digits>
 *   cid <decimal>
 *   role <decimal V2_ROLE_*>
 *   label <callsign>
 *   expires <unix seconds>
 *   check <salt, base64url (16 bytes)> <HMAC-SHA256(salt, password), base64url>
 *   token <base64url>
 *
 * Every line must be there, in any order after the version line; comments
 * and blank lines are ignored. Never logged. */
#define LNK_RESUME_MAX 2048u
typedef struct {
    v2c_resume r;
    uint8_t salt[16];
    uint8_t check[32];
} lnk_resume;

/* HMAC-SHA256(salt, password) into check. */
void lnk_resume_check(const uint8_t salt[16], const char *pw, size_t n, uint8_t check[32]);
/* The file's text; its length, or -1. */
int lnk_resume_format(const lnk_resume *x, char *out, size_t cap);
/* 0 and *x, or -1 (malformed, unknown version). */
int lnk_resume_parse(const char *text, size_t n, lnk_resume *x);

#endif
