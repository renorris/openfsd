/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's session (see session.h). */
#include "gui/session.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "gui/lang.h"
#include "text/gui.h"
#include "transport/driver.h"

/* How often the observer's position goes to the client core's filter, and
 * the least time between two scope (ATC_CONFIG) changes. */
#define OWN_EVERY_US 200000u
#define SCOPE_EVERY_US 2000000u
#define SCOPE_MIN_NM 5u
#define SCOPE_MAX_NM 1500u

struct gs {
    gs_config cfg;
    gm_model *m;
    loop *l;
    int own_loop;
    v2c *c;
    uint8_t dev[64];
    char dev_name[33];
    int have_dev;
    int have_password;
    int device_refused_nopw; /* stop: the key was refused and there is no password */
    char label[V2_LABEL_MAX + 1];
    /* the observer */
    uint64_t own_at;
    int scope_sent;
    uint32_t scope_nm;
    uint64_t scope_at;
};

void gs_config_defaults(gs_config *c)
{
    memset(c, 0, sizeof *c);
    c->role = V2_ROLE_OBSERVER;
    c->rating = 1;
    c->p2p_mode = V2_P2P_OFF;
}

loop *gs_loop(gs *s) { return s->l; }
v2c *gs_client(gs *s) { return s->c; }
int gs_online(const gs *s) { return s->c != NULL && v2c_online(s->c); }

/* What the server said of itself, before the login: into the model. */
static void server_said(gs *s)
{
    const char *z = v2c_network_name(s->c);
    s->m->st.p2p_offered = v2c_p2p_offered(s->c);
    s->m->st.sweatbox = s->m->st.p2p_offered < 0 ? -1 : (v2c_server_caps(s->c) & V2_CAP_SWEATBOX) != 0;
    memcpy(s->m->st.network, z, strlen(z) + 1u);
}

int gs_looked(gs *s)
{
    if (s->c == NULL || v2c_p2p_offered(s->c) < 0)
        return 0;
    server_said(s);
    return 1;
}
uint32_t gs_net_ms(const gs *s) { return v2c_network_ms(s->c, tp_driver_now()); }

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    gs *s = ud;
    uint32_t t = v2c_network_ms(c, tp_driver_now());
    switch (ev->type) {
    case V2C_EV_ONLINE:
        server_said(s);
        s->scope_sent = 0; /* a new session (or resumed): send the scope again */
        s->own_at = 0;
        break;
    case V2C_EV_DEVICE_REFUSED:
        /* The server no longer knows the key: the password on the next
         * connection, and the key is registered again. */
        if (s->cfg.on_device)
            s->cfg.on_device(s->cfg.ud, 0);
        if (s->have_dev)
            v2c_set_device(c, s->dev, s->dev_name, 0, 1);
        break;
    case V2C_EV_LOGIN_FAILED:
        if (s->cfg.device_login && !s->have_password && ev->code == V2_EC_AUTH_FAILED) {
            s->device_refused_nopw = 1;
            if (s->cfg.on_device)
                s->cfg.on_device(s->cfg.ud, 0);
        }
        break;
    case V2C_EV_LANGUAGE:
        s->m->st.language_said = 1;
        text_snprintf(s->m->st.language, sizeof s->m->st.language, "%s", v2c_account_language(c));
        glang_account(s->m->st.language);
        break;
    case V2C_EV_MESSAGE:
        if (ev->msg != NULL && ev->msg->type == V2_MSG_DEVICE_KEY_RESULT && s->cfg.on_device != NULL &&
            ev->msg->u.device_key_result.result == V2_EC_OK)
            s->cfg.on_device(s->cfg.ud, 1);
        break;
    default: break;
    }
    gm_on_event(s->m, ev, t);
    if (s->cfg.on_event != NULL)
        s->cfg.on_event(s->cfg.ud, c, ev);
    if (ev->type == V2C_EV_LOGIN_FAILED && s->device_refused_nopw) {
        s->m->st.need_password = 1;
        text_snprintf(s->m->st.reason, sizeof s->m->st.reason, "%s", T(gui_session_device_unknown));
    }
}

#define WHY(key) text_snprintf(err, err_cap, "%s", T(key))

gs *gs_new(const gs_config *cfg, gm_model *m, char *err, size_t err_cap)
{
    gs *s;
    v2c_config vc;
    joinlink jl;
    gm_str srv;
    char server[80];
    if (err_cap > 0)
        err[0] = '\0';
    if (cfg->link == NULL || joinlink_parse(slice_cstr(cfg->link), &jl) != 0) {
        WHY(gui_session_bad_link);
        return NULL;
    }
    if (cfg->cid < 1u || cfg->cid > 0x7fffffffu) {
        WHY(gui_session_no_cid);
        return NULL;
    }
    if (cfg->label == NULL || !v2_label_valid(slice_cstr(cfg->label))) {
        WHY(gui_session_bad_callsign);
        return NULL;
    }
    if (!cfg->look && (cfg->password == NULL || cfg->password[0] == '\0') &&
        !(cfg->device_login && cfg->device_secret)) {
        WHY(gui_session_no_password);
        return NULL;
    }
    s = calloc(1, sizeof *s);
    if (s == NULL) {
        WHY(gui_session_no_memory);
        return NULL;
    }
    s->cfg = *cfg;
    s->cfg.password = NULL; /* the client core keeps its own copy */
    s->cfg.link = s->cfg.label = s->cfg.real_name = s->cfg.device_name = s->cfg.p2p_group = NULL;
    s->cfg.device_secret = NULL;
    s->m = m;
    s->have_password = cfg->password != NULL && cfg->password[0] != '\0';
    memcpy(s->label, cfg->label, strlen(cfg->label) + 1u);
    if (cfg->device_secret != NULL) {
        gm_str dn;
        memcpy(s->dev, cfg->device_secret, sizeof s->dev);
        gm_str_init(&dn, s->dev_name, sizeof s->dev_name);
        gm_str_puts(&dn, cfg->device_name ? cfg->device_name : "openfsd client");
        s->have_dev = 1;
    }
    v2c_config_defaults(&vc);
    if (v2c_config_link(&vc, cfg->link) != 0) {
        WHY(gui_session_no_host);
        gs_free(s);
        return NULL;
    }
    vc.look = cfg->look;
    vc.role = cfg->role ? cfg->role : V2_ROLE_OBSERVER;
    vc.cid = cfg->cid;
    vc.auth = V2_AUTH_PASSWORD;
    vc.secret = s->have_password ? cfg->password : NULL;
    vc.label = s->label;
    vc.real_name = cfg->real_name ? cfg->real_name : "";
    vc.rating = cfg->rating ? cfg->rating : 1;
    vc.client_name = "openfsd-client";
    vc.client_version = 1;
    vc.language = glang_tag(&vc.language_chosen);
    if (s->have_dev) {
        vc.device_secret = s->dev;
        vc.device_name = s->dev_name;
        vc.device_login = cfg->device_login;
        vc.device_register = !cfg->device_login && s->have_password;
    }
    vc.p2p_mode = cfg->p2p_mode;
    vc.p2p_group = cfg->p2p_group;
    if (cfg->caps)
        vc.caps = V2C_CAPS | cfg->caps;
    vc.on_event = on_event;
    vc.ud = s;
    if (cfg->l != NULL) {
        s->l = cfg->l;
    } else {
        s->l = loop_new();
        s->own_loop = 1;
    }
    if (s->l == NULL) {
        WHY(gui_session_no_loop);
        gs_free(s);
        return NULL;
    }
    s->c = v2c_new(&vc, tp_driver_now());
    if (s->c == NULL || v2c_attach(s->c, s->l) != 0) {
        WHY(gui_session_no_socket);
        gs_free(s);
        return NULL;
    }
    gm_str_init(&srv, server, sizeof server);
    if (strchr(jl.host, ':') != NULL) {
        gm_str_putc(&srv, '[');
        gm_str_puts(&srv, jl.host);
        gm_str_putc(&srv, ']');
    } else {
        gm_str_puts(&srv, jl.host);
    }
    if (jl.port != 0) {
        gm_str_putc(&srv, ':');
        gm_str_u64(&srv, jl.port);
    }
    gm_connecting(m, server, s->label);
    m->st.p2p_mode = cfg->p2p_mode;
    m->st.p2p_offered = m->st.sweatbox = -1;
    m->st.network[0] = '\0';
    m->st.language_said = 0;
    if (v2c_start(s->c, tp_driver_now()) != 0) {
        WHY(gui_session_cannot_connect);
        gs_free(s);
        return NULL;
    }
    log_info(cfg->look                          ? TE(gui_log_connecting_no_login)
             : cfg->device_login && s->have_dev ? TE(gui_log_connecting_device_key)
                                                : TE(gui_log_connecting_password),
             server, s->label, (unsigned)cfg->cid);
    return s;
}

void gs_free(gs *s)
{
    uint64_t end;
    if (s == NULL)
        return;
    if (s->c != NULL) {
        v2c_stop(s->c, tp_driver_now()); /* LOGOFF */
        v2c_service(s->c);               /* and out it goes */
        end = tp_driver_now() + 2000000u;
        while (s->l != NULL && v2c_finishing(s->c) && tp_driver_now() < end) {
            (void)loop_run_once(s->l, v2c_timeout_ms(s->c, 20));
            v2c_service(s->c);
        }
        v2c_free(s->c);
    }
    if (s->own_loop && s->l != NULL)
        loop_free(s->l);
    crypto_wipe_mem(s->dev, sizeof s->dev);
    free(s);
}

int gs_timeout_ms(gs *s, int max_ms) { return s->c ? v2c_timeout_ms(s->c, max_ms) : max_ms; }

void gs_service(gs *s)
{
    if (s->c == NULL)
        return;
    v2c_service(s->c);
    if (s->device_refused_nopw) {
        v2c_stop(s->c, tp_driver_now());
        s->device_refused_nopw = 0;
    }
}

int gs_pump(gs *s, int max_ms)
{
    int t = gs_timeout_ms(s, max_ms);
    if (t < 0)
        t = 0;
    if (loop_run_once(s->l, t) < 0)
        return -1;
    gs_service(s);
    return 0;
}

typedef struct {
    gs *s;
    uint64_t now;
} pose_ctx;

static void pose_one(void *vctx, v2c_aircraft *a)
{
    pose_ctx *x = vctx;
    v2_pose p;
    if (v2c_pose(x->s->c, a, x->now, &p) == 0)
        gm_set_pose(x->s->m, a->session, &p, a->m.flags, &a->m.disc, a->last_ms);
}

static void observer_frame(gs *s, const gm_view *v, uint64_t now)
{
    double r = gm_view_radius_nm(v) * 1.1;
    uint32_t nm = r < (double)SCOPE_MIN_NM ? SCOPE_MIN_NM : r > (double)SCOPE_MAX_NM ? SCOPE_MAX_NM : (uint32_t)r + 1u;
    if (s->own_at == 0 || now - s->own_at >= OWN_EVERY_US) {
        /* Where the observer looks from: the map's centre, standing still. */
        v2_motion own;
        memset(&own, 0, sizeof own);
        own.kind = V2_MODEL_STATIC;
        own.lat = gm_lat_bin(v->lat0);
        own.lon = gm_lon_bin(v->lon0);
        own.flags = V2_MF_ON_GROUND;
        (void)v2c_set_own(s->c, &own, now);
        s->own_at = now;
    }
    if (!s->scope_sent ||
        ((nm > s->scope_nm + s->scope_nm / 6u || nm + nm / 6u < s->scope_nm) && now - s->scope_at >= SCOPE_EVERY_US)) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 0; /* OBS */
        m.u.atc_config.range_nm = nm;
        if (v2c_send(s->c, &m) == 0) {
            s->scope_sent = 1;
            s->scope_nm = nm;
            s->scope_at = now;
        }
    }
}

void gs_frame(gs *s, const gm_view *v)
{
    uint64_t now = tp_driver_now();
    pose_ctx x;
    tp_conn_stats cs;
    gm_status *st = &s->m->st;
    if (s->c == NULL)
        return;
    x.s = s;
    x.now = now;
    v2c_each(s->c, pose_one, &x);
    if (v2c_conn_stats(s->c, &cs) == 0 && v2c_online(s->c)) {
        st->have_rtt = 1;
        st->rtt_ms = (double)cs.srtt_us / 1000.0;
        st->loss_pct = cs.packets_sent > 0 ? 100.0 * (double)cs.packets_lost / (double)cs.packets_sent : 0.0;
        st->bytes_rx = cs.bytes_received;
        st->bytes_tx = cs.bytes_sent;
    } else {
        st->have_rtt = 0;
    }
    {
        v2c_peer_info pi[16];
        size_t n = v2c_peers(s->c, pi, 16), i, direct = 0;
        for (i = 0; i < n && i < 16; i++)
            direct += pi[i].path == V2_PATH_DIRECT;
        st->p2p_peers = n;
        st->p2p_direct = direct;
        st->p2p_mode = v2c_p2p_mode(s->c);
    }
    if (v != NULL && v2c_online(s->c) && s->cfg.role != V2_ROLE_PILOT)
        observer_frame(s, v, now);
}

int gs_send_text(gs *s, int channel, const char *text)
{
    v2_msg m;
    size_t n = strlen(text);
    if (!gs_online(s) || n == 0 || n > 4096u || !v2_text_valid(slice_make(text, n)))
        return -1;
    v2_msg_init(&m, V2_MSG_TEXT);
    if (gm_chat_dest(s->m, channel, &m.u.text.to) != 0)
        return -1;
    m.u.text.text = slice_make(text, n);
    if (v2c_send(s->c, &m) != 0)
        return -1;
    gm_chat_add(s->m, channel, gs_net_ms(s), v2c_session(s->c), 1, s->label, text, n);
    return 0;
}

int gs_query_plan(gs *s, uint64_t session)
{
    v2_msg m;
    if (!gs_online(s) || session == 0)
        return -1;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
    m.u.fp_query.subject = session;
    if (v2c_send(s->c, &m) != 0)
        return -1;
    gm_plan_asked(s->m, session, gs_net_ms(s));
    return 0;
}

int gs_search(gs *s, const char *label)
{
    char up[V2_LABEL_MAX + 1];
    size_t i, n = strlen(label);
    v2_msg m;
    if (!gs_online(s) || n < V2_LABEL_MIN || n > V2_LABEL_MAX)
        return -1;
    for (i = 0; i < n; i++)
        up[i] = label[i] >= 'a' && label[i] <= 'z' ? (char)(label[i] - 'a' + 'A') : label[i];
    up[n] = '\0';
    if (!v2_label_valid(slice_make(up, n)))
        return -1;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.label = slice_make(up, n);
    m.u.search.max = V2_MAX_CANDIDATES;
    m.u.search.query_id = gm_search_begin(s->m, up);
    if (v2c_send(s->c, &m) != 0) {
        s->m->search.state = GM_SEARCH_NONE;
        return -1;
    }
    return 0;
}

int gs_set_p2p(gs *s, uint8_t mode, const char *group)
{
    if (s->c == NULL || v2c_p2p_set(s->c, mode, group) != 0)
        return -1;
    s->m->st.p2p_mode = mode;
    return 0;
}
