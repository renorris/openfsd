/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the launcher and the adapter DLL tell each other, and the launcher's
 * command line and status.json. Pure: no I/O, tested everywhere. */
#ifndef OPENFSD_ADAPTERS_NATIVE_WIRE_H
#define OPENFSD_ADAPTERS_NATIVE_WIRE_H

#include <stddef.h>
#include <stdint.h>

#include "client.h"
#include "core/buf.h"

/* exit codes of the launcher */
enum { OAN_EXIT_OK = 0, OAN_EXIT_USAGE = 2, OAN_EXIT_UNSUPPORTED = 3, OAN_EXIT_ADAPTER = 4, OAN_EXIT_CRASHED = 5 };

/* ---- the command line (the same for every adapter) ----------------------- */

typedef struct {
    const char *join, *name, *network, *p2p_group, *state, *client;
    const char *voice;      /* the user's settings for voice, voice.conf (src/voice/conf.h) */
    const char *language;   /* that the user chose in openfsd's client, a tag */
    int p2p;                /* OA_P2P_* */
    uint32_t cid;
    int hold_s;
    int password_stdin, headless, no_dialogs, no_prepare;
    int rest;               /* argv index of the first client option; argc: none */
} oan_opts;

/* argv in UTF-8, argv[0] the program. 0, or -1 with the reason. */
int oan_opts_parse(int argc, char *const *argv, const oan_product *p, oan_opts *o, char *why, size_t cap);
/* s in out, cut to cap - 1 bytes: a part of something long for a message. Returns out. */
const char *oan_part(char *out, size_t cap, const char *s);
/* One argument, preceded by a space unless b is empty, quoted the way Windows programs take it apart. */
void oan_quote_arg(buf *b, const char *arg);

/* Text from the network or the command line, made fit to show: valid UTF-8, control and formatting
 * characters out, runs of spaces one, trimmed, at most max_chars characters and cap - 1 bytes. */
void oan_clean_text(const char *in, char *out, size_t cap, size_t max_chars);
#define OAN_NETWORK_CHARS 48u
/* The network's name to show: --network, or the host of the join link. */
void oan_network_name(const char *network, const char *join, char *out, size_t cap);

/* ---- pipes ---------------------------------------------------------------
 * Frames: type and payload length, both 32-bit in host order (the two
 * processes are of one build). */

#define OAN_FRAME_MAX 65536u
enum {
    OAN_F_SETTINGS = 1,     /* launcher -> DLL, once: JSON */
    OAN_F_READY = 2,        /* DLL -> launcher: hooks are in, let the client run */
    OAN_F_FAILED = 3,       /* stop the client, or, when it runs already: it was ended; text: why */
    OAN_F_REMOVED = 6,      /* a gate was taken out and the client was ended; text: the gate's name */
    OAN_F_LOST = 7,         /* a pass was taken out and the adapter is off; text: its name */
    OAN_F_STATUS = 4,       /* oan_status */
    OAN_F_DISABLED = 5      /* the adapter was turned off; text: why */
};

/* The block the DLL's entry point gets, written into the client's memory. */
#define OAN_START_MAGIC 0x314e414fu
typedef struct {
    uint32_t magic, abi;
    uint64_t in, out;       /* the inherited pipe handles */
    uint32_t main_tid, reserved;
} oan_start;

#define OAN_PASSWORD_MAX 1024u
typedef struct {
    char join[1024], client_dir[1100], state_dir[1100], version[64], name[256], network[256], p2p_group[128];
    char password[OAN_PASSWORD_MAX + 1u];
    char voice[1100];       /* "": none given */
    char language[36];      /* chosen: in openfsd's client; else the computer's */
    int32_t language_chosen;
    int32_t p2p, hold_s;
    uint32_t cid, build;
} oan_wire_settings;

void oan_settings_put(buf *b, const oan_wire_settings *s);
int oan_settings_get(slice in, oan_wire_settings *s); /* 0, or -1: s is cleared */

/* ---- status.json --------------------------------------------------------- */

typedef struct {
    uint32_t attached, client_connected, online, reconnecting;
    uint32_t peers, peers_direct, rtt_ms;
    uint32_t voice;         /* OA_VOICE_* */
    uint64_t messages_in, messages_out, states_in, states_out, resumes;
    char callsign[16];
    char voice_error[256];  /* what is wrong with the sound devices, for the user, or "" */
} oan_status;

/* v: NULL when there is no session. */
void oan_status_from(oan_status *out, const oa_status *in, const oa_voice_status *v);
/* The word status.json has for OA_VOICE_*. */
const char *oan_voice_name(uint32_t state);
/* error: NULL or "" for none. preparing: oan_prepare.text while that program runs, else NULL. */
void oan_status_json(buf *b, const oan_status *s, int stopped, const char *error, const char *preparing);

/* "This version of Example Radar is not supported yet. The adapter works with versions 1.0 and 1.1.
 * [the product's own sentence.] If your version is newer than that, ..." */
void oan_unsupported_text(const oan_product *p, char *out, size_t cap);

#endif
