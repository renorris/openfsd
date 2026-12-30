/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airports for the sweatbox: all of them, from one file that the server fetches once and reads piece by piece
 * (docs/operations.md, "Airports for the sweatbox"; sweatbox/aptpack.h: how it is laid out).
 *
 * The file is a release of our own, made from X-Plane 12's Global Airports by tools/airports.py. Its data is under the GNU
 * General Public License, version 2. So nothing is fetched before an administrator accepted that: in the web settings, in
 * openfsdctl, or with OPENFSD_AIRPORTS=accept-gpl-2.0. The store keeps who did and when, and in a cluster it counts for
 * all of its servers, each of which fetches a copy of its own.
 *
 * What to fetch is pinned here: name, size and SHA-256. curl fetches it, as a child process on a thread that is there for
 * nothing else and ends with it. What has arrived stays when it breaks off, also over a restart. Only a file with the right
 * checksum gets its name, with one rename. When a newer version of openfsd has another pin, the file from before is in use
 * until the new one is there.
 *
 * Or the server is given a file that somebody else looks after (OPENFSD_AIRPORTS_FILE), which many servers can share: that
 * one is only read, never written or deleted, nothing is put beside it, and a new one in its place is noticed.
 *
 * All of it is the loop thread's. The disk is read on the worker threads, for whoever asks; the list of all airports is in
 * memory (7 MB) while somebody holds it and a minute longer. Without anybody who asks there is nothing here that runs, waits or
 * takes memory, but for the download and the pause after one that failed.
 */
#ifndef OPENFSD_APP_AIRPORTS_H
#define OPENFSD_APP_AIRPORTS_H

#include "core/buf.h"
#include "core/text.h"
#include "net/loop.h"
#include "net/workers.h"
#include "store/store.h"
#include "sweatbox/aptdat.h"

#define AIRPORTS_LICENCE "GPL-2.0"                 /* what is accepted, in the HTTP API */
#define AIRPORTS_ACCEPT "accept-gpl-2.0"           /* and in OPENFSD_AIRPORTS */
#define AIRPORTS_KEY "AIRPORTS_LICENCE"            /* in the store's configuration: "gpl-2.0 accepted CID UNIXTIME" */
#define AIRPORTS_KEY_SETTING "AIRPORTS_LICENCE_BY_SETTING" /* the first time a server's settings said it */

#define AIRPORTS_PAUSE_MS (60 * 1000)              /* after a failure; doubles up to */
#define AIRPORTS_PAUSE_MAX_MS (6 * 3600 * 1000)
#define AIRPORTS_PAUSE_WRONG_MS (3600 * 1000)      /* at least, after a file that is not the right one */
#define AIRPORTS_KEEP_MS (60 * 1000)               /* the list, once nobody holds it any more */
#define AIRPORTS_UNCLAIMED_MS (30 * 1000)          /* an airport's text that nobody asks for again */
#define AIRPORTS_LOOK_MS (30 * 1000)               /* how old a look at OPENFSD_AIRPORTS_FILE may be, when somebody asks */
#define AIRPORTS_TEXTS 4                           /* airports that are read at the same time */
#define AIRPORTS_SPARE_BYTES (200ull * 1000 * 1000) /* left free on the disk */

/* A file to fetch. */
typedef struct {
    const char *name;        /* "airports-1.bin": in the folder, and in the release */
    const char *title;       /* "Global Airports of X-Plane 12.4.4-r2" */
    const char *date;        /* the data's */
    const char *url;
    unsigned long long size;
    const char *sha256;      /* 64 hexadecimal digits */
} airports_pin;

enum { AIRPORTS_ASK, AIRPORTS_ACCEPTED, AIRPORTS_NEVER }; /* OPENFSD_AIRPORTS: "" or "ask", AIRPORTS_ACCEPT, "off" */

typedef struct {
    int mode;
    const char *dir;            /* a folder for nothing else; it is made when something comes into it */
    const char *file;           /* OPENFSD_AIRPORTS_FILE; NULL or "": there is none */
    const char *url;            /* OPENFSD_AIRPORTS_URL: another place of the same file; NULL or "": the pin's */
    /* For tests; 0 and NULL otherwise. */
    const airports_pin *pins;   /* the newest first */
    size_t npins;
    const char *curl;           /* the program; NULL: the installed curl */
    long long (*now_ms)(void);  /* loop_now_ms */
} airports_config;

typedef struct airports airports;

/* What OPENFSD_AIRPORTS says, or -1. */
int airports_mode(const char *value);
/* NULL if it can be fetched from there, else what is wrong with the address. */
const char *airports_url_problem(const char *url);
/* The licence's text: what an administrator accepts. */
slice airports_licence(void);

/* w: where files and the store are read. Looks at what is on the disk and in the store, and does nothing else yet.
 * NULL: no memory, or a bad address. */
airports *airports_new(loop *l, workers *w, store *db, const airports_config *c);

/* ---- the licence --------------------------------------------------------------- */

typedef struct {
    int accepted;
    int cid;                 /* who said so last; 0: nobody yet, or the server's settings */
    long long at;            /* Unix seconds; 0: nobody yet */
} airports_record;

/* Any thread: OPENFSD_AIRPORTS and OPENFSD_AIRPORTS_FILE, which never change. */
int airports_setting(const airports *a);  /* AIRPORTS_ASK: administrators decide. Else what they say does not count */
int airports_own_file(const airports *a); /* 1: there is nothing to delete here either */

/* Worker threads: an administrator accepts the licence, or takes that back and wants the data gone. Written to the store and
 * its audit log. Accepted twice, the first one stays. 0, or -1. */
int airports_record_write(store *db, int accept, int cid, long long now, airports_record *out);
/* Loop thread, with what was written: accepted, the download begins; taken back, the file is deleted. */
void airports_set_record(airports *a, const airports_record *r);
/* The store's configuration has changed (another server of the cluster wrote to it): look what it says now. */
void airports_reload(airports *a);
/* Do not wait for the end of the pause after a failure. */
void airports_again(airports *a);

/* ---- what there is ------------------------------------------------------------- */

/* The same as V2SRV_APTS_* in v2srv/v2srv.h. */
enum { AIRPORTS_OFF, AIRPORTS_COMING, AIRPORTS_READY, AIRPORTS_FAILED };

/* Why there are none. */
enum {
    AIRPORTS_WHY_NONE,
    AIRPORTS_WHY_NO_CURL,
    AIRPORTS_WHY_CONNECTION,
    AIRPORTS_WHY_NOT_THERE,  /* the address has no such file */
    AIRPORTS_WHY_CHECKSUM,
    AIRPORTS_WHY_SPACE,      /* why_mb: so much is needed */
    AIRPORTS_WHY_WRITE,
    AIRPORTS_WHY_MEMORY,
    AIRPORTS_WHY_READ,       /* the right file, and still it cannot be read */
    AIRPORTS_WHY_NO_FILE,    /* OPENFSD_AIRPORTS_FILE is not there */
    AIRPORTS_WHY_BAD_FILE    /* it is no pack, or damaged */
};

typedef struct {
    int state;               /* AIRPORTS_OFF ... */
    int percent;             /* AIRPORTS_COMING */
    int mode;
    int own_file;            /* OPENFSD_AIRPORTS_FILE: nothing is fetched here, or deleted */
    int by_setting;          /* the server's settings accept the licence */
    airports_record record;  /* when and by whom it was accepted, or taken back */
    char title[96], date[11]; /* of the file that is there, else of the one that would be fetched; "" is unknown */
    unsigned long long size; /* of that file, in bytes */
    unsigned long airports;  /* in it; 0: unknown */
    int newer;               /* the file that is there is from before; the one of this version is on its way */
    int why;                 /* AIRPORTS_FAILED, or a newer one that did not come */
    unsigned why_mb;
    char host[128];          /* where it is fetched from */
} airports_info;
void airports_get(airports *a, airports_info *out);
/* The sentence for it, in somebody's language. */
void airports_why(const airports_info *i, text_lang lang, char *out, size_t cap);

/* ---- for the sweatbox: v2srv_config's apts_* (v2srv/v2srv.h), ctx: the airports --------------- */

int airports_state(void *ctx, int *percent);
/* The list. 1: *out, which the caller holds until airports_index_done; 0: on its way, ask again; -1: not now. */
int airports_index(void *ctx, const aptdat_index **out);
void airports_index_done(void *ctx, const aptdat_index *x);
/* An airport's rows, behind what the apt.dat has before its first one. id: aptdat_entry.id; where no airport has that, an ICAO or
 * FAA code will do. 1: malloc'd, the caller's; 0: on its way, ask again; -1: there is no such airport; -2: not now. */
int airports_text(void *ctx, const char *id, char **text, size_t *len);

/* ---- the loop ------------------------------------------------------------------- */

/* How long the loop may wait until airports_threads_tick has something to do: max_ms (< 0: no limit), or less. */
int airports_threads_wait_ms(airports *a, long long now_ms, int max_ms);
void airports_threads_tick(airports *a, long long now_ms); /* every pass */
void airports_threads_rest(airports *a);                   /* the server is empty: gives back all that nobody holds */

void airports_metrics_cb(void *ctx, buf *out);  /* the openfsd_airports_* series; nothing without an accepted licence */
void airports_stop(airports *a);                /* kills what runs; from now on nothing is fetched or read */
void airports_free(airports *a);                /* after the workers have stopped, and all who held a list */

#endif
