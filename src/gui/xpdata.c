/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airport data (xpdata.h). The thread gets its orders and leaves its
 * results in struct xpd under the mutex, each with the number of the order: the
 * window counts orders, so that an answer to an old one is known and thrown
 * away, and the thread sees that nobody waits for what it is doing. */
#include "gui/xpdata.h"

#include <stdlib.h>
#include <string.h>

#include "gui/model.h" /* on Windows its sockets have to come before core/thread.h */
#include "core/text.h"
#include "core/thread.h"
#include "gui/fetch.h"
#include "gui/platform.h"
#include "gui/widgets.h"
#include "text/gui.h"

#define PIECE ((size_t)1 << 20)
#define AIRPORT_MAX ((uint64_t)64 << 20) /* the text of one airport */
#define LIST_MAX ((size_t)64 << 20)      /* the list kept */
#define LIST_NAME "xplane-airports.index"

typedef struct {
    unsigned no;
    char path[FL_PATH];
} open_order;

typedef struct {
    unsigned no;
    char path[FL_PATH];
    char id[8];
    uint64_t off, len, file_size;
    int64_t file_time;
    aptdat_options how;
} pick_order;

struct xpd {
    /* the window's */
    char dir[FL_PATH], path[FL_PATH], why[XPD_WHY];
    int state, percent;
    aptdat_index *index;
    uint64_t file_size;
    int64_t file_time;
    xpd_result *made;
    unsigned picked, gen; /* the number of the last pick that was answered */
    unsigned list;
    thread_t thread;
    int started;
    /* under the mutex */
    mutex_t m;
    cond_t c;
    int quit;
    open_order open;     /* the newest orders; one is done when `opened`, `made_no` has its number */
    pick_order pick;
    unsigned opened, made_no;
    uint64_t fed, all;
    aptdat_index *got;   /* the answer to order `opened`, NULL: got_why */
    uint64_t got_size;
    int64_t got_time;
    char got_why[XPD_WHY];
    xpd_result *got_made;
    int stale;           /* the file is not the one that was listed */
};

/* ---- where it may be ---------------------------------------------------------------------- */

static const char *const IN_XPLANE[] = {
    "Global Scenery/Global Airports/Earth nav data/apt.dat",                 /* 12 */
    "Custom Scenery/Global Airports/Earth nav data/apt.dat",                 /* 11 */
    "Resources/default scenery/default apt dat/Earth nav data/apt.dat",      /* 10 */
};

typedef struct {
    void (*fn)(void *ud, const char *path);
    void *ud;
    char seen[12][FL_PATH];
    int n;
} finder;

/* The apt.dat of an X-Plane in this directory, if it is one. */
static void look_in(void *ud, const char *root)
{
    finder *f = ud;
    size_t i;
    int k, win = plat_is_windows();
    for (i = 0; i < sizeof IN_XPLANE / sizeof IN_XPLANE[0]; i++) {
        char path[FL_PATH];
        uint64_t size = 0;
        if (!fl_absolute(root, win) || fl_join(root, IN_XPLANE[i], win, path, sizeof path) != 0 || !plat_exists(path, &size) || size == 0)
            continue;
        for (k = 0; k < f->n && strcmp(f->seen[k], path) != 0; k++)
            ;
        if (k == f->n && f->n < (int)(sizeof f->seen / sizeof f->seen[0])) {
            gw_copy(f->seen[f->n++], FL_PATH, path);
            f->fn(f->ud, path);
        }
        return; /* the newer one of an X-Plane is the one it uses */
    }
}

/* Where the installer writes down what it installed: a directory on each line,
 * also of those that are gone by now. */
static void look_in_list(const char *file, void (*fn)(void *ud, const char *root), void *ud)
{
    buf b;
    size_t i = 0;
    buf_init(&b, 65536);
    if (gft_read(file, 65536, &b) == 0)
        while (i < b.len) {
            char root[FL_PATH];
            size_t n = 0;
            for (; i < b.len && b.p[i] != '\n' && b.p[i] != '\r'; i++)
                if (n + 1u < sizeof root)
                    root[n++] = (char)b.p[i];
            root[n] = '\0';
            i++;
            if (n > 0)
                fn(ud, root);
        }
    buf_free(&b);
}

void xpd_find(void (*fn)(void *ud, const char *path), void *ud)
{
    finder *f = calloc(1, sizeof *f);
    if (f == NULL)
        return;
    f->fn = fn;
    f->ud = ud;
    xpd_places(look_in, f);
    free(f);
}

void xpd_places(void (*fn)(void *ud, const char *root), void *ud)
{
    static const struct {
        const char *env, *in;
        int list;
    } AT[] = {
        {"HOME", "Library/Preferences/x-plane_install_12.txt", 1}, {"HOME", ".x-plane/x-plane_install_12.txt", 1},
        {"LOCALAPPDATA", "x-plane_install_12.txt", 1},
        {"HOME", "X-Plane 12", 0}, {"HOME", "Desktop/X-Plane 12", 0}, {"HOME", "Applications/X-Plane 12", 0},
        {"HOME", "Library/Application Support/Steam/steamapps/common/X-Plane 12", 0},
        {"HOME", ".steam/steam/steamapps/common/X-Plane 12", 0}, {"HOME", ".local/share/Steam/steamapps/common/X-Plane 12", 0},
        {"USERPROFILE", "Desktop/X-Plane 12", 0}, {"USERPROFILE", "X-Plane 12", 0},
        {"ProgramFiles(x86)", "Steam/steamapps/common/X-Plane 12", 0},
        {"HOME", "Library/Preferences/x-plane_install_11.txt", 1}, {"HOME", ".x-plane/x-plane_install_11.txt", 1},
        {"LOCALAPPDATA", "x-plane_install_11.txt", 1},
    };
    char base[FL_PATH], path[FL_PATH];
    size_t i;
    int win = plat_is_windows();
    for (i = 0; i < sizeof AT / sizeof AT[0]; i++) {
        if (plat_env(AT[i].env, base, sizeof base) != 0 || !fl_absolute(base, win) || fl_join(base, AT[i].in, win, path, sizeof path) != 0)
            continue;
        if (AT[i].list)
            look_in_list(path, fn, ud);
        else
            fn(ud, path);
    }
    if (plat_reg_string("Software\\Valve\\Steam", "SteamPath", base, sizeof base) == 0 &&
        fl_join(base, "steamapps/common/X-Plane 12", win, path, sizeof path) == 0)
        fn(ud, path);
}

/* ---- the thread ----------------------------------------------------------------------------- */

typedef struct {
    const char *leaf;
    uint64_t size;
    int64_t time;
    int found;
} stat_of;

static void stat_one(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    stat_of *s = ud;
    if (is_dir || strcmp(name, s->leaf) != 0)
        return;
    s->size = size;
    s->time = mtime;
    s->found = 1;
}

int xpd_look_at(const char *path, uint64_t *size, int64_t *time)
{
    char dir[FL_PATH];
    stat_of s;
    int win = plat_is_windows();
    memset(&s, 0, sizeof s);
    s.leaf = fl_leaf(path, win);
    if (fl_parent(path, win, dir, sizeof dir) != 0 || plat_list(dir, stat_one, &s) != 0 || !s.found)
        return -1;
    *size = s.size;
    *time = s.time;
    return 0;
}

static aptdat_index *load_list(const char *name, uint64_t size, int64_t time)
{
    buf b;
    aptdat_index *x = NULL;
    if (name[0] == '\0')
        return NULL;
    buf_init(&b, LIST_MAX);
    if (gft_read(name, LIST_MAX, &b) == 0)
        x = aptdat_index_load(buf_slice(&b), size, time);
    buf_free(&b);
    return x;
}

/* If that does not work, it is listed again the next time: nothing to say. */
static void save_list(const char *name, const aptdat_index *l, uint64_t size, int64_t time)
{
    char tmp[FL_PATH + 8];
    FILE *f = NULL;
    buf b;
    gm_str s;
    if (name[0] == '\0')
        return;
    gm_str_init(&s, tmp, sizeof tmp);
    gm_str_puts(&s, name);
    gm_str_puts(&s, ".tmp");
    buf_init(&b, LIST_MAX);
    if (aptdat_index_save(l, size, time, &b) == 0 && !b.err && (f = plat_fopen(tmp, "wb")) != NULL) {
        int bad = fwrite(b.p, 1, b.len, f) != b.len;
        bad = file_sync(f) != 0 || bad;
        bad = fclose(f) != 0 || bad;
        if (bad || file_replace(tmp, name) != 0)
            (void)plat_remove(tmp);
    }
    buf_free(&b);
}

/* The airports of a file. NULL with why, or with why empty: nobody wants them any more. */
static aptdat_index *list_file(xpd *x, const open_order *o, uint64_t *size, int64_t *time, char why[XPD_WHY])
{
    char name[FL_PATH];
    aptdat_index *l;
    FILE *f;
    char *p;
    size_t n;
    int bad = 0, stop = 0;
    why[0] = name[0] = '\0';
    if (xpd_look_at(o->path, size, time) != 0) {
        gw_copy(why, XPD_WHY, T(gui_xplane_why_gone));
        return NULL;
    }
    if (x->dir[0] && fl_join(x->dir, LIST_NAME, plat_is_windows(), name, sizeof name) != 0)
        name[0] = '\0';
    if ((l = load_list(name, *size, *time)) != NULL)
        return l;
    l = aptdat_index_new();
    p = malloc(PIECE);
    f = plat_fopen(o->path, "rb");
    if (l == NULL || p == NULL)
        gw_copy(why, XPD_WHY, T(gui_xplane_why_no_memory));
    else if (f == NULL)
        gw_copy(why, XPD_WHY, T(gui_xplane_why_not_opened));
    while (why[0] == '\0' && !stop && !bad && (n = fread(p, 1, PIECE, f)) > 0) {
        bad = aptdat_index_feed(l, p, n) != 0;
        mutex_lock(&x->m);
        x->fed = aptdat_index_fed(l);
        x->all = *size;
        stop = x->quit || x->open.no != o->no;
        mutex_unlock(&x->m);
    }
    if (why[0] == '\0' && !stop) {
        if (bad)
            gw_copy(why, XPD_WHY, T(gui_xplane_why_no_memory));
        else if (ferror(f))
            gw_copy(why, XPD_WHY, T(gui_xplane_why_not_to_end));
        else if (aptdat_index_done(l) != 0 || aptdat_index_count(l) == 0)
            gw_copy(why, XPD_WHY, T(gui_xplane_why_not_apt_dat));
    }
    if (f != NULL)
        fclose(f);
    free(p);
    if (why[0] || stop) {
        aptdat_index_free(l);
        return NULL;
    }
    save_list(name, l, *size, *time);
    return l;
}

static void result_free(xpd_result *r)
{
    if (r == NULL)
        return;
    aptdat_free(&r->raw);
    sbx_apt_free(&r->apt);
    sbx_issues_free(&r->notes);
    free(r);
}

/* One airport of it. NULL: no memory. */
static xpd_result *read_airport(const pick_order *o, int *stale)
{
    xpd_result *r = calloc(1, sizeof *r);
    uint64_t size = 0;
    int64_t time = 0;
    FILE *f = NULL;
    char *p = NULL;
    *stale = 0;
    if (r == NULL)
        return NULL;
    sbx_apt_init(&r->apt);
    sbx_issues_init(&r->notes);
    r->how = o->how;
    if (xpd_look_at(o->path, &size, &time) != 0)
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_gone));
    else if (size != o->file_size || time != o->file_time) {
        *stale = 1;
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_changed));
    } else if (o->len == 0 || o->len > AIRPORT_MAX || o->off > (uint64_t)2147483647 || (p = malloc((size_t)o->len)) == NULL)
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_too_much));
    else if ((f = plat_fopen(o->path, "rb")) == NULL || fseek(f, (long)o->off, SEEK_SET) != 0 || fread(p, 1, (size_t)o->len, f) != (size_t)o->len)
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_not_read));
    else if (aptdat_parse(slice_make(p, (size_t)o->len), &r->raw) != 0 || strcmp(r->raw.info.id, o->id) != 0)
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_airport_not_read));
    else if (aptdat_convert(&r->raw, &o->how, &r->apt, &r->notes) != 0)
        gw_copy(r->why, sizeof r->why, T(gui_xplane_why_airport_empty));
    else
        r->ok = 1;
    r->have_raw = strcmp(r->raw.info.id, o->id) == 0 && r->raw.nring + r->raw.nramp + r->raw.nsign + r->raw.nedge + r->raw.nrw > 0;
    if (f != NULL)
        fclose(f);
    free(p);
    return r;
}

static void work(void *arg)
{
    xpd *x = arg;
    open_order *o = malloc(sizeof *o);
    pick_order *p = malloc(sizeof *p);
    mutex_lock(&x->m);
    while (!x->quit) {
        if (o == NULL || p == NULL || (x->open.no == x->opened && x->pick.no == x->made_no)) {
            cond_wait(&x->c, &x->m);
            continue;
        }
        if (x->open.no != x->opened) {
            char why[XPD_WHY];
            uint64_t size = 0;
            int64_t time = 0;
            aptdat_index *l;
            *o = x->open;
            x->fed = x->all = 0;
            mutex_unlock(&x->m);
            l = o->path[0] ? list_file(x, o, &size, &time, why) : NULL;
            mutex_lock(&x->m);
            aptdat_index_free(x->got); /* one that was not fetched */
            x->got = l;
            x->got_size = size;
            x->got_time = time;
            gw_copy(x->got_why, sizeof x->got_why, o->path[0] ? why : "");
            x->opened = o->no;
        } else {
            xpd_result *r;
            int stale;
            *p = x->pick;
            mutex_unlock(&x->m);
            r = read_airport(p, &stale);
            mutex_lock(&x->m);
            result_free(x->got_made);
            x->got_made = r;
            x->stale |= stale;
            x->made_no = p->no;
        }
    }
    mutex_unlock(&x->m);
    free(o);
    free(p);
}

/* ---- the window's side ------------------------------------------------------------------------ */

xpd *xpd_new(const char *dir)
{
    xpd *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    gw_copy(x->dir, sizeof x->dir, dir);
    mutex_init(&x->m);
    cond_init(&x->c);
    return x;
}

void xpd_free(xpd *x)
{
    if (x == NULL)
        return;
    if (x->started) {
        mutex_lock(&x->m);
        x->quit = 1;
        cond_signal(&x->c);
        mutex_unlock(&x->m);
        thread_join(x->thread);
    }
    aptdat_index_free(x->index);
    aptdat_index_free(x->got);
    result_free(x->made);
    result_free(x->got_made);
    cond_destroy(&x->c);
    mutex_destroy(&x->m);
    free(x);
}

static int begin_work(xpd *x)
{
    if (!x->started)
        x->started = thread_start(&x->thread, work, x) == 0;
    return x->started ? 0 : -1;
}

/* Nothing that was made of the file before counts any more. */
static void forget(xpd *x)
{
    aptdat_index_free(x->index);
    x->index = NULL;
    x->list++;
    x->percent = 0;
    x->picked = x->pick.no; /* the window alone writes pick.no */
}

void xpd_open(xpd *x, const char *path)
{
    char copy[FL_PATH];
    gw_copy(copy, sizeof copy, path); /* it can be x->path */
    forget(x);
    gw_copy(x->path, sizeof x->path, copy);
    x->why[0] = '\0';
    if (begin_work(x) != 0) {
        x->state = XPD_FAILED;
        gw_copy(x->why, sizeof x->why, T(gui_xplane_why_no_memory));
        return;
    }
    x->state = XPD_LISTING;
    mutex_lock(&x->m);
    x->open.no++;
    gw_copy(x->open.path, sizeof x->open.path, copy);
    x->stale = 0;
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

void xpd_stop(xpd *x)
{
    if (x->state != XPD_LISTING)
        return;
    x->state = XPD_NONE;
    mutex_lock(&x->m);
    x->open.no++; /* the thread sees that by the next piece */
    x->open.path[0] = '\0';
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

void xpd_pick(xpd *x, const aptdat_entry *e, const aptdat_options *o)
{
    pick_order *q = &x->pick;
    if (x->state != XPD_READY || !x->started)
        return;
    mutex_lock(&x->m);
    q->no++;
    gw_copy(q->path, sizeof q->path, x->path);
    memcpy(q->id, e->id, sizeof q->id);
    q->off = e->off;
    q->len = e->len;
    q->file_size = x->file_size;
    q->file_time = x->file_time;
    q->how = *o;
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

int xpd_poll(xpd *x)
{
    int changed = 0, stale = 0, percent;
    if (!x->started)
        return 0;
    mutex_lock(&x->m);
    if (x->state == XPD_LISTING) {
        percent = x->all > 0 ? (int)(x->fed * 100u / x->all) : 0;
        changed = percent != x->percent;
        x->percent = percent;
        if (x->opened == x->open.no) {
            x->index = x->got;
            x->got = NULL;
            x->file_size = x->got_size;
            x->file_time = x->got_time;
            x->state = x->index != NULL ? XPD_READY : XPD_FAILED;
            gw_copy(x->why, sizeof x->why, x->got_why);
            changed = 1;
        }
    }
    if (x->made_no == x->pick.no && x->picked != x->pick.no) {
        x->picked = x->pick.no;
        result_free(x->made);
        x->made = x->got_made;
        x->got_made = NULL;
        if (x->made != NULL)
            x->made->gen = ++x->gen;
        changed = 1;
    }
    stale = changed && x->stale && x->state == XPD_READY;
    mutex_unlock(&x->m);
    if (stale)
        xpd_open(x, x->path);
    return changed;
}

int xpd_state(const xpd *x) { return x->state; }
int xpd_percent(const xpd *x) { return x->percent; }
const char *xpd_path(const xpd *x) { return x->path; }
const char *xpd_why(const xpd *x) { return x->why; }
const aptdat_index *xpd_index(const xpd *x) { return x->state == XPD_READY ? x->index : NULL; }
unsigned xpd_list(const xpd *x) { return x->list; }
int xpd_busy(const xpd *x) { return x->picked != x->pick.no; }
const xpd_result *xpd_made(const xpd *x) { return x->made; }

int xpd_take(xpd *x, sbx_apt *apt, aptdat_airport *raw)
{
    if (x->made == NULL || (apt != NULL && !x->made->ok) || (raw != NULL && !x->made->have_raw))
        return -1;
    if (apt != NULL) {
        *apt = x->made->apt;
        sbx_apt_init(&x->made->apt);
    }
    if (raw != NULL) {
        *raw = x->made->raw;
        memset(&x->made->raw, 0, sizeof x->made->raw);
    }
    result_free(x->made);
    x->made = NULL;
    return 0;
}

/* {@L} and the like are colours, {^l} arrows, {safety} pictures, {@@} the back begins; _ is a blank, | a line. */
void xpd_sign_text(const char *raw, char *out, size_t cap)
{
    size_t n = 0;
    int gap = 0;
    while (*raw) {
        char c = *raw++;
        if (c == '{') {
            for (gap = 1; *raw && *raw != '}'; raw++)
                if (raw[0] == '@' && raw[1] == '@')
                    goto done;
            raw += *raw == '}';
            continue;
        }
        if (c == '_' || c == '|' || c == ' ') {
            gap = 1;
            continue;
        }
        if (n + 2u >= cap)
            break;
        if (gap && n > 0)
            out[n++] = ' ';
        gap = 0;
        out[n++] = c == '*' ? '.' : c;
    }
done:
    if (cap > 0)
        out[n] = '\0';
}
