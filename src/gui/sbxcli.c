/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client --sweatbox-cli: the sweatbox in a terminal, for people and
 * for scripts (docs/client.md). One session on the client core like a sweatbox
 * window's (sbxwin.c), and the same language (sweatbox/cmd.h) through the same
 * completion (sbxctl.h).
 *
 * Commands wait in a list, from the keyboard, a pipe, -c or files, and are
 * given one after the other: the next one when the one before was answered. In
 * a script the first refusal ends it. What a terminal shows is made in
 * sbxterm.c, the line being typed is lineedit.c, the terminal itself
 * platform.h's plat_term_*; work on files alone is sbxfiles.c.
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "client/sweatbox.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "gui/app.h"
#include "gui/filelist.h"
#include "gui/lineedit.h"
#include "gui/model.h"
#include "gui/navimport.h"
#include "gui/navkeep.h"
#include "gui/platform.h"
#include "gui/sbxctl.h"
#include "gui/sbxfiles.h"
#include "gui/sbxterm.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "net/loop.h"
#include "sweatbox/native.h"
#include "sweatbox/navdata.h"
#include "text/gui.h"

enum { RC_OK = 0, RC_REFUSED = 1, RC_USAGE = 2, RC_NOT_IN = 3, RC_NO_NET = 4, RC_STOPPED = 130 };

#define CONNECT_MS 20000  /* to come online the first time */
#define LOST_MS 60000     /* a script waits so long for the connection to come back */
#define KEY_MS 2000       /* after the last command: for the device key's registration, as in signin.c */
#define NEWS_MS 2500      /* what the server just did is known here so soon: it says so once a second */
#define SCRIPT_MAX (1024u * 1024u)
#define NEST_MAX 8        /* files that run files */

typedef struct src {
    struct src *next;
    char *text;
    char *name;              /* the file, "-c", "stdin"; "": typed */
    char *p;                 /* the next line in text, NULL: none */
    const char *at;          /* in the line being done, NULL: none */
    char *cur;               /* that line */
    unsigned line;
    int level;
} src;

typedef struct {
    uint64_t id, hash;
    char callsign[11];
    int seen;
} known;

typedef struct {
    /* how it was started */
    char dir[1024];
    int have_dir, json, keep, verbose, typed, colour, colour_err;
    unsigned term;
    gset set;
    char link[512], network[65], title[64], label[V2_LABEL_MAX + 1], name[65], password[128];
    uint32_t cid;
    uint8_t dev[64];
    int have_dev, registered, tries;
    int key_due;             /* signed in with the password: the server has not answered about the key yet */
    /* the session */
    gm_model *m;
    gs *s;
    sbxc *x;
    const sbxc_view *v;
    long long t0, lost_at;   /* trying to connect since; not online since, 0 */
    int was_online, said;    /* what was said about the connection: -1, or SBXC_* */
    int code;                /* V2_EC_*: why the login was refused */
    uint64_t seen;           /* the last line shown */
    sbx_apt apt;             /* of the session, for completion */
    int have_apt;
    uint32_t apt_gen, gen;
    /* what is to be done */
    src *todo;
    buf in;                  /* a pipe's lines that are not whole yet */
    unsigned in_line;
    int in_end, over, rc;
    /* what is being done */
    int doing;               /* ST_*, D_COMMAND, or -1 */
    uint32_t cmd;            /* it waits for this answer, 0 none */
    int add;                 /* it adds one aircraft, which is chosen then */
    int said_some;           /* its answer had words */
    unsigned told_word;      /* ST_PUT, ST_USE, ST_GET: a bit each */
    int help;
    char line[V2_SBX_LINE_MAX + 1];
    st_do d;
    nvi *imp;                /* put, use: navigation data that is read (importing) */
    int importing;           /* IMP_* */
    long long until;         /* wait */
    long long news;          /* until then something just done may still have to become known */
    uint64_t sel;            /* the aircraft chosen */
    char sel_cs[16];
    int sel_seen;
    long long sel_gone;      /* not there since, 0 */
    /* what is shown */
    le e;
    int up;                  /* the line being typed is on the screen */
    int dirty, width;
    char prompt[128];
    int live;                /* the live list is on the screen */
    sct_list list;
    char filter[512];
    uint32_t live_gen;
    long long live_at;
    int live_w, live_h;
    int changes;             /* watch, without a screen: each change is a line */
    known *known;
    size_t nknown, capknown;
    buf last_session, last_sessions, last_files; /* --json: as they were said */
} cli;

#define D_COMMAND 100

enum { IMP_NONE = 0, IMP_READ /* the files */, IMP_CUT /* what is around the airport */ };

/* ---- saying ----------------------------------------------------------------------------- */

static void take_down(cli *c)
{
    buf b;
    if (!c->up)
        return;
    buf_init(&b, 64);
    if (c->term & PLAT_TERM_PLAIN)
        buf_putc(&b, '\n');
    else
        le_hide(&b);
    (void)plat_term_write(PLAT_TERM_IN, (const char *)b.p, b.len);
    buf_free(&b);
    c->up = 0;
}

static void end_now(cli *c, int rc)
{
    if (!c->over)
        c->rc = rc;
    c->over = 1;
}

/* A line, b without its end; b is freed. */
static void put(cli *c, int to, buf *b)
{
    if (c->live && to != PLAT_TERM_IN && (to == PLAT_TERM_OUT ? c->term & PLAT_TERM_OUT : c->term & PLAT_TERM_ERR)) {
        buf_free(b); /* the conversation is shown again when the list goes: see leave_live */
        return;
    }
    take_down(c);
    if (c->typed && !c->json && (to == PLAT_TERM_IN || (c->term & (unsigned)to))) { /* read here: words stay whole */
        buf t;
        int w, h;
        plat_term_size(&w, &h);
        buf_init(&t, b->limit * 2u);
        st_wrap(&t, (const char *)b->p, b->len, w);
        buf_free(b);
        *b = t;
    }
    buf_putc(b, '\n');
    if (!b->err && plat_term_write(to, (const char *)b->p, b->len) != 0 && to == PLAT_TERM_OUT)
        end_now(c, RC_REFUSED); /* nobody reads it */
    buf_free(b);
    c->dirty = 1;
}

static void put_text(cli *c, int to, const char *z)
{
    buf b;
    buf_init(&b, 1u << 16);
    st_clean(&b, z, strlen(z));
    put(c, to, &b);
}

/* About the terminal itself: to people, not into a script's output. */
static void tell(cli *c, const char *z)
{
    if (c->typed && !c->json)
        put_text(c, PLAT_TERM_IN, z);
}

static void say_file(void *ud, int wrong, const char *line)
{
    buf b;
    buf_init(&b, 1u << 23);
    buf_puts(&b, line);
    put(ud, wrong ? PLAT_TERM_ERR : PLAT_TERM_OUT, &b);
}

static const char *join(char *out, size_t cap, const char *a, const char *b, const char *d)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    gm_str_puts(&s, d);
    return out;
}

/* ---- the commands to come ------------------------------------------------------------------ */

static void src_free(src *s)
{
    if (s == NULL)
        return;
    free(s->text);
    free(s->name);
    free(s->cur);
    free(s);
}

static char *copy_of(const char *p, size_t n)
{
    char *z = malloc(n + 1u);
    if (z != NULL) {
        memcpy(z, p, n);
        z[n] = '\0';
    }
    return z;
}

/* Commands behind those that wait, or before them (a file that is run). */
static int push(cli *c, const char *text, size_t n, const char *name, unsigned line, int first, int level)
{
    src *s = calloc(1, sizeof *s), **at = &c->todo;
    if (s == NULL)
        return -1;
    if (n >= 3u && memcmp(text, "\xEF\xBB\xBF", 3) == 0) { /* a byte order mark */
        text += 3;
        n -= 3u;
    }
    s->text = copy_of(text, n);
    s->name = copy_of(name, strlen(name));
    if (s->text == NULL || s->name == NULL) {
        src_free(s);
        return -1;
    }
    s->p = s->text;
    s->line = line;
    s->level = level;
    while (!first && *at != NULL)
        at = &(*at)->next;
    s->next = *at;
    *at = s;
    return 0;
}

static void drop(cli *c, int all)
{
    do {
        src *s = c->todo;
        if (s == NULL)
            return;
        c->todo = s->next;
        src_free(s);
    } while (all);
}

/* The next line of what is first into ->at. 0: there is none. */
static int next_line(cli *c)
{
    while (c->todo != NULL) {
        src *s = c->todo;
        char *p = s->p, *e;
        size_t n;
        if (s->at != NULL)
            return 1;
        if (p == NULL || *p == '\0') {
            drop(c, 0);
            continue;
        }
        e = strchr(p, '\n');
        s->p = e != NULL ? e + 1 : NULL;
        n = e != NULL ? (size_t)(e - p) : strlen(p);
        s->line++;
        while (n > 0 && (p[n - 1u] == '\r' || p[n - 1u] == ' ' || p[n - 1u] == '\t'))
            n--;
        while (n > 0 && (*p == ' ' || *p == '\t')) {
            p++;
            n--;
        }
        if (n == 0 || *p == '#')
            continue;
        free(s->cur);
        s->cur = copy_of(p, n);
        s->at = s->cur;
    }
    return 0;
}

/* It was refused, or cannot be done. text NULL: that was said already. */
static void failed(cli *c, const char *text)
{
    src *s = c->todo;
    char z[700];
    c->doing = -1;
    c->cmd = 0;
    c->help = 0;
    if (!c->typed) /* whoever types has seen it */
        c->rc = RC_REFUSED;
    if (text != NULL) {
        buf b;
        buf_init(&b, 1u << 14);
        if (c->json)
            st_json_error(&b, text, s != NULL ? s->name : "", s != NULL ? s->line : 0);
        else {
            gm_str o;
            gm_str_init(&o, z, sizeof z);
            if (s != NULL && s->name[0] != '\0') { /* lesson.txt:12: */
                gm_str_puts(&o, s->name);
                gm_str_putc(&o, ':');
                gm_str_u64(&o, s->line);
                gm_str_puts(&o, ": ");
            }
            buf_puts(&b, c->colour_err ? "\x1b[1;31m" : "");
            st_clean(&b, z, strlen(z));
            st_error(&b, text);
            if (s != NULL && s->name[0] != '\0' && c->line[0] != '\0') {
                buf_puts(&b, "  (");
                st_clean(&b, c->line, strlen(c->line));
                buf_putc(&b, ')');
            }
            buf_puts(&b, c->colour_err ? "\x1b[0m" : "");
        }
        put(c, c->json ? PLAT_TERM_OUT : PLAT_TERM_ERR, &b);
    }
    if (s == NULL)
        return;
    s->at = NULL; /* the rest of the line is not done */
    if (c->keep)
        return;
    if (!c->typed)
        end_now(c, RC_REFUSED);
    else
        while (c->todo != NULL && c->todo->name[0] != '\0') /* a file that was run; what was typed stays */
            drop(c, 0);
}

/* ---- the session joined, the aircraft chosen --------------------------------------------------- */

static uint64_t hash_of(const buf *b)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0; i < b->len; i++)
        h = (h ^ (unsigned char)b->p[i]) * 1099511628211ull;
    return h;
}

static void pick(cli *c, uint64_t id, const char *callsign)
{
    c->sel = id;
    c->sel_seen = id != 0 && sbxc_aircraft(c->x, id) != NULL;
    c->sel_gone = 0;
    app_copy(c->sel_cs, sizeof c->sel_cs, id != 0 ? callsign : "");
}

/* What `watch` says without a screen: one line for each aircraft that changed. */
static void changes(cli *c)
{
    size_t i, k;
    for (k = 0; k < c->nknown; k++)
        c->known[k].seen = 0;
    for (i = 0; i < c->v->nac; i++) {
        const v2_sbx_aircraft *a = &c->v->ac[i];
        known *n = NULL;
        uint64_t h;
        buf b;
        if (!sct_match(a, c->filter))
            continue;
        buf_init(&b, 1u << 14);
        if (c->json)
            st_json_aircraft(&b, a);
        else
            st_change(&b, a);
        h = hash_of(&b);
        for (k = 0; k < c->nknown && n == NULL; k++)
            if (c->known[k].id == a->session)
                n = &c->known[k];
        if (n == NULL) {
            if (c->nknown == c->capknown) {
                size_t cap = c->capknown > 0 ? c->capknown * 2u : 64u;
                known *p = realloc(c->known, cap * sizeof *p);
                if (p == NULL) {
                    buf_free(&b);
                    return;
                }
                c->known = p;
                c->capknown = cap;
            }
            n = &c->known[c->nknown++];
            n->id = a->session;
            n->hash = ~h;
        }
        n->seen = 1;
        app_copy(n->callsign, sizeof n->callsign, a->callsign);
        if (n->hash == h)
            buf_free(&b);
        else {
            n->hash = h;
            put(c, PLAT_TERM_OUT, &b);
        }
    }
    for (k = 0; k < c->nknown;) {
        if (c->known[k].seen) {
            k++;
            continue;
        }
        if (sbxc_aircraft(c->x, c->known[k].id) == NULL) { /* else it only has the words no more */
            buf b;
            buf_init(&b, 256);
            if (c->json)
                st_json_gone(&b, c->known[k].id, c->known[k].callsign);
            else {
                st_clean(&b, c->known[k].callsign, strlen(c->known[k].callsign));
                buf_puts(&b, ": ");
                buf_puts(&b, T(gui_terminal_gone));
            }
            put(c, PLAT_TERM_OUT, &b);
        }
        c->known[k] = c->known[--c->nknown];
    }
}

/* The one where they work, for completion and for places by name. */
static void read_airport(cli *c)
{
    const sbxc_airport *a = sbxc_airport_of(c->x, c->v->at);
    const uint32_t g = a != NULL ? a->gen : 0;
    if (c->apt_gen == g)
        return;
    c->apt_gen = g;
    if (c->have_apt)
        sbx_apt_free(&c->apt);
    c->have_apt = a != NULL && a->file != NULL && sbx_airport_read(slice_make(a->file, a->len), &c->apt, NULL, NULL) == 0;
}

/* --json: said when it is not what it was. */
static void if_new(cli *c, buf *now, buf *was)
{
    if (!now->err && (now->len != was->len || memcmp(now->p, was->p, now->len) != 0)) {
        buf_reset(was);
        buf_put(was, now->p, now->len);
        put(c, PLAT_TERM_OUT, now);
    } else
        buf_free(now);
}

static void look(cli *c)
{
    const v2_sbx_aircraft *a;
    buf b;
    if (c->sel_gone != 0 && loop_now_ms() - c->sel_gone > NEWS_MS && c->v->state == SBXC_READY)
        pick(c, 0, ""); /* it does not come back */
    if (c->gen == c->v->gen)
        return;
    c->gen = c->v->gen;
    a = c->sel != 0 ? sbxc_aircraft(c->x, c->sel) : NULL;
    if (a == NULL && c->sel_seen && (a = sbxc_by_callsign(c->x, c->sel_cs)) != NULL)
        pick(c, a->session, a->callsign); /* the server began anew, or it went back in time */
    if (a != NULL) {
        c->sel_seen = 1;
        c->sel_gone = 0;
        app_copy(c->sel_cs, sizeof c->sel_cs, a->callsign);
    } else if (c->sel_seen && c->sel_gone == 0)
        c->sel_gone = loop_now_ms();
    if (c->typed)
        read_airport(c);
    if (c->json && c->v->state == SBXC_READY) {
        buf_init(&b, 1u << 20);
        st_json_sessions(&b, c->v);
        if_new(c, &b, &c->last_sessions);
        buf_init(&b, 1u << 20);
        st_json_files(&b, c->v);
        if_new(c, &b, &c->last_files);
        buf_init(&b, 1u << 14);
        st_json_session(&b, sbxc_current(c->x), 1);
        if_new(c, &b, &c->last_session);
    }
    if (c->changes)
        changes(c);
}

static int word_is(const char *line, const char *word)
{
    const sbx_cmd *k = sbx_cmd_read(line, 0, NULL);
    return k != NULL && strcmp(k->name, word) == 0;
}

/* ---- the server's answers ------------------------------------------------------------------------- */

static void own_words(cli *c)
{
    int i;
    char z[600];
    gm_str s;
    if (c->json)
        return;
    put_text(c, PLAT_TERM_OUT, T(gui_terminal_words_title));
    for (i = 0; i < ST_WORDS; i++) {
        const st_word *w = st_word_at(i);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "  ");
        gm_str_puts(&s, w->name);
        gm_str_puts(&s, w->params[0] != '\0' ? " " : "");
        gm_str_puts(&s, w->params);
        gm_str_puts(&s, "  ");
        gm_str_puts(&s, text_get(text_lang_now, w->help));
        put_text(c, PLAT_TERM_OUT, z);
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "  EIN123,  ");
    gm_str_puts(&s, T(gui_terminal_words_aircraft));
    put_text(c, PLAT_TERM_OUT, z);
}

/* The answer to put, use or get is there. */
static void done(cli *c)
{
    char err[800], z[800];
    if (c->doing == ST_USE) {
        c->doing = D_COMMAND;
        (void)join(c->line, sizeof c->line, c->d.kind == V2_SBX_F_AIRPORT ? "airport "
                                                  : c->d.kind == V2_SBX_F_NAVDATA ? "navdata " : "scenario ", c->d.b, "");
        c->cmd = sbxc_command(c->x, gs_client(c->s), 0, c->line, loop_now_ms());
        if (c->cmd == 0)
            failed(c, T(gui_terminal_connection_lost));
        return;
    }
    if (c->doing == ST_GET) {
        char *data = NULL;
        size_t n = 0;
        buf b;
        sbx_issues lost;
        int rc = 0;
        if (!sbxc_take(c->x, c->cmd, &data, &n)) {
            failed(c, T(gui_terminal_file_did_not_come));
            return;
        }
        buf_init(&b, V2_SBX_NAVDATA_MAX);
        sbx_issues_init(&lost);
        read_airport(c);
        if (c->d.kind != V2_SBX_F_SAVED && c->d.kind != V2_SBX_F_NAVDATA && fl_ext(c->d.b, ".apt .air") > 0)
            rc = sbf_as(slice_make(data, n), c->d.b, c->have_apt ? &c->apt : NULL, &b, &lost, err, sizeof err);
        else
            buf_put(&b, data, n);
        if (rc == 0)
            rc = sbf_write(c->d.b, &b, err, sizeof err);
        free(data);
        buf_free(&b);
        if (rc == 0) {
            size_t i;
            for (i = 0; i < lost.n && !c->json; i++)
                put_text(c, PLAT_TERM_OUT, lost.v[i].text);
            (void)text_snprintf(z, sizeof z, T(gui_terminal_file_written_to), c->d.b);
            if (c->json) {
                buf j;
                buf_init(&j, 4096);
                st_json_note(&j, "written", c->d.b);
                put(c, PLAT_TERM_OUT, &j);
            } else
                put_text(c, PLAT_TERM_OUT, z);
        }
        sbx_issues_free(&lost);
        if (rc != 0) {
            failed(c, err);
            return;
        }
    }
    if (c->help)
        own_words(c);
    c->help = 0;
    c->doing = -1;
    c->cmd = 0;
}

static void hear(cli *c)
{
    const sbxc_line *l[32];
    size_t n, i;
    while ((n = sbxc_lines(c->x, c->seen, l, 32)) > 0)
        for (i = 0; i < n; i++) {
            const sbxc_line q = *l[i]; /* what follows may add to them */
            int ours = q.cmd != 0 && q.cmd == c->cmd;
            buf b;
            c->seen = q.seq;
            if (q.kind == 0 && !c->json)
                continue; /* people see what they typed */
            buf_init(&b, 1u << 14);
            if (c->json)
                st_json_line(&b, &q, c->todo != NULL && ours ? c->todo->name : "", c->todo != NULL ? c->todo->line : 0);
            else if (q.kind == V2_SBX_R_ERROR && ours) {
                char z[V2_SBX_LINE_MAX + 40];
                buf_free(&b);
                if (c->v->state == SBXC_UNKNOWN && !c->typed) { /* it was not refused: nobody answered */
                    failed(c, q.text);
                    end_now(c, RC_NO_NET);
                    c->rc = RC_NO_NET;
                    return;
                }
                failed(c, q.callsign[0] != '\0' && strncmp(q.text, q.callsign, strlen(q.callsign)) != 0
                              ? join(z, sizeof z, q.callsign, ": ", q.text) : q.text);
                continue;
            } else
                st_line(&b, &q, q.kind == V2_SBX_R_ERROR ? c->colour_err : c->colour);
            if (b.len > 0)
                put(c, q.kind == V2_SBX_R_ERROR && !c->json ? PLAT_TERM_ERR : PLAT_TERM_OUT, &b);
            else
                buf_free(&b);
            if (!ours)
                continue;
            c->said_some |= q.text[0] != '\0';
            if (q.kind == V2_SBX_R_ERROR)
                failed(c, NULL);
            else if (q.kind == V2_SBX_R_OK) {
                c->news = loop_now_ms() + NEWS_MS;
                if (q.aircraft != 0 && (c->add || q.aircraft == c->sel))
                    pick(c, q.aircraft, q.callsign); /* the new one, or its new callsign */
                if (c->doing == D_COMMAND && word_is(c->line, "del") && sct_for_aircraft(c->line))
                    pick(c, 0, "");
                if (!c->said_some && c->doing == D_COMMAND)
                    tell(c, T(gui_terminal_done));
                done(c);
            }
        }
}

/* ---- doing ------------------------------------------------------------------------------------------- */

static void go_live(cli *c)
{
    static const char on[] = "\x1b[?1049h\x1b[?25l";
    take_down(c);
    (void)plat_term_write(PLAT_TERM_IN, on, sizeof on - 1u);
    c->live = 1;
    c->live_w = c->live_h = 0;
    app_copy(c->list.filter, sizeof c->list.filter, c->filter);
}

static void leave_live(cli *c)
{
    static const char off[] = "\x1b[?25h\x1b[?1049l";
    if (!c->live)
        return;
    c->live = 0;
    (void)plat_term_write(PLAT_TERM_IN, off, sizeof off - 1u);
    c->dirty = 1;
}

static void draw_live(cli *c)
{
    int w, h;
    long long now = loop_now_ms();
    buf b;
    plat_term_size(&w, &h);
    if (w == c->live_w && h == c->live_h && c->live_gen == c->v->gen && now - c->live_at < 1000)
        return;
    if (now - c->live_at < 200 && w == c->live_w && h == c->live_h)
        return; /* more is coming in now */
    buf_init(&b, 1u << 20);
    buf_puts(&b, w != c->live_w || h != c->live_h ? "\x1b[2J\x1b[H" : "\x1b[H");
    c->live_w = w;
    c->live_h = h;
    c->live_gen = c->v->gen;
    c->live_at = now;
    (void)sct_list_update(&c->list, c->v->ac, c->v->nac, 0);
    st_table(&b, &c->list, sbxc_current(c->x), c->v->at, w, h > 4 ? h : 4, !(c->term & PLAT_TERM_PLAIN));
    if (!b.err)
        (void)plat_term_write(PLAT_TERM_IN, (const char *)b.p, b.len);
    buf_free(&b);
}

static int matching(const cli *c)
{
    size_t i;
    for (i = 0; i < c->v->nac; i++)
        if (sct_match(&c->v->ac[i], c->d.a))
            return 1;
    return 0;
}

/* What goes to the server for a file's bytes: its kind, or 0 with a reason. */
static int kind_of(slice text, const char *path, char *err, size_t cap)
{
    sbx_format f = sbx_format_of(text);
    if (sbx_nav_is_file(text))
        return V2_SBX_F_NAVDATA;
    if (f != SBX_FMT_UNKNOWN && text.n > SBX_FILE_MAX)
        (void)text_snprintf(err, cap, T(gui_sweatbox_file_too_large), path);
    else if (f == SBX_FMT_AIRPORT || f == SBX_FMT_APT)
        return V2_SBX_F_AIRPORT;
    else if (f != SBX_FMT_UNKNOWN)
        return V2_SBX_F_SCENARIO;
    else
        app_copy(err, cap, T(gui_terminal_file_put_neither));
    return 0;
}

static void no_entry(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    (void)ud;
    (void)name;
    (void)is_dir;
    (void)size;
    (void)mtime;
}

/* Is it something that navigation data can only be made of: a folder, a zip, or a file too large to be sent as it is? */
static int foreign(const char *path)
{
    uint64_t size = 0;
    return fl_ext(path, ".zip") > 0 || (plat_exists(path, &size) && size > V2_SBX_NAVDATA_MAX) || plat_list(path, no_entry, NULL) == 0;
}

/* put and use with the data of another program: step() goes on with it. */
static void begin_import(cli *c)
{
    const v2_sbx_session *s = sbxc_current(c->x);
    if (c->v->server.max_navdata == 0)
        failed(c, T(gui_terminal_file_no_navdata_there));
    else if ((s == NULL || s->icao[0] == '\0') && loop_now_ms() >= c->news)
        failed(c, T(gui_terminal_file_navdata_no_airport));
    else if (c->imp == NULL && (c->imp = nvi_new()) == NULL)
        failed(c, T(gui_terminal_no_memory));
    else {
        nvi_open(c->imp, c->d.a);
        c->importing = IMP_READ;
        tell(c, T(gui_terminal_file_navdata_reading));
    }
}

/* A line beside the answer: people see it, --json has it as an event. */
static void note(cli *c, const char *z)
{
    if (c->json) {
        buf b;
        buf_init(&b, 4096);
        st_json_note(&b, "note", z);
        put(c, PLAT_TERM_OUT, &b);
    } else
        put_text(c, PLAT_TERM_OUT, z);
}

/* The files are read, or the airport's part is cut out. 1: something is different now. */
static int go_on_importing(cli *c)
{
    const v2_sbx_session *s = sbxc_current(c->x);
    const nvi_result *r;
    char z[400];
    size_t i;
    (void)nvi_poll(c->imp);
    if (c->importing == IMP_READ) {
        if (nvi_state(c->imp) == NVI_READING)
            return 0;
        if (nvi_state(c->imp) != NVI_READY) {
            app_copy(z, sizeof z, nvi_why(c->imp));
            c->importing = IMP_NONE;
            failed(c, z);
            return 1;
        }
        if (loop_now_ms() < c->news) /* the command before may have loaded another airport: that comes after its answer */
            return 0;
        if (s == NULL || s->icao[0] == '\0') { /* gone meanwhile */
            c->importing = IMP_NONE;
            failed(c, T(gui_terminal_file_navdata_no_airport));
            return 1;
        }
        read_airport(c);
        nvi_make(c->imp, c->v->at[0] != '\0' ? c->v->at : s->icao, c->have_apt ? &c->apt : NULL);
        c->importing = IMP_CUT;
        return 1;
    }
    if (nvi_busy(c->imp))
        return 0;
    c->importing = IMP_NONE;
    r = nvi_made(c->imp);
    if (r == NULL || r->nav == NULL) {
        failed(c, r != NULL ? r->why : T(gui_terminal_no_memory));
        return 1;
    }
    for (i = 0; i < r->notes.n; i++)
        note(c, r->notes.v[i].text);
    if (r->about.cycle[0] != '\0') {
        (void)text_snprintf(z, sizeof z, T(gui_terminal_file_navdata_cycle), r->about.icao, r->about.cycle);
        note(c, z);
    }
    note(c, T(gui_terminal_file_navdata_private));
    if (c->d.b[0] == '\0') {
        char name[24];
        nvk_name(&r->about, name);
        app_copy(c->d.b, sizeof c->d.b, name);
    }
    c->d.kind = V2_SBX_F_NAVDATA;
    if (r->file.len > c->v->server.max_navdata)
        failed(c, T(gui_sweatbox_navdata_too_large));
    else if ((c->cmd = sbxc_upload(c->x, gs_client(c->s), c->d.kind, c->d.b, (const char *)r->file.p, r->file.len, loop_now_ms())) == 0)
        failed(c, T(gui_terminal_not_sent));
    return 1;
}

/* Whether a file is on the server only the server says: the list here is as old as its last news, and the answer to
 * the command before may be younger. */
static void begin_put(cli *c)
{
    char err[1000];
    buf b;
    if (foreign(c->d.a)) {
        begin_import(c);
        return;
    }
    buf_init(&b, V2_SBX_NAVDATA_MAX);
    if (sbf_read(c->d.a, &b, err, sizeof err) != 0) {
        buf_free(&b);
        failed(c, err);
        return;
    }
    if (!sbx_nav_is_file(buf_slice(&b)) && sbx_format_of(buf_slice(&b)) == SBX_FMT_UNKNOWN && fl_ext(c->d.a, ".dat .txt .pc") > 0) {
        buf_free(&b);
        begin_import(c); /* a small file with ARINC 424 records, or one of X-Plane's */
        return;
    }
    c->d.kind = kind_of(buf_slice(&b), c->d.a, err, sizeof err);
    if (c->d.kind == V2_SBX_F_NAVDATA && c->v->server.max_navdata == 0) {
        c->d.kind = 0;
        app_copy(err, sizeof err, T(gui_terminal_file_no_navdata_there));
    }
    if (c->d.kind == 0) {
        buf_free(&b);
        failed(c, err);
        return;
    }
    if (c->d.b[0] == '\0')
        sct_file_name(c->d.a, c->d.b, V2_SBX_FILENAME_MAX + 1u);
    c->cmd = sbxc_upload(c->x, gs_client(c->s), c->d.kind, c->d.b, (const char *)b.p, b.len, loop_now_ms());
    buf_free(&b);
    if (c->cmd == 0)
        failed(c, T(gui_terminal_not_sent));
}

static void begin_get(cli *c)
{
    char err[1000];
    if (c->d.kind == V2_SBX_F_NAVDATA && c->v->server.max_navdata == 0) {
        failed(c, T(gui_terminal_file_no_navdata_there));
        return;
    }
    if (c->d.b[0] == '\0') { /* a name that was not chosen by hand never takes a file's place */
        (void)join(c->d.b, sizeof c->d.b, c->d.a, c->d.kind == V2_SBX_F_AIRPORT ? SBX_AIRPORT_EXT
                                          : c->d.kind == V2_SBX_F_SCENARIO ? SBX_SCENARIO_EXT
                                          : c->d.kind == V2_SBX_F_NAVDATA ? SBX_NAV_EXT : ".saved.json", "");
        if (plat_exists(c->d.b, NULL)) {
            (void)text_snprintf(err, sizeof err, T(gui_terminal_file_exists), c->d.b);
            failed(c, err);
            return;
        }
    }
    c->cmd = sbxc_download(c->x, gs_client(c->s), c->d.kind, c->d.a, loop_now_ms());
    if (c->cmd == 0)
        failed(c, T(gui_terminal_file_not_fetched));
}

static void run_file(cli *c, const char *path)
{
    char err[1000];
    buf b;
    int level = c->todo != NULL ? c->todo->level + 1 : 1;
    buf_init(&b, SCRIPT_MAX);
    if (level > NEST_MAX)
        failed(c, T(gui_terminal_too_deep));
    else if (sbf_read(path, &b, err, sizeof err) != 0)
        failed(c, err);
    else {
        c->doing = -1;
        if (push(c, (const char *)b.p, b.len, path, 0, 1, level) != 0)
            failed(c, T(gui_terminal_no_memory));
    }
    buf_free(&b);
}

/* upload, send, load and download are understood: which word it is here, once. */
static void other_word(cli *c)
{
    char was[16], z[400];
    size_t n = strcspn(c->line, " \t"), i;
    if (c->d.word > ST_GET || n >= sizeof was || (c->told_word & 1u << c->d.word) != 0)
        return;
    for (i = 0; i < n; i++)
        was[i] = (char)(c->line[i] >= 'A' && c->line[i] <= 'Z' ? c->line[i] + 32 : c->line[i]);
    was[n] = '\0';
    if (strcmp(was, st_word_at(c->d.word)->name) == 0)
        return;
    c->told_word |= 1u << c->d.word;
    (void)text_snprintf(z, sizeof z, c->d.word == ST_PUT ? T(gui_terminal_words_is_put) : c->d.word == ST_USE ? T(gui_terminal_words_is_use)
                        : T(gui_terminal_words_is_get), was);
    if (c->json) {
        buf b;
        buf_init(&b, 1024);
        st_json_note(&b, "note", z);
        put(c, PLAT_TERM_OUT, &b);
    } else if (c->typed)
        tell(c, z);
    else
        put_text(c, PLAT_TERM_ERR, z);
}

/* A word of the terminal's own. */
static void own(cli *c)
{
    char err[300];
    if (st_parse(c->line, &c->d, err, sizeof err) != 0) {
        failed(c, err);
        return;
    }
    c->doing = c->d.word;
    other_word(c);
    switch (c->d.word) {
    case ST_PUT:
    case ST_USE: begin_put(c); return;
    case ST_GET: begin_get(c); return;
    case ST_RUN: run_file(c, c->d.a); return;
    case ST_WAIT: c->until = loop_now_ms() + (long long)(c->d.seconds * 1000.0); return;
    case ST_QUIT: end_now(c, c->rc); return;
    default: break;
    }
    app_copy(c->filter, sizeof c->filter, c->d.none ? "" : c->d.a);
    c->doing = -1;
    if (c->typed && !c->json && !(c->term & PLAT_TERM_PLAIN)) {
        if (!c->d.none)
            go_live(c);
        return;
    }
    c->changes = !c->d.none;
    c->nknown = 0;
    c->gen = c->v->gen - 1u; /* all of them now */
}

/* Why nothing can be done here, or NULL. */
static const char *shut(const cli *c, char *z, size_t cap)
{
    const v2_sbx_server *g = &c->v->server;
    char r[SCT_RATING];
    switch (c->v->state) {
    case SBXC_UNSUPPORTED: return T(gui_terminal_shut_unsupported);
    case SBXC_OFF:
        return g->forced ? T(gui_terminal_shut_forced) : g->may_admin ? T(gui_terminal_shut_admin) : T(gui_terminal_shut_off);
    case SBXC_FORBIDDEN:
        sct_rating(g->min_rating, r);
        (void)text_snprintf(z, cap, T(gui_terminal_shut_forbidden), r);
        return z;
    default: return NULL;
    }
}

/* One step on: 1, or 0: it waits for something. */
static int step(cli *c)
{
    const v2_sbx_aircraft *a;
    const char *at0, *why;
    char to[16], err[800], z[600];
    long long now = loop_now_ms();
    int r, word;
    if (c->over || c->cmd != 0)
        return 0; /* hear() goes on with it */
    if (c->importing != IMP_NONE)
        return go_on_importing(c);
    if (c->doing == ST_WAIT) {
        if (c->d.a[0] != '\0' && c->v->state == SBXC_READY && matching(c) != c->d.none)
            c->doing = -1;
        else if (now < c->until)
            return 0;
        else if (c->d.a[0] != '\0') {
            (void)text_snprintf(err, sizeof err, c->d.none ? T(gui_terminal_wait_still) : T(gui_terminal_wait_none), c->d.a);
            failed(c, err);
        }
        c->doing = -1;
        return 1;
    }
    if (!next_line(c)) {
        if (c->in_end)
            end_now(c, c->rc);
        return 0;
    }
    if (c->live)
        return 0;
    at0 = c->todo->at;
    app_copy(to, sizeof to, c->sel_cs);
    app_copy(c->line, sizeof c->line, at0);
    r = sct_next(&c->todo->at, to, c->line, sizeof c->line, err, sizeof err);
    if (r < 0) {
        app_copy(c->line, sizeof c->line, at0);
        failed(c, err);
        return 1;
    }
    word = r == 1 ? st_line_word(c->line) : -1;
    if (word >= 0 && word != ST_PUT && word != ST_USE && word != ST_GET && strcmp(to, c->sel_cs) == 0) {
        own(c);
        return 1;
    }
    /* from here on it takes the server */
    if (c->v->state == SBXC_UNKNOWN) {
        c->todo->at = at0;
        return 0; /* connection() ends it when that takes too long */
    }
    why = shut(c, z, sizeof z);
    if (why != NULL && !(r == 1 && c->v->state != SBXC_UNSUPPORTED && (word_is(c->line, "sweatbox") || word_is(c->line, "help")))) {
        if (now < c->news) { /* it was just switched on */
            c->todo->at = at0;
            return 0;
        }
        failed(c, why);
        if (!c->typed) {
            c->over = 1;
            c->rc = RC_NOT_IN;
        }
        return 1;
    }
    if (strcmp(to, c->sel_cs) != 0) {
        a = sbxc_by_callsign(c->x, to);
        if (a == NULL && now < c->news) { /* just added, or given this name: known in a moment */
            c->todo->at = at0;
            return 0;
        }
        if (a == NULL) {
            (void)text_snprintf(err, sizeof err, sbxc_current(c->x) != NULL ? T(gui_sweatbox_line_not_here) : T(gui_terminal_no_session), to);
            failed(c, err);
            return 1;
        }
        pick(c, a->session, a->callsign);
    }
    if (r == 0) { /* only a name: it is chosen */
        c->todo->at = NULL;
        return 1;
    }
    if (word >= 0) {
        own(c);
        return 1;
    }
    if (word_is(c->line, "help")) {
        const char *w = c->line + strcspn(c->line, " \t");
        w += strspn(w, " \t");
        r = st_word_find(w, strlen(w));
        if (r >= 0 && !word_is(w, "exit")) { /* that is a command for an aircraft too */
            const st_word *o = st_word_at(r);
            char how[200];
            c->doing = -1;
            put_text(c, PLAT_TERM_OUT, join(how, sizeof how, o->name, o->params[0] != '\0' ? " " : "", o->params));
            put_text(c, PLAT_TERM_OUT, text_get(text_lang_now, o->help));
            return 1;
        }
        c->help = *w == '\0';
    }
    c->add = word_is(c->line, "add");
    c->said_some = 0;
    c->doing = D_COMMAND;
    c->cmd = sbxc_command(c->x, gs_client(c->s), sct_for_aircraft(c->line) ? c->sel : 0, c->line, now);
    if (c->cmd == 0)
        failed(c, T(gui_sweatbox_not_sent));
    return 1;
}

/* ---- typing --------------------------------------------------------------------------------------------- */

typedef struct {
    const char *leaf;        /* what is written of the name */
    size_t n;
    char all[LE_CAP];        /* what those that begin so have in common */
    int found, dir;
    buf names;
} files;

static void one_file(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    files *f = ud;
    size_t k;
    (void)size;
    (void)mtime;
    if (strncmp(name, f->leaf, f->n) != 0 || strlen(name) >= sizeof f->all)
        return;
    if (f->found++ == 0) {
        app_copy(f->all, sizeof f->all, name);
        f->dir = is_dir;
    } else {
        for (k = 0; f->all[k] != '\0' && f->all[k] == name[k]; k++) {
        }
        while (k > 0 && ((unsigned char)f->all[k] & 0xC0u) == 0x80u)
            k--;
        f->all[k] = '\0';
    }
    if (f->found <= 40) {
        buf_puts(&f->names, f->found > 1 ? "  " : "");
        st_clean(&f->names, name, strlen(name));
        buf_puts(&f->names, is_dir ? PLAT_SEP : "");
    }
}

static void complete_file(cli *c, size_t from)
{
    char typed[LE_CAP], dir[LE_CAP], line[LE_CAP * 2];
    size_t d;
    files f;
    gm_str s;
    if (c->e.cur < from)
        return;
    if (c->e.line[from] == '"')
        from++;
    memcpy(typed, c->e.line + from, c->e.cur - from);
    typed[c->e.cur - from] = '\0';
    d = fl_dir_part(typed, plat_is_windows());
    memcpy(dir, typed, d);
    dir[d] = '\0';
    memset(&f, 0, sizeof f);
    f.leaf = typed + d;
    f.n = strlen(f.leaf);
    buf_init(&f.names, 1u << 14);
    if (plat_list(d > 0 ? dir : ".", one_file, &f) != 0 || f.found == 0) {
        buf_free(&f.names);
        return;
    }
    if (strlen(f.all) > f.n || (f.found == 1 && f.dir)) {
        size_t cur;
        gm_str_init(&s, line, sizeof line);
        gm_str_putn(&s, c->e.line, from + d);
        gm_str_puts(&s, f.all);
        gm_str_puts(&s, f.found == 1 && f.dir ? PLAT_SEP : "");
        cur = strlen(line);
        gm_str_puts(&s, c->e.line + c->e.cur);
        if (strlen(line) < LE_CAP)
            le_set(&c->e, line, cur);
        buf_free(&f.names);
    } else
        put(c, PLAT_TERM_IN, &f.names);
    c->dirty = 1;
}

static void complete(cli *c)
{
    char line[LE_CAP], z[420];
    sct_names x;
    sct_hint h;
    size_t cur, i;
    long file;
    gm_str s;
    x.apt = c->have_apt ? &c->apt : NULL;
    x.v = c->v;
    x.mine = c->sel_cs;
    x.nav = NULL;
    x.fms = c->sel != 0 ? sbxc_fms(c->x, c->sel) : NULL;
    st_complete(c->e.line, c->e.cur, &x, &h, &file);
    c->dirty = 1;
    if (file >= 0) {
        complete_file(c, (size_t)file);
        return;
    }
    memcpy(line, c->e.line, c->e.n + 1u);
    cur = st_take_common(line, sizeof line, c->e.cur, &h);
    if (cur != 0 && strcmp(line, c->e.line) != 0) {
        le_set(&c->e, line, cur);
        return;
    }
    if (h.cmd != NULL && (h.n == 0 || h.p1 > h.p0)) { /* what comes next, and what the command does */
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, h.cmd->name);
        gm_str_puts(&s, h.cmd->params[0] != '\0' ? " " : "");
        if (h.p1 > h.p0) {
            gm_str_putn(&s, h.cmd->params, h.p0);
            gm_str_puts(&s, ">");
            gm_str_putn(&s, h.cmd->params + h.p0, h.p1 - h.p0);
            gm_str_puts(&s, "<");
            gm_str_puts(&s, h.cmd->params + h.p1);
        } else
            gm_str_puts(&s, h.cmd->params);
        gm_str_puts(&s, "   ");
        gm_str_puts(&s, sbx_cmd_what(h.cmd, text_lang_now));
        put_text(c, PLAT_TERM_IN, z);
    } else if (h.unknown)
        put_text(c, PLAT_TERM_IN, T(gui_terminal_unknown));
    for (i = 0; i < h.n; i++) {
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "  ");
        gm_str_puts(&s, h.v[i].text);
        while (s.n < 14u)
            gm_str_putc(&s, ' ');
        gm_str_puts(&s, h.v[i].note);
        put_text(c, PLAT_TERM_IN, z);
    }
    if (h.more > 0) {
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "  ");
        gm_str_fmt(&s, TN(gui_terminal_offers_more, h.more), (int)h.more);
        put_text(c, PLAT_TERM_IN, z);
    }
}

static void draw(cli *c)
{
    char p[64];
    int w, h;
    buf b;
    if (!c->typed || c->over)
        return;
    if (c->live) {
        draw_live(c);
        return;
    }
    st_prompt(p, sizeof p, sbxc_current(c->x), c->v->at, c->sel_cs);
    plat_term_size(&w, &h);
    if (c->up && !c->dirty && w == c->width)
        return;
    if (c->up && w == c->width && strcmp(p, c->prompt) == 0 && !c->dirty)
        return;
    buf_init(&b, 1u << 14);
    if (c->term & PLAT_TERM_PLAIN) {
        if (!c->up)
            buf_puts(&b, p);
    } else
        le_draw(&c->e, p, w, &b);
    (void)plat_term_write(PLAT_TERM_IN, (const char *)b.p, b.len);
    buf_free(&b);
    app_copy(c->prompt, sizeof c->prompt, p);
    c->width = w;
    c->up = 1;
    c->dirty = 0;
}

/* What is typed stays on the screen, above the answer. */
static void leave_line(cli *c, const char *tail)
{
    buf b;
    if (c->term & PLAT_TERM_PLAIN) {
        c->up = 0;
        return;
    }
    buf_init(&b, 1u << 14);
    c->e.cur = c->e.n;
    le_draw(&c->e, c->prompt, c->width > 0 ? c->width : 80, &b);
    buf_puts(&b, tail);
    buf_puts(&b, "\r\n");
    (void)plat_term_write(PLAT_TERM_IN, (const char *)b.p, b.len);
    buf_free(&b);
    c->up = 0;
}

static void stop_it(cli *c)
{
    int was = c->todo != NULL || c->doing >= 0;
    drop(c, 1);
    c->doing = -1;
    c->cmd = 0;
    c->help = 0;
    if (c->importing != IMP_NONE)
        nvi_stop(c->imp);
    c->importing = IMP_NONE;
    if (was)
        tell(c, T(gui_terminal_stopped));
}

static void key(cli *c, char k)
{
    switch (le_key(&c->e, (unsigned char)k)) {
    case LE_CHANGED: c->dirty = 1; return;
    case LE_DONE:
        leave_line(c, "");
        if (c->e.n > 0 && push(c, c->e.line, c->e.n, "", 0, 0, 0) != 0)
            tell(c, T(gui_terminal_no_memory));
        le_next(&c->e);
        c->dirty = 1;
        return;
    case LE_TAB: complete(c); return;
    case LE_BREAK:
        leave_line(c, "^C");
        if (c->todo != NULL || c->doing >= 0)
            stop_it(c);
        else if (c->e.n == 0)
            tell(c, T(gui_terminal_how_to_end));
        le_set(&c->e, "", 0);
        c->dirty = 1;
        return;
    case LE_END:
        leave_line(c, "");
        c->in_end = 1;
        return;
    case LE_CLEAR:
        (void)plat_term_write(PLAT_TERM_IN, "\x1b[2J\x1b[H", 7);
        c->dirty = 1;
        return;
    default: return;
    }
}

static void typed_in(cli *c)
{
    char b[256];
    int n, i;
    while (!c->over && (n = plat_term_read(b, sizeof b)) != 0) {
        if (n < 0) {
            c->in_end = 1;
            return;
        }
        i = 0;
        if (c->live) {
            leave_live(c);
            if ((unsigned char)b[0] <= 0x20u || b[0] == 'q') /* only the way out; else it is the next command */
                continue;
        }
        if (c->term & PLAT_TERM_PLAIN) { /* the system gives whole lines */
            if (push(c, b, (size_t)n, "", 0, 0, 0) == 0)
                c->up = 0;
            continue;
        }
        for (; i < n; i++)
            key(c, b[i]);
    }
}

/* Lines from a pipe or file, as they are needed. */
static void piped_in(cli *c)
{
    char b[4096];
    int n;
    while (c->todo == NULL && c->doing < 0) {
        const char *e = c->in.len > 0 ? memchr(c->in.p, '\n', c->in.len) : NULL;
        size_t k;
        if (e == NULL && c->in_end != 2) {
            n = plat_term_read(b, sizeof b);
            if (n == 0)
                return;
            if (n < 0)
                c->in_end = 2;
            else
                buf_put(&c->in, b, (size_t)n);
            if (c->in.err) {
                buf e2;
                buf_init(&e2, 4096);
                st_error(&e2, T(gui_terminal_stdin_line_too_long));
                put(c, PLAT_TERM_ERR, &e2);
                end_now(c, RC_REFUSED);
                return;
            }
            continue;
        }
        if (c->in.len == 0) {
            end_now(c, c->rc);
            return;
        }
        k = e != NULL ? (size_t)(e - (const char *)c->in.p) + 1u : c->in.len;
        if (push(c, (const char *)c->in.p, k, "stdin", c->in_line++, 0, 0) != 0) {
            end_now(c, RC_REFUSED);
            return;
        }
        buf_consume(&c->in, k);
        (void)next_line(c);
    }
}

/* ---- the connection ---------------------------------------------------------------------------------------- */

static void on_device(void *ud, int registered)
{
    static gset disk; /* large: not on the stack */
    cli *c = ud;
    c->registered = registered;
    if (!c->have_dir)
        return;
    gset_defaults(&disk);
    if (gset_load(&disk, c->dir) != 0)
        return;
    gset_set_device(&disk, c->network, c->cid, registered);
    (void)gset_save(&disk, c->dir);
}

static void on_event(void *ud, v2c *k, const v2c_event *ev)
{
    cli *c = ud;
    long long now = loop_now_ms();
    if (ev->type == V2C_EV_ONLINE)
        sbxc_online(c->x, k, v2c_server_caps(k), now);
    else if (ev->type == V2C_EV_OFFLINE)
        sbxc_offline(c->x);
    else if (ev->type == V2C_EV_LOGIN_FAILED)
        c->code = ev->code;
    else if (ev->type == V2C_EV_MESSAGE && ev->msg != NULL) {
        if (ev->msg->type == V2_MSG_DEVICE_KEY_RESULT)
            c->key_due = 0; /* on_device has written it down */
        (void)sbxc_message(c->x, ev->msg, now);
    }
}

static void sink(void *ud, log_level lvl, const char *line)
{
    cli *c = ud;
    (void)lvl;
    if (c->verbose)
        put_text(c, PLAT_TERM_ERR, line);
}

static int connect_now(cli *c, char *err, size_t cap)
{
    gs_config k;
    gs_config_defaults(&k);
    k.link = c->link;
    k.cid = c->cid;
    k.password = c->password[0] != '\0' ? c->password : NULL;
    k.label = c->label;
    k.real_name = c->name;
    k.device_secret = c->have_dev ? c->dev : NULL;
    k.device_name = "openfsd-client";
    k.device_login = c->registered && k.password == NULL;
    c->key_due = c->have_dir && c->have_dev && k.password != NULL;
    k.p2p_mode = V2_P2P_OFF;
    k.on_device = on_device;
    k.on_event = on_event;
    k.caps = V2_CAP_SWEATBOX;
    k.ud = c;
    gm_reset_session(c->m);
    c->t0 = loop_now_ms();
    c->s = gs_new(&k, c->m, err, cap);
    return c->s != NULL ? 0 : -1;
}

/* The password is asked for once: from then on the key signs in. That holds only when the server has answered and it is
 * written down here, and a command can be done before that. */
static void wait_for_key(cli *c)
{
    long long t0 = loop_now_ms();
    while (c->key_due && c->rc != RC_STOPPED && c->m->st.state == GM_ONLINE && loop_now_ms() - t0 < KEY_MS && !plat_term_stopped())
        if (gs_pump(c->s, 20) != 0)
            break;
}

/* What came of it, said once. */
static void state(cli *c, const char *name, const char *text)
{
    buf b;
    if (c->json) {
        buf_init(&b, 4096);
        st_json_note(&b, name, text);
        put(c, PLAT_TERM_OUT, &b);
    } else
        tell(c, text);
}

static void connection(cli *c)
{
    char z[600];
    const char *why;
    const gm_model *m = c->m;
    long long now = loop_now_ms();
    if (m->st.state == GM_FAILED) {
        int later = !m->st.refused || c->code == V2_EC_SERVER_FULL || c->code == V2_EC_RATE_LIMITED || c->code == V2_EC_UNAVAILABLE;
        c->line[0] = '\0';
        failed(c, m->st.reason[0] != '\0' ? m->st.reason : T(gui_terminal_connection_failed));
        c->over = 1;
        c->rc = later ? RC_NO_NET : RC_NOT_IN;
        return;
    }
    if (m->st.state != GM_ONLINE || c->v->state == SBXC_UNKNOWN) {
        if (c->was_online && c->said != SBXC_UNKNOWN) {
            c->said = SBXC_UNKNOWN;
            c->lost_at = now;
            state(c, "lost", T(gui_terminal_connection_retry));
        }
        if (!c->was_online && now - c->t0 > CONNECT_MS) {
            c->line[0] = '\0';
            (void)text_snprintf(z, sizeof z, T(gui_terminal_no_answer_because), m->st.reason);
            failed(c, m->st.reason[0] != '\0' ? z : T(gui_terminal_no_answer));
            c->over = 1;
            c->rc = RC_NO_NET;
        } else if (c->was_online && !c->typed && now - c->lost_at > LOST_MS) {
            failed(c, T(gui_terminal_connection_gone));
            c->over = 1;
            c->rc = RC_NO_NET;
        }
        return;
    }
    c->was_online = 1;
    if (c->said == c->v->state)
        return;
    c->said = c->v->state;
    why = shut(c, z, sizeof z);
    if (why != NULL)
        state(c, c->v->state == SBXC_OFF ? "off" : c->v->state == SBXC_FORBIDDEN ? "forbidden" : "unsupported", why);
    else {
        (void)text_snprintf(z, sizeof z, T(gui_terminal_ready), c->label);
        state(c, "ready", z);
    }
}

/* ---- the start ------------------------------------------------------------------------------------------------ */

static void help(void)
{
    const char *z = T(gui_terminal_usage_help);
    (void)plat_term_write(PLAT_TERM_OUT, z, strlen(z));
    (void)plat_term_write(PLAT_TERM_OUT, "\n", 1);
    if (plat_is_windows()) {
        z = T(gui_terminal_usage_windows);
        (void)plat_term_write(PLAT_TERM_OUT, "\n", 1);
        (void)plat_term_write(PLAT_TERM_OUT, z, strlen(z));
        (void)plat_term_write(PLAT_TERM_OUT, "\n", 1);
    }
}

static int wrong(cli *c, const char *fmt, ...) TEXT_PRINTF(2, 3);
static int wrong(cli *c, const char *fmt, ...)
{
    char z[800];
    va_list ap;
    buf t;
    va_start(ap, fmt);
    (void)text_vsnprintf(z, sizeof z, fmt, ap);
    va_end(ap);
    buf_init(&t, 4096);
    if (c->json)
        st_json_error(&t, z, "", 0);
    else {
        buf_puts(&t, "openfsd-client: ");
        st_clean(&t, z, strlen(z));
    }
    put(c, c->json ? PLAT_TERM_OUT : PLAT_TERM_ERR, &t);
    return RC_USAGE;
}

static int same_word(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
        if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != (*b >= 'A' && *b <= 'Z' ? *b + 32 : *b))
            return 0;
    return *a == *b;
}

/* The network and account: as given, else the launcher's. */
static int network(cli *c, const char *link, const char *which, uint64_t cid, const char *label)
{
    gset *s = &c->set;
    size_t i;
    int at = -1;
    gset_defaults(s);
    if (c->have_dir && gset_load(s, c->dir) != 0)
        return wrong(c, T(gui_terminal_start_settings_unreadable), c->dir);
    gset_migrate(s);
    if (which != NULL) {
        for (i = 0; i < s->nnet; i++)
            if (same_word(s->net[i].title, which) && (cid == 0 || s->net[i].cid == cid))
                at = (int)i;
        if (at < 0)
            return wrong(c, T(gui_terminal_start_no_such_network), which);
    } else if (link == NULL)
        at = s->sel;
    else
        for (i = 0; i < s->nnet; i++)
            if (strcmp(s->net[i].link, link) == 0 && (cid == 0 || s->net[i].cid == cid))
                at = (int)i;
    if (at >= 0 && (size_t)at < s->nnet) {
        const gset_net *n = &s->net[at];
        app_copy(c->link, sizeof c->link, n->link);
        app_copy(c->title, sizeof c->title, n->title);
        app_copy(c->name, sizeof c->name, n->real_name);
        c->cid = n->cid;
    }
    if (link != NULL)
        app_copy(c->link, sizeof c->link, link);
    if (cid != 0)
        c->cid = (uint32_t)cid;
    if (c->link[0] == '\0')
        return wrong(c, "%s", T(gui_terminal_start_no_network));
    if (c->cid == 0)
        return wrong(c, "%s", T(gui_terminal_start_no_cid));
    if (gset_network_of(c->link, c->network) != 0)
        return wrong(c, "%s", T(gui_sweatbox_start_bad_link));
    if (label != NULL)
        app_copy(c->label, sizeof c->label, label);
    else {
        gm_str z;
        gm_str_init(&z, c->label, sizeof c->label);
        gm_str_puts(&z, "SBT"); /* the window is SBX...: both may be open */
        gm_str_u64(&z, c->cid % 1000000u);
    }
    if (c->have_dir) {
        c->have_dev = gset_device_key(c->dir, c->dev) == 0;
        c->registered = c->have_dev && gset_device_registered(s, c->network, c->cid);
    }
    return 0;
}

/* The first line of a pipe. What follows it stays for the commands. */
static void password_line(cli *c)
{
    const char *e;
    size_t n;
    while ((e = c->in.len > 0 ? memchr(c->in.p, '\n', c->in.len) : NULL) == NULL) {
        char b[256];
        int k = plat_term_read(b, sizeof b);
        if (k < 0 || c->in.err || plat_term_stopped())
            break;
        if (k == 0)
            thread_sleep_ms(10);
        buf_put(&c->in, b, (size_t)k);
        crypto_wipe_mem(b, sizeof b);
    }
    n = e != NULL ? (size_t)(e - (const char *)c->in.p) : c->in.len;
    if (n < sizeof c->password) {
        memcpy(c->password, c->in.p, n);
        c->password[n] = '\0';
        c->password[strcspn(c->password, "\r")] = '\0';
    }
    if (n > 0)
        crypto_wipe_mem(c->in.p, n);
    buf_consume(&c->in, e != NULL ? n + 1u : n);
}

/* Asked for at the keyboard. Nothing of it is shown. -1: no. */
static int ask_password(cli *c)
{
    char z[400];
    int r = LE_NONE;
    if (!(c->term & PLAT_TERM_IN) || plat_term_raw(1) != 0)
        return -1;
    if (c->title[0] != '\0')
        (void)text_snprintf(z, sizeof z, T(gui_terminal_password_at), (int)c->cid, c->title);
    else
        (void)text_snprintf(z, sizeof z, T(gui_terminal_password), (int)c->cid);
    (void)plat_term_write(PLAT_TERM_IN, z, strlen(z));
    (void)plat_term_write(PLAT_TERM_IN, " ", 1);
    le_init(&c->e);
    c->e.secret = 1;
    while (r != LE_DONE && r != LE_BREAK && r != LE_END && !plat_term_stopped()) {
        char b[1];
        int n = plat_term_read(b, 1);
        if (n < 0)
            break;
        if (n == 0)
            thread_sleep_ms(10);
        else
            r = le_key(&c->e, (unsigned char)b[0]);
        crypto_wipe_mem(b, sizeof b);
    }
    (void)plat_term_write(PLAT_TERM_IN, "\r\n", 2);
    if (r == LE_DONE && c->e.n > 0 && c->e.n < sizeof c->password)
        memcpy(c->password, c->e.line, c->e.n + 1u);
    le_free(&c->e);
    if (!c->typed)
        (void)plat_term_raw(0);
    return c->password[0] != '\0' ? 0 : -1;
}

static int session(cli *c)
{
    char err[600];
    int i;
    for (;;) {
        if (c->password[0] == '\0' && !c->registered && ask_password(c) != 0) {
            if (plat_term_stopped() || (c->term & PLAT_TERM_IN))
                return RC_STOPPED;
            return wrong(c, "%s", T(gui_terminal_start_no_password));
        }
        le_init(&c->e);
        if (c->typed && !(c->term & PLAT_TERM_PLAIN) && plat_term_raw(1) != 0)
            return wrong(c, "%s", T(gui_terminal_start_no_typing));
        c->said = -1;
        c->was_online = 0;
        err[0] = '\0';
        if (connect_now(c, err, sizeof err) != 0) {
            (void)wrong(c, "%s", err[0] != '\0' ? err : T(gui_sweatbox_start_no_connection));
            return RC_NO_NET;
        }
        crypto_wipe_mem(c->password, sizeof c->password);
        while (!c->over) {
            int busy = c->cmd != 0 || c->todo != NULL;
            if (plat_term_stopped()) {
                leave_live(c);
                end_now(c, RC_STOPPED);
                break;
            }
            if (gs_pump(c->s, c->typed ? 20 : busy ? 20 : 50) != 0)
                break;
            sbxc_poll(c->x, gs_client(c->s), loop_now_ms());
            if (c->m->st.state == GM_FAILED && c->m->st.refused && c->code == V2_EC_AUTH_FAILED && !c->was_online &&
                (c->term & PLAT_TERM_IN) && c->tries < 2) {
                c->tries++;
                break; /* and ask */
            }
            connection(c);
            hear(c);
            look(c);
            if (c->typed)
                typed_in(c);
            else if (c->was_online && !c->in_end)
                piped_in(c);
            else if (c->was_online && c->in_end == 2)
                piped_in(c);
            for (i = 0; i < 64 && step(c); i++) {
                hear(c);
                look(c);
                if (!c->typed && c->in_end != 1)
                    piped_in(c);
            }
            draw(c);
        }
        if (c->over) {
            wait_for_key(c);
            return c->rc;
        }
        if (!(c->m->st.state == GM_FAILED && c->m->st.refused))
            return RC_NO_NET;
        put_text(c, PLAT_TERM_IN, c->m->st.reason[0] != '\0' ? c->m->st.reason : T(gui_terminal_login_refused));
        gs_free(c->s);
        c->s = NULL;
        c->registered = 0;
    }
}

typedef struct {
    const char *link, *network, *label, *pw_env, *dir, *cmd[32];
    int pw_stdin, ncmd, npos, help;
    uint64_t cid;
    sbf f;
    char bad[400];           /* the first thing wrong with it, "" none */
} opts;

/* What is left in a[0..npos] are files, or a command for files. */
static void options(cli *c, opts *o, int n, char **a)
{
    int i;
#define BAD(...) \
    do { \
        if (o->bad[0] == '\0') \
            (void)text_snprintf(o->bad, sizeof o->bad, __VA_ARGS__); \
    } while (0)
    for (i = 0; i < n; i++) {
        const char *z = a[i], *v = i + 1 < n ? a[i + 1] : NULL;
        int takes = 0;
        if (z[0] != '-' || z[1] == '\0' || (z[1] >= '0' && z[1] <= '9')) /* a coordinate may begin so */
            a[o->npos++] = a[i];
        else if (strcmp(z, "--help") == 0 || strcmp(z, "-h") == 0)
            o->help = 1;
        else if (strcmp(z, "--json") == 0)
            c->json = 1;
        else if (strcmp(z, "-k") == 0)
            c->keep = 1;
        else if (strcmp(z, "--verbose") == 0)
            c->verbose = 1;
        else if (strcmp(z, "--password-stdin") == 0)
            o->pw_stdin = 1;
        else if (strcmp(z, "--password") == 0) {
            BAD("%s", T(gui_terminal_start_password_seen));
            takes = 1;
        } else if (strcmp(z, "-c") == 0 || strcmp(z, "-o") == 0 || strcmp(z, "--aptdat") == 0 || strcmp(z, "--link") == 0 ||
                   strcmp(z, "--network") == 0 || strcmp(z, "--label") == 0 || strcmp(z, "--password-env") == 0 ||
                   strcmp(z, "--config") == 0 || strcmp(z, "--cid") == 0)
            takes = 1;
        else
            BAD(T(gui_terminal_start_unknown_option), z);
        if (takes && v == NULL)
            BAD(T(gui_terminal_start_no_value), z);
        if (!takes || v == NULL)
            continue;
        i++;
        if (strcmp(z, "-c") == 0) {
            if (o->ncmd < (int)(sizeof o->cmd / sizeof o->cmd[0]))
                o->cmd[o->ncmd++] = v;
            else
                BAD(T(gui_terminal_start_too_many_commands), (int)(sizeof o->cmd / sizeof o->cmd[0]));
        } else if (strcmp(z, "-o") == 0)
            o->f.out = v;
        else if (strcmp(z, "--aptdat") == 0)
            o->f.aptdat = v;
        else if (strcmp(z, "--link") == 0)
            o->link = v;
        else if (strcmp(z, "--network") == 0)
            o->network = v;
        else if (strcmp(z, "--label") == 0)
            o->label = v;
        else if (strcmp(z, "--password-env") == 0)
            o->pw_env = v;
        else if (strcmp(z, "--config") == 0)
            o->dir = v;
        else if (strcmp(z, "--cid") == 0 &&
                 (slice_to_u64(slice_cstr(v), 10, &o->cid) != 0 || o->cid == 0 || o->cid > 0x7FFFFFFFu))
            BAD("%s", T(gui_terminal_start_cid_no_number));
    }
#undef BAD
}

/* The commands of -c and of the scripts, into the list. */
static int scripts(cli *c, const opts *o, char **a)
{
    int i, rc;
    /* 0: there is more to read. 1: no, standard input is not looked at */
    c->in_end = o->npos > 0 || o->ncmd > 0;
    for (i = 0; i < o->ncmd; i++)
        if (push(c, o->cmd[i], strlen(o->cmd[i]), "-c", 0, 0, 0) != 0)
            return wrong(c, "%s", T(gui_sweatbox_start_no_memory));
    for (i = 0; i < o->npos; i++) {
        char err[400];
        buf b;
        if (strcmp(a[i], "-") == 0) {
            if (i + 1 < o->npos)
                return wrong(c, "%s", T(gui_terminal_start_stdin_last));
            c->in_end = 0;
            break;
        }
        buf_init(&b, SCRIPT_MAX);
        rc = sbf_read(a[i], &b, err, sizeof err);
        if (rc != 0)
            (void)wrong(c, "%s", err);
        else if ((rc = push(c, (const char *)b.p, b.len, a[i], 0, 0, 0)) != 0)
            (void)wrong(c, "%s", T(gui_sweatbox_start_no_memory));
        buf_free(&b);
        if (rc != 0)
            return RC_USAGE;
    }
    return 0;
}

static int all(cli *c, int n, char **a)
{
    opts o;
    int rc;
    memset(&o, 0, sizeof o);
    options(c, &o, n, a);
    c->term = plat_term_open(!o.help && o.bad[0] == '\0' && o.npos == 0 && o.ncmd == 0);
    c->colour = !c->json && (c->term & PLAT_TERM_OUT) && !(c->term & PLAT_TERM_PLAIN) && getenv("NO_COLOR") == NULL;
    c->colour_err = !c->json && (c->term & PLAT_TERM_ERR) && !(c->term & PLAT_TERM_PLAIN) && getenv("NO_COLOR") == NULL;
    if (o.help) {
        help();
        return RC_OK;
    }
    if (o.bad[0] != '\0')
        return wrong(c, "%s", o.bad);
    if (o.npos > 0 && sbf_is(a[0])) {
        o.f.say = say_file;
        o.f.ud = c;
        o.f.json = c->json;
        return sbf_run(&o.f, a, o.npos);
    }
    if (o.dir != NULL)
        app_copy(c->dir, sizeof c->dir, o.dir);
    c->have_dir = o.dir != NULL || app_default_dir(c->dir, sizeof c->dir) == 0;
    if (c->have_dir)
        app_language(c->dir);
    c->typed = o.npos == 0 && o.ncmd == 0 && (c->term & PLAT_TERM_IN) != 0;
    rc = scripts(c, &o, a);
    if (rc == 0)
        rc = network(c, o.link, o.network, o.cid, o.label);
    if (rc != 0)
        return rc;
    if (o.pw_env != NULL && plat_env(o.pw_env, c->password, sizeof c->password) != 0)
        return wrong(c, T(gui_terminal_start_no_password_in), o.pw_env);
    if (o.pw_env == NULL && o.pw_stdin && !(c->term & PLAT_TERM_IN))
        password_line(c);
    c->m = gm_new();
    c->x = sbxc_new();
    if (c->m == NULL || c->x == NULL)
        return wrong(c, "%s", T(gui_sweatbox_start_no_memory));
    sbxc_want(c->x, NULL, SBXC_NAV_FILES, 0);
    sbxc_say_airports(c->x, NULL, 0);
    c->v = sbxc_get(c->x);
    return session(c);
}

int sbxcli_run(int n, char **a)
{
    static cli c; /* large */
    int rc;
    memset(&c, 0, sizeof c);
    c.list.by = SCT_BY_SITUATION; /* who waits on top: a terminal has room for some of them */
    c.doing = -1;
    buf_init(&c.in, 1u << 16);
    buf_init(&c.last_session, 1u << 20);
    buf_init(&c.last_sessions, 1u << 20);
    buf_init(&c.last_files, 1u << 20);
    log_set_sink(sink, &c);
    rc = all(&c, n, a);
    leave_live(&c);
    take_down(&c);
    if (c.s != NULL)
        gs_free(c.s); /* logs off */
    log_set_sink(NULL, NULL);
    if ((c.term & PLAT_TERM_OWN) && rc != RC_OK && rc != RC_STOPPED && plat_term_raw(1) == 0) { /* or nobody could read why */
        char b[16];
        const char *z = T(gui_terminal_key_closes);
        (void)plat_term_write(PLAT_TERM_IN, "\r\n", 2);
        (void)plat_term_write(PLAT_TERM_IN, z, strlen(z));
        (void)plat_term_write(PLAT_TERM_IN, "\r\n", 2);
        while (!plat_term_stopped() && plat_term_read(b, sizeof b) == 0)
            thread_sleep_ms(20);
    }
    plat_term_close();
    drop(&c, 1);
    nvi_free(c.imp);
    if (c.have_apt)
        sbx_apt_free(&c.apt);
    if (c.x != NULL)
        sbxc_free(c.x);
    if (c.m != NULL)
        gm_free(c.m);
    le_free(&c.e);
    sct_list_free(&c.list);
    free(c.known);
    buf_free(&c.in);
    buf_free(&c.last_session);
    buf_free(&c.last_sessions);
    buf_free(&c.last_files);
    crypto_wipe_mem(c.password, sizeof c.password);
    crypto_wipe_mem(c.dev, sizeof c.dev);
    return rc;
}
