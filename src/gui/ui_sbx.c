/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window's frame: the row over an editor, status line, dialogs, files,
 * settings and the operator's session (sbxwin.h). No window or OpenGL code. */
#include "gui/edkit.h"
#include "gui/sbxeds.h"
#include "gui/sbxctl.h"
#include "gui/sbxground.h"
#include "gui/sbxwin.h"

#include <limits.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"
#include "gui/platform.h"
#include "sweatbox/native.h"

#define BAR_H 40.0f
#define STATUS_H 25.0f
#define SAY_S 8.0       /* a note stays this long */
#define SAY_ERROR_S 20.0
#define TWICE_S 0.5     /* a second press at the same place in this time belongs to the first */
#define FRESH_S 0.25    /* a question that just appeared does not take a click meant for something else */
#define LOADS_S 0.25    /* a file that comes sooner than this needs no word about it */
#define CONF_MAX 96
#define CONF_BYTES (256u * 1024u)
#define CONF_VALUE 2000u
#define CONF_TRIES 5
#define CONF_XPLANE "xplane.apt"   /* the file of X-Plane's airports that was used the last time */

typedef struct {
    char key[32];
    char *value;
    int mine; /* changed in this window since the file was written */
} conf;

struct sbw {
    sbw_host h;
    sbw_link l;
    sbxc *x;
    int tab;
    void *t[SBW_TABS];
    filebox *fb;
    /* the question */
    int asking;
    char q_title[240], q_text[4096], q_answer[3][64];
    nk_uint q_x, q_y;     /* how far a long text is scrolled */
    int q_n, q_danger;
    void (*q_done)(void *ud, int answer);
    void *q_ud;
    double modal_at;      /* when the question or dialog came up; < 0: in this frame */
    int help;
    double dot_at;        /* since when the mouse is on the network's dot, < 0: it is not; and where that is */
    struct nk_rect dot;
    uint32_t loads;       /* sbw_loading: the download, the tab it is for, since when, and the file's name */
    int loads_tab;
    double loads_at;
    char loads_name[V2_SBX_FILENAME_MAX + 1];
    /* the status line */
    int say_level;
    uint32_t say_no;
    char say[600];
    double say_at;
    int say_new;
    double now;
    uint32_t net_ms;      /* the network's time in the frame at net_at */
    double net_at;
    /* settings */
    char conf_path[1100], dir[1100];
    conf c[CONF_MAX];
    int nc;
    int conf_dirty;
    double conf_at;
    int conf_tries;
    char *used[FILEBOX_RECENT]; /* files used since it was written, the last one first */
    char *gone[FILEBOX_RECENT]; /* files to forget when it is written next, the last one first */
    /* closing */
    int closing, closing_tab, closed;
    /* airports */
    const sbx_apt *apt[SBW_APTS];
    uint32_t apt_gen[SBW_APTS];
    sbg *ground;          /* the session's, and X-Plane's */
    double went, press_at; /* when another tab came to the front, and the last press of the mouse */
    float press_x, press_y;
    char at[8];           /* sbw_at; and the airport that its editor began with because of that */
    char begun[V2_SBX_FILENAME_MAX + 1];
    char gave[V2_SBX_FILENAME_MAX + 1]; /* sbw_gave */
    uint32_t begin;       /* the file of it on its way from the server, 0 none */
    uint32_t seen_airport;
    unsigned long long changes;
    uint32_t seen_gen;
    /* text fields */
    int focus, focus_select; /* to give the keyboard to, -1 nothing */
    size_t focus_at;         /* with the cursor there */
    int focused;
    unsigned char drawn[256];
};

static const sbw_tab *const tabs[SBW_TABS] = {&sbx_tab_control, &sbx_tab_scenario, &sbx_tab_airport};

/* ---- settings ------------------------------------------------------------------------- */

const char *sbw_conf(const sbw *w, const char *key)
{
    int i;
    for (i = 0; i < w->nc; i++)
        if (strcmp(w->c[i].key, key) == 0)
            return w->c[i].value;
    return "";
}

/* Several windows share the file. 1 when the value is another one now. */
static int conf_put(conf *c, int *n, const char *key, const char *value)
{
    size_t k = strcspn(value, "\r\n");
    char *v;
    int i;
    for (i = 0; i < *n && strcmp(c[i].key, key) != 0; i++)
        ;
    if (i < *n ? strcmp(c[i].value, value) == 0 : value[0] == '\0')
        return 0;
    if (strlen(key) >= sizeof c->key || k > CONF_VALUE || i == CONF_MAX || (v = malloc(k + 1u)) == NULL)
        return 0;
    memcpy(v, value, k);
    v[k] = '\0';
    if (i == *n) {
        gw_copy(c[i].key, sizeof c[i].key, key);
        ++*n;
    } else
        free(c[i].value);
    c[i].value = v;
    c[i].mine = 0;
    return 1;
}

void sbw_conf_set(sbw *w, const char *key, const char *value)
{
    int i;
    if (!conf_put(w->c, &w->nc, key, value))
        return;
    for (i = 0; i < w->nc; i++)
        if (strcmp(w->c[i].key, key) == 0)
            w->c[i].mine = 1;
    w->conf_dirty = 1;
}

static int read_file(const char *path, buf *out)
{
    FILE *f = plat_fopen(path, "rb");
    char b[16384];
    size_t n;
    int bad;
    if (f == NULL)
        return -1;
    while ((n = fread(b, 1, sizeof b, f)) > 0)
        buf_put(out, b, n);
    bad = ferror(f) != 0 || out->err;
    fclose(f);
    return bad ? -1 : 0;
}

/* A file was opened or saved: it is the first of the recent ones. */
/* path to the front of the list, or out of it. */
static void path_put(char *list[FILEBOX_RECENT], const char *path)
{
    size_t n = strlen(path);
    char *z = n > 0 && n < FL_PATH ? malloc(n + 1u) : NULL;
    int i;
    if (z == NULL)
        return;
    memcpy(z, path, n + 1u);
    for (i = 0; i < FILEBOX_RECENT - 1 && list[i] != NULL && strcmp(list[i], path) != 0; i++)
        ;
    free(list[i]);
    for (; i > 0; i--)
        list[i] = list[i - 1];
    list[0] = z;
}

static void path_drop(char *list[FILEBOX_RECENT], const char *path)
{
    int i, k = 0;
    for (i = 0; i < FILEBOX_RECENT; i++) {
        char *z = list[i];
        list[i] = NULL;
        if (z != NULL && strcmp(z, path) == 0)
            free(z);
        else if (z != NULL)
            list[k++] = z;
    }
}

static void used(sbw *w, const char *path)
{
    path_put(w->used, path);
    path_drop(w->gone, path);
    filebox_recent_add(w->fb, path);
    sbw_conf_set(w, "dir", filebox_dir(w->fb));
    w->conf_dirty = 1;
}

static void conf_free(conf *c, int n, char *recent[FILEBOX_RECENT])
{
    int i;
    for (i = 0; i < n; i++)
        free(c[i].value);
    for (i = 0; i < FILEBOX_RECENT; i++)
        free(recent[i]);
}

/* What the file says now: settings, and the recent files. 1, 0 when there is none, -1 when it cannot be read. */
static int conf_read(const char *path, conf *c, int *n, char *recent[FILEBOX_RECENT])
{
    buf b;
    slice rest, line;
    int i, k = 0, rc = -1;
    memset(recent, 0, FILEBOX_RECENT * sizeof *recent);
    *n = 0;
    if (path[0] == '\0' || !plat_exists(path, NULL))
        return 0;
    buf_init(&b, CONF_BYTES);
    if (read_file(path, &b) == 0) {
        rc = 1;
        rest = slice_make(b.p, b.len);
        while (rest.n > 0) {
            char key[sizeof c->key], value[CONF_VALUE + 1u];
            const char *nl = memchr(rest.p, '\n', rest.n), *eq;
            line = slice_make(rest.p, nl != NULL ? (size_t)(nl - rest.p) : rest.n);
            rest = slice_make(rest.p + line.n + (nl != NULL), rest.n - line.n - (nl != NULL));
            eq = memchr(line.p, '=', line.n);
            if (eq == NULL || (size_t)(eq - line.p) >= sizeof key || line.n - (size_t)(eq - line.p) > CONF_VALUE)
                continue;
            memcpy(key, line.p, (size_t)(eq - line.p));
            key[eq - line.p] = '\0';
            memcpy(value, eq + 1, line.n - (size_t)(eq - line.p) - 1u);
            value[line.n - (size_t)(eq - line.p) - 1u] = '\0';
            (void)conf_put(c, n, key, value);
        }
    }
    buf_free(&b);
    for (i = 0; i < *n;) /* they are written in order */
        if (strncmp(c[i].key, "recent.", 7) == 0) {
            if (k < FILEBOX_RECENT)
                recent[k++] = c[i].value;
            else
                free(c[i].value);
            memmove(&c[i], &c[i + 1], (size_t)(*n - i - 1) * sizeof *c);
            --*n;
        } else
            i++;
    return rc;
}

/* The recent files of all windows, those of this one first. Not while the dialog is open. */
static void recents(sbw *w, char *recent[FILEBOX_RECENT])
{
    int i;
    for (i = 0; i < FILEBOX_RECENT; i++)
        if (w->gone[i] != NULL)
            path_drop(recent, w->gone[i]);
    for (i = FILEBOX_RECENT - 1; i >= 0; i--)
        if (recent[i] != NULL)
            filebox_recent_add(w->fb, recent[i]);
    for (i = FILEBOX_RECENT - 1; i >= 0; i--)
        if (w->used[i] != NULL)
            filebox_recent_add(w->fb, w->used[i]);
}

static void recents_read(sbw *w)
{
    conf c[CONF_MAX];
    char *recent[FILEBOX_RECENT];
    int n;
    (void)conf_read(w->conf_path, c, &n, recent);
    recents(w, recent);
    conf_free(c, n, recent);
}

static void conf_load(sbw *w)
{
    char *recent[FILEBOX_RECENT];
    (void)conf_read(w->conf_path, w->c, &w->nc, recent);
    recents(w, recent);
    conf_free(NULL, 0, recent);
    filebox_dir_set(w->fb, sbw_conf(w, "dir"));
}

static int listed(const char *list[FILEBOX_RECENT], int n, const char *path)
{
    int i;
    for (i = 0; i < n && path != NULL; i++)
        if (strcmp(list[i], path) == 0)
            return n;
    if (path != NULL && n < FILEBOX_RECENT)
        list[n++] = path;
    return n;
}

/* The file as it is now, with what this window changed: another window may have written it meanwhile. 0, or -1 when it
 * is to be tried again. */
static int conf_write(sbw *w, int whole)
{
    conf c[CONF_MAX];
    char *recent[FILEBOX_RECENT];
    const char *list[FILEBOX_RECENT];
    buf b;
    int i, n, nl = 0, there = conf_read(w->conf_path, c, &n, recent), rc;
    if (there < 0 && !whole) {
        conf_free(c, n, recent);
        return -1;
    }
    for (i = 0; i < w->nc; i++)
        if (there != 1 || w->c[i].mine)
            (void)conf_put(c, &n, w->c[i].key, w->c[i].value);
    /* the dialog's own list stays as it is: it may be open, and its rows are numbers in it */
    for (i = 0; i < FILEBOX_RECENT; i++)
        if (w->gone[i] != NULL)
            path_drop(recent, w->gone[i]);
    for (i = 0; i < FILEBOX_RECENT; i++)
        nl = listed(list, nl, w->used[i]);
    for (i = 0; i < FILEBOX_RECENT; i++)
        nl = listed(list, nl, there == 1 ? recent[i] : filebox_recent(w->fb, i));
    buf_init(&b, CONF_BYTES);
    for (i = 0; i < n; i++)
        if (c[i].value[0]) {
            buf_puts(&b, c[i].key);
            buf_puts(&b, "=");
            buf_puts(&b, c[i].value);
            buf_puts(&b, "\n");
        }
    for (i = 0; i < nl; i++) {
        char key[32];
        gm_str s;
        gm_str_init(&s, key, sizeof key);
        gm_str_puts(&s, "recent.");
        gm_str_u64(&s, (uint64_t)i);
        buf_puts(&b, key);
        buf_puts(&b, "=");
        buf_puts(&b, list[i]);
        buf_puts(&b, "\n");
    }
    rc = b.err ? 0 : plat_save(w->conf_path, b.p != NULL ? b.p : "", b.len);
    buf_free(&b);
    conf_free(c, n, recent);
    return rc == -1 ? -1 : 0;
}

/* A few tries: on Windows a file that another window reads or writes at this moment cannot be replaced. */
static void conf_save(sbw *w)
{
    int i;
    w->conf_at = w->now;
    if (w->conf_path[0] != '\0' && conf_write(w, w->conf_tries >= CONF_TRIES) != 0 && w->conf_tries < CONF_TRIES) {
        w->conf_tries++;
        return;
    }
    w->conf_tries = w->conf_dirty = 0;
    for (i = 0; i < w->nc; i++)
        w->c[i].mine = 0;
    for (i = 0; i < FILEBOX_RECENT; i++) {
        free(w->used[i]);
        free(w->gone[i]);
        w->used[i] = w->gone[i] = NULL;
    }
}

/* ---- the status line, questions, files ------------------------------------------------- */

void sbw_say(sbw *w, int level, const char *text)
{
    w->say_level = level;
    gw_copy(w->say, sizeof w->say, text);
    w->say_new = 1;
    w->say_no++;
    w->changes++;
}

uint32_t sbw_say_no(const sbw *w) { return w->say_no; }

const char *sbw_said(sbw *w, int *level)
{
    if (w->say_new) {
        w->say_at = w->now;
        w->say_new = 0;
    }
    *level = w->say_level;
    return w->say[0] != '\0' && w->now - w->say_at < (w->say_level >= SBW_WARN ? SAY_ERROR_S : SAY_S) ? w->say : NULL;
}

void sbw_unsay(sbw *w)
{
    w->say[0] = '\0';
    w->say_new = 0;
}

void sbw_help(sbw *w)
{
    w->help = 1;
    w->modal_at = -1.0;
}

static const char *leaf(const char *path) { return fl_leaf(path, plat_is_windows()); }

static void say_fmt(sbw *w, int level, const char *fmt, ...) TEXT_PRINTF(3, 4);
static void say_fmt(sbw *w, int level, const char *fmt, ...)
{
    char z[sizeof w->say];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(z, sizeof z, fmt, ap);
    va_end(ap);
    sbw_say(w, level, z);
}

const char *sbw_file_dir(const sbw *w) { return filebox_is_open(w->fb) ? filebox_dir(w->fb) : NULL; }

int sbw_modal(const sbw *w) { return w->asking || filebox_is_open(w->fb) || w->help; }

void sbw_file(sbw *w, const filebox_ask *a)
{
    if (w->asking || filebox_is_open(w->fb)) {
        if (a->done != NULL)
            a->done(a->ud, NULL);
        return;
    }
    w->help = 0;
    recents_read(w);
    filebox_open(w->fb, a);
    w->modal_at = -1.0;
    w->changes++;
}

/* A text that has no room is cut after a line, and says how many more there are. */
static void question_text(sbw *w, const char *z)
{
    size_t cap = sizeof w->q_text, n = strlen(z), cut, i, room;
    int more = 0;
    char tail[160];
    gm_str s;
    gw_copy(w->q_text, cap, z);
    if (n < cap)
        return;
    for (i = 0; z[i] != '\0'; i++)
        more += z[i] == '\n';
    (void)text_snprintf(tail, sizeof tail, TN(gui_sweatbox_question_more, more), more); /* never shorter than what it will be */
    room = strlen(tail) + 2u < 32u ? 32u : strlen(tail) + 2u;
    for (cut = cap - room; cut > 0 && z[cut] != '\n'; cut--) {}
    if (cut == 0) { /* no lines: a word less, and it goes on */
        for (cut = cap - room; cut > 0 && z[cut] != ' '; cut--) {}
        w->q_text[cut] = '\0';
        gm_str_init(&s, w->q_text + cut, cap - cut);
        gm_str_puts(&s, " \xe2\x80\xa6");
        return;
    }
    for (i = cut, more = 0; z[i] != '\0'; i++)
        more += z[i] == '\n' && z[i + 1u] != '\n' && z[i + 1u] != '\0';
    w->q_text[cut] = '\0';
    gm_str_init(&s, w->q_text + cut, cap - cut);
    gm_str_putc(&s, '\n');
    gm_str_fmt(&s, TN(gui_sweatbox_question_more, more), more);
}

void sbw_ask(sbw *w, const sbw_question *q)
{
    int i;
    if (w->asking || filebox_is_open(w->fb)) {
        if (q->done != NULL)
            q->done(q->ud, -1);
        return;
    }
    w->help = 0;
    w->asking = 1;
    gw_copy(w->q_title, sizeof w->q_title, q->title);
    question_text(w, q->text != NULL ? q->text : "");
    w->q_x = w->q_y = 0;
    w->q_n = 0;
    for (i = 0; i < 3 && q->answer[i] != NULL; i++)
        gw_copy(w->q_answer[w->q_n++], sizeof w->q_answer[0], q->answer[i]);
    w->q_danger = q->danger;
    w->q_done = q->done;
    w->q_ud = q->ud;
    w->modal_at = -1.0;
    w->changes++;
}

static void answer(sbw *w, int a)
{
    void (*done)(void *, int) = w->q_done;
    w->asking = 0;
    w->q_done = NULL;
    if (done != NULL)
        done(w->q_ud, a); /* it may ask the next question */
}

int sbw_load(sbw *w, const char *path, buf *out)
{
    uint64_t size = 0;
    if (plat_exists(path, &size) && size > SBX_FILE_MAX) {
        say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_too_large), leaf(path));
        return -1;
    }
    if (read_file(path, out) != 0) {
        say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_unreadable), leaf(path));
        return -1;
    }
    used(w, path);
    return 0;
}

void sbw_forget(sbw *w, const char *path)
{
    path_drop(w->used, path);
    path_put(w->gone, path);
    filebox_recent_drop(w->fb, path);
    w->conf_dirty = 1;
}

int sbw_store(sbw *w, const char *path, const char *data, size_t n)
{
    int rc = plat_save(path, data, n);
    if (rc != 0) {
        if (rc == PLAT_READ_ONLY)
            say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_read_only), leaf(path));
        else
            say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_unwritable), leaf(path));
        return -1;
    }
    used(w, path);
    say_fmt(w, SBW_GOOD, T(gui_sweatbox_file_saved), leaf(path));
    return 0;
}

static int tab_of(slice text)
{
    switch (sbx_format_of(text)) {
    case SBX_FMT_AIRPORT:
    case SBX_FMT_APT: return SBW_AIRPORT;
    case SBX_FMT_SCENARIO:
    case SBX_FMT_AIR: return SBW_SCENARIO;
    default: return -1;
    }
}

static void open_in(sbw *w, int tab, const char *path, const char *name, slice text)
{
    if (tabs[tab]->file == NULL || !tabs[tab]->file(w->t[tab], path, name, text))
        say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_not_here), leaf(name));
    else if (tab != SBW_CONTROL)
        sbw_go(w, tab);
}

static void open_path(sbw *w, const char *path, int dropped)
{
    buf b;
    int tab;
    buf_init(&b, SBX_FILE_MAX + 1u);
    if (sbw_load(w, path, &b) == 0) {
        slice text = slice_make(b.p != NULL ? b.p : "", b.len);
        tab = tab_of(text);
        if (tab < 0) {
            sbw_forget(w, path);
            say_fmt(w, SBW_ERROR, T(gui_sweatbox_file_unknown), leaf(path));
        } else if (!(dropped && w->tab == SBW_CONTROL && sbw_can_send(w) && tabs[SBW_CONTROL]->file != NULL &&
                   tabs[SBW_CONTROL]->file(w->t[SBW_CONTROL], path, fl_leaf(path, plat_is_windows()), text)))
            open_in(w, tab, path, fl_leaf(path, plat_is_windows()), text);
    }
    buf_free(&b);
}

void sbw_open(sbw *w, const char *path) { open_path(w, path, 0); }
void sbw_open_text(sbw *w, int tab, const char *name, slice text) { open_in(w, tab, "", name, text); }

void sbw_drop(sbw *w, const char *path)
{
    if (w->asking || filebox_is_open(w->fb)) {
        sbw_say(w, SBW_WARN, T(gui_sweatbox_file_drop_again));
        return;
    }
    w->help = 0;
    if (tabs[SBW_CONTROL]->drop != NULL && tabs[SBW_CONTROL]->drop(w->t[SBW_CONTROL], path)) {
        sbw_go(w, SBW_CONTROL);
        return;
    }
    open_path(w, path, 1);
}

static void opened(void *ud, const char *path)
{
    if (path != NULL)
        sbw_open(ud, path);
}

static void open_any(sbw *w)
{
    filebox_ask a;
    memset(&a, 0, sizeof a);
    a.title = T(gui_sweatbox_file_open);
    a.what = T(gui_sweatbox_file_filter);
    a.exts = SBW_EXT_AIRPORT " " SBW_EXT_SCENARIO;
    a.done = opened;
    a.ud = w;
    sbw_file(w, &a);
}

void sbw_go(sbw *w, int tab)
{
    static const char *const names[SBW_TABS] = {"control", "scenario", "airport"};
    if (tab < 0 || tab >= SBW_TABS)
        return;
    if (w->tab != tab && w->focus < 0)
        w->focus = 0; /* the other tab's fields are not these */
    w->went = w->tab != tab ? w->now : w->went;
    w->tab = tab;
    w->changes++;
    sbw_conf_set(w, "tab", names[tab]); /* without a network the window begins with the editor of the last time */
}

/* ---- text fields ---------------------------------------------------------------------- */

void sbw_focus(sbw *w, int id, int select)
{
    w->focus = id;
    w->focus_select = select;
    w->focus_at = SIZE_MAX;
    w->changes++;
}

void sbw_focus_at(sbw *w, int id, size_t cursor)
{
    sbw_focus(w, id, 0);
    w->focus_at = cursor;
}

int sbw_focused(const sbw *w) { return w->focused; }

nk_flags sbw_edit(const sbw_frame *f, int id, char *text, int cap, nk_plugin_filter filter, const char *hint,
                  nk_flags flags)
{
    sbw *w = f->w;
    struct nk_window *me = f->ctx->current;
    nk_flags r;
    me->edit.seq = (unsigned)id;
    if (w->focus == id && id > 0 && nk_input_is_mouse_pressed(&f->ctx->input, NK_BUTTON_LEFT))
        w->changes++; /* a press beside a field takes the keyboard from it: in the next frame */
    else if (w->focus == id && id > 0) {
        gw_edit_focus(f->ctx, text, w->focus_select ? strlen(text) : 0);
        if (w->focus_at < strlen(text))
            me->edit.cursor = me->edit.sel_start = me->edit.sel_end = nk_utf_len(text, (int)w->focus_at);
        w->focus = -1;
    }
    r = gw_edit(f->ctx, text, cap, filter, hint, flags);
    if (id > 0 && id < 256)
        w->drawn[id] = 1;
    return r;
}

/* Before and after the tab draws: the field that has the keyboard is one of its own, and still there. */
static void fields_begin(sbw *w, struct nk_window *me)
{
    memset(w->drawn, 0, sizeof w->drawn);
    if (w->focus == 0) {
        me->edit.active = 0;
        me->edit.name = 0;
        w->focus = -1;
    }
}

static void fields_end(sbw *w, struct nk_window *me)
{
    if (me->edit.active && (me->edit.name >= 256u || !w->drawn[me->edit.name]))
        me->edit.active = 0;
    w->focused = me->edit.active ? (int)me->edit.name : 0;
    me->edit.seq = me->edit.old = 1000; /* Nuklear's own check, which would drop it, has nothing to see */
}

/* ---- closing -------------------------------------------------------------------------- */

static void close_next(sbw *w);

static void on_unsaved(void *ud, int a)
{
    sbw *w = ud;
    int r;
    if (!w->closing)
        return;
    if (a == 1) { /* not saved, on purpose */
        w->closing_tab++;
        close_next(w);
        return;
    }
    if (a != 0) {
        w->closing = 0;
        return;
    }
    r = tabs[w->closing_tab]->save != NULL ? tabs[w->closing_tab]->save(w->t[w->closing_tab]) : 0;
    if (r <= 0)
        sbw_saved(w, r == 0);
}

void sbw_saved(sbw *w, int ok)
{
    if (!w->closing)
        return;
    if (!ok) {
        w->closing = 0;
        return;
    }
    w->closing_tab++;
    close_next(w);
}

static void close_next(sbw *w)
{
    char name[160], title[sizeof w->q_title];
    sbw_question q;
    for (; w->closing_tab < SBW_TABS; w->closing_tab++) {
        const sbw_tab *t = tabs[w->closing_tab];
        name[0] = '\0';
        if (t->unsaved == NULL || !t->unsaved(w->t[w->closing_tab], name, sizeof name))
            continue;
        sbw_go(w, w->closing_tab);
        (void)text_snprintf(title, sizeof title, T(gui_sweatbox_closing_title), name);
        memset(&q, 0, sizeof q);
        q.title = name[0] ? title : T(gui_sweatbox_closing_title_unnamed);
        q.text = T(gui_sweatbox_closing_text);
        q.answer[0] = T(gui_sweatbox_closing_save);
        q.answer[1] = T(gui_sweatbox_closing_discard);
        q.answer[2] = T(gui_sweatbox_closing_cancel);
        q.danger = 1;
        q.done = on_unsaved;
        q.ud = w;
        sbw_ask(w, &q);
        return;
    }
    w->closed = 1;
}

void sbw_close(sbw *w)
{
    if (w->closing && sbw_modal(w))
        return; /* it is being asked */
    w->closing = 0;
    w->help = 0;
    filebox_cancel(w->fb);
    if (w->asking)
        answer(w, -1);
    w->closing = 1;
    w->closing_tab = 0;
    close_next(w);
}

int sbw_closed(const sbw *w) { return w->closed; }

/* ---- the server ----------------------------------------------------------------------- */

int sbw_net(const sbw *w, const char **reason)
{
    if (reason != NULL)
        *reason = w->l.reason != NULL ? w->l.reason : "";
    return w->l.net;
}

const char *sbw_net_name(const sbw *w) { return w->l.name != NULL ? w->l.name : ""; }
const sbxc *sbw_box(const sbw *w) { return w->x; }
void sbw_find(sbw *w, int who, const char *text) { sbxc_find(w->x, who, text); }
void sbw_want_places(sbw *w) { sbxc_want_places(w->x); }
int sbw_can_send(const sbw *w) { return w->l.net == SBW_ONLINE && w->l.c != NULL && sbxc_get(w->x)->state == SBXC_READY; }

static int online(sbw *w)
{
    if (w->l.net == SBW_ONLINE && w->l.c != NULL)
        return 1;
    sbw_say(w, SBW_ERROR, w->l.net == SBW_NO_NET ? T(gui_sweatbox_no_network) : T(gui_sweatbox_not_connected));
    return 0;
}

static uint32_t sent(sbw *w, uint32_t n)
{
    if (n == 0)
        sbw_say(w, SBW_ERROR, T(gui_sweatbox_not_sent));
    w->changes++;
    return n;
}

uint32_t sbw_send(sbw *w, uint64_t aircraft, const char *line)
{
    return online(w) ? sent(w, sbxc_command(w->x, w->l.c, aircraft, line, w->h.clock_ms(w->h.ud))) : 0;
}

uint32_t sbw_upload(sbw *w, int kind, const char *name, const char *data, size_t n)
{
    return online(w) ? sent(w, sbxc_upload(w->x, w->l.c, kind, name, data, n, w->h.clock_ms(w->h.ud))) : 0;
}

uint32_t sbw_download(sbw *w, int kind, const char *name)
{
    return online(w) ? sent(w, sbxc_download(w->x, w->l.c, kind, name, w->h.clock_ms(w->h.ud))) : 0;
}

int sbw_take(sbw *w, uint32_t cmd, char **data, size_t *n) { return sbxc_take(w->x, cmd, data, n); }

long long sbw_utc(const sbw *w) { return w->h.utc_s(w->h.ud); }
uint32_t sbw_cid(const sbw *w) { return w->h.cid; }

void sbw_retry(sbw *w)
{
    if (w->h.retry != NULL)
        w->h.retry(w->h.ud);
}

const sbx_apt *sbw_apt(const sbw *w, int which, uint32_t *gen)
{
    if (gen != NULL)
        *gen = w->apt_gen[which];
    return w->apt[which];
}

void sbw_apt_set(sbw *w, int which, const sbx_apt *a)
{
    w->apt[which] = a;
    w->apt_gen[which]++;
}

const sbx_apt *sbw_airport(const sbw *w, const char *icao, uint32_t *gen) { return sbg_apt(w->ground, w->x, icao, gen); }

/* The primary airport of the session, as the server has it. */
static void session_airport(sbw *w)
{
    const sbxc_view *v = sbxc_get(w->x);
    uint32_t gen;
    if (v->airport_gen == w->seen_airport)
        return;
    w->seen_airport = v->airport_gen;
    sbw_apt_set(w, SBW_APT_SESSION, sbw_airport(w, "", &gen));
    if (v->airport != NULL && gen == 0)
        sbw_say(w, SBW_ERROR, T(gui_sweatbox_airport_unreadable));
}

xpd *sbw_xplane(const sbw *w) { return sbg_xplane(w->ground); }
void sbw_xplane_need(sbw *w) { sbg_xplane_start(w->ground, sbw_conf(w, CONF_XPLANE)); }
int sbw_xplane_none(const sbw *w) { return sbg_none(w->ground); }

void sbw_xplane_use(sbw *w, const char *path)
{
    sbw_xplane_need(w);
    sbw_conf_set(w, CONF_XPLANE, path);
    xpd_open(sbw_xplane(w), path);
    w->changes++;
}

static void xplane_chosen(void *ud, const char *path)
{
    if (path != NULL)
        sbw_xplane_use(ud, path);
}

void sbw_xplane_choose(sbw *w)
{
    filebox_ask a;
    memset(&a, 0, sizeof a);
    a.title = T(gui_xplane_file_dialog_title);
    a.what = T(gui_xplane_file_dialog_files);
    a.exts = ".dat";
    a.done = xplane_chosen;
    a.ud = w;
    sbw_file(w, &a);
}

void sbw_link_set(sbw *w, const sbw_link *l)
{
    if (l->net != w->l.net)
        w->changes++;
    if (l->c != w->l.c && w->l.c != NULL)
        sbxc_offline(w->x);
    w->l = *l;
}

void sbw_event(sbw *w, v2c *c, const v2c_event *ev)
{
    long long now = w->h.clock_ms(w->h.ud);
    if (ev->type == V2C_EV_ONLINE)
        (ev->quiet ? sbxc_again : sbxc_online)(w->x, c, v2c_server_caps(c), now);
    else if (ev->type == V2C_EV_OFFLINE)
        sbxc_offline(w->x);
    else if (ev->type == V2C_EV_MESSAGE && ev->msg != NULL)
        (void)sbxc_message(w->x, ev->msg, now);
    session_airport(w);
}

static void begun(sbw *w);

void sbw_poll(sbw *w)
{
    int i;
    long long now = w->h.clock_ms(w->h.ud);
    if (w->l.c != NULL)
        sbxc_poll(w->x, w->l.c, now);
    w->changes += (unsigned)sbg_poll(w->ground, w->x);
    session_airport(w);
    begun(w);
    for (i = 0; i < SBW_TABS; i++)
        if (tabs[i]->poll != NULL)
            tabs[i]->poll(w->t[i]);
    if (w->conf_dirty && w->now - w->conf_at > 2.0)
        conf_save(w);
}

unsigned long long sbw_changes(const sbw *w)
{
    const sbxc_view *v = sbxc_get(w->x);
    return w->changes * 0x10000ull + v->gen + v->pieces + v->places_gen;
}

const char *sbw_dir(const sbw *w) { return w->dir; }

/* ---- the window ----------------------------------------------------------------------- */

/* What a crash left is in a tab that may not be the one in front. */
static void say_waits(sbw *w)
{
    int i, in[SBW_TABS];
    for (i = 0; i < SBW_TABS; i++)
        in[i] = tabs[i]->waits != NULL && tabs[i]->waits(w->t[i]);
    if (in[SBW_SCENARIO] || in[SBW_AIRPORT])
        sbw_say(w, SBW_WARN, !in[SBW_AIRPORT] ? T(gui_sweatbox_left_scenario) : !in[SBW_SCENARIO] ? T(gui_sweatbox_left_airport)
                             : T(gui_sweatbox_left_both));
}

sbw *sbw_new(const sbw_host *h, const char *conf_path)
{
    sbw *w = calloc(1, sizeof *w);
    int i, ok;
    if (w == NULL)
        return NULL;
    w->h = *h;
    w->dot_at = -1.0;
    gw_copy(w->conf_path, sizeof w->conf_path, conf_path);
    if (conf_path[0] != '\0' && fl_parent(conf_path, plat_is_windows(), w->dir, sizeof w->dir) != 0)
        gw_copy(w->dir, sizeof w->dir, "."); /* only a name */
    w->say_at = -100.0;
    w->focus = -1;
    w->fb = filebox_new();
    w->x = sbxc_new();
    w->ground = sbg_new(w->dir);
    ok = w->fb != NULL && w->x != NULL && w->ground != NULL;
    if (ok) {
        conf_load(w);
        sbxc_want(w->x, NULL, SBXC_NAV_ALL, 0); /* the map shows it, */
        sbxc_say_airports(w->x, NULL, 0);       /* and all airports of a session */
    }
    for (i = 0; i < SBW_TABS && ok; i++) {
        w->t[i] = tabs[i]->open(w);
        ok = w->t[i] != NULL;
    }
    if (!ok) {
        sbw_free(w);
        return NULL;
    }
    say_waits(w);
    return w;
}

void sbw_free(sbw *w)
{
    int i;
    if (w == NULL)
        return;
    for (i = 0; i < SBW_TABS; i++)
        if (w->t[i] != NULL)
            tabs[i]->close(w->t[i]);
    for (i = 0; w->conf_dirty && i <= CONF_TRIES; i++) {
        if (i > 0)
            thread_sleep_ms(20);
        conf_save(w);
    }
    conf_free(w->c, w->nc, w->used);
    conf_free(NULL, 0, w->gone);
    sbg_free(w->ground);
    filebox_free(w->fb);
    sbxc_free(w->x);
    free(w);
}

void *sbw_tab_state(const sbw *w, int tab) { return w->t[tab]; }
int sbw_tab_shown(const sbw *w) { return w->tab; }

void sbw_title(const sbw *w, char *out, size_t cap)
{
    const sbw_tab *t = tabs[w->tab];
    char what[160], z[160];
    what[0] = '\0';
    if (t->named == NULL || !t->named(w->t[w->tab], what, sizeof what))
        what[0] = '\0';
    sct_title(out, cap, what, t->unsaved != NULL && t->unsaved(w->t[w->tab], z, sizeof z), sbw_net_name(w));
}

void sbw_loading(sbw *w, int tab, uint32_t cmd, const char *name)
{
    w->loads = cmd;
    w->loads_tab = tab;
    w->loads_at = w->now;
    gw_copy(w->loads_name, sizeof w->loads_name, name);
}

/* Is the tab in front waiting for its file? */
static int loads(const sbw *w) { return w->loads != 0 && w->loads_tab == w->tab && sbxc_pending(w->x, w->loads); }

#define LOADS_W 380.0f
#define LOADS_H 64.0f
static struct nk_rect loads_at(struct nk_rect a)
{
    const float lw = a.w - 40.0f < LOADS_W ? a.w - 40.0f : LOADS_W;
    return nk_rect((float)(int)(a.x + (a.w - lw) / 2.0f), (float)(int)(a.y + (a.h - LOADS_H) * 0.42f), lw, LOADS_H);
}

static void draw_loads(const sbw *w, struct nk_context *ctx, const gui_fonts *f, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    size_t done, all;
    int part = -1;
    char z[V2_SBX_FILENAME_MAX + 200], fits[sizeof z];
    if (sbxc_progress(w->x, w->loads, &done, &all) && all > 0)
        part = (int)(done * 100u / all);
    if (part >= 0)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_wait_file_part), w->loads_name, part);
    else
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_wait_file), w->loads_name);
    gw_fit(f->ui, z, r.w - 72.0f, fits, sizeof fits);
    nk_push_scissor(cv, r);
    nk_fill_rect(cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(cv, nk_rect(r.x + 0.5f, r.y + 0.5f, r.w - 1.0f, r.h - 1.0f), 8.0f, 1.0f, GW_LINE);
    gw_spinner(cv, r.x + 29.0f, r.y + r.h / 2.0f, 7.5f, w->now, GW_ACCENT);
    gw_text(cv, r.x + 52.0f, r.y + 16.0f, fits, f->ui, GW_TEXT);
    gw_part(cv, nk_rect(r.x + 52.0f, r.y + 42.0f, r.w - 72.0f, 4.0f), part, GW_ACCENT);
}

double sbw_next(sbw *w, double now)
{
    double n = tabs[w->tab]->next != NULL ? tabs[w->tab]->next(w->t[w->tab], now) : -1.0,
           until = w->say_at + (w->say_level >= SBW_WARN ? SAY_ERROR_S : SAY_S);
    if (w->say[0] && until > now && (n < 0.0 || until < n))
        n = until;
    if (w->dot_at >= 0.0 && now - w->dot_at < EDK_TIP_S && (n < 0.0 || w->dot_at + EDK_TIP_S < n))
        n = w->dot_at + EDK_TIP_S;
    if (loads(w) && (n < 0.0 || now + GW_SPIN_S < n))
        n = now + GW_SPIN_S;
    return n;
}

/* What the network does, for people; "" when it is up. */
static const char *net_state(const sbw *w, struct nk_color *dot)
{
    switch (w->l.net) {
    case SBW_ONLINE: *dot = GW_OK; return "";
    case SBW_CONNECTING: *dot = GW_WARN; return T(gui_sweatbox_net_connecting);
    case SBW_LOST: *dot = GW_WARN; return T(gui_sweatbox_net_reconnecting);
    case SBW_FAILED: *dot = GW_ERR; return T(gui_sweatbox_net_failed);
    default: *dot = GW_FAINT; return T(gui_sweatbox_net_none);
    }
}

int sbw_marked(const sbw *w, int tab)
{
    char z[160];
    if (tabs[tab]->waits != NULL && tabs[tab]->waits(w->t[tab]))
        return 2;
    return tabs[tab]->unsaved != NULL && tabs[tab]->unsaved(w->t[tab], z, sizeof z) ? 1 : 0;
}

static float net_state_at(sbw *w, struct nk_context *ctx, const gui_fonts *f, float right, float most)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_color dot;
    const char *state = net_state(w, &dot), *name = w->l.net == SBW_NO_NET ? "" : sbw_net_name(w);
    const float least = right - most;
    char z[160];
    if (state[0] != '\0') { /* in full while it is not up */
        gw_fit(f->small, state, most - 20.0f, z, sizeof z);
        right -= gw_text_w(f->small, z);
        gw_text(cv, right, (BAR_H - f->small->height) / 2.0f, z, f->small, GW_DIM);
        right -= 10.0f;
        if (name[0] != '\0' && right - least > 90.0f) {
            gw_fit(f->ui, name, right - least - 20.0f, z, sizeof z);
            right -= gw_text_w(f->ui, z);
            gw_text(cv, right, (BAR_H - f->ui->height) / 2.0f, z, f->ui, GW_TEXT);
            right -= 10.0f;
        }
    }
    gw_dot(cv, right - 4.0f, BAR_H / 2.0f, 4.0f, dot);
    w->dot = nk_rect(right - 18.0f, 6.0f, 28.0f, BAR_H - 12.0f);
    if (state[0] != '\0' || name[0] == '\0' || !nk_input_is_mouse_hovering_rect(&ctx->input, w->dot))
        w->dot_at = -1.0;
    else if (w->dot_at < 0.0)
        w->dot_at = w->now;
    return right - 8.0f;
}

float sbw_net_state(const sbw_frame *f, float right, float most) { return net_state_at(f->w, f->ctx, f->f, right, most); }

/* A dot for what sbw_marked says. */
static void mark(struct nk_command_buffer *cv, float x, int is)
{
    if (is)
        gw_dot(cv, x, BAR_H / 2.0f, is == 2 ? 4.0f : 3.0f, is == 2 ? GW_ERR : GW_WARN);
}

/* The row at the top. That of the Control tab is its own; over an editor: the way back, what it is, and the other editor. */
static struct nk_rect bar(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const int other = w->tab == SBW_SCENARIO ? SBW_AIRPORT : SBW_SCENARIO;
    const float y = (BAR_H - 28.0f) / 2.0f;
    float each = 134.0f, x, right = width - GW_EDGE;
    int i;
    nk_fill_rect(cv, nk_rect(0, 0, width, BAR_H), 0.0f, GW_PANEL);
    nk_stroke_line(cv, 0, BAR_H - 0.5f, width, BAR_H - 0.5f, 1.0f, GW_LINE);
    if (w->tab == SBW_CONTROL)
        return nk_rect(0.0f, 0.0f, width, BAR_H);
    for (i = 0; i < SBW_TABS; i++) /* the two buttons are as wide as each other */
        each = NK_MAX(each, gw_text_w(f->ui, text_get(text_lang_now, tabs[i]->name)) + 44.0f);
    gw_at(ctx, nk_rect(GW_EDGE, y, each, 28.0f));
    if (gw_button(ctx, text_get(text_lang_now, tabs[SBW_CONTROL]->name), 1))
        sbw_go(w, SBW_CONTROL);
    nk_stroke_line(cv, GW_EDGE + 18.0f, BAR_H / 2.0f - 4.5f, GW_EDGE + 13.5f, BAR_H / 2.0f, 1.5f, GW_DIM);
    nk_stroke_line(cv, GW_EDGE + 13.5f, BAR_H / 2.0f, GW_EDGE + 18.0f, BAR_H / 2.0f + 4.5f, 1.5f, GW_DIM);
    x = GW_EDGE + each + 16.0f;
    gw_text(cv, x, (BAR_H - f->title->height) / 2.0f, text_get(text_lang_now, tabs[w->tab]->name), f->title, GW_TEXT);
    mark(cv, x + gw_text_w(f->title, text_get(text_lang_now, tabs[w->tab]->name)) + 12.0f, sbw_marked(w, w->tab));
    right -= each;
    gw_at(ctx, nk_rect(right, y, each, 28.0f));
    i = sbw_marked(w, other);
    if (gw_button(ctx, text_get(text_lang_now, tabs[other]->name), 1))
        sbw_go(w, other);
    mark(cv, right + each - 11.0f, i);
    (void)net_state_at(w, ctx, f, right - 14.0f, width / 3.0f);
    return nk_rect(0, 0, 0, BAR_H);
}

/* The network's name, below its dot. */
static void dot_tip(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height)
{
    if (w->dot_at >= 0.0 && w->now - w->dot_at >= EDK_TIP_S)
        edk_card(nk_window_get_canvas(ctx), f->small, nk_rect(0, 0, width, height), nk_rect(w->dot.x, 0.0f, w->dot.w, BAR_H),
                 sbw_net_name(w), GW_LINE, 0);
}

void sbw_at(sbw *w, const char *icao) { gw_copy(w->at, sizeof w->at, icao); }
void sbw_gave(sbw *w, const char *name) { gw_copy(w->gave, sizeof w->gave, name); }
void sbw_given(sbw *w, char *name, size_t cap)
{
    gw_copy(name, cap, w->gave);
    w->gave[0] = '\0';
}

/* The airport that is looked at opens in its editor: the server's file of it, else what the session has. */
static void begin_with(sbw *w)
{
    const sbxc_view *v = sbxc_get(w->x);
    const sbxc_airport *a = sbxc_airport_of(w->x, w->at);
    char open[FL_PATH];
    const char *name = NULL;
    size_t i;
    if (w->at[0] == '\0' || a == NULL || sbw_marked(w, SBW_AIRPORT) ||
        (tabs[SBW_AIRPORT]->named(w->t[SBW_AIRPORT], open, sizeof open) && (w->begun[0] == '\0' || strcmp(open, w->begun) != 0)))
        return;
    for (i = 0; i < v->nfiles; i++) {
        const v2_sbx_file *f = &v->files[i];
        if (f->kind == V2_SBX_F_AIRPORT && (a->r.file[0] != '\0' ? strcmp(f->name, a->r.file) == 0 : strcmp(f->icao, a->r.icao) == 0) && (name == NULL || f->mine))
            name = f->name;
    }
    if (name == NULL && a->file == NULL)
        return;
    if (w->begun[0] != '\0' && strcmp(w->begun, name != NULL ? name : a->r.icao) == 0)
        return; /* it is open */
    gw_copy(w->begun, sizeof w->begun, name != NULL ? name : a->r.icao);
    if (name != NULL)
        sbw_loading(w, SBW_AIRPORT, w->begin = sbw_download(w, V2_SBX_F_AIRPORT, name), name);
    else
        sbw_open_text(w, SBW_AIRPORT, a->r.icao, slice_make(a->file, a->len));
}

static void begun(sbw *w)
{
    char *data;
    size_t n;
    if (w->begin == 0)
        return;
    if (!sbw_take(w, w->begin, &data, &n)) {
        const sbxc_airport *a = sbxc_airport_of(w->x, w->at);
        if (sbxc_pending(w->x, w->begin))
            return;
        w->begin = 0;
        if (a != NULL && a->file != NULL && w->tab == SBW_AIRPORT && !sbw_marked(w, SBW_AIRPORT)) { /* refused: what the session has, then */
            gw_copy(w->begun, sizeof w->begun, a->r.icao);
            sbw_open_text(w, SBW_AIRPORT, a->r.icao, slice_make(a->file, a->len));
        } else
            w->begun[0] = '\0';
        return;
    }
    w->begin = 0;
    if (w->tab == SBW_AIRPORT && !sbw_marked(w, SBW_AIRPORT))
        sbw_open_text(w, SBW_AIRPORT, w->begun, slice_make(data, n));
    else
        w->begun[0] = '\0';
    free(data);
}

void sbw_editor(sbw *w, int tab)
{
    if (tab == SBW_AIRPORT && w->tab == SBW_CONTROL)
        begin_with(w);
    sbw_go(w, tab);
}

/* The way back lies where the other tab has a button, too: the second press of a double click that brought it is not for that. */
static void press(sbw *w, struct nk_context *ctx)
{
    struct nk_input *in = &ctx->input;
    if (!nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT))
        return;
    if (w->press_at > 0.0 && w->went >= w->press_at && w->now - w->press_at < TWICE_S && fabsf(in->mouse.pos.x - w->press_x) + fabsf(in->mouse.pos.y - w->press_y) < 6.0f) {
        in->mouse.buttons[NK_BUTTON_LEFT].clicked = 0;
        return;
    }
    w->press_at = w->now;
    w->press_x = in->mouse.pos.x;
    w->press_y = in->mouse.pos.y;
}

static void status(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_rect r = nk_rect(0, height - STATUS_H, width, STATUS_H);
    const char *hint = T(gui_sweatbox_help_button);
    float hw = gw_text_w(f->small, hint);
    char z[sizeof w->say];
    int level;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(cv, 0, r.y + 0.5f, width, r.y + 0.5f, 1.0f, GW_LINE);
    if (sbw_said(w, &level) != NULL) {
        static const struct nk_color none = {0, 0, 0, 0};
        struct nk_color c = level == SBW_ERROR ? GW_ERR : level == SBW_WARN ? GW_WARN : level == SBW_GOOD ? GW_OK : none;
        if (c.a)
            gw_dot(cv, 16.0f, r.y + STATUS_H / 2.0f, 3.5f, c);
        gw_fit(f->small, w->say, width - hw - 60.0f, z, sizeof z);
        gw_text(cv, c.a ? 26.0f : 12.0f, r.y + 6.0f, z, f->small, level == SBW_ERROR ? GW_TEXT : GW_DIM);
    }
    gw_at(ctx, nk_rect(width - hw - 2.0f * GW_EDGE, r.y + 2.0f, hw + 2.0f * GW_EDGE, STATUS_H - 3.0f));
    nk_style_push_font(ctx, f->small);
    nk_style_push_vec2(ctx, &ctx->style.button.padding, nk_vec2(0, 0));
    if (gw_button_flat(ctx, hint, GW_FAINT))
        sbw_help(w);
    nk_style_pop_vec2(ctx);
    nk_style_pop_font(ctx);
}

static void draw_question(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height, int chord, int ripe)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_input *in = &ctx->input;
    float pw = width - 40.0f < 480.0f ? width - 40.0f : 480.0f, th = gw_lines(cv, f->ui, w->q_text, 0, 0, pw - 48.0f, GW_DIM, 0),
          tt = gw_lines(cv, f->bold, w->q_title, 0, 0, pw - 48.0f, GW_TEXT, 0), most, ph;
    float inner = pw - 48.0f, each = (inner - 6.0f * (float)(w->q_n - 1)) / (float)w->q_n, bottom;
    struct nk_rect r;
    int i, hit = -2, scroll, one = 1; /* its answers in one row, or one below the other: as wide as each other in both */
    for (i = 0; i < w->q_n; i++)
        one &= gw_text_w(f->ui, w->q_answer[i]) + 24.0f <= each;
    bottom = one ? 110.0f : 110.0f + (GW_ROW + 6.0f) * (float)(w->q_n - 1);
    most = height - 60.0f - tt - bottom;
    scroll = th > most;
    if (scroll) /* the bar takes room */
        th = gw_lines(cv, f->ui, w->q_text, 0, 0, pw - 66.0f, GW_DIM, 0);
    most = most < 40.0f ? 40.0f : most;
    ph = tt + (scroll ? most : th) + bottom;
    r = nk_rect((float)(int)((width - pw) / 2.0f), (float)(int)((height - ph) / 2.0f), pw, ph);
    nk_fill_rect(cv, r, 10.0f, GW_CARD);
    nk_stroke_rect(cv, r, 10.0f, 1.0f, GW_LINE);
    (void)gw_lines(cv, f->bold, w->q_title, r.x + 24.0f, r.y + 22.0f, pw - 48.0f, GW_TEXT, 1);
    if (!scroll)
        (void)gw_lines(cv, f->ui, w->q_text, r.x + 24.0f, r.y + 28.0f + tt, pw - 48.0f, GW_DIM, 1);
    else {
        struct nk_rect view = nk_rect(r.x + 24.0f, r.y + 28.0f + tt, pw - 36.0f, most);
        float page = most - 2.0f * (f->ui->height + 5.0f), end = th - most;
        if (nk_input_is_key_pressed(in, NK_KEY_SCROLL_UP))
            w->q_y = (float)w->q_y > page ? (nk_uint)((float)w->q_y - page) : 0;
        if (nk_input_is_key_pressed(in, NK_KEY_SCROLL_DOWN))
            w->q_y = (nk_uint)((float)w->q_y + page < end ? (float)w->q_y + page : end);
        ctx->input.keyboard.keys[NK_KEY_SCROLL_UP].clicked = ctx->input.keyboard.keys[NK_KEY_SCROLL_DOWN].clicked = 0; /* not twice */
        ctx->input.keyboard.keys[NK_KEY_SCROLL_UP].down = ctx->input.keyboard.keys[NK_KEY_SCROLL_DOWN].down = nk_false;
        gw_at(ctx, view);
        gw_push_bg(ctx, GW_CARD);
        nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(0, 0));
        if (nk_group_scrolled_offset_begin(ctx, &w->q_x, &w->q_y, "sbx-question", 0)) {
            struct nk_vec2 o;
            nk_layout_space_begin(ctx, NK_STATIC, th, INT_MAX);
            o = nk_layout_space_to_screen(ctx, nk_vec2(0, 0));
            (void)gw_lines(nk_window_get_canvas(ctx), f->ui, w->q_text, o.x, o.y, pw - 66.0f, GW_DIM, 1);
            nk_layout_space_end(ctx);
            nk_group_end(ctx);
        }
        nk_style_pop_vec2(ctx);
        gw_pop_bg(ctx);
        nk_stroke_line(cv, r.x + 24.0f, view.y + most + 6.0f, r.x + pw - 24.0f, view.y + most + 6.0f, 1.0f, GW_LINE);
    }
    for (i = 0; i < w->q_n; i++) { /* the first, which Enter takes, at the right, or on top */
        struct nk_rect at = nk_rect(r.x + 24.0f + (each + 6.0f) * (float)(w->q_n - 1 - i), r.y + ph - 24.0f - GW_ROW, each, GW_ROW);
        int b;
        if (!one)
            at = nk_rect(r.x + 24.0f, r.y + ph - 24.0f - GW_ROW - (GW_ROW + 6.0f) * (float)(w->q_n - 1 - i), inner, GW_ROW);
        gw_at(ctx, at);
        b = i == w->q_danger ? gw_button_danger(ctx, w->q_answer[i])
            : i == 0 ? gw_button_primary(ctx, w->q_answer[i], 1) : gw_button(ctx, w->q_answer[i], 1);
        if (b && ripe)
            hit = i;
    }
    if (chord == GK_ESC)
        hit = -1;
    else if (ripe && nk_input_is_key_pressed(in, NK_KEY_ENTER))
        hit = 0;
    if (hit > -2)
        answer(w, hit);
}

void sbw_key(const char *key, char *out, size_t cap)
{
#ifdef __APPLE__
    gm_str s;
    gm_str_init(&s, out, cap);
    while (*key != '\0') {
        int ctrl = strncmp(key, "Ctrl+", 5) == 0;
        if (ctrl)
            gm_str_puts(&s, "Cmd+");
        else
            gm_str_putc(&s, *key);
        key += ctrl ? 5 : 1;
    }
#else
    gw_copy(out, cap, key);
#endif
}

static void help_line(struct nk_command_buffer *cv, const gui_fonts *f, float x, float y, float w, const text_ref h[2])
{
    const char *what = text_get(text_lang_now, h[1]);
    char z[320];
    float kw = 118.0f;
    sbw_key(text_get(text_lang_now, h[0]), z, sizeof z);
    gw_text(cv, x, y, z, f->mono, GW_TEXT);
    if (gw_text_w(f->mono, z) + 10.0f > kw)
        kw = gw_text_w(f->mono, z) + 10.0f;
    gw_fit(f->ui, what, w - kw, z, sizeof z);
    gw_text(cv, x + kw, y - 1.0f, z, f->ui, GW_DIM);
}

static void draw_help(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height, int chord, int ripe)
{
    static const text_ref own[] = {TR(gui_sweatbox_key_ctrl_1_2_3), TR(gui_sweatbox_help_tabs), TR(gui_sweatbox_key_ctrl_o), TR(gui_sweatbox_help_open),
                                   TR(gui_sweatbox_key_f1), TR(gui_sweatbox_help_help), TR(gui_sweatbox_key_esc), TR(gui_sweatbox_help_esc)};
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const text_ref *h = tabs[w->tab]->help;
    int n = 0, i, cols, per, total;
    float pw, ph, x, y, cw;
    struct nk_rect r;
    while (h != NULL && h[n] != NULL)
        n += 2;
    total = n / 2 + 5;
    cols = width >= 1100.0f && total > 12 ? 2 : 1;
    per = (total + cols - 1) / cols;
    pw = cols == 1 ? 620.0f : 1080.0f;
    pw = width - 40.0f < pw ? width - 40.0f : pw;
    ph = 84.0f + 24.0f * (float)per;
    ph = ph > height - 24.0f ? height - 24.0f : ph;
    r = nk_rect((float)(int)((width - pw) / 2.0f), (float)(int)((height - ph) / 2.0f), pw, ph);
    cw = (pw - 48.0f) / (float)cols;
    nk_fill_rect(cv, r, 10.0f, GW_CARD);
    nk_stroke_rect(cv, r, 10.0f, 1.0f, GW_LINE);
    gw_text(cv, r.x + 24.0f, r.y + 18.0f, T(gui_sweatbox_help_title), f->title, GW_TEXT);
    x = r.x + 24.0f;
    y = r.y + 58.0f;
    for (i = 0; i < total; i++) {
        if (i > 0 && i % per == 0) {
            x += cw;
            y = r.y + 58.0f;
        }
        if (y + 20.0f < r.y + ph) {
            if (i < 4)
                help_line(cv, f, x, y, cw - 16.0f, own + 2 * i);
            else if (i > 4)
                help_line(cv, f, x, y, cw - 16.0f, h + 2 * (i - 5));
        }
        y += 24.0f;
    }
    if (chord != 0 || (ripe && (nk_input_is_mouse_pressed(&ctx->input, NK_BUTTON_LEFT) ||
                                nk_input_is_key_pressed(&ctx->input, NK_KEY_ENTER))))
        w->help = 0;
}

void sbw_draw(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height, float scale, double now,
              int chord, int mods)
{
    static const nk_flags flags = (nk_flags)NK_WINDOW_NO_SCROLLBAR | (nk_flags)NK_WINDOW_BACKGROUND;
    struct nk_rect all = nk_rect(0, 0, width, height);
    int was = sbw_modal(w), tab_chord = 0, tab, waits;
    gw_mute m, under;
    m.used = under.used = 0;
    w->now = now;
    w->net_ms = w->l.c != NULL ? w->l.net_ms : w->net_ms + (uint32_t)(uint64_t)((now - w->net_at) * 1000.0); /* it goes on */
    w->net_at = now;
    if (w->seen_gen != sbxc_get(w->x)->gen)
        w->seen_gen = sbxc_get(w->x)->gen;
    if (!was) { /* the window's own shortcuts; the rest are the tab's */
        if (chord == GK_F1)
            sbw_help(w);
        else if ((mods & GK_MOD_CMD) && chord >= '1' && chord < '1' + SBW_TABS)
            sbw_editor(w, chord - '1');
        else if ((mods & GK_MOD_CMD) && chord == 'O')
            open_any(w);
        else
            tab_chord = chord;
    }
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 0));
    gw_push_bg(ctx, GW_BG);
    if (nk_begin(ctx, "sbx", all, flags)) {
        sbw_frame fr;
        struct nk_window *me = ctx->current;
        nk_layout_space_begin(ctx, NK_STATIC, height, INT_MAX);
        nk_style_pop_vec2(ctx); /* what is inside has the usual spacing */
        if (was)
            gw_mute_begin(ctx, &m, 1);
        press(w, ctx);
        tab = w->tab;
        fr.row = bar(w, ctx, f, width);
        if (w->tab != tab) { /* that one's row, and the click is done */
            ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked = 0;
            fr.row = bar(w, ctx, f, width);
        }
        if (!tabs[w->tab]->bare)
            status(w, ctx, f, width, height);
        fr.w = w;
        fr.ctx = ctx;
        fr.area = nk_rect(0, BAR_H, width, height - BAR_H - (tabs[w->tab]->bare ? 0.0f : STATUS_H));
        fr.f = f;
        fr.scale = scale;
        fr.now = now;
        fr.net_ms = w->net_ms;
        fr.chord = tab_chord;
        fr.mods = tab_chord ? mods : 0;
        fr.typing = w->focused;
        fr.live = !was;
        fields_begin(w, me);
        waits = loads(w) && now - w->loads_at >= LOADS_S;
        if (waits && gw_in_rect(loads_at(fr.area), ctx->input.mouse.pos.x, ctx->input.mouse.pos.y))
            gw_mute_begin(ctx, &under, 0); /* the card is over the rest */
        tabs[w->tab]->frame(w->t[w->tab], &fr);
        gw_mute_end(ctx, &under);
        if (waits) {
            draw_loads(w, ctx, f, loads_at(fr.area));
            nk_push_scissor(nk_window_get_canvas(ctx), all);
        }
        fields_end(w, me);
        dot_tip(w, ctx, f, width, height);
        gw_mute_end(ctx, &m);
        nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 0));
        nk_layout_space_end(ctx);
    }
    nk_end(ctx);
    gw_pop_bg(ctx);
    if (sbw_modal(w)) { /* above everything, and all input is its own */
        int ripe;
        if (w->modal_at < 0.0) {
            w->modal_at = now;
            gw_mute_begin(ctx, &m, 1); /* what opened it is not for it */
            chord = 0;
        }
        ripe = now - w->modal_at >= FRESH_S;
        gw_push_bg(ctx, nk_rgba(6, 8, 11, 150));
        nk_style_push_color(ctx, &ctx->style.window.border_color, nk_rgba(0, 0, 0, 0));
        if (nk_begin(ctx, "sbx-modal", all, NK_WINDOW_NO_SCROLLBAR)) {
            nk_layout_space_begin(ctx, NK_STATIC, height, INT_MAX);
            nk_style_pop_color(ctx);
            nk_style_push_color(ctx, &ctx->style.window.border_color, GW_LINE);
            if (w->asking)
                draw_question(w, ctx, f, width, height, chord, ripe);
            else if (filebox_is_open(w->fb)) {
                filebox_draw(w->fb, ctx, all, f, chord, now);
                if (!filebox_is_open(w->fb))
                    sbw_conf_set(w, "dir", filebox_dir(w->fb));
            } else
                draw_help(w, ctx, f, width, height, chord, ripe);
            nk_layout_space_end(ctx);
        }
        nk_end(ctx);
        nk_style_pop_color(ctx);
        gw_pop_bg(ctx);
        gw_mute_end(ctx, &m);
    }
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
}
