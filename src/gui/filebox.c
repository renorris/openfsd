/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The dialog for opening and saving files: see filebox.h. */
#include "gui/filebox.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gui/edkit.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "text/gui.h"

#define ROW 24.0f
#define PLACES 40

typedef struct {
    char name[40];
    char path[FL_PATH];
} place;

struct filebox {
    int open, save, all, by;
    char title[160], what[80], exts[80], ext[32], mark[60], hint[200];
    int (*rank)(const char *name, int dir);
    int marked;          /* the first row is the right file */
    void (*done)(void *ud, const char *path);
    void *ud;
    char dir[FL_PATH];   /* what is shown; "" the recent files */
    char was[FL_PATH];   /* the directory it was last used in */
    int unread;          /* the directory cannot be read */
    fl_list l;           /* all of it */
    int *row;            /* those shown: indices into l */
    size_t nrow, caprow;
    char text[FL_PATH], text_was[FL_PATH];
    int sel;             /* a row, or -1 */
    int reveal, focus;
    float scroll;
    int ask_over;        /* the name is taken: overwrite? */
    char target[FL_PATH];
    char note[600];
    place pl[PLACES];
    int npl;
    char recent[FILEBOX_RECENT][FL_PATH];
    int nrecent;
    double now, clicked; /* for a double click */
    int clicked_row;
    const char *why, *why_next; /* of the grey button under the mouse, or NULL */
    struct nk_rect why_at;
    double why_since;
};

filebox *filebox_new(void)
{
    filebox *b = calloc(1, sizeof *b);
    if (b != NULL)
        b->sel = b->clicked_row = -1;
    return b;
}

void filebox_free(filebox *b)
{
    if (b == NULL)
        return;
    fl_free(&b->l);
    free(b->row);
    free(b);
}

int filebox_is_open(const filebox *b) { return b->open; }

const char *filebox_recent(const filebox *b, int i) { return i >= 0 && i < b->nrecent ? b->recent[i] : NULL; }
const char *filebox_dir(const filebox *b) { return b->was; }
void filebox_dir_set(filebox *b, const char *dir) { gw_copy(b->was, sizeof b->was, dir); }

void filebox_recent_add(filebox *b, const char *path)
{
    int i, k;
    if (path[0] == '\0' || strlen(path) >= FL_PATH)
        return;
    for (i = 0; i < b->nrecent && strcmp(b->recent[i], path) != 0; i++)
        ;
    if (i == b->nrecent && b->nrecent < FILEBOX_RECENT)
        b->nrecent++;
    if (i >= FILEBOX_RECENT)
        i = FILEBOX_RECENT - 1;
    for (k = i; k > 0; k--)
        memcpy(b->recent[k], b->recent[k - 1], FL_PATH);
    gw_copy(b->recent[0], FL_PATH, path);
}

void filebox_recent_drop(filebox *b, const char *path)
{
    int i;
    for (i = 0; i < b->nrecent && strcmp(b->recent[i], path) != 0; i++)
        ;
    if (i == b->nrecent)
        return;
    b->nrecent--;
    for (; i < b->nrecent; i++)
        memcpy(b->recent[i], b->recent[i + 1], FL_PATH);
}

/* ---- the list ------------------------------------------------------------------------- */

static void on_entry(void *ud, const char *name, int dir, uint64_t size, int64_t mtime)
{
    filebox *b = ud;
    (void)fl_add(&b->l, name, dir, size, mtime);
}

static void on_place(void *ud, const char *name, const char *path)
{
    filebox *b = ud;
    if (b->npl < PLACES && strlen(path) < FL_PATH) {
        gw_copy(b->pl[b->npl].name, sizeof b->pl[0].name, name);
        gw_copy(b->pl[b->npl++].path, FL_PATH, path);
    }
}

/* What of the list is shown: the kind of file asked for, and what was typed. */
static void narrow(filebox *b, const char *keep)
{
    size_t i, dirs = fl_dir_part(b->text, plat_is_windows()), best = 0;
    int most = 0;
    const char *typed = b->save ? "" : b->text + dirs;
    if (b->caprow < b->l.n) {
        int *r = realloc(b->row, b->l.n * sizeof *r);
        if (r == NULL)
            return;
        b->row = r;
        b->caprow = b->l.n;
    }
    b->nrow = 0;
    b->sel = -1;
    b->marked = 0;
    for (i = 0; i < b->l.n; i++) {
        const fl_entry *e = &b->l.v[i];
        int rank;
        if ((!e->dir && !b->all && fl_ext(e->name, b->exts) == 0) || !fl_has(e->name, typed))
            continue;
        rank = b->rank != NULL ? b->rank(e->name, e->dir) : 0;
        if (rank > most) {
            most = rank;
            best = b->nrow;
        }
        b->row[b->nrow++] = (int)i;
    }
    if (most > 0) { /* to the top */
        int first = b->row[best];
        memmove(b->row + 1, b->row, best * sizeof *b->row);
        b->row[0] = first;
        b->marked = 1;
        b->sel = typed[0] == '\0' ? 0 : -1;
    }
    for (i = 0; keep != NULL && i < b->nrow; i++)
        if (strcmp(keep, b->l.v[b->row[i]].name) == 0)
            b->sel = (int)i;
    if (b->sel < 0 && !b->save && b->nrow > 0 && typed[0] != '\0') {
        most = -1;
        for (i = 0; i < b->nrow; i++) { /* the name that is nearest; a file rather than a directory: that is what is looked for */
            const fl_entry *e = &b->l.v[b->row[i]];
            int how = 2 * fl_fit(e->name, typed, b->exts) + !e->dir;
            if (how > most) {
                most = how;
                b->sel = (int)i;
            }
        }
    }
    b->reveal = 1;
}

static void go(filebox *b, const char *dir, const char *select)
{
    char to[FL_PATH], keep[FL_PATH];
    gw_copy(to, sizeof to, dir); /* dir may be one of b's own, and select a name of the list that goes */
    gw_copy(keep, sizeof keep, select != NULL ? select : "");
    fl_free(&b->l);
    b->unread = 0;
    gw_copy(b->dir, sizeof b->dir, to);
    b->scroll = 0.0f;
    b->note[0] = '\0';
    if (b->dir[0] == '\0') {
        int i;
        for (i = 0; i < b->nrecent; i++)
            (void)fl_add(&b->l, fl_leaf(b->recent[i], plat_is_windows()), 0, 0, -(int64_t)i);
        fl_sort(&b->l, FL_BY_TIME);
    } else {
        b->unread = plat_list(b->dir, on_entry, b) != 0;
        fl_sort(&b->l, b->by);
    }
    narrow(b, keep[0] ? keep : NULL);
}

static void none(void *ud, const char *name, int dir, uint64_t size, int64_t mtime)
{
    (void)ud, (void)name, (void)dir, (void)size, (void)mtime;
}

static int is_dir(const char *path) { return plat_list(path, none, NULL) == 0; }

void filebox_open(filebox *b, const filebox_ask *a)
{
    const char *start;
    char up[FL_PATH];
    b->open = 1;
    b->save = a->save;
    b->all = 0;
    gw_copy(b->title, sizeof b->title, a->title);
    gw_copy(b->what, sizeof b->what, a->what);
    gw_copy(b->exts, sizeof b->exts, a->exts);
    gw_copy(b->ext, sizeof b->ext, a->ext != NULL ? a->ext : "");
    gw_copy(b->mark, sizeof b->mark, a->mark != NULL ? a->mark : "");
    gw_copy(b->hint, sizeof b->hint, a->hint != NULL ? a->hint : "");
    b->rank = a->save ? NULL : a->rank;
    b->done = a->done;
    b->ud = a->ud;
    b->text[0] = b->text_was[0] = b->note[0] = '\0';
    b->ask_over = 0;
    b->clicked_row = -1;
    if (a->save && a->name != NULL && fl_with_ext(a->name, b->exts, b->ext, b->text, sizeof b->text) != 0)
        b->text[0] = '\0';
    gw_copy(b->text_was, sizeof b->text_was, b->text);
    b->npl = 0;
    if (!b->save && b->nrecent > 0)
        on_place(b, T(gui_files_recent), "");
    plat_places(on_place, b);
    start = a->dir != NULL && a->dir[0] && is_dir(a->dir) ? a->dir : b->was;
    if (start[0] == '\0' || !is_dir(start)) {
        int i;
        start = "";
        for (i = 0; i < b->npl && start[0] == '\0'; i++)
            start = b->pl[i].path;
        if (start[0] == '\0')
            start = plat_is_windows() ? "C:\\" : "/";
    }
    if (fl_join(start, "", plat_is_windows(), up, sizeof up) != 0)
        gw_copy(up, sizeof up, start);
    go(b, up, NULL);
    b->focus = 2;
}

static void finish(filebox *b, const char *path)
{
    void (*done)(void *, const char *) = b->done;
    char p[FL_PATH];
    if (path != NULL) {
        gw_copy(p, sizeof p, path);
        if (fl_parent(p, plat_is_windows(), b->was, sizeof b->was) != 0)
            b->was[0] = '\0';
    }
    b->open = 0;
    b->done = NULL;
    fl_free(&b->l);
    b->nrow = 0;
    if (done != NULL)
        done(b->ud, path != NULL ? p : NULL); /* it may open the next dialog */
}

void filebox_cancel(filebox *b)
{
    if (b->open)
        finish(b, NULL);
}

static void set_text(filebox *b, const char *z)
{
    gw_copy(b->text, sizeof b->text, z);
    gw_copy(b->text_was, sizeof b->text_was, z);
    b->focus = 1;
}

/* The path of a row: 0 or -1. */
static int row_path(const filebox *b, int row, char *out)
{
    const fl_entry *e = &b->l.v[b->row[row]];
    if (b->dir[0] == '\0') {
        const char *r = filebox_recent(b, (int)-e->mtime);
        if (r == NULL)
            return -1;
        gw_copy(out, FL_PATH, r);
        return 0;
    }
    return fl_join(b->dir, e->name, plat_is_windows(), out, FL_PATH);
}

static void say(filebox *b, const char *fmt, ...) TEXT_PRINTF(2, 3);
static void say(filebox *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(b->note, sizeof b->note, fmt, ap);
    va_end(ap);
}

/* Enter, or the button: what the field and the list say. */
static void take_it(filebox *b)
{
    char p[FL_PATH], q[FL_PATH];
    int win = plat_is_windows();
    size_t dirs = fl_dir_part(b->text, win);
    b->note[0] = '\0';
    if (b->sel >= 0 && (!b->save || b->l.v[b->row[b->sel]].dir) && dirs == 0) {
        if (row_path(b, b->sel, p) != 0)
            return;
        if (b->l.v[b->row[b->sel]].dir) {
            if (!b->save)
                set_text(b, "");
            go(b, p, NULL);
        } else if (!plat_exists(p, NULL))
            say(b, T(gui_files_gone), p);
        else
            finish(b, p);
        return;
    }
    if (b->text[0] == '\0') {
        say(b, "%s", b->save ? T(gui_files_need_name) : T(gui_files_need_file));
        return;
    }
    if (b->text[0] == '~' && (b->text[1] == '\0' || fl_is_sep(b->text[1], win)) && b->npl > 0) {
        char home[FL_PATH]; /* as in a shell */
        if (plat_home(home, sizeof home) != 0 || fl_join(home, b->text[1] ? b->text + 2 : "", win, p, sizeof p) != 0)
            return;
    } else if (fl_join(b->dir[0] ? b->dir : b->was, b->text, win, p, sizeof p) != 0) {
        say(b, "%s", T(gui_files_too_long));
        return;
    }
    if (is_dir(p)) {
        set_text(b, "");
        go(b, p, NULL);
        return;
    }
    if (!b->save) {
        if (plat_exists(p, NULL))
            finish(b, p);
        else
            say(b, T(gui_files_no_file), p);
        return;
    }
    if (!fl_name_ok(fl_leaf(p, win))) {
        say(b, "%s", T(gui_files_bad_name));
        return;
    }
    if (fl_with_ext(p, b->exts, b->ext, q, sizeof q) != 0) {
        say(b, "%s", T(gui_files_too_long));
        return;
    }
    if (fl_parent(q, win, p, sizeof p) != 0 || !is_dir(p)) {
        say(b, T(gui_files_no_directory), p);
        return;
    }
    if (plat_exists(q, NULL)) {
        gw_copy(b->target, sizeof b->target, q);
        b->ask_over = 1;
        return;
    }
    finish(b, q);
}

/* Tab: the rest of a directory's or file's name, as far as it is certain. */
static void complete(filebox *b)
{
    char dir[FL_PATH], out[FL_PATH];
    int win = plat_is_windows();
    size_t dirs = fl_dir_part(b->text, win), n = strlen(b->text) - dirs, best = 0, i, k;
    const char *typed = b->text + dirs;
    fl_list l;
    filebox tmp;
    const fl_entry *hit = NULL;
    int hits = 0;
    if (n == 0 || b->dir[0] == '\0')
        return;
    memset(&l, 0, sizeof l);
    memcpy(out, b->text, dirs);
    out[dirs] = '\0';
    if (fl_join(b->dir, out, win, dir, sizeof dir) != 0)
        return;
    memset(&tmp, 0, sizeof tmp);
    if (plat_list(dir, on_entry, &tmp) != 0)
        return;
    l = tmp.l;
    for (i = 0; i < l.n; i++) {
        const fl_entry *e = &l.v[i];
        char head[FL_NAME];
        if (strlen(e->name) < n || (!e->dir && !b->all && fl_ext(e->name, b->exts) == 0))
            continue;
        memcpy(head, e->name, n);
        head[n] = '\0';
        if (!fl_has(head, typed))
            continue;
        if (hits++ == 0) {
            hit = e;
            best = strlen(e->name);
        } else
            for (k = n; k < best; k++)
                if (hit->name[k] != e->name[k])
                    best = k;
    }
    if (hits > 0 && best >= n && dirs + best + 2u < sizeof out) {
        memcpy(out + dirs, hit->name, best);
        out[dirs + best] = '\0';
        if (hits == 1 && hit->dir) {
            out[dirs + best] = win ? '\\' : '/';
            out[dirs + best + 1u] = '\0';
        }
        set_text(b, out);
        narrow(b, NULL);
    }
    fl_free(&l);
}

/* ---- drawing -------------------------------------------------------------------------- */

static void put_size(char *z, size_t cap, uint64_t n)
{
    char v[32];
    gm_str s;
    gm_str_init(&s, v, sizeof v);
    if (n < 1000000u)
        gm_str_u64(&s, n < 1000u ? n : (n + 500u) / 1000u);
    else
        gm_str_fixed(&s, (double)n / 1e6, 1);
    (void)text_snprintf(z, cap, n < 1000u ? T(gui_files_size_b) : n < 1000000u ? T(gui_files_size_kb) : T(gui_files_size_mb), v);
}

static void put_time(char *z, size_t cap, int64_t t)
{
    time_t v = (time_t)t;
    const struct tm *m = localtime(&v);
    gm_str s;
    gm_str_init(&s, z, cap);
    if (m == NULL)
        return;
    gm_str_u64(&s, (uint64_t)(m->tm_year + 1900));
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, (uint64_t)(m->tm_mon + 1), 2);
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, (uint64_t)m->tm_mday, 2);
    gm_str_putc(&s, ' ');
    gm_str_zpad(&s, (uint64_t)m->tm_hour, 2);
    gm_str_putc(&s, ':');
    gm_str_zpad(&s, (uint64_t)m->tm_min, 2);
}

/* The end of a path matters: cut at the front. */
static void fit_path(const struct nk_user_font *f, const char *path, float w, char *out, size_t cap)
{
    const char *p = path;
    gm_str s;
    gw_copy(out, cap, path);
    while (gw_text_w(f, out) > w && *p) {
        p++;
        while (*p && !fl_is_sep(*p, plat_is_windows()))
            p++;
        gm_str_init(&s, out, cap);
        gm_str_puts(&s, "\xe2\x80\xa6");
        gm_str_puts(&s, p);
    }
}

/* The rows: drawn here, so that a directory of thousands costs nothing and the
 * scrolling is ours. */
static void draw_list(filebox *b, struct nk_context *ctx, struct nk_rect r, const gui_fonts *f)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_input *in = &ctx->input;
    struct nk_rect clip = cv->clip;
    float all = (float)b->nrow * ROW, most = all > r.h ? all - r.h : 0.0f;
    int i, hover = gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y), open_it = -1;
    if (hover && in->mouse.scroll_delta.y != 0.0f)
        b->scroll -= in->mouse.scroll_delta.y * ROW * 2.0f;
    if (b->reveal && b->sel >= 0) {
        float y = (float)b->sel * ROW;
        if (y < b->scroll)
            b->scroll = y;
        if (y + ROW > b->scroll + r.h)
            b->scroll = y + ROW - r.h;
    }
    b->reveal = 0;
    b->scroll = b->scroll > most ? most : b->scroll;
    b->scroll = b->scroll < 0.0f ? 0.0f : b->scroll;
    nk_fill_rect(cv, r, 6.0f, GW_FIELD);
    nk_push_scissor(cv, r);
    for (i = (int)(b->scroll / ROW); i < (int)b->nrow; i++) {
        const fl_entry *e = &b->l.v[b->row[i]];
        struct nk_rect q = nk_rect(r.x + 3.0f, r.y + (float)i * ROW - b->scroll, r.w - 14.0f, ROW);
        float right = q.x + q.w - 8.0f, ty = q.y + (ROW - f->ui->height) / 2.0f;
        char z[FL_PATH], t[40];
        int over;
        if (q.y >= r.y + r.h)
            break;
        over = hover && gw_in_rect(q, in->mouse.pos.x, in->mouse.pos.y);
        if (i == b->sel || over)
            nk_fill_rect(cv, q, 4.0f, i == b->sel ? GW_ACCENT_DIM : GW_HOVER);
        if (b->dir[0] == '\0') {
            const char *full = filebox_recent(b, (int)-e->mtime);
            char up[FL_PATH];
            float w = gw_text_w(f->ui, e->name) + 24.0f;
            if (full != NULL && fl_parent(full, plat_is_windows(), up, sizeof up) == 0 && q.w - w > 80.0f) {
                fit_path(f->small, up, q.w - w - 16.0f, z, sizeof z);
                gw_text(cv, right - gw_text_w(f->small, z), ty + 1.0f, z, f->small, GW_FAINT);
                right -= gw_text_w(f->small, z) + 12.0f;
            }
        } else if (r.w > 380.0f) {
            put_time(t, sizeof t, e->mtime);
            gw_text(cv, right - 108.0f, ty + 1.0f, t, f->small, GW_FAINT);
            if (!e->dir) {
                put_size(t, sizeof t, e->size);
                gw_text(cv, right - 124.0f - gw_text_w(f->small, t), ty + 1.0f, t, f->small, GW_FAINT);
            }
            right -= 196.0f;
        }
        if (e->dir) { /* a folder */
            nk_fill_rect(cv, nk_rect(q.x + 7.0f, q.y + 7.0f, 6.0f, 3.0f), 1.0f, GW_DIM);
            nk_fill_rect(cv, nk_rect(q.x + 7.0f, q.y + 9.0f, 13.0f, 8.0f), 1.0f, GW_DIM);
        }
        if (b->marked && i == 0) { /* the others stand back */
            float mark = gw_text_w(f->small, b->mark) + 14.0f;
            gw_fit(f->ui, e->name, right - q.x - 27.0f - mark - 10.0f, z, sizeof z);
            nk_stroke_rect(cv, nk_rect((float)(int)(q.x + 37.0f + gw_text_w(f->ui, z)), q.y + 3.0f, mark, ROW - 6.0f), 4.0f, 1.0f, GW_OK);
            gw_text(cv, (float)(int)(q.x + 44.0f + gw_text_w(f->ui, z)), ty + 1.0f, b->mark, f->small, GW_OK);
        } else
            gw_fit(f->ui, e->name, right - q.x - 27.0f, z, sizeof z);
        gw_text(cv, q.x + 27.0f, ty, z, f->ui, e->dir || (b->marked ? i == 0 : fl_ext(e->name, b->exts) > 0) ? GW_TEXT : GW_DIM);
        if (over && nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT)) {
            if (b->clicked_row == i && b->now - b->clicked < 0.45)
                open_it = i;
            b->clicked_row = i;
            b->clicked = b->now;
            b->sel = i;
            b->note[0] = '\0';
            if (b->save && !e->dir)
                set_text(b, e->name);
            b->focus = 1;
        }
    }
    if (b->nrow == 0) {
        const char *z = b->unread ? T(gui_files_unreadable) : b->l.n == 0 ? T(gui_files_empty)
                        : b->text[0] && !b->save ? T(gui_files_no_match) : T(gui_files_none_of_these);
        gw_text(cv, r.x + (r.w - gw_text_w(f->ui, z)) / 2.0f, r.y + r.h / 2.0f - 10.0f, z, f->ui, GW_FAINT);
    }
    nk_push_scissor(cv, clip);
    if (most > 0.0f) { /* where one is, and to drag */
        float h = r.h * r.h / all, y;
        struct nk_rect bar = nk_rect(r.x + r.w - 10.0f, r.y, 10.0f, r.h);
        h = h < 24.0f ? 24.0f : h;
        y = r.y + (r.h - h) * b->scroll / most;
        nk_fill_rect(cv, nk_rect(bar.x + 3.0f, y, 5.0f, h), 2.5f, GW_LINE);
        if (in->mouse.buttons[NK_BUTTON_LEFT].down &&
            nk_input_has_mouse_click_down_in_rect(in, NK_BUTTON_LEFT, bar, nk_true))
            b->scroll = (in->mouse.pos.y - r.y - h / 2.0f) / (r.h - h) * most;
    }
    if (open_it >= 0)
        take_it(b);
}

static void step(filebox *b, int by)
{
    if (b->nrow == 0)
        return;
    b->sel += by;
    b->sel = b->sel < 0 ? 0 : b->sel >= (int)b->nrow ? (int)b->nrow - 1 : b->sel;
    b->reveal = 1;
    if (b->save && !b->l.v[b->row[b->sel]].dir)
        set_text(b, b->l.v[b->row[b->sel]].name);
}

static void over_question(filebox *b, struct nk_context *ctx, struct nk_rect r, const gui_fonts *f, int chord)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    char z[FL_PATH];
    int yes, no;
    gw_fit(f->ui, fl_leaf(b->target, plat_is_windows()), r.w - 40.0f, z, sizeof z);
    gw_text(cv, r.x + 20.0f, r.y + r.h / 2.0f - 70.0f, T(gui_files_exists), f->ui, GW_TEXT);
    gw_text(cv, r.x + 20.0f, r.y + r.h / 2.0f - 44.0f, z, f->bold, GW_TEXT);
    gw_text(cv, r.x + 20.0f, r.y + r.h / 2.0f - 18.0f, T(gui_files_replace_warning), f->ui, GW_DIM);
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, nk_rect(r.x + r.w - 278.0f, r.y + r.h - 48.0f, 126.0f, GW_ROW)));
    no = gw_button(ctx, T(gui_files_keep), 1);
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, nk_rect(r.x + r.w - 146.0f, r.y + r.h - 48.0f, 126.0f, GW_ROW)));
    yes = gw_button_danger(ctx, T(gui_files_replace));
    if (no || chord == GK_ESC) {
        b->ask_over = 0;
        b->focus = 1;
    } else if (yes)
        finish(b, b->target);
}

/* A button that is grey, at r (of the screen): it says why, as the tabs' do (edkit.h). */
static void grey(filebox *b, struct nk_context *ctx, struct nk_rect r, const char *why)
{
    if (!nk_input_is_mouse_hovering_rect(&ctx->input, r))
        return;
    b->why_next = why;
    b->why_at = r;
    if (nk_input_is_mouse_pressed(&ctx->input, NK_BUTTON_LEFT))
        gw_copy(b->note, sizeof b->note, why);
}

static void grey_card(filebox *b, struct nk_context *ctx, struct nk_rect in, const gui_fonts *f)
{
    if (b->why_next != b->why || nk_input_is_mouse_pressed(&ctx->input, NK_BUTTON_LEFT))
        b->why_since = b->now;
    b->why = b->why_next;
    if (b->why != NULL && b->now - b->why_since >= EDK_TIP_S)
        edk_card(nk_window_get_canvas(ctx), f->small, in, b->why_at, b->why, GW_LINE, 0);
}

void filebox_draw(filebox *b, struct nk_context *ctx, struct nk_rect in, const gui_fonts *f, int chord, double now)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    float w = in.w - 32.0f < 860.0f ? in.w - 32.0f : 860.0f, h = in.h - 32.0f < 560.0f ? in.h - 32.0f : 560.0f, side = 150.0f, y;
    struct nk_rect r = nk_rect((float)(int)(in.x + (in.w - w) / 2.0f), (float)(int)(in.y + (in.h - h) / 2.0f), w, h);
    char z[FL_PATH];
    nk_flags fl;
    int i, enter, ok, hit;
    struct nk_rect up, order, take;
    b->now = now;
    b->why_next = NULL;
    nk_fill_rect(cv, r, 10.0f, GW_CARD);
    nk_stroke_rect(cv, r, 10.0f, 1.0f, GW_LINE);
    gw_text(cv, r.x + 20.0f, r.y + 14.0f, b->title, f->title, GW_TEXT);
    if (b->ask_over) {
        over_question(b, ctx, r, f, chord);
        return;
    }
    if (b->hint[0]) {
        y = r.x + 40.0f + gw_text_w(f->title, b->title);
        gw_fit(f->small, b->hint, r.x + w - 20.0f - y, z, sizeof z);
        gw_text(cv, y, r.y + 14.0f + (f->title->height - f->small->height) / 2.0f + 1.0f, z, f->small, b->marked ? GW_DIM : GW_TEXT);
    }
    /* where */
    y = r.y + 50.0f;
    up = nk_rect(r.x + 20.0f + side, y, 56.0f, 26.0f);
    order = nk_rect(r.x + w - 132.0f, y, 112.0f, 26.0f);
    if (b->dir[0] == '\0') {
        grey(b, ctx, up, T(gui_files_recent_no_up));
        grey(b, ctx, order, T(gui_files_recent_no_order));
    }
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, up));
    if (gw_button(ctx, T(gui_files_up), b->dir[0] != '\0') && fl_parent(b->dir, plat_is_windows(), z, sizeof z) == 0) {
        char leaf[FL_NAME];
        gw_copy(leaf, sizeof leaf, fl_leaf(b->dir, plat_is_windows()));
        go(b, z, leaf);
        b->focus = 1;
    }
    fit_path(f->ui, b->dir[0] ? b->dir : T(gui_files_recent), w - side - 236.0f, z, sizeof z);
    gw_text(cv, r.x + side + 88.0f, y + 5.0f, z, f->ui, GW_DIM);
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, order));
    if (gw_button(ctx, b->by == FL_BY_TIME ? T(gui_files_by_name) : T(gui_files_by_time), b->dir[0] != '\0')) {
        b->by = b->by == FL_BY_TIME ? FL_BY_NAME : FL_BY_TIME;
        go(b, b->dir, b->sel >= 0 ? b->l.v[b->row[b->sel]].name : NULL);
        b->focus = 1;
    }
    /* places */
    for (i = 0; i < b->npl; i++) {
        struct nk_rect q = nk_rect(r.x + 12.0f, r.y + 50.0f + (float)i * 28.0f, side - 4.0f, 26.0f);
        int here = strcmp(b->pl[i].path, b->dir) == 0;
        if (q.y + q.h > r.y + h - 12.0f)
            break;
        nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, q));
        if (gw_button_flat(ctx, b->pl[i].name, here ? GW_TEXT : GW_DIM)) {
            go(b, b->pl[i].path, NULL);
            b->focus = 1;
        }
        if (here)
            nk_fill_rect(cv, nk_rect(q.x, q.y + 6.0f, 3.0f, 14.0f), 1.5f, GW_ACCENT);
    }
    /* keys that are not text; the field gets the rest */
    if (nk_input_is_key_pressed(&ctx->input, NK_KEY_DOWN))
        step(b, 1);
    if (nk_input_is_key_pressed(&ctx->input, NK_KEY_UP))
        step(b, -1);
    if (nk_input_is_key_pressed(&ctx->input, NK_KEY_SCROLL_DOWN))
        step(b, 12);
    if (nk_input_is_key_pressed(&ctx->input, NK_KEY_SCROLL_UP))
        step(b, -12);
    if (nk_input_is_key_pressed(&ctx->input, NK_KEY_TAB))
        complete(b);
    draw_list(b, ctx, nk_rect(r.x + side + 20.0f, r.y + 86.0f, w - side - 40.0f, h - 86.0f - 118.0f), f);
    if (!b->open)
        return;
    /* the field */
    y = r.y + h - 108.0f;
    gw_text(cv, r.x + side + 20.0f, y + 7.0f, b->save ? T(gui_files_name) : T(gui_files_find), f->ui, GW_DIM);
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, nk_rect(r.x + side + 64.0f, y, w - side - 84.0f, GW_ROW)));
    if (b->focus) { /* typing replaces the suggestion, but not what it ends in */
        gw_edit_focus(ctx, b->text, b->focus == 2 && b->save ? strlen(b->text) - fl_ext(b->text, b->exts) : 0);
        b->focus = 0;
    }
    fl = gw_edit(ctx, b->text, (int)sizeof b->text, nk_filter_default,
                 b->save ? T(gui_files_name_hint) : T(gui_files_find_hint), NK_EDIT_SIG_ENTER);
    enter = (fl & NK_EDIT_COMMITED) != 0;
    if (!(fl & NK_EDIT_ACTIVE))
        b->focus = 1; /* it always has the keyboard */
    if (strcmp(b->text, b->text_was) != 0) {
        gw_copy(b->text_was, sizeof b->text_was, b->text);
        b->note[0] = '\0';
        narrow(b, NULL);
    }
    /* what is wrong, the filter, the buttons */
    if (b->note[0]) {
        gw_fit(f->small, b->note, w - side - 40.0f, z, sizeof z);
        gw_text(cv, r.x + side + 20.0f, y + 38.0f, z, f->small, GW_WARN);
    }
    y = r.y + h - 48.0f;
    {
        const char *names[2];
        int sel = b->all;
        float at = r.x + side + 20.0f, wide;
        names[0] = b->what;
        names[1] = T(gui_files_all);
        for (i = 0; i < 2; i++) {
            wide = gw_text_w(f->ui, names[i]) + 32.0f;
            wide = wide < 100.0f ? 100.0f : wide > 180.0f ? 180.0f : (float)(int)wide;
            nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, nk_rect(at, y, wide, GW_ROW)));
            at += wide + 4.0f;
            if (gw_tab(ctx, names[i], sel == i, 0, f->small) && sel != i) {
                b->all = i;
                narrow(b, NULL);
                b->focus = 1;
            }
        }
    }
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, nk_rect(r.x + w - 226.0f, y, 100.0f, GW_ROW)));
    hit = gw_button(ctx, T(gui_files_cancel), 1);
    ok = b->save ? b->text[0] != '\0' : b->sel >= 0 || b->text[0] != '\0';
    take = nk_rect(r.x + w - 120.0f, y, 100.0f, GW_ROW);
    if (!ok)
        grey(b, ctx, take, b->save ? T(gui_files_need_name) : T(gui_files_need_file));
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, take));
    i = gw_button_primary(ctx, b->save ? T(gui_files_save) : T(gui_files_open), ok);
    grey_card(b, ctx, in, f);
    if (hit || chord == GK_ESC)
        finish(b, NULL);
    else if (i || enter)
        take_it(b);
}
