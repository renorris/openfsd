/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapters on this computer and those of the release (adchan.h). */
#include "gui/adchan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "gui/fetch.h"
#include "gui/platform.h"
#include "gui/unzip.h"
#include "gui/updater.h"
#include "text/gui.h"

#define FIRST_CHECK_S 1.0
#define CHECK_EVERY_S 3600.0
#define RETRY_S 300.0
#define ZIP_MAX ((size_t)256 << 20)
#define OLD_MAX 1024u

enum { S_IDLE = 0, S_LIST, S_ZIP };

struct gadc {
    int step, online;
    char version[GUP_VERSION_MAX];
    char root[GFT_PATH], dir[GFT_PATH]; /* the adapters; downloads and the list */
    gft_source src;
    plat_proc *proc;
    double next_check, now;
    unsigned serial, checks;
    int have_list;
    gup_list list;
    int want[GAD_COUNT];    /* to download */
    int asked[GAD_COUNT];   /* ... because the user wants it: say when it fails */
    text_ref why[GAD_COUNT]; /* the last install did not work out, or NULL */
    int cur;                /* S_ZIP: which */
    gup_listed get;
    char zip[GFT_PATH];
};

const char *gadc_runner(void)
{
    const char *w = getenv("OPENFSD_CLIENT_WINE");
    return !plat_is_windows() && w != NULL && w[0] ? w : NULL;
}

const char *gadc_platform(void) { return gadc_runner() != NULL ? "windows-x86_64" : gupd_platform(); }

/* ---- on disk ----------------------------------------------------------------------- */

/* ROOT/ID[/leaf][tail] */
static int ad_path(const gadc *c, int i, const char *leaf, const char *tail, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s" PLAT_SEP "%s%s%s%s", c->root, gad_at((size_t)i)->id, leaf != NULL ? PLAT_SEP : "",
                     leaf != NULL ? leaf : "", tail);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static int read_small(const char *path, char *out, size_t cap)
{
    FILE *f = plat_fopen(path, "rb");
    size_t n;
    out[0] = '\0';
    if (f == NULL)
        return -1;
    n = fread(out, 1, cap - 1u, f);
    fclose(f);
    out[n] = '\0';
    return 0;
}

static int write_small(const char *path, const char *text)
{
    char tmp[GFT_PATH];
    FILE *f;
    int bad;
    if (gft_join(tmp, sizeof tmp, path, ".new", "") != 0 || (f = plat_fopen(tmp, "wb")) == NULL)
        return -1;
    bad = fputs(text, f) < 0;
    bad |= fclose(f) != 0;
    if (bad || plat_rename(tmp, path) != 0) {
        (void)plat_remove(tmp);
        return -1;
    }
    return 0;
}

/* The version in use into out: 0, or -1 and "". */
static int current(const gadc *c, int i, char out[GUP_VERSION_MAX])
{
    char p[GFT_PATH], z[GUP_VERSION_MAX + 4];
    out[0] = '\0';
    if (ad_path(c, i, "current", "", p, sizeof p) != 0 || read_small(p, z, sizeof z) != 0)
        return -1;
    z[strcspn(z, " \t\r\n")] = '\0';
    if (!gup_is_version(z) || strlen(z) >= GUP_VERSION_MAX)
        return -1;
    memcpy(out, z, strlen(z) + 1u);
    return 0;
}

/* Remove a directory nothing uses: a running adapter keeps all its files. It
 * is moved aside first, so nothing starts from half of one. 0 when it is gone. */
static int drop_tree(const char *path)
{
    char gone[GFT_PATH];
    if (gft_join(gone, sizeof gone, path, ".gone", "") != 0)
        return -1;
    if (plat_exists(gone, NULL))
        (void)plat_remove_tree(gone);
    if (!plat_exists(path, NULL))
        return 0;
    if (plat_exists(gone, NULL) || plat_tree_held(path) || plat_rename(path, gone) != 0)
        return -1;
    (void)plat_remove_tree(gone);
    return 0;
}

/* Remove the versions in ROOT/ID/old (and, from clients before the list,
 * ROOT/ID/previous) that nothing runs; keep the rest listed. */
static void tidy(gadc *c, int i)
{
    static const char *const lists[] = {"old", "previous"};
    char p[GFT_PATH], cur[GUP_VERSION_MAX], text[OLD_MAX], keep[OLD_MAX];
    size_t k, n = 0;
    (void)current(c, i, cur);
    keep[0] = '\0';
    for (k = 0; k < sizeof lists / sizeof lists[0]; k++) {
        char *line, *next;
        if (ad_path(c, i, lists[k], "", p, sizeof p) != 0 || read_small(p, text, sizeof text) != 0)
            continue;
        for (line = text; *line; line = next) {
            size_t m = strcspn(line, "\r\n");
            next = line + m;
            while (*next == '\r' || *next == '\n')
                next++;
            line[m] = '\0';
            if (!gup_is_version(line) || strcmp(line, cur) == 0)
                continue;
            if (ad_path(c, i, line, "", p, sizeof p) != 0 || drop_tree(p) == 0 || n + m + 2u > sizeof keep)
                continue;
            memcpy(keep + n, line, m);
            n += m;
            keep[n++] = '\n';
            keep[n] = '\0';
        }
    }
    if (ad_path(c, i, "previous", "", p, sizeof p) == 0 && plat_exists(p, NULL))
        (void)plat_remove(p);
    if (ad_path(c, i, "old", "", p, sizeof p) == 0) {
        if (n > 0)
            (void)write_small(p, keep);
        else if (plat_exists(p, NULL))
            (void)plat_remove(p);
    }
}

/* `ver`, unpacked, becomes the version in use. */
static int commit(gadc *c, int i, const char *ver)
{
    char p[GFT_PATH], cur[GUP_VERSION_MAX], text[OLD_MAX], line[GUP_VERSION_MAX + 2];
    if (current(c, i, cur) == 0 && strcmp(cur, ver) != 0) {
        size_t n;
        if (ad_path(c, i, "old", "", p, sizeof p) != 0)
            return -1;
        (void)read_small(p, text, sizeof text);
        n = strlen(text);
        if (n + strlen(cur) + 2u <= sizeof text) {
            memcpy(text + n, cur, strlen(cur));
            memcpy(text + n + strlen(cur), "\n", 2u);
            (void)write_small(p, text);
        }
    }
    if (ad_path(c, i, "current", "", p, sizeof p) != 0 || gft_join(line, sizeof line, ver, "\n", "") != 0)
        return -1;
    return write_small(p, line);
}

/* mkdir -p */
static int mkdirs(const char *path)
{
    char p[GFT_PATH];
    size_t i, n = strlen(path);
    if (n == 0 || n >= sizeof p)
        return -1;
    memcpy(p, path, n + 1u);
    for (i = 1; i < n; i++) {
        if ((p[i] == '/' || p[i] == '\\') && p[i - 1u] != ':') { /* not C:\ itself */
            char s = p[i];
            p[i] = '\0';
            (void)plat_mkdir(p);
            p[i] = s;
        }
    }
    return plat_mkdir(p);
}

/* A zip does not say here which file is a program (elsewhere than on Windows it has to be marked): the adapter's is. */
static void mark_program(const gadc *c, const char *dir)
{
    char prog[64], path[GFT_PATH];
    if (!plat_is_windows() && gad_program(gad_at((size_t)c->cur), gadc_platform(), prog, sizeof prog) == 0 &&
        gft_join(path, sizeof path, dir, PLAT_SEP, prog) == 0 && plat_exists(path, NULL))
        (void)plat_make_exec(path);
}

/* Unpack a stored zip (unzip.h) into dest. 0, or -1 with why set. */
static int unpack(const char *zip, const char *dest, text_ref *why)
{
    buf b;
    size_t off = 0;
    guz_entry e;
    int r = 0, bad = 0;
    buf_init(&b, ZIP_MAX);
    if (gft_read(zip, ZIP_MAX, &b) != 0) {
        buf_free(&b);
        *why = TR(gui_adapters_cannot_read);
        return -1;
    }
    if (mkdirs(dest) != 0) {
        buf_free(&b);
        *why = TR(gui_adapters_cannot_create);
        return -1;
    }
    while (!bad && (r = guz_next((const uint8_t *)b.p, b.len, &off, &e, why)) == 1) {
        char path[GFT_PATH], rel[GUZ_NAME_MAX];
        size_t i;
        char *s;
        FILE *f;
        memcpy(rel, e.name, sizeof rel);
        for (i = 0; rel[i]; i++)
            if (rel[i] == '/')
                rel[i] = PLAT_SEP[0];
        if (e.dir && rel[0])
            rel[strlen(rel) - 1u] = '\0';
        if (gft_join(path, sizeof path, dest, PLAT_SEP, rel) != 0) {
            *why = TR(gui_adapters_path_in_it_too_long);
            bad = 1;
            break;
        }
        if (e.dir) {
            bad = mkdirs(path) != 0;
            if (bad)
                *why = TR(gui_adapters_cannot_create_inside);
            continue;
        }
        s = strrchr(path, PLAT_SEP[0]);
        *s = '\0';
        (void)mkdirs(path);
        *s = PLAT_SEP[0];
        f = plat_fopen(path, "wb");
        if (f == NULL || (e.size > 0 && fwrite(e.data, 1, e.size, f) != e.size)) {
            *why = TR(gui_adapters_cannot_write_file);
            bad = 1;
        }
        if (f != NULL && fclose(f) != 0) {
            *why = TR(gui_adapters_cannot_write_file);
            bad = 1;
        }
    }
    buf_free(&b);
    return bad || r < 0 ? -1 : 0;
}

int gadc_program(const gadc *c, int i, char *out, size_t out_cap, char *why, size_t cap)
{
    char ver[GUP_VERSION_MAX], dir[GFT_PATH], prog[64];
    const gad_info *a = gad_at((size_t)i);
    const char *platform = gadc_platform();
    if (a == NULL || platform == NULL || current(c, i, ver) != 0) {
        text_snprintf(why, cap, T(gui_clients_not_installed), a != NULL ? a->name : "", a != NULL ? a->name : "");
        return -1;
    }
    if (ad_path(c, i, ver, "", dir, sizeof dir) != 0 || gad_program(a, platform, prog, sizeof prog) != 0 ||
        gft_join(out, out_cap, dir, PLAT_SEP, prog) != 0 || !plat_exists(out, NULL)) {
        text_snprintf(why, cap, T(gui_clients_incomplete), a->name, a->name);
        return -1;
    }
    return 0;
}

int gadc_remove(gadc *c, int i, char *why, size_t cap)
{
    char p[GFT_PATH];
    const gad_info *a = gad_at((size_t)i);
    if (a == NULL)
        return -1;
    if (c->step == S_ZIP && c->cur == i) {
        plat_kill(c->proc);
        c->proc = NULL;
        c->step = S_IDLE;
        (void)plat_remove(c->zip);
    }
    c->want[i] = c->asked[i] = 0;
    c->why[i] = NULL;
    c->serial++;
    if (ad_path(c, i, NULL, "", p, sizeof p) != 0 || drop_tree(p) != 0) {
        text_snprintf(why, cap, T(gui_adapters_close_first), a->name);
        return -1;
    }
    log_msg(LOG_INFO, TE(gui_log_adapter_removed), a->id);
    return 0;
}

/* ---- the list ---------------------------------------------------------------------- */

static int work_path(const gadc *c, const char *name, const char *tail, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s" PLAT_SEP "%s%s", c->dir, name, tail);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

/* The list in the work directory, its files' names with `tail`. 0, or -1 with why for the log. */
static int load_list(const gadc *c, const char *tail, gup_list *out, char *why, size_t cap)
{
    char mp[GFT_PATH], sp[GFT_PATH];
    const char *platform = gadc_platform();
    buf m, s;
    int r = -1;
    snprintf(why, cap, "%s", TE(gui_log_list_missing));
    buf_init(&m, GUP_LIST_MAX);
    buf_init(&s, 1024);
    memset(out, 0, sizeof *out);
    if (platform != NULL && work_path(c, GUP_ADAPTERS_NAME, tail, mp, sizeof mp) == 0 &&
        work_path(c, GUP_ADAPTERS_SIG, tail, sp, sizeof sp) == 0 && gft_read(mp, GUP_LIST_MAX, &m) == 0 &&
        gft_read(sp, 1024, &s) == 0)
        r = gup_list_read(slice_make(m.p, m.len), slice_make(s.p, s.len), c->src.key, platform, out, why, cap);
    if (r == 0 && strcmp(out->version, c->version) != 0) {
        snprintf(why, cap, TE(gui_log_list_other_release), out->version);
        r = -1;
    }
    buf_free(&m);
    buf_free(&s);
    return r;
}

/* Installs the user asked for that cannot go on. */
static void give_up(gadc *c, text_ref why)
{
    int i;
    for (i = 0; i < GAD_COUNT; i++) {
        if (c->want[i] && c->asked[i])
            c->why[i] = why;
        c->want[i] = c->asked[i] = 0;
    }
}

/* what: for the log; say: what the user hears who waits for an adapter, NULL: the usual reason */
static void check_done(gadc *c, int ok, const char *what, text_ref say)
{
    c->step = S_IDLE;
    c->checks++;
    c->serial++;
    c->next_check = c->now + (ok ? CHECK_EVERY_S : RETRY_S);
    if (!ok) {
        log_msg(LOG_INFO, TE(gui_log_list_failed), what);
        if (!c->have_list)
            give_up(c, say != NULL ? say : TR(gui_adapters_unreachable));
    }
}

static void start_check(gadc *c)
{
    char mp[GFT_PATH], sp[GFT_PATH], err[GFT_PATH], mu[512], su[512];
    const char *pairs[5];
    if (work_path(c, GUP_ADAPTERS_NAME, ".new", mp, sizeof mp) != 0 ||
        work_path(c, GUP_ADAPTERS_SIG, ".new", sp, sizeof sp) != 0 ||
        work_path(c, "adapters.err", "", err, sizeof err) != 0) {
        check_done(c, 0, TE(gui_log_path_too_long), NULL);
        return;
    }
    gft_url(&c->src, c->version, GUP_ADAPTERS_NAME, mu, sizeof mu);
    gft_url(&c->src, c->version, GUP_ADAPTERS_SIG, su, sizeof su);
    pairs[0] = mp;
    pairs[1] = mu;
    pairs[2] = sp;
    pairs[3] = su;
    pairs[4] = NULL;
    c->proc = gft_curl(&c->src, 60, err, pairs);
    if (c->proc == NULL) {
        check_done(c, 0, TE(gui_log_no_curl), NULL);
        return;
    }
    c->step = S_LIST;
}

/* Another version of an installed adapter is on the list: get it. */
static void want_updates(gadc *c)
{
    int i;
    for (i = 0; i < GAD_COUNT; i++) {
        gadc_view v;
        gadc_view_get(c, i, &v);
        if (v.installed[0] && v.listed == 1 && strcmp(v.installed, v.offered) != 0)
            c->want[i] = 1;
    }
}

static void list_fetched(gadc *c, int code)
{
    char p[GFT_PATH], q[GFT_PATH], why[200];
    static const char *const names[] = {GUP_ADAPTERS_NAME, GUP_ADAPTERS_SIG};
    text_ref say = NULL;
    gup_list fresh;
    size_t k;
    int ok = 0;
    if (code != 0) {
        if (work_path(c, "adapters.err", "", p, sizeof p) == 0)
            gft_curl_error(p, why, sizeof why);
        else
            why[0] = '\0';
        if (strstr(why, "404") != NULL) /* GitHub was reached: this is not the network */
            say = TR(gui_adapters_release_has_none);
    } else {
        ok = load_list(c, ".new", &fresh, why, sizeof why) == 0;
        if (!ok)
            say = TR(gui_adapters_list_damaged);
    }
    for (k = 0; k < 2; k++)
        if (work_path(c, names[k], ".new", p, sizeof p) == 0 && work_path(c, names[k], "", q, sizeof q) == 0 &&
            (!ok || plat_rename(p, q) != 0))
            (void)plat_remove(p);
    if (ok) {
        c->list = fresh;
        c->have_list = 1;
        want_updates(c);
    }
    check_done(c, ok, why, say);
}

/* ---- downloads --------------------------------------------------------------------- */

/* why: NULL when ok */
static void zip_done(gadc *c, int ok, text_ref why)
{
    const gad_info *a = gad_at((size_t)c->cur);
    int i = c->cur;
    c->step = S_IDLE;
    c->serial++;
    c->want[i] = 0;
    if (ok) {
        log_msg(LOG_INFO, TE(gui_log_adapter_installed), a->id, c->get.version);
    } else {
        log_msg(LOG_WARN, TE(gui_log_adapter_failed), a->id, c->get.version, text_get(TEXT_ENGLISH, why));
        if (c->asked[i])
            c->why[i] = why;
    }
    c->asked[i] = 0;
}

static void zip_here(gadc *c)
{
    char dest[GFT_PATH], part[GFT_PATH];
    text_ref why = NULL;
    if (!gft_matches(c->zip, c->get.file.sha256, c->get.file.size)) {
        (void)plat_remove(c->zip);
        zip_done(c, 0, TR(gui_adapters_damaged));
        return;
    }
    /* unpacked aside, then named: a directory with a version's name is whole */
    if (ad_path(c, c->cur, c->get.version, "", dest, sizeof dest) != 0 ||
        ad_path(c, c->cur, c->get.version, ".part", part, sizeof part) != 0) {
        zip_done(c, 0, TR(gui_adapters_path_too_long));
        return;
    }
    if (plat_exists(part, NULL))
        (void)plat_remove_tree(part);
    if (unpack(c->zip, part, &why) != 0) {
        (void)plat_remove_tree(part);
        zip_done(c, 0, why);
        return;
    }
    (void)plat_remove(c->zip);
    mark_program(c, part);
    if (drop_tree(dest) != 0 || plat_rename(part, dest) != 0) {
        (void)plat_remove_tree(part);
        zip_done(c, 0, TR(gui_adapters_in_use));
        return;
    }
    if (commit(c, c->cur, c->get.version) != 0) {
        zip_done(c, 0, TR(gui_adapters_cannot_write));
        return;
    }
    zip_done(c, 1, NULL);
}

static void start_zip(gadc *c, int i)
{
    char url[512], err[GFT_PATH];
    const char *pairs[3];
    const gup_listed *l = gup_list_find(&c->list, gad_at((size_t)i)->id);
    c->cur = i;
    if (l == NULL) {
        zip_done(c, 0, TR(gui_adapters_none_here));
        return;
    }
    c->get = *l;
    if (work_path(c, l->file.name, "", c->zip, sizeof c->zip) != 0 ||
        work_path(c, "adapters.err", "", err, sizeof err) != 0) {
        zip_done(c, 0, TR(gui_adapters_path_too_long));
        return;
    }
    if (gft_matches(c->zip, l->file.sha256, l->file.size)) {
        zip_here(c);
        return;
    }
    gft_url(&c->src, c->version, l->file.name, url, sizeof url);
    pairs[0] = c->zip;
    pairs[1] = url;
    pairs[2] = NULL;
    c->proc = gft_curl(&c->src, 900, err, pairs);
    if (c->proc == NULL) {
        zip_done(c, 0, TR(gui_adapters_no_curl));
        return;
    }
    c->step = S_ZIP;
    c->serial++;
}

/* ---- the machine ------------------------------------------------------------------- */

void gadc_step(gadc *c, double now)
{
    int code, i;
    c->now = now;
    if (c->next_check < 0.0)
        c->next_check = now + FIRST_CHECK_S;
    if (c->proc != NULL) {
        if (plat_poll(c->proc, &code) == 0) {
            if (c->step == S_ZIP)
                c->serial++; /* progress */
            return;
        }
        c->proc = NULL;
        if (c->step == S_LIST) {
            list_fetched(c, code);
        } else if (code != 0) {
            char err[GFT_PATH], line[160];
            line[0] = '\0';
            if (work_path(c, "adapters.err", "", err, sizeof err) == 0)
                gft_curl_error(err, line, sizeof line);
            log_msg(LOG_INFO, "client: %s: %s", c->get.file.name, line);
            (void)plat_remove(c->zip);
            zip_done(c, 0, TR(gui_adapters_download_failed));
        } else {
            zip_here(c);
        }
        return;
    }
    if (!c->online)
        return;
    if (now >= c->next_check) {
        start_check(c);
        return;
    }
    for (i = 0; c->have_list && i < GAD_COUNT; i++) {
        if (c->want[i]) {
            start_zip(c, i);
            return;
        }
    }
}

int gadc_busy(const gadc *c) { return c->proc != NULL; }
unsigned gadc_serial(const gadc *c) { return c->serial; }
unsigned gadc_checks(const gadc *c) { return c->checks; }

void gadc_check_now(gadc *c)
{
    if (c->step != S_LIST)
        c->next_check = c->now;
}

void gadc_install(gadc *c, int i)
{
    if (i < 0 || i >= GAD_COUNT)
        return;
    c->why[i] = NULL;
    c->serial++;
    if (!c->online) {
        c->why[i] = gup_is_version(c->version) ? TR(gui_adapters_updates_off) : TR(gui_adapters_from_source);
        return;
    }
    c->want[i] = c->asked[i] = 1;
    if (!c->have_list)
        gadc_check_now(c);
}

void gadc_view_get(const gadc *c, int i, gadc_view *v)
{
    const gad_info *a = gad_at((size_t)i);
    const gup_listed *l;
    memset(v, 0, sizeof *v);
    v->percent = -1;
    if (a == NULL)
        return;
    (void)current(c, i, v->installed);
    if (gadc_platform() == NULL) {
        v->listed = 0;
        return;
    }
    v->listed = c->have_list ? 0 : -1;
    l = c->have_list ? gup_list_find(&c->list, a->id) : NULL;
    if (l != NULL) {
        v->listed = 1;
        memcpy(v->offered, l->version, sizeof v->offered);
        memcpy(v->supports, l->supports, sizeof v->supports);
        memcpy(v->builds, l->builds, sizeof v->builds);
    }
    /* an update of one that works stays quiet */
    if (c->want[i] && c->asked[i]) {
        v->state = GADC_WORKING;
        if (c->step == S_ZIP && c->cur == i)
            v->percent = gft_percent(c->zip, c->get.file.size);
    } else if (c->why[i] != NULL) {
        v->state = GADC_FAILED;
        v->why = c->why[i];
    }
}

/* ---- setup -------------------------------------------------------------------------- */

static int find_root(const char *dir, char *out, size_t cap)
{
    const char *env = getenv("OPENFSD_CLIENT_ADAPTERS");
    char self[GFT_PATH], *s;
    if (env != NULL && env[0])
        return gft_join(out, cap, env, "", "");
    if (!plat_is_windows())
        return gft_join(out, cap, dir, PLAT_SEP, "adapters");
    if (plat_self_path(self, sizeof self) != 0 || (s = strrchr(self, PLAT_SEP[0])) == NULL)
        return -1;
    *s = '\0';
    return gft_join(out, cap, self, PLAT_SEP, "adapters");
}

gadc *gadc_new(const char *dir, const char *version, int online)
{
    gadc *c;
    char why[160];
    int i;
    if (dir == NULL || dir[0] == '\0' || (c = calloc(1, sizeof *c)) == NULL)
        return NULL;
    c->next_check = -1.0;
    if (gft_join(c->version, sizeof c->version, version, "", "") != 0)
        c->version[0] = '\0';
    c->online = online && gadc_platform() != NULL && gup_is_version(c->version);
    if (gft_source_get(&c->src) != 0) { /* what is installed still works */
        log_msg(LOG_WARN, TE(gui_log_no_updates_key));
        c->online = 0;
    }
    if (find_root(dir, c->root, sizeof c->root) != 0 ||
        gft_join(c->dir, sizeof c->dir, dir, PLAT_SEP, "update") != 0 || plat_mkdir(dir) != 0 ||
        plat_mkdir(c->dir) != 0) {
        free(c);
        return NULL;
    }
    for (i = 0; i < GAD_COUNT; i++) {
        char p[GFT_PATH], cur[GUP_VERSION_MAX];
        if (ad_path(c, i, NULL, "", p, sizeof p) != 0 || !plat_exists(p, NULL))
            continue;
        if (current(c, i, cur) == 0)
            tidy(c, i);
        else
            (void)drop_tree(p); /* a removal or an install that did not finish */
    }
    c->have_list = load_list(c, "", &c->list, why, sizeof why) == 0;
    if (c->have_list && c->online)
        want_updates(c);
    return c;
}

const char *gadc_version(const gadc *c) { return c->version; }

void gadc_free(gadc *c)
{
    if (c == NULL)
        return;
    if (c->proc != NULL) {
        plat_kill(c->proc);
        if (c->step == S_ZIP)
            (void)plat_remove(c->zip); /* a part */
    }
    free(c);
}
