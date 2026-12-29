/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher (app.h): the saved networks and their accounts, what it
 * starts on them (the user's pilot and controller clients, map windows),
 * joining a network from a clicked link, the settings for voice, the
 * client's updates and its adapters.
 *
 * A map window is a process of its own (mapwin.c): this binary with --map
 * and the network's settings on its command line, the password on its
 * standard input. The launcher follows each one through its status file and
 * sends it commands through its command file (mapstat.h). Clients are
 * clients.h's. Whether an account works is asked by another short process
 * of this binary (signin.c); the launcher keeps a typed password in the key
 * store only once that said yes, if the network says so. The settings file
 * is the launcher's, except the lines maps write (device registrations and
 * the view): before each save it takes those from the file as it is on disk.
 *
 * One launcher runs per settings directory; another start leaves its
 * request for it (request.h) and ends.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "gui/adapters.h"
#include "gui/adchan.h"
#include "gui/app.h"
#include "gui/backend.h"
#include "gui/clients.h"
#include "gui/lang.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/request.h"
#include "gui/settings.h"
#include "gui/ui.h"
#include "gui/updater.h"
#include "gui/voiceset.h"
#include "net/loop.h"
#include "text/gui.h"

#define FRAME_S (1.0 / 60.0)
#define POLL_S 1.0        /* maps, clients and adapters: looked at this often */
#define POLL_START_S 0.25 /* and while the window of a client is awaited */
#define CMD_S 0.25        /* requests from other starts: this often */
#define VOICE_MS 15       /* a sound test runs, or keys are watched: look this often */
#define MAP_START_S 15.0  /* how long a new map window may take to write its first status */

#define WANT_WINDOW ((int)GAD_COUNT) /* launcher.want: this and GUI_WIN_*, a window of our own */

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
    gadc *ad;           /* the adapters; NULL without a settings directory */
    gcl *cl;            /* the clients; NULL without a settings directory */
    gvo *vo;            /* the settings for voice; NULL: out of memory */
    double prog_next;   /* the updates page: when to look at the installed adapters again */
    double poll_next;   /* maps and clients */
    double cmd_next;
    int locked;         /* this is the running launcher: it takes requests */
    char url[JOINLINK_MAX + 1]; /* macOS: a clicked link, for the main loop */
    int url_come;
    /* the map and sweatbox windows of each network */
    struct {
        double started; /* when it was started (gb_time), 0 never */
        int seen;       /* GMS_* last read */
        plat_proc *p;   /* started here: reaped when it ends */
        int language_said; /* what its server said last of the account's language */
        char language[V2_LANGUAGE_MAX + 1u];
    } win[GUI_WINS][GSET_NETS];
    /* the sign-in check */
    plat_proc *sign;
    int sign_net;       /* the network it is for, -1 none */
    char sign_pw[128];  /* the password it was given */
    int sign_state;     /* GUI_SIGN_* of the selected network's last check */
    /* what a server calls itself, asked without a login (--look) */
    plat_proc *look;
    char look_key[65];  /* the network asked */
    /* the password in use where the key store does not keep it: until the launcher closes */
    char pw[128];
    char pw_acct[80];   /* the account it is for (gset_secret_account) */
    int want;           /* a client to start once signed in and its adapter is here, WANT_WINDOW + .., -1 none */
} launcher;

static void sink(void *ud, log_level lvl, const char *line)
{
    launcher *a = ud;
    (void)lvl;
    (void)app_log_line(a->o->quiet, line);
}

/* The key store: PLAT_STORE_*. Tests turn it off (OPENFSD_CLIENT_KEYSTORE=off):
 * it is the user's own, whatever the settings directory. */
static int secret_store(void)
{
    const char *t = getenv("OPENFSD_CLIENT_KEYSTORE");
    return t != NULL && strcmp(t, "off") == 0 ? PLAT_STORE_NONE : plat_secret_store();
}

/* Its name in the log. */
static const char *store_name(void)
{
    switch (plat_secret_store()) {
    case PLAT_STORE_KEYCHAIN: return TE(gui_log_store_keychain);
    case PLAT_STORE_WINDOWS: return TE(gui_log_store_windows);
    default: return TE(gui_log_store_keyring);
    }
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
        log_msg(LOG_WARN, TE(gui_log_cannot_save_settings), a->o->dir);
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

static int net_account(const launcher *a, int i, char out[80])
{
    if (i < 0 || (size_t)i >= a->set.nnet)
        return -1;
    return gset_secret_account(&a->set.net[i], out);
}

/* The form into the selected network (a new one if there is none yet and
 * the form has a link). Never the password. */
static void form_to_settings(launcher *a)
{
    gui_form *f = &a->g.form;
    gset_net *n;
    uint64_t cid = 0;
    char was[GSET_TITLE_MAX + 1];
    if (a->set.sel < 0) {
        gset_net fresh;
        if (f->link[0] == '\0')
            return;
        gset_net_init(&fresh, f->link);
        if (gset_net_add(&a->set, &fresh) < 0)
            return;
        a->set.sel = (int)a->set.nnet - 1;
    }
    n = &a->set.net[a->set.sel];
    app_copy(was, sizeof was, n->title);
    if (strcmp(n->link, f->link) != 0 && n->saved) {
        /* another network: what is in the key store is not for it */
        char acct[80];
        if (gset_secret_account(n, acct) == 0)
            (void)plat_secret_delete(acct);
        n->saved = 0;
    }
    if (strcmp(n->link, f->link) != 0)
        n->signed_in = n->p2p_there = n->sbx_there = 0;
    gset_net_set_link(n, f->link);
    if (strcmp(f->title, was) != 0) /* the user changed it, or emptied it */
        gset_net_typed(n, f->title);
    app_copy(f->title, sizeof f->title, n->title);
    if (slice_to_u64(slice_cstr(f->cid), 10, &cid) != 0 || cid > 0x7FFFFFFFu)
        cid = 0;
    if (n->cid != (uint32_t)cid && n->saved) {
        /* another account: the old one's password is of no more use */
        char acct[80];
        if (net_account(a, a->set.sel, acct) == 0)
            (void)plat_secret_delete(acct);
        n->saved = 0;
    }
    if (n->cid != (uint32_t)cid)
        n->signed_in = 0;
    n->cid = (uint32_t)cid;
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
    a->g.form_error[0] = a->g.launch.sign_text[0] = '\0';
    a->sign_state = GUI_SIGN_NONE;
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
        {
            /* there is something to sign in with, and it was not refused last time */
            char net[65], acct[80];
            if (n->cid != 0 && n->signed_in >= 0 && gset_network_of(n->link, net) == 0 &&
                (n->saved || (a->have_dev && gset_device_registered(&a->set, net, n->cid)) ||
                 (a->pw[0] && net_account(a, a->set.sel, acct) == 0 && strcmp(a->pw_acct, acct) == 0)))
                a->sign_state = GUI_SIGN_OK;
        }
    }
}

/* The password for a login on the selected network: the one typed, else
 * the one in use, else the one in the key store. "" when there is none (a
 * device key may do). */
static void login_password(launcher *a, char *out, size_t cap)
{
    gui_form *f = &a->g.form;
    char acct[80];
    out[0] = '\0';
    if (f->password[0]) {
        app_copy(out, cap, f->password);
        return;
    }
    if (net_account(a, a->set.sel, acct) != 0)
        return;
    if (a->pw[0] && strcmp(a->pw_acct, acct) == 0) {
        app_copy(out, cap, a->pw);
        return;
    }
    if (a->set.net[a->set.sel].saved) {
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
    char acct[80], label[300], name[GSET_TITLE_MAX + 1];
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
    if (typed[0] == '\0' || secret_store() == PLAT_STORE_NONE)
        return;
    gset_net_shown(&a->set, (size_t)i, name);
    text_snprintf(label, sizeof label, T(gui_launcher_account_saved_as), name, (unsigned)n->cid);
    if (plat_secret_set(acct, label, typed) == 0) {
        n->saved = 1;
        log_msg(LOG_INFO, TE(gui_log_saved_password), name, store_name());
    } else {
        log_msg(LOG_WARN, TE(gui_log_cannot_save_password), store_name());
    }
    save_settings(a);
}

/* Network i's account works, with this password ("": with the device key):
 * keep it for what is started next, and in the key store if that is wanted. */
static void login_worked(launcher *a, int i, const char *typed)
{
    char acct[80];
    if (i < 0 || (size_t)i >= a->set.nnet)
        return;
    if (typed[0] && net_account(a, i, acct) == 0) {
        app_copy(a->pw, sizeof a->pw, typed);
        app_copy(a->pw_acct, sizeof a->pw_acct, acct);
    }
    remember_password(a, i, typed);
    if (a->set.net[i].signed_in != 1) {
        a->set.net[i].signed_in = 1;
        save_settings(a);
    }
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
        app_copy(why, cap, T(gui_launcher_link_wrong));
        return -1;
    }
    if (slice_to_u64(slice_cstr(f->cid), 10, cid) != 0 || *cid == 0 || *cid > 0x7FFFFFFFu) {
        app_copy(why, cap, T(gui_launcher_cid_not_number));
        return -1;
    }
    if (f->p2p == V2_P2P_GROUP && f->group[0] == '\0') {
        app_copy(why, cap, T(gui_launcher_group_code_missing));
        return -1;
    }
    return 0;
}

/* ---- signing in (signin.c) --------------------------------------------------------------- */

static int run_path(const launcher *a, const char *leaf, char *out, size_t cap)
{
    gm_str s;
    if (!a->o->have_dir)
        return -1;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a->o->dir);
    gm_str_puts(&s, PLAT_SEP "run");
    if (leaf[0]) {
        gm_str_puts(&s, PLAT_SEP);
        gm_str_puts(&s, leaf);
    }
    return s.n + 1u < cap ? 0 : -1;
}

/* Whether there is anything to sign in with on the selected network. */
static int can_sign_in(launcher *a)
{
    char pw[128];
    int r;
    login_password(a, pw, sizeof pw);
    r = pw[0] != '\0' || a->g.form.device_ready;
    crypto_wipe_mem(pw, sizeof pw);
    return r;
}

static void sign_stop(launcher *a)
{
    if (a->sign != NULL)
        plat_kill(a->sign);
    a->sign = NULL;
    a->sign_net = -1;
    crypto_wipe_mem(a->sign_pw, sizeof a->sign_pw);
}

/* Check the selected network's account. 0, or -1 with why. */
static int sign_start(launcher *a, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char self[1100], cidz[16], pw[130], path[1100];
    const char *argv[20];
    size_t k = 0, n;
    uint64_t cid = 0;
    gm_str s;
    if (form_check(a, &cid, why, cap) != 0)
        return -1;
    form_to_settings(a);
    save_settings(a);
    device_ready(a);
    if (!can_sign_in(a)) {
        app_copy(why, cap, T(gui_launcher_password_missing));
        return -1;
    }
    if (run_path(a, "signin.json", path, sizeof path) != 0 || plat_self_path(self, sizeof self) != 0) {
        app_copy(why, cap, T(gui_launcher_no_program_sign_in));
        return -1;
    }
    (void)plat_remove(path);
    gm_str_init(&s, cidz, sizeof cidz);
    gm_str_u64(&s, cid);
    argv[k++] = self;
    argv[k++] = "--sign-in";
    argv[k++] = "--quiet";
    argv[k++] = "--config";
    argv[k++] = a->o->dir;
    argv[k++] = "--link";
    argv[k++] = f->link;
    argv[k++] = "--cid";
    argv[k++] = cidz;
    if (f->name[0]) {
        argv[k++] = "--name";
        argv[k++] = f->name;
    }
    argv[k++] = "--password-stdin";
    argv[k] = NULL;
    sign_stop(a);
    login_password(a, pw, sizeof pw - 1u);
    app_copy(a->sign_pw, sizeof a->sign_pw, f->password);
    n = strlen(pw);
    pw[n] = '\n';
    a->sign = plat_spawn_input(argv, pw, n + 1u);
    crypto_wipe_mem(pw, sizeof pw);
    if (a->sign == NULL) {
        crypto_wipe_mem(a->sign_pw, sizeof a->sign_pw);
        app_copy(why, cap, T(gui_launcher_cannot_sign_in));
        return -1;
    }
    a->sign_net = a->set.sel;
    a->sign_state = GUI_SIGN_CHECKING;
    a->g.launch.sign_text[0] = '\0';
    return 0;
}

/* What a check left in DIR/run/leaf, for one reading. */
static void sign_result(const launcher *a, const char *leaf, gms_status *st)
{
    char path[1100], text[GMS_MAX];
    FILE *f;
    size_t n;
    memset(st, 0, sizeof *st);
    st->p2p_offered = st->sweatbox = -1;
    if (run_path(a, leaf, path, sizeof path) != 0 || (f = plat_fopen(path, "rb")) == NULL)
        return;
    n = fread(text, 1, sizeof text, f);
    fclose(f);
    if (n == 0 || n >= sizeof text || gms_parse(st, text, n) != 0)
        st->reason[0] = '\0';
    (void)plat_remove(path);
}

/* The server of network i has said what it has: peer to peer, a sweatbox. */
static void offers_known(launcher *a, int i, const gms_status *st)
{
    gset_net *n;
    int p2p, sbx;
    if (i < 0 || (size_t)i >= a->set.nnet)
        return;
    n = &a->set.net[i];
    p2p = st->p2p_offered < 0 ? n->p2p_there : st->p2p_offered ? 1 : -1;
    sbx = st->sweatbox < 0 ? n->sbx_there : st->sweatbox ? 1 : -1;
    if (p2p == n->p2p_there && sbx == n->sbx_there)
        return;
    n->p2p_there = p2p;
    n->sbx_there = sbx;
    save_settings(a);
}

/* The server of network i, where the user's account works, has said what it
 * is called (settings.h: when that becomes the title). */
static void server_named(launcher *a, int i, const char *name)
{
    gui_form *f = &a->g.form;
    char was[GSET_TITLE_MAX + 1];
    if (i < 0 || (size_t)i >= a->set.nnet)
        return;
    app_copy(was, sizeof was, a->set.net[i].title);
    if (!gset_net_named(&a->set.net[i], name))
        return;
    if (i == a->set.sel && strcmp(f->title, was) == 0) /* else the user is typing one */
        app_copy(f->title, sizeof f->title, a->set.net[i].title);
    log_msg(LOG_INFO, TE(gui_log_network_named), was, a->set.net[i].title);
    save_settings(a);
}

/* A server has said which language the user's account has. */
static void account_language(launcher *a, const char *tag)
{
    glang_account(tag);
    if (strcmp(a->set.account_language, tag) == 0)
        return;
    app_copy(a->set.account_language, sizeof a->set.account_language, tag);
    save_settings(a);
}

/* Ask the selected network's server what it is called now, if anybody wants
 * to know: a client that is started with an account known to work does not
 * tell. */
static void look_start(launcher *a)
{
    const gset_net *n = a->set.sel >= 0 ? &a->set.net[a->set.sel] : NULL;
    char self[1100], path[1100];
    const char *argv[8];
    size_t k = 0;
    if (a->look != NULL || n == NULL || n->own_title || run_path(a, "look.json", path, sizeof path) != 0 ||
        gset_network_of(n->link, a->look_key) != 0 || plat_self_path(self, sizeof self) != 0)
        return;
    (void)plat_remove(path);
    argv[k++] = self;
    argv[k++] = "--look";
    argv[k++] = "--quiet";
    argv[k++] = "--config";
    argv[k++] = a->o->dir;
    argv[k++] = "--link";
    argv[k++] = n->link;
    argv[k] = NULL;
    a->look = plat_spawn_input(argv, "", 0);
}

static void look_poll(launcher *a)
{
    gms_status st;
    char net[65];
    size_t i;
    int code;
    if (a->look == NULL || plat_poll(a->look, &code) == 0)
        return;
    a->look = NULL;
    sign_result(a, "look.json", &st);
    for (i = 0; code == 0 && i < a->set.nnet; i++)
        if (a->set.net[i].signed_in == 1 && gset_network_of(a->set.net[i].link, net) == 0 &&
            strcmp(net, a->look_key) == 0) {
            offers_known(a, (int)i, &st);
            server_named(a, (int)i, st.network);
        }
}

/* The check's outcome, if it has one. 1 when anything changed. */
static int sign_poll(launcher *a)
{
    gui_launcher *l = &a->g.launch;
    int code, i = a->sign_net, here = i == a->set.sel;
    gms_status st;
    if (a->sign == NULL || plat_poll(a->sign, &code) == 0)
        return 0;
    a->sign = NULL;
    a->sign_net = -1;
    reload_devices(a);
    sign_result(a, "signin.json", &st);
    offers_known(a, i, &st);
    if (code == 0) {
        if (st.language_said)
            account_language(a, st.language);
        server_named(a, i, st.network);
        login_worked(a, i, a->sign_pw);
        if (here) {
            a->sign_state = GUI_SIGN_OK;
            a->g.account_open = 0;
            crypto_wipe_mem(a->g.form.password, sizeof a->g.form.password);
        }
    } else {
        if (code == SIGNIN_REFUSED && i >= 0 && (size_t)i < a->set.nnet) {
            a->set.net[i].signed_in = -1; /* a server that is away says nothing about the account */
            save_settings(a);
        }
        a->want = -1;
        if (here) {
            a->sign_state = GUI_SIGN_FAILED;
            if (st.wrong_password)
                app_copy(l->sign_text, sizeof l->sign_text, T(gui_launcher_account_wrong_password));
            else if (st.reason[0])
                text_snprintf(l->sign_text, sizeof l->sign_text, T(gui_launcher_account_refused), st.reason);
            else
                app_copy(l->sign_text, sizeof l->sign_text, T(gui_launcher_account_failed));
            if (code == SIGNIN_REFUSED) { /* ready to type it again */
                crypto_wipe_mem(a->g.form.password, sizeof a->g.form.password);
                a->g.account_open = a->g.focus = 1;
            }
        }
    }
    crypto_wipe_mem(a->sign_pw, sizeof a->sign_pw);
    a->poll_next = 0.0;
    return 1;
}

/* ---- map windows ------------------------------------------------------------------------- */

static int win_file(const launcher *a, int w, int i, const char *suffix, char *out, size_t cap)
{
    char net[65];
    if (!a->o->have_dir || i < 0 || (size_t)i >= a->set.nnet || a->set.net[i].cid == 0 ||
        gset_network_of(a->set.net[i].link, net) != 0)
        return -1;
    return (w == GUI_WIN_MAP ? gms_path : gms_path_sbx)(a->o->dir, net, a->set.net[i].cid, suffix, out, cap);
}

/* Network i's window w as its status file says: GMS_*, GMS_NONE when
 * there is none (or it stopped writing). */
static int win_read(const launcher *a, int w, int i, gms_status *st)
{
    char path[1100], text[GMS_MAX];
    double age = 0.0;
    FILE *f;
    size_t n;
    memset(st, 0, sizeof *st);
    if (win_file(a, w, i, ".json", path, sizeof path) != 0 || plat_age_s(path, &age) != 0 || age > GMS_STALE_S)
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

static int win_command(launcher *a, int w, int i, int cmd)
{
    char path[1100];
    const char *z = gms_cmd_name(cmd);
    if (win_file(a, w, i, ".cmd", path, sizeof path) != 0)
        return -1;
    return keys_private_write(path, z, strlen(z));
}

/* Start a window of ours on the selected network. */
static int open_window(launcher *a, int w, char *why, size_t cap)
{
    gui_form *f = &a->g.form;
    char self[1100], cidz[16], pw[130];
    const char *argv[32];
    size_t k = 0, n;
    uint64_t cid = 0;
    gm_str s;
    char label[V2_LABEL_MAX + 1u], title[GSET_TITLE_MAX + 1];
    int i;
    plat_proc *p;
    if (form_check(a, &cid, why, cap) != 0)
        return -1;
    gw_upper(f->label);
    if (f->label[0])
        app_copy(label, sizeof label, f->label);
    else
        gui_map_label(f->cid, label);
    if (plat_self_path(self, sizeof self) != 0) {
        app_copy(why, cap, T(gui_launcher_no_program_window));
        return -1;
    }
    form_to_settings(a);
    save_settings(a);
    i = a->set.sel;
    if (i >= 0 && (a->win[w][i].seen == GMS_FAILED || a->win[w][i].seen == GMS_SLOW))
        (void)win_command(a, w, i, GMS_CMD_CLOSE); /* its window gave up: this one takes its place */
    gm_str_init(&s, cidz, sizeof cidz);
    gm_str_u64(&s, cid);
    argv[k++] = self;
    argv[k++] = w == GUI_WIN_MAP ? "--map" : "--sweatbox";
    argv[k++] = "--quiet";
    if (a->o->have_dir) {
        argv[k++] = "--config";
        argv[k++] = a->o->dir;
    }
    argv[k++] = "--link";
    argv[k++] = f->link;
    argv[k++] = "--cid";
    argv[k++] = cidz;
    if (w == GUI_WIN_MAP) { /* the sweatbox has a callsign of its own */
        argv[k++] = "--label";
        argv[k++] = label;
    }
    if (f->name[0]) {
        argv[k++] = "--name";
        argv[k++] = f->name;
    }
    title[0] = '\0';
    if (i >= 0)
        gset_net_shown(&a->set, (size_t)i, title);
    if (title[0]) {
        argv[k++] = "--title";
        argv[k++] = title;
    }
    if (w == GUI_WIN_MAP) {
        argv[k++] = "--p2p";
        argv[k++] = gset_p2p_name(f->p2p);
        if (f->p2p == V2_P2P_GROUP) {
            argv[k++] = "--group";
            argv[k++] = f->group;
        }
    }
    if (a->o->scale > 0.0) {
        static char sc[16];
        gm_str t;
        gm_str_init(&t, sc, sizeof sc);
        gm_str_fixed(&t, a->o->scale, 2);
        argv[k++] = "--scale";
        argv[k++] = sc;
    }
    if (w == GUI_WIN_SWEATBOX && i >= 0 && a->set.net[i].sbx_there < 0) {
        argv[k++] = "--tab"; /* there is nothing to control: the editors need no network */
        argv[k++] = "scenario";
    }
    argv[k++] = "--password-stdin";
    argv[k] = NULL;
    login_password(a, pw, sizeof pw - 1u);
    n = strlen(pw);
    pw[n] = '\n';
    p = plat_spawn_input(argv, pw, n + 1u);
    crypto_wipe_mem(pw, sizeof pw);
    if (p == NULL) {
        app_copy(why, cap, w == GUI_WIN_MAP ? T(gui_launcher_cannot_start_map) : T(gui_launcher_cannot_start_sweatbox));
        return -1;
    }
    if (i >= 0 && i < (int)GSET_NETS) {
        if (a->win[w][i].p != NULL)
            plat_release(a->win[w][i].p);
        a->win[w][i].p = p;
        a->win[w][i].started = gb_time();
        a->win[w][i].seen = GMS_NONE;
    } else {
        plat_release(p);
    }
    log_msg(LOG_INFO, w == GUI_WIN_MAP ? TE(gui_log_opened_map) : TE(gui_log_opened_sweatbox),
            title[0] ? title : f->link);
    return 0;
}

/* What window w does, in words for its line on the launcher. */
static void win_text(char *out, size_t cap, int w, int shown, int state, const gms_status *st)
{
    int map = w == GUI_WIN_MAP, key = st->auth == V2_AUTH_DEVICE;
    out[0] = '\0';
    switch (shown) {
    case GUI_MAP_STARTING:
        app_copy(out, cap, map ? T(gui_launcher_windows_opening_map) : T(gui_launcher_windows_opening_sweatbox));
        break;
    case GUI_MAP_CONNECTING: app_copy(out, cap, T(gui_launcher_windows_connecting)); break;
    case GUI_MAP_ONLINE:
        if (map)
            text_snprintf(out, cap,
                          key ? TN(gui_launcher_windows_map_online_key, st->traffic)
                              : TN(gui_launcher_windows_map_online, st->traffic),
                          st->label, st->traffic);
        else
            text_snprintf(out, cap,
                          key ? T(gui_launcher_windows_sweatbox_online_key) : T(gui_launcher_windows_sweatbox_online),
                          st->label);
        break;
    case GUI_MAP_RECONNECTING:
        if (st->reason[0])
            text_snprintf(out, cap, T(gui_launcher_windows_reconnecting_why), st->reason);
        else
            app_copy(out, cap, T(gui_launcher_windows_reconnecting));
        break;
    case GUI_MAP_FAILED:
        if (state == GMS_SLOW)
            app_copy(out, cap, map ? T(gui_launcher_windows_map_slow) : T(gui_launcher_windows_sweatbox_slow));
        else if (st->reason[0])
            text_snprintf(out, cap, T(gui_launcher_windows_failed_why), st->reason);
        else
            app_copy(out, cap, T(gui_launcher_windows_failed));
        break;
    default: break;
    }
}

/* Every window's state into the list, those of the selected network in words,
 * and what a login said about the password waiting for it. */
static void win_poll(launcher *a, double now)
{
    gui_launcher *l = &a->g.launch;
    size_t i;
    int w, changed = 0;
    for (w = 0; w < GUI_WINS; w++) {
        for (i = 0; i < a->set.nnet && i < GUI_NETS; i++) {
            gms_status st;
            int state = win_read(a, w, (int)i, &st), shown, code;
            if (a->win[w][i].p != NULL && plat_poll(a->win[w][i].p, &code))
                a->win[w][i].p = NULL; /* it ended (and plat_poll freed it) */
            if (state != GMS_NONE)
                a->win[w][i].started = 0.0;
            shown = state == GMS_ONLINE         ? GUI_MAP_ONLINE
                    : state == GMS_CONNECTING   ? GUI_MAP_CONNECTING
                    : state == GMS_RECONNECTING ? GUI_MAP_RECONNECTING
                    : state == GMS_FAILED || state == GMS_SLOW ? GUI_MAP_FAILED
                    : a->win[w][i].started > 0.0 && now - a->win[w][i].started < MAP_START_S && a->win[w][i].p != NULL
                        ? GUI_MAP_STARTING
                        : GUI_MAP_NONE;
            if (state != a->win[w][i].seen)
                changed = 1;
            a->win[w][i].seen = state;
            /* only when it is news: the accounts of two open windows may differ */
            if (st.language_said && (!a->win[w][i].language_said || strcmp(a->win[w][i].language, st.language) != 0)) {
                a->win[w][i].language_said = 1;
                app_copy(a->win[w][i].language, sizeof a->win[w][i].language, st.language);
                account_language(a, st.language);
                changed = 1;
            } else if (state == GMS_NONE)
                a->win[w][i].language_said = 0;
            l->win[w][i] = shown;
            if (state == GMS_ONLINE) {
                offers_known(a, (int)i, &st);
                server_named(a, (int)i, st.network);
            }
            if ((int)i == a->set.sel)
                win_text(l->win_text[w], sizeof l->win_text[w], w, shown, state, &st);
        }
        for (; i < GUI_NETS; i++)
            l->win[w][i] = GUI_MAP_NONE;
    }
    if (changed)
        reload_devices(a); /* a login may have registered the device key */
}

/* ---- the user's clients (clients.h) ------------------------------------------------------ */

/* Go on with what the user wants: sign in, then open a window of ours, or get the
 * client's adapter and start it.
 * Each step that takes time leaves the rest for the next poll. */
static void want_step(launcher *a, double now)
{
    gui_lwin *g = &a->g;
    char pw[128], why[400], net[65], name[GSET_TITLE_MAX + 1];
    gadc_view v;
    int i = a->want;
    if (i < 0 || a->sign != NULL || a->set.sel < 0)
        return;
    if (i < WANT_WINDOW && a->cl == NULL) {
        a->want = -1;
        return;
    }
    if (a->sign_state != GUI_SIGN_OK || g->form.password[0]) {
        if (sign_start(a, why, sizeof why) != 0) {
            a->want = -1;
            g->account_open = g->focus = 1;
            app_copy(g->form_error, sizeof g->form_error, why);
        }
        return;
    }
    if (i >= WANT_WINDOW) {
        a->want = -1;
        if (open_window(a, i - WANT_WINDOW, why, sizeof why) != 0)
            app_copy(g->form_error, sizeof g->form_error, why);
        return;
    }
    login_password(a, pw, sizeof pw);
    if (pw[0] == '\0' && gset_network_of(a->set.net[a->set.sel].link, net) == 0 &&
        !gset_adapter_key(&a->set, i, net, a->set.net[a->set.sel].cid)) {
        /* this computer's key signs in map windows; the adapter has its own from its first login on */
        a->want = -1;
        g->account_open = g->focus = 1;
        text_snprintf(g->form_error, sizeof g->form_error, T(gui_launcher_first_start_password),
                      gad_at((size_t)i)->name);
        return;
    }
    gadc_view_get(a->ad, i, &v);
    if (v.installed[0] == '\0') {
        if (v.state == GADC_FAILED)
            a->want = -1; /* its row says why */
        else if (v.state == GADC_IDLE)
            gadc_install(a->ad, i);
        crypto_wipe_mem(pw, sizeof pw);
        return;
    }
    a->want = -1;
    gset_net_shown(&a->set, (size_t)a->set.sel, name);
    if (a->vo != NULL)
        (void)gvo_flush(a->vo); /* it reads them */
    if (gcl_start(a->cl, i, &a->set.net[a->set.sel], name, pw, now, why, sizeof why) != 0)
        app_copy(g->form_error, sizeof g->form_error, why);
    else
        look_start(a);
    crypto_wipe_mem(pw, sizeof pw);
}

/* The button of client i. */
static void want_client(launcher *a, int i)
{
    uint64_t cid = 0;
    gadc_view v;
    a->g.form_error[0] = '\0';
    if (a->ad == NULL || a->cl == NULL) {
        app_copy(a->g.form_error, sizeof a->g.form_error, T(gui_launcher_no_settings_dir));
        return;
    }
    if (form_check(a, &cid, a->g.form_error, sizeof a->g.form_error) != 0) {
        a->g.account_open = a->g.focus = 1;
        return;
    }
    form_to_settings(a);
    save_settings(a);
    gadc_view_get(a->ad, i, &v);
    if (v.installed[0] == '\0')
        gadc_install(a->ad, i); /* while the account is checked */
    a->want = i;
    want_step(a, gb_time());
}

static void clients_poll(launcher *a, double now)
{
    gui_launcher *l = &a->g.launch;
    gcs_out row[GAD_COUNT];
    const gset_net *shown = a->set.sel >= 0 ? &a->set.net[a->set.sel] : NULL;
    int i, which = -1, ev;
    if (a->cl == NULL)
        return;
    gcl_detect(a->cl, &a->set, now, 0);
    ev = gcl_poll(a->cl, shown, now, row, &which);
    if (ev == GCL_ONLINE) {
        char net[65];
        uint32_t cid;
        if (gcl_account(a->cl, which, net, &cid) == 0 && !gset_adapter_key(&a->set, which, net, cid)) {
            gset_set_adapter_key(&a->set, which, net, cid);
            save_settings(a);
        }
    } else if (ev == GCL_AGAIN && a->want < 0) {
        a->want = which;
    }
    for (i = 0; i < GAD_COUNT; i++) {
        const gad_found *f = gcl_found(a->cl, i);
        l->cl[i].found = f->found || row[i].state == GCS_ONLINE || row[i].state == GCS_RUNNING ||
                         row[i].state == GCS_PREPARING;
        app_copy(l->cl[i].version, sizeof l->cl[i].version, gcl_version(a->cl, i));
        memcpy(l->cl[i].dir, f->dir, sizeof l->cl[i].dir);
        l->cl[i].st = row[i];
        if (a->want == i && a->sign != NULL) {
            l->cl[i].st.state = GCS_STARTING;
            app_copy(l->cl[i].st.text, sizeof l->cl[i].st.text, T(gui_clients_signing_in));
        }
    }
}

/* The user says where a client is. */
static void client_dir(launcher *a, int i)
{
    gui_launcher *l = &a->g.launch;
    gset *s = &a->set;
    const gad_info *c = gad_at((size_t)i);
    char dir[GAD_DIR_MAX];
    if (c == NULL || a->cl == NULL)
        return;
    a->g.form_error[0] = '\0';
    dir[0] = '\0';
    if (l->dir_text[0] && gad_dir_clean(c, l->dir_text, dir) != 0) {
        app_copy(a->g.form_error, sizeof a->g.form_error, T(gui_launcher_dir_not_full));
        return;
    }
    memcpy(s->client_dir[i], dir, sizeof dir);
    gcl_detect(a->cl, s, gb_time(), 1);
    if (dir[0] && (!gcl_found(a->cl, i)->found || strcmp(gcl_found(a->cl, i)->dir, dir) != 0)) {
        s->client_dir[i][0] = '\0';
        text_snprintf(a->g.form_error, sizeof a->g.form_error, T(gui_launcher_dir_without_client), c->name);
        return;
    }
    l->dir_for = 0;
    save_settings(a);
}

/* ---- requests from outside (request.h) --------------------------------------------------- */

/* A join link the user clicked: the network it names, or the page that asks. */
static void join_link(launcher *a, const char *link)
{
    gui_lwin *g = &a->g;
    gui_launcher *l = &g->launch;
    gui_form *f = &g->join;
    char net[65];
    gset_net n;
    int i, m;
    form_to_settings(a);
    crypto_wipe_mem(f->password, sizeof f->password);
    memset(f, 0, sizeof *f);
    f->p2p = V2_P2P_OFF;
    f->remember = 1;
    l->page = GUI_PAGE_JOIN;
    if (gset_network_of(link, net) != 0) {
        l->join_kind = GUI_JOIN_BAD;
        return;
    }
    m = greq_match(&a->set, link, &i);
    if (m == GREQ_NET_SAVED) {
        l->page = GUI_PAGE_NET;
        if (i != a->set.sel) {
            l->request = GUI_LREQ_SELECT;
            l->req_index = i;
        }
        return;
    }
    if (m == GREQ_NET_NEW && a->set.nnet >= GSET_NETS) {
        l->join_kind = GUI_JOIN_FULL;
        return;
    }
    app_copy(f->link, sizeof f->link, link);
    gset_net_init(&n, link);
    app_copy(f->title, sizeof f->title, n.title);
    l->join_kind = m == GREQ_NET_MOVED ? GUI_JOIN_MOVED : GUI_JOIN_NEW;
    if (m == GREQ_NET_MOVED) {
        const char *p = strstr(a->set.net[i].link, "://");
        gset_net_shown(&a->set, (size_t)i, l->join_name);
        app_copy(l->join_was, sizeof l->join_was, p != NULL ? p + 3 : "");
        l->join_was[strcspn(l->join_was, "#")] = '\0';
    }
    {
        gm_str k;
        gm_str_init(&k, l->join_key, sizeof l->join_key);
        for (i = 0; i < 16; i += 4) {
            if (i > 0)
                gm_str_putc(&k, ' ');
            gm_str_putn(&k, net + i, 4);
        }
    }
    g->focus = 1;
}

/* "Join" on that page. */
static void join_yes(launcher *a)
{
    gui_lwin *g = &a->g;
    gui_form *f = &g->join;
    gset_net n;
    int i;
    g->launch.page = GUI_PAGE_NET;
    if (g->launch.join_kind == GUI_JOIN_MOVED) {
        if (greq_match(&a->set, f->link, &i) == GREQ_NET_MOVED) {
            gset_net_set_link(&a->set.net[i], f->link); /* the key is the same: so is the account */
            gset_net_select(&a->set, i);
            net_to_form(a);
            save_settings(a);
        }
        return;
    }
    gset_net_init(&n, f->link);
    n.remember = f->remember;
    if (gset_net_add(&a->set, &n) < 0)
        return;
    gset_net_select(&a->set, (int)a->set.nnet - 1);
    net_to_form(a);
    app_copy(g->form.cid, sizeof g->form.cid, f->cid);
    app_copy(g->form.name, sizeof g->form.name, f->name);
    app_copy(g->form.password, sizeof g->form.password, f->password);
    crypto_wipe_mem(f->password, sizeof f->password);
    g->launch.request = GUI_LREQ_SIGNIN;
}

static void take_request(launcher *a, const greq *r)
{
    if (r->kind == GREQ_JOIN)
        join_link(a, r->link);
    else if (r->kind == GREQ_LAUNCH) {
        a->g.launch.page = GUI_PAGE_NET;
        a->g.launch.request = greq_window(r->id) >= 0 ? GUI_LREQ_OPEN : GUI_LREQ_CLIENT;
        a->g.launch.req_index = greq_window(r->id) >= 0 ? greq_window(r->id) : gad_index(r->id);
    }
}

/* What another start of the program, or a map window, left. 1 if anything. */
static int cmd_poll(launcher *a, double now)
{
    char path[1100], text[GREQ_MAX + 2];
    greq r;
    FILE *f;
    size_t n;
    if (a->url_come) { /* macOS: the system's event */
        a->url_come = 0;
        r.kind = GREQ_JOIN;
        app_copy(r.link, sizeof r.link, a->url);
        take_request(a, &r);
        gb_focus(a->b);
        return 1;
    }
    if (!a->locked || now < a->cmd_next)
        return 0;
    a->cmd_next = now + CMD_S;
    if (run_path(a, "launcher.cmd", path, sizeof path) != 0 || !plat_exists(path, NULL) ||
        (f = plat_fopen(path, "rb")) == NULL)
        return 0;
    n = fread(text, 1, sizeof text, f);
    fclose(f);
    (void)plat_remove(path);
    if (greq_parse(&r, text, n) != 0)
        return 0;
    take_request(a, &r);
    gb_focus(a->b);
    return 1;
}

int app_forward(const char *dir, const greq *r)
{
    char text[GREQ_MAX + 2], path[1100];
    gm_str s;
    int n = greq_format(r, text, sizeof text);
    gm_str_init(&s, path, sizeof path);
    gm_str_puts(&s, dir);
    gm_str_puts(&s, PLAT_SEP "run" PLAT_SEP "launcher.cmd");
    if (n < 0 || s.n + 1u >= sizeof path)
        return -1;
    plat_allow_front();
    return keys_private_write(path, text, (size_t)n);
}

static void on_url(void *ud, const char *url)
{
    launcher *a = ud;
    (void)greq_link(url, a->url); /* "" when it is not one: the page says so */
    a->url_come = 1;
}

/* The left bar's list, the maps and the clients: every second. */
static int poll(launcher *a, double now)
{
    gui_launcher *l = &a->g.launch;
    size_t i;
    if (now < a->poll_next)
        return 0;
    a->poll_next = now + (a->cl != NULL && gcl_starting(a->cl, now) ? POLL_START_S : POLL_S);
    l->nnet = (int)a->set.nnet;
    l->sel = a->set.sel;
    look_poll(a);
    for (i = 0; i < a->set.nnet && i < GUI_NETS; i++) {
        app_copy(l->title[i], sizeof l->title[i], a->set.net[i].title);
        gset_net_where(&a->set, i, l->where[i]);
    }
    l->store = secret_store();
    l->language = text_lang_find(a->set.language);
    l->saved = a->set.sel >= 0 && a->set.net[a->set.sel].saved;
    win_poll(a, now);
    a->g.p2p_there = a->set.sel >= 0 ? a->set.net[a->set.sel].p2p_there : 0;
    a->g.sbx_there = a->set.sel >= 0 ? a->set.net[a->set.sel].sbx_there : 0;
    if (a->want >= WANT_WINDOW && a->sign != NULL)
        app_copy(l->win_text[a->want - WANT_WINDOW], sizeof l->win_text[0], T(gui_launcher_windows_signing_in));
    device_ready(a);
    clients_poll(a, now);
    want_step(a, now);
    {
        /* what the account's part shows; another CID in the form is not signed in */
        const gset_net *n = a->set.sel >= 0 ? &a->set.net[a->set.sel] : NULL;
        uint64_t cid = 0;
        if (n != NULL && (slice_to_u64(slice_cstr(a->g.form.cid), 10, &cid) != 0 || cid != n->cid) &&
            a->sign_state == GUI_SIGN_OK)
            a->sign_state = GUI_SIGN_NONE;
        l->sign = a->sign != NULL && a->sign_net == a->set.sel ? GUI_SIGN_CHECKING : a->sign_state;
    }
    return 1;
}

/* A button on the launcher. */
static void launcher_request(launcher *a)
{
    gui_launcher *l = &a->g.launch;
    gui_lwin *g = &a->g;
    char why[400], acct[80];
    int req = l->request;
    l->request = GUI_LREQ_NONE;
    why[0] = '\0';
    switch (req) {
    case GUI_LREQ_SELECT:
        a->want = -1;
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
            int i = a->set.sel, w;
            sign_stop(a);
            a->want = -1;
            for (w = 0; w < GUI_WINS; w++)
                if (a->win[w][i].seen != GMS_NONE)
                    (void)win_command(a, w, i, GMS_CMD_CLOSE);
            if (a->set.net[i].saved && net_account(a, i, acct) == 0)
                (void)plat_secret_delete(acct);
            gset_net_remove(&a->set, (size_t)i);
            /* the per-network slots follow the list */
            for (w = 0; w < GUI_WINS; w++) {
                if (a->win[w][i].p != NULL)
                    plat_release(a->win[w][i].p);
                memmove(&a->win[w][i], &a->win[w][i + 1], (GSET_NETS - (size_t)i - 1u) * sizeof a->win[w][0]);
                memset(&a->win[w][GSET_NETS - 1u], 0, sizeof a->win[w][0]);
            }
            net_to_form(a);
            save_settings(a);
        }
        break;
    case GUI_LREQ_LANGUAGE:
        app_copy(a->set.language, sizeof a->set.language, l->req_index >= 0 ? text_langs[text_lang_ok(l->req_index)].tag : "");
        glang_set(a->set.language, a->set.account_language);
        save_settings(a);
        break;
    case GUI_LREQ_FORGET:
        if (a->set.sel >= 0) {
            if (net_account(a, a->set.sel, acct) == 0)
                (void)plat_secret_delete(acct);
            a->set.net[a->set.sel].saved = 0;
            crypto_wipe_mem(a->pw, sizeof a->pw);
            save_settings(a);
        }
        break;
    case GUI_LREQ_SIGNIN:
        g->form_error[0] = '\0';
        if (sign_start(a, why, sizeof why) != 0) {
            a->sign_state = GUI_SIGN_FAILED;
            app_copy(l->sign_text, sizeof l->sign_text, why);
            g->focus = 1;
        }
        break;
    case GUI_LREQ_CLIENT:
        if (gad_at((size_t)l->req_index) != NULL)
            want_client(a, l->req_index);
        break;
    case GUI_LREQ_DIR:
        client_dir(a, l->req_index);
        break;
    case GUI_LREQ_JOIN:
        join_yes(a);
        break;
    case GUI_LREQ_JOIN_NO:
        crypto_wipe_mem(g->join.password, sizeof g->join.password);
        l->page = GUI_PAGE_NET;
        break;
    case GUI_LREQ_OPEN:
        g->form_error[0] = '\0';
        if (a->o->have_dir) {
            a->want = WANT_WINDOW + l->req_index;
            want_step(a, gb_time());
        } else if (open_window(a, l->req_index, why, sizeof why) != 0) { /* nowhere to check the account from */
            app_copy(g->form_error, sizeof g->form_error, why);
        }
        break;
    case GUI_LREQ_SHOW:
    case GUI_LREQ_CLOSE:
        if (win_command(a, l->req_index, a->set.sel, req == GUI_LREQ_SHOW ? GMS_CMD_SHOW : GMS_CMD_CLOSE) != 0)
            app_copy(g->form_error, sizeof g->form_error, T(gui_launcher_window_unreachable));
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
    app_copy(u->why, sizeof u->why, v.why != NULL ? text_get(text_lang_now, v.why) : "");
    u->percent = v.percent;
    return 1;
}

/* The updates page: what the updater says and what is installed, every
 * second while it shows. 1 if anything was copied. */
static int programs_poll(launcher *a, double now)
{
    gui_programs *p = &a->g.prog;
    int i;
    if (now < a->prog_next)
        return 0;
    a->prog_next = now + 1.0;
    if (a->upd != NULL) {
        gupd_view uv;
        gupd_view_get(a->upd, &uv);
        app_copy(p->note, sizeof p->note, uv.note);
    }
    app_copy(p->version, sizeof p->version, OPENFSD_VERSION);
    p->release = a->upd != NULL;
    p->nad = 0;
    for (i = 0; a->ad != NULL && i < GAD_COUNT; i++) {
        gui_adapter *d = &p->ad[p->nad];
        gadc_view v;
        gadc_view_get(a->ad, i, &v);
        if (!v.installed[0])
            continue;
        app_copy(d->id, sizeof d->id, gad_at((size_t)i)->id);
        app_copy(d->title, sizeof d->title, gad_at((size_t)i)->name);
        app_copy(d->installed, sizeof d->installed, v.installed);
        d->about[0] = '\0';
        if (v.supports[0]) {
            char versions[GCS_VERSIONS_MAX];
            gcs_versions(v.supports, versions);
            text_snprintf(d->about, sizeof d->about, T(gui_launcher_programs_works_with), d->title, versions);
        }
        p->nad++;
    }
    return 1;
}

/* A button on the updates page. */
static void programs_request(launcher *a)
{
    gui_programs *p = &a->g.prog;
    char why[400];
    int req = p->request;
    p->request = GUI_PREQ_NONE;
    why[0] = '\0';
    if (req == GUI_PREQ_CHECK) {
        if (a->upd != NULL)
            gupd_check_now(a->upd);
        if (a->ad != NULL)
            gadc_check_now(a->ad);
    } else if (req == GUI_PREQ_REMOVE && a->ad != NULL) {
        (void)gadc_remove(a->ad, gad_index(p->req_id), why, sizeof why);
    }
    a->prog_next = 0.0; /* show the outcome now */
    (void)programs_poll(a, gb_time());
    if (why[0]) {
        log_msg(LOG_WARN, "client: %s", why);
        app_copy(p->note, sizeof p->note, why);
        a->prog_next = gb_time() + 6.0; /* long enough to read */
    }
    a->poll_next = 0.0;
}

/* ---- the voice page (voiceset.h) --------------------------------------------------------- */

static int on_ptt_key(void *ud, int kind, unsigned code, int down)
{
    launcher *a = ud;
    return gvo_key(a->vo, (ptt_kind)kind, code, down);
}

static void on_ptt_away(void *ud)
{
    launcher *a = ud;
    gvo_unfocus(a->vo);
}

static void on_ptt_joy(void *ud, const char *guid, unsigned nth, const char *name, const unsigned char *buttons, size_t n)
{
    launcher *a = ud;
    gvo_joy(a->vo, guid, nth, name, buttons, n);
}

/* OPENFSD_CLIENT_AUDIO (voiceset.h) opens no sound device of this computer. */
static void voice_open(launcher *a)
{
    const char *t = getenv("OPENFSD_CLIENT_AUDIO");
    gvo_config c;
    memset(&c, 0, sizeof c);
    c.dir = a->o->have_dir ? a->o->dir : NULL;
#if defined(_WIN32)
    c.os = GVO_WINDOWS;
#elif defined(__APPLE__)
    c.os = GVO_MACOS;
#else
    c.os = GVO_LINUX;
#endif
    c.keys = ptt_system;
    if (t != NULL && strncmp(t, "test", 4) == 0) {
        c.backend = &audio_backend_null;
        c.test_devices = 1;
        c.keys = NULL;
    }
    a->vo = gvo_new(&c);
    a->g.voice.os = c.os;
    a->g.voice.v = a->vo != NULL ? gvo_look(a->vo) : NULL;
}

/* The page's devices, tests and keys, and saving. 1 when the page changed. */
static int voice_poll(launcher *a)
{
    uint64_t now = (uint64_t)loop_now_us();
    if (a->vo == NULL)
        return 0;
    gvo_show(a->vo, a->g.launch.page == GUI_PAGE_VOICE, now);
    if (gvo_wants_joys(a->vo))
        gb_joys(on_ptt_joy, a);
    return gvo_step(a->vo, now);
}

/* A button or a setting on the voice page. */
static void voice_request(launcher *a)
{
    gui_voice *v = &a->g.voice;
    uint64_t now = (uint64_t)loop_now_us();
    int req = v->request;
    v->request = GUI_VREQ_NONE;
    if (a->vo == NULL)
        return;
    switch (req) {
    case GUI_VREQ_SET: gvo_set(a->vo, &v->set, now); break;
    case GUI_VREQ_TEST: gvo_test(a->vo, v->req_test, now); break;
    case GUI_VREQ_LEARN: gvo_learn(a->vo, 1); break;
    case GUI_VREQ_LEARN_NO: gvo_learn(a->vo, 0); break;
    default: break;
    }
}

/* A scripted run presses a button of the page. */
static void voice_script(launcher *a)
{
    const char *t = getenv("OPENFSD_CLIENT_AUDIO");
    if (a->vo == NULL || a->o->shot == NULL || t == NULL || strncmp(t, "test:", 5) != 0)
        return;
    (void)voice_poll(a); /* the page shows */
    if (strcmp(t + 5, "key") == 0)
        gvo_learn(a->vo, 1);
    else
        gvo_test(a->vo, strcmp(t + 5, "mic") == 0       ? GVO_TEST_MIC
                        : strcmp(t + 5, "headset") == 0 ? GVO_TEST_HEADSET
                        : strcmp(t + 5, "speaker") == 0 ? GVO_TEST_SPEAKER
                                                        : GVO_TEST_NONE, (uint64_t)loop_now_us());
}

/* What the user chose on the banner. 1: close now and start the new build. */
static int update_request(launcher *a)
{
    gui_update *u = &a->g.upd;
    int req = u->request;
    text_ref why;
    u->request = GUI_UREQ_NONE;
    if (a->upd == NULL)
        return 0;
    switch (req) {
    case GUI_UREQ_RESTART:
        if (gupd_install(a->upd, &why) == 0) {
            a->relaunch = 1;
            return 1;
        }
        log_msg(LOG_ERROR, TE(gui_log_cannot_install), text_get(TEXT_ENGLISH, why));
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
            log_msg(LOG_WARN, TE(gui_log_cannot_open_page), url);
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
    text_ref why;
    if (a->upd == NULL)
        return;
    gupd_view_get(a->upd, &v);
    if (v.state == GUPD_READY && gupd_install(a->upd, &why) != 0)
        log_msg(LOG_WARN, TE(gui_log_cannot_install), text_get(TEXT_ENGLISH, why));
    plat_unlock(); /* the new one is the launcher from here on */
    if (a->relaunch && gupd_relaunch(a->upd) != 0)
        log_msg(LOG_ERROR, TE(gui_log_cannot_restart));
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
    char err[160], path[1100];
    double last_draw = -1.0;
    gm_pace pace = {0, 0.0};
    unsigned ev = 0; /* input since the last frame */
    int followup = 2, rc = 0, pressed = 0;

    a.o = o;
    a.sign_net = a.want = -1;
    log_set_sink(sink, &a);
    /* one launcher: a scripted run (screenshots) goes on beside it, but takes no requests */
    if (o->have_dir && run_path(&a, "launcher.lock", path, sizeof path) == 0) {
        int r;
        path[strlen(path) - strlen(PLAT_SEP "launcher.lock")] = '\0';
        (void)plat_mkdir(o->dir);
        (void)plat_mkdir(path);
        (void)run_path(&a, "launcher.lock", path, sizeof path);
        r = plat_lock(path);
        a.locked = r == 1;
        if (r == 0 && o->shot == NULL) {
            greq q = o->req;
            if (q.kind == GREQ_NONE)
                q.kind = GREQ_SHOW;
            log_set_sink(NULL, NULL);
            if (app_forward(o->dir, &q) == 0)
                return 0;
            app_complain("%s", T(gui_cli_runs_already));
            return 1;
        }
    }
    gui_launcher_init(&a.g);

    /* settings and the device key */
    gset_defaults(&a.set);
    if (o->have_dir) {
        if (gset_load(&a.set, o->dir) != 0) {
            /* its saved networks would be lost: leave it as it is */
            a.keep_file = 1;
            log_msg(LOG_WARN, TE(gui_log_settings_stay), o->dir);
        }
        a.have_dev = gset_device_key(o->dir, a.dev) == 0;
        if (!a.have_dev)
            log_msg(LOG_WARN, TE(gui_log_no_device_key), o->dir);
    }
    gset_migrate(&a.set);
    if (o->link != NULL) {
        /* a link on the command line: its saved network, or a new one */
        size_t k;
        a.set.sel = -1;
        for (k = 0; k < a.set.nnet; k++)
            if (strcmp(a.set.net[k].link, o->link) == 0)
                gset_net_select(&a.set, (int)k);
    }
    net_to_form(&a);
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
    if (o->have_dir) {
        int online = a.set.updates && ((o->shot == NULL && o->exit_after <= 0.0) ||
                                       getenv("OPENFSD_CLIENT_UPDATE_URL") != NULL);
        a.ad = gadc_new(o->dir, OPENFSD_VERSION, online);
        a.cl = a.ad != NULL ? gcl_new(o->dir, a.ad) : NULL;
        if (o->shot == NULL)
            plat_register_links();
    }
    plat_on_url(on_url, &a);

    a.b = gb_open(T(gui_common_program), o->win_w > 0 ? o->win_w : 920, o->win_h > 0 ? o->win_h : 680, 760, 520,
                  (float)o->scale, err, sizeof err);
    if (a.b == NULL) {
        app_complain("%s", err);
        if (o->exit_after <= 0.0) {
            plat_alert(T(gui_common_program), CANNOT_OPEN);
        }
        rc = 1;
        goto early;
    }
    ctx = gb_nk(a.b);
    gw_style(ctx);
    a.g.launch.page = o->programs ? GUI_PAGE_PROGRAMS : o->voice ? GUI_PAGE_VOICE : GUI_PAGE_NET;
    voice_open(&a);
    if (a.vo != NULL)
        gb_on_key(a.b, on_ptt_key, on_ptt_away, &a);
    a.g.launch.show_all = o->show_all;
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
    take_request(&a, &o->req);
    if (a.g.launch.request != GUI_LREQ_NONE)
        launcher_request(&a);
    voice_script(&a);

    for (;;) {
        double now = gb_time(), until;
        int wait_ms, shoot;
        until = followup > 0 || ev > 0 ? last_draw + gm_pace_gap(&pace, FRAME_S) : a.poll_next;
        if (o->press != NULL && !pressed && now >= o->exit_after / 2.0) {
            pressed = 1;
            gb_press(a.b, o->press);
        }
        if (o->exit_after > 0.0 && until > o->exit_after)
            until = o->exit_after;
        wait_ms = (int)((until - now) * 1000.0);
        if (wait_ms < 0)
            wait_ms = 0;
        if (wait_ms > 250)
            wait_ms = 250; /* requests, and the downloads' steps */
        if (wait_ms > VOICE_MS && a.vo != NULL && gvo_busy(a.vo))
            wait_ms = VOICE_MS;
        ev = gb_wait(a.b, wait_ms);
        now = gb_time();
        if (a.upd != NULL && update_poll(&a, now))
            followup = 2;
        if (a.ad != NULL) {
            unsigned was = gadc_serial(a.ad);
            gadc_step(a.ad, now);
            if (gadc_serial(a.ad) != was) {
                a.poll_next = 0.0;
                followup = 2;
            }
        }
        if (a.g.launch.page == GUI_PAGE_PROGRAMS && programs_poll(&a, now))
            followup = 2;
        if (voice_poll(&a))
            followup = 2;
        if (sign_poll(&a) || cmd_poll(&a, now))
            followup = 2;
        if (gb_should_close(a.b))
            break;
        if (poll(&a, now))
            followup = followup > 1 ? followup : 1;
        shoot = o->exit_after > 0.0 && now >= o->exit_after;
        if (shoot || ((ev > 0 || followup > 0) && now - last_draw >= gm_pace_gap(&pace, FRAME_S))) {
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
                    log_msg(LOG_INFO, TE(gui_log_wrote), o->shot);
                } else {
                    log_msg(LOG_ERROR, TE(gui_log_cannot_write), o->shot);
                    rc = 1;
                }
            }
            buf_free(&shot);
            last_draw = now;
            gm_pace_add(&pace, gb_soft_s(a.b));
            followup = ev > 0 ? 2 : followup > 0 ? followup - 1 : 0;
            ev = 0;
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
            if (a.g.voice.request != GUI_VREQ_NONE) {
                voice_request(&a);
                followup = 2;
            }
        }
        if (a.g.launch.request != GUI_LREQ_NONE) {
            launcher_request(&a);
            (void)poll(&a, gb_time());
            followup = 2;
        }
    }

    /* remember the form (never the password); map windows go on running */
    form_to_settings(&a);
    save_settings(&a);
    {
        size_t k, w;
        for (w = 0; w < GUI_WINS; w++)
            for (k = 0; k < GSET_NETS; k++)
                plat_release(a.win[w][k].p);
    }
    sign_stop(&a);
    if (a.look != NULL)
        plat_kill(a.look);
    gui_launcher_free(&a.g);
    gb_on_key(a.b, NULL, NULL, NULL);
    a.g.voice.v = NULL;
    gvo_free(a.vo);
    a.vo = NULL;
    gb_close(a.b);
early: /* no window */
    log_set_sink(NULL, NULL);
    gcl_free(a.cl);
    gadc_free(a.ad);
    crypto_wipe_mem(a.pw, sizeof a.pw);
    crypto_wipe_mem(a.dev, sizeof a.dev);
    update_finish(&a);
    return rc;
}
