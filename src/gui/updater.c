/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's updates: checks, downloads, installs (updater.h). */
#include "gui/updater.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "gui/fetch.h"
#include "gui/platform.h"

#define FIRST_CHECK_S 20.0
#define CHECK_EVERY_S (6.0 * 3600.0)
#define RETRY_S 3600.0
#define LIST_MAX ((size_t)16 << 20)

/* steps of the machine; the view's state follows from them */
enum { S_OFF, S_IDLE, S_LIST, S_MANIFEST, S_DOWNLOAD, S_UNPACK, S_READY, S_FAILED };
/* how this build is installed */
enum { K_EXE, K_APP };

struct gupd {
    int step;
    int channel;
    char version[GUP_VERSION_MAX];
    char skip[GUP_VERSION_MAX];
    const char *platform;
    int kind;
    char self[GFT_PATH];   /* the running binary */
    char target[GFT_PATH]; /* what an update replaces: the binary, or the .app */
    char staged[GFT_PATH]; /* the new binary or .app once it is checked */
    char dl[GFT_PATH];     /* where the download goes */
    char unpack[GFT_PATH]; /* macOS: the directory the .app is unpacked into */
    char dir[GFT_PATH];    /* work directory: lists, manifests, curl's messages */
    gft_source src;
    plat_proc *proc;
    double next_check, now;
    char tag[GUP_VERSION_MAX];
    gup_manifest man;
    char why[200];
    char note[160];
    unsigned serial;
};

const char *gupd_platform(void)
{
#if defined(__APPLE__)
    return "macos";
#elif defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
    return "windows-x86_64";
#elif defined(__linux__) && defined(__x86_64__)
    return "linux-x86_64";
#elif defined(__linux__) && defined(__aarch64__)
    return "linux-aarch64";
#else
    return NULL;
#endif
}

static void set_step(gupd *u, int step)
{
    u->step = step;
    u->serial++;
}

static void set_note(gupd *u, const char *note)
{
    snprintf(u->note, sizeof u->note, "%s", note);
    u->serial++;
}

static void fail(gupd *u, const char *why)
{
    snprintf(u->why, sizeof u->why, "%s", why);
    log_msg(LOG_WARN, "client: update to %s: %s", u->tag, why);
    set_note(u, "The last update could not be installed.");
    set_step(u, S_FAILED);
}

/* A check that did not work: say so in the log only, and try later. */
static void check_failed(gupd *u, const char *what)
{
    log_msg(LOG_INFO, "client: update check: %s; trying again in an hour", what);
    u->next_check = u->now + RETRY_S;
    set_note(u, "Could not reach GitHub to look for updates; trying again in an hour.");
    set_step(u, S_IDLE);
}

/* curl, its messages into the work directory. 0 or -1. */
static int curl(gupd *u, long max_time, const char *const *pairs)
{
    char err[GFT_PATH];
    if (gft_join(err, sizeof err, u->dir, PLAT_SEP, "curl.err") != 0)
        return -1;
    u->proc = gft_curl(&u->src, max_time, err, pairs);
    return u->proc != NULL ? 0 : -1;
}

void gupd_page_url(const gupd *u, char *out, size_t cap)
{
    if (u->tag[0])
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases/tag/%s", u->tag);
    else
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases");
}

/* ---- the steps ------------------------------------------------------------------ */

static void start_check(gupd *u)
{
    char list[GFT_PATH], url[512];
    const char *pairs[3];
    if (gft_join(list, sizeof list, u->dir, PLAT_SEP, "releases.json") != 0)
        return;
    if (u->src.base[0])
        snprintf(url, sizeof url, "%s/releases", u->src.base);
    else
        snprintf(url, sizeof url, "https://api.github.com/repos/" OPENFSD_UPDATE_REPO "/releases?per_page=50");
    pairs[0] = list;
    pairs[1] = url;
    pairs[2] = NULL;
    if (curl(u, 60, pairs) != 0) {
        check_failed(u, "cannot run curl");
        return;
    }
    set_step(u, S_LIST);
}

/* Fetch u->tag's manifest and signature. 0 or -1. */
static int start_manifest(gupd *u)
{
    char mpath[GFT_PATH], spath[GFT_PATH], mname[GUP_NAME_MAX], sname[GUP_NAME_MAX];
    char murl[512], surl[512];
    const char *pairs[5];
    if (gup_manifest_names(u->platform, mname, sname) != 0 || gft_join(mpath, sizeof mpath, u->dir, PLAT_SEP, mname) != 0 ||
        gft_join(spath, sizeof spath, u->dir, PLAT_SEP, sname) != 0)
        return -1;
    gft_url(&u->src, u->tag, mname, murl, sizeof murl);
    gft_url(&u->src, u->tag, sname, surl, sizeof surl);
    pairs[0] = mpath;
    pairs[1] = murl;
    pairs[2] = spath;
    pairs[3] = surl;
    pairs[4] = NULL;
    if (curl(u, 60, pairs) != 0)
        return -1;
    set_step(u, S_MANIFEST);
    return 0;
}

static void listed(gupd *u)
{
    char list[GFT_PATH], note[160];
    buf b;
    int r;
    buf_init(&b, LIST_MAX);
    if (gft_join(list, sizeof list, u->dir, PLAT_SEP, "releases.json") != 0 || gft_read(list, LIST_MAX, &b) != 0) {
        buf_free(&b);
        check_failed(u, "cannot read the release list");
        return;
    }
    r = gup_pick(slice_make(b.p, b.len), u->channel, u->version, u->skip, u->platform, u->tag);
    buf_free(&b);
    (void)plat_remove(list);
    if (r < 0) {
        check_failed(u, "GitHub's answer is not a release list");
        return;
    }
    if (r == 0) {
        log_msg(LOG_INFO, "client: openfsd client %s is the newest on the %s channel", u->version,
                gup_channel_name(u->channel));
        snprintf(note, sizeof note, "Up to date: %s is the newest on the %s channel.", u->version,
                 gup_channel_name(u->channel));
        set_note(u, note);
        u->next_check = u->now + CHECK_EVERY_S;
        set_step(u, S_IDLE);
        return;
    }
    log_msg(LOG_INFO, "client: openfsd client %s is out", u->tag);
    if (start_manifest(u) != 0)
        check_failed(u, "cannot run curl");
}

/* The new build is downloaded and checked. */
static void client_ready(gupd *u)
{
    log_msg(LOG_INFO, "client: openfsd client %s is ready: it starts next time", u->tag);
    set_step(u, S_READY);
}

static void downloaded(gupd *u);

static void start_download(gupd *u)
{
    char url[512];
    const char *pairs[3];
    FILE *f;
    int bad = u->kind == K_EXE ? gft_join(u->dl, sizeof u->dl, u->self, ".new", "")
                               : gft_join(u->dl, sizeof u->dl, u->dir, PLAT_SEP, u->man.name);
    if (bad) {
        fail(u, "the path is too long");
        return;
    }
    if (gft_matches(u->dl, u->man.sha256, u->man.size)) { /* downloaded before (a check since) */
        downloaded(u);
        return;
    }
    /* Can the new build be put where this one is? Say so now, not after the download. */
    f = plat_fopen(u->dl, "wb");
    if (f == NULL) {
        fail(u, "no permission to replace the app");
        return;
    }
    fclose(f);
    gft_url(&u->src, u->tag, u->man.name, url, sizeof url);
    pairs[0] = u->dl;
    pairs[1] = url;
    pairs[2] = NULL;
    if (curl(u, 900, pairs) != 0) {
        fail(u, "cannot run curl");
        return;
    }
    set_step(u, S_DOWNLOAD);
}

static void manifest_fetched(gupd *u)
{
    char mpath[GFT_PATH], spath[GFT_PATH], mname[GUP_NAME_MAX], sname[GUP_NAME_MAX], why[160];
    buf m, s;
    int ok;
    buf_init(&m, GUP_MANIFEST_MAX);
    buf_init(&s, 1024);
    ok = gup_manifest_names(u->platform, mname, sname) == 0 && gft_join(mpath, sizeof mpath, u->dir, PLAT_SEP, mname) == 0 &&
         gft_join(spath, sizeof spath, u->dir, PLAT_SEP, sname) == 0 && gft_read(mpath, GUP_MANIFEST_MAX, &m) == 0 &&
         gft_read(spath, 1024, &s) == 0;
    if (ok && gup_manifest_read(slice_make(m.p, m.len), slice_make(s.p, s.len), u->src.key, u->platform, &u->man, why,
                                sizeof why) != 0) {
        log_msg(LOG_ERROR, "client: the manifest of openfsd client %s fails its check (%s): not updating", u->tag,
                why);
        ok = 0;
    } else if (ok && strcmp(u->man.version, u->tag) != 0) {
        log_msg(LOG_ERROR, "client: the manifest of %s names %s: not updating", u->tag, u->man.version);
        ok = 0;
    } else if (ok && (u->man.size == 0 || u->man.size > GFT_DOWNLOAD_MAX)) {
        ok = 0;
    }
    buf_free(&m);
    buf_free(&s);
    (void)plat_remove(mpath);
    (void)plat_remove(spath);
    if (!ok) {
        u->next_check = u->now + CHECK_EVERY_S;
        u->tag[0] = '\0';
        set_step(u, S_IDLE);
        return;
    }
    start_download(u);
}

static void downloaded(gupd *u)
{
    if (!gft_matches(u->dl, u->man.sha256, u->man.size)) {
        (void)plat_remove(u->dl);
        fail(u, "the download was damaged"); /* not what the signed manifest names */
        return;
    }
    if (u->kind == K_EXE) {
        (void)plat_make_exec(u->dl);
        memcpy(u->staged, u->dl, sizeof u->staged);
        client_ready(u);
        return;
    }
    {
        /* macOS: unpack the .app beside the running one (same volume: the swap is a rename) */
        const char *argv[] = {"/bin/sh", "-c", "rm -rf \"$1\" && mkdir -p \"$1\" && /usr/bin/ditto -x -k \"$2\" \"$1\"",
                              "sh", u->unpack, u->dl, NULL};
        u->proc = plat_spawn(argv, NULL, NULL);
        if (u->proc == NULL) {
            fail(u, "cannot unpack the download");
            return;
        }
        set_step(u, S_UNPACK);
    }
}

static void unpacked(gupd *u, int code)
{
    char bin[GFT_PATH];
    if (code != 0 || gft_join(u->staged, sizeof u->staged, u->unpack, PLAT_SEP, "openfsd-client.app") != 0 ||
        gft_join(bin, sizeof bin, u->staged, "/Contents/MacOS/openfsd-client", "") != 0 || !plat_exists(bin, NULL)) {
        fail(u, "no permission to replace the app");
        return;
    }
    (void)plat_remove(u->dl);
    client_ready(u);
}

void gupd_step(gupd *u, double now)
{
    int code;
    u->now = now;
    if (u->next_check < 0.0)
        u->next_check = now + FIRST_CHECK_S;
    if (u->step == S_IDLE && now >= u->next_check) {
        start_check(u);
        return;
    }
    if (u->proc == NULL)
        return;
    if (plat_poll(u->proc, &code) == 0) {
        if (u->step == S_DOWNLOAD)
            u->serial++; /* progress */
        return;
    }
    u->proc = NULL;
    if (u->step == S_UNPACK) {
        unpacked(u, code);
        return;
    }
    if (code != 0) {
        char e[160], line[200], err[GFT_PATH];
        e[0] = '\0';
        if (gft_join(err, sizeof err, u->dir, PLAT_SEP, "curl.err") == 0)
            gft_curl_error(err, e, sizeof e);
        snprintf(line, sizeof line, "download failed%s%s", e[0] ? ": " : "", e);
        if (u->step == S_DOWNLOAD) {
            /* the network, most likely: no banner, just try again later */
            (void)plat_remove(u->dl);
            u->tag[0] = '\0';
        }
        check_failed(u, line);
        return;
    }
    switch (u->step) {
    case S_LIST:
        listed(u);
        break;
    case S_MANIFEST:
        manifest_fetched(u);
        break;
    case S_DOWNLOAD:
        downloaded(u);
        break;
    default:
        break;
    }
}

int gupd_busy(const gupd *u)
{
    return u->proc != NULL || u->step == S_DOWNLOAD;
}

void gupd_view_get(const gupd *u, gupd_view *v)
{
    memset(v, 0, sizeof *v);
    v->serial = u->serial;
    v->percent = -1;
    memcpy(v->note, u->note, sizeof v->note);
    switch (u->step) {
    case S_OFF:
        v->state = GUPD_OFF;
        break;
    case S_LIST:
    case S_MANIFEST:
        v->state = GUPD_CHECKING;
        break;
    case S_DOWNLOAD:
    case S_UNPACK:
        v->state = GUPD_DOWNLOADING;
        v->percent = u->step == S_DOWNLOAD ? gft_percent(u->dl, u->man.size) : 100;
        break;
    case S_READY:
        v->state = GUPD_READY;
        break;
    case S_FAILED:
        v->state = GUPD_FAILED;
        memcpy(v->why, u->why, sizeof v->why);
        break;
    default:
        v->state = GUPD_IDLE;
        break;
    }
    if (v->state >= GUPD_DOWNLOADING)
        memcpy(v->version, u->tag, sizeof v->version);
}

static void remove_tree(const char *path)
{
    if (plat_exists(path, NULL))
        (void)plat_remove_tree(path);
}

void gupd_skip(gupd *u)
{
    if (u->proc != NULL) {
        plat_kill(u->proc);
        u->proc = NULL;
    }
    if (u->dl[0])
        (void)plat_remove(u->dl);
    if (u->kind == K_APP)
        remove_tree(u->unpack);
    memcpy(u->skip, u->tag, sizeof u->skip);
    u->tag[0] = u->dl[0] = u->staged[0] = '\0';
    u->next_check = u->now + CHECK_EVERY_S;
    set_step(u, S_IDLE);
}

static int install_files(gupd *u, char *why, size_t cap)
{
    char old[GFT_PATH];
    if (u->step != S_READY) {
        snprintf(why, cap, "no update is ready");
        return -1;
    }
    if (gft_join(old, sizeof old, u->target, ".old", "") != 0) {
        snprintf(why, cap, "the path is too long");
        return -1;
    }
#ifdef _WIN32
    /* A running .exe may be renamed but not replaced: move it aside first
     * (removed at the next start). */
    (void)plat_remove(old);
    if (plat_rename(u->target, old) != 0) {
        snprintf(why, cap, "cannot move the old version aside");
        return -1;
    }
#else
    if (u->kind == K_APP) {
        if (plat_exists(old, NULL)) {
            snprintf(why, cap, "an earlier update is being tidied up: try again");
            remove_tree(old);
            return -1;
        }
        if (plat_rename(u->target, old) != 0) {
            snprintf(why, cap, "cannot move the old version aside");
            return -1;
        }
    }
#endif
    if (plat_rename(u->staged, u->target) != 0) {
#ifdef _WIN32
        (void)plat_rename(old, u->target);
#else
        if (u->kind == K_APP)
            (void)plat_rename(old, u->target);
#endif
        snprintf(why, cap, "cannot put the new version in place");
        return -1;
    }
    if (u->kind == K_APP) {
        remove_tree(old);
        remove_tree(u->unpack);
    }
    log_msg(LOG_INFO, "client: installed openfsd client %s", u->tag);
    set_step(u, S_IDLE);
    u->next_check = u->now + CHECK_EVERY_S;
    return 0;
}

int gupd_install(gupd *u, char *why, size_t cap)
{
    if (install_files(u, why, cap) == 0)
        return 0;
    if (u->step == S_READY)
        fail(u, why); /* the banner says why; the running build is untouched */
    return -1;
}

int gupd_relaunch(gupd *u)
{
    if (u->kind == K_APP) {
        const char *argv[] = {"/usr/bin/open", "-n", u->target, NULL};
        return plat_detach(argv);
    } else {
        const char *argv[] = {u->target, NULL};
        return plat_detach(argv);
    }
}

void gupd_check_now(gupd *u)
{
    if (u->step == S_FAILED) {
        u->tag[0] = '\0';
        set_step(u, S_IDLE);
    }
    if (u->step == S_IDLE) {
        u->next_check = u->now;
        set_note(u, "Looking for updates...");
    }
}

/* ---- setup ---------------------------------------------------------------------- */

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* Where the running build lives: a macOS .app, or a plain binary. */
static int locate(gupd *u)
{
    char *p;
    if (plat_self_path(u->self, sizeof u->self) != 0)
        return -1;
    memcpy(u->target, u->self, sizeof u->target);
    u->kind = K_EXE;
#ifdef __APPLE__
    p = strstr(u->target, ".app/Contents/MacOS/");
    if (p == NULL)
        return -1; /* macOS builds are published as an app */
    p[4] = '\0';
    u->kind = K_APP;
    {
        char parent[GFT_PATH];
        char *slash;
        memcpy(parent, u->target, sizeof parent);
        slash = strrchr(parent, '/');
        if (slash == NULL)
            return -1;
        *slash = '\0';
        if (gft_join(u->unpack, sizeof u->unpack, parent, "/.openfsd-client-update", "") != 0)
            return -1;
    }
#else
    (void)p;
#endif
    return 0;
}

/* What an earlier update left behind. */
static void tidy(gupd *u)
{
    char old[GFT_PATH], fresh[GFT_PATH];
    if (gft_join(old, sizeof old, u->target, ".old", "") != 0)
        return;
    if (u->kind == K_APP) {
        remove_tree(old);
        remove_tree(u->unpack);
        return;
    }
    if (plat_exists(old, NULL) && plat_remove(old) != 0)
        log_msg(LOG_INFO, "client: cannot remove %s yet", old);
    if (gft_join(fresh, sizeof fresh, u->self, ".new", "") == 0 && plat_exists(fresh, NULL))
        (void)plat_remove(fresh);
}

static int default_channel(const char *version)
{
    if (gup_is_dev(version))
        return GUP_DEV;
    return strchr(version, '-') != NULL ? GUP_BETA : GUP_STABLE;
}

gupd *gupd_new(const gupd_config *c)
{
    gupd *u;
    if (!gup_is_version(c->version)) {
        log_msg(LOG_INFO, "client: %s is not a release build: no updates", c->version);
        return NULL;
    }
    if (gupd_platform() == NULL || c->work_dir == NULL || c->work_dir[0] == '\0')
        return NULL;
    u = calloc(1, sizeof *u);
    if (u == NULL)
        return NULL;
    u->platform = gupd_platform();
    u->channel = c->channel >= 0 ? c->channel : default_channel(c->version);
    snprintf(u->version, sizeof u->version, "%s", c->version);
    if (c->skip != NULL)
        snprintf(u->skip, sizeof u->skip, "%s", c->skip);
    if (gft_source_get(&u->src) != 0) {
        free(u);
        return NULL;
    }
    if (gft_join(u->dir, sizeof u->dir, c->work_dir, PLAT_SEP, "update") != 0 || plat_mkdir(c->work_dir) != 0 ||
        plat_mkdir(u->dir) != 0 || locate(u) != 0) {
        log_msg(LOG_INFO, "client: updates are off (cannot find where openfsd client is installed)");
        free(u);
        return NULL;
    }
    if (ends_with(u->self, ".new"))
        u->self[strlen(u->self) - 4] = '\0';
    tidy(u);
    u->step = S_IDLE;
    u->next_check = -1.0; /* set on the first step */
    snprintf(u->note, sizeof u->note, "Looks for updates shortly after it starts, then every 6 hours.");
    return u;
}

void gupd_free(gupd *u)
{
    if (u == NULL)
        return;
    if (u->proc != NULL) {
        plat_kill(u->proc);
        if (u->step == S_DOWNLOAD)
            (void)plat_remove(u->dl); /* a part */
    }
    free(u);
}
