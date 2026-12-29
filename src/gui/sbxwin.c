/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window (sbxwin.h) as a process: GLFW window, the session with
 * the network, the launcher's files. What it shows is ui_sbx.c and the tabs.
 *
 * It runs like a map window (mapwin.c): one thread, a frame when something has
 * changed or moves, at most 60 a second, a network that never waits longer
 * than a few milliseconds. The session is an observer's. Without --link there
 * is no network and nothing is asked of one.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/keys.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "gui/app.h"
#include "gui/backend.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/sbxwin.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "gui/ui.h"
#include "text/gui.h"

#define FRAME_S (1.0 / 60.0)
#define NET_POLL_MS 15
#define IDLE_S 1.0
#define STATUS_S 1.0
#define AGAIN_S 5.0 /* a connection that failed for want of a server is tried again */

typedef struct {
    const gopts *o;
    gb *b;
    sbw *w;
    gm_model *m;
    gs *s;
    int net;            /* there is one */
    char network[65], link[512], title[128], label[V2_LABEL_MAX + 1], name[65];
    uint32_t cid;
    uint8_t dev[64];
    int have_dev, registered;
    char password[128]; /* until a login with it works */
    char status_path[1100], cmd_path[1100];
    double status_next, again_at;
    int again;
    gm_pace pace;
} sbxwin;

static void sink(void *ud, log_level lvl, const char *line)
{
    sbxwin *w = ud;
    (void)lvl;
    (void)app_log_line(w->o->quiet, line);
}

static long long clock_ms(void *ud)
{
    (void)ud;
    return (long long)(gb_time() * 1000.0);
}

static long long utc_s(void *ud)
{
    (void)ud;
    return (long long)time(NULL);
}

static void on_device(void *ud, int registered)
{
    static gset disk; /* large: not on the stack */
    sbxwin *w = ud;
    w->registered = registered;
    if (!w->o->have_dir)
        return;
    gset_defaults(&disk);
    if (gset_load(&disk, w->o->dir) != 0)
        return; /* unreadable: the launcher leaves it alone too */
    gset_set_device(&disk, w->network, w->cid, registered);
    if (gset_save(&disk, w->o->dir) != 0)
        log_msg(LOG_WARN, TE(gui_sweatbox_log_settings_not_saved), w->o->dir);
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    sbxwin *w = ud;
    sbw_event(w->w, c, ev);
}

static void connect_now(sbxwin *w)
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
    c.on_device = on_device;
    c.on_event = on_event;
    c.caps = V2_CAP_SWEATBOX;
    c.ud = w;
    err[0] = '\0';
    gm_reset_session(w->m);
    w->s = gs_new(&c, w->m, err, sizeof err);
    if (w->s == NULL) {
        w->m->st.state = GM_FAILED;
        app_copy(w->m->st.reason, sizeof w->m->st.reason, err[0] ? err : T(gui_sweatbox_start_no_connection));
        log_msg(LOG_ERROR, TE(gui_sweatbox_log_no_connection), w->m->st.reason);
    }
}

static void disconnect(sbxwin *w)
{
    sbw_link l;
    if (w->s == NULL)
        return;
    memset(&l, 0, sizeof l);
    l.net = SBW_FAILED;
    l.name = w->title;
    sbw_link_set(w->w, &l); /* before the client core it points to is gone */
    gs_free(w->s);
    w->s = NULL;
}

static void on_retry(void *ud)
{
    sbxwin *w = ud;
    w->again = 1;
}

static void tell(sbxwin *w)
{
    sbw_link l;
    memset(&l, 0, sizeof l);
    if (!w->net)
        l.net = SBW_NO_NET;
    else {
        l.net = w->s == NULL ? SBW_FAILED
                : w->m->st.state == GM_ONLINE ? SBW_ONLINE
                : w->m->st.state == GM_RECONNECTING ? SBW_LOST : SBW_CONNECTING;
        l.reason = w->m->st.reason;
        l.name = w->title[0] ? w->title : w->m->st.network;
        l.label = w->label;
        l.c = w->s != NULL ? gs_client(w->s) : NULL;
        l.net_ms = w->s != NULL ? gs_net_ms(w->s) : 0;
    }
    sbw_link_set(w->w, &l);
}

/* ---- the launcher's files (mapstat.h) ---- */

static void write_status(sbxwin *w)
{
    gms_status st;
    char text[GMS_MAX], dir[1100];
    int n;
    if (!w->status_path[0])
        return;
    memset(&st, 0, sizeof st);
    st.auth = w->m->st.state == GM_ONLINE || w->m->st.logins ? w->m->st.auth : -1;
    st.p2p_offered = -1;
    st.sweatbox = w->s != NULL ? w->m->st.sweatbox : -1;
    st.language_said = w->m->st.language_said;
    app_copy(st.language, sizeof st.language, w->m->st.language);
    st.state = w->s == NULL ? GMS_FAILED
               : w->m->st.state == GM_ONLINE ? GMS_ONLINE
               : w->m->st.state == GM_RECONNECTING ? GMS_RECONNECTING : GMS_CONNECTING;
    app_copy(st.label, sizeof st.label, w->label);
    st.traffic = (unsigned)sbxc_get(sbw_box(w->w))->nac;
    if (st.state != GMS_ONLINE)
        app_copy(st.reason, sizeof st.reason, w->m->st.reason);
    n = gms_format(&st, text, sizeof text);
    if (n < 0)
        return;
    if (gms_path_sbx(w->o->dir, w->network, w->cid, "", dir, sizeof dir) == 0)
        (void)plat_mkdir(dir);
    (void)keys_private_write(w->status_path, text, (size_t)n);
}

static int read_cmd(sbxwin *w)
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

static void read_password(sbxwin *w)
{
    size_t n;
    if (w->o->pw_env != NULL) {
        const char *pw = getenv(w->o->pw_env);
        if (pw != NULL)
            app_copy(w->password, sizeof w->password, pw);
    } else if (w->o->pw_stdin && fgets(w->password, (int)sizeof w->password, stdin) != NULL) {
        n = strlen(w->password);
        while (n > 0 && (w->password[n - 1] == '\n' || w->password[n - 1] == '\r'))
            w->password[--n] = '\0';
    }
}

/* A callsign for a window that was given none: SBX and the end of the account. */
static void own_label(sbxwin *w)
{
    gm_str s;
    if (w->label[0])
        return;
    gm_str_init(&s, w->label, sizeof w->label);
    gm_str_puts(&s, "SBX");
    gm_str_u64(&s, w->cid % 1000000u);
}

static int start(sbxwin *w)
{
    static gset set;
    const gopts *o = w->o;
    size_t k;
    if (o->link == NULL)
        return 0;
    w->net = 1;
    w->cid = (uint32_t)o->cid;
    app_copy(w->link, sizeof w->link, o->link);
    if (gset_network_of(w->link, w->network) != 0) {
        fprintf(stderr, "openfsd-client: %s\n", T(gui_sweatbox_start_bad_link));
        return 2;
    }
    read_password(w);
    gset_defaults(&set);
    if (o->have_dir) {
        if (gset_load(&set, o->dir) != 0)
            log_msg(LOG_WARN, TE(gui_sweatbox_log_settings_unreadable), o->dir);
        gset_migrate(&set);
        w->have_dev = gset_device_key(o->dir, w->dev) == 0;
        w->registered = w->have_dev && gset_device_registered(&set, w->network, w->cid);
        for (k = 0; k < set.nnet; k++)
            if (strcmp(set.net[k].link, w->link) == 0 && set.net[k].cid == w->cid) {
                app_copy(w->name, sizeof w->name, set.net[k].real_name);
                app_copy(w->title, sizeof w->title, set.net[k].title);
            }
        if (gms_path_sbx(o->dir, w->network, w->cid, ".json", w->status_path, sizeof w->status_path) != 0 ||
            gms_path_sbx(o->dir, w->network, w->cid, ".cmd", w->cmd_path, sizeof w->cmd_path) != 0)
            w->status_path[0] = w->cmd_path[0] = '\0';
    }
    if (o->label != NULL)
        app_copy(w->label, sizeof w->label, o->label);
    if (o->name != NULL)
        app_copy(w->name, sizeof w->name, o->name);
    if (o->title != NULL)
        app_copy(w->title, sizeof w->title, o->title);
    gw_upper(w->label);
    own_label(w);
    return 0;
}

static void fonts(sbxwin *w, gui_fonts *f)
{
    f->ui = gb_font(w->b, GB_FONT_UI);
    f->bold = gb_font(w->b, GB_FONT_BOLD);
    f->title = gb_font(w->b, GB_FONT_TITLE);
    f->small = gb_font(w->b, GB_FONT_SMALL);
    f->mono = gb_font(w->b, GB_FONT_MONO);
}

/* The size it had: "1360x860". */
static void size_of(const char *z, int *w, int *h)
{
    uint64_t a, b;
    const char *x = strchr(z, 'x');
    if (x != NULL && slice_to_u64(slice_make(z, (size_t)(x - z)), 10, &a) == 0 &&
        slice_to_u64(slice_cstr(x + 1), 10, &b) == 0 && a >= 640u && b >= 420u && a <= 8192u && b <= 8192u) {
        *w = (int)a;
        *h = (int)b;
    }
}

int sbxwin_run(const gopts *o)
{
    static sbxwin w;
    sbw_host h;
    gui_fonts f;
    struct nk_context *ctx;
    double last_draw = -1.0, next = -1.0;
    unsigned long long drawn = ~0ull, model = ~0ull;
    int followup = 2, pressed = 0, rc, i, ww = 1360, wh = 860;
    unsigned ev = 0;
    char err[160], conf[1100], title[200], titled[200];
    float fw, fh, scale;

    w.o = o;
    w.m = gm_new();
    if (w.m == NULL) {
        fprintf(stderr, "openfsd-client: %s\n", T(gui_sweatbox_start_no_memory));
        return 1;
    }
    log_set_sink(sink, &w);
    rc = start(&w);
    if (rc != 0)
        goto out;
    h.clock_ms = clock_ms;
    h.utc_s = utc_s;
    h.retry = on_retry;
    h.ud = &w;
    h.cid = w.cid;
    conf[0] = '\0';
    if (o->have_dir) {
        (void)plat_mkdir(o->dir);
        if (fl_join(o->dir, "sweatbox.conf", plat_is_windows(), conf, sizeof conf) != 0)
            conf[0] = '\0';
    }
    w.w = sbw_new(&h, conf);
    if (w.w == NULL) {
        fprintf(stderr, "openfsd-client: %s\n", T(gui_sweatbox_start_no_memory));
        rc = 1;
        goto out;
    }
    size_of(sbw_conf(w.w, "window"), &ww, &wh);
    if (o->win_w > 0) {
        ww = o->win_w;
        wh = o->win_h;
    }
    w.b = gb_open(T(gui_sweatbox_title), ww, wh, 900, 560, (float)o->scale, err, sizeof err);
    if (w.b == NULL) {
        fprintf(stderr, "openfsd-client: %s\n", err);
        if (o->exit_after <= 0.0)
            plat_alert(T(gui_common_program), CANNOT_OPEN);
        rc = 1;
        goto out;
    }
    ctx = gb_nk(w.b);
    gw_style(ctx);
    titled[0] = '\0';
    if (w.net)
        connect_now(&w);
    else
        sbw_go(w.w, strcmp(sbw_conf(w.w, "tab"), "scenario") == 0 ? SBW_SCENARIO : SBW_AIRPORT);
    if (o->tab >= 0)
        sbw_go(w.w, o->tab);
    tell(&w);
    for (i = 0; i < o->nfile; i++)
        sbw_open(w.w, o->file[i]);

    for (;;) {
        double now = gb_time(), until;
        int wait_ms, due, shoot;
        char path[FL_PATH];
        due = ev > 0 || followup > 0 || sbw_changes(w.w) != drawn || w.m->changes != model || (next >= 0.0 && now >= next);
        until = due ? last_draw + gm_pace_gap(&w.pace, FRAME_S) : next >= 0.0 ? next : now + IDLE_S;
        if (w.net && until > w.status_next)
            until = w.status_next;
        if (o->exit_after > 0.0 && until > o->exit_after)
            until = o->exit_after;
        wait_ms = until > now ? (int)((until - now) * 1000.0) : 0;
        if (w.s != NULL)
            wait_ms = gs_timeout_ms(w.s, wait_ms < NET_POLL_MS ? wait_ms : NET_POLL_MS);
        ev += gb_wait(w.b, wait_ms);
        if (w.s != NULL && gs_pump(w.s, 0) != 0) {
            disconnect(&w);
            gm_disconnected(w.m, T(gui_sweatbox_start_loop_failed));
        }
        now = gb_time();
        if (w.s != NULL && w.m->st.state == GM_ONLINE && w.password[0])
            crypto_wipe_mem(w.password, sizeof w.password); /* it worked: the device key is registered now */
        if (w.s != NULL && w.m->st.state == GM_FAILED)
            disconnect(&w);
        if (w.again) {
            w.again = 0;
            if (w.net && w.s == NULL && now >= w.again_at) {
                w.again_at = now + 1.0;
                connect_now(&w);
            }
        }
        tell(&w);
        sbw_poll(w.w);
        while (gb_dropped(w.b, path, sizeof path)) {
            gb_focus(w.b);
            sbw_drop(w.w, path);
        }
        if (gb_should_close(w.b)) {
            gb_keep_open(w.b);
            sbw_close(w.w);
        }
        if (w.net && now >= w.status_next) {
            int cmd = read_cmd(&w);
            w.status_next = now + STATUS_S;
            write_status(&w);
            if (cmd == GMS_CMD_SHOW) {
                gb_focus(w.b);
                followup = 2;
            } else if (cmd == GMS_CMD_CLOSE) {
                gb_focus(w.b);
                sbw_close(w.w);
            }
        }
        if (sbw_closed(w.w))
            break;
        if (o->press != NULL && !pressed && now >= o->exit_after / 2.0) {
            pressed = 1;
            gb_press(w.b, o->press);
            followup = 2;
        }
        shoot = o->exit_after > 0.0 && now >= o->exit_after;
        due = ev > 0 || followup > 0 || sbw_changes(w.w) != drawn || w.m->changes != model || (next >= 0.0 && now >= next);
        if (shoot || (due && now - last_draw >= gm_pace_gap(&w.pace, FRAME_S)) || now - last_draw >= IDLE_S) {
            buf shot;
            int chord, mods;
            if (w.s != NULL)
                gs_frame(w.s, NULL); /* the aircraft come with the session, not from the traffic in view */
            gb_input_end(w.b);
            chord = gb_chord(w.b, &mods);
            fonts(&w, &f);
            gb_size(w.b, &fw, &fh, &scale);
            drawn = sbw_changes(w.w);
            model = w.m->changes;
            sbw_draw(w.w, ctx, &f, fw, fh, scale, now, chord, mods);
            sbw_title(w.w, title, sizeof title);
            if (strcmp(title, titled) != 0) {
                app_copy(titled, sizeof titled, title);
                gb_set_title(w.b, title);
            }
            buf_init(&shot, 256u * 1024u * 1024u);
            if (gb_render(w.b, shoot && o->shot ? &shot : NULL) != 0 && shoot && o->shot)
                rc = 1;
            if (shoot && o->shot && (rc != 0 || shot.err || app_write_file(o->shot, &shot) != 0)) {
                log_msg(LOG_ERROR, TE(gui_sweatbox_log_shot_not_written), o->shot);
                rc = 1;
            }
            buf_free(&shot);
            last_draw = now;
            followup = ev > 0 ? 2 : followup > 0 ? followup - 1 : 0;
            ev = 0;
            if (gb_soft_s(w.b) > 0.0)
                gm_pace_add(&w.pace, gb_soft_s(w.b));
            next = sbw_next(w.w, now);
            if (shoot)
                break;
        }
    }
    gb_size(w.b, &fw, &fh, NULL);
    if (o->win_w <= 0) {
        gm_str s;
        gm_str_init(&s, title, sizeof title);
        gm_str_u64(&s, (uint64_t)fw);
        gm_str_putc(&s, 'x');
        gm_str_u64(&s, (uint64_t)fh);
        sbw_conf_set(w.w, "window", title);
    }
    disconnect(&w);
    if (w.status_path[0])
        (void)plat_remove(w.status_path);
out:
    sbw_free(w.w);
    if (w.b != NULL)
        gb_close(w.b);
    log_set_sink(NULL, NULL);
    gm_free(w.m);
    crypto_wipe_mem(w.dev, sizeof w.dev);
    crypto_wipe_mem(w.password, sizeof w.password);
    return rc;
}
