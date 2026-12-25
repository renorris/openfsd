/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The file an editor of the sweatbox window has open (eddoc.h). */
#include "gui/eddoc.h"

#include <stdlib.h>
#include <string.h>

#include "gui/platform.h"

enum { OWNER_FILE = 900, OWNER_LIB = 901 };
enum { M_NEW = 1, M_OPEN, M_LIBRARY, M_SAVE, M_SAVE_AS, M_SERVER, M_USE, M_EXPORT };

#define LOST_SHOWN 16u

void edd_init(edd *d, sbw *w, edk *k, const edd_ops *o, void *ud)
{
    memset(d, 0, sizeof *d);
    d->w = w;
    d->k = k;
    d->o = o;
    d->ud = ud;
    eds_open(&d->save, sbw_dir(w), o->what);
}

void edd_free(edd *d)
{
    /* the window asked about unsaved changes before it closed; if it did not, they stay for the next start */
    if (sbw_closed(d->w) || !d->open || !d->o->dirty(d->ud))
        eds_clear(&d->save);
    else {
        char z[FL_NAME];
        (void)edd_unsaved(d, z, sizeof z);
        (void)eds_poll(&d->save, 1e9, d->o->rev(d->ud), 1, 0, d->o->write, d->ud, d->path, z);
        (void)eds_poll(&d->save, 2e9, d->o->rev(d->ud), 1, 0, d->o->write, d->ud, d->path, z);
    }
    free(d->text);
    free(d->old_text);
    d->text = d->old_text = NULL;
}

/* A long name of a file keeps its two ends, so that there is room for what is said of it. */
static const char *in_short(const char *name, char out[64])
{
    size_t n = strlen(name), from;
    gm_str s;
    if (n <= 44u)
        return name;
    gm_str_init(&s, out, 64);
    for (from = 24; from > 0 && ((unsigned char)name[from] & 0xc0) == 0x80;)
        from--;
    for (n = 0; n < from; n++)
        gm_str_putc(&s, name[n]);
    gm_str_puts(&s, "\xe2\x80\xa6");
    for (from = strlen(name) - 17u; ((unsigned char)name[from] & 0xc0) == 0x80;)
        from++;
    gm_str_puts(&s, name + from);
    return out;
}

static void say(edd *d, int level, const char *a, const char *b, const char *c)
{
    char z[300];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    gm_str_puts(&s, c);
    sbw_say(d->w, level, z);
}

/* "EIDW" as a file: of the name the document has, else of what the tab suggests. */
static void base_name(const edd *d, char *out, size_t cap)
{
    size_t n;
    gw_copy(out, cap, fl_leaf(d->name, plat_is_windows()));
    n = fl_ext(out, d->o->exts);
    out[strlen(out) - n] = '\0';
    if (out[0] == '\0')
        d->o->suggest(d->ud, out, cap);
    if (out[0] == '\0' || !fl_name_ok(out))
        gw_copy(out, cap, d->o->what);
}

static void file_name(const edd *d, const char *ext, char *out, size_t cap)
{
    char b[FL_NAME];
    base_name(d, b, sizeof b);
    if (fl_with_ext(b, d->o->exts, ext, out, cap) != 0)
        gw_copy(out, cap, d->o->what);
}

/* A name the server takes: letters, digits, blank . _ - ( ). */
static void server_name(const edd *d, char out[V2_SBX_FILENAME_MAX + 1])
{
    char b[FL_NAME];
    size_t i, n = 0;
    if (d->server[0]) {
        gw_copy(out, V2_SBX_FILENAME_MAX + 1u, d->server);
        return;
    }
    base_name(d, b, sizeof b);
    for (i = 0; b[i] && n < V2_SBX_FILENAME_MAX; i++) {
        char c = b[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '(' || c == ')' ||
                 ((c == ' ' || c == '.') && n > 0);
        if (ok)
            out[n++] = c;
    }
    while (n > 0 && (out[n - 1u] == ' ' || out[n - 1u] == '.'))
        n--;
    out[n] = '\0';
    if (n == 0)
        gw_copy(out, V2_SBX_FILENAME_MAX + 1u, d->o->what);
}

int edd_server_name(edd *d, const char *text, int commit, char *why, size_t cap)
{
    size_t i, n = strlen(text);
    int ok = n > 0 && n <= V2_SBX_FILENAME_MAX && text[0] != ' ' && text[0] != '.' && text[n - 1u] != ' ' && text[n - 1u] != '.';
    for (i = 0; i < n && ok; i++) {
        char c = text[i];
        ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr(" ._-()", c) != NULL;
    }
    if (n == 0) { /* back to the name it would have */
        if (commit)
            d->server[0] = '\0';
        return 0;
    }
    if (!ok) {
        gw_copy(why, cap, "At most 48 letters, digits, blanks and . _ - ( ), and no blank or dot at the ends.");
        return -1;
    }
    if (commit)
        gw_copy(d->server, sizeof d->server, text);
    return 0;
}

/* ---- opening ------------------------------------------------------------------------------- */

static void set_from(edd *d, const char *path, const char *name)
{
    int old = fl_ext(name, d->o->old_ext) > 0;
    gw_copy(d->path, sizeof d->path, old ? "" : path);
    gw_copy(d->name, sizeof d->name, name);
    d->server[0] = d->there[0] = '\0';
    d->doc++;
    d->open = 1;
    d->home = 0;
}

static void load(edd *d, const char *path, const char *name, slice text, int left)
{
    char why[EDK_WHY];
    int saved = !left;
    char brief[64];
    const char *called = in_short(name, brief);
    why[0] = '\0';
    if (d->o->load(d->ud, text, path, saved, why, sizeof why) != 0) {
        say(d, SBW_ERROR, called, why[0] ? ": " : " cannot be opened", why);
        return;
    }
    edk_drop(d->k);
    set_from(d, path, name);
    if (path[0] == '\0' && !left) { /* from the server: there it is, and there it is saved */
        gw_copy(d->server, sizeof d->server, name);
        gw_copy(d->there, sizeof d->there, name);
        d->home = 1;
    }
    if (why[0])
        say(d, SBW_WARN, called, " is open, but ", why);
    else if (left)
        say(d, SBW_GOOD, name[0] ? called : "Your work", " is back as it was. It is not saved yet", ".");
    else if (fl_ext(name, d->o->old_ext) > 0)
        say(d, SBW_NOTE, called, " is open. It stays as it is: saving makes a new file ending in ", d->o->ext);
    else
        say(d, SBW_NOTE, called, " is open", ".");
}

void edd_read_issues(const sbx_issues *bad, char *why, size_t cap)
{
    size_t i, n[2] = {0, 0}, first[2] = {0, 0};
    int k;
    gm_str s;
    for (i = 0; i < bad->n; i++) {
        k = bad->v[i].severity == SBX_ERROR ? 0 : bad->v[i].severity == SBX_WARN ? 1 : 2;
        if (k < 2 && n[k]++ == 0)
            first[k] = i;
    }
    k = n[0] > 0 ? 0 : 1; /* what is lost comes first */
    if (n[k] == 0)
        return;
    gm_str_init(&s, why, cap);
    gm_str_puts(&s, k == 0 ? "not all of it could be read: " : "it was changed in reading: ");
    if (bad->v[first[k]].line > 0) {
        gm_str_puts(&s, "line ");
        gm_str_u64(&s, (uint64_t)bad->v[first[k]].line);
        gm_str_puts(&s, ", ");
    }
    gm_str_puts(&s, bad->v[first[k]].text);
    if (n[0] + n[1] > 1u) {
        gm_str_puts(&s, " And ");
        gm_str_u64(&s, (uint64_t)(n[0] + n[1] - 1u));
        gm_str_puts(&s, " more.");
    }
}

static void go_on(edd *d)
{
    int then = d->then;
    d->then = EDD_NOTHING;
    if (then == EDD_NEW) {
        edk_drop(d->k);
        d->o->fresh(d->ud);
        d->path[0] = d->name[0] = d->server[0] = d->there[0] = '\0';
        d->doc++;
        d->open = 1;
        d->home = 0;
    } else if (then == EDD_LOAD)
        load(d, d->from, d->from_name, slice_make(d->text, d->ntext), 0);
    else if (then == EDD_LEFT) {
        buf b;
        char path[FL_PATH], name[FL_NAME];
        buf_init(&b, 4u * SBX_FILE_MAX);
        if (eds_take(&d->save, &b, path, sizeof path, name, sizeof name) == 0) {
            load(d, path, name, buf_slice(&b), 1);
            if (d->open && d->o->dirty(d->ud))
                eds_drop(&d->save); /* it is this window's unsaved work now */
        } else
            sbw_say(d->w, SBW_ERROR, "The file with that work cannot be read.");
        buf_free(&b);
    } else if (then == EDD_OTHER && d->other != NULL)
        d->other(d->ud);
    free(d->text);
    d->text = NULL;
}

static void answered(void *ud, int a)
{
    edd *d = ud;
    if (a == 1)
        go_on(d);
    else if (a != 0 || edd_save(d) < 0) {
        d->then = EDD_NOTHING;
        free(d->text);
        d->text = NULL;
    } else if (d->path[0] && !d->o->dirty(d->ud))
        go_on(d); /* else the dialog goes on with it (saved_as) */
}

static void when_safe(edd *d, int then)
{
    sbw_question q;
    char title[FL_NAME + 60], name[FL_NAME];
    gm_str s;
    d->then = then;
    (void)edk_flush(d->k);
    if (!edd_unsaved(d, name, sizeof name)) {
        go_on(d);
        return;
    }
    gm_str_init(&s, title, sizeof title);
    gm_str_puts(&s, "Save the changes to ");
    gm_str_puts(&s, name);
    gm_str_putc(&s, '?');
    memset(&q, 0, sizeof q);
    q.title = title;
    q.text = "Another one is about to take its place.";
    q.answer[0] = "Save";
    q.answer[1] = "Don't save";
    q.answer[2] = "Cancel";
    q.danger = 1;
    q.done = answered;
    q.ud = d;
    sbw_ask(d->w, &q);
}

void edd_then(edd *d, void (*fn)(void *ud))
{
    d->other = fn;
    when_safe(d, EDD_OTHER);
}

void edd_new(edd *d) { when_safe(d, EDD_NEW); }

void edd_made(edd *d)
{
    edk_drop(d->k);
    d->path[0] = d->name[0] = d->server[0] = d->there[0] = '\0';
    d->doc++;
    d->open = 1;
    d->home = 0;
}

int edd_file(edd *d, const char *path, const char *name, slice text)
{
    char *t = malloc(text.n + 1u);
    if (t == NULL)
        return 0;
    memcpy(t, text.p, text.n);
    t[text.n] = '\0';
    free(d->text);
    d->text = t;
    d->ntext = text.n;
    gw_copy(d->from, sizeof d->from, path);
    gw_copy(d->from_name, sizeof d->from_name, name);
    when_safe(d, EDD_LOAD);
    return 1;
}

int edd_unsaved(edd *d, char *name, size_t cap)
{
    if (!d->open || !d->o->dirty(d->ud))
        return 0;
    if (d->name[0])
        gw_copy(name, cap, d->name);
    else {
        gm_str s;
        gm_str_init(&s, name, cap);
        gm_str_puts(&s, "the new ");
        gm_str_puts(&s, d->o->what);
    }
    return 1;
}

/* ---- saving -------------------------------------------------------------------------------- */

static int save_to(edd *d, const char *path)
{
    buf b;
    int rc = -1;
    buf_init(&b, SBX_FILE_MAX);
    if (d->o->write(d->ud, &b) != 0)
        sbw_say(d->w, SBW_ERROR, "It cannot be written: it would be larger than 1 MB. Simplify or remove the pavement.");
    else if (sbw_store(d->w, path, b.p, b.len) == 0) {
        rc = 0;
        d->o->saved(d->ud);
        gw_copy(d->path, sizeof d->path, path);
        gw_copy(d->name, sizeof d->name, fl_leaf(path, plat_is_windows()));
        d->home = 0;
        if (d->k->nkept > 0)
            say(d, SBW_WARN, "Saved ", d->name, ", without the fields that are red.");
    }
    buf_free(&b);
    return rc;
}

/* A save that took its time has ended: what waited for it goes on, or not. */
static void save_ended(edd *d, int ok)
{
    int closing = d->asked_save;
    d->asked_save = d->saving = 0;
    if (closing)
        sbw_saved(d->w, ok);
    else if (d->then != EDD_NOTHING) {
        if (ok)
            go_on(d);
        else {
            d->then = EDD_NOTHING;
            free(d->text);
            d->text = NULL;
        }
    }
}

static void saved_as(void *ud, const char *path) { save_ended(ud, path != NULL && save_to(ud, path) == 0); }

static void save_as(edd *d)
{
    filebox_ask a;
    char name[FL_NAME], title[60];
    gm_str s;
    file_name(d, d->o->ext, name, sizeof name);
    gm_str_init(&s, title, sizeof title);
    gm_str_puts(&s, "Save the ");
    gm_str_puts(&s, d->o->what);
    memset(&a, 0, sizeof a);
    a.save = 1;
    a.title = title;
    a.what = d->o->filter;
    a.exts = d->o->ext;
    a.name = name;
    a.ext = d->o->ext;
    a.done = saved_as;
    a.ud = d;
    sbw_file(d->w, &a);
}

static void to_server(edd *d, int use);

int edd_save(edd *d)
{
    (void)edk_flush(d->k);
    if (d->path[0])
        return save_to(d, d->path);
    if (d->home && sbw_can_send(d->w)) {
        if (d->up) {
            sbw_say(d->w, SBW_WARN, "The last one is still on its way.");
            return -1;
        }
        d->saving = 1;
        to_server(d, 0);
        return d->saving ? 1 : -1;
    }
    save_as(d);
    return 1;
}

/* ---- for TWRTrainer -------------------------------------------------------------------------- */

static void old_to(void *ud, const char *path)
{
    edd *d = ud;
    if (path != NULL)
        (void)sbw_store(d->w, path, d->old_text, d->old_n);
    free(d->old_text);
    d->old_text = NULL;
}

static void old_ok(void *ud, int answer)
{
    edd *d = ud;
    filebox_ask a;
    char name[FL_NAME];
    if (answer != 0) {
        old_to(d, NULL);
        return;
    }
    file_name(d, d->o->old_ext, name, sizeof name);
    memset(&a, 0, sizeof a);
    a.save = 1;
    a.title = "Export for TWRTrainer";
    a.what = "TWRTrainer files";
    a.exts = d->o->old_ext;
    a.name = name;
    a.ext = d->o->old_ext;
    a.done = old_to;
    a.ud = d;
    sbw_file(d->w, &a);
}

/* What its format cannot hold is said before the file is made. */
static void export(edd *d)
{
    sbx_issues lost;
    sbw_question q;
    buf b;
    char z[4000];
    gm_str s;
    size_t i;
    sbx_issues_init(&lost);
    buf_init(&b, SBX_FILE_MAX);
    (void)edk_flush(d->k);
    if (d->o->old(d->ud, &b, &lost) != 0 || (d->old_text = malloc(b.len + 1u)) == NULL) {
        say(d, SBW_ERROR, "Not exported: ", lost.n > 0 ? lost.v[lost.n - 1u].text : "put right what the list of problems shows as errors first.", "");
        goto out;
    }
    memcpy(d->old_text, b.p, b.len);
    d->old_n = b.len;
    if (lost.n == 0) {
        old_ok(d, 0);
        goto out;
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "Its format cannot hold everything. This is different in the exported file:\n");
    for (i = 0; i < lost.n && i < LOST_SHOWN; i++) {
        gm_str_puts(&s, "- ");
        gm_str_puts(&s, lost.v[i].text);
        gm_str_putc(&s, '\n');
    }
    if (lost.n > LOST_SHOWN) {
        gm_str_puts(&s, "- and ");
        gm_str_u64(&s, (uint64_t)(lost.n - LOST_SHOWN));
        gm_str_puts(&s, " more of the same kind.\n");
    }
    gm_str_puts(&s, "Your own file stays as it is.");
    memset(&q, 0, sizeof q);
    q.title = "Export for TWRTrainer";
    q.text = z;
    q.answer[0] = "Export";
    q.answer[1] = "Cancel";
    q.danger = -1;
    q.done = old_ok;
    q.ud = d;
    sbw_ask(d->w, &q);
out:
    sbx_issues_free(&lost);
    buf_free(&b);
}

/* ---- the server --------------------------------------------------------------------------------- */

int edd_has_library(const edd *d)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    size_t i;
    if (!sbw_can_send(d->w))
        return 0;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == d->o->kind)
            return 1;
    return 0;
}

void edd_library(edd *d, struct nk_rect at)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    edk_item *it = calloc(v->nfiles + 1u, sizeof *it);
    size_t i, n = 0;
    if (it == NULL)
        return;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == d->o->kind) {
            it[n].text = v->files[i].name;
            it[n].note = v->files[i].owner;
            it[n++].id = (int)i + 1;
        }
    edk_menu(d->k, OWNER_LIB, at, it, n, 260.0f);
    free(it);
}

static void upload(edd *d, int use)
{
    buf b;
    if (d->up) {
        sbw_say(d->w, SBW_WARN, "The last one is still on its way.");
        return;
    }
    (void)edk_flush(d->k);
    buf_init(&b, SBX_FILE_MAX);
    server_name(d, d->up_name);
    if ((use && d->o->send != NULL ? d->o->send : d->o->write)(d->ud, &b) != 0)
        sbw_say(d->w, SBW_ERROR, "It cannot be sent: it would be larger than 1 MB. Simplify or remove the pavement.");
    else {
        d->up = sbw_upload(d->w, d->o->kind, d->up_name, b.p, b.len);
        d->use_after = use;
        d->up_rev = d->o->rev(d->ud);
        d->up_doc = d->doc;
    }
    if (d->up == 0)
        d->saving = 0;
    buf_free(&b);
}

static void put_there(void *ud, int a)
{
    edd *d = ud;
    int waits = d->saving;
    if (a == 0)
        upload(d, d->use_after);
    if (waits && (a != 0 || d->up == 0))
        save_ended(d, 0);
}

/* Someone else's file of that name is not replaced without a question. */
static void to_server(edd *d, int use)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    char name[V2_SBX_FILENAME_MAX + 1], z[200];
    sbw_question q;
    gm_str s;
    size_t i;
    server_name(d, name);
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == d->o->kind && strcmp(v->files[i].name, name) == 0 && strcmp(d->there, name) != 0)
            break;
    if (i == v->nfiles) {
        upload(d, use);
        return;
    }
    if (!v->files[i].mine) {
        say(d, SBW_ERROR, name, " on the server belongs to someone else", ". Choose another name for yours under \"On the server\".");
        d->saving = 0;
        return;
    }
    d->use_after = use;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "The server has a file called ");
    gm_str_puts(&s, name);
    gm_str_puts(&s, " already. This one takes its place.");
    memset(&q, 0, sizeof q);
    q.title = "Replace the file on the server?";
    q.text = z;
    q.answer[0] = "Replace";
    q.answer[1] = "Cancel";
    q.danger = 0;
    q.done = put_there;
    q.ud = d;
    sbw_ask(d->w, &q);
}

/* How a command ended: 1 done, -1 refused (text: why), 0 not yet. */
static int ended(const edd *d, uint32_t cmd, const char **text)
{
    const sbxc *x = sbw_box(d->w);
    static const sbxc_line *l[SBXC_LINES];
    size_t n, i;
    if (cmd == 0 || sbxc_pending(x, cmd))
        return 0;
    n = sbxc_lines(x, 0, l, SBXC_LINES);
    for (i = n; i-- > 0;)
        if (l[i]->cmd == cmd && (l[i]->kind == V2_SBX_R_OK || l[i]->kind == V2_SBX_R_ERROR)) {
            *text = l[i]->text;
            return l[i]->kind == V2_SBX_R_OK ? 1 : -1;
        }
    *text = "";
    return 1;
}

void edd_transfers(edd *d)
{
    const char *z = "";
    char *data;
    size_t n;
    int r = ended(d, d->up, &z), front = sbw_tab_shown(d->w) == (d->o->kind == V2_SBX_F_AIRPORT ? SBW_AIRPORT : SBW_SCENARIO);
    if (r != 0) {
        int waits = d->saving, whole = d->up_doc == d->doc && d->up_rev == d->o->rev(d->ud);
        d->up = 0;
        if (r > 0 && d->up_doc == d->doc)
            gw_copy(d->there, sizeof d->there, d->up_name);
        if (r > 0 && d->up_doc == d->doc && d->path[0] == '\0') { /* the library is where it is kept */
            d->home = 1;
            gw_copy(d->name, sizeof d->name, d->up_name);
            gw_copy(d->server, sizeof d->server, d->up_name);
            if (whole)
                d->o->saved(d->ud);
        }
        if (r < 0)
            say(d, SBW_ERROR, "The server did not take it: ", z, "");
        else if (d->use_after) {
            char line[V2_SBX_FILENAME_MAX + 16];
            gm_str s;
            gm_str_init(&s, line, sizeof line);
            gm_str_puts(&s, d->o->what);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, d->up_name);
            d->use = sbw_send(d->w, 0, line);
        } else
            say(d, SBW_GOOD, d->up_name, " is on the server", ".");
        if (waits)
            save_ended(d, r > 0 && whole);
    }
    r = ended(d, d->use, &z);
    if (r != 0) {
        d->use = 0;
        if (r < 0)
            say(d, SBW_ERROR, "It is on the server, but the session did not take it: ", z, "");
        else {
            say(d, SBW_GOOD, d->up_name, " is in the session", ".");
            if (front) /* else the user is somewhere else by now, and stays there */
                sbw_go(d->w, SBW_CONTROL);
        }
    }
    if (!front)
        return; /* opening something can ask a question: when the user is back */
    if (d->down && sbw_take(d->w, d->down, &data, &n)) {
        d->down = 0;
        (void)edd_file(d, "", d->down_name, slice_make(data, n));
        free(data);
    } else if (ended(d, d->down, &z) < 0) {
        d->down = 0;
        say(d, SBW_ERROR, "The server did not send it: ", z, "");
    }
}

/* Why nothing can go to the server now, or into the session. "": it can. */
static const char *why_not(const edd *d, int session)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    if (d->up || d->use)
        return "The last one is still on its way.";
    switch (sbw_net(d->w, NULL)) {
    case SBW_NO_NET: return "This window was opened without a network.";
    case SBW_CONNECTING: return "There is no connection to the server yet.";
    case SBW_ONLINE: break;
    default: return "There is no connection to the server.";
    }
    switch (v->state) {
    case SBXC_READY: break;
    case SBXC_UNSUPPORTED: return "This server has no sweatbox.";
    case SBXC_OFF: return "The sweatbox of this server is switched off.";
    case SBXC_FORBIDDEN: return "Your account may not use the sweatbox of this server.";
    default: return "The server has not answered yet.";
    }
    if (!sbw_can_send(d->w))
        return "There is no connection to the server.";
    return session && sbxc_current(sbw_box(d->w)) == NULL ? "Join a session first, in the tab Control." : "";
}

void edd_use_button(edd *d, struct nk_rect r, const char *label)
{
    const char *why = why_not(d, 1);
    if (edk_button(d->k, r, d->use || (d->up && d->use_after) ? "Loading" : label, EDK_PRIMARY, why[0] == '\0',
                   why[0] ? why : "Save it there and load it into the session in one step"))
        to_server(d, 1);
}

void edd_server(edd *d, int id)
{
    edk *k = d->k;
    struct nk_rect r;
    const char *why = why_not(d, 0);
    char name[V2_SBX_FILENAME_MAX + 1];
    edk_head(k, "On the server");
    server_name(d, name);
    r = edk_row(k, "Name there");
    (void)edk_field(k, id, r, name, "", 0);
    r = edk_line(k, 28.0f);
    if (edk_button(k, edk_part(r, 0, 2), d->up && !d->use_after ? "Saving" : "Save there", EDK_PLAIN, why[0] == '\0',
                   why[0] ? why : "Into the server's library, for everyone who may use its sweatbox"))
        to_server(d, 0);
    edd_use_button(d, edk_part(r, 1, 2), "Use in session");
}

/* ---- the frame ----------------------------------------------------------------------------------- */

void edd_poll(edd *d, int busy)
{
    int dirty = d->open && d->o->dirty(d->ud);
    char z[FL_NAME];
    z[0] = '\0';
    if (dirty)
        (void)edd_unsaved(d, z, sizeof z);
    if (eds_poll(&d->save, d->k->f.now, d->o->rev(d->ud), dirty, busy, d->o->write, d->ud, d->path, d->name))
        sbw_say(d->w, SBW_WARN, "Your unsaved work cannot be kept for a crash: the settings directory is not writable. Save often.");
    edd_transfers(d);
}

double edd_next(const edd *d) { return eds_next(&d->save); }

static void open_ok(void *ud, const char *path)
{
    if (path != NULL)
        sbw_open(((edd *)ud)->w, path);
}

static void open_file(edd *d)
{
    filebox_ask a;
    char title[60];
    gm_str s;
    gm_str_init(&s, title, sizeof title);
    gm_str_puts(&s, "Open ");
    gm_str_puts(&s, strcmp(d->o->what, "airport") == 0 ? "an " : "a ");
    gm_str_puts(&s, d->o->what);
    memset(&a, 0, sizeof a);
    a.title = title;
    a.what = d->o->filter;
    a.exts = d->o->exts;
    a.done = open_ok;
    a.ud = d;
    sbw_file(d->w, &a);
}

static void undo(edd *d, int redo)
{
    const char *l = d->o->label(d->ud, redo);
    char z[EDK_WHY];
    if (l == NULL) {
        sbw_say(d->w, SBW_NOTE, redo ? "There is nothing to do again." : "There is nothing to undo.");
        return;
    }
    gw_copy(z, sizeof z, l);
    d->o->undo(d->ud, redo);
    say(d, SBW_NOTE, redo ? "Done again: " : "Undone: ", z, ".");
}

void edd_keys(edd *d)
{
    sbw_frame *f = &d->k->f;
    int c = f->chord, shift = f->mods & GK_MOD_SHIFT;
    if (d->open && edk_key(d->k, NK_KEY_TEXT_UNDO))
        undo(d, 0);
    if (d->open && edk_key(d->k, NK_KEY_TEXT_REDO))
        undo(d, 1);
    if (!(f->mods & GK_MOD_CMD) || c == 0)
        return;
    f->chord = 0;
    if (c == 'S' && d->open) {
        if (shift)
            save_as(d);
        else
            (void)edd_save(d);
    } else if (c == 'N')
        edd_new(d);
    else
        f->chord = c;
}

struct nk_rect edd_bar(edd *d, struct nk_rect r, const edk_item *more, size_t nmore)
{
    edk *k = d->k;
    float x = r.x + 8.0f, y = r.y + 6.0f, h = r.h - 12.0f, right = r.x + r.w - 8.0f, room;
    const char *u = d->open ? d->o->label(d->ud, 0) : NULL, *v = d->open ? d->o->label(d->ud, 1) : NULL;
    char tip[160], z[FL_NAME];
    int dirty = d->open && d->o->dirty(d->ud), id, on_line = sbw_can_send(d->w);
    gm_str s;
    struct nk_rect b;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x, r.y + r.h - 0.5f, r.x + r.w, r.y + r.h - 0.5f, 1.0f, GW_LINE);
    b = nk_rect(x, y, 62.0f, h);
    if (edk_drop_button(k, b, "File", EDK_QUIET, 1, NULL)) {
        edk_item it[32];
        size_t n = 0;
        int on = on_line;
        memset(it, 0, sizeof it);
#define ITEM(t, nt, i, fl) (it[n].text = (t), it[n].note = (nt), it[n].id = (i), it[n].flags = (fl), n++)
        ITEM("New", "Ctrl+N", M_NEW, 0);
        for (; nmore > 0 && n < 16u; nmore--)
            it[n++] = *more++;
        ITEM("Open", "Ctrl+O", M_OPEN, 0);
        ITEM("Open from the server", !on ? "no connection" : edd_has_library(d) ? "" : "nothing there", M_LIBRARY, edd_has_library(d) ? 0 : EDK_OFF);
        ITEM("Save", "Ctrl+S", M_SAVE, EDK_LINE | (d->open ? 0 : EDK_OFF));
        ITEM("Save as a file", "Ctrl+Shift+S", M_SAVE_AS, d->open ? 0 : EDK_OFF);
        ITEM("Save on the server", on ? "" : "no connection", M_SERVER, d->open && on ? EDK_LINE : EDK_LINE | EDK_OFF);
        ITEM("Use in the session", on ? "" : "no connection", M_USE, d->open && on ? 0 : EDK_OFF);
        ITEM("Export for TWRTrainer", d->o->old_ext, M_EXPORT, EDK_LINE | (d->open ? 0 : EDK_OFF));
#undef ITEM
        edk_menu(k, OWNER_FILE, b, it, n, 240.0f);
    }
    x += 68.0f;
    gm_str_init(&s, tip, sizeof tip);
    gm_str_puts(&s, u != NULL ? "Undo: " : "Nothing to undo");
    gm_str_puts(&s, u != NULL ? u : "");
    gm_str_puts(&s, u != NULL ? "  (Ctrl+Z)" : "");
    if (edk_button(k, nk_rect(x, y, 54.0f, h), "Undo", EDK_QUIET, u != NULL, tip))
        undo(d, 0);
    x += 56.0f;
    gm_str_init(&s, tip, sizeof tip);
    gm_str_puts(&s, v != NULL ? "Do again: " : "Nothing to do again");
    gm_str_puts(&s, v != NULL ? v : "");
    gm_str_puts(&s, v != NULL ? "  (Ctrl+Shift+Z)" : "");
    if (edk_button(k, nk_rect(x, y, 54.0f, h), "Redo", EDK_QUIET, v != NULL, tip))
        undo(d, 1);
    x += 66.0f;
    right -= 64.0f;
    if (edk_button(k, nk_rect(right, y, 64.0f, h), "Save", dirty ? EDK_PRIMARY : EDK_PLAIN, dirty,
                   !dirty ? "Everything is saved" : d->home && on_line ? "Save it on the server, where it is from (Ctrl+S)" : "Save it (Ctrl+S)"))
        (void)edd_save(d);
    /* What is open, and whether it is safe: set apart from the buttons, and always as wide. */
    room = r.w < 1000.0f ? 300.0f : 420.0f;
    if (d->open) {
        char state[48];
        int n = dirty ? d->o->changes(d->ud) : 0;
        float sw, nw;
        gm_str_init(&s, state, sizeof state);
        if (!d->path[0] && !d->home && !d->name[0])
            gm_str_puts(&s, "not saved yet");
        else if (n > 0) {
            gm_str_u64(&s, (uint64_t)n);
            gm_str_puts(&s, n == 1 ? " change" : " changes");
        } else
            gm_str_puts(&s, dirty ? "changed" : d->path[0] ? "saved" : "no changes");
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, d->name[0] ? d->name : "New ");
        gm_str_puts(&s, d->name[0] ? "" : d->o->what);
        nk_stroke_line(k->cv, x + 2.5f, r.y + 11.0f, x + 2.5f, r.y + r.h - 11.0f, 1.0f, GW_LINE);
        x += 16.0f;
        room -= 16.0f;
        sw = gw_text_w(k->f.f->small, state) + 12.0f;
        nw = gw_text_w(k->f.f->bold, z) + 1.0f;
        nw = nw < room - sw ? nw : room - sw;
        edk_label(k, nk_rect(x, y, nw, h), z, k->f.f->bold, GW_TEXT, 0);
        edk_label(k, nk_rect(x + nw + 10.0f, y + 1.0f, sw, h), state, k->f.f->small, dirty ? GW_WARN : GW_DIM, 0);
        edk_tip(k, nk_rect(x, y, room, h), d->path[0] ? d->path : d->home ? "In the server's library" : "It has no file yet");
    }
    x += room + 10.0f;
    id = edk_picked(k, OWNER_FILE);
    d->k->picked_owner = id >= 100 ? OWNER_FILE : d->k->picked_owner;
    d->k->picked = id >= 100 ? id : d->k->picked;
    switch (id) {
    case M_NEW: edd_new(d); break;
    case M_OPEN: open_file(d); break;
    case M_LIBRARY: edd_library(d, b); break;
    case M_SAVE: (void)edd_save(d); break;
    case M_SAVE_AS: save_as(d); break;
    case M_SERVER: to_server(d, 0); break;
    case M_USE: to_server(d, 1); break;
    case M_EXPORT: export(d); break;
    default: break;
    }
    id = edk_picked(k, OWNER_LIB);
    if (id > 0 && (size_t)id <= sbxc_get(sbw_box(d->w))->nfiles) {
        gw_copy(d->down_name, sizeof d->down_name, sbxc_get(sbw_box(d->w))->files[id - 1].name);
        d->down = sbw_download(d->w, d->o->kind, d->down_name);
        if (d->down)
            say(d, SBW_NOTE, "Fetching ", d->down_name, " from the server.");
    }
    return nk_rect(x, r.y, right - 8.0f - x, r.h);
}

int edd_picked(edd *d) { return edk_picked(d->k, OWNER_FILE); }

static void forget(void *ud, int a)
{
    if (a == 0)
        eds_drop(&((edd *)ud)->save);
}

float edd_offer(edd *d, struct nk_rect r)
{
    edk *k = d->k;
    char name[FL_NAME], age[40], z[FL_NAME + 140];
    gm_str s;
    float h = 44.0f;
    if (!eds_offer(&d->save, name, sizeof name, age, sizeof age))
        return 0.0f;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "The last time this window did not close properly. Not saved then: ");
    gm_str_puts(&s, name[0] ? name : "a new ");
    gm_str_puts(&s, name[0] ? "" : d->o->what);
    gm_str_puts(&s, ", ");
    gm_str_puts(&s, age);
    gm_str_putc(&s, '.');
    nk_fill_rect(k->cv, nk_rect(r.x, r.y, r.w, h), 0.0f, GW_CARD);
    nk_fill_rect(k->cv, nk_rect(r.x, r.y, 3.0f, h), 0.0f, GW_WARN);
    nk_stroke_line(k->cv, r.x, r.y + h - 0.5f, r.x + r.w, r.y + h - 0.5f, 1.0f, GW_LINE);
    edk_label(k, nk_rect(r.x + 16.0f, r.y, r.w - 250.0f, h), z, k->f.f->ui, GW_TEXT, 0);
    edk_tip(k, nk_rect(r.x + 16.0f, r.y, r.w - 250.0f, h), z);
    if (edk_button(k, nk_rect(r.x + r.w - 116.0f, r.y + 8.0f, 104.0f, 28.0f), "Bring it back", EDK_PRIMARY, 1, "Go on where you were"))
        when_safe(d, EDD_LEFT);
    if (edk_button(k, nk_rect(r.x + r.w - 226.0f, r.y + 8.0f, 104.0f, 28.0f), "Throw away", EDK_PLAIN, 1, NULL)) {
        sbw_question q;
        memset(&q, 0, sizeof q);
        q.title = "Throw that work away?";
        q.text = "It was never saved, so it cannot be brought back afterwards.";
        q.answer[0] = "Throw away";
        q.answer[1] = "Keep it";
        q.danger = 0;
        q.done = forget;
        q.ud = d;
        sbw_ask(d->w, &q);
    }
    return h;
}
