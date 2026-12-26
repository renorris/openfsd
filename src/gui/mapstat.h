/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Between the launcher and its map windows (docs/client.md). Each map
 * window is a process of its own, one per network and account. While it
 * runs it rewrites a status file every second, and it reads a command file
 * the launcher may leave for it:
 *
 *   DIR/run/map-NETWORK-CID.json  the map's status (written atomically):
 *       {"state":"online","callsign":"OBS1","auth":"device","traffic":24,
 *        "reason":""}
 *       state: connecting, online, reconnecting, failed or closed
 *       network: what the server calls itself, if it does
 *       language: of the user's account, a tag or "", once the server said
 *       p2p_offered, sweatbox: whether the network has these, once the
 *       server has said
 *       wrong_password: true when the server refused the CID and password
 *       (the sign-in check's file, signin.c)
 *   DIR/run/map-NETWORK-CID.cmd   a command for it: "show" (come to the
 *       front) or "close" (log off and close); it removes the file
 *
 * NETWORK is the first 16 hex digits of the network's key (settings.h).
 * A status file that has not changed for GMS_STALE_S belongs to a map that
 * is gone (it crashed or was killed); a map that closes removes its own.
 * Formatting and parsing are pure; the callers read and write the files.
 */
#ifndef OPENFSD_GUI_MAPSTAT_H
#define OPENFSD_GUI_MAPSTAT_H

#include <stddef.h>
#include <stdint.h>

#include "v2/msg.h"

#define GMS_STALE_S 4.0
#define GMS_MAX 2048u

/* The windows a network can have, each a process of its own. */
enum { GUI_WIN_MAP = 0, GUI_WIN_SWEATBOX, GUI_WINS };

enum { GMS_NONE = 0, GMS_CONNECTING, GMS_ONLINE, GMS_RECONNECTING, GMS_FAILED, GMS_CLOSED, GMS_SLOW };
enum { GMS_CMD_NONE = 0, GMS_CMD_SHOW, GMS_CMD_CLOSE };

typedef struct {
    int state;                    /* GMS_* */
    char label[V2_LABEL_MAX + 1]; /* its callsign */
    int auth;                     /* V2_AUTH_* of the login, -1 none yet */
    unsigned traffic;             /* sessions in view */
    int p2p_offered;              /* the network has peer to peer: 1, 0, -1 not known */
    int sweatbox;                 /* ... a sweatbox, also one that is switched off */
    char network[V2_NETWORK_MAX + 1]; /* what the server calls the network, as it came; "" nothing */
    int language_said;            /* 1: the server said which language the account has: */
    char language[V2_LANGUAGE_MAX + 1u]; /* a tag, "" none */
    unsigned draw_ms;             /* a frame, drawn without a graphics driver; 0 with one */
    int wrong_password;           /* 1: FAILED because the CID or the password is wrong */
    char reason[160];             /* why it failed or is reconnecting */
} gms_status;

/* DIR/run/map-NETWORK-CID plus suffix (".json", ".cmd"; "" for the
 * directory DIR/run itself, cid ignored). 0, or -1 if it does not fit or
 * network is not 64 hex digits. */
int gms_path(const char *dir, const char *network, uint32_t cid, const char *suffix, char *out, size_t cap);
/* The same for the sweatbox window of a network and account: DIR/run/sbx-... */
int gms_path_sbx(const char *dir, const char *network, uint32_t cid, const char *suffix, char *out, size_t cap);
/* The status as JSON: its length, or -1 if it does not fit. */
int gms_format(const gms_status *s, char *out, size_t cap);
/* 0, or -1 (not a status). */
int gms_parse(gms_status *s, const char *text, size_t n);
const char *gms_state_name(int state);
/* A command file's text: GMS_CMD_*. */
int gms_cmd_parse(const char *text, size_t n);
const char *gms_cmd_name(int cmd);

#endif
