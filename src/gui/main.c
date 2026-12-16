/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client: the GUI observer client (docs/client.md).
 *
 * One thread: each pass waits for window events (GLFW) for at most a few
 * milliseconds, runs the network loop without blocking (gs_pump), and draws
 * a frame only when something changed: input, a model change, or motion
 * on the map (gm_anim_interval_ms), at most 60 times a second. With
 * nothing moving it draws once a second (the status bar's numbers).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "core/json.h"
#include "crypto/crypto.h"
#include "gui/adapters.h"
#include "gui/backend.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "gui/ui.h"
#include "gui/updater.h"
#include "net/sock.h"

#define FRAME_S (1.0 / 60.0)
#define NET_POLL_MS 15 /* the longest a datagram waits before the loop reads it */
#define IDLE_S 1.0     /* redraw at least this often while connected */

typedef struct {
    gm_model *m;
    gui g;
    gset set;
    char dir[1024];
    int have_dir;
    uint8_t dev[64];
    int have_dev;
    char network[65]; /* of the current session's link */
    uint32_t cid;
    int quiet;
    gupd *upd;        /* NULL: no updates (not a release build, or turned off) */
    unsigned upd_seen; /* the updater's serial last shown */
    char upd_hide[64]; /* a release whose banner the user put away */
    int relaunch;     /* start the new build once this one has closed */
    unsigned prog_seen; /* the Programs window: the updater's serial last shown */
    double prog_next;   /* ... and when to look at the installed adapters again */
    int keep_file;      /* the settings file did not load: never write over it */
    double launch_next; /* the launcher: when to look at vPilot's status again */
    double vp_started;  /* when the launcher started vPilot (gb_time), 0 never */
    char pw_pending[128]; /* typed for a login, to save in the key store once it works */
    int pw_net;           /* ... for this network */
} app;

static void usage(void)
{
    fputs("usage: openfsd-client [options]\n"
          "  --link URL          join link openfsd://host:port#key\n"
          "  --cid N             account (CID)\n"
          "  --label CALLSIGN    callsign shown to others\n"
          "  --name TEXT         real name\n"
          "  --password-env VAR  read the password from environment variable VAR\n"
          "  --connect           connect at start\n"
          "  --p2p off|group|nearby, --group CODE\n"
          "  --center LAT,LON    map centre (degrees)\n"
          "  --range NM          map radius\n"
          "  --select CALLSIGN   select this aircraft once it is in view\n"
          "  --tune FREQ         open a frequency channel (122.800)\n"
          "  --config DIR        settings directory (default ~/.openfsd-client)\n"
          "  --size WxH          window size (default 1280x800)\n"
          "  --scale F           UI scale (default: the screen's)\n"
          "  --screenshot FILE   write a PNG of the window, then exit (with --exit-after)\n"
          "  --exit-after S      exit after S seconds\n"
          "  --quiet             no log on stderr\n"
          "  --version           print the version and exit\n"
          "  --launch ADAPTER    start an installed adapter (vpilot) and exit\n"
          "  --programs          open the Programs window (updates and adapters)\n",
          stderr);
}

static int default_dir(char *out, size_t cap)
{
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    const char *leaf = "\\openfsd-client";
#else
    const char *base = getenv("HOME");
    const char *leaf = "/.openfsd-client";
#endif
    size_t bn, ln = strlen(leaf);
    if (base == NULL || base[0] == '\0')
        return -1;
    bn = strlen(base);
    if (bn + ln + 1u > cap)
        return -1;
    memcpy(out, base, bn);
    memcpy(out + bn, leaf, ln + 1u);
    return 0;
}

static void copy_z(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sink(void *ud, log_level lvl, const char *line)
{
    app *a = ud;
    const char *t = line;
    if (!a->quiet) {
        fputs(line, stderr);
        fputc('\n', stderr);
    }
    if (strlen(t) > 11u && t[10] == 'T')
        t += 11; /* keep the time of day, drop the date */
    if (a->m != NULL)
        gm_log(a->m, 0, lvl >= LOG_ERROR ? 2 : lvl == LOG_WARN ? 1 : 0, t);
}

static void on_device(void *ud, int registered)
{
    app *a = ud;
    if (a->network[0] == '\0')
        return;
    gset_set_device(&a->set, a->network, a->cid, registered);
    if (a->have_dir && !a->keep_file && gset_save(&a->set, a->dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a->dir);
}

static void save_settings(app *a)
{
    if (a->have_dir && !a->keep_file && gset_save(&a->set, a->dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a->dir);
}

/* The launcher's form into the selected network (a new one if there is
 * none yet and the form has a link). Never the password. */
static void form_to_settings(app *a)
{
    gui_form *f = &a->g.form;
    gset_net *n;
    uint64_t cid = 0;
    if (a->set.sel < 0) {
        gset_net fresh;
        if (f->link[0] == '\0')
            return;
        gset_net_init(&fresh, f->link);
        if (f->title[0] == '\0')
            copy_z(f->title, sizeof f->title, fresh.title);
        if (gset_net_add(&a->set, &fresh) < 0)
            return;
        a->set.sel = (int)a->set.nnet - 1;
    }
    n = &a->set.net[a->set.sel];
    if (strcmp(n->link, f->link) != 0)
        n->saved = 0; /* another network: what is in the key store is not for it */
    if (f->title[0])
        copy_z(n->title, sizeof n->title, f->title);
    copy_z(n->link, sizeof n->link, f->link);
    n->cid = slice_to_u64(slice_cstr(f->cid), 10, &cid) == 0 && cid <= 0x7FFFFFFFu ? (uint32_t)cid : 0;
    copy_z(n->label, sizeof n->label, f->label);
    copy_z(n->real_name, sizeof n->real_name, f->name);
    n->p2p = f->p2p;
    copy_z(n->p2p_group, sizeof n->p2p_group, f->group);
    n->remember = f->remember;
    gset_net_select(&a->set, a->set.sel);
}

/* The selected network into the form. */
static void net_to_form(app *a)
{
    gui_form *f = &a->g.form;
    gm_str s;
    crypto_wipe_mem(f->password, sizeof f->password);
    a->g.form_error[0] = '\0';
    if (a->set.sel < 0) {
        memset(f, 0, sizeof *f);
        f->p2p = V2_P2P_OFF;
        return;
    }
    {
        const gset_net *n = &a->set.net[a->set.sel];
        copy_z(f->title, sizeof f->title, n->title);
        copy_z(f->link, sizeof f->link, n->link);
        gm_str_init(&s, f->cid, sizeof f->cid);
        if (n->cid)
            gm_str_u64(&s, n->cid);
        copy_z(f->label, sizeof f->label, n->label);
        copy_z(f->name, sizeof f->name, n->real_name);
        f->p2p = n->p2p;
        copy_z(f->group, sizeof f->group, n->p2p_group);
        f->remember = n->remember;
    }
}

/* The selected network's account in the key store. 0, or -1 without one. */
static int net_account(const app *a, int i, char out[80])
{
    if (i < 0 || (size_t)i >= a->set.nnet)
        return -1;
    return gset_secret_account(&a->set.net[i], out);
}

/* The password for a login on the selected network: the one typed, else
 * the one in the key store. "" when there is neither (a device key may do). */
static void login_password(app *a, char *out, size_t cap)
{
    gui_form *f = &a->g.form;
    char acct[80];
    out[0] = '\0';
    if (f->password[0]) {
        copy_z(out, cap, f->password);
        return;
    }
    if (a->set.sel >= 0 && a->set.net[a->set.sel].saved && net_account(a, a->set.sel, acct) == 0) {
        int r = plat_secret_get(acct, out, cap);
        if (r != 1) {
            out[0] = '\0';
            if (r == 0) { /* removed by hand from the key store */
                a->set.net[a->set.sel].saved = 0;
                save_settings(a);
            }
        }
    }
}

/* Keep or drop the selected network's password as the form says, once a
 * login with it worked (typed is that password, or "" to keep what is there). */
static void remember_password(app *a, int i, const char *typed)
{
    gset_net *n;
    char acct[80], label[160];
    gm_str s;
    if (i < 0 || (size_t)i >= a->set.nnet || net_account(a, i, acct) != 0)
        return;
    n = &a->set.net[i];
    if (!n->remember) {
        if (n->saved) {
            (void)plat_secret_delete(acct);
            n->saved = 0;
            save_settings(a);
        }
        return;
    }
    if (typed[0] == '\0' || plat_secret_store()[0] == '\0')
        return;
    gm_str_init(&s, label, sizeof label);
    gm_str_puts(&s, "openfsd: ");
    gm_str_puts(&s, n->title);
    gm_str_puts(&s, " (CID ");
    gm_str_u64(&s, n->cid);
    gm_str_putc(&s, ')');
    if (plat_secret_set(acct, label, typed) == 0) {
        n->saved = 1;
        log_msg(LOG_INFO, "client: saved the password for %s in %s", n->title, plat_secret_store());
    } else {
        log_msg(LOG_WARN, "client: cannot save the password in %s", plat_secret_store());
    }
    save_settings(a);
}

static void device_ready(app *a)
{
    gui_form *f = &a->g.form;
    char net[65];
    uint64_t cid = 0;
    f->device_ready = a->have_dev && gset_network_of(f->link, net) == 0 &&
                      slice_to_u64(slice_cstr(f->cid), 10, &cid) == 0 && cid <= 0xFFFFFFFFu &&
                      gset_device_registered(&a->set, net, (uint32_t)cid);
}

static void do_connect(app *a)
{
    gui *g = &a->g;
    gui_form *f = &g->form;
    gs_config c;
    uint64_t cid = 0;
    char err[160], pw[128];
    g->form_error[0] = '\0';
    if (slice_to_u64(slice_cstr(f->cid), 10, &cid) != 0 || cid == 0 || cid > 0x7FFFFFFFu) {
        copy_z(g->form_error, sizeof g->form_error, "the CID is a number");
        return;
    }
    if (gset_network_of(f->link, a->network) != 0) {
        copy_z(g->form_error, sizeof g->form_error, "a join link looks like openfsd://host:port#key");
        return;
    }
    a->cid = (uint32_t)cid;
    form_to_settings(a);
    save_settings(a);
    device_ready(a);
    login_password(a, pw, sizeof pw);
    /* a typed password goes to the key store once the login works */
    copy_z(a->pw_pending, sizeof a->pw_pending, f->password);
    a->pw_net = a->set.sel;
    gs_config_defaults(&c);
    c.link = f->link;
    c.cid = (uint32_t)cid;
    c.password = pw[0] ? pw : NULL;
    c.label = f->label;
    c.real_name = f->name;
    c.device_secret = a->have_dev ? a->dev : NULL;
    c.device_name = "openfsd-client";
    c.device_login = f->device_ready && c.password == NULL;
    c.p2p_mode = (uint8_t)f->p2p;
    c.p2p_group = f->group;
    c.on_device = on_device;
    c.ud = a;
    err[0] = '\0';
    gm_reset_session(a->m);
    g->s = gs_new(&c, a->m, err, sizeof err);
    crypto_wipe_mem(f->password, sizeof f->password);
    crypto_wipe_mem(pw, sizeof pw);
    if (g->s == NULL) {
        crypto_wipe_mem(a->pw_pending, sizeof a->pw_pending);
        copy_z(g->form_error, sizeof g->form_error, err[0] ? err : "cannot connect");
    }
}

#ifdef _WIN32
#define DIR_SEP "\\"
#else
#define DIR_SEP "/"
#endif
#define VP_STATE "vpilot" /* the vPilot adapter's state, in the client's directory */
static void login_worked(app *a);
#define VP_STALE_S 4.0    /* it writes its status every second while it runs */
#define VP_START_S 30.0   /* how long vPilot may take to start before it counts as not running */

static int vp_path(const app *a, const char *leaf, char *out, size_t cap)
{
    gm_str s;
    if (!a->have_dir)
        return -1;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a->dir);
    gm_str_puts(&s, DIR_SEP VP_STATE);
    if (leaf != NULL) {
        gm_str_puts(&s, DIR_SEP);
        gm_str_puts(&s, leaf);
    }
    return s.n + 1u < cap ? 0 : -1;
}

/* Start vPilot with the adapter on the selected network, logged in with
 * its account: no window of the adapter's own, the password on stdin. */
static int launch_vpilot(app *a, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char prog[1024], state[1100], cidz[16], pw[130], net[65];
    const char *argv[24];
    size_t k = 0;
    uint64_t cid = 0;
    gm_str s;
    int r;
    if (gupd_adapter_program("vpilot", prog, sizeof prog, why, cap) != 0)
        return -1;
    if (slice_to_u64(slice_cstr(f->cid), 10, &cid) != 0 || cid == 0 || cid > 0x7FFFFFFFu) {
        copy_z(why, cap, "the CID is a number");
        return -1;
    }
    if (gset_network_of(f->link, net) != 0) {
        copy_z(why, cap, "a join link looks like openfsd://host:port#key");
        return -1;
    }
    if (vp_path(a, NULL, state, sizeof state) != 0) {
        copy_z(why, cap, "there is no settings directory for vPilot's state");
        return -1;
    }
    form_to_settings(a);
    save_settings(a);
    (void)plat_mkdir(a->dir);
    (void)plat_mkdir(state);
    gm_str_init(&s, cidz, sizeof cidz);
    gm_str_u64(&s, cid);
    if (gupd_adapter_runner() != NULL)
        argv[k++] = gupd_adapter_runner(); /* Wine, outside Windows */
    argv[k++] = prog;
    argv[k++] = "--headless";
    argv[k++] = "--no-dialogs";
    argv[k++] = "--join";
    argv[k++] = f->link;
    argv[k++] = "--state";
    argv[k++] = state;
    argv[k++] = "--p2p";
    argv[k++] = gset_p2p_name(f->p2p);
    if (f->p2p == V2_P2P_GROUP && f->group[0]) {
        argv[k++] = "--p2p-group";
        argv[k++] = f->group;
    }
    argv[k++] = "--cid";
    argv[k++] = cidz;
    if (f->name[0]) {
        argv[k++] = "--name";
        argv[k++] = f->name;
    }
    argv[k++] = "--password-stdin";
    argv[k] = NULL;
    login_password(a, pw, sizeof pw - 1u);
    copy_z(a->pw_pending, sizeof a->pw_pending, f->password);
    a->pw_net = a->set.sel;
    crypto_wipe_mem(f->password, sizeof f->password);
    {
        size_t n = strlen(pw);
        pw[n] = '\n';
        r = plat_detach_input(argv, pw, n + 1u);
    }
    crypto_wipe_mem(pw, sizeof pw);
    if (r != 0) {
        crypto_wipe_mem(a->pw_pending, sizeof a->pw_pending);
        a->pw_net = -1;
        copy_z(why, cap, "cannot start the vPilot adapter");
        return -1;
    }
    {
        /* what an earlier run left says nothing about this one */
        char st[1200];
        if (vp_path(a, "status.json", st, sizeof st) == 0)
            (void)remove(st);
    }
    log_msg(LOG_INFO, "client: started vPilot on %s as CID %s", f->title[0] ? f->title : f->link, cidz);
    return 0;
}

/* The vPilot adapter's line on the launcher, from what is installed and
 * the status file it writes while it runs. */
static void vp_status(app *a, double now)
{
    gui_launcher *l = &a->g.launch;
    gupd_adapter_view v[GUI_ADAPTERS];
    size_t n = gupd_adapter_views(a->upd, v, GUI_ADAPTERS), i;
    const gupd_adapter_view *vp = NULL;
    char path[1200], text[4096], callsign[16], err[160];
    json_tok t[48];
    double age = 0.0;
    int nt = -1, stopped = 0, online = 0, reconnecting = 0, client = 0;
    for (i = 0; i < n; i++)
        if (strcmp(v[i].id, "vpilot") == 0)
            vp = &v[i];
    if (vp == NULL) {
        l->vp = GUI_VP_HIDDEN;
        return;
    }
    if (vp->state == GUPD_AD_WORKING) {
        l->vp = GUI_VP_INSTALLING;
        copy_z(l->vp_text, sizeof l->vp_text, "Installing the vPilot adapter...");
        return;
    }
    if (!vp->installed[0]) {
        l->vp = vp->state == GUPD_AD_FAILED ? GUI_VP_FAILED : GUI_VP_MISSING;
        copy_z(l->vp_text, sizeof l->vp_text,
               vp->state == GUPD_AD_FAILED ? vp->why
               : a->upd != NULL           ? "Fly vPilot on this network"
                                          : "Only a released client installs it");
        if (l->vp == GUI_VP_FAILED)
            l->vp = GUI_VP_MISSING; /* the button installs it again */
        return;
    }
    callsign[0] = err[0] = '\0';
    if (vp_path(a, "status.json", path, sizeof path) == 0 && plat_age_s(path, &age) == 0) {
        FILE *fp = plat_fopen(path, "rb");
        size_t got = 0;
        if (fp != NULL) {
            got = fread(text, 1, sizeof text, fp);
            fclose(fp);
        }
        if (got > 0 && got < sizeof text)
            nt = json_parse(slice_make(text, got), t, (int)(sizeof t / sizeof t[0]));
    }
    if (nt > 0) {
        int k;
        if ((k = json_get(t, 0, "stopped")) >= 0)
            (void)json_bool(&t[k], &stopped);
        if ((k = json_get(t, 0, "online")) >= 0)
            (void)json_bool(&t[k], &online);
        if ((k = json_get(t, 0, "reconnecting")) >= 0)
            (void)json_bool(&t[k], &reconnecting);
        if ((k = json_get(t, 0, "client_connected")) >= 0)
            (void)json_bool(&t[k], &client);
        if ((k = json_get(t, 0, "callsign")) >= 0)
            (void)json_string(&t[k], callsign, sizeof callsign);
        if ((k = json_get(t, 0, "error")) >= 0)
            (void)json_string(&t[k], err, sizeof err);
    }
    if (nt > 0 && stopped) {
        l->vp = err[0] ? GUI_VP_FAILED : GUI_VP_READY;
        copy_z(l->vp_text, sizeof l->vp_text, err[0] ? err : "vPilot closed");
    } else if (nt > 0 && age <= VP_STALE_S) {
        gm_str s;
        gm_str_init(&s, l->vp_text, sizeof l->vp_text);
        if (online) {
            l->vp = GUI_VP_ONLINE;
            gm_str_puts(&s, "vPilot is online");
            if (callsign[0]) {
                gm_str_puts(&s, " as ");
                gm_str_puts(&s, callsign);
            }
            if (a->pw_net >= 0 && a->g.s == NULL)
                login_worked(a);
        } else {
            l->vp = GUI_VP_RUNNING;
            gm_str_puts(&s, reconnecting ? "vPilot is reconnecting..."
                            : client     ? "vPilot is logging in..."
                                         : "vPilot is open: press Connect in vPilot");
        }
    } else if (a->vp_started > 0.0 && now - a->vp_started < VP_START_S) {
        l->vp = GUI_VP_STARTING;
        copy_z(l->vp_text, sizeof l->vp_text, "Starting vPilot...");
    } else {
        l->vp = GUI_VP_READY;
        gm_str s;
        gm_str_init(&s, l->vp_text, sizeof l->vp_text);
        gm_str_puts(&s, "vPilot adapter ");
        gm_str_puts(&s, vp->installed);
    }
}

/* The launcher's list and vPilot's line: every second while it shows. */
static int launcher_poll(app *a, double now)
{
    gui_launcher *l = &a->g.launch;
    size_t i;
    if (now < a->launch_next)
        return 0;
    a->launch_next = now + 1.0;
    l->nnet = (int)a->set.nnet;
    l->sel = a->set.sel;
    for (i = 0; i < a->set.nnet && i < GUI_NETS; i++)
        copy_z(l->title[i], sizeof l->title[i], a->set.net[i].title);
    copy_z(l->store, sizeof l->store, plat_secret_store());
    l->saved = a->set.sel >= 0 && a->set.net[a->set.sel].saved;
    vp_status(a, now);
    return 1;
}

/* A button on the launcher. */
static void launcher_request(app *a)
{
    gui_launcher *l = &a->g.launch;
    gui *g = &a->g;
    char why[200], acct[80];
    int req = l->request;
    l->request = GUI_LREQ_NONE;
    why[0] = '\0';
    switch (req) {
    case GUI_LREQ_SELECT:
        form_to_settings(a);
        gset_net_select(&a->set, l->req_index);
        net_to_form(a);
        save_settings(a);
        break;
    case GUI_LREQ_ADD: {
        gset_net n;
        form_to_settings(a);
        gset_net_init(&n, NULL);
        if (gset_net_add(&a->set, &n) >= 0)
            gset_net_select(&a->set, (int)a->set.nnet - 1);
        net_to_form(a);
        save_settings(a);
        break;
    }
    case GUI_LREQ_REMOVE:
        if (a->set.sel >= 0) {
            if (a->set.net[a->set.sel].saved && net_account(a, a->set.sel, acct) == 0)
                (void)plat_secret_delete(acct);
            gset_net_remove(&a->set, (size_t)a->set.sel);
            net_to_form(a);
            save_settings(a);
        }
        break;
    case GUI_LREQ_FORGET:
        if (a->set.sel >= 0) {
            if (net_account(a, a->set.sel, acct) == 0)
                (void)plat_secret_delete(acct);
            a->set.net[a->set.sel].saved = 0;
            save_settings(a);
        }
        break;
    case GUI_LREQ_VPILOT:
        g->form_error[0] = '\0';
        if (launch_vpilot(a, why, sizeof why) != 0)
            copy_z(g->form_error, sizeof g->form_error, why);
        else
            a->vp_started = gb_time();
        break;
    case GUI_LREQ_INSTALL:
        if (a->upd == NULL || gupd_adapter_install(a->upd, "vpilot", why, sizeof why) != 0)
            copy_z(g->form_error, sizeof g->form_error,
                   why[0] ? why : "only a released client installs adapters (see Programs)");
        break;
    default:
        break;
    }
    a->launch_next = 0.0;
    device_ready(a);
}

/* The map's session is online: keep (or drop) the password it used. */
static void login_worked(app *a)
{
    if (a->pw_net < 0)
        return;
    remember_password(a, a->pw_net, a->pw_pending);
    crypto_wipe_mem(a->pw_pending, sizeof a->pw_pending);
    a->pw_net = -1;
}

static void disconnect(app *a, const char *why)
{
    gs_free(a->g.s);
    a->g.s = NULL;
    gm_disconnected(a->m, why);
}

static int write_file(const char *path, const buf *b)
{
    FILE *f = fopen(path, "wb");
    int rc = 0;
    if (f == NULL)
        return -1;
    if (fwrite(b->p, 1, b->len, f) != b->len)
        rc = -1;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

/* ---- updates (updater.h) -------------------------------------------------- */

/* Step the updater and copy what it says into the banner. 1 if that changed. */
static int update_poll(app *a, double now)
{
    gupd_view v;
    gui_update *u = &a->g.upd;
    gupd_step(a->upd, now);
    gupd_view_get(a->upd, &v);
    if (v.serial == a->upd_seen && u->state != GUI_UPD_DOWNLOADING)
        return 0;
    a->upd_seen = v.serial;
    u->state = v.state == GUPD_DOWNLOADING ? GUI_UPD_DOWNLOADING
             : v.state == GUPD_READY       ? GUI_UPD_READY
             : v.state == GUPD_FAILED      ? GUI_UPD_FAILED
                                           : GUI_UPD_NONE;
    if (u->state != GUI_UPD_NONE && strcmp(v.version, a->upd_hide) == 0 && u->state != GUI_UPD_DOWNLOADING)
        u->state = GUI_UPD_NONE; /* put away: it installs when the client closes */
    copy_z(u->version, sizeof u->version, v.version);
    copy_z(u->why, sizeof u->why, v.why);
    u->percent = v.percent;
    return 1;
}

/* The Programs window: refresh it from the updater when that changed, and
 * every second while it is open (installed versions are files). 1 if
 * anything was copied. */
static int programs_poll(app *a, double now)
{
    gui_programs *p = &a->g.prog;
    gupd_adapter_view v[GUI_ADAPTERS];
    size_t n, i;
    unsigned serial = 0;
    if (a->upd != NULL) {
        gupd_view uv;
        gupd_view_get(a->upd, &uv);
        serial = uv.serial;
        copy_z(p->note, sizeof p->note, uv.note);
    }
    if (serial == a->prog_seen && now < a->prog_next)
        return 0;
    a->prog_seen = serial;
    a->prog_next = now + 1.0;
    copy_z(p->version, sizeof p->version, OPENFSD_VERSION);
    p->release = a->upd != NULL;
    n = gupd_adapter_views(a->upd, v, GUI_ADAPTERS);
    p->nad = (int)n;
    for (i = 0; i < n; i++) {
        gui_adapter *d = &p->ad[i];
        copy_z(d->id, sizeof d->id, v[i].id);
        copy_z(d->title, sizeof d->title, v[i].title);
        copy_z(d->about, sizeof d->about, v[i].about);
        copy_z(d->installed, sizeof d->installed, v[i].installed);
        copy_z(d->why, sizeof d->why, v[i].why);
        d->percent = v[i].percent;
        d->state = v[i].state == GUPD_AD_INSTALLED ? GUI_AD_INSTALLED
                 : v[i].state == GUPD_AD_WORKING   ? GUI_AD_WORKING
                 : v[i].state == GUPD_AD_FAILED    ? GUI_AD_FAILED
                                                   : GUI_AD_NONE;
    }
    return 1;
}

/* A button in the Programs window. */
static void programs_request(app *a)
{
    gui_programs *p = &a->g.prog;
    char why[160];
    int req = p->request, r = 0;
    p->request = GUI_PREQ_NONE;
    why[0] = '\0';
    switch (req) {
    case GUI_PREQ_CHECK:
        if (a->upd != NULL)
            gupd_check_now(a->upd);
        break;
    case GUI_PREQ_INSTALL:
        r = a->upd != NULL ? gupd_adapter_install(a->upd, p->req_id, why, sizeof why) : -1;
        break;
    case GUI_PREQ_REMOVE:
        r = gupd_adapter_remove(a->upd, p->req_id, why, sizeof why);
        break;
    case GUI_PREQ_LAUNCH:
        r = gupd_adapter_launch(p->req_id, why, sizeof why);
        break;
    default:
        break;
    }
    if (r != 0 && why[0])
        gm_log(a->m, 0, 1, why);
    a->prog_next = 0.0; /* show the outcome now */
    a->prog_seen = ~0u;
}

/* What the user chose on the banner. 1: close now and start the new build. */
static int update_request(app *a)
{
    gui_update *u = &a->g.upd;
    int req = u->request;
    char why[200];
    u->request = GUI_UREQ_NONE;
    if (a->upd == NULL)
        return 0;
    switch (req) {
    case GUI_UREQ_RESTART:
        if (gupd_install(a->upd, why, sizeof why) == 0) {
            a->relaunch = 1;
            return 1;
        }
        log_msg(LOG_ERROR, "client: cannot install the update: %s", why);
        break;
    case GUI_UREQ_SKIP:
        copy_z(a->set.update_skip, sizeof a->set.update_skip, u->version);
        gupd_skip(a->upd);
        break;
    case GUI_UREQ_PAGE: {
        char url[256];
        gupd_page_url(a->upd, url, sizeof url);
        if (plat_open_url(url) != 0)
            log_msg(LOG_WARN, "client: cannot open %s", url);
        break;
    }
    case GUI_UREQ_ON_QUIT:
    case GUI_UREQ_DISMISS:
        copy_z(a->upd_hide, sizeof a->upd_hide, u->version);
        break;
    default:
        break;
    }
    a->upd_seen = ~0u; /* show the new state */
    return 0;
}

/* The client is closing: put a downloaded release in place (it starts next
 * time), or start it now when the user asked for a restart. */
static void update_finish(app *a)
{
    gupd_view v;
    char why[200];
    if (a->upd == NULL)
        return;
    gupd_view_get(a->upd, &v);
    if (v.state == GUPD_READY && gupd_install(a->upd, why, sizeof why) != 0)
        log_msg(LOG_WARN, "client: cannot install the update: %s", why);
    if (a->relaunch && gupd_relaunch(a->upd) != 0)
        log_msg(LOG_ERROR, "client: cannot start the new openfsd client; start it again by hand");
    gupd_free(a->upd);
    a->upd = NULL;
}

static int parse_pair(const char *z, char sep, double *a, double *b)
{
    const char *c = strchr(z, sep);
    if (c == NULL)
        return -1;
    return slice_to_double(slice_make(z, (size_t)(c - z)), a) == 0 && slice_to_double(slice_cstr(c + 1), b) == 0
               ? 0
               : -1;
}

int main(int argc, char **argv)
{
    static app a;
    gb *b;
    struct nk_context *ctx;
    const char *opt_launch = NULL;
    char launch_why[200];
    const char *opt_link = NULL, *opt_label = NULL, *opt_name = NULL, *opt_pw_env = NULL, *opt_dir = NULL;
    const char *opt_select = NULL, *opt_tune = NULL, *opt_shot = NULL, *opt_p2p = NULL, *opt_group = NULL;
    uint64_t opt_cid = 0;
    int opt_connect = 0, have_center = 0, have_range = 0, rc = 0, i, win_w = 1280, win_h = 800;
    double c_lat = 0, c_lon = 0, range = 0, exit_after = 0, scale = 0;
    double last_draw = -1.0, next_anim = -1.0;
    unsigned long long drawn = ~0ull;
    int followup = 2, opt_programs = 0;
    char err[160];

    for (i = 1; i < argc; i++) {
        const char *o = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        int takes = 1;
        if (strcmp(o, "--connect") == 0) {
            opt_connect = 1;
            takes = 0;
        } else if (strcmp(o, "--quiet") == 0) {
            a.quiet = 1;
            takes = 0;
        } else if (strcmp(o, "--help") == 0 || strcmp(o, "-h") == 0) {
            usage();
            return 0;
        } else if (strcmp(o, "--version") == 0) {
            puts("openfsd-client " OPENFSD_VERSION);
            return 0;
        } else if (strcmp(o, "--programs") == 0) {
            opt_programs = 1;
            takes = 0;
        } else if (v == NULL) {
            fprintf(stderr, "openfsd-client: %s needs a value\n", o);
            return 2;
        } else if (strcmp(o, "--launch") == 0) {
            opt_launch = v; /* the Start menu's shortcut to an adapter: no window */
        } else if (strcmp(o, "--link") == 0) {
            opt_link = v;
        } else if (strcmp(o, "--cid") == 0) {
            if (slice_to_u64(slice_cstr(v), 10, &opt_cid) != 0 || opt_cid == 0 || opt_cid > 0xFFFFFFFFu) {
                fputs("openfsd-client: --cid takes a number\n", stderr);
                return 2;
            }
        } else if (strcmp(o, "--label") == 0) {
            opt_label = v;
        } else if (strcmp(o, "--name") == 0) {
            opt_name = v;
        } else if (strcmp(o, "--password-env") == 0) {
            opt_pw_env = v;
        } else if (strcmp(o, "--p2p") == 0) {
            opt_p2p = v;
        } else if (strcmp(o, "--group") == 0) {
            opt_group = v;
        } else if (strcmp(o, "--center") == 0) {
            if (parse_pair(v, ',', &c_lat, &c_lon) != 0 || c_lat < -89.0 || c_lat > 89.0 || c_lon < -180.0 ||
                c_lon > 180.0) {
                fputs("openfsd-client: --center takes LAT,LON in degrees\n", stderr);
                return 2;
            }
            have_center = 1;
        } else if (strcmp(o, "--range") == 0) {
            if (slice_to_double(slice_cstr(v), &range) != 0 || range < 0.5 || range > 6000.0) {
                fputs("openfsd-client: --range takes nautical miles (0.5 to 6000)\n", stderr);
                return 2;
            }
            have_range = 1;
        } else if (strcmp(o, "--select") == 0) {
            opt_select = v;
        } else if (strcmp(o, "--tune") == 0) {
            opt_tune = v;
        } else if (strcmp(o, "--config") == 0) {
            opt_dir = v;
        } else if (strcmp(o, "--size") == 0) {
            double w = 0, h = 0;
            if (parse_pair(v, 'x', &w, &h) != 0 || w < 640 || h < 420 || w > 8192 || h > 8192) {
                fputs("openfsd-client: --size takes WxH (at least 640x420)\n", stderr);
                return 2;
            }
            win_w = (int)w;
            win_h = (int)h;
        } else if (strcmp(o, "--scale") == 0) {
            if (slice_to_double(slice_cstr(v), &scale) != 0 || scale < 0.5 || scale > 4.0) {
                fputs("openfsd-client: --scale takes 0.5 to 4\n", stderr);
                return 2;
            }
        } else if (strcmp(o, "--screenshot") == 0) {
            opt_shot = v;
        } else if (strcmp(o, "--exit-after") == 0) {
            if (slice_to_double(slice_cstr(v), &exit_after) != 0 || exit_after <= 0.0) {
                fputs("openfsd-client: --exit-after takes seconds\n", stderr);
                return 2;
            }
        } else {
            fprintf(stderr, "openfsd-client: unknown option %s\n", o);
            usage();
            return 2;
        }
        i += takes;
    }
    if (opt_shot != NULL && exit_after <= 0.0) {
        fputs("openfsd-client: --screenshot needs --exit-after\n", stderr);
        return 2;
    }
    if (sock_global_init() != 0) {
        fputs("openfsd-client: cannot start networking\n", stderr);
        return 1;
    }
    a.m = gm_new();
    if (a.m == NULL) {
        fputs("openfsd-client: out of memory\n", stderr);
        return 1;
    }
    log_set_sink(sink, &a);

    /* settings and the device key */
    gset_defaults(&a.set);
    if (opt_dir != NULL) {
        copy_z(a.dir, sizeof a.dir, opt_dir);
        a.have_dir = 1;
    } else {
        a.have_dir = default_dir(a.dir, sizeof a.dir) == 0;
    }
    if (a.have_dir) {
        if (gset_load(&a.set, a.dir) != 0) {
            /* its saved networks would be lost: leave it as it is */
            a.keep_file = 1;
            log_msg(LOG_WARN, "client: cannot read the settings in %s (they stay as they are, and nothing is "
                              "saved until that file can be read)", a.dir);
        }
        a.have_dev = gset_device_key(a.dir, a.dev) == 0;
        if (!a.have_dev)
            log_msg(LOG_WARN, "client: no device key in %s: every login needs the password", a.dir);
    }
    gset_migrate(&a.set);
    a.pw_net = -1;
    launch_why[0] = '\0';
    if (opt_link != NULL) {
        /* a link on the command line: its saved network, or a new one */
        size_t k;
        a.set.sel = -1;
        for (k = 0; k < a.set.nnet; k++)
            if (strcmp(a.set.net[k].link, opt_link) == 0)
                gset_net_select(&a.set, (int)k);
    }
    net_to_form(&a);
    if (opt_launch != NULL) {
        /* vPilot on the network the launcher shows, logged in with its account; anything
           else as it comes. Nothing saved yet: open the launcher to set one up. */
        if (strcmp(opt_launch, "vpilot") == 0 && a.set.sel >= 0 && a.set.net[a.set.sel].cid != 0) {
            if (launch_vpilot(&a, launch_why, sizeof launch_why) == 0) {
                rc = 0;
                goto early;
            }
        } else if (strcmp(opt_launch, "vpilot") != 0) {
            rc = gupd_adapter_launch(opt_launch, launch_why, sizeof launch_why) == 0 ? 0 : 1;
            if (rc != 0)
                fprintf(stderr, "openfsd-client: %s\n", launch_why);
            goto early;
        } else {
            copy_z(launch_why, sizeof launch_why, "Set up a network to fly vPilot on: its join link and your CID.");
        }
    }

    /* not in scripted runs (screenshots), unless a test points it at its own release server */
    if (a.have_dir && a.set.updates &&
        ((opt_shot == NULL && exit_after <= 0.0) || getenv("OPENFSD_CLIENT_UPDATE_URL") != NULL)) {
        gupd_config uc;
        memset(&uc, 0, sizeof uc);
        uc.version = OPENFSD_VERSION;
        uc.channel = a.set.update_channel;
        uc.skip = a.set.update_skip;
        uc.work_dir = a.dir;
        a.upd = gupd_new(&uc);
    }

    b = gb_open("openfsd client", win_w, win_h, (float)scale, err, sizeof err);
    if (b == NULL) {
        fprintf(stderr, "openfsd-client: %s\n", err);
        gm_free(a.m);
        return 1;
    }
    ctx = gb_nk(b);
    gui_style(ctx);
    gui_init(&a.g, a.m);
    a.g.prog.open = opt_programs;
    net_to_form(&a); /* gui_init cleared it */
    copy_z(a.g.form_error, sizeof a.g.form_error, launch_why);
    {
        gui_form *f = &a.g.form;
        gm_str s;
        if (opt_link != NULL)
            copy_z(f->link, sizeof f->link, opt_link);
        if (opt_cid) {
            gm_str_init(&s, f->cid, sizeof f->cid);
            gm_str_u64(&s, opt_cid);
        }
        if (opt_label != NULL)
            copy_z(f->label, sizeof f->label, opt_label);
        if (opt_name != NULL)
            copy_z(f->name, sizeof f->name, opt_name);
        if (opt_group != NULL)
            copy_z(f->group, sizeof f->group, opt_group);
        if (opt_p2p != NULL) {
            int p = gset_p2p_parse(opt_p2p);
            if (p < 0) {
                fputs("openfsd-client: --p2p takes off, group or nearby\n", stderr);
                rc = 2;
                goto out;
            }
            f->p2p = p;
        }
        if (opt_pw_env != NULL) {
            const char *pw = getenv(opt_pw_env);
            if (pw != NULL)
                copy_z(f->password, sizeof f->password, pw);
        }
    }
    a.g.want_range = 60.0;
    if (a.set.have_view) {
        a.g.v.lat0 = a.set.lat;
        a.g.v.lon0 = a.set.lon;
        a.g.want_range = a.set.range_nm;
    }
    if (have_center) {
        a.g.v.lat0 = c_lat;
        a.g.v.lon0 = c_lon;
    }
    if (have_range)
        a.g.want_range = range;
    if (opt_tune != NULL) {
        uint32_t khz;
        if (gm_parse_freq(opt_tune, &khz) == 0)
            gm_chat_open(a.m, gm_chat_channel(a.m, GM_CH_FREQ, 0, khz));
    }
    if (opt_connect)
        a.g.request = GUI_REQ_CONNECT;

    for (;;) {
        double now = gb_time(), until;
        int wait_ms, due, shoot;
        unsigned ev;
        /* sleep until the next reason to draw, input, or the network's turn */
        due = followup > 0 || a.m->changes != drawn || (next_anim >= 0.0 && now >= next_anim);
        until = due ? last_draw + FRAME_S : (next_anim >= 0.0 ? next_anim : now + 1.0);
        if (exit_after > 0.0 && until > exit_after)
            until = exit_after;
        wait_ms = (int)((until - now) * 1000.0);
        if (wait_ms < 0)
            wait_ms = 0;
        if (a.g.s != NULL)
            wait_ms = gs_timeout_ms(a.g.s, wait_ms < NET_POLL_MS ? wait_ms : NET_POLL_MS);
        if (a.upd != NULL && gupd_busy(a.upd) && wait_ms > 250)
            wait_ms = 250; /* a download: keep the progress moving */
        ev = gb_wait(b, wait_ms);
        if (a.upd != NULL && update_poll(&a, gb_time()))
            followup = 2;
        if (a.g.prog.open && programs_poll(&a, gb_time()))
            followup = 2;
        if (a.g.s != NULL && gs_pump(a.g.s, 0) != 0) {
            disconnect(&a, "the network loop failed");
            log_msg(LOG_ERROR, "client: the network loop failed");
        }
        if (gb_should_close(b))
            break;
        if (a.g.s != NULL && a.m->st.state == GM_ONLINE && a.pw_net >= 0)
            login_worked(&a);
        if (a.g.s != NULL && a.m->st.state == GM_FAILED) {
            /* the session gave up (refused, killed, unreachable): back to the form */
            gs_free(a.g.s);
            a.g.s = NULL;
            crypto_wipe_mem(a.pw_pending, sizeof a.pw_pending);
            a.pw_net = -1;
            device_ready(&a);
        }
        if (a.g.s == NULL && launcher_poll(&a, gb_time()))
            followup = 2;
        now = gb_time();
        shoot = exit_after > 0.0 && now >= exit_after;
        due = ev > 0 || followup > 0 || a.m->changes != drawn || (next_anim >= 0.0 && now >= next_anim);
        if (shoot || (due && now - last_draw >= FRAME_S)) {
            float w, h;
            buf shot;
            int anim;
            if (opt_select != NULL && a.g.s != NULL) {
                size_t k;
                for (k = 0; k < a.m->ntr; k++)
                    if (strcmp(a.m->tr[k].label, opt_select) == 0 && a.m->tr[k].have_pose) {
                        gui_select(&a.g, a.m->tr[k].session);
                        opt_select = NULL;
                        break;
                    }
            }
            if (a.g.s != NULL)
                gs_frame(a.g.s, &a.g.v);
            if (a.g.s == NULL)
                device_ready(&a);
            gb_input_end(b);
            gb_size(b, &w, &h, NULL);
            gui_draw(&a.g, ctx, w, h);
            drawn = a.m->changes;
            buf_init(&shot, 256u * 1024u * 1024u);
            if (gb_render(b, shoot && opt_shot ? &shot : NULL) != 0 && shoot && opt_shot)
                rc = 1;
            if (shoot && opt_shot) {
                if (rc == 0 && !shot.err && write_file(opt_shot, &shot) == 0) {
                    log_msg(LOG_INFO, "client: wrote %s", opt_shot);
                } else {
                    log_msg(LOG_ERROR, "client: cannot write %s", opt_shot);
                    rc = 1;
                }
            }
            buf_free(&shot);
            last_draw = now;
            followup = ev > 0 ? 2 : followup > 0 ? followup - 1 : 0;
            anim = gm_anim_interval_ms(a.m, &a.g.v);
            if (anim < 0 && a.g.s != NULL)
                anim = (int)(IDLE_S * 1000.0);
            next_anim = anim >= 0 ? now + (double)anim / 1000.0 : -1.0;
            if (shoot)
                break;
            if (a.g.request == GUI_REQ_CONNECT) {
                a.g.request = GUI_REQ_NONE;
                if (a.g.s == NULL)
                    do_connect(&a);
                followup = 2;
            } else if (a.g.request == GUI_REQ_DISCONNECT) {
                a.g.request = GUI_REQ_NONE;
                disconnect(&a, "logged off");
                followup = 2;
            }
            if (a.g.upd.request != GUI_UREQ_NONE) {
                if (update_request(&a))
                    break; /* restart into the new build */
                followup = 2;
            }
            if (a.g.prog.request != GUI_PREQ_NONE) {
                programs_request(&a);
                followup = 2;
            }
            if (a.g.launch.request != GUI_LREQ_NONE) {
                launcher_request(&a);
                followup = 2;
            }
        }
    }

    /* remember the map and the form (never the password) */
    form_to_settings(&a);
    crypto_wipe_mem(a.pw_pending, sizeof a.pw_pending);
    a.set.have_view = 1;
    a.set.lat = a.g.v.lat0;
    a.set.lon = a.g.v.lon0;
    a.set.range_nm = a.g.want_range > 0.0 ? a.g.want_range : gm_view_range_nm(&a.g.v);
    if (a.have_dir && !a.keep_file && gset_save(&a.set, a.dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a.dir);
out:
    if (a.g.s != NULL)
        disconnect(&a, "closed");
    gui_free(&a.g);
    gb_close(b);
    log_set_sink(NULL, NULL);
    gm_free(a.m);
    crypto_wipe_mem(a.dev, sizeof a.dev);
    update_finish(&a);
    return rc;
early: /* --launch: no window */
    log_set_sink(NULL, NULL);
    gm_free(a.m);
    crypto_wipe_mem(a.dev, sizeof a.dev);
    return rc;
}
