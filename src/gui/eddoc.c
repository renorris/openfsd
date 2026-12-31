/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The file an editor of the sweatbox window has open (eddoc.h). */
#include "gui/eddoc.h"

#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "core/text.h"
#include "gui/fetch.h"
#include "gui/platform.h"
#include "sweatbox/native.h"
#include "text/gui.h"

enum { OWNER_FILE = 900, OWNER_LIB = 901 };
enum { M_NEW = 1, M_OPEN, M_LIBRARY, M_SAVE, M_SAVE_AS, M_USE, M_EXPORT, M_DELETE };

#define LOST_SHOWN 16u
#define LOST_ASKED 8u      /* of what was not read, in the question */
#define LOST_KEPT 40u      /* ... in the copy for a crash */
enum { ED_LOST = 1, ED_OTHER = 2 }; /* why saving over the file has to be asked about */

/* ---- the copy for a crash --------------------------------------------------------------------- */

static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }

static uint64_t hash_of(const char *p, size_t n)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ (unsigned char)p[i]) * 1099511628211ull;
    return h;
}

typedef struct {
    const edd *d;
    buf *b;
    int n;
    unsigned long sum;
} texts;

static void put_text(void *ud, int id, unsigned long about, const char *text, const char *refused)
{
    texts *t = ud;
    const edd_ops *o = t->d->o;
    if (o->about_out != NULL)
        about = o->about_out(t->d->ud, id, about);
    buf_puts(t->b, t->n++ > 0 ? ",{\"id\":" : "{\"id\":");
    buf_put_i64(t->b, id);
    buf_puts(t->b, ",\"of\":");
    buf_put_u64(t->b, about & 0xffffffffu);
    buf_puts(t->b, ",\"text\":");
    json_put_string(t->b, text);
    if (refused[0]) {
        buf_puts(t->b, ",\"why\":");
        json_put_string(t->b, refused);
    }
    buf_puts(t->b, "}");
}

static void sum_text(void *ud, int id, unsigned long about, const char *text, const char *refused)
{
    texts *t = ud;
    (void)refused;
    t->sum = t->sum * 31ul + (unsigned long)id + about + (unsigned long)hash_of(text, strlen(text));
}

/* What else there is to know of the document, as members for the copy's first line. */
static void put_more(edd *d, buf *b)
{
    texts t;
    size_t i, n;
    int k;
    memset(&t, 0, sizeof t);
    t.d = d;
    t.b = b;
    if (d->have_disk) {
        buf_puts(b, ",\"disk\":\"");
        buf_put_u64(b, d->disk);
        buf_puts(b, "\"");
    }
    for (k = 0; k < 2; k++) {
        buf_puts(b, k ? ",\"changed\":[" : ",\"lost\":[");
        for (i = n = 0; i < d->lost.n && n < LOST_KEPT / 2u; i++)
            if ((d->lost.v[i].severity == SBX_ERROR) == (k == 0)) {
                if (n++ > 0)
                    buf_puts(b, ",");
                json_put_string(b, d->lost.v[i].text);
            }
        buf_puts(b, "]");
    }
    buf_puts(b, ",\"texts\":[");
    (void)edk_pending(d->k, d->o->ours, put_text, &t);
    buf_puts(b, "]");
}

/* The document's state with what is typed, and the copy of it: when it is time,
 * at once, or at once if there is none of this state. 0, or EDS_NOT_MADE or -1: it cannot be kept, said once. */
enum { ED_IN_TIME = 0, ED_NOW, ED_IF_NONE };
static int keep_copy(edd *d, double now, int busy, int when)
{
    texts t;
    char name[FL_NAME];
    unsigned long rev = d->o->rev(d->ud);
    int typed, dirty, rc;
    buf more;
    memset(&t, 0, sizeof t);
    typed = d->open ? edk_pending(d->k, d->o->ours, sum_text, &t) : 0;
    dirty = d->open && (typed > 0 || d->o->dirty(d->ud));
    if (when == ED_IF_NONE && !dirty)
        eds_clear(&d->save);
    if (when == ED_IF_NONE && (!dirty || (d->save.there && d->save.rev == rev * 31ul + t.sum)))
        return 0;
    if (when == ED_IN_TIME && (!dirty || (d->save.since < 0.0 && d->save.there && d->save.rev == rev * 31ul + t.sum)))
        return eds_poll(&d->save, now, rev * 31ul + t.sum, dirty, busy, d->o->write, d->ud, d->path, d->name, "");
    buf_init(&more, 1u << 20);
    put_more(d, &more);
    buf_put(&more, "", 1);
    gw_copy(name, sizeof name, d->name);
    if (more.err)
        rc = EDS_NOT_MADE;
    else if (when != ED_IN_TIME)
        rc = eds_now(&d->save, rev * 31ul + t.sum, d->o->write, d->ud, d->path, name, (const char *)more.p);
    else
        rc = eds_poll(&d->save, now, rev * 31ul + t.sum, dirty, busy, d->o->write, d->ud, d->path, name, (const char *)more.p);
    buf_free(&more);
    return rc;
}

/* The copy's first line again, once its document is open. */
static void take_more(edd *d, slice head)
{
    static json_tok t[EDS_TOKENS];
    static char text[EDK_TEXT];
    char z[sizeof ((sbx_issue *)0)->text], why[EDK_WHY];
    int n = json_parse(head, t, EDS_TOKENS), i, j, k;
    int64_t id, of;
    if (n < 1 || t[0].kind != JSON_OBJECT)
        return;
    i = json_get(t, 0, "disk");
    if (i >= 0 && json_string(&t[i], z, sizeof z) == 0 && slice_to_u64(slice_cstr(z), 10, &d->disk) == 0)
        d->have_disk = 1;
    for (k = 0; k < 2; k++) {
        i = json_get(t, 0, k ? "changed" : "lost");
        for (j = 0; i >= 0 && t[i].kind == JSON_ARRAY && j < t[i].size; j++)
            if (json_string(&t[json_at(t, i, j)], z, sizeof z) == 0)
                sbx_issue_add(&d->lost, k ? SBX_WARN : SBX_ERROR, 0, -1, -1, "%s", z);
    }
    i = json_get(t, 0, "texts");
    for (j = 0; i >= 0 && t[i].kind == JSON_ARRAY && j < t[i].size; j++) {
        int x = json_at(t, i, j), a, b, c;
        unsigned long about;
        if (t[x].kind != JSON_OBJECT || (a = json_get(t, x, "id")) < 0 || (b = json_get(t, x, "of")) < 0 || (c = json_get(t, x, "text")) < 0 ||
            json_int(&t[a], 1, 250, &id) != 0 || json_int(&t[b], 0, 0xffffffff, &of) != 0 || json_string(&t[c], text, sizeof text) != 0 ||
            !d->o->ours((int)id))
            continue;
        about = (unsigned long)of;
        if (d->o->about_in != NULL && about != 0 && (about = d->o->about_in(d->ud, (int)id, about)) == 0)
            continue;
        c = json_get(t, x, "why");
        if (c < 0 || json_string(&t[c], why, sizeof why) != 0)
            why[0] = '\0';
        edk_retype(d->k, (int)id, about, text, why);
    }
}

int edd_waits(const edd *d) { return d->save.nleft > 0; }

void edd_init(edd *d, sbw *w, edk *k, const edd_ops *o, void *ud)
{
    memset(d, 0, sizeof *d);
    d->w = w;
    d->k = k;
    d->o = o;
    d->ud = ud;
    sbx_issues_init(&d->lost);
    eds_open(&d->save, sbw_dir(w), o->what);
}

void edd_free(edd *d)
{
    char z[FL_NAME];
    /* the window asked about unsaved changes before it closed; if it did not, they stay for the next start */
    if (sbw_closed(d->w) || !edd_unsaved(d, z, sizeof z))
        eds_clear(&d->save);
    else
        (void)keep_copy(d, 0.0, 0, ED_NOW);
    eds_end(&d->save);
    sbx_issues_free(&d->lost);
    free(d->lib);
    d->lib = NULL;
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

/* A text of the locale with placeholders in the status line. One without them goes to sbw_say as it is. */
static void say(edd *d, int level, const char *fmt, ...) TEXT_PRINTF(3, 4);
static void say(edd *d, int level, const char *fmt, ...)
{
    char z[FL_NAME + 600];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(z, sizeof z, fmt, ap);
    va_end(ap);
    sbw_say(d->w, level, z);
}

static int is_airport(const edd *d) { return d->o->kind == V2_SBX_F_AIRPORT; }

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
        gw_copy(why, cap, T(gui_edit_server_name_bad));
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
    sbx_issues_free(&d->lost);
    sbx_issues_init(&d->lost);
    d->have_disk = d->sure = 0;
    d->there_changed = 0;
    d->doc++;
    d->open = 1;
    d->home = 0;
}

/* What is known of its file in the server's library: its place in the list, or -1. */
static int shelved(const edd *d, const char *name)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    size_t i;
    for (i = 0; name[0] && i < v->nfiles; i++)
        if (v->files[i].kind == d->o->kind && strcmp(v->files[i].name, name) == 0)
            return (int)i;
    return -1;
}

static int say_lost(edd *d, const char *called);

static void load(edd *d, const char *path, const char *name, slice text, const buf *left)
{
    char why[EDK_WHY];
    int saved = left == NULL;
    char brief[64];
    const char *called = in_short(name, brief);
    sbx_issues bad;
    why[0] = '\0';
    sbx_issues_init(&bad);
    if (d->o->load(d->ud, text, path, saved, &bad, why, sizeof why) != 0) {
        if (why[0])
            say(d, SBW_ERROR, T(gui_edit_open_refused), called, why);
        else
            say(d, SBW_ERROR, T(gui_edit_open_failed), called);
        sbx_issues_free(&bad);
        if (path[0] && saved)
            sbw_forget(d->w, path);
        return;
    }
    edk_drop(d->k);
    set_from(d, path, name);
    sbx_issues_free(&d->lost);
    d->lost = bad; /* moved */
    if (saved && path[0]) {
        d->disk = hash_of(text.p, text.n);
        d->have_disk = 1;
    }
    if (path[0] == '\0' && saved) { /* from the server: there it is, and there it is saved */
        gw_copy(d->server, sizeof d->server, name);
        if (shelved(d, name) >= 0) { /* else the session had it from somebody's X-Plane */
            gw_copy(d->there, sizeof d->there, name);
            d->there_size = text.n;
            d->home = 1;
        }
    }
    if (left != NULL) {
        take_more(d, buf_slice(left));
        if (name[0])
            say(d, SBW_GOOD, T(gui_edit_open_back), called);
        else
            sbw_say(d->w, SBW_GOOD, T(gui_edit_open_back_new));
    } else if (say_lost(d, called))
        ;
    else if (fl_ext(name, d->o->old_ext) > 0)
        say(d, SBW_NOTE, T(gui_edit_open_done_old), called, d->o->ext);
    else
        say(d, SBW_NOTE, T(gui_edit_open_done), called);
}

/* How many parts of a file were not read [0], and how many were changed in reading it [1]. */
static void count_lost(const sbx_issues *bad, size_t n[2], size_t first[2])
{
    size_t i;
    n[0] = n[1] = first[0] = first[1] = 0;
    for (i = 0; i < bad->n; i++) {
        int k = bad->v[i].severity == SBX_ERROR ? 0 : bad->v[i].severity == SBX_WARN ? 1 : 2;
        if (k < 2 && n[k]++ == 0)
            first[k] = i;
    }
}

/* What is wrong in a file, and where. */
static void in_words(const sbx_issue *i, char *out, size_t cap)
{
    if (i->line > 0)
        (void)text_snprintf(out, cap, T(gui_edit_lost_at_line), i->line, i->text);
    else
        gw_copy(out, cap, i->text);
}

/* The file is open: what of it is not here as it was. 0: nothing. */
static int say_lost(edd *d, const char *called)
{
    size_t n[2], first[2];
    char what[sizeof ((sbx_issue *)0)->text + 40];
    int k, more;
    count_lost(&d->lost, n, first);
    k = n[0] > 0 ? 0 : 1; /* what is lost comes first */
    if (n[k] == 0)
        return 0;
    in_words(&d->lost.v[first[k]], what, sizeof what);
    more = (int)(n[0] + n[1] - 1u);
    if (more == 0)
        say(d, SBW_WARN, k == 0 ? T(gui_edit_open_not_read) : T(gui_edit_open_changed), called, what);
    else if (k == 0)
        say(d, SBW_WARN, TN(gui_edit_open_not_read_more, more), called, what, more);
    else
        say(d, SBW_WARN, TN(gui_edit_open_changed_more, more), called, what, more);
    return 1;
}

/* "3 parts of the file could not be read:" and what they are. over: for the question before the file is written over. */
static void lost_list(const edd *d, int over, char *out, size_t cap)
{
    size_t n[2], first[2], i, shown = 0;
    char z[EDK_WHY];
    gm_str s;
    int k;
    count_lost(&d->lost, n, first);
    gm_str_init(&s, out, cap);
    for (k = 0; k < 2; k++) {
        int m = (int)n[k];
        if (m == 0)
            continue;
        if (k == 0 && over)
            (void)text_snprintf(z, sizeof z, TN(gui_edit_over_not_read, m), m);
        else if (k == 0)
            (void)text_snprintf(z, sizeof z, TN(gui_edit_lost_not_read, m), m);
        else if (over)
            (void)text_snprintf(z, sizeof z, TN(gui_edit_over_changed, m), m);
        else
            (void)text_snprintf(z, sizeof z, TN(gui_edit_lost_changed, m), m);
        gm_str_puts(&s, z);
        gm_str_putc(&s, '\n');
        for (i = 0; i < d->lost.n && shown < LOST_ASKED; i++)
            if ((d->lost.v[i].severity == SBX_ERROR && k == 0) || (d->lost.v[i].severity == SBX_WARN && k == 1)) {
                in_words(&d->lost.v[i], z, sizeof z);
                gm_str_puts(&s, "- ");
                gm_str_puts(&s, z);
                gm_str_putc(&s, '\n');
                shown++;
            }
    }
    if (n[0] + n[1] > shown) {
        int m = (int)(n[0] + n[1] - shown);
        (void)text_snprintf(z, sizeof z, TN(gui_edit_lost_more, m), m);
        gm_str_puts(&s, "- ");
        gm_str_puts(&s, z);
        gm_str_putc(&s, '\n');
    }
}

static void go_on(edd *d)
{
    int then = d->then;
    d->then = EDD_NOTHING;
    if (then == EDD_NEW) {
        edk_drop(d->k);
        d->o->fresh(d->ud);
        set_from(d, "", "");
    } else if (then == EDD_LOAD)
        load(d, d->from, d->from_name, slice_make(d->text, d->ntext), NULL);
    else if (then == EDD_LEFT) {
        buf b, head;
        unsigned was = d->doc;
        char path[FL_PATH], name[FL_NAME];
        buf_init(&b, EDS_MAX);
        buf_init(&head, EDS_MAX);
        if (eds_take(&d->save, &b, path, sizeof path, name, sizeof name, &head) == 0) {
            load(d, path, name, buf_slice(&b), &head);
            if (d->doc != was) { /* it is this window's unsaved work now: the old copy goes when there is a new one */
                if (keep_copy(d, 0.0, 0, ED_NOW) == 0)
                    eds_drop(&d->save);
                else
                    sbw_say(d->w, SBW_WARN, T(gui_edit_left_not_kept));
            }
        } else
            sbw_say(d->w, SBW_ERROR, T(gui_edit_left_unreadable));
        buf_free(&b);
        buf_free(&head);
    } else if (then == EDD_OTHER && d->other != NULL)
        d->other(d->ud);
    free(d->text);
    d->text = NULL;
}

static void answered(void *ud, int a)
{
    edd *d = ud;
    int rc = a == 1 ? 0 : a != 0 ? -1 : edd_save_to_close(d);
    if (rc == 0)
        go_on(d);
    else if (rc < 0) {
        d->then = EDD_NOTHING;
        free(d->text);
        d->text = NULL;
    } /* else the dialog goes on with it (save_ended) */
}

static void when_safe(edd *d, int then)
{
    sbw_question q;
    char title[FL_NAME + 160], name[FL_NAME];
    d->then = then;
    (void)edk_flush(d->k);
    if (!edd_unsaved(d, name, sizeof name)) {
        go_on(d);
        return;
    }
    memset(&q, 0, sizeof q);
    if (d->name[0]) {
        (void)text_snprintf(title, sizeof title, T(gui_edit_save_changes), d->name);
        q.title = title;
    } else
        q.title = is_airport(d) ? T(gui_edit_save_changes_airport) : T(gui_edit_save_changes_scenario);
    q.text = T(gui_edit_save_changes_text);
    q.answer[0] = T(gui_edit_save_yes);
    q.answer[1] = T(gui_edit_save_no);
    q.answer[2] = T(gui_edit_save_cancel);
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
    set_from(d, "", "");
}

int edd_file(edd *d, const char *path, const char *name, slice text)
{
    char *t = malloc(text.n + 1u);
    if (t == NULL)
        return 0;
    if (text.n > 0)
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
    if (!d->open || (!d->o->dirty(d->ud) && edk_pending(d->k, d->o->ours, NULL, NULL) == 0))
        return 0;
    if (d->name[0])
        gw_copy(name, cap, d->name);
    else
        gw_copy(name, cap, is_airport(d) ? T(gui_edit_save_unnamed_airport) : T(gui_edit_save_unnamed_scenario));
    return 1;
}

int edd_named(const edd *d, char *name, size_t cap)
{
    if (!d->open)
        return 0;
    gw_copy(name, cap, d->name[0] ? d->name : is_airport(d) ? T(gui_edit_bar_new_airport) : T(gui_edit_bar_new_scenario));
    return 1;
}

/* ---- saving -------------------------------------------------------------------------------- */

/* It cannot be written as it is. */
static void not_made(edd *d, int sending, int rc)
{
    const char *z;
    if (rc != SBX_TOO_LARGE)
        z = sending ? T(gui_edit_save_not_sent_memory) : T(gui_edit_save_not_saved_memory);
    else if (d->o->tangled != NULL && d->o->tangled(d->ud))
        z = sending ? T(gui_edit_save_not_sent_tangled) : T(gui_edit_save_not_saved_tangled);
    else if (is_airport(d))
        z = sending ? T(gui_edit_save_not_sent_large_airport) : T(gui_edit_save_not_saved_large_airport);
    else
        z = sending ? T(gui_edit_save_not_sent_large_scenario) : T(gui_edit_save_not_saved_large_scenario);
    sbw_say(d->w, SBW_ERROR, z);
}

static int save_to(edd *d, const char *path)
{
    buf b;
    int rc = -1, made;
    buf_init(&b, SBX_FILE_MAX);
    made = d->o->write(d->ud, &b);
    if (made != 0)
        not_made(d, 0, made);
    else if (sbw_store(d->w, path, b.p, b.len) == 0) {
        rc = 0;
        d->o->saved(d->ud);
        gw_copy(d->path, sizeof d->path, path);
        gw_copy(d->name, sizeof d->name, fl_leaf(path, plat_is_windows()));
        d->home = 0;
        d->disk = hash_of((const char *)b.p, b.len);
        d->have_disk = 1;
        d->sure = 0;
        sbx_issues_free(&d->lost); /* the file is what is here now */
        sbx_issues_init(&d->lost);
        if (edk_pending(d->k, d->o->ours, NULL, NULL) > 0)
            say(d, SBW_WARN, T(gui_edit_save_saved_but_field), d->name);
    }
    buf_free(&b);
    return rc;
}

/* 1: what is typed in some field is in no file, and would be gone. */
static int left_behind(edd *d)
{
    if (edk_pending(d->k, d->o->ours, NULL, NULL) == 0)
        return 0;
    sbw_say(d->w, SBW_WARN, T(gui_edit_save_rest_saved));
    return 1;
}

/* A save that took its time has ended: what waited for it goes on, or not. */
static void save_ended(edd *d, int ok)
{
    int closing = d->asked_save;
    d->asked_save = d->saving = d->sure = 0;
    if (ok && (closing || d->then != EDD_NOTHING) && left_behind(d))
        ok = 0;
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
    char name[FL_NAME];
    file_name(d, d->o->ext, name, sizeof name);
    memset(&a, 0, sizeof a);
    a.save = 1;
    a.title = is_airport(d) ? T(gui_edit_save_title_airport) : T(gui_edit_save_title_scenario);
    a.what = is_airport(d) ? T(gui_edit_open_files_airport) : T(gui_edit_open_files_scenario);
    a.exts = d->o->ext;
    a.name = name;
    a.ext = d->o->ext;
    a.done = saved_as;
    a.ud = d;
    sbw_file(d->w, &a);
}

static void to_server(edd *d, int use);

static void over_it(void *ud, int a)
{
    edd *d = ud;
    if (a == 0)
        save_as(d);
    else if (a == 1) {
        int rc;
        d->sure |= d->asking;
        rc = edd_save(d);
        if (rc != 1)
            save_ended(d, rc == 0);
    } else
        save_ended(d, 0);
}

/* Is there something in the file that saving would destroy? there: the one on the server, else the one on this computer. Asks,
 * once for each reason. 1: asked. */
static int asks_first(edd *d, int there)
{
    sbw_question q;
    char title[FL_NAME + 160], z[3600];
    size_t n[2], first[2];
    count_lost(&d->lost, n, first);
    memset(&q, 0, sizeof q);
    if (n[0] + n[1] > 0 && !(d->sure & ED_LOST) && (there ? d->home : d->path[0] != '\0')) { /* else the original stays */
        d->asking = ED_LOST;
        lost_list(d, 1, z, sizeof z);
        q.answer[1] = T(gui_edit_over_anyway);
    } else if (!there && d->path[0] && d->have_disk && !(d->sure & ED_OTHER) && plat_exists(d->path, NULL)) {
        buf b;
        int same;
        buf_init(&b, 16u * SBX_FILE_MAX);
        same = gft_read(d->path, 16u * SBX_FILE_MAX, &b) == 0 && hash_of((const char *)b.p, b.len) == d->disk;
        buf_free(&b);
        if (same)
            return 0;
        d->asking = ED_OTHER;
        gw_copy(z, sizeof z, T(gui_edit_over_other_program));
        q.answer[1] = T(gui_edit_over_over);
    } else if (there && d->there_changed != 0 && !(d->sure & ED_OTHER)) {
        const sbxc_view *v = sbxc_get(sbw_box(d->w));
        int i = shelved(d, d->there);
        if (i < 0 || (v->files[i].changed == d->there_changed && v->files[i].size == d->there_size))
            return 0;
        d->asking = ED_OTHER;
        gw_copy(z, sizeof z, T(gui_edit_over_on_server));
        q.answer[1] = T(gui_edit_over_over);
    } else
        return 0;
    (void)text_snprintf(title, sizeof title, T(gui_edit_over_title), d->name);
    q.title = title;
    q.text = z;
    q.answer[0] = T(gui_edit_over_save_as);
    q.answer[2] = T(gui_edit_over_cancel);
    q.danger = 1;
    q.done = over_it;
    q.ud = d;
    sbw_ask(d->w, &q);
    return 1;
}

int edd_save_to_close(edd *d)
{
    int rc = edd_save(d);
    return rc == 0 && left_behind(d) ? -1 : rc;
}

int edd_save(edd *d)
{
    const int there = sbw_can_send(d->w); /* on the server, also what came from a file: a file is for "Save as a file" */
    (void)edk_flush(d->k);
    if (asks_first(d, there))
        return 1;
    if (there) {
        if (d->up) {
            sbw_say(d->w, SBW_WARN, T(gui_edit_server_why_not_busy));
            return -1;
        }
        d->saving = 1;
        to_server(d, 0);
        return d->saving ? 1 : -1;
    }
    if (d->path[0])
        return save_to(d, d->path);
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
    a.title = T(gui_edit_export_title);
    a.what = T(gui_edit_export_files);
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
    char z[4000], more[EDK_WHY];
    gm_str s;
    size_t i;
    sbx_issues_init(&lost);
    buf_init(&b, SBX_FILE_MAX);
    (void)edk_flush(d->k);
    if (d->o->old(d->ud, &b, &lost) != 0 || (d->old_text = malloc(b.len + 1u)) == NULL) {
        if (lost.n > 0)
            say(d, SBW_ERROR, T(gui_edit_export_refused), lost.v[lost.n - 1u].text);
        else
            sbw_say(d->w, SBW_ERROR, T(gui_edit_export_refused_errors));
        goto out;
    }
    memcpy(d->old_text, b.p, b.len);
    d->old_n = b.len;
    if (lost.n == 0) {
        old_ok(d, 0);
        goto out;
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, T(gui_edit_export_text));
    gm_str_putc(&s, '\n');
    for (i = 0; i < lost.n && i < LOST_SHOWN; i++) {
        gm_str_puts(&s, "- ");
        gm_str_puts(&s, lost.v[i].text);
        gm_str_putc(&s, '\n');
    }
    if (lost.n > LOST_SHOWN) {
        int m = (int)(lost.n - LOST_SHOWN);
        (void)text_snprintf(more, sizeof more, TN(gui_edit_export_more, m), m);
        gm_str_puts(&s, "- ");
        gm_str_puts(&s, more);
        gm_str_putc(&s, '\n');
    }
    gm_str_puts(&s, T(gui_edit_export_text_end));
    memset(&q, 0, sizeof q);
    q.title = T(gui_edit_export_title);
    q.text = z;
    q.answer[0] = T(gui_edit_export_yes);
    q.answer[1] = T(gui_edit_export_cancel);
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
    free(d->lib); /* the names: the list can change while the menu is open */
    d->lib = calloc(v->nfiles + 1u, sizeof *d->lib);
    d->nlib = 0;
    if (it == NULL || d->lib == NULL) {
        free(it);
        return;
    }
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == d->o->kind) {
            memcpy(d->lib[d->nlib++], v->files[i].name, sizeof d->lib[0]);
            it[n].text = v->files[i].name;
            it[n].note = v->files[i].owner;
            it[n].id = (int)n + 1;
            n++;
        }
    edk_menu(d->k, OWNER_LIB, at, it, n, 260.0f);
    free(it);
}

static void upload(edd *d, int use)
{
    buf b;
    int made;
    if (d->up) {
        sbw_say(d->w, SBW_WARN, T(gui_edit_server_why_not_busy));
        return;
    }
    (void)edk_flush(d->k);
    buf_init(&b, SBX_FILE_MAX);
    server_name(d, d->up_name);
    made = (use && d->o->send != NULL ? d->o->send : d->o->write)(d->ud, &b);
    if (made != 0)
        not_made(d, 1, made);
    else {
        d->up = sbw_upload(d->w, d->o->kind, d->up_name, b.p, b.len);
        d->use_after = use;
        d->up_rev = d->o->rev(d->ud);
        d->up_doc = d->doc;
        d->up_size = b.len;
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
    char name[V2_SBX_FILENAME_MAX + 1], z[EDK_WHY];
    sbw_question q;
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
        say(d, SBW_ERROR, T(gui_edit_server_not_yours), name);
        d->saving = 0;
        return;
    }
    d->use_after = use;
    (void)text_snprintf(z, sizeof z, T(gui_edit_server_replace_text), name);
    memset(&q, 0, sizeof q);
    q.title = T(gui_edit_server_replace_title);
    q.text = z;
    q.answer[0] = T(gui_edit_server_replace);
    q.answer[1] = T(gui_edit_server_cancel);
    q.danger = 0;
    q.done = put_there;
    q.ud = d;
    sbw_ask(d->w, &q);
}

/* How a command ended: 1 done, -1 refused (text: why), 0 not yet. */
enum { ED_NO_ANSWER = -2 }; /* there was one, or none: it is not among the lines that are kept */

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
    return ED_NO_ANSWER;
}

/* What was just saved there, into the session. */
static void use_it(edd *d)
{
    char line[V2_SBX_FILENAME_MAX + 16];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, d->o->what);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, d->up_name);
    d->use = sbw_send(d->w, 0, line);
}

static void use_now(void *ud, int a)
{
    if (a == 0)
        use_it(ud);
}

/* An airport that the session has was changed: the session goes on with what it had, unless somebody says so. With aircraft there it
 * cannot be another one. */
static void ask_use(edd *d)
{
    const sbx_apt *is = is_airport(d) ? sbw_apt(d->w, SBW_APT_EDITOR, NULL) : NULL;
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    const sbxc_airport *a = is != NULL && is->icao[0] != '\0' ? sbxc_airport_of(sbw_box(d->w), is->icao) : NULL;
    sbw_question q;
    char z[EDK_WHY];
    if (a == NULL || !sbw_can_send(d->w) || sbw_modal(d->w) || (v->server.max_airports > 0 ? a->r.aircraft > 0 : v->nac > 0))
        return;
    (void)text_snprintf(z, sizeof z, T(gui_edit_server_use_now_text), d->up_name, a->r.icao);
    memset(&q, 0, sizeof q);
    q.title = T(gui_edit_server_use_now_title);
    q.text = z;
    q.answer[0] = T(gui_edit_server_use_now);
    q.answer[1] = T(gui_edit_server_use_later);
    q.danger = -1;
    q.done = use_now;
    q.ud = d;
    sbw_ask(d->w, &q);
}

void edd_transfers(edd *d)
{
    const char *z = "";
    char *data;
    size_t n;
    int i, r = ended(d, d->up, &z), front = sbw_tab_shown(d->w) == (d->o->kind == V2_SBX_F_AIRPORT ? SBW_AIRPORT : SBW_SCENARIO);
    if (r != 0) {
        int waits = d->saving, whole = d->up_doc == d->doc && d->up_rev == d->o->rev(d->ud);
        d->up = 0;
        if (r > 0 && d->up_doc == d->doc) {
            gw_copy(d->there, sizeof d->there, d->up_name);
            d->there_size = d->up_size;
            d->there_changed = 0; /* as the next list has it */
        }
        if (r > 0 && d->up_doc == d->doc && (d->path[0] == '\0' || waits)) { /* from now on the library is where it is kept */
            d->home = 1;
            d->path[0] = '\0';
            d->have_disk = 0;
            gw_copy(d->name, sizeof d->name, d->up_name);
            gw_copy(d->server, sizeof d->server, d->up_name);
            if (whole)
                d->o->saved(d->ud);
            sbx_issues_free(&d->lost);
            sbx_issues_init(&d->lost);
        }
        if (r == ED_NO_ANSWER)
            say(d, SBW_ERROR, T(gui_edit_server_save_no_answer), d->up_name);
        else if (r < 0)
            say(d, SBW_ERROR, T(gui_edit_server_save_refused), z);
        else if (d->use_after) {
            use_it(d);
        } else {
            say(d, SBW_GOOD, T(gui_edit_server_saved), d->up_name);
            if (front && !d->asked_save && d->then == EDD_NOTHING) /* nothing waits for it */
                ask_use(d);
        }
        if (waits)
            save_ended(d, r > 0 && whole);
    }
    r = ended(d, d->use, &z);
    if (r != 0) {
        d->use = 0;
        if (r == ED_NO_ANSWER)
            say(d, SBW_ERROR, T(gui_edit_server_use_no_answer), d->up_name);
        else if (r < 0)
            say(d, SBW_ERROR, T(gui_edit_server_use_refused), z);
        else {
            say(d, SBW_GOOD, T(gui_edit_server_used), d->up_name);
            if (front) { /* else the user is somewhere else by now, and stays there */
                if (is_airport(d))
                    sbw_gave(d->w, d->up_name);
                sbw_go(d->w, SBW_CONTROL);
            }
        }
    }
    r = ended(d, d->rm, &z);
    if (r != 0) {
        d->rm = 0;
        if (r == -1)
            say(d, SBW_ERROR, T(gui_edit_server_delete_refused), z);
        else if (r > 0) { /* what is open stays, and can be saved again */
            say(d, SBW_GOOD, T(gui_edit_server_deleted), d->there);
            d->there[0] = '\0';
            d->home = 0;
        }
    }
    if (d->there_changed == 0 && d->up == 0 && (i = shelved(d, d->there)) >= 0 && sbxc_get(sbw_box(d->w))->files[i].size == d->there_size)
        d->there_changed = sbxc_get(sbw_box(d->w))->files[i].changed;
    if (!front) {
        edk_leave(d->k);
        (void)keep_copy(d, 0.0, 0, ED_IF_NONE); /* it has no frames now in which that would be done in time */
        return; /* opening something can ask a question: when the user is back */
    }
    if (d->down && sbw_take(d->w, d->down, &data, &n)) {
        d->down = 0;
        (void)edd_file(d, "", d->down_name, slice_make(data, n));
        free(data);
    } else if ((r = ended(d, d->down, &z)) != 0) {
        d->down = 0;
        if (r == -1)
            say(d, SBW_ERROR, T(gui_edit_server_fetch_refused), z);
        else
            say(d, SBW_ERROR, T(gui_edit_server_fetch_no_answer), d->down_name);
    }
}

/* Why nothing can go to the server now, or into the session. "": it can. */
static const char *why_not(const edd *d, int session)
{
    const sbxc_view *v = sbxc_get(sbw_box(d->w));
    if (d->up || d->use)
        return T(gui_edit_server_why_not_busy);
    switch (sbw_net(d->w, NULL)) {
    case SBW_NO_NET: return T(gui_edit_server_why_not_no_network);
    case SBW_CONNECTING: return T(gui_edit_server_why_not_connecting);
    case SBW_ONLINE: break;
    default: return T(gui_edit_server_why_not_offline);
    }
    switch (v->state) {
    case SBXC_READY: break;
    case SBXC_UNSUPPORTED: return T(gui_edit_server_why_not_no_sweatbox);
    case SBXC_OFF: return T(gui_edit_server_why_not_switched_off);
    case SBXC_FORBIDDEN: return T(gui_edit_server_why_not_forbidden);
    default: return T(gui_edit_server_why_not_no_answer);
    }
    if (!sbw_can_send(d->w))
        return T(gui_edit_server_why_not_offline);
    return session && sbxc_current(sbw_box(d->w)) == NULL ? T(gui_edit_server_why_not_no_session) : "";
}

void edd_use_button(edd *d, struct nk_rect r, const char *label)
{
    const char *why = why_not(d, 1);
    if (edk_button(d->k, r, d->use || (d->up && d->use_after) ? T(gui_edit_server_loading) : label, EDK_PRIMARY, why[0] == '\0',
                   why[0] ? why : T(gui_edit_server_use_tip)))
        to_server(d, 1);
}

void edd_server(edd *d, int id)
{
    edk *k = d->k;
    struct nk_rect r;
    const char *why = why_not(d, 0);
    char name[V2_SBX_FILENAME_MAX + 1];
    edk_head(k, T(gui_edit_server_head));
    server_name(d, name);
    r = edk_row(k, T(gui_edit_server_name));
    (void)edk_field(k, id, r, name, "", 0);
    r = edk_line(k, 28.0f);
    if (edk_button(k, edk_part(r, 0, 2), d->up && !d->use_after ? T(gui_edit_server_saving) : T(gui_edit_server_save), EDK_PLAIN, why[0] == '\0',
                   why[0] ? why : T(gui_edit_server_save_tip)))
        (void)edd_save(d);
    edd_use_button(d, edk_part(r, 1, 2), T(gui_edit_server_use));
}

/* ---- the frame ----------------------------------------------------------------------------------- */

void edd_poll(edd *d, int busy)
{
    int rc = keep_copy(d, d->k->f.now, busy, ED_IN_TIME);
    if (rc < 0)
        sbw_say(d->w, SBW_WARN, rc == EDS_NOT_MADE ? T(gui_edit_left_too_large) : T(gui_edit_left_not_writable));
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
    memset(&a, 0, sizeof a);
    a.title = is_airport(d) ? T(gui_edit_open_title_airport) : T(gui_edit_open_title_scenario);
    a.what = is_airport(d) ? T(gui_edit_open_files_airport) : T(gui_edit_open_files_scenario);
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
        sbw_say(d->w, SBW_NOTE, redo ? T(gui_edit_undo_nothing_redo) : T(gui_edit_undo_nothing_undo));
        return;
    }
    gw_copy(z, sizeof z, l);
    d->o->undo(d->ud, redo);
    say(d, SBW_NOTE, redo ? T(gui_edit_undo_redone) : T(gui_edit_undo_undone), z);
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

static void show_lost(edd *d)
{
    sbw_question q;
    char z[3600];
    memset(&q, 0, sizeof q);
    lost_list(d, 0, z, sizeof z);
    q.title = T(gui_edit_lost_title);
    q.text = z;
    q.answer[0] = T(gui_edit_lost_close);
    q.danger = -1;
    sbw_ask(d->w, &q);
}

static void delete_there(void *ud, int a)
{
    edd *d = ud;
    char line[V2_SBX_FILENAME_MAX + 24];
    gm_str s;
    if (a != 0)
        return;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "rm ");
    gm_str_puts(&s, d->o->what);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, d->there);
    d->rm = sbw_send(d->w, 0, line);
}

static void ask_delete(edd *d)
{
    sbw_question q;
    char z[EDK_WHY];
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_remove_text), d->there);
    memset(&q, 0, sizeof q);
    q.title = T(gui_sweatbox_desk_remove_title);
    q.text = z;
    q.answer[0] = T(gui_sweatbox_desk_remove_yes);
    q.answer[1] = T(gui_sweatbox_desk_remove_no);
    q.danger = 0;
    q.done = delete_there;
    q.ud = d;
    sbw_ask(d->w, &q);
}

struct nk_rect edd_bar(edd *d, struct nk_rect r, const edk_item *more, size_t nmore, float keep)
{
    edk *k = d->k;
    float x = r.x + GW_EDGE, y = r.y + 6.0f, h = r.h - 12.0f, right = r.x + r.w - GW_EDGE, room, bw;
    const char *u = d->open ? d->o->label(d->ud, 0) : NULL, *v = d->open ? d->o->label(d->ud, 1) : NULL;
    char tip[EDK_TIP];
    int dirty = d->open && d->o->dirty(d->ud), id, on_line = sbw_can_send(d->w);
    int can_save = dirty || (d->open && on_line && !d->home); /* a file from this computer is not on the server yet */
    struct nk_rect b;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x, r.y + r.h - 0.5f, r.x + r.w, r.y + r.h - 0.5f, 1.0f, GW_LINE);
    b = nk_rect(x, y, edk_fit(k, T(gui_edit_bar_file), 1, 62.0f), h);
    if (edk_drop_button(k, b, T(gui_edit_bar_file), EDK_QUIET, 1, NULL)) {
        edk_item it[32];
        size_t n = 0;
        int on = on_line;
        memset(it, 0, sizeof it);
#define ITEM(t, nt, i, fl) (it[n].text = (t), it[n].note = (nt), it[n].id = (i), it[n].flags = (fl), n++)
        ITEM(T(gui_edit_menu_new), T(gui_edit_menu_new_key), M_NEW, 0);
        for (; nmore > 0 && n < 16u; nmore--)
            it[n++] = *more++;
        ITEM(T(gui_edit_menu_open), T(gui_edit_menu_open_key), M_OPEN, 0);
        ITEM(T(gui_edit_menu_open_server), !on ? T(gui_edit_menu_no_connection) : edd_has_library(d) ? "" : T(gui_edit_menu_nothing_there),
             M_LIBRARY, edd_has_library(d) ? 0 : EDK_OFF);
        ITEM(on ? T(gui_edit_menu_save_server) : T(gui_edit_menu_save), T(gui_edit_menu_save_key), M_SAVE, EDK_LINE | (d->open ? 0 : EDK_OFF));
        ITEM(T(gui_edit_menu_save_as), T(gui_edit_menu_save_as_key), M_SAVE_AS, d->open ? 0 : EDK_OFF);
        ITEM(T(gui_edit_menu_use), on ? "" : T(gui_edit_menu_no_connection), M_USE, d->open && on ? EDK_LINE : EDK_LINE | EDK_OFF);
        ITEM(T(gui_edit_menu_export), d->o->old_ext, M_EXPORT, EDK_LINE | (d->open ? 0 : EDK_OFF));
        id = d->open ? shelved(d, d->there) : -1;
        ITEM(T(gui_edit_menu_delete), !on ? T(gui_edit_menu_no_connection) : id < 0 ? T(gui_edit_menu_not_there) : sbxc_get(sbw_box(d->w))->files[id].mine ? "" : T(gui_edit_menu_not_yours),
             M_DELETE, on && id >= 0 && sbxc_get(sbw_box(d->w))->files[id].mine ? EDK_LINE : EDK_LINE | EDK_OFF);
#undef ITEM
        edk_menu(k, OWNER_FILE, b, it, n, 240.0f);
    }
    x += b.w + EDK_GAP;
    bw = maxf(edk_fit(k, T(gui_edit_bar_undo), 0, 54.0f), edk_fit(k, T(gui_edit_bar_redo), 0, 54.0f));
    if (u != NULL)
        (void)text_snprintf(tip, sizeof tip, T(gui_edit_bar_undo_tip), u);
    if (edk_button(k, nk_rect(x, y, bw, h), T(gui_edit_bar_undo), EDK_QUIET, u != NULL, u != NULL ? tip : T(gui_edit_bar_undo_nothing)))
        undo(d, 0);
    x += bw + 2.0f;
    if (v != NULL)
        (void)text_snprintf(tip, sizeof tip, T(gui_edit_bar_redo_tip), v);
    if (edk_button(k, nk_rect(x, y, bw, h), T(gui_edit_bar_redo), EDK_QUIET, v != NULL, v != NULL ? tip : T(gui_edit_bar_redo_nothing)))
        undo(d, 1);
    x += bw + 12.0f;
    bw = edk_fit(k, T(gui_edit_bar_save), 0, 64.0f);
    right -= bw;
    if (edk_button(k, nk_rect(right, y, bw, h), T(gui_edit_bar_save), dirty ? EDK_PRIMARY : EDK_PLAIN, can_save,
                   !can_save ? T(gui_edit_bar_save_tip_saved) : on_line ? T(gui_edit_bar_save_tip_server) : T(gui_edit_bar_save_tip)))
        (void)edd_save(d);
    /* What is open, and whether it is safe: set apart from the buttons, and always as wide. */
    room = minf(r.w < 1000.0f ? 300.0f : 420.0f, maxf(right - keep - x - 10.0f, 100.0f));
    if (d->open) {
        char state[240], first_part[100];
        const char *z = d->name[0] ? d->name : is_airport(d) ? T(gui_edit_bar_new_airport) : T(gui_edit_bar_new_scenario);
        int n = dirty ? d->o->changes(d->ud) : 0;
        size_t bad[2], first[2];
        float sw, nw;
        if (!d->path[0] && !d->home && !d->name[0])
            gw_copy(state, sizeof state, T(gui_edit_bar_state_new));
        else if (n > 0)
            (void)text_snprintf(state, sizeof state, TN(gui_edit_bar_state_changes, n), n);
        else
            gw_copy(state, sizeof state, dirty ? T(gui_edit_bar_state_changed) : d->path[0] || d->home ? T(gui_edit_bar_state_saved) : T(gui_edit_bar_state_same));
        count_lost(&d->lost, bad, first);
        if (bad[0] + bad[1] > 0) { /* for as long as it is so */
            int m = (int)(bad[0] > 0 ? bad[0] : bad[1]);
            char parts[100];
            gw_copy(first_part, sizeof first_part, state);
            if (bad[0] > 0)
                (void)text_snprintf(parts, sizeof parts, TN(gui_edit_bar_parts_not_read, m), m);
            else
                (void)text_snprintf(parts, sizeof parts, TN(gui_edit_bar_parts_changed, m), m);
            (void)text_snprintf(state, sizeof state, T(gui_edit_bar_state_and_parts), first_part, parts);
        }
        nk_stroke_line(k->cv, x + 2.5f, r.y + 11.0f, x + 2.5f, r.y + r.h - 11.0f, 1.0f, GW_LINE);
        x += 16.0f;
        room -= 16.0f;
        sw = gw_text_w(k->f.f->small, state) + 12.0f;
        nw = gw_text_w(k->f.f->bold, z) + 1.0f;
        sw = minf(sw, room * 0.7f);
        nw = minf(nw, room - sw);
        edk_label(k, nk_rect(x, y, nw, h), z, k->f.f->bold, GW_TEXT, 0);
        b = nk_rect(x + nw + 10.0f, y + 1.0f, sw, h);
        if (bad[0] + bad[1] > 0 && edk_over(k, b))
            nk_stroke_line(k->cv, b.x, b.y + h / 2.0f + 8.0f, b.x + sw - 12.0f, b.y + h / 2.0f + 8.0f, 1.0f, GW_ERR);
        edk_label(k, b, state, k->f.f->small, bad[0] > 0 ? GW_ERR : bad[1] > 0 || dirty ? GW_WARN : GW_DIM, 0);
        if (bad[0] + bad[1] > 0) {
            edk_tip(k, b, T(gui_edit_bar_parts_tip));
            if (edk_pressed(k, b))
                show_lost(d);
        }
        edk_tip(k, nk_rect(x, y, bad[0] + bad[1] > 0 ? nw : room, h),
                d->path[0] ? d->path : d->home ? T(gui_edit_bar_in_library) : T(gui_edit_bar_no_file));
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
    case M_USE: to_server(d, 1); break;
    case M_EXPORT: export(d); break;
    case M_DELETE: ask_delete(d); break;
    default: break;
    }
    id = edk_picked(k, OWNER_LIB);
    if (id > 0 && (size_t)id <= d->nlib) {
        gw_copy(d->down_name, sizeof d->down_name, d->lib[id - 1]);
        d->down = sbw_download(d->w, d->o->kind, d->down_name);
        sbw_loading(d->w, is_airport(d) ? SBW_AIRPORT : SBW_SCENARIO, d->down, d->down_name);
    }
    return nk_rect(x, r.y, right - x, r.h);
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
    char name[FL_NAME], age[100], z[FL_NAME + 400];
    float h = 44.0f, bw = maxf(edk_fit(k, T(gui_edit_left_back), 0, 104.0f), edk_fit(k, T(gui_edit_left_drop), 0, 104.0f)), left;
    if (!eds_offer(&d->save, name, sizeof name, age, sizeof age))
        return 0.0f;
    if (name[0])
        (void)text_snprintf(z, sizeof z, T(gui_edit_left_unsaved), name, age);
    else
        (void)text_snprintf(z, sizeof z, is_airport(d) ? T(gui_edit_left_unsaved_airport) : T(gui_edit_left_unsaved_scenario), age);
    nk_fill_rect(k->cv, nk_rect(r.x, r.y, r.w, h), 0.0f, GW_CARD);
    nk_fill_rect(k->cv, nk_rect(r.x, r.y, 3.0f, h), 0.0f, GW_WARN);
    nk_stroke_line(k->cv, r.x, r.y + h - 0.5f, r.x + r.w, r.y + h - 0.5f, 1.0f, GW_LINE);
    left = r.x + r.w - GW_EDGE - 2.0f * bw - EDK_GAP;
    edk_label(k, nk_rect(r.x + GW_EDGE, r.y, left - r.x - 2.0f * GW_EDGE, h), z, k->f.f->ui, GW_TEXT, 0);
    edk_tip(k, nk_rect(r.x + GW_EDGE, r.y, left - r.x - 2.0f * GW_EDGE, h), z);
    if (edk_button(k, nk_rect(left + bw + EDK_GAP, r.y + 8.0f, bw, 28.0f), T(gui_edit_left_back), EDK_PRIMARY, 1, T(gui_edit_left_back_tip)))
        when_safe(d, EDD_LEFT);
    if (edk_button(k, nk_rect(left, r.y + 8.0f, bw, 28.0f), T(gui_edit_left_drop), EDK_PLAIN, 1, NULL)) {
        sbw_question q;
        memset(&q, 0, sizeof q);
        q.title = T(gui_edit_left_drop_title);
        q.text = T(gui_edit_left_drop_text);
        q.answer[0] = T(gui_edit_left_drop_yes);
        q.answer[1] = T(gui_edit_left_drop_no);
        q.danger = 0;
        q.done = forget;
        q.ud = d;
        sbw_ask(d->w, &q);
    }
    return h;
}
