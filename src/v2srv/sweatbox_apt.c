/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox (sweatbox.h): the airports of its sessions. A session begins at one, and others come by themselves: when an aircraft is
 * about to arrive, when somebody looks there, and when a command or a scenario names one. They go again when nothing has to do with
 * them.
 *
 * A layout is from the library, where a file of the session's owner comes before others', or else from the server's airport data
 * (v2srv_config.apts_*, X-Plane's airports). A worker reads and prepares it. It is in memory once, however many sessions have it
 * (sb_field), and looked for once, however many want it (sb_fetch).
 *
 * Whoever waits for one asks again each tick, and nothing calls back: a session, a command or a client can end at any time, and
 * then nobody asks any more. */
#include "v2srv/sweatbox.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "text/server.h"

#define LOOK_MS 5000             /* so often it is looked which airports a session should have */
#define UNUSED_MS (10 * 60000)   /* one that nothing had to do with for so long goes */
#define ASK_MS 1000              /* so often the server's airport data is asked for what is on its way */
#define GIVE_UP_MS 60000         /* and no longer than this */
#define TELL_MS 8000             /* who waits hears that it is still on its way: clients take silence for a lost connection */
#define NOBODY_MS (10 * 60000)   /* not looked for again before that, */
#define NOT_NOW_MS 60000         /* or that, */
#define ASKED_AGAIN_MS 5000      /* but this when somebody asks */
#define KEEP_MS 15000            /* a layout that nobody took */
#define FETCHES 256u             /* of so many it is known that nobody has them; of more, only for a moment */
#define LARGE_EDGES 150          /* so many pieces of taxiway, and a tower: a large airport */
#define INDEX_KEEP_MS 60000      /* the list of the server's airports, while no session is open */
#define OFF_NM 5.0               /* a layout is so near to where its airport is, or it is another one's */
#define TEXT_MAX (32u * 1024u * 1024u) /* of one airport in the data: the largest have 4 MB */
#define WAITS_MAX 3u             /* a command waits for so many airports */
#define FINDS_PER_S 5.0          /* of one client */
#define FINDS_MOST 3u            /* at the same time */
#define AROUND_NM 60.0

struct sb_fetch {                /* a layout that is looked for, or was found just now */
    uint32_t n;
    char icao[8];
    uint8_t from;                /* V2_SBX_FROM_LIBRARY: file; _SERVER */
    uint8_t state;               /* V2_SBX_APT_* */
    uint8_t why;                 /* NOBODY: SB_NOT_* */
    uint8_t busy;                /* a worker has it */
    text_lang lang;              /* of err */
    char err[200];
    sb_file file;
    sb_field *f;                 /* HERE */
    uint32_t since_ms, next_ms;  /* COMING: when it is asked for again; NOBODY: when it is looked for again */
    uint32_t used_ms;            /* somebody waits */
    struct sb_fetch *next;
};

static int due(uint32_t now, uint32_t at) { return v2_time_diff(now, at) >= 0; }

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

/* In capitals: 1, or 0: it is no code. */
static int code_of(const char *word, char out[8])
{
    size_t i;
    for (i = 0; word[i] != '\0' && i < 7u; i++)
        out[i] = up(word[i]);
    out[i] = '\0';
    return word[i] == '\0' && sbx_icao_ok(out);
}

/* ---- layouts in memory --------------------------------------------------------------- */

static sb_field *field_known(const sbox *b, const char *digest)
{
    sb_field *f;
    for (f = b->fields; f != NULL && strcmp(f->digest, digest) != 0; f = f->next) {
    }
    return f;
}

void sb_field_drop(sb_field *f)
{
    sb_field **at;
    if (f == NULL || --f->refs > 0)
        return;
    for (at = &f->b->fields; *at != NULL && *at != f; at = &(*at)->next) {
    }
    if (*at != NULL)
        *at = f->next;
    f->b->field_bytes -= f->bytes;
    sb_blob_drop(f->file);
    sbx_field_drop(f->f);
    free(f);
}

static void place_clear(sb_place *p)
{
    sb_field_drop(p->f);
    memset(p, 0, sizeof *p);
}

static void sync_places(sb_sess *ss);

/* Memory for one more: layouts that nothing needs go before their time. */
static void fetch_free(struct sb_fetch **at);
static int find_submit(sbox *b, sb_job *j);
static int memory_for(sbox *b, size_t bytes)
{
    struct sb_fetch **at = &b->fetches;
    sb_sess *ss;
    size_t i;
    while (*at != NULL && b->field_bytes + bytes > b->field_max)
        if ((*at)->state == V2_SBX_APT_HERE && v2_time_diff(b->v->now_ms, (*at)->used_ms) > ASK_MS)
            fetch_free(at);
        else
            at = &(*at)->next;
    for (ss = b->ss; ss != NULL; ss = ss->next) {
        for (i = 0; i < SB_PLACES && b->field_bytes + bytes > b->field_max; i++)
            if (ss->apt[i].used && ss->apt[i].state == V2_SBX_APT_HERE && v2_time_diff(b->v->now_ms, ss->apt[i].used_ms) > LOOK_MS)
                (void)sbx_sim_drop_field(ss->sim, ss->apt[i].icao); /* not the first one, nor one in use */
        sync_places(ss);
    }
    return b->field_bytes + bytes <= b->field_max;
}

/* What a worker made: a reference to the one layout with that file. NULL: no memory for more; force: the session has it already. */
static sb_field *field_take(sbox *b, sbx_field *made, const char *digest, const char *entry, int force)
{
    sb_field *f = field_known(b, digest);
    size_t bytes;
    if (f != NULL) {
        sbx_field_drop(made);
        f->refs++;
        return f;
    }
    bytes = sbx_field_bytes(made);
    if ((!memory_for(b, bytes) && !force) || (f = calloc(1, sizeof *f)) == NULL || (f->file = calloc(1, sizeof *f->file)) == NULL) {
        free(f);
        sbx_field_drop(made);
        return NULL;
    }
    f->b = b;
    f->refs = 1;
    v2s_strcpy(f->digest, sizeof f->digest, digest);
    v2s_strcpy(f->entry, sizeof f->entry, entry);
    f->f = made;
    f->file->refs = 1;
    f->file->of = sbx_field_keep(made);
    f->file->p = sbx_field_file(made).p;
    f->file->n = sbx_field_file(made).n;
    f->bytes = bytes;
    b->field_bytes += bytes;
    f->next = b->fields;
    b->fields = f;
    return f;
}

int sb_apt_got_from(sbox *b, sb_got *g, const char *digest)
{
    if (g->made != NULL && (g->f = field_take(b, g->made, digest, g->entry, 0)) == NULL)
        g->why = SB_NOT_FULL;
    g->made = NULL;
    return g->f != NULL;
}

void sb_apt_got_free(sb_got *got, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        sbx_field_drop(got[i].made);
        sb_field_drop(got[i].f);
    }
    free(got);
}

/* ---- the library ------------------------------------------------------------------------ */

/* Which of its files for an airport: the owner's before others', and among those one that is called like it, then the newest. */
static const sb_file *best_file(const sbox *b, const char *what, int cid, int by_name)
{
    const sb_file *best = NULL;
    int most = 0;
    size_t i;
    for (i = 0; i < SB_SLOTS && what[0] != '\0'; i++) {
        const sb_file *f = &b->files[i];
        int its, called, k;
        if (f->used != 1 || f->kind != V2_SBX_F_AIRPORT)
            continue;
        its = sb_same(f->icao, what);
        called = sb_same(f->name, what);
        if (!its && !(by_name && called))
            continue;
        k = 1 + (cid > 0 && f->cid == cid ? 2 : 0) + (called ? 1 : 0);
        if (k > most || (k == most && f->changed > best->changed)) {
            best = f;
            most = k;
        }
    }
    return best;
}

const sb_file *sb_apt_file(const sbox *b, const char *icao, int cid) { return best_file(b, icao, cid, 0); }
const sb_file *sb_apt_file_named(const sbox *b, const char *what, int cid) { return best_file(b, what, cid, 1); }

static const struct sb_where *where_known(const sbox *b, const char *digest)
{
    size_t i;
    for (i = 0; i < sizeof b->where / sizeof b->where[0]; i++)
        if (b->where[i].digest[0] != '\0' && strcmp(b->where[i].digest, digest) == 0)
            return &b->where[i];
    return NULL;
}

static void where_note(sbox *b, const sb_field *f)
{
    struct sb_where *w;
    sbx_pt at;
    if (where_known(b, f->digest) != NULL || sbx_apt_centre(sbx_field_apt(f->f), &at) != 0)
        return;
    w = &b->where[b->nwhere++ % (sizeof b->where / sizeof b->where[0])];
    memcpy(w->digest, f->digest, sizeof w->digest);
    w->at = at;
}

/* ---- the server's airport data ------------------------------------------------------------- */

/* How it is with that, as it was asked last (source_look). */
static int source_state(const sbox *b) { return b->source.state; }

struct sb_index {                /* the list of its airports; workers read in it. Counted on the loop */
    v2srv *v;
    unsigned refs;
    const aptdat_index *x;
    sb_blob *places;             /* where they are (V2_SBX_F_PLACES), once somebody wanted that */
    uint8_t placing, no_places;  /* a worker is at it; it cannot be made */
};

void sb_index_drop(struct sb_index *x)
{
    if (x == NULL || --x->refs > 0)
        return;
    x->v->cfg.apts_index_done(x->v->cfg.apts_ctx, x->x);
    sb_blob_drop(x->places);
    free(x);
}

static void index_over(sbox *b)
{
    sb_index_drop(b->index);
    b->index = NULL;
}

static void source_look(sbox *b);

/* Nobody asked for a while (sb_apt_step): it can be another state by now. At most once in a tick, before anything of the list is used. */
static void source_fresh(sbox *b)
{
    if (b->source_n == 0 || v2_time_diff(b->v->now_ms, b->source_ms) >= ASK_MS)
        source_look(b);
}

/* The list of its airports: 1, or 0: ask again; -1: not now. */
static int index_have(sbox *b)
{
    const aptdat_index *x = NULL;
    int rc;
    source_fresh(b);
    b->index_ms = b->v->now_ms;
    if (b->index != NULL)
        return 1;
    if (source_state(b) != V2_SBX_SOURCE_READY)
        return -1;
    rc = b->v->cfg.apts_index(b->v->cfg.apts_ctx, &x);
    if (rc <= 0)
        return rc;
    if (x == NULL)
        return -1;
    if ((b->index = calloc(1, sizeof *b->index)) == NULL) {
        b->v->cfg.apts_index_done(b->v->cfg.apts_ctx, x);
        return -1;
    }
    b->index->v = b->v;
    b->index->refs = 1;
    b->index->x = x;
    return 1;
}

const char *sb_apt_code(const aptdat_entry *e) { return e->icao[0] != '\0' ? e->icao : e->id; }

int sb_apt_entry(sbox *b, const char *code, const aptdat_entry **e)
{
    int rc = index_have(b);
    if (rc <= 0)
        return rc < 0 ? -2 : 0;
    return (*e = aptdat_index_find(b->index->x, code)) != NULL ? 1 : -1;
}

/* Why there is no layout from the source now. */
static uint8_t source_why(const sbox *b)
{
    switch (source_state(b)) {
    case V2_SBX_SOURCE_OFF: return SB_NOT_OFF;
    case V2_SBX_SOURCE_COMING: return SB_NOT_COMING;
    case V2_SBX_SOURCE_FAILED: return SB_NOT_FAILED;
    case V2_SBX_SOURCE_READY: return SB_NOT_NOW;
    default: return SB_NOT_NOBODY;
    }
}

/* ---- looking for one ----------------------------------------------------------------------------- */

static void fetch_not(sbox *b, struct sb_fetch *x, int why)
{
    x->state = V2_SBX_APT_NOBODY;
    x->why = (uint8_t)why;
    x->since_ms = b->v->now_ms;
    x->next_ms = b->v->now_ms + (why == SB_NOT_NOBODY || why == SB_NOT_DAMAGED || why == SB_NOT_RUNWAY || why == SB_NOT_BECAUSE ? NOBODY_MS : NOT_NOW_MS);
}

static void fetch_here(sbox *b, struct sb_fetch *x, sb_field *f)
{
    x->f = f; /* a reference */
    x->state = V2_SBX_APT_HERE;
    x->why = 0;
    where_note(b, f);
}

/* A worker reads it (text: from the source, else the library has it) and makes the layout. */
static void fetch_read(sbox *b, struct sb_fetch *x, char *text, size_t n, const aptdat_entry *e)
{
    sb_job *j = sb_lib_job(b, J_LAYOUT, NULL);
    if (j == NULL || (j->got = calloc(1, sizeof *j->got)) == NULL) {
        free(text);
        sb_job_free(j);
        fetch_not(b, x, SB_NOT_NOW);
        return;
    }
    j->ngot = 1;
    j->id = x->n;
    j->lang = x->lang;
    j->text = text;
    j->n = n;
    j->got->from = x->from;
    v2s_strcpy(j->got->icao, sizeof j->got->icao, x->icao);
    j->got->file = x->file;
    if (e != NULL) {
        v2s_strcpy(j->got->entry, sizeof j->got->entry, e->id);
        j->got->at.lat = (double)e->lat;
        j->got->at.lon = (double)e->lon;
        j->got->have_at = 1;
    }
    x->busy = 1;
    sb_lib_submit(b, &b->reads, j);
}

/* A heliport, or a place for balloons: nothing here can use it. */
static int bare(const aptdat_entry *e) { return e->runways == 0 && e->taxi_edges == 0; }

/* The next thing to do for one that is on its way. */
static void fetch_go(sbox *b, struct sb_fetch *x)
{
    const aptdat_entry *e = NULL;
    sb_field *f;
    char *text = NULL;
    size_t n = 0;
    int rc;
    x->next_ms = b->v->now_ms + ASK_MS;
    if (x->from == V2_SBX_FROM_LIBRARY) {
        if ((f = field_known(b, x->file.digest)) != NULL) {
            f->refs++;
            fetch_here(b, x, f);
        } else {
            fetch_read(b, x, NULL, 0, NULL);
        }
        return;
    }
    source_fresh(b);
    if (source_state(b) != V2_SBX_SOURCE_READY) {
        fetch_not(b, x, source_why(b));
        return;
    }
    rc = sb_apt_entry(b, x->icao, &e);
    if (rc < 0 || (rc > 0 && !sb_same(sb_apt_code(e), x->icao))) { /* known by another code: who asked for that wants this one */
        fetch_not(b, x, rc == -2 ? SB_NOT_NOW : SB_NOT_NOBODY);
        return;
    }
    for (f = rc > 0 ? b->fields : NULL; f != NULL && strcmp(f->entry, e->id) != 0; f = f->next) {
    }
    if (f != NULL) {
        f->refs++;
        fetch_here(b, x, f);
        return;
    }
    if (rc > 0 && bare(e)) {
        fetch_not(b, x, SB_NOT_RUNWAY);
        return;
    }
    if (rc > 0)
        rc = b->v->cfg.apts_text(b->v->cfg.apts_ctx, e->id, &text, &n);
    if (rc > 0 && text != NULL && n > 0 && n <= TEXT_MAX) {
        fetch_read(b, x, text, n, e);
    } else if (rc > 0) {
        free(text);
        log_warn(TE(server_sweatbox_log_layout_not), x->icao, TE(server_sweatbox_log_layout_size));
        fetch_not(b, x, SB_NOT_DAMAGED);
    } else if (rc < 0) {
        fetch_not(b, x, rc == -1 ? SB_NOT_NOBODY : SB_NOT_NOW);
    } else if (v2_time_diff(b->v->now_ms, x->since_ms) >= GIVE_UP_MS) {
        fetch_not(b, x, SB_NOT_NOW);
    }
}

static void fetch_begin(sbox *b, struct sb_fetch *x, text_lang lang)
{
    x->state = V2_SBX_APT_COMING;
    x->why = 0;
    x->err[0] = '\0';
    x->lang = lang;
    x->since_ms = b->v->now_ms;
    fetch_go(b, x);
}

/* The one for that airport, from this file (NULL: the source): begun if nobody looks for it yet. asked: by somebody, just now. NULL: no
 * memory. */
static struct sb_fetch *fetch_get(sbox *b, const char *icao, const sb_file *file, int asked, text_lang lang)
{
    struct sb_fetch *x;
    uint32_t now = b->v->now_ms;
    for (x = b->fetches; x != NULL; x = x->next)
        if (file != NULL ? x->from == V2_SBX_FROM_LIBRARY && strcmp(x->file.digest, file->digest) == 0
                         : x->from == V2_SBX_FROM_SERVER && sb_same(x->icao, icao))
            break;
    if (x == NULL) {
        if ((x = calloc(1, sizeof *x)) == NULL)
            return NULL;
        do {
            x->n = ++b->fetch_n;
        } while (x->n == 0);
        v2s_strcpy(x->icao, sizeof x->icao, icao);
        x->from = file != NULL ? V2_SBX_FROM_LIBRARY : V2_SBX_FROM_SERVER;
        if (file != NULL)
            x->file = *file;
        x->next = b->fetches;
        b->fetches = x;
        fetch_begin(b, x, lang);
    } else if (x->state == V2_SBX_APT_NOBODY && !x->busy &&
               (due(now, x->next_ms) || (asked && v2_time_diff(now, x->since_ms) >= ASKED_AGAIN_MS))) {
        fetch_begin(b, x, lang);
    }
    x->used_ms = now;
    return x;
}

static void fetch_free(struct sb_fetch **at)
{
    struct sb_fetch *x = *at;
    *at = x->next;
    sb_field_drop(x->f);
    free(x);
}

/* Those that could not be had are looked for anew: the library or the source has something else now. */
static void fetches_again(sbox *b, int from)
{
    struct sb_fetch *x;
    for (x = b->fetches; x != NULL; x = x->next)
        if (x->state == V2_SBX_APT_NOBODY && (from == 0 || x->from == from))
            x->next_ms = b->v->now_ms;
}

static void fetches_step(sbox *b)
{
    struct sb_fetch **at = &b->fetches;
    uint32_t now = b->v->now_ms;
    unsigned n = 0;
    while (*at != NULL) {
        struct sb_fetch *x = *at;
        int32_t idle = v2_time_diff(now, x->used_ms);
        if (!x->busy && idle >= KEEP_MS && (x->state != V2_SBX_APT_NOBODY || idle >= NOBODY_MS || ++n > FETCHES)) {
            fetch_free(at);
            continue;
        }
        if (x->state == V2_SBX_APT_COMING && !x->busy && due(now, x->next_ms))
            fetch_go(b, x);
        at = &x->next;
    }
}

void sb_apt_why(const sbox *b, const char *icao, int why, const char *err, text_lang lang, sb_text *t)
{
    sbt_init(t);
    switch (why) {
    case SB_NOT_OFF: sbt_put(t, TL(lang, server_sweatbox_airport_not_off), icao); break;
    case SB_NOT_COMING: sbt_put(t, TL(lang, server_sweatbox_airport_not_coming), icao, (int)b->source.percent); break;
    case SB_NOT_FAILED: sbt_put(t, TL(lang, server_sweatbox_airport_not_failed), icao); break;
    case SB_NOT_NOW: sbt_put(t, TL(lang, server_sweatbox_airport_not_now), icao); break;
    case SB_NOT_DAMAGED: sbt_put(t, TL(lang, server_sweatbox_airport_not_damaged), icao); break;
    case SB_NOT_RUNWAY: sbt_put(t, TL(lang, server_sweatbox_airport_not_runway), icao); break;
    case SB_NOT_FULL: sbt_put(t, "%s", TL(lang, server_sweatbox_airport_not_full)); break;
    case SB_NOT_BECAUSE:
        sbt_cat(t, err, (const char *)NULL);
        break;
    default:
        if (source_state(b) == V2_SBX_SOURCE_READY)
            sbt_put(t, TL(lang, server_sweatbox_airport_not_known), icao);
        else
            sbt_put(t, TL(lang, server_sweatbox_airport_not_here), icao);
        break;
    }
}

/* ---- names for a saved session ------------------------------------------------------------------------ */

static const sb_file *file_of(const sbox *b, const char *digest)
{
    size_t i;
    for (i = 0; i < SB_SLOTS; i++)
        if (b->files[i].used == 1 && b->files[i].kind == V2_SBX_F_AIRPORT && strcmp(b->files[i].digest, digest) == 0)
            return &b->files[i];
    return NULL;
}

static int name_of(const sb_sess *ss, const sbx_field *f, int library, char name[SBX_LAYOUT_NAME_MAX + 1])
{
    const sb_field *k;
    sb_text t;
    for (k = ss->b->fields; k != NULL && k->f != f; k = k->next) {
    }
    if (k == NULL)
        return 0;
    sbt_init(&t);
    if (file_of(ss->b, k->digest) != NULL)
        sbt_cat(&t, "library ", k->digest, (const char *)NULL);
    else if (!library && k->entry[0] != '\0')
        sbt_cat(&t, "source ", k->digest, " ", k->entry, (const char *)NULL);
    else
        return 0;
    v2s_strcpy(name, SBX_LAYOUT_NAME_MAX + 1u, t.s);
    return 1;
}

int sb_apt_name(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1]) { return name_of(ctx, f, 0, name); }
int sb_apt_name_library(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1]) { return name_of(ctx, f, 1, name); }

/* ---- the airports of a session --------------------------------------------------------------------- */

sb_place *sb_apt_at(sb_sess *ss, const char *icao)
{
    const sbx_apt *a = icao[0] == '\0' ? sbx_sim_airport(ss->sim) : NULL;
    size_t i;
    if (icao[0] == '\0' && a == NULL)
        return NULL;
    if (a != NULL)
        icao = a->icao;
    for (i = 0; i < SB_PLACES; i++)
        if (ss->apt[i].used && sb_same(ss->apt[i].icao, icao))
            return &ss->apt[i];
    return NULL;
}

const sbx_apt *sb_apt_of(const sb_place *p) { return p != NULL && p->f != NULL ? sbx_field_apt(p->f->f) : NULL; }

static sb_place *place_add(sb_sess *ss, const char *icao)
{
    sb_place *p = NULL;
    size_t i;
    for (i = 0; i < SB_PLACES; i++) {
        sb_place *q = &ss->apt[i];
        if (!q->used) {
            p = q;
            break;
        }
        if (q->state != V2_SBX_APT_HERE && (p == NULL || v2_time_diff(q->used_ms, p->used_ms) < 0))
            p = q; /* there are 16 with a layout at most, so there is one */
    }
    if (p == NULL)
        return NULL;
    place_clear(p);
    p->used = 1;
    v2s_strcpy(p->icao, sizeof p->icao, icao);
    p->state = V2_SBX_APT_COMING;
    p->used_ms = ss->b != NULL ? ss->b->v->now_ms : 0;
    ss->apt_dirty = 1;
    return p;
}

/* The simulation took some out. */
static void sync_places(sb_sess *ss)
{
    size_t i;
    for (i = 0; i < SB_PLACES; i++) {
        sb_place *p = &ss->apt[i];
        if (p->used && p->state == V2_SBX_APT_HERE && (sbx_sim_airport(ss->sim) == NULL || sbx_sim_field(ss->sim, p->icao) != p->f->f)) {
            place_clear(p);
            ss->apt_dirty = 1;
        }
    }
}

/* This layout is there now, in the simulation as well. */
static void place_put(sb_sess *ss, sb_field *f, uint8_t from, const char *file)
{
    const sbx_apt *a = sbx_field_apt(f->f);
    sb_place *p;
    size_t i;
    sync_places(ss);
    for (i = 0; i < SB_PLACES && !(ss->apt[i].used && sb_same(ss->apt[i].icao, a->icao)); i++) {
    }
    if ((p = i < SB_PLACES ? &ss->apt[i] : place_add(ss, a->icao)) == NULL)
        return;
    f->refs++;
    sb_field_drop(p->f);
    p->f = f;
    p->state = V2_SBX_APT_HERE;
    p->why = 0;
    p->from = from;
    v2s_strcpy(p->file, sizeof p->file, file);
    p->have_centre = (uint8_t)(sbx_apt_centre(a, &p->centre) == 0);
    if (ss->b != NULL) {
        p->gen = ++ss->b->apt_gen;
        p->used_ms = ss->b->v->now_ms;
    }
    ss->apt_dirty = 1;
}

int sb_apt_put(sb_sess *ss, const sb_got *g, int first, char *err, size_t cap)
{
    const sbx_apt *a = sbx_field_apt(g->f->f);
    sbox *b = ss->b;
    size_t i;
    if (sbx_sim_airport(ss->sim) == NULL)
        first = 1;
    if ((first ? sbx_sim_only_field(ss->sim, g->f->f, err, cap) : sbx_sim_add_field(ss->sim, g->f->f, err, cap)) != 0)
        return -1;
    place_put(ss, g->f, g->from, g->from == V2_SBX_FROM_LIBRARY ? g->file.name : "");
    for (i = 0; first && b != NULL && i < b->ncl; i++)
        if (b->cl[i]->cur == ss->id)
            b->cl[i]->at_apt[0] = '\0';
    if (first || sb_same(sbx_sim_airport(ss->sim)->icao, a->icao))
        sb_sess_airport(ss, g->from == V2_SBX_FROM_LIBRARY ? g->file.name : a->icao);
    return 0;
}

/* A session that a worker loaded: the same layouts as others have, if they are the same. */
void sb_apt_adopt(sb_sess *ss, sb_got *got, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        sbx_field *own = sbx_sim_field(ss->sim, got[i].icao);
        sb_field *f;
        if (own == NULL || got[i].digest[0] == '\0' ||
            (f = field_take(ss->b, sbx_field_keep(own), got[i].digest, got[i].entry, 1)) == NULL)
            continue;
        (void)sbx_sim_share_field(ss->sim, got[i].icao, f->f);
        if (got[i].from == V2_SBX_FROM_FILE && file_of(ss->b, got[i].digest) != NULL) { /* the session brought along what the library has */
            got[i].from = V2_SBX_FROM_LIBRARY;
            got[i].file = *file_of(ss->b, got[i].digest);
        } else if (got[i].from == V2_SBX_FROM_FILE && f->entry[0] != '\0') {
            got[i].from = V2_SBX_FROM_SERVER;
        }
        place_put(ss, f, got[i].from, got[i].from == V2_SBX_FROM_LIBRARY ? got[i].file.name : "");
        sb_field_drop(f);
    }
}

void sb_apt_forget(sb_sess *ss)
{
    size_t i;
    for (i = 0; i < SB_PLACES; i++)
        place_clear(&ss->apt[i]);
}

/* What became of it, for one that is not here yet. file: of the library, which others may have looked for by another name. */
static void place_follow(sb_sess *ss, sb_place *p, struct sb_fetch *x, const sb_file *file)
{
    char err[SB_WHY_MAX] = "";
    sb_got g;
    if (x == NULL || x->state == V2_SBX_APT_COMING) {
        if (p->state != V2_SBX_APT_COMING)
            ss->apt_dirty = 1;
        p->state = V2_SBX_APT_COMING;
        return;
    }
    if (x->state == V2_SBX_APT_HERE) {
        char icao[8];
        memset(&g, 0, sizeof g);
        g.f = x->f;
        g.from = x->from;
        g.file = file != NULL ? *file : x->file;
        memcpy(icao, p->icao, sizeof icao); /* p may be another one afterwards: others can go for it */
        if (sb_same(sbx_field_apt(x->f->f)->icao, icao) && sb_apt_put(ss, &g, 0, err, sizeof err) == 0)
            return;
        if ((p = sb_apt_at(ss, icao)) == NULL)
            return;
    }
    if (p->state != V2_SBX_APT_NOBODY)
        ss->apt_dirty = 1;
    p->state = V2_SBX_APT_NOBODY;
    p->why = x->state == V2_SBX_APT_HERE ? SB_NOT_BECAUSE : x->why;
    sb_cut(p->err, sizeof p->err, slice_cstr(x->state == V2_SBX_APT_HERE ? err : x->err));
}

int sb_apt_need(sb_sess *ss, const char *icao, int asked, text_lang lang, sb_place **out)
{
    sbox *b = ss->b;
    sb_place *p = NULL;
    char code[8];
    if (out != NULL)
        *out = NULL;
    if ((p = sb_apt_at(ss, icao)) == NULL && (!code_of(icao, code) || (p = place_add(ss, code)) == NULL))
        return V2_SBX_APT_NOBODY;
    p->used_ms = b->v->now_ms;
    if (p->state != V2_SBX_APT_HERE) {
        const sb_file *file;
        memcpy(code, p->icao, sizeof code);
        file = sb_apt_file(b, code, ss->owner_cid);
        place_follow(ss, p, fetch_get(b, code, file, asked, lang), file);
        if ((p = sb_apt_at(ss, code)) == NULL)
            return V2_SBX_APT_NOBODY;
    }
    if (out != NULL)
        *out = p;
    return p->state;
}

int sb_apt_where(void *ud, const char *icao, sbx_pt *pos)
{
    sb_sess *ss = ud;
    sbox *b = ss->b;
    const aptdat_entry *e;
    const struct sb_where *w;
    const sb_file *f;
    sb_place *p;
    if (b == NULL) /* a worker reads it */
        return 0;
    if ((p = sb_apt_at(ss, icao)) != NULL && p->have_centre) {
        *pos = p->centre;
        return 1;
    }
    if ((f = sb_apt_file(b, icao, ss->owner_cid)) != NULL && (w = where_known(b, f->digest)) != NULL) {
        *pos = w->at;
        return 1;
    }
    if (sb_apt_entry(b, icao, &e) == 1) {
        pos->lat = (double)e->lat;
        pos->lon = (double)e->lon;
        return 1;
    }
    if (f != NULL && ss->apt_unknown[0] == '\0')
        (void)code_of(icao, ss->apt_unknown);
    return 0;
}

int sb_apt_code_for(sbox *b, sb_sess *ss, int cid, const char *word, char code[8])
{
    const aptdat_entry *e;
    const sb_file *f;
    int is = code_of(word, code);
    if (is && ss != NULL && sb_apt_of(sb_apt_at(ss, code)) != NULL)
        return 1;
    if ((f = sb_apt_file_named(b, word, cid)) != NULL && code_of(f->icao, code))
        return 1;
    if (sb_apt_entry(b, word, &e) == 1)
        return code_of(sb_apt_code(e), code);
    return is;
}

/* Which ones it should have, and which not any more. */
static void look(sbox *b, sb_sess *ss)
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    sbx_need need[SBX_SIM_FIELDS];
    uint32_t now = b->v->now_ms;
    size_t n, i, k;
    ss->apt_ms = now;
    ss->apt_unknown[0] = '\0';
    n = sbx_sim_needs(ss->sim, need, SBX_SIM_FIELDS);
    if (ss->apt_unknown[0] != '\0') /* read, not loaded: then its place is known, and the next time it is known whether it is near */
        (void)fetch_get(b, ss->apt_unknown, sb_apt_file(b, ss->apt_unknown, ss->owner_cid), 0, TEXT_ENGLISH);
    for (i = 0; i < n; i++) {
        sb_place *p;
        if (sb_apt_need(ss, need[i].icao, 0, TEXT_ENGLISH, &p) == V2_SBX_APT_NOBODY && p != NULL && !p->told && p->why != SB_NOT_NOW &&
            p->why != SB_NOT_COMING && need[i].why != SBX_NEED_LOW) {
            sb_notice x;
            memset(&x, 0, sizeof x);
            x.what = SB_N_NO_LAYOUT;
            x.text = p->icao;
            p->told = 1;
            sb_tell(ss, V2_SBX_R_NOTICE, NULL, &x);
        }
    }
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->cur == ss->id && b->cl[i]->at_apt[0] != '\0')
            (void)sb_apt_need(ss, b->cl[i]->at_apt, 0, b->cl[i]->lang, NULL);
    n = sbx_sim_places(ss->sim, at);
    for (i = 0; i < n; i++) {
        sb_place *p = sb_apt_at(ss, at[i].icao);
        if (p != NULL && (at[i].primary || at[i].worked || at[i].aircraft + at[i].inbound + at[i].waiting > 0))
            p->used_ms = now;
    }
    for (i = 0, k = 0; i < SB_PLACES; i++) {
        sb_place *p = &ss->apt[i];
        if (!p->used || v2_time_diff(now, p->used_ms) < UNUSED_MS)
            continue;
        if (p->state == V2_SBX_APT_HERE) {
            (void)sbx_sim_drop_field(ss->sim, p->icao); /* or later: the past still has it */
            k = 1;
        } else {
            place_clear(p);
            ss->apt_dirty = 1;
        }
    }
    if (k)
        sync_places(ss);
}

/* ---- what its operators are told ------------------------------------------------------------------------ */

static int32_t e7(double deg) { return (int32_t)floor(deg * 1e7 + 0.5); }

static void record(const sb_sess *ss, const sb_place *p, const sbx_sim_place *at, uint32_t waiting, v2_sbx_airport *r)
{
    const sbx_apt *a = sb_apt_of(p);
    memset(r, 0, sizeof *r); /* compared as bytes */
    v2s_strcpy(r->icao, sizeof r->icao, p->icao);
    r->state = p->state;
    r->report_min = -1;
    r->source = p->from;
    if (p->have_centre) {
        r->lat_e7 = e7(p->centre.lat);
        r->lon_e7 = e7(p->centre.lon);
    }
    if (a == NULL || at == NULL)
        return;
    sb_cut(r->name, sizeof r->name, slice_cstr(a->name));
    r->field_ft = (int32_t)floor(a->field_ft + 0.5);
    r->var10 = (int32_t)floor(-10.0 * a->magvar + 0.5);
    r->primary = at->primary;
    r->worked = at->worked;
    v2s_strcpy(r->file, sizeof r->file, p->file);
    r->gen = p->gen;
    r->aircraft = at->aircraft;
    r->inbound = at->inbound;
    r->waiting = waiting;
    {
        sbx_wind_view v;
        r->nwind = (uint32_t)sb_wind_at(ss->sim, p->icao, v2s_unix_ms(ss->b->v) / 1000, &v, r->wind, &r->wind_from, &r->report_min, r->aloft);
    }
    r->runway_from = (uint8_t)sbx_sim_active(ss->sim, p->icao, r->runways, sizeof r->runways);
}

void sb_apt_records(sb_sess *ss)
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    uint32_t waiting[SBX_SIM_FIELDS];
    size_t n = sbx_sim_places(ss->sim, at), i, k;
    ss->apt_dirty = 0;
    memset(waiting, 0, sizeof waiting);
    for (i = 0; i < sbx_sim_count(ss->sim); i++) {
        const sbx_ac *ac = sbx_sim_at(ss->sim, i);
        for (k = 0; k < n && ac->waits == SBX_WAITS_YOU; k++)
            waiting[k] += strcmp(at[k].icao, ac->at) == 0;
    }
    for (i = 0; i < SB_PLACES; i++) {
        sb_place *p = &ss->apt[i];
        v2_sbx_airport r;
        if (!p->used)
            continue;
        for (k = 0; k < n && !sb_same(at[k].icao, p->icao); k++) {
        }
        record(ss, p, k < n ? &at[k] : NULL, k < n ? waiting[k] : 0, &r);
        if (p->chg == 0 || memcmp(&r, &p->rec, sizeof r) != 0) {
            p->rec = r;
            p->chg = ++ss->apt_seq;
        }
    }
}

/* ---- who waits ----------------------------------------------------------------------------------------------- */

static void waits_from_now(sbox *b, sb_client *c)
{
    c->job = 1;
    c->wait_ss = c->cur;
    c->wait_ms = c->wait_told = b->v->now_ms;
}

void sb_apt_wait(sbox *b, sb_client *c, const char *icao)
{
    waits_from_now(b, c);
    v2s_strcpy(c->wait_apt, sizeof c->wait_apt, icao);
}

/* Now and then a word to who waits. */
static void still_coming(sbox *b, sb_client *c, const char *icao)
{
    sb_text t;
    if (v2_time_diff(b->v->now_ms, c->wait_told) < TELL_MS)
        return;
    c->wait_told = b->v->now_ms;
    sbt_init(&t);
    sbt_put(&t, TL(c->lang, server_sweatbox_airport_on_its_way), icao);
    sb_answer(b, c, t.s);
}

/* The command of c that names an airport: is that there now? */
static void wait_step(sbox *b, sb_client *c)
{
    sb_sess *ss = sb_sess_find(b, c->cur);
    char icao[8];
    sb_place *p = NULL;
    sb_text t;
    int state, why;
    memcpy(icao, c->wait_apt, sizeof icao);
    if (ss == NULL || c->cur != c->wait_ss) {
        c->wait_apt[0] = '\0';
        sb_job_over(b, c->id, TL(c->lang, server_sweatbox_session_was_closed));
        return;
    }
    state = sb_apt_need(ss, icao, 0, c->lang, &p);
    if (state == V2_SBX_APT_HERE) {
        c->wait_apt[0] = '\0';
        c->job = 0; /* it is done from its beginning, once */
        if (c->q != NULL && c->q->redo != NULL)
            c->q->at = c->q->redo;
        return;
    }
    if (state == V2_SBX_APT_COMING && v2_time_diff(b->v->now_ms, c->wait_ms) < GIVE_UP_MS) {
        still_coming(b, c, icao);
        return;
    }
    why = state == V2_SBX_APT_COMING ? SB_NOT_NOW : p != NULL ? p->why : SB_NOT_NOBODY;
    sb_apt_why(b, icao, why, p != NULL ? p->err : "", c->lang, &t);
    c->wait_apt[0] = '\0';
    sb_job_over(b, c->id, t.s);
}

void sb_apt_hold(sbox *b, sb_client *c, sb_job *j)
{
    waits_from_now(b, c);
    c->held = j;
}

/* What is still to come for the job of c. */
static void held_step(sbox *b, sb_client *c)
{
    sb_job *j = c->held;
    const char *left = NULL;
    int late = v2_time_diff(b->v->now_ms, c->wait_ms) >= GIVE_UP_MS;
    size_t i;
    if (j->find_step == 1) {
        if (find_submit(b, j)) { /* it is the worker's now */
            c->held = NULL;
        } else if (late || source_state(b) != V2_SBX_SOURCE_READY) {
            sb_text t;
            c->held = NULL;
            sb_apt_why(b, j->name, source_why(b), "", c->lang, &t);
            sb_job_free(j);
            sb_job_over(b, c->id, t.s);
        }
        return;
    }
    for (i = 0; i < j->ngot; i++) {
        sb_got *g = &j->got[i];
        struct sb_fetch *x;
        if (!g->wanted)
            continue;
        x = fetch_get(b, g->icao, g->from == V2_SBX_FROM_LIBRARY ? &g->file : NULL, !g->asked, c->lang);
        g->asked = 1;
        if ((x == NULL || x->state == V2_SBX_APT_COMING) && !late) {
            left = g->icao[0] != '\0' ? g->icao : g->file.name;
            continue;
        }
        g->wanted = 0;
        if (x != NULL && x->state == V2_SBX_APT_HERE) {
            g->f = x->f;
            g->f->refs++;
            v2s_strcpy(g->entry, sizeof g->entry, x->f->entry);
        } else {
            g->why = x != NULL && x->state == V2_SBX_APT_NOBODY ? x->why : SB_NOT_NOW;
            v2s_strcpy(g->err, sizeof g->err, x != NULL ? x->err : "");
        }
    }
    if (left != NULL) {
        still_coming(b, c, left);
        return;
    }
    j->got_all = 1;
    c->held = NULL;
    sb_load_done(b, j);
}

/* ---- searching ------------------------------------------------------------------------------------------------- */

static int hit_of(const v2_sbx_hit *hit, size_t n, const char *icao)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (sb_same(hit[i].icao, icao))
            return (int)i;
    return -1;
}

static void hit_put(v2_sbx_hit *h, const aptdat_entry *e)
{
    memset(h, 0, sizeof *h);
    v2s_strcpy(h->icao, sizeof h->icao, sb_apt_code(e));
    sb_cut(h->name, sizeof h->name, slice_cstr(e->name));
    h->lat_e7 = e7((double)e->lat);
    h->lon_e7 = e7((double)e->lon);
}

static int has_text(const char *s, const char *text)
{
    size_t n = strlen(text);
    for (; *s != '\0'; s++)
        if (strlen(s) >= n && sb_same_n(s, text, n))
            return 1;
    return 0;
}

size_t sb_apt_find_files(const sbox *b, const char *text, v2_sbx_hit *hit, size_t cap)
{
    size_t i, n = 0, k;
    for (i = 0; i < SB_SLOTS && n < cap && text[0] != '\0'; i++) {
        const sb_file *f = &b->files[i];
        const struct sb_where *w;
        const char *icao = f->icao[0] != '\0' ? f->icao : f->name;
        char code[8];
        if (f->used != 1 || f->kind != V2_SBX_F_AIRPORT || !code_of(icao, code) || (!has_text(f->icao, text) && !has_text(f->name, text)) ||
            hit_of(hit, n, code) >= 0)
            continue;
        k = sb_same(f->icao, text) ? 0 : n; /* that is the one they mean */
        memmove(hit + k + 1, hit + k, (n - k) * sizeof *hit);
        memset(&hit[k], 0, sizeof hit[k]);
        v2s_strcpy(hit[k].icao, sizeof hit[k].icao, code);
        sb_cut(hit[k].name, sizeof hit[k].name, slice_cstr(f->name));
        if ((w = where_known(b, f->digest)) != NULL) {
            hit[k].lat_e7 = e7(w->at.lat);
            hit[k].lon_e7 = e7(w->at.lon);
        }
        hit[k].library = 1;
        n++;
    }
    return n;
}

/* The two lists as one: what the library has comes first, with the name and place that the data has for it. */
static void hits_join(const sbox *b, sb_job *j)
{
    v2_sbx_hit own[V2_SBX_FOUND_MAX];
    size_t n = j->find[0] != '@' ? sb_apt_find_files(b, j->find, own, V2_SBX_FOUND_MAX) : 0, i;
    int k;
    for (i = 0; i < j->nhit; i++) {
        if ((k = hit_of(own, n, j->hit[i].icao)) >= 0) {
            own[k] = j->hit[i];
            own[k].library = 1;
        } else if (n < V2_SBX_FOUND_MAX) {
            own[n] = j->hit[i];
            own[n++].library = sb_apt_file(b, j->hit[i].icao, 0) != NULL;
        }
    }
    memcpy(j->hit, own, n * sizeof *own);
    j->nhit = n;
}

/* A worker looks through the list for j->find: 1, and what is found is in j->hit then; 0: there is no list now. */
static int find_submit(sbox *b, sb_job *j)
{
    if (index_have(b) <= 0)
        return 0;
    j->what = J_FIND;
    j->index = b->index;
    b->index->refs++;
    sb_lib_submit(b, NULL, j);
    return 1;
}

int sb_apt_named(sbox *b, sb_client *c, sb_job *j, const char *text)
{
    v2s_strcpy(j->find, sizeof j->find, text);
    j->find_step = 1;
    waits_from_now(b, c);
    if (find_submit(b, j))
        return 0;
    if (source_state(b) == V2_SBX_SOURCE_READY) { /* the list is on its way */
        c->held = j;
        return 0;
    }
    j->find_step = 0;
    c->job = 0;
    return -1;
}

int sb_apt_find(sbox *b, sb_client *c, uint32_t id, const char *text)
{
    long long now = v2s_wall_ms(b->v);
    sb_job *j;
    c->find_tokens += (double)(now - c->find_t) * FINDS_PER_S / 1000.0;
    c->find_t = now;
    if (c->find_tokens > 2.0 * FINDS_PER_S)
        c->find_tokens = 2.0 * FINDS_PER_S;
    if (c->find_tokens < 1.0 || c->finding >= FINDS_MOST || (j = sb_lib_job(b, J_FIND, c)) == NULL)
        return -1;
    c->find_tokens -= 1.0;
    j->client = c->id;
    j->id = id;
    sb_cut(j->find, sizeof j->find, slice_cstr(text));
    if (find_submit(b, j)) {
        c->finding++;
        return 0;
    }
    hits_join(b, j);
    sb_find_reply(b, c, id, j);
    sb_job_free(j);
    return 0;
}

/* ---- where all of them are --------------------------------------------------------------------- */

int sb_apt_places(sbox *b, sb_client *c, uint32_t id)
{
    source_fresh(b);
    if (c->places_id != 0 || source_state(b) != V2_SBX_SOURCE_READY)
        return -1;
    c->places_id = id;
    return 0;
}

/* For those who asked: the list goes once it is made. */
static void places_step(sbox *b)
{
    size_t i;
    for (i = 0; i < b->ncl; i++) {
        sb_client *c = b->cl[i];
        struct sb_index *x;
        sb_job *j;
        uint32_t id = c->places_id;
        int have;
        if (id == 0 || (have = index_have(b)) == 0)
            continue;
        x = b->index;
        if (have < 0 || x->no_places) {
            c->places_id = 0;
            sb_places_not(b, c, id);
        } else if (x->places != NULL) {
            c->places_id = 0;
            x->places->refs++;
            sb_send_places(c, id, x->places);
        } else if (!x->placing && (j = sb_lib_job(b, J_PLACES, NULL)) != NULL) {
            j->index = x;
            x->refs++;
            x->placing = 1;
            sb_lib_submit(b, NULL, j);
        }
    }
}

/* ---- on a worker ------------------------------------------------------------------------------------------------- */

/* An airport of the list, and how much it matters: with a tower, then much to taxi on, then runways. */
typedef struct {
    const aptdat_entry *e;
    int matters;
} placed;

static int more_first(const void *a, const void *b)
{
    const placed *x = a, *y = b;
    return x->matters != y->matters ? (x->matters < y->matters ? 1 : -1) : strcmp(x->e->id, y->e->id);
}

static void work_places(sb_job *j)
{
    const aptdat_index *x = j->index->x;
    size_t i, n = 0, all = aptdat_index_count(x);
    placed *v = malloc((all + 1u) * sizeof *v);
    buf o;
    buf_init(&o, V2_SBX_PLACES_MAX);
    for (i = 0; v != NULL && i < all; i++) {
        const aptdat_entry *e = aptdat_index_at(x, i);
        char code[8];
        if (e->kind != 1 || e->runways == 0 || !code_of(sb_apt_code(e), code) || aptdat_index_find(x, code) != e)
            continue; /* `center` would not go there */
        v[n].e = e;
        v[n++].matters = 2000 * (e->towered != 0) + (e->taxi_edges < 1000 ? e->taxi_edges : 1000) + 10 * (e->runways < 50 ? e->runways : 50);
    }
    if (v != NULL && v2_sbx_places_begin(&o) == 0) {
        if (n > 0)
            qsort(v, n, sizeof *v, more_first);
        for (i = 0; i < n && !o.err; i++) {
            const aptdat_entry *e = v[i].e;
            v2_sbx_place p;
            memset(&p, 0, sizeof p);
            (void)code_of(sb_apt_code(e), p.code);
            p.size = e->towered ? (e->taxi_edges >= LARGE_EDGES ? V2_SBX_PLACE_LARGE : V2_SBX_PLACE_TOWER)
                     : e->taxi_edges > 0 ? V2_SBX_PLACE_TAXIWAYS : V2_SBX_PLACE_STRIP;
            p.lat_e7 = e7((double)e->lat);
            p.lon_e7 = e7((double)e->lon);
            if (o.len + 32u > V2_SBX_PLACES_MAX)
                break; /* those that matter least */
            (void)v2_sbx_places_put(&o, &p); /* one with a place that is none is left out */
        }
        if (!o.err && (j->text = malloc(o.len)) != NULL) {
            memcpy(j->text, o.p, o.len);
            j->n = o.len;
        }
    }
    buf_free(&o);
    free(v);
}

static void work_find(sb_job *j)
{
    const aptdat_entry *e[8 * V2_SBX_FOUND_MAX]; /* heliports take no place from others */
    size_t n = 0, i;
    if (j->find[0] == '@') { /* "@53.42,-6.27" */
        const char *comma = strchr(j->find, ',');
        double lat, lon;
        sbx_pt at;
        if (comma != NULL && slice_to_double(slice_make(j->find + 1, (size_t)(comma - j->find - 1)), &lat) == 0 &&
            slice_to_double(slice_cstr(comma + 1), &lon) == 0 && fabs(lat) <= 90.0 && fabs(lon) <= 180.0) {
            at.lat = lat;
            at.lon = lon;
            n = aptdat_index_around(j->index->x, at, AROUND_NM, e, sizeof e / sizeof e[0]);
        }
    } else {
        n = aptdat_index_search(j->index->x, j->find, e, sizeof e / sizeof e[0]);
    }
    for (i = 0; i < n && j->nhit < V2_SBX_FOUND_MAX; i++)
        if (!bare(e[i]))
            hit_put(&j->hit[j->nhit++], e[i]);
}

/* Rows of the server's airport data: whatever is in them, only an airport of that code at that place comes out. */
static void work_convert(sb_job *j, sb_got *g)
{
    aptdat_airport in;
    aptdat_options o;
    sbx_apt out;
    sbx_issues notes;
    sbx_pt at;
    buf file;
    int ok;
    if (aptdat_parse(slice_make(j->text, j->n), &in) != 0) {
        v2s_strcpy(g->err, sizeof g->err, TE(server_sweatbox_log_layout_no_airport));
        return;
    }
    aptdat_options_init(&o);
    o.source = "X-Plane Scenery Gateway";
    o.license = "GPL 2.0";
    sbx_issues_init(&notes);
    notes.lang = TEXT_ENGLISH; /* the same bytes for everybody: a saved session names them by their digest */
    ok = aptdat_convert(&in, &o, &out, &notes) == 0;
    sbx_issues_free(&notes);
    aptdat_free(&in);
    if (!ok) {
        v2s_strcpy(g->err, sizeof g->err, TE(server_sweatbox_log_layout_no_runway));
        return;
    }
    buf_init(&file, V2_SBX_FILE_MAX);
    if (!sb_same(out.icao, g->icao))
        v2s_strcpy(g->err, sizeof g->err, TE(server_sweatbox_log_layout_other_code));
    else if (g->have_at && (sbx_apt_centre(&out, &at) != 0 || !(sbx_dist_nm(at, g->at) <= OFF_NM)))
        v2s_strcpy(g->err, sizeof g->err, TE(server_sweatbox_log_layout_other_place));
    else if (sbx_airport_write(&out, &file) != 0 || file.err || file.len == 0)
        v2s_strcpy(g->err, sizeof g->err, TE(server_sweatbox_log_layout_size));
    else {
        sb_lib_digest(file.p, file.len, g->digest);
        g->made = sbx_field_make(slice_make(file.p, file.len), TEXT_ENGLISH, g->err, sizeof g->err);
    }
    buf_free(&file);
    sbx_apt_free(&out);
}

static void work_layout(sb_job *j, store *db)
{
    sb_got *g = &j->got[0];
    char err[SB_WHY_MAX] = "";
    if (g->from == V2_SBX_FROM_SERVER) {
        work_convert(j, g);
        if (g->made == NULL)
            g->why = SB_NOT_DAMAGED;
        return;
    }
    if (sb_lib_file_read(db, &g->file, &j->text, &j->n, j->lang, err, sizeof err) != 0) {
        g->why = SB_NOT_BECAUSE;
    } else {
        memcpy(g->digest, g->file.digest, sizeof g->digest);
        if ((g->made = sbx_field_make(slice_make(j->text, j->n), j->lang, err, sizeof err)) == NULL) {
            g->why = SB_NOT_BECAUSE;
            if (err[0] == '\0')
                v2s_strcpy(err, sizeof err, TL(j->lang, server_sweatbox_airport_unusable));
        }
    }
    sb_cut(g->err, sizeof g->err, slice_cstr(err));
}

void sb_apt_work(sb_job *j, store *db)
{
    if (j->what == J_LAYOUT)
        work_layout(j, db);
    else if (j->what == J_PLACES)
        work_places(j);
    else
        work_find(j);
}

/* ---- on the loop: what became of that ------------------------------------------------------------------------------ */

static void layout_done(sbox *b, sb_job *j)
{
    sb_got *g = &j->got[0];
    struct sb_fetch *x;
    for (x = b->fetches; x != NULL && x->n != j->id; x = x->next) {
    }
    if (x == NULL)
        return;
    x->busy = 0;
    if (g->made != NULL && sb_apt_got_from(b, g, g->digest)) {
        fetch_here(b, x, g->f);
        g->f = NULL;
        return;
    }
    if (g->why == SB_NOT_DAMAGED)
        log_warn(TE(server_sweatbox_log_layout_not), x->icao, g->err);
    else if (g->why == SB_NOT_FULL)
        log_warn(TE(server_sweatbox_log_layouts_full), x->icao, (unsigned)(b->field_max / (1024u * 1024u)));
    v2s_strcpy(x->err, sizeof x->err, g->err);
    fetch_not(b, x, g->why != 0 ? g->why : SB_NOT_NOW);
}

void sb_apt_work_done(sbox *b, sb_job *j)
{
    sb_client *c;
    if (j->what == J_LAYOUT) {
        layout_done(b, j);
        sb_job_free(j);
        return;
    }
    if (j->what == J_PLACES) {
        struct sb_index *x = j->index;
        x->placing = 0;
        x->places = j->text != NULL ? sb_blob_take(j->text, j->n) : NULL;
        x->no_places = x->places == NULL;
        j->text = NULL;
        j->index = NULL;
        sb_index_drop(x);
        sb_job_free(j);
        return;
    }
    sb_index_drop(j->index);
    j->index = NULL;
    if (!b->stopping)
        hits_join(b, j);
    if (j->find_step == 1) {
        j->find_step = 2;
        sb_load_done(b, j); /* takes it over */
        return;
    }
    if ((c = sb_client_find(b, j->client)) != NULL) {
        if (c->finding > 0)
            c->finding--;
        if (!b->stopping)
            sb_find_reply(b, c, j->id, j);
    }
    sb_job_free(j);
}

/* ---- time --------------------------------------------------------------------------------------------------------------- */

/* The data can be replaced while sessions have the list of what was there before: then the new list, as soon as it is read. */
static void list_look(sbox *b)
{
    const aptdat_index *x = NULL;
    struct sb_index *n;
    if (b->v->cfg.apts_index(b->v->cfg.apts_ctx, &x) != 1 || x == NULL)
        return;
    if (x == b->index->x || (n = calloc(1, sizeof *n)) == NULL) {
        b->v->cfg.apts_index_done(b->v->cfg.apts_ctx, x);
        return;
    }
    n->v = b->v;
    n->refs = 1;
    n->x = x;
    sb_index_drop(b->index);
    b->index = n;
    fetches_again(b, V2_SBX_FROM_SERVER);
}

static void source_look(sbox *b)
{
    static const uint8_t of[] = {V2_SBX_SOURCE_OFF, V2_SBX_SOURCE_COMING, V2_SBX_SOURCE_READY, V2_SBX_SOURCE_FAILED};
    const v2srv_config *c = &b->v->cfg;
    v2_sbx_source now;
    int percent = 0, state;
    b->source_ms = b->v->now_ms;
    memset(&now, 0, sizeof now);
    if (c->apts_state != NULL && c->apts_index != NULL && c->apts_index_done != NULL && c->apts_text != NULL) {
        state = c->apts_state(c->apts_ctx, &percent);
        now.state = state >= 0 && (size_t)state < sizeof of ? of[state] : V2_SBX_SOURCE_FAILED;
        now.percent = now.state != V2_SBX_SOURCE_COMING || percent < 0 ? 0 : percent > 100 ? 100 : (uint8_t)percent;
        now.places = now.state == V2_SBX_SOURCE_READY;
    }
    if (now.state == V2_SBX_SOURCE_READY && b->index != NULL)
        list_look(b);
    if (b->source_n != 0 && now.state == b->source.state && now.percent == b->source.percent)
        return;
    if (now.state != b->source.state) {
        index_over(b); /* there may be a newer one */
        fetches_again(b, V2_SBX_FROM_SERVER);
    }
    b->source = now;
    b->source_n++;
}

void sb_apt_library_changed(sbox *b)
{
    fetches_again(b, 0);
}

/* Does anybody work in it now? Its time stands still while nobody is on the server. */
static int in_use(const sbox *b, const sb_sess *ss)
{
    return !b->v->empty && v2_time_diff(b->v->now_ms, ss->used_ms) < SB_IDLE_PAUSE_MS;
}

/* Somebody is there who would see a change of the source, or wait for it. */
static int anybody(const sbox *b)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->airports || b->cl[i]->cur != 0 || b->cl[i]->job)
            return 1;
    return 0;
}

static int has_view(const sbox *b, const sb_sess *ss)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->airports && b->cl[i]->cur == ss->id)
            return 1;
    return 0;
}

void sb_apt_step(sbox *b)
{
    uint32_t now = b->v->now_ms;
    sb_sess *ss;
    size_t i;
    if (b->source_n == 0 || (v2_time_diff(now, b->source_ms) >= ASK_MS && anybody(b)))
        source_look(b);
    fetches_step(b);
    places_step(b);
    for (i = b->ncl; i > 0; i--) {
        sb_client *c = b->cl[i - 1u];
        if (c->held != NULL)
            held_step(b, c);
        else if (c->job && c->wait_apt[0] != '\0')
            wait_step(b, c);
    }
    for (ss = b->ss; ss != NULL; ss = ss->next) {
        if (!in_use(b, ss))
            continue;
        if (v2_time_diff(now, ss->apt_ms) >= LOOK_MS)
            look(b, ss);
        for (i = 0; i < SB_PLACES; i++)
            if (ss->apt[i].used && ss->apt[i].state == V2_SBX_APT_COMING && v2_time_diff(now, ss->apt[i].used_ms) < 2 * GIVE_UP_MS) {
                uint32_t used = ss->apt[i].used_ms; /* that it is asked for here is no need of it */
                sb_place *p;
                (void)sb_apt_need(ss, ss->apt[i].icao, 0, TEXT_ENGLISH, &p);
                if (p != NULL)
                    p->used_ms = p->state == V2_SBX_APT_HERE ? now : used;
            }
        if ((ss->apt_dirty || v2_time_diff(now, ss->rec_ms) >= 1000) && has_view(b, ss)) {
            ss->rec_ms = now;
            sb_apt_records(ss);
        }
    }
    if (b->index != NULL && b->ss == NULL && v2_time_diff(now, b->index_ms) >= INDEX_KEEP_MS)
        index_over(b);
}

static int32_t sooner(int32_t a, int32_t b) { return a < 0 || b < a ? (b < 0 ? 0 : b) : a; }

int32_t sb_apt_due_in(const sbox *b, uint32_t now)
{
    const struct sb_fetch *x;
    const sb_sess *ss;
    int32_t ms = -1;
    size_t i;
    if (b->source_n == 0 || anybody(b))
        ms = sooner(ms, b->source_n == 0 ? 0 : ASK_MS - v2_time_diff(now, b->source_ms));
    for (x = b->fetches; x != NULL; x = x->next)
        if (x->state == V2_SBX_APT_COMING && !x->busy)
            ms = sooner(ms, v2_time_diff(x->next_ms, now));
        else if (x->state == V2_SBX_APT_HERE) /* its memory goes */
            ms = sooner(ms, KEEP_MS - v2_time_diff(now, x->used_ms));
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->held != NULL || b->cl[i]->places_id != 0 || (b->cl[i]->job && b->cl[i]->wait_apt[0] != '\0'))
            return 0; /* it asks each tick */
    for (ss = b->ss; ss != NULL; ss = ss->next)
        if (in_use(b, ss))
            ms = sooner(ms, ss->apt_dirty && has_view(b, ss) ? 0 : LOOK_MS - v2_time_diff(now, ss->apt_ms));
    if (b->index != NULL && b->ss == NULL)
        ms = sooner(ms, INDEX_KEEP_MS - v2_time_diff(now, b->index_ms));
    return ms;
}

void sb_apt_empty(sbox *b)
{
    struct sb_fetch **at = &b->fetches;
    index_over(b);
    while (b->v->empty && *at != NULL) /* nobody waits for them, and to put them away later would wake the server */
        if ((*at)->busy)
            at = &(*at)->next;
        else
            fetch_free(at);
}

void sb_apt_stop(sbox *b)
{
    index_over(b);
    while (b->fetches != NULL)
        fetch_free(&b->fetches);
}
