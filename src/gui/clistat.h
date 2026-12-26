/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A client's row on the launcher (docs/client.md "Your clients"): what its
 * adapter's status file says, and from that, the adapter list and what is
 * installed, the row's state, its words and its button. Pure, so every case
 * is a unit test; clients.c gathers the facts.
 *
 * The status file (docs/adapters.md "The launch contract") is one JSON
 * object an adapter rewrites every second. Read here: client_connected,
 * online, reconnecting, callsign, stopped, error, preparing with message: a
 * program of the client's own, its first set-up say, is open and has to end
 * before the client starts; and voice with voice_error. The texts are for the
 * user, and untrusted.
 * updates_told, optional: whether error, about a client that is not
 * supported, ends with how support for it comes, so that the row does not say
 * it a second time. Without it that goes by the client (adapters.h,
 * tells_updates), as the adapters did when there was no such field.
 */
#ifndef OPENFSD_GUI_CLISTAT_H
#define OPENFSD_GUI_CLISTAT_H

#include <stddef.h>

#include "gui/adapters.h"
#include "gui/settings.h"
#include "gui/model.h"

#define GCS_STALE_S 4.0      /* a status file older than this is from an adapter that has gone */
#define GCS_START_S 60.0     /* how long a start may take before the row says so */
#define GCS_SLOW_S 15.0      /* and before it says that the first one can take longer */
#define GCS_FRESH_ERR_S 600.0 /* a failure is worth showing this long */
#define GCS_END_S 3.0        /* an adapter that said why it ends is given this long to end */
#define GCS_EXIT_UNSUPPORTED 3 /* the contract's exit code: this build of the client is not supported */

#define GCS_SAY_MAX 520u /* what an adapter says is cut to this, the final 0 included */

/* How the client stands with voice: "voice" in the file, one of these words.
 * An adapter without voice says nothing or "off": the row does not either. */
enum {
    GCS_VOICE_OFF = 0, /* "off", or a word not known here */
    GCS_VOICE_OFFLINE,
    GCS_VOICE_NONE,      /* the network has none */
    GCS_VOICE_ELSEWHERE, /* another program has it for this account */
    GCS_VOICE_LISTEN,    /* hears, cannot talk yet */
    GCS_VOICE_READY,
    GCS_VOICE_MUTED,     /* by a supervisor */
    GCS_VOICE_CUT        /* talked too long: until the key is let go */
};

typedef struct {
    int have;   /* there is one, and it parses */
    double age; /* seconds since it was written */
    int client_connected, online, reconnecting, stopped, preparing;
    int updates_told; /* 1, 0, or -1: it does not say */
    char callsign[16];
    char error[GCS_SAY_MAX], message[GCS_SAY_MAX]; /* one line of plain text */
    int voice;  /* GCS_VOICE_* */
    char voice_error[GCS_SAY_MAX]; /* a sound device is missing, say; "" for nothing */
} gcs_file;

/* An adapter's arguments after its program (docs/adapters.md "The launch
 * contract"), NULL at the end. network, client_dir, voice (the settings
 * for voice, a file) and language (that the user chose): "" to leave them out.
 * Their number, or 0 if argv has not room for GCS_ARGS_MAX. */
#define GCS_ARGS_MAX 24u
size_t gcs_args(const char **argv, size_t cap, const gset_net *n, const char *cid, const char *state,
                const char *network, const char *client_dir, const char *voice, const char *language);
/* An adapter ("2.1.0") is of the same release as this client ("v2.1.0"), so it
 * knows every option there is. Older ones refuse what they do not know. */
int gcs_same_release(const char *client, const char *adapter);

/* 0, or -1 (not a status; f->have is 0). The age is the caller's. */
int gcs_parse(gcs_file *f, const char *text, size_t n);
/* The file is of a client that is open or being prepared; proc: the process
 * this launcher started for it still runs. A preparation has no time limit
 * while it does: the user may be reading a licence. */
int gcs_live(const gcs_file *f, int proc);

enum {
    GCS_ABSENT = 0,  /* the client is not on this computer */
    GCS_NONE,        /* it is, but has no adapter (yet) */
    GCS_READY,       /* one press away (the adapter may still have to come) */
    GCS_WORKING,     /* the adapter is being downloaded */
    GCS_STARTING,
    GCS_PREPARING,   /* a program of the client's own is open first */
    GCS_RUNNING,     /* the client runs, not online */
    GCS_ONLINE,
    GCS_UNSUPPORTED, /* this version of the client is not supported yet */
    GCS_FAILED
};
enum { GCS_LIST_UNKNOWN = -1, GCS_LIST_NO = 0, GCS_LIST_YES = 1 };

typedef struct {
    const gad_info *a;
    int found;               /* the client is on this computer */
    const char *version;     /* its version, "" unknown */
    const char *installed;   /* the adapter's version here, "" none */
    int listed;              /* GCS_LIST_*: the adapter list has one for this computer */
    const char *supports;    /* the client versions the listed adapter works with, "" unknown */
    int working, percent;    /* a download for it runs; -1 unknown */
    const char *why;         /* the last install failed: why, else "" */
    gcs_file file;
    double since_start;      /* seconds since this launcher started it, < 0 never */
    int alive;               /* that process still runs */
    int exit_code;           /* what it ended with, -1: did not, or unknown */
    int seen;                /* it has written a status since that start */
    int no_window;           /* the system says that it has no window yet */
    int looking;             /* looking for a newer adapter */
    const char *on;          /* the network it runs on when that is not the one shown, else "" */
    int windows;             /* this computer runs Windows adapters */
} gcs_in;

typedef struct {
    int state;       /* GCS_* */
    char text[GCS_SAY_MAX + 700u]; /* the line under the name */
    int warn;        /* online, but something is wrong with voice */
    char button[96]; /* "Fly with vPilot" */
    int enabled;
} gcs_out;

/* The window of a client that was started, looked for now and then. The app
 * puts it in front of its own, where the user has just pressed the button:
 * once a start, when its first window is there, and only if the user is
 * still in the app. All zero at the start. */
typedef struct {
    int there; /* it has one, or had */
} gcs_window;
/* found: 1 it has a window, 0 none, -1 the system does not say; in_front:
 * the user is in the app. 1: bring the window to the front now. */
int gcs_window_step(gcs_window *w, int found, int in_front);

#define GCS_VERSIONS_MAX 300u
void gcs_versions(const char *list, char out[GCS_VERSIONS_MAX]); /* "a b c" as "a, b and c" */
void gcs_decide(const gcs_in *in, gcs_out *out);

#endif
