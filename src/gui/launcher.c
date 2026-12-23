/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher (app.h): the saved networks and their accounts, the map
 * windows and vPilot it starts on them, the client's updates and its
 * adapters.
 *
 * A map window is a process of its own (mapwin.c): this binary with --map
 * and the network's settings on its command line, the password on its
 * standard input. The launcher follows each one through its status file and
 * sends it commands through its command file (mapstat.h). When a map
 * reports a login with a typed password, the launcher keeps that password
 * in the key store if the network says so. The settings file is the
 * launcher's, except the lines maps write (device registrations and the
 * view): before each save it takes those from the file as it is on disk.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "core/json.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "gui/adapters.h"
#include "gui/app.h"
#include "gui/backend.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/settings.h"
#include "gui/ui.h"
#include "gui/updater.h"

#define FRAME_S (1.0 / 60.0)
#define POLL_S 1.0        /* maps, vPilot and adapters: looked at this often */
#define MAP_START_S 15.0  /* how long a new map window may take to write its first status */
#ifdef _WIN32
#define DIR_SEP "\\"
#else
#define DIR_SEP "/"
#endif
#define VP_STATE "vpilot" /* the vPilot adapter's state, in the client's directory */
#define VP_STALE_S 4.0    /* it writes its status every second while it runs */
#define VP_START_S 30.0   /* how long vPilot may take to start before it counts as not running */

typedef struct {
    const gopts *o;
    gui_lwin g;
    gb *b;
    gset set;
    int keep_file;      /* the settings file did not load: never write over it */
    uint8_t dev[64];
    int have_dev;
    gupd *upd;          /* NULL: no updates (not a release build, or turned off) */
    unsigned upd_seen;  /* the updater's serial last shown */
    char upd_hide[64];  /* a release whose banner the user put away */
    int relaunch;       /* start the new build once this one has closed */
    unsigned prog_seen; /* the updates page: the updater's serial last shown */
    double prog_next;   /* ... and when to look at the installed adapters again */
    double poll_next;   /* maps and vPilot */
    double vp_started;  /* when vPilot was started (gb_time), 0 never */
    /* map windows */
    double map_started[GSET_NETS]; /* when one was started for network i (gb_time), 0 never */
    int map_seen[GSET_NETS];       /* GMS_* last read */
    plat_proc *child[GSET_NETS];   /* started here: reaped when they end */
    /* a password typed for a login, to keep in the key store once that login works */
    char pw_pending[128];
    int pw_net;     /* ... for this network, -1 none */
    int pw_map;     /* ... used by its map window (else by vPilot) */
} launcher;

static void sink(void *ud, log_level lvl, const char *line)
{
    launcher *a = ud;
    (void)lvl;
    (void)app_log_line(a->o->quiet, line);
}

/* ---- settings ---------------------------------------------------------------------------- */

static void save_settings(launcher *a)
{
    static gset disk; /* large: not on the stack */
    if (!a->o->have_dir || a->keep_file)
        return;
    /* the maps' lines as they are on disk */
    gset_defaults(&disk);
    if (gset_load(&disk, a->o->dir) == 0) {
        memcpy(a->set.dev, disk.dev, sizeof a->set.dev);
        a->set.ndev = disk.ndev;
        a->set.have_view = disk.have_view;
        a->set.lat = disk.lat;
        a->set.lon = disk.lon;
        a->set.range_nm = disk.range_nm;
    }
    if (gset_save(&a->set, a->o->dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a->o->dir);
}

/* The device registrations the maps wrote, without saving. */
static void reload_devices(launcher *a)
{
    static gset disk;
    if (!a->o->have_dir)
        return;
    gset_defaults(&disk);
    if (gset_load(&disk, a->o->dir) == 0) {
        memcpy(a->set.dev, disk.dev, sizeof a->set.dev);
        a->set.ndev = disk.ndev;
    }
}

/* The form into the selected network (a new one if there is none yet and
 * the form has a link). Never the password. */
static void form_to_settings(launcher *a)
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
            app_copy(f->title, sizeof f->title, fresh.title);
        if (gset_net_add(&a->set, &fresh) < 0)
            return;
        a->set.sel = (int)a->set.nnet - 1;
    }
    n = &a->set.net[a->set.sel];
    if (strcmp(n->link, f->link) != 0 && n->saved) {
        /* another network: what is in the key store is not for it */
        char acct[80];
        if (gset_secret_account(n, acct) == 0)
            (void)plat_secret_delete(acct);
        n->saved = 0;
    }
    if (f->title[0] == '\0' && f->link[0]) {
        /* untitled: named after its link's host */
        gset_net named;
        gset_net_init(&named, f->link);
        if (strcmp(named.title, "New network") != 0)
            app_copy(f->title, sizeof f->title, named.title);
    }
    if (f->title[0])
        app_copy(n->title, sizeof n->title, f->title);
    app_copy(n->link, sizeof n->link, f->link);
    n->cid = slice_to_u64(slice_cstr(f->cid), 10, &cid) == 0 && cid <= 0x7FFFFFFFu ? (uint32_t)cid : 0;
    app_copy(n->label, sizeof n->label, f->label);
    app_copy(n->real_name, sizeof n->real_name, f->name);
    n->p2p = f->p2p;
    app_copy(n->p2p_group, sizeof n->p2p_group, f->group);
    n->remember = f->remember;
    gset_net_select(&a->set, a->set.sel);
}

/* The selected network into the form. */
static void net_to_form(launcher *a)
{
    gui_form *f = &a->g.form;
    gm_str s;
    crypto_wipe_mem(f->password, sizeof f->password);
    a->g.form_error[0] = '\0';
    if (a->set.sel < 0) {
        memset(f, 0, sizeof *f);
        f->p2p = V2_P2P_OFF;
        f->remember = 1;
        return;
    }
    {
        const gset_net *n = &a->set.net[a->set.sel];
        app_copy(f->title, sizeof f->title, n->title);
        app_copy(f->link, sizeof f->link, n->link);
        gm_str_init(&s, f->cid, sizeof f->cid);
        if (n->cid)
            gm_str_u64(&s, n->cid);
        app_copy(f->label, sizeof f->label, n->label);
        app_copy(f->name, sizeof f->name, n->real_name);
        f->p2p = n->p2p;
        app_copy(f->group, sizeof f->group, n->p2p_group);
        f->remember = n->remember;
    }
}

static int net_account(const launcher *a, int i, char out[80])
{
    if (i < 0 || (size_t)i >= a->set.nnet)
        return -1;
    return gset_secret_account(&a->set.net[i], out);
}

/* The password for a login on the selected network: the one typed, else
 * the one in the key store. "" when there is neither (a device key may do). */
static void login_password(launcher *a, char *out, size_t cap)
{
    gui_form *f = &a->g.form;
    char acct[80];
    out[0] = '\0';
    if (f->password[0]) {
        app_copy(out, cap, f->password);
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

/* Keep or drop network i's password as its settings say, once a login with
 * it worked (typed is that password, or "" to keep what is there). */
static void remember_password(launcher *a, int i, const char *typed)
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
    if (typed[0] == '\0' || plat_secret_store() == NULL || plat_secret_store()[0] == '\0')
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

/* A login with the pending password worked: keep (or drop) it. */
static void login_worked(launcher *a)
{
    if (a->pw_net < 0)
        return;
    remember_password(a, a->pw_net, a->pw_pending);
    crypto_wipe_mem(a->pw_pending, sizeof a->pw_pending);
    a->pw_net = -1;
}

static void login_failed(launcher *a)
{
    crypto_wipe_mem(a->pw_pending, sizeof a->pw_pending);
    a->pw_net = -1;
}

static void device_ready(launcher *a)
{
    gui_form *f = &a->g.form;
    char net[65];
    uint64_t cid = 0;
    f->device_ready = a->have_dev && gset_network_of(f->link, net) == 0 &&
                      slice_to_u64(slice_cstr(f->cid), 10, &cid) == 0 && cid <= 0xFFFFFFFFu &&
                      gset_device_registered(&a->set, net, (uint32_t)cid);
}

/* The form is complete enough to start something: 0, or -1 with why. */
static int form_check(launcher *a, uint64_t *cid, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char net[65];
    if (gset_network_of(f->link, net) != 0) {
        app_copy(why, cap, "A join link looks like openfsd://host:port#key.");
        return -1;
    }
    if (slice_to_u64(slice_cstr(f->cid), 10, cid) != 0 || *cid == 0 || *cid > 0x7FFFFFFFu) {
        app_copy(why, cap, "Your CID is a number.");
        return -1;
    }
    if (f->p2p == V2_P2P_GROUP && f->group[0] == '\0') {
        app_copy(why, cap, "Peer to peer in a group needs a group code.");
        return -1;
    }
    return 0;
}

/* ---- map windows ------------------------------------------------------------------------- */

static int map_file(const launcher *a, int i, const char *suffix, char *out, size_t cap)
{
    char net[65];
    if (!a->o->have_dir || i < 0 || (size_t)i >= a->set.nnet || a->set.net[i].cid == 0 ||
        gset_network_of(a->set.net[i].link, net) != 0)
        return -1;
    return gms_path(a->o->dir, net, a->set.net[i].cid, suffix, out, cap);
}

/* Network i's map window as its status file says: GMS_*, GMS_NONE when
 * there is none (or it stopped writing). */
static int map_read(const launcher *a, int i, gms_status *st)
{
    char path[1100], text[GMS_MAX];
    double age = 0.0;
    FILE *f;
    size_t n;
    memset(st, 0, sizeof *st);
    if (map_file(a, i, ".json", path, sizeof path) != 0 || plat_age_s(path, &age) != 0 || age > GMS_STALE_S)
        return GMS_NONE;
    f = plat_fopen(path, "rb");
    if (f == NULL)
        return GMS_NONE;
    n = fread(text, 1, sizeof text, f);
    fclose(f);
    if (n == 0 || n >= sizeof text || gms_parse(st, text, n) != 0 || st->state == GMS_CLOSED)
        return GMS_NONE;
    return st->state;
}

static int map_command(launcher *a, int i, int cmd)
{
    char path[1100];
    const char *z = gms_cmd_name(cmd);
    if (map_file(a, i, ".cmd", path, sizeof path) != 0)
        return -1;
    return keys_private_write(path, z, strlen(z));
}

/* Start a map window on the selected network. */
static int open_map(launcher *a, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char self[1100], cidz[16], pw[130];
    const char *argv[32];
    size_t k = 0, n;
    uint64_t cid = 0;
    gm_str s;
    int i;
    plat_proc *p;
    if (form_check(a, &cid, why, cap) != 0)
        return -1;
    gw_upper(f->label);
    if (f->label[0] == '\0') {
        app_copy(why, cap, "Choose a callsign for the map, such as OBS1.");
        return -1;
    }
    if (plat_self_path(self, sizeof self) != 0) {
        app_copy(why, cap, "Cannot find this program to start the map.");
        return -1;
    }
    form_to_settings(a);
    save_settings(a);
    i = a->set.sel;
    if (i >= 0 && a->map_seen[i] == GMS_FAILED)
        (void)map_command(a, i, GMS_CMD_CLOSE); /* its window gave up: this one takes its place */
    gm_str_init(&s, cidz, sizeof cidz);
    gm_str_u64(&s, cid);
    argv[k++] = self;
    argv[k++] = "--map";
    argv[k++] = "--quiet";
    if (a->o->have_dir) {
        argv[k++] = "--config";
        argv[k++] = a->o->dir;
    }
    argv[k++] = "--link";
    argv[k++] = f->link;
    argv[k++] = "--cid";
    argv[k++] = cidz;
    argv[k++] = "--label";
    argv[k++] = f->label;
    if (f->name[0]) {
        argv[k++] = "--name";
        argv[k++] = f->name;
    }
    if (f->title[0]) {
        argv[k++] = "--title";
        argv[k++] = f->title;
    }
    argv[k++] = "--p2p";
    argv[k++] = gset_p2p_name(f->p2p);
    if (f->p2p == V2_P2P_GROUP) {
        argv[k++] = "--group";
        argv[k++] = f->group;
    }
    if (a->o->scale > 0.0) {
        static char sc[16];
        gm_str t;
        gm_str_init(&t, sc, sizeof sc);
        gm_str_fixed(&t, a->o->scale, 2);
        argv[k++] = "--scale";
        argv[k++] = sc;
    }
    argv[k++] = "--password-stdin";
    argv[k] = NULL;
    login_password(a, pw, sizeof pw - 1u);
    app_copy(a->pw_pending, sizeof a->pw_pending, f->password);
    a->pw_net = f->password[0] ? i : -1;
    a->pw_map = 1;
    crypto_wipe_mem(f->password, sizeof f->password);
    n = strlen(pw);
    pw[n] = '\n';
    p = plat_spawn_input(argv, pw, n + 1u);
    crypto_wipe_mem(pw, sizeof pw);
    if (p == NULL) {
        login_failed(a);
        app_copy(why, cap, "Cannot start the map window.");
        return -1;
    }
    if (i >= 0 && i < (int)GSET_NETS) {
        if (a->child[i] != NULL)
            plat_release(a->child[i]);
        a->child[i] = p;
        a->map_started[i] = gb_time();
        a->map_seen[i] = GMS_NONE;
    } else {
        plat_release(p);
    }
    log_msg(LOG_INFO, "client: opened a map on %s as %s", f->title[0] ? f->title : f->link, f->label);
    return 0;
}

/* Every map window's state into the list, the selected one's in words, and
 * what a login said about the password waiting for it. */
static void map_poll(launcher *a, double now)
{
    gui_launcher *l = &a->g.launch;
    size_t i;
    int changed = 0;
    for (i = 0; i < a->set.nnet && i < GUI_NETS; i++) {
        gms_status st;
        int state = map_read(a, (int)i, &st), shown;
        int code;
        if (a->child[i] != NULL && plat_poll(a->child[i], &code))
            a->child[i] = NULL; /* it ended (and plat_poll freed it) */
        if (state != GMS_NONE)
            a->map_started[i] = 0.0;
        shown = state == GMS_ONLINE         ? GUI_MAP_ONLINE
                : state == GMS_CONNECTING   ? GUI_MAP_CONNECTING
                : state == GMS_RECONNECTING ? GUI_MAP_RECONNECTING
                : state == GMS_FAILED       ? GUI_MAP_FAILED
                : a->map_started[i] > 0.0 && now - a->map_started[i] < MAP_START_S && a->child[i] != NULL
                    ? GUI_MAP_STARTING
                    : GUI_MAP_NONE;
        if (state != a->map_seen[i])
            changed = 1;
        a->map_seen[i] = state;
        l->map[i] = shown;
        if (a->pw_net == (int)i && a->pw_map) {
            if (state == GMS_ONLINE)
                login_worked(a);
            else if (state == GMS_FAILED || (shown == GUI_MAP_NONE && a->map_started[i] == 0.0))
                login_failed(a);
        }
        if ((int)i == a->set.sel) {
            gm_str s;
            gm_str_init(&s, l->map_text, sizeof l->map_text);
            switch (shown) {
            case GUI_MAP_STARTING:
                gm_str_puts(&s, "Opening the map\xe2\x80\xa6");
                break;
            case GUI_MAP_CONNECTING:
                gm_str_puts(&s, "Connecting\xe2\x80\xa6");
                break;
            case GUI_MAP_ONLINE:
                gm_str_puts(&s, "Online as ");
                gm_str_puts(&s, st.label);
                gm_str_puts(&s, st.auth == V2_AUTH_DEVICE ? ", signed in with this computer's key" : "");
                gm_str_puts(&s, "  \xc2\xb7  ");
                gm_str_u64(&s, st.traffic);
                gm_str_puts(&s, " in view");
                break;
            case GUI_MAP_RECONNECTING:
                gm_str_puts(&s, "Reconnecting");
                if (st.reason[0]) {
                    gm_str_puts(&s, ": ");
                    gm_str_puts(&s, st.reason);
                }
                break;
            case GUI_MAP_FAILED:
                gm_str_puts(&s, "Couldn't connect");
                if (st.reason[0]) {
                    gm_str_puts(&s, ": ");
                    gm_str_puts(&s, st.reason);
                }
                break;
            default:
                break;
            }
        }
    }
    for (; i < GUI_NETS; i++)
        l->map[i] = GUI_MAP_NONE;
    if (changed)
        reload_devices(a); /* a login may have registered the device key */
}

/* ---- vPilot ------------------------------------------------------------------------------ */

static int vp_path(const launcher *a, const char *leaf, char *out, size_t cap)
{
    gm_str s;
    if (!a->o->have_dir)
        return -1;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a->o->dir);
    gm_str_puts(&s, DIR_SEP VP_STATE);
    if (leaf != NULL) {
        gm_str_puts(&s, DIR_SEP);
        gm_str_puts(&s, leaf);
    }
    return s.n + 1u < cap ? 0 : -1;
}

/* Start vPilot with the adapter on the selected network, logged in with
 * its account: no window of the adapter's own, the password on stdin. */
static int launch_vpilot(launcher *a, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char prog[1024], state[1100], cidz[16], pw[130];
    const char *argv[24];
    size_t k = 0;
    uint64_t cid = 0;
    gm_str s;
    int r;
    if (gupd_adapter_program("vpilot", prog, sizeof prog, why, cap) != 0)
        return -1;
    if (form_check(a, &cid, why, cap) != 0)
        return -1;
    if (vp_path(a, NULL, state, sizeof state) != 0) {
        app_copy(why, cap, "There is no settings directory for vPilot's state.");
        return -1;
    }
    form_to_settings(a);
    save_settings(a);
    (void)plat_mkdir(a->o->dir);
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
    app_copy(a->pw_pending, sizeof a->pw_pending, f->password);
    a->pw_net = f->password[0] ? a->set.sel : -1;
    a->pw_map = 0;
    crypto_wipe_mem(f->password, sizeof f->password);
    {
        size_t n = strlen(pw);
        pw[n] = '\n';
        r = plat_detach_input(argv, pw, n + 1u);
    }
    crypto_wipe_mem(pw, sizeof pw);
    if (r != 0) {
        login_failed(a);
        app_copy(why, cap, "Cannot start the vPilot adapter.");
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
static void vp_status(launcher *a, double now)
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
        app_copy(l->vp_text, sizeof l->vp_text, "Installing the vPilot adapter\xe2\x80\xa6");
        return;
    }
    if (!vp->installed[0]) {
        l->vp = GUI_VP_MISSING;
        app_copy(l->vp_text, sizeof l->vp_text,
                 vp->state == GUPD_AD_FAILED ? vp->why
                 : a->upd != NULL           ? "Install the adapter once to fly vPilot here."
                                            : "Only a released client installs it.");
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
        app_copy(l->vp_text, sizeof l->vp_text, err[0] ? err : "vPilot closed.");
        if (a->pw_net >= 0 && !a->pw_map)
            login_failed(a);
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
            if (a->pw_net >= 0 && !a->pw_map)
                login_worked(a);
        } else {
            l->vp = GUI_VP_RUNNING;
            gm_str_puts(&s, reconnecting ? "vPilot is reconnecting\xe2\x80\xa6"
                            : client     ? "vPilot is signing in\xe2\x80\xa6"
                                         : "vPilot is open: press Connect in vPilot");
        }
    } else if (a->vp_started > 0.0 && now - a->vp_started < VP_START_S) {
        l->vp = GUI_VP_STARTING;
        app_copy(l->vp_text, sizeof l->vp_text, "Starting vPilot\xe2\x80\xa6");
    } else {
        gm_str s;
        l->vp = GUI_VP_READY;
        gm_str_init(&s, l->vp_text, sizeof l->vp_text);
        gm_str_puts(&s, "Adapter ");
        gm_str_puts(&s, vp->installed);
        gm_str_puts(&s, " installed");
    }
}

/* The left bar's list, the maps and vPilot: every second. */
static int poll(launcher *a, double now)
{
    gui_launcher *l = &a->g.launch;
    size_t i;
    if (now < a->poll_next)
        return 0;
    a->poll_next = now + POLL_S;
    l->nnet = (int)a->set.nnet;
    l->sel = a->set.sel;
    for (i = 0; i < a->set.nnet && i < GUI_NETS; i++)
        app_copy(l->title[i], sizeof l->title[i], a->set.net[i].title);
    app_copy(l->store, sizeof l->store, plat_secret_store() != NULL ? plat_secret_store() : "");
    l->saved = a->set.sel >= 0 && a->set.net[a->set.sel].saved;
    map_poll(a, now);
    vp_status(a, now);
    device_ready(a);
    return 1;
}

/* A button on the launcher. */
static void launcher_request(launcher *a)
{
    gui_launcher *l = &a->g.launch;
    gui_lwin *g = &a->g;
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
        n.title[0] = '\0'; /* named after its link once it has one */
        n.remember = 1;
        if (gset_net_add(&a->set, &n) >= 0)
            gset_net_select(&a->set, (int)a->set.nnet - 1);
        net_to_form(a);
        save_settings(a);
        break;
    }
    case GUI_LREQ_REMOVE:
        if (a->set.sel >= 0) {
            int i = a->set.sel;
            if (a->map_seen[i] != GMS_NONE)
                (void)map_command(a, i, GMS_CMD_CLOSE);
            if (a->set.net[i].saved && net_account(a, i, acct) == 0)
                (void)plat_secret_delete(acct);
            gset_net_remove(&a->set, (size_t)i);
            /* the per-network slots follow the list */
            if (a->child[i] != NULL)
                plat_release(a->child[i]);
            memmove(&a->child[i], &a->child[i + 1], (GSET_NETS - (size_t)i - 1u) * sizeof a->child[0]);
            memmove(&a->map_started[i], &a->map_started[i + 1], (GSET_NETS - (size_t)i - 1u) * sizeof a->map_started[0]);
            memmove(&a->map_seen[i], &a->map_seen[i + 1], (GSET_NETS - (size_t)i - 1u) * sizeof a->map_seen[0]);
            a->child[GSET_NETS - 1u] = NULL;
            a->map_started[GSET_NETS - 1u] = 0.0;
            a->map_seen[GSET_NETS - 1u] = GMS_NONE;
            if (a->pw_net == i)
                login_failed(a);
            else if (a->pw_net > i)
                a->pw_net--;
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
    case GUI_LREQ_MAP:
        g->form_error[0] = '\0';
        if (open_map(a, why, sizeof why) != 0)
            app_copy(g->form_error, sizeof g->form_error, why);
        break;
    case GUI_LREQ_MAP_SHOW:
    case GUI_LREQ_MAP_CLOSE:
        if (map_command(a, a->set.sel, req == GUI_LREQ_MAP_SHOW ? GMS_CMD_SHOW : GMS_CMD_CLOSE) != 0)
            app_copy(g->form_error, sizeof g->form_error, "Cannot reach the map window.");
        break;
    case GUI_LREQ_VPILOT:
        g->form_error[0] = '\0';
        if (launch_vpilot(a, why, sizeof why) != 0)
            app_copy(g->form_error, sizeof g->form_error, why);
        else
            a->vp_started = gb_time();
        break;
    case GUI_LREQ_INSTALL:
        if (a->upd == NULL || gupd_adapter_install(a->upd, "vpilot", why, sizeof why) != 0)
            app_copy(g->form_error, sizeof g->form_error,
                     why[0] ? why : "Only a released client installs adapters (see Updates and adapters).");
        break;
    default:
        break;
    }
    a->poll_next = 0.0;
    device_ready(a);
}

/* ---- updates (updater.h) ----------------------------------------------------------------- */

/* Step the updater and copy what it says into the banner. 1 if that changed. */
static int update_poll(launcher *a, double now)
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
    app_copy(u->version, sizeof u->version, v.version);
    app_copy(u->why, sizeof u->why, v.why);
    u->percent = v.percent;
    return 1;
}

/* The updates page: refresh it from the updater when that changed, and
 * every second while it shows (installed versions are files). 1 if
 * anything was copied. */
static int programs_poll(launcher *a, double now)
{
    gui_programs *p = &a->g.prog;
    gupd_adapter_view v[GUI_ADAPTERS];
    size_t n, i;
    unsigned serial = 0;
    if (a->upd != NULL) {
        gupd_view uv;
        gupd_view_get(a->upd, &uv);
        serial = uv.serial;
        app_copy(p->note, sizeof p->note, uv.note);
    }
    if (serial == a->prog_seen && now < a->prog_next)
        return 0;
    a->prog_seen = serial;
    a->prog_next = now + 1.0;
    app_copy(p->version, sizeof p->version, OPENFSD_VERSION);
    p->release = a->upd != NULL;
    n = gupd_adapter_views(a->upd, v, GUI_ADAPTERS);
    p->nad = (int)n;
    for (i = 0; i < n; i++) {
        gui_adapter *d = &p->ad[i];
        app_copy(d->id, sizeof d->id, v[i].id);
        app_copy(d->title, sizeof d->title, v[i].title);
        app_copy(d->about, sizeof d->about, v[i].about);
        app_copy(d->installed, sizeof d->installed, v[i].installed);
        app_copy(d->why, sizeof d->why, v[i].why);
        d->percent = v[i].percent;
        d->state = v[i].state == GUPD_AD_INSTALLED ? GUI_AD_INSTALLED
                 : v[i].state == GUPD_AD_WORKING   ? GUI_AD_WORKING
                 : v[i].state == GUPD_AD_FAILED    ? GUI_AD_FAILED
                                                   : GUI_AD_NONE;
    }
    return 1;
}

/* A button on the updates page. */
static void programs_request(launcher *a)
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
    if (r != 0 && why[0]) {
        log_msg(LOG_WARN, "client: %s", why);
        app_copy(p->note, sizeof p->note, why);
    }
    a->prog_next = 0.0; /* show the outcome now */
    a->prog_seen = ~0u;
    a->poll_next = 0.0;
}

/* What the user chose on the banner. 1: close now and start the new build. */
static int update_request(launcher *a)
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
        app_copy(a->set.update_skip, sizeof a->set.update_skip, u->version);
        gupd_skip(a->upd);
        save_settings(a);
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
        app_copy(a->upd_hide, sizeof a->upd_hide, u->version);
        break;
    default:
        break;
    }
    a->upd_seen = ~0u; /* show the new state */
    return 0;
}

/* The launcher is closing: put a downloaded release in place (it starts
 * next time), or start it now when the user asked for a restart. */
static void update_finish(launcher *a)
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

/* ---- the window -------------------------------------------------------------------------- */

static void fonts(launcher *a)
{
    a->g.f.ui = gb_font(a->b, GB_FONT_UI);
    a->g.f.bold = gb_font(a->b, GB_FONT_BOLD);
    a->g.f.title = gb_font(a->b, GB_FONT_TITLE);
    a->g.f.small = gb_font(a->b, GB_FONT_SMALL);
    a->g.f.mono = gb_font(a->b, GB_FONT_MONO);
}

int launcher_run(const gopts *o)
{
    static launcher a;
    struct nk_context *ctx;
    char err[160], launch_why[200];
    double last_draw = -1.0;
    int followup = 2, rc = 0;

    a.o = o;
    a.pw_net = -1;
    log_set_sink(sink, &a);
    gui_launcher_init(&a.g);

    /* settings and the device key */
    gset_defaults(&a.set);
    if (o->have_dir) {
        if (gset_load(&a.set, o->dir) != 0) {
            /* its saved networks would be lost: leave it as it is */
            a.keep_file = 1;
            log_msg(LOG_WARN, "client: cannot read the settings in %s (they stay as they are, and nothing is "
                              "saved until that file can be read)", o->dir);
        }
        a.have_dev = gset_device_key(o->dir, a.dev) == 0;
        if (!a.have_dev)
            log_msg(LOG_WARN, "client: no device key in %s: every login needs the password", o->dir);
    }
    gset_migrate(&a.set);
    launch_why[0] = '\0';
    if (o->link != NULL) {
        /* a link on the command line: its saved network, or a new one */
        size_t k;
        a.set.sel = -1;
        for (k = 0; k < a.set.nnet; k++)
            if (strcmp(a.set.net[k].link, o->link) == 0)
                gset_net_select(&a.set, (int)k);
    }
    net_to_form(&a);
    if (o->launch != NULL) {
        /* vPilot on the network the launcher shows, logged in with its account; anything
           else as it comes. Nothing saved yet: open the launcher to set one up. */
        if (strcmp(o->launch, "vpilot") == 0 && a.set.sel >= 0 && a.set.net[a.set.sel].cid != 0) {
            if (launch_vpilot(&a, launch_why, sizeof launch_why) == 0)
                goto early;
        } else if (strcmp(o->launch, "vpilot") != 0) {
            rc = gupd_adapter_launch(o->launch, launch_why, sizeof launch_why) == 0 ? 0 : 1;
            if (rc != 0)
                fprintf(stderr, "openfsd-client: %s\n", launch_why);
            goto early;
        } else {
            app_copy(launch_why, sizeof launch_why, "Set up a network to fly vPilot on: its join link and your CID.");
        }
    }

    /* not in scripted runs (screenshots), unless a test points it at its own release server */
    if (o->have_dir && a.set.updates &&
        ((o->shot == NULL && o->exit_after <= 0.0) || getenv("OPENFSD_CLIENT_UPDATE_URL") != NULL)) {
        gupd_config uc;
        memset(&uc, 0, sizeof uc);
        uc.version = OPENFSD_VERSION;
        uc.channel = a.set.update_channel;
        uc.skip = a.set.update_skip;
        uc.work_dir = o->dir;
        a.upd = gupd_new(&uc);
    }

    a.b = gb_open("openfsd", o->win_w > 0 ? o->win_w : 920, o->win_h > 0 ? o->win_h : 680, 760, 520,
                  (float)o->scale, err, sizeof err);
    if (a.b == NULL) {
        fprintf(stderr, "openfsd-client: %s\n", err);
        rc = 1;
        goto early;
    }
    ctx = gb_nk(a.b);
    gw_style(ctx);
    a.g.launch.page = o->programs ? 1 : 0;
    app_copy(a.g.form_error, sizeof a.g.form_error, launch_why);
    {
        gui_form *f = &a.g.form;
        gm_str s;
        if (o->link != NULL)
            app_copy(f->link, sizeof f->link, o->link);
        if (o->cid) {
            gm_str_init(&s, f->cid, sizeof f->cid);
            gm_str_u64(&s, o->cid);
        }
        if (o->label != NULL)
            app_copy(f->label, sizeof f->label, o->label);
        if (o->name != NULL)
            app_copy(f->name, sizeof f->name, o->name);
        if (o->group != NULL)
            app_copy(f->group, sizeof f->group, o->group);
        if (o->p2p >= 0)
            f->p2p = o->p2p;
        if (o->pw_env != NULL) {
            const char *pw = getenv(o->pw_env);
            if (pw != NULL)
                app_copy(f->password, sizeof f->password, pw);
        }
    }
    (void)programs_poll(&a, 0.0);

    for (;;) {
        double now = gb_time(), until;
        int wait_ms, shoot;
        unsigned ev;
        until = followup > 0 ? last_draw + FRAME_S : a.poll_next;
        if (o->exit_after > 0.0 && until > o->exit_after)
            until = o->exit_after;
        wait_ms = (int)((until - now) * 1000.0);
        if (wait_ms < 0)
            wait_ms = 0;
        if (a.upd != NULL && wait_ms > 250)
            wait_ms = 250; /* the updater's downloads run on its steps */
        ev = gb_wait(a.b, wait_ms);
        now = gb_time();
        if (a.upd != NULL && update_poll(&a, now))
            followup = 2;
        if (a.g.launch.page == 1 && programs_poll(&a, now))
            followup = 2;
        if (gb_should_close(a.b))
            break;
        if (poll(&a, now))
            followup = followup > 1 ? followup : 1;
        shoot = o->exit_after > 0.0 && now >= o->exit_after;
        if (shoot || ((ev > 0 || followup > 0) && now - last_draw >= FRAME_S)) {
            float w, h;
            buf shot;
            gb_input_end(a.b);
            fonts(&a);
            gb_size(a.b, &w, &h, NULL);
            gui_launcher_draw(&a.g, ctx, w, h);
            buf_init(&shot, 256u * 1024u * 1024u);
            if (gb_render(a.b, shoot && o->shot ? &shot : NULL) != 0 && shoot && o->shot)
                rc = 1;
            if (shoot && o->shot) {
                if (rc == 0 && !shot.err && app_write_file(o->shot, &shot) == 0) {
                    log_msg(LOG_INFO, "client: wrote %s", o->shot);
                } else {
                    log_msg(LOG_ERROR, "client: cannot write %s", o->shot);
                    rc = 1;
                }
            }
            buf_free(&shot);
            last_draw = now;
            followup = ev > 0 ? 2 : followup > 0 ? followup - 1 : 0;
            if (shoot)
                break;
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
                (void)poll(&a, gb_time());
                followup = 2;
            }
        }
    }

    /* remember the form (never the password); map windows go on running */
    form_to_settings(&a);
    save_settings(&a);
    {
        size_t k;
        for (k = 0; k < GSET_NETS; k++)
            plat_release(a.child[k]);
    }
    gui_launcher_free(&a.g);
    gb_close(a.b);
    log_set_sink(NULL, NULL);
    crypto_wipe_mem(a.pw_pending, sizeof a.pw_pending);
    crypto_wipe_mem(a.dev, sizeof a.dev);
    update_finish(&a);
    return rc;
early: /* --launch, or no window */
    log_set_sink(NULL, NULL);
    crypto_wipe_mem(a.dev, sizeof a.dev);
    if (a.upd != NULL)
        gupd_free(a.upd);
    return rc;
}
