/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox in the hub (see sbxhub.h). */
#include "adapter/sbxhub.h"

#include <stdlib.h>
#include <string.h>

#include "adapter/convert.h"
#include "sweatbox/sim.h"

/* adapter.h repeats these numbers for programs that see no other header. */
#define SAME(a, b) ((int)(a) == (int)(b))
typedef char numbers_match[SAME(OA_SBX_ST_PARKED, SBX_ST_PARKED) && SAME(OA_SBX_ST_FINAL, SBX_ST_FINAL) &&
                                   SAME(OA_SBX_ST_CLEAR, SBX_ST_CLEAR) && SAME(OA_SBX_READY, SBXC_READY) &&
                                   SAME(OA_SBX_SAVED, V2_SBX_F_SAVED) && SAME(OA_SBX_L_OTHER, V2_SBX_R_COMMAND) &&
                                   SAME(OA_SBX_LINE_MAX, V2_SBX_LINE_MAX) && SAME(OA_SBX_FILE_MAX, V2_SBX_FILE_MAX) &&
                                   SAME(OA_SBX_NAME_MAX, V2_SBX_FILENAME_MAX)
                               ? 1
                               : -1];

typedef struct {
    uint32_t cmd;
    int state, file;           /* OA_SBX_P_*; 0 a command, 1 to the server, 2 from it */
    size_t done, all;
} number;

typedef struct {
    uint32_t cmd;
    char *data;
    size_t n;
} fetched;

struct sbxhub {
    sbxsnap *now;
    uint32_t gen, gen_sessions, gen_ac, gen_files;
    oa_sbx_line **line;        /* a ring of SBXHUB_LINES */
    size_t first, nlines;
    uint64_t seq;
    uint32_t last;             /* number given out */
    number num[SBXHUB_NUMBERS];
    fetched got[SBXHUB_TAKE];  /* the oldest first */
    size_t ngot;
};

/* ---- snapshots ------------------------------------------------------------------ */

static int32_t whole(uint32_t v) { return v > 0x7fffffffu ? 0x7fffffff : (int32_t)v; }

static void letter(char out[4], uint8_t ch)
{
    memset(out, 0, 4);
    out[0] = (char)(ch > 0x20u && ch < 0x7fu ? ch : 0);
}

static void session_from(const v2_sbx_session *s, oa_sbx_session *o)
{
    o->id = s->id;
    o->owner_cid = s->owner_cid;
    o->mine = s->mine != 0;
    o->paused = s->paused != 0;
    o->delete_parked = s->delete_parked != 0;
    o->spacing = s->spacing != 0;
    o->reports = s->reports != 0;
    o->elapsed_s = s->elapsed_s;
    o->rewind_s = s->rewind_s;
    o->arrivals = s->arrivals;
    o->departures = s->departures;
    o->aircraft = s->aircraft;
    o->waiting = s->waiting;
    o->next_s = s->next_s;
    o->freq_khz = s->freq_khz;
    conv_clean(o->name, sizeof o->name, s->name);
    conv_clean(o->icao, sizeof o->icao, s->icao);
    conv_clean(o->airport, sizeof o->airport, s->airport);
    conv_clean(o->owner, sizeof o->owner, s->owner);
    conv_clean(o->operators, sizeof o->operators, s->operators);
}

static void aircraft_from(const v2_sbx_aircraft *a, oa_sbx_aircraft *o)
{
    o->lat = (double)a->lat_e7 / 1e7;
    o->lon = (double)a->lon_e7 / 1e7;
    o->alt_ft = a->alt_ft;
    o->vs_fpm = a->vs_fpm;
    o->gs_kt = whole(a->gs_kt);
    o->hdg = whole(a->hdg);
    o->track = whole(a->track);
    o->on_ground = a->on_ground != 0;
    o->squawk = whole(a->squawk);
    o->xpdr = a->xpdr;
    o->st = a->st;
    o->want_hdg = a->want_hdg;
    o->want_alt = a->want_alt;
    o->want_kt = a->want_kt;
    o->landing = a->landing;
    o->cleared_takeoff = a->cleared_takeoff != 0;
    o->traffic = a->traffic;
    o->helo = a->helo != 0;
    o->cruise_ft = whole(a->cruise_ft);
    letter(o->engine, a->engine);
    letter(o->weight, a->weight);
    letter(o->rules, a->rules);
    conv_clean(o->callsign, sizeof o->callsign, a->callsign);
    conv_clean(o->type, sizeof o->type, a->type);
    conv_clean(o->dep, sizeof o->dep, a->dep);
    conv_clean(o->arr, sizeof o->arr, a->arr);
    conv_clean(o->status, sizeof o->status, a->status);
    conv_clean(o->todo, sizeof o->todo, a->todo);
    conv_clean(o->runway, sizeof o->runway, a->runway);
    conv_clean(o->hold_short, sizeof o->hold_short, a->hold_short);
    conv_clean(o->on, sizeof o->on, a->on);
    conv_clean(o->route, sizeof o->route, a->route);
    conv_clean(o->remarks, sizeof o->remarks, a->remarks);
}

static void file_from(const v2_sbx_file *f, oa_sbx_file *o)
{
    o->kind = f->kind;
    o->mine = f->mine != 0;
    o->bytes = f->size;
    o->aircraft = f->aircraft;
    o->owner_cid = f->owner_cid;
    o->changed = f->changed > 0x7fffffffffffffffu ? 0 : (int64_t)f->changed;
    conv_clean(o->name, sizeof o->name, f->name);
    conv_clean(o->icao, sizeof o->icao, f->icao);
    conv_clean(o->owner, sizeof o->owner, f->owner);
}

sbxsnap *sbxsnap_make(const sbxc_view *v, uint64_t (*id)(void *ud, uint64_t sid), void *ud)
{
    sbxsnap *s = calloc(1, sizeof *s);
    size_t i;
    if (s == NULL)
        return NULL;
    s->state = v->state;
    s->server = v->server;
    s->current = v->current;
    s->sessions = calloc(v->nsessions + 1u, sizeof *s->sessions);
    s->ac = calloc(v->nac + 1u, sizeof *s->ac);
    s->files = calloc(v->nfiles + 1u, sizeof *s->files);
    if (s->sessions == NULL || s->ac == NULL || s->files == NULL) {
        sbxsnap_free(s);
        return NULL;
    }
    for (i = 0; i < v->nsessions; i++)
        session_from(&v->sessions[i], &s->sessions[i]);
    for (i = 0; i < v->nac; i++) {
        aircraft_from(&v->ac[i], &s->ac[i]);
        s->ac[i].session = id(ud, v->ac[i].session);
    }
    for (i = 0; i < v->nfiles; i++)
        file_from(&v->files[i], &s->files[i]);
    s->nsessions = v->nsessions;
    s->nac = v->nac;
    s->nfiles = v->nfiles;
    return s;
}

void sbxsnap_free(sbxsnap *s)
{
    if (s == NULL)
        return;
    free(s->sessions);
    free(s->ac);
    free(s->files);
    free(s);
}

void sbx_line_from(const sbxc_line *l, oa_sbx_line *o)
{
    memset(o, 0, sizeof *o);
    o->kind = l->kind;
    conv_clean(o->callsign, sizeof o->callsign, l->callsign);
    conv_clean(o->text, sizeof o->text, l->text);
}

/* ---- life ----------------------------------------------------------------------------- */

sbxhub *sbxhub_new(void)
{
    sbxhub *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    x->line = calloc(SBXHUB_LINES, sizeof *x->line);
    if (x->line == NULL) {
        free(x);
        return NULL;
    }
    return x;
}

static void drop_got(sbxhub *x, size_t i)
{
    free(x->got[i].data);
    x->ngot--;
    memmove(&x->got[i], &x->got[i + 1u], (x->ngot - i) * sizeof x->got[0]);
}

static void clear_lines(sbxhub *x)
{
    for (; x->nlines > 0; x->nlines--) {
        free(x->line[x->first]);
        x->line[x->first] = NULL;
        x->first = (x->first + 1u) % SBXHUB_LINES;
    }
}

void sbxhub_free(sbxhub *x)
{
    if (x == NULL)
        return;
    clear_lines(x);
    free(x->line);
    while (x->ngot > 0)
        drop_got(x, 0);
    sbxsnap_free(x->now);
    free(x);
}

void sbxhub_forget(sbxhub *x)
{
    size_t i;
    clear_lines(x);
    while (x->ngot > 0)
        drop_got(x, 0);
    for (i = 0; i < SBXHUB_NUMBERS; i++)
        if (x->num[i].state == OA_SBX_P_RUNNING)
            x->num[i].state = OA_SBX_P_REFUSED;
    x->gen++;
}

static int same(const void *a, size_t na, const void *b, size_t nb, size_t size)
{
    return na == nb && (na == 0 || memcmp(a, b, na * size) == 0);
}

sbxsnap *sbxhub_view(sbxhub *x, sbxsnap *s)
{
    static const sbxsnap none;
    const sbxsnap *a = x->now ? x->now : &none, *b = s ? s : &none;
    sbxsnap *old = x->now;
    int ds = !same(a->sessions, a->nsessions, b->sessions, b->nsessions, sizeof *b->sessions);
    int da = !same(a->ac, a->nac, b->ac, b->nac, sizeof *b->ac);
    int df = !same(a->files, a->nfiles, b->files, b->nfiles, sizeof *b->files);
    x->gen_sessions += (uint32_t)ds;
    x->gen_ac += (uint32_t)da;
    x->gen_files += (uint32_t)df;
    if (ds || da || df || a->state != b->state || a->current != b->current ||
        memcmp(&a->server, &b->server, sizeof a->server) != 0)
        x->gen++;
    x->now = s;
    return old;
}

const sbxsnap *sbxhub_now(const sbxhub *x) { return x->now; }

/* ---- numbers ----------------------------------------------------------------------------- */

static const number *number_of(const sbxhub *x, uint32_t cmd)
{
    const number *n = &x->num[cmd % SBXHUB_NUMBERS];
    return cmd != 0 && n->cmd == cmd ? n : NULL;
}

static number *under_way(sbxhub *x, uint32_t cmd)
{
    number *n = &x->num[cmd % SBXHUB_NUMBERS];
    return cmd != 0 && n->cmd == cmd && n->state == OA_SBX_P_RUNNING ? n : NULL;
}

uint32_t sbxhub_number(sbxhub *x, int file, size_t bytes)
{
    size_t i, ups = 0;
    number *n;
    uint32_t cmd = x->last + 1u;
    if (cmd == 0)
        cmd = 1;
    n = &x->num[cmd % SBXHUB_NUMBERS];
    for (i = 0; file == 1 && i < SBXHUB_NUMBERS; i++)
        ups += x->num[i].state == OA_SBX_P_RUNNING && x->num[i].file == 1;
    if (n->state == OA_SBX_P_RUNNING || ups >= SBXHUB_UPLOADS)
        return 0;
    x->last = cmd;
    n->cmd = cmd;
    n->state = OA_SBX_P_RUNNING;
    n->file = file;
    n->done = 0;
    n->all = bytes;
    x->gen++;
    return cmd;
}

int sbxhub_running(const sbxhub *x, uint32_t cmd)
{
    const number *n = number_of(x, cmd);
    return n == NULL || n->state != OA_SBX_P_RUNNING ? 0 : n->file != 0 ? 2 : 1;
}

void sbxhub_moved(sbxhub *x, uint32_t cmd, size_t done, size_t all)
{
    number *n = under_way(x, cmd);
    if (n == NULL || (n->done == done && n->all == all))
        return;
    n->done = done;
    n->all = all;
    x->gen++;
}

void sbxhub_progress(const sbxhub *x, uint32_t cmd, oa_sbx_progress *out)
{
    const number *n = number_of(x, cmd);
    if (n == NULL)
        return;
    out->state = n->state;
    out->done = (uint32_t)n->done;
    out->all = (uint32_t)n->all;
}

void sbxhub_fetched(sbxhub *x, uint32_t cmd, char *data, size_t n)
{
    if (x->ngot == SBXHUB_TAKE)
        drop_got(x, 0);
    x->got[x->ngot].cmd = cmd;
    x->got[x->ngot].data = data;
    x->got[x->ngot++].n = n;
}

int sbxhub_take(sbxhub *x, uint32_t cmd, void *out, size_t cap, size_t *n)
{
    size_t i;
    for (i = 0; i < x->ngot && x->got[i].cmd != cmd; i++) {
    }
    if (i == x->ngot)
        return 0;
    *n = x->got[i].n;
    if (*n > cap || (out == NULL && *n > 0))
        return -1;
    if (*n > 0)
        memcpy(out, x->got[i].data, *n);
    drop_got(x, i);
    return 1;
}

/* ---- the conversation ----------------------------------------------------------------------- */

void sbxhub_line(sbxhub *x, const oa_sbx_line *l)
{
    size_t n = strlen(l->text), at;
    oa_sbx_line *copy = malloc(offsetof(oa_sbx_line, text) + n + 1u); /* no longer than its text */
    number *num = under_way(x, l->cmd);
    if (num != NULL && l->kind == OA_SBX_L_OK) {
        num->done = num->all;
        num->state = OA_SBX_P_DONE;
    } else if (num != NULL && l->kind == OA_SBX_L_ERROR) {
        num->state = OA_SBX_P_REFUSED;
    }
    x->gen++;
    if (copy == NULL)
        return;
    memcpy(copy, l, offsetof(oa_sbx_line, text));
    memcpy(copy->text, l->text, n + 1u);
    copy->seq = ++x->seq;
    if (x->nlines == SBXHUB_LINES) {
        free(x->line[x->first]);
        x->line[x->first] = NULL;
        x->first = (x->first + 1u) % SBXHUB_LINES;
        x->nlines--;
    }
    at = (x->first + x->nlines++) % SBXHUB_LINES;
    x->line[at] = copy;
}

/* ---- copies for the caller --------------------------------------------------------------------- */

static void copy_item(unsigned char *to, size_t item, const void *ours, size_t size)
{
    memcpy(to, ours, item < size ? item : size);
    if (item > size)
        memset(to + size, 0, item - size);
}

size_t sbx_copy_out(void *out, size_t item, size_t cap, const void *ours, size_t size, size_t n)
{
    size_t i;
    if (item == 0)
        item = size;
    for (i = 0; out != NULL && i < n && i < cap; i++)
        copy_item((unsigned char *)out + i * item, item, (const unsigned char *)ours + i * size, size);
    return n;
}

void sbxhub_status(const sbxhub *x, oa_sbx_status *out)
{
    const sbxsnap *s = x->now;
    out->gen = x->gen;
    out->gen_sessions = x->gen_sessions;
    out->gen_aircraft = x->gen_ac;
    out->gen_files = x->gen_files;
    out->last_line = x->seq;
    if (s == NULL)
        return;
    out->state = s->state;
    out->enabled = s->server.enabled != 0;
    out->forced = s->server.forced != 0;
    out->may_operate = s->server.may_operate != 0;
    out->may_admin = s->server.may_admin != 0;
    out->min_rating = s->server.min_rating;
    out->max_sessions = s->server.max_sessions;
    out->max_aircraft = s->server.max_aircraft;
    out->session = s->current;
    out->sessions = (uint32_t)s->nsessions;
    out->aircraft = (uint32_t)s->nac;
    out->files = (uint32_t)s->nfiles;
}

size_t sbxhub_sessions(const sbxhub *x, void *out, size_t item, size_t cap)
{
    return x->now ? sbx_copy_out(out, item, cap, x->now->sessions, sizeof(oa_sbx_session), x->now->nsessions) : 0u;
}

size_t sbxhub_aircraft(const sbxhub *x, void *out, size_t item, size_t cap)
{
    return x->now ? sbx_copy_out(out, item, cap, x->now->ac, sizeof(oa_sbx_aircraft), x->now->nac) : 0u;
}

size_t sbxhub_files(const sbxhub *x, void *out, size_t item, size_t cap)
{
    return x->now ? sbx_copy_out(out, item, cap, x->now->files, sizeof(oa_sbx_file), x->now->nfiles) : 0u;
}

size_t sbxhub_lines(const sbxhub *x, uint64_t after, void *out, size_t item, size_t cap)
{
    size_t i, n = 0;
    if (item == 0)
        item = sizeof(oa_sbx_line);
    if (out == NULL)
        return 0;
    for (i = 0; i < x->nlines && n < cap; i++) {
        const oa_sbx_line *l = x->line[(x->first + i) % SBXHUB_LINES];
        if (l->seq > after)
            copy_item((unsigned char *)out + item * n++, item, l, offsetof(oa_sbx_line, text) + strlen(l->text) + 1u);
    }
    return n;
}
