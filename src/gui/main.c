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
#include "crypto/crypto.h"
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
    if (a->have_dir && gset_save(&a->set, a->dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a->dir);
}

static void form_to_settings(app *a)
{
    gui_form *f = &a->g.form;
    uint64_t cid = 0;
    copy_z(a->set.link, sizeof a->set.link, f->link);
    if (slice_to_u64(slice_cstr(f->cid), 10, &cid) == 0 && cid <= 0xFFFFFFFFu)
        a->set.cid = (uint32_t)cid;
    copy_z(a->set.label, sizeof a->set.label, f->label);
    copy_z(a->set.real_name, sizeof a->set.real_name, f->name);
    a->set.p2p = f->p2p;
    copy_z(a->set.p2p_group, sizeof a->set.p2p_group, f->group);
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
    char err[160];
    g->form_error[0] = '\0';
    if (slice_to_u64(slice_cstr(f->cid), 10, &cid) != 0 || cid == 0 || cid > 0xFFFFFFFFu) {
        copy_z(g->form_error, sizeof g->form_error, "the CID is a number");
        return;
    }
    if (gset_network_of(f->link, a->network) != 0) {
        copy_z(g->form_error, sizeof g->form_error, "a join link looks like openfsd://host:port#key");
        return;
    }
    a->cid = (uint32_t)cid;
    device_ready(a);
    gs_config_defaults(&c);
    c.link = f->link;
    c.cid = (uint32_t)cid;
    c.password = f->password[0] ? f->password : NULL;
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
    if (g->s == NULL) {
        copy_z(g->form_error, sizeof g->form_error, err[0] ? err : "cannot connect");
        return;
    }
    form_to_settings(a);
    if (a->have_dir && gset_save(&a->set, a->dir) != 0)
        log_msg(LOG_WARN, "client: cannot save the settings in %s", a->dir);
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
            /* the Start menu's shortcut to an adapter: no window */
            char why[160];
            if (gupd_adapter_launch(v, why, sizeof why) != 0) {
                fprintf(stderr, "openfsd-client: %s\n", why);
                return 1;
            }
            return 0;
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
        if (gset_load(&a.set, a.dir) != 0)
            log_msg(LOG_WARN, "client: cannot read the settings in %s", a.dir);
        a.have_dev = gset_device_key(a.dir, a.dev) == 0;
        if (!a.have_dev)
            log_msg(LOG_WARN, "client: no device key in %s: every login needs the password", a.dir);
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
    {
        gui_form *f = &a.g.form;
        gm_str s;
        copy_z(f->link, sizeof f->link, opt_link ? opt_link : a.set.link);
        gm_str_init(&s, f->cid, sizeof f->cid);
        if (opt_cid)
            gm_str_u64(&s, opt_cid);
        else if (a.set.cid)
            gm_str_u64(&s, a.set.cid);
        copy_z(f->label, sizeof f->label, opt_label ? opt_label : a.set.label);
        copy_z(f->name, sizeof f->name, opt_name ? opt_name : a.set.real_name);
        f->p2p = a.set.p2p;
        copy_z(f->group, sizeof f->group, opt_group ? opt_group : a.set.p2p_group);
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
        if (a.g.s != NULL && a.m->st.state == GM_FAILED) {
            /* the session gave up (refused, killed, unreachable): back to the form */
            gs_free(a.g.s);
            a.g.s = NULL;
            device_ready(&a);
        }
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
        }
    }

    /* remember the map and the form (never the password) */
    form_to_settings(&a);
    a.set.have_view = 1;
    a.set.lat = a.g.v.lat0;
    a.set.lon = a.g.v.lon0;
    a.set.range_nm = a.g.want_range > 0.0 ? a.g.want_range : gm_view_range_nm(&a.g.v);
    if (a.have_dir && gset_save(&a.set, a.dir) != 0)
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
}
