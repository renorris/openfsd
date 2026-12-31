/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An operator's side of the sweatbox: see sweatbox.h. What the server says
 * is kept as it comes (SWEATBOX_STATE's records); everything here is
 * bounded, whatever a server sends. */
#include <stdlib.h>
#include <string.h>

#include "client/internal.h"
#include "client/sweatbox.h"
#include "core/text.h"
#include "text/client.h"

#define ANSWER_MS 15000     /* a command without an answer, a transfer without progress */
#define PENDING_MAX 64u     /* commands waiting for their answers */
#define TRANSFERS_MAX 16u   /* files each way, the one under way included */
#define TAKE_MAX 4u         /* fetched files nobody took: the oldest makes room */
#define SESSIONS_MAX 256u
#define AIRCRAFT_MAX 2000u
#define FILES_MAX 8192u
#define AIRPORTS_MAX 64u    /* of a session: more than any server has */
#define FIND_MS 250         /* from one search for airports to the next, */
#define PLACES_AGAIN_MS 60000 /* the list of all airports, when the server could not send it */
#define FIND_AGAIN_MS 3000  /* and to the same once more when the server had not got its list yet */
/* Pieces of an upload wait here, not in the stream: a command typed
 * meanwhile goes out after this much at most. */
#define STREAM_BACKLOG (2u * V2_SBX_BODY_MAX)
/* Below what the server allows (docs/protocol-v2.md, "Sweatbox"). */
#define PIECES_PER_S 32
#define PIECES_BURST 8
/* A server writes navigation data into its database in many small parts: so many bytes a millisecond more to wait. */
#define STORE_PER_MS 64u

typedef struct {
    uint32_t cmd;
    long long at;
} pending;

typedef struct {
    uint32_t cmd;
    uint8_t kind;
    char name[V2_SBX_FILENAME_MAX + 1];
    char *data;
    size_t n, done;          /* n: all of it, 0 not known yet (a fetch) */
    int started, complete;   /* complete: all pieces are here, or sent */
    size_t backlog;          /* the stream's, when it last moved */
    long long at;            /* the last progress */
} transfer;

typedef struct {             /* what else there is about an aircraft, each NULL: nothing yet */
    uint64_t session;
    v2_sbx_route *route;
    v2_sbx_route *was;       /* the one before it: the server says first where it goes now, and then that it goes there, which may be
                              * in the next snapshot */
    int was_ok;              /* that has not been said yet */
    uint32_t nroute;
    v2_sbx_fms *fms;
    v2_sbx_fms_line *line;
} more;

typedef struct {             /* a file of the session on its way */
    char *p;
    size_t n, have;
} live;

typedef struct {             /* airports by code or name: sbxc_find */
    char look[64], asked[64], found_for[64]; /* what to look for, what the server was asked, and what found is about; "": none */
    uint32_t cmd;            /* the command that asked, 0: it has its answer */
    long long at;            /* when it went */
    v2_sbx_found found;
} search;

/* What the server before told of and this one has not yet (sbxc_again). */
typedef struct {
    uint8_t kind;            /* V2_SBX_K_*: SESSION, CURRENT, AIRCRAFT, FILE, AIRPORT */
    uint64_t id;             /* of a session or an aircraft; of a file its kind and the owner's CID */
    char name[V2_SBX_FILENAME_MAX + 1];
} untold;

struct sbxc {
    sbxc_view v;
    size_t capsessions, capac, capfiles;
    more *more;              /* of aircraft that taxi, fly by a plan, or did */
    size_t nmore, capmore;
    int nav;                 /* SBXC_NAV_* */
    int airports;            /* sbxc_say_airports */
    size_t capairports;
    uint32_t layouts;        /* counts them: sbxc_airport.gen */
    uint32_t primary;        /* the gen of the one that is sbxc_view.airport, 0: there is none */
    search search[SBXC_FINDS];
    long long due;           /* pieces of files sent: when the last of them is paid for, in 1/PIECES_PER_S ms */
    int online, supported;
    int stale;               /* the view is of an earlier connection: the first SERVER clears it, */
    int again;               /* or with this only what is not told again goes, some time later */
    int same_nav;            /* the next navigation data may be what it has */
    untold *old;
    size_t nold;
    long long old_at, old_since; /* one of them was told again; the first SERVER came */
    uint32_t last_cmd;
    uint32_t watch;          /* the number of our own `watch`, 0: answered */
    long long watch_at;
    pending wait[PENDING_MAX];
    size_t nwait;
    transfer up[TRANSFERS_MAX], down[TRANSFERS_MAX], taken[TAKE_MAX];
    size_t nup, ndown, ntaken;
    uint32_t dropped[2u * TRANSFERS_MAX]; /* transfers given up: what still comes about them is nobody's */
    size_t ndropped;
    int want_places;         /* sbxc_want_places */
    int places_old;          /* the list is that of before: another one is to come */
    uint32_t places_cmd;     /* the number of what asked for the list, 0: nothing did */
    long long places_at;     /* when that went, or its newest piece came; or when there was none */
    live apt, navdata, places;
    char apt_of[V2_SBX_FILENAME_MAX + 1]; /* whose layout apt is: the name in its first piece */
    sbxc_line *line;         /* a ring once it is SBXC_LINES long */
    size_t nline, capline, first;
    uint64_t seq;
};

/* ---- small things ----------------------------------------------------------- */

static void copy_z(char *dst, size_t cap, const char *src, size_t n)
{
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* The place of key in a sorted array: 1 it is there, 0 it goes there. */
static int find_at(const void *a, size_t n, size_t size, const void *key, int (*cmp)(const void *, const void *),
                   size_t *at)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int c = cmp((const char *)a + mid * size, key);
        if (c == 0) {
            *at = mid;
            return 1;
        }
        if (c < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    *at = lo;
    return 0;
}

/* Put item at its place in a sorted array, in place of its equal. The array
 * (it may have moved), or NULL: no memory, or max of them already. */
static void *put_sorted(void *a, size_t *n, size_t *cap, size_t max, size_t size, const void *item,
                        int (*cmp)(const void *, const void *))
{
    size_t at;
    char *p = a;
    if (find_at(a, *n, size, item, cmp, &at)) {
        memcpy(p + at * size, item, size);
        return a;
    }
    if (*n >= max)
        return NULL;
    if (*n == *cap) {
        size_t ncap = *cap ? *cap * 2u : 16u;
        p = realloc(a, ncap * size);
        if (p == NULL)
            return NULL;
        *cap = ncap;
    }
    memmove(p + (at + 1u) * size, p + at * size, (*n - at) * size);
    memcpy(p + at * size, item, size);
    ++*n;
    return p;
}

static void remove_at(void *a, size_t *n, size_t size, size_t at)
{
    char *p = a;
    memmove(p + at * size, p + (at + 1u) * size, (*n - at - 1u) * size);
    --*n;
}

static int by_id(const void *a, const void *b)
{
    uint32_t x = ((const v2_sbx_session *)a)->id, y = ((const v2_sbx_session *)b)->id;
    return x < y ? -1 : x > y;
}

static int by_callsign(const void *a, const void *b)
{
    const v2_sbx_aircraft *x = a, *y = b;
    int c = strcmp(x->callsign, y->callsign);
    return c != 0 ? c : x->session < y->session ? -1 : x->session > y->session;
}

static int by_kind_name(const void *a, const void *b)
{
    const v2_sbx_file *x = a, *y = b;
    int k = x->kind != y->kind ? (x->kind < y->kind ? -1 : 1) : strcmp(x->name, y->name);
    if (k == 0 && x->kind == V2_SBX_F_NAVDATA) /* each account has names of its own for that */
        k = x->owner_cid < y->owner_cid ? -1 : x->owner_cid > y->owner_cid;
    return k;
}

/* ---- the conversation --------------------------------------------------------- */

static void add_line(sbxc *s, uint32_t cmd, uint8_t kind, uint64_t aircraft, const char *text, size_t n, long long now)
{
    const v2_sbx_aircraft *a;
    sbxc_line *l;
    if (s->nline == SBXC_LINES) {
        l = &s->line[s->first];
        s->first = (s->first + 1u) % SBXC_LINES;
    } else {
        if (s->nline == s->capline) {
            size_t ncap = s->capline ? s->capline * 2u : 32u;
            if (ncap > SBXC_LINES)
                ncap = SBXC_LINES;
            l = realloc(s->line, ncap * sizeof *l);
            if (l == NULL)
                return;
            s->line = l;
            s->capline = ncap;
        }
        l = &s->line[s->nline++];
    }
    memset(l, 0, sizeof *l);
    l->seq = ++s->seq;
    l->cmd = cmd;
    l->kind = kind;
    l->aircraft = aircraft;
    l->at_ms = now;
    if (aircraft != 0 && (a = sbxc_aircraft(s, aircraft)) != NULL)
        memcpy(l->callsign, a->callsign, sizeof l->callsign);
    copy_z(l->text, sizeof l->text, text, n);
    s->v.gen++;
}

static void add_error(sbxc *s, uint32_t cmd, const char *text, long long now)
{
    add_line(s, cmd, V2_SBX_R_ERROR, 0, text, strlen(text), now);
}

size_t sbxc_lines(const sbxc *s, uint64_t after, const sbxc_line **out, size_t cap)
{
    /* The numbers have no gaps: the newest is seq, the oldest seq - nline + 1. */
    uint64_t oldest = s->seq - s->nline;
    size_t skip = after > oldest ? (after > s->seq ? s->nline : (size_t)(after - oldest)) : 0, n = 0;
    for (; skip < s->nline && n < cap; skip++)
        out[n++] = &s->line[(s->first + skip) % (s->nline == SBXC_LINES ? SBXC_LINES : s->nline)];
    return n;
}

static uint32_t next_number(sbxc *s)
{
    if (++s->last_cmd == 0)
        s->last_cmd = 1;
    return s->last_cmd;
}

/* Its last line came (or will not): 1 if it was waited for. */
static int answered(sbxc *s, uint32_t cmd)
{
    size_t i;
    for (i = 0; i < s->nwait; i++)
        if (s->wait[i].cmd == cmd) {
            remove_at(s->wait, &s->nwait, sizeof s->wait[0], i);
            return 1;
        }
    return 0;
}

/* ---- transfers ------------------------------------------------------------------- */

static transfer *transfer_of(transfer *t, size_t n, uint32_t cmd)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (t[i].cmd == cmd)
            return &t[i];
    return NULL;
}

static void transfer_end(transfer *t, size_t *n, transfer *x)
{
    free(x->data);
    remove_at(t, n, sizeof *t, (size_t)(x - t));
}

static void transfers_clear(transfer *t, size_t *n)
{
    while (*n > 0)
        transfer_end(t, n, &t[*n - 1u]);
}

/* A fetched file is whole and the server said so: it waits for sbxc_take. */
static void fetched(sbxc *s, transfer *x)
{
    if (s->ntaken == TAKE_MAX)
        transfer_end(s->taken, &s->ntaken, &s->taken[0]);
    s->taken[s->ntaken++] = *x;
    x->data = NULL;
    transfer_end(s->down, &s->ndown, x);
}

int sbxc_take(sbxc *s, uint32_t cmd, char **data, size_t *n)
{
    transfer *x = transfer_of(s->taken, s->ntaken, cmd);
    if (x == NULL)
        return 0;
    *data = x->data;
    *n = x->n;
    x->data = NULL;
    transfer_end(s->taken, &s->ntaken, x);
    return 1;
}

int sbxc_progress(const sbxc *s, uint32_t cmd, size_t *done, size_t *all)
{
    size_t i;
    for (i = 0; i < s->nup + s->ndown; i++) {
        const transfer *x = i < s->nup ? &s->up[i] : &s->down[i - s->nup];
        if (x->cmd != cmd)
            continue;
        *done = x->done;
        *all = x->n;
        return 1;
    }
    return 0;
}

static int live_progress(const live *l, size_t *done, size_t *all)
{
    if (l->p == NULL)
        return 0;
    *done = l->have;
    *all = l->n;
    return 1;
}

int sbxc_layout_progress(const sbxc *s, const char *icao, size_t *done, size_t *all)
{
    const sbxc_airport *a = sbxc_airport_of(s, icao);
    if (a == NULL || (s->v.server.max_airports != 0 && strcmp(a->r.icao, s->apt_of) != 0)) /* else it is the only one, by its name in the library */
        return 0;
    return live_progress(&s->apt, done, all);
}

int sbxc_nav_progress(const sbxc *s, size_t *done, size_t *all) { return live_progress(&s->navdata, done, all); }

static int was_dropped(const sbxc *s, uint32_t cmd)
{
    size_t i;
    for (i = 0; cmd != 0 && i < sizeof s->dropped / sizeof s->dropped[0]; i++)
        if (s->dropped[i] == cmd)
            return 1;
    return 0;
}

int sbxc_cancel(sbxc *s, uint32_t cmd, long long now)
{
    size_t *n = &s->nup;
    transfer *t = s->up, *x = transfer_of(t, *n, cmd);
    if (x == NULL) {
        n = &s->ndown;
        t = s->down;
        x = transfer_of(t, *n, cmd);
    }
    if (x == NULL || x->complete)
        return -1;
    transfer_end(t, n, x);
    s->dropped[s->ndropped++ % (sizeof s->dropped / sizeof s->dropped[0])] = cmd;
    add_error(s, cmd, T(client_sweatbox_cancelled), now);
    return 0;
}

static uint32_t transfer_new(sbxc *s, transfer *t, size_t *count, int kind, const char *name)
{
    transfer *x;
    if (!s->online || !s->supported || *count == TRANSFERS_MAX || v2_sbx_file_max(kind) == 0 ||
        (kind == V2_SBX_F_NAVDATA && s->v.server.max_navdata == 0) || !v2_sbx_filename_ok(slice_cstr(name)))
        return 0;
    x = &t[(*count)++];
    memset(x, 0, sizeof *x);
    x->cmd = next_number(s);
    x->kind = (uint8_t)kind;
    copy_z(x->name, sizeof x->name, name, strlen(name));
    s->v.gen++;
    return x->cmd;
}

uint32_t sbxc_upload(sbxc *s, v2c *c, int kind, const char *name, const char *data, size_t n, long long now)
{
    char *copy;
    uint32_t cmd;
    if (n == 0 || n > v2_sbx_file_max(kind) || (kind == V2_SBX_F_NAVDATA && n > s->v.server.max_navdata) || (copy = malloc(n)) == NULL)
        return 0;
    if ((cmd = transfer_new(s, s->up, &s->nup, kind, name)) == 0) {
        free(copy);
        return 0;
    }
    memcpy(copy, data, n);
    s->up[s->nup - 1u].data = copy;
    s->up[s->nup - 1u].n = n;
    sbxc_poll(s, c, now);
    return cmd;
}

uint32_t sbxc_download(sbxc *s, v2c *c, int kind, const char *name, long long now)
{
    uint32_t cmd = transfer_new(s, s->down, &s->ndown, kind, name);
    if (cmd != 0)
        sbxc_poll(s, c, now);
    return cmd;
}

static int piece_may(const sbxc *s, long long now) { return s->due - now * PIECES_PER_S <= (PIECES_BURST - 1) * 1000; }

/* The next piece of that upload. 0, or -1: the connection does not take it. */
static int piece_go(sbxc *s, v2c *c, transfer *x, long long now)
{
    size_t k = x->n - x->done < V2_SBX_BODY_MAX ? x->n - x->done : V2_SBX_BODY_MAX;
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = x->cmd;
    m.u.sbx_file.op = V2_SBX_OP_PUT;
    m.u.sbx_file.kind = x->kind;
    m.u.sbx_file.name = slice_cstr(x->name);
    m.u.sbx_file.total = (uint32_t)x->n;
    m.u.sbx_file.offset = (uint32_t)x->done;
    m.u.sbx_file.data = slice_make(x->data + x->done, k);
    if (v2c_send(c, &m) != 0)
        return -1;
    x->done += k;
    s->due = (s->due > now * PIECES_PER_S ? s->due : now * PIECES_PER_S) + 1000;
    return 0;
}

/* The next pieces of the upload under way, as the connection takes them. */
static void upload_go(sbxc *s, v2c *c, long long now)
{
    transfer *x = &s->up[0];
    size_t backlog = tp_conn_stream_pending(c->conn);
    if (!x->started) {
        x->started = 1;
        x->at = now;
        x->backlog = backlog;
    }
    if (backlog != x->backlog)
        x->at = now; /* it moves */
    while (!x->complete && backlog < STREAM_BACKLOG && piece_may(s, now) &&
           piece_go(s, c, x, now) == 0) {
        x->complete = x->done == x->n;
        x->at = now;
        backlog = tp_conn_stream_pending(c->conn);
        s->v.gen++;
    }
    x->backlog = backlog;
}

static void download_go(sbxc *s, v2c *c, long long now)
{
    transfer *x = &s->down[0];
    v2_msg m;
    if (x->started)
        return;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = x->cmd;
    m.u.sbx_file.op = V2_SBX_OP_GET;
    m.u.sbx_file.kind = x->kind;
    m.u.sbx_file.name = slice_cstr(x->name);
    x->at = now;
    x->started = v2c_send(c, &m) == 0;
}

/* A piece in order into *p (made at offset 0 for total bytes and a NUL).
 * 1 the last one, 0 more to come, -1 out of order or too large. */
static int piece(char **p, size_t *total, size_t *have, const v2_sweatbox_file *f)
{
    if (f->offset == 0) {
        char *np;
        if (f->total > v2_sbx_file_max(f->kind) || (np = malloc((size_t)f->total + 1u)) == NULL)
            return -1;
        free(*p);
        *p = np;
        *total = f->total;
        *have = 0;
    }
    if (*p == NULL || f->total != *total || f->offset != *have || f->data.n > *total - *have ||
        (f->data.n == 0 && *total != 0))
        return -1;
    memcpy(*p + *have, f->data.p, f->data.n);
    *have += f->data.n;
    (*p)[*have] = '\0';
    return *have == *total;
}

static void live_forget(live *l)
{
    free(l->p);
    memset(l, 0, sizeof *l);
}

/* ---- the airports of the session ---- */

static int primary_first(const void *a, const void *b)
{
    const v2_sbx_airport *x = &((const sbxc_airport *)a)->r, *y = &((const sbxc_airport *)b)->r;
    return x->primary != y->primary ? (x->primary ? -1 : 1) : strcmp(x->icao, y->icao);
}

static size_t airport_index(const sbxc *s, const char *icao)
{
    size_t i;
    for (i = 0; i < s->v.nairports && strcmp(s->v.airports[i].r.icao, icao) != 0; i++) {}
    return i;
}

/* After any change to them: sbxc_view.airport is the first one's file. */
static void airports_changed(sbxc *s)
{
    const sbxc_airport *a = s->v.nairports > 0 && s->v.airports[0].r.primary ? &s->v.airports[0] : NULL;
    uint32_t gen = a != NULL ? a->gen : 0;
    s->v.airport = a != NULL ? a->file : NULL;
    s->v.airport_len = a != NULL ? a->len : 0;
    if (gen != s->primary) {
        s->primary = gen;
        s->v.airport_gen++;
    }
}

/* p (NULL: none) is its layout from now on. */
static void airport_file(sbxc *s, sbxc_airport *a, char *p, size_t n)
{
    free(a->file);
    a->file = p;
    a->len = p != NULL ? n : 0;
    a->gen = 0;
    if (p != NULL) {
        if (++s->layouts == 0)
            s->layouts = 1;
        a->gen = s->layouts;
    }
}

static void airport_gone(sbxc *s, const char *icao)
{
    size_t i = airport_index(s, icao);
    if (i == s->v.nairports)
        return;
    free(s->v.airports[i].file);
    remove_at(s->v.airports, &s->v.nairports, sizeof *s->v.airports, i);
    airports_changed(s);
}

/* It is new, or something about it is: it may have another place in the list. */
static void airport_put(sbxc *s, const v2_sbx_airport *r)
{
    size_t i = airport_index(s, r->icao);
    sbxc_airport a;
    void *p;
    if (r->icao[0] == '\0')
        return;
    memset(&a, 0, sizeof a);
    if (i < s->v.nairports) {
        a = s->v.airports[i];
        remove_at(s->v.airports, &s->v.nairports, sizeof a, i);
    }
    a.r = *r;
    a.r.primary = r->primary != 0;
    if (r->state == V2_SBX_APT_NOBODY)
        airport_file(s, &a, NULL, 0);
    p = put_sorted(s->v.airports, &s->v.nairports, &s->capairports, AIRPORTS_MAX, sizeof a, &a, primary_first);
    if (p != NULL)
        s->v.airports = p;
    else
        free(a.file);
    airports_changed(s);
}

static void airports_forget(sbxc *s)
{
    while (s->v.nairports > 0)
        free(s->v.airports[--s->v.nairports].file);
    airports_changed(s);
}

/* An older server, or one that was not told that this client can show several: it says all it says in SESSION and in one
 * LIVE file, and the list of one is made of that. file: there is a new one, p, or NULL: none. */
static void airport_alone(sbxc *s, int file, char *p, size_t n)
{
    const v2_sbx_session *ss = sbxc_current(s);
    sbxc_airport a;
    memset(&a, 0, sizeof a);
    while (s->v.nairports > 1)
        free(s->v.airports[--s->v.nairports].file); /* it told of several, and says now that it knows one */
    if (s->v.nairports > 0) {
        a = s->v.airports[0];
        s->v.nairports = 0;
    }
    if (file)
        airport_file(s, &a, p, n);
    if (a.file != NULL || (ss != NULL && ss->icao[0] != '\0')) {
        void *q;
        memset(&a.r, 0, sizeof a.r);
        a.r.primary = a.r.worked = 1;
        a.r.state = a.file != NULL ? V2_SBX_APT_HERE : V2_SBX_APT_COMING;
        a.r.gen = a.gen;
        if (ss != NULL) {
            memcpy(a.r.icao, ss->icao, sizeof a.r.icao);
            memcpy(a.r.file, ss->airport, sizeof a.r.file);
            a.r.source = ss->airport[0] != '\0' ? V2_SBX_FROM_LIBRARY : V2_SBX_FROM_FILE;
            a.r.aircraft = ss->aircraft;
        }
        q = put_sorted(s->v.airports, &s->v.nairports, &s->capairports, AIRPORTS_MAX, sizeof a, &a, primary_first);
        if (q != NULL)
            s->v.airports = q;
        else
            free(a.file);
    }
    airports_changed(s);
}

/* The server has told of the session, or which one it is. */
static void session_changed(sbxc *s)
{
    if (s->v.server.max_airports == 0)
        airport_alone(s, 0, NULL, 0);
}

static void navdata_set(sbxc *s, char *p, size_t n)
{
    if (p == NULL && s->v.navdata == NULL)
        return;
    free(s->v.navdata);
    s->v.navdata = p;
    s->v.navdata_len = p != NULL ? n : 0;
    s->v.navdata_gen++;
}

/* The files of the session joined: there is none any more, or another one. */
static void files_forget(sbxc *s)
{
    live_forget(&s->apt);
    live_forget(&s->navdata);
    airports_forget(s);
    navdata_set(s, NULL, 0);
}

/* All of an airport's layout is here, or that it has none (p NULL). p is ours to free. */
static void on_layout(sbxc *s, char *p, size_t n)
{
    size_t i;
    if (s->v.server.max_airports == 0) {
        airport_alone(s, 1, p, n); /* by its name in the library, which says nothing here */
        return;
    }
    i = airport_index(s, s->apt_of);
    if (i == s->v.nairports) { /* gone while it was on its way */
        free(p);
        return;
    }
    if (p != NULL && s->v.airports[i].file != NULL && s->v.airports[i].len == n && memcmp(s->v.airports[i].file, p, n) == 0) {
        free(p); /* the one it has, told again */
        return;
    }
    airport_file(s, &s->v.airports[i], p, n);
    airports_changed(s);
}

/* 1: something of the view is another one now. 0: more of a file is here, that is all. */
static int on_live(sbxc *s, const v2_sweatbox_file *f)
{
    live *l = f->kind == V2_SBX_F_NAVDATA ? &s->navdata : &s->apt;
    int r;
    if (l == &s->apt && f->offset == 0)
        copy_z(s->apt_of, sizeof s->apt_of, f->name.p, f->name.n);
    else if (l == &s->apt && !slice_eq_cstr(f->name, s->apt_of))
        return 0; /* the rest of one that another took the place of */
    r = f->total != 0 ? piece(&l->p, &l->n, &l->have, f) : 1;
    if (l == &s->navdata && f->offset == 0 && !(s->same_nav && f->total == s->v.navdata_len))
        navdata_set(s, NULL, 0); /* what it had is over: nothing until all of the new one is there */
    if (r == 0)
        return l == &s->navdata && f->offset == 0;
    if (r == 1) {
        char *p = f->total != 0 ? l->p : NULL;
        size_t n = l->n;
        if (p != NULL)
            l->p = NULL;
        if (l == &s->apt) {
            on_layout(s, p, n);
        } else {
            if (p != NULL && s->v.navdata != NULL && s->v.navdata_len == n && memcmp(p, s->v.navdata, n) == 0)
                free(p); /* told again */
            else
                navdata_set(s, p, n);
            s->same_nav = 0;
        }
    }
    live_forget(l);
    return 1;
}

/* ---- where all airports are ---- */

void sbxc_want_places(sbxc *s) { s->want_places = 1; }

int sbxc_places_progress(const sbxc *s, size_t *done, size_t *all)
{
    if (s->places_cmd == 0)
        return 0;
    *done = s->places.have;
    *all = s->places.n;
    return 1;
}

static void places_set(sbxc *s, char *p, size_t n)
{
    if (p == NULL && s->v.places == NULL)
        return;
    free(s->v.places);
    s->v.places = p;
    s->v.places_len = n;
    s->v.places_gen++;
}

/* No answer is on its way any more. */
static void places_over(sbxc *s, long long now)
{
    s->places_cmd = 0;
    s->places_at = now;
    s->v.pieces++;
    live_forget(&s->places);
}

static void places_go(sbxc *s, v2c *c, long long now)
{
    v2_msg m;
    if (s->places_cmd != 0 && now - s->places_at >= ANSWER_MS)
        places_over(s, now);
    if (!s->want_places || s->places_cmd != 0 || s->v.state != SBXC_READY || s->stale || !s->v.source.places ||
        (s->v.places != NULL && !s->places_old) || (s->places_at != 0 && now - s->places_at < PLACES_AGAIN_MS))
        return;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = next_number(s);
    m.u.sbx_file.op = V2_SBX_OP_GET;
    m.u.sbx_file.kind = V2_SBX_F_PLACES;
    m.u.sbx_file.name = slice_cstr("");
    if (v2c_send(c, &m) != 0)
        return;
    s->places_cmd = m.u.sbx_file.id;
    s->places_at = now;
}

static void places_reply(sbxc *s, uint8_t kind, long long now)
{
    slice rest;
    int whole = kind == V2_SBX_R_OK && s->places.p != NULL && s->places.have == s->places.n;
    if (whole && v2_sbx_places_open(slice_make(s->places.p, s->places.n), &rest) == 0) {
        places_set(s, s->places.p, s->places.n);
        s->places.p = NULL;
        s->places_old = 0;
    }
    places_over(s, now);
}

/* As on_live. */
static int on_file(sbxc *s, const v2_sweatbox_file *f, long long now)
{
    if (f->op == V2_SBX_OP_LIVE)
        return on_live(s, f);
    if (f->op == V2_SBX_OP_DATA && s->places_cmd != 0 && f->id == s->places_cmd) {
        s->places_at = now;
        if (f->kind != V2_SBX_F_PLACES || piece(&s->places.p, &s->places.n, &s->places.have, f) < 0)
            places_over(s, now);
        return 0;
    }
    if (f->op == V2_SBX_OP_DATA && s->ndown > 0 && was_dropped(s, f->id))
        s->down[0].at = now; /* the rest of one given up: the next has to wait for it */
    if (f->op == V2_SBX_OP_DATA && s->ndown > 0 && s->down[0].cmd == f->id) {
        transfer *x = &s->down[0];
        int r = piece(&x->data, &x->n, &x->done, f);
        x->at = now;
        x->complete = r == 1;
        if (r < 0) {
            add_error(s, x->cmd, T(client_sweatbox_file_incomplete), now);
            transfer_end(s->down, &s->ndown, x);
        }
        return r != 0;
    }
    return 0;
}

/* ---- what the server says --------------------------------------------------------- */

static void more_free(more *m)
{
    free(m->route);
    free(m->was);
    free(m->fms);
    free(m->line);
}

static void ac_clear(sbxc *s)
{
    s->v.nac = 0;
    while (s->nmore > 0)
        more_free(&s->more[--s->nmore]);
}

static size_t more_index(const sbxc *s, uint64_t session)
{
    size_t i;
    for (i = 0; i < s->nmore && s->more[i].session != session; i++) {}
    return i;
}

static void more_gone(sbxc *s, uint64_t session)
{
    size_t i = more_index(s, session);
    if (i < s->nmore) {
        more_free(&s->more[i]);
        s->more[i] = s->more[--s->nmore];
    }
}

/* Where more about this aircraft goes, NULL: no room. */
static more *more_of(sbxc *s, uint64_t session)
{
    size_t i = more_index(s, session);
    if (i < s->nmore)
        return &s->more[i];
    if (s->nmore == AIRCRAFT_MAX)
        return NULL;
    if (s->nmore == s->capmore) {
        size_t cap = s->capmore ? 2u * s->capmore : 16u;
        more *q = realloc(s->more, cap * sizeof *q);
        if (q == NULL)
            return NULL;
        s->more = q;
        s->capmore = cap;
    }
    memset(&s->more[i], 0, sizeof s->more[i]);
    s->more[i].session = session;
    s->nmore++;
    return &s->more[i];
}

/* *p is a copy of these n bytes from now on. No memory: it is what it was, and its number says that it is over. */
static void *keep(void *p, const void *from, size_t n)
{
    if (p == NULL)
        p = malloc(n);
    if (p != NULL)
        memcpy(p, from, n);
    return p;
}

static void more_put(sbxc *s, const v2_sbx_record *r)
{
    int route = r->kind == V2_SBX_K_ROUTE, fms = r->kind == V2_SBX_K_FMS;
    more *m = more_of(s, route ? r->u.route.session : fms ? r->u.fms.session : r->u.line.session);
    if (m == NULL)
        return;
    if (route && s->nold > 0 && m->route != NULL && memcmp(m->route, &r->u.route, sizeof r->u.route) == 0)
        return; /* told again */
    if (route) {
        if (!m->was_ok) { /* two in a row: the aircraft is still on the first of them */
            v2_sbx_route *t = m->was;
            m->was = m->route;
            m->route = t;
            m->was_ok = m->was != NULL;
        }
        m->route = keep(m->route, &r->u.route, sizeof r->u.route);
        m->nroute = m->nroute == UINT32_MAX ? 1u : m->nroute + 1u;
    }
    else if (fms)
        m->fms = keep(m->fms, &r->u.fms, sizeof r->u.fms);
    else
        m->line = keep(m->line, &r->u.line, sizeof r->u.line);
}

/* All that only an operator is told. */
static void clear_all(sbxc *s)
{
    ac_clear(s);
    s->v.nsessions = 0;
    s->v.nfiles = 0;
    s->v.current = 0;
    s->v.at[0] = '\0';
    files_forget(s);
}

static size_t ac_index(const sbxc *s, uint64_t session)
{
    size_t i;
    for (i = 0; i < s->v.nac; i++)
        if (s->v.ac[i].session == session)
            break;
    return i;
}

/* The search whose command this is, or NULL. */
static search *search_of(sbxc *s, uint32_t cmd)
{
    int i;
    for (i = 0; i < SBXC_FINDS; i++)
        if (cmd != 0 && s->search[i].cmd == cmd)
            return &s->search[i];
    return NULL;
}

/* ---- the server was started again, or moved, and nobody is to notice ---- */

static uint64_t file_id(const v2_sbx_file *f)
{
    return (uint64_t)f->kind << 32 | (f->kind == V2_SBX_F_NAVDATA ? (uint32_t)f->owner_cid : 0u);
}

static void old_forget(sbxc *s)
{
    free(s->old);
    s->old = NULL;
    s->nold = 0;
}

static void old_add(sbxc *s, int kind, uint64_t id, const char *name)
{
    untold *o = &s->old[s->nold++];
    o->kind = (uint8_t)kind;
    o->id = id;
    copy_z(o->name, sizeof o->name, name, strlen(name));
}

/* All that there is now. 0, or -1: no memory. */
static int old_all(sbxc *s)
{
    size_t i;
    old_forget(s);
    s->old = malloc((1u + s->v.nsessions + s->v.nac + s->v.nfiles + s->v.nairports) * sizeof *s->old);
    if (s->old == NULL)
        return -1;
    old_add(s, V2_SBX_K_CURRENT, 0, "");
    for (i = 0; i < s->v.nsessions; i++)
        old_add(s, V2_SBX_K_SESSION, s->v.sessions[i].id, "");
    for (i = 0; i < s->v.nac; i++)
        old_add(s, V2_SBX_K_AIRCRAFT, s->v.ac[i].session, "");
    for (i = 0; i < s->v.nfiles; i++)
        old_add(s, V2_SBX_K_FILE, file_id(&s->v.files[i]), s->v.files[i].name);
    for (i = 0; i < s->v.nairports; i++)
        old_add(s, V2_SBX_K_AIRPORT, 0, s->v.airports[i].r.icao);
    return 0;
}

/* r tells of it (again, or that it is gone). */
static void old_told(sbxc *s, const v2_sbx_record *r)
{
    int kind = r->kind == V2_SBX_K_SESSION_GONE ? V2_SBX_K_SESSION : r->kind == V2_SBX_K_GONE ? V2_SBX_K_AIRCRAFT
             : r->kind == V2_SBX_K_FILE_GONE ? V2_SBX_K_FILE : r->kind == V2_SBX_K_AIRPORT_GONE ? V2_SBX_K_AIRPORT : r->kind;
    uint64_t id = r->kind == V2_SBX_K_SESSION ? r->u.session.id : r->kind == V2_SBX_K_SESSION_GONE ? r->u.id
                : r->kind == V2_SBX_K_AIRCRAFT ? r->u.ac.session : r->kind == V2_SBX_K_GONE ? r->u.gone
                : kind == V2_SBX_K_FILE ? file_id(&r->u.file) : 0;
    const char *name = kind == V2_SBX_K_FILE ? r->u.file.name : kind == V2_SBX_K_AIRPORT ? r->u.airport.icao : "";
    size_t i;
    for (i = 0; i < s->nold; i++)
        if (s->old[i].kind == kind && s->old[i].id == id && strcmp(s->old[i].name, name) == 0) {
            s->old[i] = s->old[--s->nold];
            return;
        }
}

#define OLD_QUIET_MS 2000 /* nothing was told again for so long: the rest is not there any more */
#define OLD_MOST_MS 20000

static void on_record(sbxc *s, v2_sbx_record *r);

static void old_sweep(sbxc *s, long long now)
{
    untold *old = s->old;
    size_t i, n = s->nold;
    v2_sbx_record *r;
    if (n == 0 || s->stale || (now - s->old_at < OLD_QUIET_MS && now - s->old_since < OLD_MOST_MS))
        return;
    if ((r = malloc(sizeof *r)) == NULL)
        return;
    s->old = NULL;
    s->nold = 0;
    for (i = 0; i < n; i++) {
        memset(r, 0, sizeof *r);
        switch (old[i].kind) {
        case V2_SBX_K_CURRENT: r->kind = V2_SBX_K_CURRENT; break; /* in none */
        case V2_SBX_K_SESSION:
            r->kind = V2_SBX_K_SESSION_GONE;
            r->u.id = (uint32_t)old[i].id;
            break;
        case V2_SBX_K_AIRCRAFT:
            r->kind = V2_SBX_K_GONE;
            r->u.gone = old[i].id;
            break;
        case V2_SBX_K_FILE:
            r->kind = V2_SBX_K_FILE_GONE;
            r->u.file.kind = (uint8_t)(old[i].id >> 32);
            r->u.file.owner_cid = (uint32_t)old[i].id;
            memcpy(r->u.file.name, old[i].name, sizeof old[i].name);
            break;
        default:
            r->kind = V2_SBX_K_AIRPORT_GONE;
            copy_z(r->u.airport.icao, sizeof r->u.airport.icao, old[i].name, strlen(old[i].name));
            break;
        }
        on_record(s, r);
    }
    free(r);
    free(old);
    s->v.gen++;
}

static void on_record(sbxc *s, v2_sbx_record *r)
{
    search *q;
    void *p;
    size_t at;
    if (s->stale && r->kind == V2_SBX_K_SERVER) {
        if (!s->again || old_all(s) != 0)
            clear_all(s);
        s->stale = 0;
        s->again = 0;
    }
    if (s->stale)
        return; /* before the answer to our `watch`: it all comes again */
    if (s->nold > 0)
        old_told(s, r);
    switch (r->kind) {
    case V2_SBX_K_SERVER:
        s->v.server = r->u.server;
        s->v.state = !r->u.server.enabled ? SBXC_OFF : !r->u.server.may_operate ? SBXC_FORBIDDEN : SBXC_READY;
        if (s->v.state != SBXC_READY)
            clear_all(s);
        if (s->v.server.max_airports == 0) {
            memset(&s->v.source, 0, sizeof s->v.source);
            places_set(s, NULL, 0);
        }
        break;
    case V2_SBX_K_SESSION:
        p = put_sorted(s->v.sessions, &s->v.nsessions, &s->capsessions, SESSIONS_MAX, sizeof *s->v.sessions,
                       &r->u.session, by_id);
        if (p != NULL)
            s->v.sessions = p;
        session_changed(s);
        break;
    case V2_SBX_K_CURRENT:
        if (r->u.current.id != s->v.current) {
            ac_clear(s);
            files_forget(s);
        }
        s->v.current = r->u.current.id;
        memcpy(s->v.at, r->u.current.at, sizeof s->v.at);
        session_changed(s);
        break;
    case V2_SBX_K_SESSION_GONE: {
        v2_sbx_session key;
        key.id = r->u.id;
        if (find_at(s->v.sessions, s->v.nsessions, sizeof key, &key, by_id, &at))
            remove_at(s->v.sessions, &s->v.nsessions, sizeof key, at);
        break;
    }
    case V2_SBX_K_AIRCRAFT:
        if (r->u.ac.fms == 0) /* an earlier server says nothing at all */
            r->u.ac.fms_leg = r->u.ac.next_nm10 = r->u.ac.next_s = -1;
        if ((at = more_index(s, r->u.ac.session)) < s->nmore && s->more[at].route != NULL && s->more[at].route->way == r->u.ac.way)
            s->more[at].was_ok = 0;
        /* By callsign, which it may have changed: out, and in at its place. */
        if ((at = ac_index(s, r->u.ac.session)) < s->v.nac) {
            if (strcmp(s->v.ac[at].callsign, r->u.ac.callsign) == 0) {
                s->v.ac[at] = r->u.ac;
                break;
            }
            remove_at(s->v.ac, &s->v.nac, sizeof *s->v.ac, at);
        }
        p = put_sorted(s->v.ac, &s->v.nac, &s->capac, AIRCRAFT_MAX, sizeof *s->v.ac, &r->u.ac, by_callsign);
        if (p != NULL)
            s->v.ac = p;
        break;
    case V2_SBX_K_GONE:
        if ((at = ac_index(s, r->u.gone)) < s->v.nac)
            remove_at(s->v.ac, &s->v.nac, sizeof *s->v.ac, at);
        more_gone(s, r->u.gone);
        break;
    case V2_SBX_K_ROUTE:
    case V2_SBX_K_FMS:
    case V2_SBX_K_FMS_LINE: more_put(s, r); break;
    case V2_SBX_K_FILE:
        p = put_sorted(s->v.files, &s->v.nfiles, &s->capfiles, FILES_MAX, sizeof *s->v.files, &r->u.file, by_kind_name);
        if (p != NULL)
            s->v.files = p;
        break;
    case V2_SBX_K_FILE_GONE:
        if (find_at(s->v.files, s->v.nfiles, sizeof *s->v.files, &r->u.file, by_kind_name, &at))
            remove_at(s->v.files, &s->v.nfiles, sizeof *s->v.files, at);
        break;
    case V2_SBX_K_RESET: ac_clear(s); break;
    case V2_SBX_K_AIRPORT: airport_put(s, &r->u.airport); break;
    case V2_SBX_K_AIRPORT_GONE: airport_gone(s, r->u.airport.icao); break;
    case V2_SBX_K_SOURCE:
        for (at = 0; at < SBXC_FINDS && s->v.source.state != r->u.source.state; at++) /* it may know others now: ask again */
            s->search[at].found.coming = 1;
        if (s->v.source.state != r->u.source.state && r->u.source.state != V2_SBX_SOURCE_READY)
            s->places_old = 1; /* others may come */
        if (r->u.source.state == V2_SBX_SOURCE_NONE || r->u.source.state == V2_SBX_SOURCE_OFF)
            places_set(s, NULL, 0);
        if (s->v.source.state != r->u.source.state)
            s->places_at = 0;
        s->v.source = r->u.source;
        break;
    case V2_SBX_K_FOUND:
        if ((q = search_of(s, r->u.found.id)) != NULL) {
            q->found = r->u.found;
            memcpy(q->found_for, q->asked, sizeof q->found_for);
        }
        break;
    default: break;
    }
}

/* An aircraft that names no airport belongs to the primary one. Beside others that has to be said: two airports can both have a 28R. */
static void at_primary(sbxc *s)
{
    const v2_sbx_session *ss = sbxc_current(s);
    size_t i;
    for (i = 0; ss != NULL && s->v.nairports > 1 && i < s->v.nac; i++)
        if (s->v.ac[i].at[0] == '\0')
            memcpy(s->v.ac[i].at, ss->icao, sizeof s->v.ac[i].at);
}

static void on_reply(sbxc *s, const v2_sweatbox_reply *r, long long now)
{
    int last = r->kind == V2_SBX_R_OK || r->kind == V2_SBX_R_ERROR;
    transfer *x;
    search *q;
    if (r->id != 0 && r->id == s->watch) {
        if (last && r->kind == V2_SBX_R_OK)
            s->watch = 0; /* refused: asked again later */
        return;
    }
    if ((q = search_of(s, r->id)) != NULL) {
        if (last)
            q->cmd = 0;
        return;
    }
    if (r->id != 0 && r->id == s->places_cmd) {
        if (last)
            places_reply(s, r->kind, now);
        return;
    }
    if (was_dropped(s, r->id))
        return;
    if (r->id != 0 && last) {
        (void)answered(s, r->id);
        if ((x = transfer_of(s->up, s->nup, r->id)) != NULL)
            transfer_end(s->up, &s->nup, x);
        if ((x = transfer_of(s->down, s->ndown, r->id)) != NULL) {
            if (r->kind == V2_SBX_R_OK && x->complete) {
                fetched(s, x);
            } else {
                transfer_end(s->down, &s->ndown, x);
                if (r->kind == V2_SBX_R_OK) {
                    add_error(s, r->id, T(client_sweatbox_file_incomplete), now);
                    return;
                }
            }
        }
    } else if (r->id != 0) {
        size_t i;
        for (i = 0; i < s->nwait; i++)
            if (s->wait[i].cmd == r->id)
                s->wait[i].at = now; /* more to come */
    }
    add_line(s, r->id, r->kind, r->aircraft, r->text.p, r->text.n, now);
}

int sbxc_message(sbxc *s, const v2_msg *m, long long now)
{
    v2_sbx_record *r;
    size_t at = 0, was;
    switch (m->type) {
    case V2_MSG_SWEATBOX_REPLY: on_reply(s, &m->u.sbx_reply, now); return 1;
    case V2_MSG_SWEATBOX_FILE:
        if (!on_file(s, &m->u.sbx_file, now)) {
            s->v.pieces++;
            return 1;
        }
        break;
    case V2_MSG_SWEATBOX_STATE:
        was = s->again ? 0 : s->nold;
        if ((r = malloc(sizeof *r)) == NULL)
            return 1;
        while (v2_sbx_next(m->u.sbx_state.body, &at, r) == 1)
            on_record(s, r);
        free(r);
        if (was == 0)
            s->old_since = now;
        if (s->nold != was)
            s->old_at = now;
        at_primary(s);
        break;
    default: return 0;
    }
    s->v.gen++;
    return 1;
}

/* ---- sending ------------------------------------------------------------------------- */

static int send_line(v2c *c, uint32_t cmd, uint64_t aircraft, slice line)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_COMMAND);
    m.u.sbx_command.id = cmd;
    m.u.sbx_command.aircraft = aircraft;
    m.u.sbx_command.line = line;
    return v2c_send(c, &m);
}

uint32_t sbxc_command(sbxc *s, v2c *c, uint64_t aircraft, const char *line, long long now)
{
    slice l = slice_cstr(line);
    uint32_t cmd;
    while (l.n > 0 && l.p[0] == ' ')
        l = slice_drop(l, 1);
    while (l.n > 0 && l.p[l.n - 1u] == ' ')
        l.n--;
    if (!s->online || !s->supported || l.n == 0 || l.n > V2_SBX_LINE_MAX || s->nwait == PENDING_MAX)
        return 0;
    cmd = next_number(s);
    if (send_line(c, cmd, aircraft, l) != 0)
        return 0;
    s->wait[s->nwait].cmd = cmd;
    s->wait[s->nwait++].at = now;
    add_line(s, cmd, 0, aircraft, l.p, l.n, now);
    return cmd;
}

int sbxc_pending(const sbxc *s, uint32_t cmd)
{
    size_t i, done, all;
    for (i = 0; i < s->nwait; i++)
        if (s->wait[i].cmd == cmd)
            return 1;
    return cmd != 0 && sbxc_progress(s, cmd, &done, &all);
}

/* The words in this order: older servers know the first one or two of them, and only there. */
static void watch(sbxc *s, v2c *c, long long now)
{
    const char *word[4];
    char z[64] = "watch";
    size_t n = 5, k, i = 0;
    if (s->nav != SBXC_NAV_NONE)
        word[i++] = " navdata";
    if (s->nav == SBXC_NAV_ALL)
        word[i++] = " live";
    if (s->airports)
        word[i++] = " airports";
    if (s->nav != SBXC_NAV_NONE)
        word[i++] = " world"; /* navigation data larger than V2_SBX_NAVDATA_SMALL, too */
    for (k = 0; k < i; k++) {
        size_t len = strlen(word[k]);
        memcpy(z + n, word[k], len);
        n += len;
    }
    s->watch = next_number(s);
    s->watch_at = now;
    (void)send_line(c, s->watch, 0, slice_make(z, n));
}

void sbxc_want(sbxc *s, v2c *c, int nav, long long now)
{
    if (nav == s->nav)
        return;
    s->nav = nav;
    if (s->online && s->supported && c != NULL && v2c_online(c)) {
        s->stale = 1; /* all of it comes again */
        watch(s, c, now);
    }
}

void sbxc_say_airports(sbxc *s, v2c *c, long long now)
{
    if (s->airports)
        return;
    s->airports = 1;
    if (s->online && s->supported && c != NULL && v2c_online(c)) {
        s->stale = 1; /* all of it comes again */
        watch(s, c, now);
    }
}

/* ---- airports of the world ---- */

void sbxc_find(sbxc *s, int who, const char *text)
{
    search *q = &s->search[who];
    size_t n = strlen(text);
    n = n < sizeof q->look ? n : sizeof q->look - 1u;
    while (n > 0 && !v2_text_valid(slice_make(text, n))) /* cut within a character */
        n--;
    copy_z(q->look, sizeof q->look, text, n);
}

const v2_sbx_found *sbxc_found(const sbxc *s, int who, const char **text)
{
    const search *q = &s->search[who];
    if (q->found_for[0] == '\0')
        return NULL;
    if (text != NULL)
        *text = q->found_for;
    return &q->found;
}

/* The newest question goes when the one before it has its answer, and not more often than the server takes them. */
static void search_go(sbxc *s, v2c *c, search *q, long long now)
{
    char z[8 + sizeof q->look] = "find ";
    int same = strcmp(q->look, q->found_for) == 0;
    if (q->look[0] == '\0' || s->v.state != SBXC_READY || s->v.server.max_airports == 0)
        return;
    if (now - q->at < (q->cmd != 0 ? ANSWER_MS : same ? FIND_AGAIN_MS : FIND_MS) || (q->cmd == 0 && same && !q->found.coming))
        return;
    memcpy(q->asked, q->look, sizeof q->asked);
    memcpy(z + 5, q->look, sizeof q->look);
    q->cmd = next_number(s);
    q->at = now;
    (void)send_line(c, q->cmd, 0, slice_cstr(z));
}

/* So long may nothing be heard of an upload. */
static long long upload_limit(const transfer *x, long long limit)
{
    return x->kind == V2_SBX_F_NAVDATA && x->complete ? limit + (long long)(x->n / STORE_PER_MS) : limit;
}

/* End what waits for an answer that will not come: older than limit (0: all). */
static void give_up(sbxc *s, long long now, long long limit, const char *why)
{
    size_t i;
    for (i = 0; i < s->nwait;) {
        uint32_t cmd = s->wait[i].cmd;
        if (limit != 0 && now - s->wait[i].at < limit) {
            i++;
            continue;
        }
        (void)answered(s, cmd);
        add_error(s, cmd, why, now);
    }
    while (s->nup > 0 && (limit == 0 || (s->up[0].started && now - s->up[0].at >= upload_limit(&s->up[0], limit)))) {
        add_error(s, s->up[0].cmd, why, now);
        transfer_end(s->up, &s->nup, &s->up[0]);
    }
    while (s->ndown > 0 && (limit == 0 || (s->down[0].started && now - s->down[0].at >= limit))) {
        add_error(s, s->down[0].cmd, why, now);
        transfer_end(s->down, &s->ndown, &s->down[0]);
    }
}

void sbxc_poll(sbxc *s, v2c *c, long long now)
{
    int i;
    if (!s->online || !s->supported || !v2c_online(c))
        return;
    old_sweep(s, now);
    if ((s->watch != 0 || s->v.state == SBXC_UNKNOWN) && now - s->watch_at >= ANSWER_MS)
        watch(s, c, now);
    for (i = 0; i < SBXC_FINDS; i++)
        search_go(s, c, &s->search[i], now);
    places_go(s, c, now);
    if (s->nup > 0)
        upload_go(s, c, now);
    if (s->ndown > 0)
        download_go(s, c, now);
    if (s->nwait > 0 || s->nup > 0 || s->ndown > 0) {
        char why[200];
        (void)text_snprintf(why, sizeof why, T(client_sweatbox_no_answer), ANSWER_MS / 1000);
        give_up(s, now, ANSWER_MS, why);
    }
}

void sbxc_again(sbxc *s, v2c *c, uint64_t server_caps, long long now)
{
    size_t i;
    if (!s->online || !s->supported || (server_caps & V2_CAP_SWEATBOX) == 0) {
        sbxc_online(s, c, server_caps, now);
        return;
    }
    s->due = 0;
    s->again = s->same_nav = 1;
    s->stale = 1;
    live_forget(&s->apt);
    live_forget(&s->navdata);
    places_over(s, 0);
    for (i = 0; i < SBXC_FINDS; i++) { /* one under way: it asks again */
        s->search[i].cmd = 0;
        s->search[i].at = 0;
    }
    for (i = 0; i < s->nwait; i++)
        s->wait[i].at = now;
    for (i = 0; i < s->nup; i++) { /* from the beginning */
        s->up[i].done = 0;
        s->up[i].started = s->up[i].complete = 0;
    }
    for (i = 0; i < s->ndown; i++) {
        free(s->down[i].data);
        s->down[i].data = NULL;
        s->down[i].n = s->down[i].done = 0;
        s->down[i].started = s->down[i].complete = 0;
    }
    watch(s, c, now);
}

void sbxc_online(sbxc *s, v2c *c, uint64_t server_caps, long long now)
{
    sbxc_offline(s);
    s->again = s->same_nav = 0;
    old_forget(s);
    s->online = 1;
    s->due = 0;
    s->supported = (server_caps & V2_CAP_SWEATBOX) != 0;
    s->v.state = s->supported ? SBXC_UNKNOWN : SBXC_UNSUPPORTED;
    if (!s->supported) {
        clear_all(s);
        memset(&s->v.server, 0, sizeof s->v.server);
        memset(&s->v.source, 0, sizeof s->v.source);
        places_set(s, NULL, 0);
        return;
    }
    s->stale = 1;
    watch(s, c, now);
}

void sbxc_offline(sbxc *s)
{
    long long now = s->nline > 0 ? s->line[(s->first + s->nline - 1u) % s->nline].at_ms : 0;
    if (!s->online)
        return;
    s->online = 0;
    s->watch = 0;
    s->v.state = SBXC_UNKNOWN;
    s->v.gen++;
    live_forget(&s->apt);
    live_forget(&s->navdata);
    places_over(s, 0);
    memset(s->search, 0, sizeof s->search);
    give_up(s, now, 0, T(client_sweatbox_connection_lost));
}

/* ---- life, looking ------------------------------------------------------------------ */

sbxc *sbxc_new(void) { return calloc(1, sizeof(sbxc)); }

void sbxc_free(sbxc *s)
{
    if (s == NULL)
        return;
    transfers_clear(s->up, &s->nup);
    transfers_clear(s->down, &s->ndown);
    transfers_clear(s->taken, &s->ntaken);
    files_forget(s);
    live_forget(&s->places);
    old_forget(s);
    free(s->v.places);
    free(s->v.airports);
    free(s->v.sessions);
    ac_clear(s);
    free(s->more);
    free(s->v.ac);
    free(s->v.files);
    free(s->line);
    free(s);
}

const sbxc_view *sbxc_get(const sbxc *s) { return &s->v; }

const v2_sbx_session *sbxc_current(const sbxc *s)
{
    size_t i;
    for (i = 0; s->v.current != 0 && i < s->v.nsessions; i++)
        if (s->v.sessions[i].id == s->v.current)
            return &s->v.sessions[i];
    return NULL;
}

const sbxc_airport *sbxc_airport_of(const sbxc *s, const char *icao)
{
    size_t i = icao[0] != '\0' ? airport_index(s, icao) : 0;
    return i < s->v.nairports && (icao[0] != '\0' || s->v.airports[i].r.primary) ? &s->v.airports[i] : NULL;
}

const v2_sbx_aircraft *sbxc_aircraft(const sbxc *s, uint64_t session)
{
    size_t i = ac_index(s, session);
    return i < s->v.nac ? &s->v.ac[i] : NULL;
}

/* The one that says where it is on now, or NULL. */
static const v2_sbx_route *route_now(const sbxc *s, uint64_t session)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(s, session);
    size_t i = more_index(s, session);
    const more *m = i < s->nmore ? &s->more[i] : NULL;
    return a == NULL || m == NULL                       ? NULL
           : m->route != NULL && m->route->way == a->way ? m->route
           : m->was_ok && m->was->way == a->way          ? m->was
                                                         : NULL;
}

const v2_sbx_route *sbxc_route(const sbxc *s, uint64_t session)
{
    const v2_sbx_route *r = route_now(s, session);
    return r != NULL && r->way != 0 && r->npoint >= 2u ? r : NULL;
}

const v2_sbx_route *sbxc_route_then(const sbxc *s, uint64_t session)
{
    const v2_sbx_route *r = route_now(s, session);
    return r != NULL && r->nthen >= 2u ? r : NULL;
}

uint32_t sbxc_routes(const sbxc *s, uint64_t session)
{
    size_t i = more_index(s, session);
    return i < s->nmore ? s->more[i].nroute : 0;
}

int sbxc_has_nav(const v2_sbx_session *s) { return s != NULL && (s->navdata[0] != '\0' || s->nav_private); }

int sbxc_nav(const sbxc *s)
{
    const v2_sbx_session *ss = sbxc_current(s);
    return s->v.navdata != NULL                     ? SBXC_NAVDATA_HERE
           : !sbxc_has_nav(ss)                      ? SBXC_NAVDATA_NONE
           : ss->nav_private                        ? SBXC_NAVDATA_PRIVATE
                                                    : SBXC_NAVDATA_COMING;
}

const v2_sbx_fms *sbxc_fms(const sbxc *s, uint64_t session)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(s, session);
    size_t i = more_index(s, session);
    const v2_sbx_fms *f = i < s->nmore ? s->more[i].fms : NULL;
    return a != NULL && a->fms != 0 && f != NULL && f->fms == a->fms ? f : NULL;
}

const v2_sbx_fms_line *sbxc_fms_line(const sbxc *s, uint64_t session)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(s, session);
    size_t i = more_index(s, session);
    const v2_sbx_fms_line *l = i < s->nmore ? s->more[i].line : NULL;
    return a != NULL && a->fms != 0 && l != NULL && l->fms == a->fms && l->npoint >= 2u ? l : NULL;
}

const v2_sbx_aircraft *sbxc_by_callsign(const sbxc *s, const char *callsign)
{
    size_t i;
    for (i = 0; i < s->v.nac; i++)
        if (strcmp(s->v.ac[i].callsign, callsign) == 0)
            return &s->v.ac[i];
    return NULL;
}
