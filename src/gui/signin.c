/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client --sign-in (app.h): does this account work on this network?
 *
 * The launcher starts it when the user signs in, so that a wrong password
 * is known there and not once a client is open. It connects as an observer,
 * registers this computer's device key when it had to use the password (map
 * windows sign in with that from then on), logs off and ends: exit code 0,
 * SIGNIN_REFUSED, or SIGNIN_UNREACHABLE when no server answered about the
 * account, and the reason in DIR/run/signin.json, a status as map windows
 * write them (mapstat.h). No window; the password comes on standard input.
 *
 * openfsd-client --look: what does this network's server call itself, now?
 * It connects, does not log in, and leaves what the server says of itself
 * before any login in DIR/run/look.json. The launcher starts it beside a
 * client that signs in with an account known to work, which tells the
 * launcher nothing about the server.
 */
#include <stdio.h>
#include <string.h>

#include "app/keys.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "gui/app.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "net/loop.h"
#include "text/gui.h"

#define TIMEOUT_MS 15000 /* to come online */
#define KEY_MS 2000      /* then, for the device key's registration */
#define PUMP_MS 50

typedef struct {
    const gopts *o;
    char network[65];
    int key_done; /* the server answered about the device key */
    int code;     /* V2_EC_* it refused the login with, 0 none */
    int wrong;    /* the CID or the password is not right */
} signin;

static void sink(void *ud, log_level lvl, const char *line)
{
    const signin *w = ud;
    (void)lvl;
    (void)app_log_line(w->o->quiet, line);
}

static void on_device(void *ud, int registered)
{
    static gset disk; /* large: not on the stack */
    signin *w = ud;
    w->key_done = registered;
    gset_defaults(&disk);
    if (gset_load(&disk, w->o->dir) != 0)
        return;
    gset_set_device(&disk, w->network, (uint32_t)w->o->cid, registered);
    (void)gset_save(&disk, w->o->dir);
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    signin *w = ud;
    (void)c;
    if (ev->type == V2C_EV_LOGIN_FAILED)
        w->code = ev->code;
}

/* m: what the server said, NULL when it said nothing. */
static void result(const signin *w, const char *leaf, int state, const char *reason, const gm_model *m)
{
    gms_status st;
    char text[GMS_MAX], path[1100];
    gm_str s;
    int n;
    memset(&st, 0, sizeof st);
    st.state = state;
    st.auth = -1;
    st.p2p_offered = m != NULL ? m->st.p2p_offered : -1;
    st.sweatbox = m != NULL ? m->st.sweatbox : -1;
    if (m != NULL) {
        app_copy(st.network, sizeof st.network, m->st.network);
        st.language_said = m->st.language_said;
        app_copy(st.language, sizeof st.language, m->st.language);
    }
    st.wrong_password = w->wrong;
    app_copy(st.reason, sizeof st.reason, reason);
    n = gms_format(&st, text, sizeof text);
    gm_str_init(&s, path, sizeof path);
    gm_str_puts(&s, w->o->dir);
    gm_str_puts(&s, PLAT_SEP "run");
    (void)plat_mkdir(path);
    gm_str_puts(&s, PLAT_SEP);
    gm_str_puts(&s, leaf);
    if (n > 0 && s.n + 1u < sizeof path)
        (void)keys_private_write(path, text, (size_t)n);
}

int signin_run(const gopts *o)
{
    static signin w;
    static gset set;
    gs_config c;
    gm_model *m;
    gs *s;
    uint8_t dev[64];
    char pw[128], err[160], label[V2_LABEL_MAX + 1];
    gm_str l;
    int have_dev, ok = 0, refused = 0;
    long long t0;

    w.o = o;
    log_set_sink(sink, &w);
    pw[0] = err[0] = '\0';
    if (o->pw_stdin && fgets(pw, (int)sizeof pw, stdin) != NULL)
        pw[strcspn(pw, "\r\n")] = '\0';
    if (!o->have_dir || gset_network_of(o->link, w.network) != 0 || (m = gm_new()) == NULL) {
        crypto_wipe_mem(pw, sizeof pw);
        return 2;
    }
    gset_defaults(&set);
    (void)gset_load(&set, o->dir);
    have_dev = gset_device_key(o->dir, dev) == 0;
    /* its own callsign, so that it never meets the account's own ones */
    gm_str_init(&l, label, sizeof label);
    gm_str_puts(&l, "S");
    gm_str_u64(&l, o->cid % 1000000000u);
    if (l.n < 2u)
        gm_str_putc(&l, '_');

    gs_config_defaults(&c);
    c.link = o->link;
    c.cid = (uint32_t)o->cid;
    c.password = pw[0] ? pw : NULL;
    c.label = label;
    c.real_name = o->name != NULL ? o->name : "";
    c.device_secret = have_dev ? dev : NULL;
    c.device_name = "openfsd-client";
    c.device_login = have_dev && !pw[0] && gset_device_registered(&set, w.network, c.cid);
    c.p2p_mode = V2_P2P_OFF;
    c.on_device = on_device;
    c.on_event = on_event;
    c.ud = &w;
    s = gs_new(&c, m, err, sizeof err);
    crypto_wipe_mem(pw, sizeof pw);
    t0 = loop_now_ms();
    while (s != NULL && loop_now_ms() - t0 < TIMEOUT_MS) {
        if (gs_pump(s, PUMP_MS) != 0)
            break;
        if (m->st.state == GM_ONLINE) {
            if (!ok) {
                ok = 1;
                t0 = loop_now_ms();
            }
            if (c.password == NULL || !have_dev || w.key_done || loop_now_ms() - t0 > KEY_MS)
                break;
        } else if (m->st.state == GM_FAILED) {
            break;
        }
    }
    refused = !ok && m->st.refused;
    w.wrong = refused && w.code == V2_EC_AUTH_FAILED && !m->st.need_password;
    if (ok)
        result(&w, "signin.json", GMS_ONLINE, "", m);
    else
        result(&w, "signin.json", GMS_FAILED,
               s == NULL                                     ? err
               : m->st.state == GM_FAILED && m->st.reason[0] ? m->st.reason
                                                             : T(gui_session_no_answer),
               NULL);
    if (s != NULL)
        gs_free(s);
    gm_free(m);
    crypto_wipe_mem(dev, sizeof dev);
    log_set_sink(NULL, NULL);
    return ok ? 0 : refused ? SIGNIN_REFUSED : SIGNIN_UNREACHABLE;
}

int look_run(const gopts *o)
{
    static signin w;
    gs_config c;
    gm_model *m;
    gs *s;
    char err[160];
    int ok = 0;
    long long t0;
    w.o = o;
    log_set_sink(sink, &w);
    if (!o->have_dir || (m = gm_new()) == NULL)
        return 2;
    gs_config_defaults(&c);
    c.link = o->link;
    c.look = 1;
    c.cid = 1; /* neither is sent */
    c.label = "LOOK";
    s = gs_new(&c, m, err, sizeof err);
    t0 = loop_now_ms();
    while (s != NULL && !ok && loop_now_ms() - t0 < TIMEOUT_MS && gs_pump(s, PUMP_MS) == 0)
        ok = gs_looked(s);
    if (ok)
        result(&w, "look.json", GMS_ONLINE, "", m);
    if (s != NULL)
        gs_free(s);
    gm_free(m);
    log_set_sink(NULL, NULL);
    return ok ? 0 : SIGNIN_UNREACHABLE;
}
