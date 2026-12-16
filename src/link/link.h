/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* liblink: an FSD client on one side, the openfsd v2 network on the other.
 *
 * The C ABI of `openfsd link` (docs/link.md). One olink serves one FSD
 * client at a time and behaves toward it as openfsd's FSD server does; it
 * speaks v2 (UDP, Noise) to the network. Two ways to attach the client:
 *
 *   socket      olink_listen("127.0.0.1:6809"): the client connects over
 *               TCP; loopback addresses only.
 *   in-process  an adapter inside the client hands bytes over directly:
 *               olink_client_open, olink_client_write (bytes from the
 *               client), cfg.to_client (bytes to the client),
 *               olink_client_close.
 *
 * Threads: olink_run and everything not marked otherwise belong to one
 * thread (the one that runs the link, or olink_start's own thread).
 * olink_client_open, olink_client_write, olink_client_close, olink_stop and
 * olink_get_status
 * may be called from any thread. Callbacks run on the link's thread, and
 * must not call back into the link except through those four.
 *
 * ABI rules: the version below changes only by adding at the end of
 * olink_config; a newer library accepts an older cfg.abi. Strings are
 * UTF-8 and NUL-terminated, copied by the library. Only the functions here
 * are exported from the shared library.
 */
#ifndef OPENFSD_LINK_LINK_H
#define OPENFSD_LINK_LINK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(OLINK_BUILD_DLL)
#define OLINK_API __declspec(dllexport)
#elif defined(_WIN32) && defined(OLINK_USE_DLL)
#define OLINK_API __declspec(dllimport)
#elif defined(__GNUC__) && defined(OLINK_BUILD_DLL)
#define OLINK_API __attribute__((visibility("default")))
#else
#define OLINK_API
#endif

#define OLINK_ABI 3

/* P2P preference sent at login (plan: none until the user chose). */
#define OLINK_P2P_UNSET (-1)
#define OLINK_P2P_OFF 0
#define OLINK_P2P_GROUP 1
#define OLINK_P2P_NEARBY 2

/* Log levels for cfg.log. */
#define OLINK_LOG_DEBUG 0
#define OLINK_LOG_INFO 1
#define OLINK_LOG_WARN 2
#define OLINK_LOG_ERROR 3

typedef struct olink olink;

typedef struct {
    unsigned abi;                /* OLINK_ABI */
    /* The network: a join link, or a server address and its key. */
    const char *join_link;       /* "openfsd://host:port#key" */
    const char *server;          /* "host:port" (with server_key) */
    const char *server_key;      /* the server's static key in key text */
    /* State (device key, settings): a private directory; NULL: no device
     * key (the FSD password is sent at every login), P2P from cfg.p2p. */
    const char *state_dir;
    const char *device_name;     /* shown to the user on the server; NULL: "openfsd link" */
    int p2p;                     /* OLINK_P2P_*; UNSET: what state_dir says, else nothing */
    /* In-process client (may be NULL in socket mode). */
    void (*to_client)(void *ud, const char *data, size_t len);
    void (*client_closed)(void *ud, const char *reason); /* the link ended the client connection */
    /* Log lines (process-wide while set; NULL: stderr). */
    void (*log)(void *ud, int level, const char *line);
    int log_level;               /* OLINK_LOG_* (default INFO) */
    void *ud;
    /* ABI 2. */
    /* The resume state: a private file where the link keeps the server's
     * resume token while a session is up, so after a crash of the link (or
     * of the process it lives in) the same CID, callsign and password log
     * back in to the same session within the token's lifetime. Written
     * owner-only, deleted at logoff. NULL: none. */
    const char *resume_file;
    /* Seconds the session is held for the FSD client after it disconnects
     * without logging off (60; 0: log off at once). ABI 1 callers get 60. */
    int hold_s;
    /* ABI 3. */
    /* The account to log in with, whatever CID and password the FSD client
     * sends (a launcher that keeps the account for the user): 0, the
     * client's. The password (or token) is copied and wiped when the link is
     * freed; empty logs in with the device key alone. login_name: the real
     * name to send (NULL: the client's). */
    unsigned login_cid;
    const char *login_password;
    const char *login_name;
    /* The group code for OLINK_P2P_GROUP (docs/p2p.md), stored in state_dir
     * like p2p; NULL: what state_dir says. */
    const char *p2p_group;
} olink_config;

typedef struct {
    int client_connected;        /* an FSD client is attached */
    int online;                  /* logged in to the network */
    int reconnecting;
    char callsign[16];
    unsigned long long lines_in, lines_out, positions_in, positions_out, aliases, resumes;
} olink_status;

/* Fill cfg with defaults (abi, p2p UNSET, log level INFO, hold 60 s). */
OLINK_API void olink_config_init(olink_config *cfg);
/* Create a link. Resolves the server name (blocking). NULL on error; err
 * (may be NULL) gets a message. */
OLINK_API olink *olink_new(const olink_config *cfg, char *err, size_t err_cap);
/* Stop (if started), log off and free. */
OLINK_API void olink_free(olink *k);

/* Socket mode: listen for the FSD client on addr ("127.0.0.1:6809";
 * "[::1]:port"; port 0 picks one). Refuses addresses that are not
 * loopback. Returns the bound port, or -1. */
OLINK_API int olink_listen(olink *k, const char *addr);

/* In-process mode (any thread). open: a client connected (the link answers
 * with $DI through to_client). write: bytes the client sent (any split).
 * close: the client went away (without #DP the session is held for
 * hold_s). 0, or -1 (not running, or a client is attached already / none
 * is). */
OLINK_API int olink_client_open(olink *k);
OLINK_API int olink_client_write(olink *k, const char *data, size_t len);
OLINK_API int olink_client_close(olink *k);

/* Run one pass, waiting at most timeout_ms. 0, or -1 once stopped. */
OLINK_API int olink_run(olink *k, int timeout_ms);
/* Or run on a thread of the library's own until olink_stop. 0 or -1. */
OLINK_API int olink_start(olink *k);
/* Ask olink_run / the thread to return (any thread). */
OLINK_API void olink_stop(olink *k);

OLINK_API void olink_get_status(olink *k, olink_status *out);
/* "openfsd-link <version>" */
OLINK_API const char *olink_version(void);

#ifdef __cplusplus
}
#endif

#endif
