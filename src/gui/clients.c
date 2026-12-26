/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The clients on this computer (clients.h). */
#include "gui/clients.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/aead.h"
#include "gui/fetch.h"
#include "gui/lang.h"
#include "gui/platform.h"
#include "gui/updater.h"
#include "text/gui.h"
#include "voice/conf.h" /* its file's name */

#define LOOK_EVERY_S 10.0

typedef struct {
    gad_found found;
    char version[32]; /* the one people know it by */
    /* the one started here */
    plat_proc *proc;
    plat_proc *family; /* the same, kept after it ended, to find the client's window by; NULL: not to be had */
    gcs_window window;
    int preparing;     /* what it said last: a set-up of the client's own comes first */
    double started; /* < 0: none */
    int exit_code;
    int seen, was_online;
    char network[65];
    uint32_t cid;
    char title[GSET_TITLE_MAX + 1]; /* that network's name when it started */
    /* after "not supported" */
    int looking;       /* for a newer adapter */
    unsigned checks;   /* gadc_checks when that began */
    int retried;
    char tried[GUP_VERSION_MAX]; /* the adapter that said so */
} one;

struct gcl {
    char dir[GFT_PATH];
    gadc *ch;
    double look_next;
    one cl[GAD_COUNT];
};

/* ---- looking ------------------------------------------------------------------------ */

static int p_env(void *ud, const char *name, char *out, size_t cap)
{
    (void)ud;
    return plat_env(name, out, cap);
}
static int p_exists(void *ud, const char *path)
{
    (void)ud;
    return plat_exists(path, NULL);
}
static int p_reg(void *ud, const char *key, const char *value, char *out, size_t cap)
{
    (void)ud;
    return plat_reg_string(key, value, out, cap);
}
static int p_installed(void *ud, const char *listed, int i, char *dir, size_t cap)
{
    (void)ud;
    return plat_installed(listed, i, dir, cap);
}
static int p_version(void *ud, const char *path, char *out, size_t cap)
{
    uint64_t size = 0;
    int n;
    (void)ud;
    if (plat_file_version(path, out, cap) == 0)
        return 0;
    if (!plat_exists(path, &size) || size == 0)
        return -1;
    n = snprintf(out, cap, "#%llu", (unsigned long long)size);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

/* What the test's file says about each client. */
static void find_file(gcl *c, const char *path)
{
    char line[GAD_DIR_MAX + 64];
    FILE *f = plat_fopen(path, "rb");
    int i;
    for (i = 0; i < GAD_COUNT; i++)
        memset(&c->cl[i].found, 0, sizeof c->cl[i].found);
    if (f == NULL)
        return;
    while (fgets(line, (int)sizeof line, f) != NULL) {
        char *sp, *bar;
        gad_found *d;
        line[strcspn(line, "\r\n")] = '\0';
        if ((sp = strchr(line, ' ')) == NULL)
            continue;
        *sp++ = '\0';
        if ((i = gad_index(line)) < 0)
            continue;
        d = &c->cl[i].found;
        if ((bar = strchr(sp, '|')) != NULL)
            *bar++ = '\0';
        d->found = gft_join(d->dir, sizeof d->dir, sp, "", "") == 0;
        if (bar != NULL && gft_join(d->version, sizeof d->version, bar, "", "") != 0)
            d->version[0] = '\0';
    }
    fclose(f);
}

void gcl_detect(gcl *c, const gset *s, double now, int force)
{
    const char *test = getenv("OPENFSD_CLIENT_FIND");
    gad_probe p;
    int i;
    if (!force && now < c->look_next)
        return;
    c->look_next = now + LOOK_EVERY_S;
    if (test != NULL && test[0]) {
        find_file(c, test);
        return;
    }
    memset(&p, 0, sizeof p);
    p.os = plat_is_windows() ? GAD_WINDOWS
           : gupd_platform() != NULL && strcmp(gupd_platform(), "macos") == 0 ? GAD_MACOS
                                                                              : GAD_LINUX;
    p.env = p_env;
    p.exists = p_exists;
    p.reg = p_reg;
    p.installed = p_installed;
    p.version = p_version;
    for (i = 0; i < GAD_COUNT; i++)
        gad_detect(gad_at((size_t)i), &p, s->client_dir[i], &c->cl[i].found);
}

const gad_found *gcl_found(const gcl *c, int i) { return &c->cl[i].found; }
const char *gcl_version(const gcl *c, int i) { return c->cl[i].version; }

/* ---- starting ----------------------------------------------------------------------- */

static int state_path(const gcl *c, int i, const char *leaf, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s" PLAT_SEP "%s%s%s", c->dir, gad_at((size_t)i)->id, leaf[0] ? PLAT_SEP : "", leaf);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static void read_status(const gcl *c, int i, gcs_file *f)
{
    char path[GFT_PATH], text[4096];
    double age = 0.0;
    size_t n;
    FILE *fp;
    memset(f, 0, sizeof *f);
    if (state_path(c, i, "status.json", path, sizeof path) != 0 || plat_age_s(path, &age) != 0 ||
        (fp = plat_fopen(path, "rb")) == NULL)
        return;
    n = fread(text, 1, sizeof text, fp);
    fclose(fp);
    f->age = age;
    if (n > 0 && n < sizeof text)
        (void)gcs_parse(f, text, n);
}

int gcl_start(gcl *c, int i, const gset_net *n, const char *name, const char *password, double now, char *why,
              size_t cap)
{
    const gad_info *a = gad_at((size_t)i);
    one *k = &c->cl[i];
    gadc_view v;
    gcs_file was;
    char prog[GFT_PATH], state[GFT_PATH], status[GFT_PATH], voice[GFT_PATH], cid[16], pw[130], network[65];
    const char *argv[32], *language;
    size_t m = 0, len;
    int chosen;
    plat_proc *p;
    if (gset_network_of(n->link, network) != 0 || n->cid == 0) {
        text_snprintf(why, cap, "%s", T(gui_clients_sign_in_first));
        return -1;
    }
    if (gadc_program(c->ch, i, prog, sizeof prog, why, cap) != 0)
        return -1;
    read_status(c, i, &was);
    if (gcs_live(&was, k->proc != NULL) ||
        (k->proc != NULL && !k->seen && now - k->started < GCS_START_S)) { /* a second --launch, say */
        text_snprintf(why, cap, T(gui_clients_is_open), a->name);
        return -1;
    }
    if (state_path(c, i, "", state, sizeof state) != 0 || state_path(c, i, "status.json", status, sizeof status) != 0 ||
        strlen(password) + 2u > sizeof pw) {
        text_snprintf(why, cap, T(gui_clients_too_long), a->name);
        return -1;
    }
    (void)plat_mkdir(state);
    /* an earlier run's says nothing about this one; gone before the start,
       since an adapter that refuses at once writes its only one right away */
    (void)plat_remove(status);
    gadc_view_get(c->ch, i, &v);
    snprintf(cid, sizeof cid, "%lu", (unsigned long)n->cid);
    /* the settings of the voice page; the adapter follows the file, which may
       not be there yet: then they are the defaults */
    if (!gcs_same_release(gadc_version(c->ch), v.installed) ||
        gft_join(voice, sizeof voice, c->dir, PLAT_SEP VOICE_CONF_FILE, "") != 0)
        voice[0] = '\0';
    /* only the user's choice: the adapter finds the account's and the computer's itself */
    language = glang_tag(&chosen);
    if (!chosen || !gcs_same_release(gadc_version(c->ch), v.installed))
        language = "";
    if (gadc_runner() != NULL)
        argv[m++] = gadc_runner();
    argv[m++] = prog;
    m += gcs_args(argv + m, sizeof argv / sizeof argv[0] - m, n, cid, state,
                  /* adapters released with a client, before the list, have a version
                     with a v and do not know these */
                  v.installed[0] != 'v' ? name : "",
                  v.installed[0] != 'v' && k->found.found ? k->found.dir : "", voice, language);
    len = strlen(password);
    memcpy(pw, password, len);
    pw[len] = '\n';
    p = plat_spawn_input(argv, pw, len + 1u);
    crypto_wipe_mem(pw, sizeof pw);
    if (p == NULL) {
        text_snprintf(why, cap, T(gui_clients_cannot_start), a->name);
        return -1;
    }
    if (k->proc != NULL)
        plat_release(k->proc);
    if (k->family != NULL)
        plat_release(k->family);
    k->proc = p;
    k->family = plat_follow(p);
    memset(&k->window, 0, sizeof k->window);
    k->preparing = 0;
    k->started = now;
    k->exit_code = -1;
    k->seen = k->was_online = 0;
    k->looking = 0;
    memcpy(k->network, network, sizeof k->network);
    k->cid = n->cid;
    (void)gft_join(k->title, sizeof k->title, name, "", "");
    memcpy(k->tried, v.installed, sizeof k->tried);
    log_msg(LOG_INFO, TE(gui_log_started), a->name, k->title, cid, v.installed);
    return 0;
}

int gcl_account(const gcl *c, int i, char network[65], uint32_t *cid)
{
    if (c->cl[i].started < 0.0)
        return -1;
    memcpy(network, c->cl[i].network, 65u);
    *cid = c->cl[i].cid;
    return 0;
}

/* ---- following ---------------------------------------------------------------------- */

/* "Not supported" is known: is there a newer adapter? 1 once it is installed. */
static int look_newer(gcl *c, int i, const gadc_view *v)
{
    one *k = &c->cl[i];
    if (!k->looking || gadc_checks(c->ch) == k->checks)
        return 0;
    if (v->listed != 1 || v->state == GADC_FAILED || strcmp(v->offered, k->tried) == 0) {
        k->looking = 0; /* there is none (or it cannot be had now) */
        return 0;
    }
    if (strcmp(v->installed, v->offered) == 0) {
        k->looking = 0;
        k->retried = 1;
        return 1;
    }
    if (v->state != GADC_WORKING)
        gadc_install(c->ch, i);
    return 0;
}

int gcl_starting(const gcl *c, double now)
{
    int i;
    for (i = 0; i < GAD_COUNT; i++)
        if (c->cl[i].family != NULL && !c->cl[i].window.there && now - c->cl[i].started < GCS_START_S)
            return 1;
    return 0;
}

int gcl_poll(gcl *c, const gset_net *shown, double now, gcs_out row[GAD_COUNT], int *which)
{
    char net[65];
    int i, ev = GCL_NOTHING;
    net[0] = '\0';
    if (shown != NULL)
        (void)gset_network_of(shown->link, net);
    for (i = 0; i < GAD_COUNT; i++) {
        one *k = &c->cl[i];
        gadc_view v;
        gcs_in in;
        int code;
        if (k->proc != NULL && plat_poll(k->proc, &code)) {
            k->proc = NULL;
            k->exit_code = code;
            if (code == GCS_EXIT_UNSUPPORTED && !k->seen && !k->retried) {
                k->looking = 1;
                k->checks = gadc_checks(c->ch);
                gadc_check_now(c->ch);
            }
        }
        gadc_view_get(c->ch, i, &v);
        if (ev == GCL_NOTHING && look_newer(c, i, &v)) {
            ev = GCL_AGAIN;
            *which = i;
        }
        memset(&in, 0, sizeof in);
        in.a = gad_at((size_t)i);
        in.found = k->found.found;
        (void)gad_version_shown(in.a, k->found.version, v.builds, k->version, sizeof k->version);
        in.version = k->version;
        in.installed = v.installed;
        in.listed = v.listed;
        in.supports = v.supports;
        in.working = v.state == GADC_WORKING;
        in.percent = v.percent;
        in.why = v.state == GADC_FAILED ? text_get(text_lang_now, v.why) : "";
        read_status(c, i, &in.file);
        in.alive = k->proc != NULL;
        in.exit_code = k->exit_code;
        if (gcs_live(&in.file, in.alive)) {
            if (k->preparing != in.file.preparing) { /* the set-up and the client: a window each */
                k->preparing = in.file.preparing;
                memset(&k->window, 0, sizeof k->window);
            }
            if (!in.file.preparing)
                k->seen = 1;
            else if (k->started >= 0.0)
                k->started = now; /* the client itself starts after this */
        }
        in.since_start = k->started >= 0.0 ? now - k->started : -1.0;
        if (k->started >= 0.0 && !k->window.there && (in.alive || gcs_live(&in.file, 0))) {
            int found = plat_window(k->family);
            int raise = gcs_window_step(&k->window, found, plat_in_front());
            if (raise)
                plat_raise(k->family);
            if (found > 0)
                log_msg(LOG_INFO, raise ? TE(gui_log_window_after_raised) : TE(gui_log_window_after), in.a->name,
                        (int)((now - k->started) * 1000.0));
        }
        in.no_window = !k->window.there;
        in.seen = k->seen;
        in.looking = k->looking;
        in.on = k->started >= 0.0 && shown != NULL && (strcmp(k->network, net) != 0 || k->cid != shown->cid)
                    ? k->title
                    : "";
        in.windows = gadc_platform() != NULL && strncmp(gadc_platform(), "windows-", 8) == 0;
        gcs_decide(&in, &row[i]);
        if (row[i].state == GCS_ONLINE && !k->was_online) {
            k->retried = 0;
            if (k->started >= 0.0 && ev == GCL_NOTHING) {
                k->was_online = 1;
                ev = GCL_ONLINE;
                *which = i;
            }
        }
    }
    return ev;
}

gcl *gcl_new(const char *dir, gadc *ch)
{
    gcl *c = calloc(1, sizeof *c);
    int i;
    if (c == NULL || ch == NULL || gft_join(c->dir, sizeof c->dir, dir, "", "") != 0) {
        free(c);
        return NULL;
    }
    c->ch = ch;
    for (i = 0; i < GAD_COUNT; i++) {
        c->cl[i].started = -1.0;
        c->cl[i].exit_code = -1;
    }
    return c;
}

void gcl_free(gcl *c)
{
    int i;
    if (c == NULL)
        return;
    for (i = 0; i < GAD_COUNT; i++) {
        if (c->cl[i].proc != NULL)
            plat_release(c->cl[i].proc);
        if (c->cl[i].family != NULL)
            plat_release(c->cl[i].family);
    }
    free(c);
}
