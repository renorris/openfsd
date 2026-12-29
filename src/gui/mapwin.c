/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A map window (app.h): one session on one network, as its own process.
 *
 * One thread: each pass waits for window events (GLFW) for at most a few
 * milliseconds, runs the network loop without blocking (gs_pump), and draws
 * a frame only when something changed: input, a model change, or motion
 * on the map (gm_anim_interval_ms), at most 60 times a second. With
 * nothing moving it draws once a second (the footer's numbers).
 *
 * It tells the launcher how it is through its status file every second and
 * takes the launcher's commands from its command file (mapstat.h). The
 * settings file is the launcher's: a map changes only its own lines in it
 * (the device key's registrations and the map's view), each time reading
 * the file afresh, changing those lines and writing it back.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "gui/app.h"
#include "gui/backend.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "gui/ui.h"
#include "text/gui.h"

#define FRAME_S (1.0 / 60.0)
#define NET_POLL_MS 15 /* the longest a datagram waits before the loop reads it */
#define IDLE_S 1.0     /* redraw at least this often while connected */
#define STATUS_S 1.0   /* the status file's period */

typedef struct {
    const gopts *o;
    gm_model *m;
    gui_map g;
    gb *b;
    uint8_t dev[64];
    int have_dev;
    char network[65];
    uint32_t cid;
    char link[512];
    char label[V2_LABEL_MAX + 1];
    char titled[200];        /* the window's title */
    char name[65];
    char password[128]; /* until a login with it works */
    char status_path[1100], cmd_path[1100];
    double status_next;
    gm_pace pace;       /* without a graphics driver */
    int registered;     /* the settings say the device key is registered here */
} mapwin;

static void sink(void *ud, log_level lvl, const char *line)
{
    mapwin *w = ud;
    const char *t = app_log_line(w->o->quiet, line);
    if (w->m != NULL)
        gm_log(w->m, 0, lvl >= LOG_ERROR ? 2 : lvl == LOG_WARN ? 1 : 0, t);
}

/* Change the map's own lines in the settings file: read it, change, write. */
static void settings_update(mapwin *w, int device, int registered, int view)
{
    static gset disk; /* large: not on the stack */
    if (!w->o->have_dir)
        return;
    gset_defaults(&disk);
    if (gset_load(&disk, w->o->dir) != 0)
        return; /* unreadable: the launcher leaves it alone too */
    if (device)
        gset_set_device(&disk, w->network, w->cid, registered);
    if (view) {
        disk.have_view = 1;
        disk.lat = w->g.v.lat0;
        disk.lon = w->g.v.lon0;
        disk.range_nm = w->g.want_range > 0.0 ? w->g.want_range : gm_view_range_nm(&w->g.v);
    }
    if (gset_save(&disk, w->o->dir) != 0)
        log_msg(LOG_WARN, TE(gui_log_cannot_save_settings), w->o->dir);
}

static void on_device(void *ud, int registered)
{
    mapwin *w = ud;
    w->registered = registered;
    settings_update(w, 1, registered, 0);
}

static void connect_now(mapwin *w)
{
    gs_config c;
    char err[160];
    gs_config_defaults(&c);
    c.link = w->link;
    c.cid = w->cid;
    c.password = w->password[0] ? w->password : NULL;
    c.label = w->label;
    c.real_name = w->name;
    c.device_secret = w->have_dev ? w->dev : NULL;
    c.device_name = "openfsd-client";
    c.device_login = w->registered && c.password == NULL;
    c.p2p_mode = (uint8_t)w->g.p2p;
    c.p2p_group = w->g.group;
    c.on_device = on_device;
    c.ud = w;
    err[0] = '\0';
    gm_reset_session(w->m);
    w->g.s = gs_new(&c, w->m, err, sizeof err);
    if (w->g.s == NULL) {
        w->m->st.state = GM_FAILED;
        app_copy(w->m->st.reason, sizeof w->m->st.reason, err[0] ? err : T(gui_session_cannot_connect));
        log_msg(LOG_ERROR, "client: %s", w->m->st.reason);
    }
}

/* ---- the launcher's files (mapstat.h) ---------------------------------------------------- */

static void write_status(mapwin *w, int closing)
{
    gms_status st;
    char text[GMS_MAX], dir[1100];
    int n;
    if (!w->status_path[0])
        return;
    memset(&st, 0, sizeof st);
    st.auth = -1;
    st.p2p_offered = w->g.s != NULL ? w->m->st.p2p_offered : -1;
    st.sweatbox = w->g.s != NULL ? w->m->st.sweatbox : -1;
    if (w->g.s != NULL)
        app_copy(st.network, sizeof st.network, w->m->st.network);
    st.language_said = w->m->st.language_said;
    app_copy(st.language, sizeof st.language, w->m->st.language);
    if (closing)
        st.state = GMS_CLOSED;
    else if (w->g.slow)
        st.state = GMS_SLOW;
    else if (w->g.s == NULL)
        st.state = GMS_FAILED;
    else
        st.state = w->m->st.state == GM_ONLINE         ? GMS_ONLINE
                   : w->m->st.state == GM_RECONNECTING ? GMS_RECONNECTING
                   : w->m->st.state == GM_FAILED       ? GMS_FAILED
                                                       : GMS_CONNECTING;
    app_copy(st.label, sizeof st.label, w->m->st.label[0] ? w->m->st.label : w->label);
    if (w->m->st.state == GM_ONLINE || w->m->st.logins)
        st.auth = w->m->st.auth;
    st.traffic = (unsigned)w->m->ntr;
    st.draw_ms = (unsigned)(w->pace.avg * 1000.0 + (w->pace.n > 0 ? 1.0 : 0.0));
    if (st.state != GMS_ONLINE && st.state != GMS_SLOW)
        app_copy(st.reason, sizeof st.reason, w->m->st.reason);
    n = gms_format(&st, text, sizeof text);
    if (n < 0)
        return;
    if (gms_path(w->o->dir, w->network, w->cid, "", dir, sizeof dir) == 0)
        (void)plat_mkdir(dir);
    (void)keys_private_write(w->status_path, text, (size_t)n);
}

/* The launcher's command, if it left one: GMS_CMD_*. */
static int read_cmd(mapwin *w)
{
    char text[64];
    size_t n;
    FILE *f;
    if (!w->cmd_path[0] || !plat_exists(w->cmd_path, NULL))
        return GMS_CMD_NONE;
    f = plat_fopen(w->cmd_path, "rb");
    if (f == NULL)
        return GMS_CMD_NONE;
    n = fread(text, 1, sizeof text, f);
    fclose(f);
    (void)plat_remove(w->cmd_path);
    return gms_cmd_parse(text, n);
}

/* ---- the password ------------------------------------------------------------------------ */

static void read_password(mapwin *w)
{
    if (w->o->pw_env != NULL) {
        const char *pw = getenv(w->o->pw_env);
        if (pw != NULL)
            app_copy(w->password, sizeof w->password, pw);
    } else if (w->o->pw_stdin) {
        /* the launcher writes it and a newline, then closes the pipe */
        if (fgets(w->password, (int)sizeof w->password, stdin) != NULL) {
            size_t n = strlen(w->password);
            while (n > 0 && (w->password[n - 1] == '\n' || w->password[n - 1] == '\r'))
                w->password[--n] = '\0';
        } else {
            w->password[0] = '\0';
        }
    }
}

/* macOS: a clicked join link came to this window (the app has several
 * processes): it is for the launcher, which starts if it does not run. */
static void on_url(void *ud, const char *url)
{
    const mapwin *w = ud;
    char self[1100];
    greq r;
    memset(&r, 0, sizeof r);
    r.kind = GREQ_JOIN;
    if (greq_link(url, r.link) != 0 || !w->o->have_dir)
        return;
    if (plat_self_path(self, sizeof self) == 0) {
        const char *argv[] = {self, "--config", w->o->dir, "--url", r.link, NULL};
        (void)plat_detach(argv); /* it hands the link on if one runs */
    }
}

/* The callsign and the network are known before it is connected; the server may give another callsign. */
static void window_title(mapwin *w)
{
    char z[sizeof w->titled];
    gm_map_title(z, sizeof z, w->m->st.label[0] ? w->m->st.label : w->label, w->g.net_title[0] ? w->g.net_title : w->m->st.server);
    if (strcmp(z, w->titled) == 0)
        return;
    app_copy(w->titled, sizeof w->titled, z);
    gb_set_title(w->b, z);
}

static void fonts(mapwin *w)
{
    w->g.f.ui = gb_font(w->b, GB_FONT_UI);
    w->g.f.bold = gb_font(w->b, GB_FONT_BOLD);
    w->g.f.title = gb_font(w->b, GB_FONT_TITLE);
    w->g.f.small = gb_font(w->b, GB_FONT_SMALL);
    w->g.f.mono = gb_font(w->b, GB_FONT_MONO);
}

int mapwin_run(const gopts *o)
{
    static mapwin w;
    static gset set;
    struct nk_context *ctx;
    double last_draw = -1.0, next_anim = -1.0;
    unsigned long long drawn = ~0ull;
    int followup = 2, rc = 0;
    unsigned ev = 0; /* input since the last frame */
    const char *opt_select = o->select;
    char err[160];

    w.o = o;
    w.cid = (uint32_t)o->cid;
    app_copy(w.link, sizeof w.link, o->link);
    if (gset_network_of(w.link, w.network) != 0) {
        app_complain("%s", T(gui_cli_bad_link));
        return 2;
    }
    w.m = gm_new();
    if (w.m == NULL) {
        app_complain("%s", T(gui_cli_no_memory));
        return 1;
    }
    gui_map_init(&w.g, w.m);
    log_set_sink(sink, &w);
    read_password(&w);

    /* what the launcher saved: the view, the device key's registrations, and this
       network's callsign and name when the command line has none */
    gset_defaults(&set);
    if (o->have_dir) {
        size_t k;
        if (gset_load(&set, o->dir) != 0)
            log_msg(LOG_WARN, TE(gui_log_cannot_read_settings), o->dir);
        gset_migrate(&set);
        w.have_dev = gset_device_key(o->dir, w.dev) == 0;
        if (!w.have_dev)
            log_msg(LOG_WARN, TE(gui_log_no_device_key), o->dir);
        w.registered = w.have_dev && gset_device_registered(&set, w.network, w.cid);
        for (k = 0; k < set.nnet; k++)
            if (strcmp(set.net[k].link, w.link) == 0 && set.net[k].cid == w.cid) {
                app_copy(w.label, sizeof w.label, set.net[k].label);
                app_copy(w.name, sizeof w.name, set.net[k].real_name);
                app_copy(w.g.net_title, sizeof w.g.net_title, set.net[k].title);
                w.g.p2p = set.net[k].p2p;
                app_copy(w.g.group, sizeof w.g.group, set.net[k].p2p_group);
            }
        if (gms_path(o->dir, w.network, w.cid, ".json", w.status_path, sizeof w.status_path) != 0 ||
            gms_path(o->dir, w.network, w.cid, ".cmd", w.cmd_path, sizeof w.cmd_path) != 0)
            w.status_path[0] = w.cmd_path[0] = '\0';
    }
    if (o->label != NULL)
        app_copy(w.label, sizeof w.label, o->label);
    if (o->name != NULL)
        app_copy(w.name, sizeof w.name, o->name);
    if (o->title != NULL)
        app_copy(w.g.net_title, sizeof w.g.net_title, o->title);
    if (o->p2p >= 0)
        w.g.p2p = o->p2p;
    if (o->group != NULL)
        app_copy(w.g.group, sizeof w.g.group, o->group);
    gw_upper(w.label);
    if (w.label[0] == '\0') {
        app_complain("%s", T(gui_cli_map_needs_callsign));
        rc = 2;
        goto out_ui;
    }

    plat_on_url(on_url, &w);
    w.b = gb_open(T(gui_common_program), o->win_w > 0 ? o->win_w : 1280, o->win_h > 0 ? o->win_h : 800, 800, 520,
                  (float)o->scale, err, sizeof err);
    if (w.b == NULL) {
        app_complain("%s", err);
        if (o->exit_after <= 0.0)
            plat_alert(T(gui_common_program), CANNOT_OPEN);
        rc = 1;
        goto out_ui;
    }
    ctx = gb_nk(w.b);
    gw_style(ctx);
    window_title(&w);
    w.g.want_range = 60.0;
    if (set.have_view) {
        w.g.v.lat0 = set.lat;
        w.g.v.lon0 = set.lon;
        w.g.want_range = set.range_nm;
    }
    if (o->have_center) {
        w.g.v.lat0 = o->lat;
        w.g.v.lon0 = o->lon;
    }
    if (o->have_range)
        w.g.want_range = o->range;
    if (o->tune != NULL) {
        uint32_t khz;
        if (gm_parse_freq(o->tune, &khz) == 0)
            gm_chat_open(w.m, gm_chat_channel(w.m, GM_CH_FREQ, 0, khz));
    }
    connect_now(&w);
    write_status(&w, 0);

    for (;;) {
        double now = gb_time(), until;
        int wait_ms, due, shoot;
        window_title(&w);
        /* sleep until the next reason to draw, input, or the network's turn */
        due = ev > 0 || followup > 0 || w.m->changes != drawn || (next_anim >= 0.0 && now >= next_anim);
        until = due ? last_draw + gm_pace_gap(&w.pace, FRAME_S) : (next_anim >= 0.0 ? next_anim : now + 1.0);
        if (until > w.status_next)
            until = w.status_next;
        if (o->exit_after > 0.0 && until > o->exit_after)
            until = o->exit_after;
        wait_ms = (int)((until - now) * 1000.0);
        if (wait_ms < 0)
            wait_ms = 0;
        if (w.g.s != NULL)
            wait_ms = gs_timeout_ms(w.g.s, wait_ms < NET_POLL_MS ? wait_ms : NET_POLL_MS);
        ev = gb_wait(w.b, wait_ms);
        if (w.g.s != NULL && gs_pump(w.g.s, 0) != 0) {
            gs_free(w.g.s);
            w.g.s = NULL;
            gm_disconnected(w.m, T(gui_session_loop_failed));
            log_msg(LOG_ERROR, TE(gui_log_loop_failed));
        }
        if (gb_should_close(w.b))
            break;
        if (w.g.s != NULL && w.m->st.state == GM_ONLINE && w.password[0])
            crypto_wipe_mem(w.password, sizeof w.password); /* it worked: the device key is registered now */
        if (w.g.s != NULL && w.m->st.state == GM_FAILED) {
            /* the session gave up (refused, killed, unreachable): the card offers another try */
            gs_free(w.g.s);
            w.g.s = NULL;
            followup = 2;
        }
        now = gb_time();
        if (now >= w.status_next) {
            int cmd = read_cmd(&w);
            w.status_next = now + STATUS_S;
            write_status(&w, 0);
            if (cmd == GMS_CMD_SHOW) {
                gb_focus(w.b);
                followup = 2;
            } else if (cmd == GMS_CMD_CLOSE) {
                break;
            }
        }
        shoot = o->exit_after > 0.0 && now >= o->exit_after;
        due = ev > 0 || followup > 0 || w.m->changes != drawn || (next_anim >= 0.0 && now >= next_anim);
        if (shoot || (due && now - last_draw >= gm_pace_gap(&w.pace, FRAME_S))) {
            float fw, fh;
            buf shot;
            int anim;
            if (opt_select != NULL && w.g.s != NULL) {
                size_t k;
                for (k = 0; k < w.m->ntr; k++)
                    if (strcmp(w.m->tr[k].label, opt_select) == 0 && w.m->tr[k].have_pose) {
                        gui_map_select(&w.g, w.m->tr[k].session);
                        opt_select = NULL;
                        break;
                    }
            }
            if (w.g.s != NULL)
                gs_frame(w.g.s, &w.g.v);
            gb_input_end(w.b);
            fonts(&w);
            gb_size(w.b, &fw, &fh, NULL);
            gui_map_draw(&w.g, ctx, fw, fh);
            drawn = w.m->changes;
            buf_init(&shot, 256u * 1024u * 1024u);
            if (gb_render(w.b, shoot && o->shot ? &shot : NULL) != 0 && shoot && o->shot)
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
            followup = ev > 0 ? 2 : followup > 0 ? followup - 1 : 0;
            ev = 0;
            if (gb_soft_s(w.b) > 0.0 && !w.g.slow) {
                gm_pace_add(&w.pace, gb_soft_s(w.b));
                if (gm_pace_slow(&w.pace)) { /* say so, and leave the network */
                    log_msg(LOG_WARN, TE(gui_log_no_driver), (int)(w.pace.avg * 1000.0));
                    w.g.slow = 1;
                    if (w.g.s != NULL) {
                        gs_free(w.g.s);
                        w.g.s = NULL;
                    }
                    gm_reset_session(w.m);
                    w.status_next = 0.0;
                    followup = 2;
                }
            }
            anim = gm_anim_interval_ms(w.m, &w.g.v);
            if (anim < 0 && w.g.s != NULL)
                anim = (int)(IDLE_S * 1000.0);
            next_anim = anim >= 0 ? now + (double)anim / 1000.0 : -1.0;
            if (shoot)
                break;
            if (w.g.request == GUI_MREQ_RETRY) {
                w.g.request = GUI_MREQ_NONE;
                if (w.g.s == NULL)
                    connect_now(&w);
                followup = 2;
            } else if (w.g.request == GUI_MREQ_CLOSE) {
                break;
            }
        }
    }

    /* remember where the map looked */
    settings_update(&w, 0, 0, 1);
    if (w.g.s != NULL) {
        gs_free(w.g.s);
        w.g.s = NULL;
    }
    if (w.status_path[0])
        (void)plat_remove(w.status_path);
    gb_close(w.b);
out_ui:
    gui_map_free(&w.g);
    log_set_sink(NULL, NULL);
    gm_free(w.m);
    crypto_wipe_mem(w.dev, sizeof w.dev);
    crypto_wipe_mem(w.password, sizeof w.password);
    return rc;
}
