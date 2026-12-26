/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The session: swift's network client believes it is connected to a server, and learns everything it would have
 * read from the socket by its own signals. Runs on that client's thread. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sw_glue.h"
#include "text/swift.h"

#define TICK_MS 100
#define SLOW_MS 200          /* radios, lights and the like of the own aircraft */
#define ATC_AGAIN_MS 15000   /* swift drops a controller it has not heard of for 50 s */
#define NOWHERE_MS 10000
#define PLANE_WAIT_MS 3000   /* no answer by then: the type the network knows */
#define PEERS_MAX 2048
#define ATIS_MAX 4000
/* where the part of the network client begins that knows the own aircraft (compared with its virtual table) */
#define NC_OWN_AIRCRAFT 0xb0

typedef struct {
    oa_peer info;
    /* aircraft */
    sw_feed feed;
    int told;                /* swift knows it */
    int have_look;
    uint32_t look;           /* lights, gear, flaps, engines, ground as last told */
    int64_t plane_asked;     /* 0: swift does not wait for its type */
    int plane_known;
    int own_config;          /* it sends its configuration itself (clients of the old protocol) */
    /* controllers */
    int have_place, have_config;
    double lat, lon;
    uint32_t khz, range_nm;
    int facility;
    int64_t atc_told;
    char *atis;
} peer;

enum { OFF = 0, UP = 1, LEAVING = 2 };

static struct {
    void *nc;
    int phase;
    int online;              /* swift was told that it is connected */
    int again;               /* a new connect waits for the old session's end */
    int observer;
    uint32_t sim_type;
    char callsign[16];
    peer *peers[PEERS_MAX];
    size_t n;
    UINT_PTR timer;
    int64_t slow_at, place_at;
    int64_t nowhere_since;     /* online without a position since then; -1: the user was told */
    double place[2];
} N;

static oa *K(void) { return oan_session(); }
void *sw_net_client(void) { return N.nc; }
int sw_net_up(void) { return N.phase == UP; }

/* ---- saying things ------------------------------------------------------- */

void sw_say(int severity, const char *text)
{
    sw_msg m;
    sw_str s;
    char clean[1200];
    sw_clean_text(text, 280, clean, sizeof clean);
    if (!clean[0])
        return;
    sw.msg_text(&m, severity, sw_qs(&s, clean));
    sw.msg_log(&m);
    sw.msg_dtor(&m);
    sw.q_str_dtor(&s);
}

static void status(int st)
{
    sw_status s;
    sw.status_ctor(&s, st);
    sw.n_status(N.nc, &s); /* destroys nothing: the value is plain */
}

/* ---- peers --------------------------------------------------------------- */

static peer *by_session(uint64_t id)
{
    size_t i;
    for (i = 0; i < N.n; i++)
        if (N.peers[i]->info.session == id)
            return N.peers[i];
    return NULL;
}

static peer *by_name(const char *cs)
{
    size_t i;
    for (i = 0; i < N.n; i++)
        if (strcmp(N.peers[i]->info.callsign, cs) == 0)
            return N.peers[i];
    return NULL;
}

static int is_aircraft(const peer *p) { return p->info.kind == OA_PILOT; }

/* swift is told, by one of its signals that take a name as text */
static void tell(void (*fn)(void *nc, const sw_str *), const char *cs)
{
    sw_str s;
    fn(N.nc, sw_qs(&s, cs));
    sw.q_str_dtor(&s);
}

static void forget(peer *p, int say)
{
    size_t i;
    if (is_aircraft(p))
        sw_sim_peer(p->info.callsign, 0);
    if (say && p->told)
        tell(is_aircraft(p) ? sw.n_pilot_gone : sw.n_atc_gone, p->info.callsign);
    for (i = 0; i < N.n; i++)
        if (N.peers[i] == p) {
            N.peers[i] = N.peers[--N.n];
            break;
        }
    free(p->atis);
    free(p);
}

static void forget_all(void)
{
    while (N.n > 0)
        forget(N.peers[N.n - 1], 0);
    sw_sim_clear();
}

/* ---- telling swift about them -------------------------------------------- */

static void tell_config(peer *p, const oa_pose *o)
{
    sw_parts parts;
    sw_json json;
    sw_str s;
    int64_t now = sw.q_now_ms();
    sw_make_parts(&parts, o->lights, o->config, o->flaps, o->engines, o->on_ground, now);
    sw.parts_full_json(&parts, &json);
    sw.n_config(N.nc, sw_qs(&s, p->info.callsign), &json, 0);
    sw.q_str_dtor(&s);
    sw.q_json_dtor(&json);
    sw.parts_dtor(&parts);
}

static uint32_t look_of(const oa_pose *o)
{
    return (uint32_t)(o->lights & 0xff) | (uint32_t)(o->config & 0xf) << 8 | (uint32_t)(o->flaps & 0x7f) << 12 |
           (uint32_t)(o->engines & 0xff) << 20 | (uint32_t)(o->on_ground != 0) << 28;
}

static void tell_place(peer *p, const oa_pose *now_pose, const oa_own *own, int64_t now)
{
    oa_pose then;
    sw_sit sit;
    sw_xpdr xpdr;
    int ahead;
    double nm = own != NULL ? sw_distance_nm(own->lat, own->lon, now_pose->lat, now_pose->lon) : 0;
    if (!sw_feed_due(&p->feed, now, nm, now_pose->teleported, &ahead))
        return;
    sw_predict(now_pose, ahead / 1000.0, &then);
    sw_make_situation(&sit, p->info.callsign, &then, now, ahead);
    sw_make_transponder(&xpdr, now_pose);
    sw.n_pilot(N.nc, &sit, &xpdr);
    sw.sit_dtor(&sit);
    sw_feed_done(&p->feed, now, ahead);
    p->told = 1;
}

static void tell_plane(peer *p, const char *type, const char *airline, const char *livery, const char *model)
{
    sw_str cs, t, a, l, e;
    sw_callsign c;
    sw_qs(&cs, p->info.callsign);
    sw_qs(&t, type);
    sw_qs(&a, airline);
    sw_qs(&l, livery);
    sw_qs(&e, "");
    sw.n_plane(N.nc, &cs, &t, &a, &l);
    sw.q_str_dtor(&l);
    /* its other way to ask, which it waits for too: only the model's name is of use there */
    sw_make_callsign(&c, p->info.callsign, SW_CS_AIRCRAFT);
    sw.n_plane_model(N.nc, &c, &a, &t, &e, sw_qs(&l, model));
    sw.cs_dtor(&c);
    sw.q_str_dtor(&e);
    sw.q_str_dtor(&l);
    sw.q_str_dtor(&a);
    sw.q_str_dtor(&t);
    sw.q_str_dtor(&cs);
    p->plane_asked = 0;
    p->plane_known = type != NULL && type[0] != '\0';
}

static void tell_name(peer *p)
{
    sw_str c, n;
    char clean[256];
    sw_clean_text(p->info.real_name, 80, clean, sizeof clean);
    sw.n_name(N.nc, sw_qs(&c, p->info.callsign), sw_qs(&n, clean));
    sw.q_str_dtor(&n);
    sw.q_str_dtor(&c);
}

/* What swift takes a controller's range for is whether to list it and which one a frequency belongs to: a sender that
 * gives none gets a usual one for its kind of position. */
static uint32_t atc_range(const peer *p)
{
    static const uint32_t usual[] = {40, 1500, 20, 20, 50, 150, 600};
    uint32_t least = strstr(p->info.callsign, "ATIS") != NULL ? 150 : 0;
    if (p->range_nm > least)
        return p->range_nm;
    return least > 0 ? least : usual[p->facility >= 0 && p->facility <= 6 ? p->facility : 0];
}

static void tell_atc(peer *p, int64_t now)
{
    sw_callsign cs;
    sw_num freq, range;
    sw_coord at;
    sw_unit nm;
    if (!p->have_place || !p->have_config)
        return;
    /* somebody who only watches is no controller, unless the name says so */
    if (p->facility == 0 && strchr(p->info.callsign, '_') == NULL)
        return;
    sw_make_callsign(&cs, p->info.callsign, SW_CS_ATC);
    sw_make_frequency(&freq, p->khz != 0 ? p->khz : 199998); /* the usual sign for "none" */
    sw.coord_ctor(&at, p->lat, p->lon, 0);
    sw.length_ctor(&range, atc_range(p), sw.u_nm(&nm));
    sw.n_atc(N.nc, &cs, &freq, &at, &range);
    sw.coord_dtor(&at);
    sw.cs_dtor(&cs);
    p->told = 1;
    p->atc_told = now;
}

static void appear(const oa_peer *info)
{
    peer *p = by_session(info->session);
    if (p == NULL) {
        if (N.n == PEERS_MAX || (p = calloc(1, sizeof *p)) == NULL) {
            oan_log(TE(swift_log_too_many), info->callsign);
            return;
        }
        N.peers[N.n++] = p;
    }
    p->info = *info;
    if (is_aircraft(p))
        sw_sim_peer(p->info.callsign, p->info.session);
}

/* ---- what swift asks about somebody -------------------------------------- */

void sw_net_query(const char *cs, int op, const char *arg)
{
    const peer *p = by_name(cs);
    oa_msg m;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_QUERY;
    m.op = op;
    m.dest = OA_TO_PEER;
    m.to = p != NULL ? p->info.session : 0;
    m.to_name = cs;
    if (arg != NULL)
        m.argv[m.argc++] = arg;
    (void)oa_send(K(), &m);
}

void sw_net_metar(const char *station)
{
    oa_msg m;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_METAR_REQUEST;
    m.name = station;
    if (N.phase == UP)
        (void)oa_send(K(), &m);
}

void sw_net_answer(const char *cs, int what)
{
    peer *p = by_name(cs);
    if (p == NULL)
        return;
    switch (what) {
    case SW_ASK_FOR_PLANE: {
        oa_msg m;
        if (p->plane_asked != 0 || !is_aircraft(p))
            break;
        memset(&m, 0, sizeof m);
        m.size = sizeof m;
        m.type = OA_MSG_PLANE_REQUEST;
        m.dest = OA_TO_PEER;
        m.to = p->info.session;
        (void)oa_send(K(), &m);
        p->plane_asked = sw.q_now_ms();
        break;
    }
    case SW_ASK_FOR_NAME:
        if (p->info.real_name[0])
            tell_name(p);
        else
            sw_net_query(cs, OA_Q_REALNAME, NULL);
        break;
    case SW_ASK_FOR_CAPS: {
        sw_callsign c;
        sw_make_callsign(&c, cs, is_aircraft(p) ? SW_CS_AIRCRAFT : SW_CS_ATC);
        sw.n_caps(N.nc, &c, is_aircraft(p) ? SW_CAP_CONFIG | SW_CAP_GROUND | SW_CAP_MODEL : SW_CAP_ATC_INFO);
        sw.cs_dtor(&c);
        break;
    }
    case SW_ASK_FOR_SERVER: {
        sw_str c, h;
        sw.n_server(N.nc, sw_qs(&c, cs), sw_qs(&h, oan_get_settings()->network));
        sw.q_str_dtor(&h);
        sw.q_str_dtor(&c);
        break;
    }
    case SW_ASK_FOR_CONFIG: {
        oa_pose o;
        if (is_aircraft(p) && !p->own_config && sw_sim_pose(p->info.session, &o) == 0) {
            p->look = look_of(&o);
            p->have_look = 1;
            tell_config(p, &o);
        }
        break;
    }
    default: break;
    }
}

/* ---- the clock ----------------------------------------------------------- */

static void own_slow(void)
{
    const void *aware = (const char *)N.nc + NC_OWN_AIRCRAFT;
    sw_aircraft *a = malloc(sizeof *a);
    oa_own o;
    uint32_t com[2];
    if (a == NULL)
        return;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    sw.aware_aircraft(aware, a);
    sw_read_slow(a, &o, com);
    sw.ac_dtor(a);
    free(a);
    sw_sim_slow(&o, com);
}

static void own_place(int64_t now)
{
    oa_controller c;
    oa_own o;
    if (!N.observer || now - N.place_at < 5000 || sw_sim_own(&o) != 0)
        return;
    if (N.place_at != 0 && sw_distance_nm(o.lat, o.lon, N.place[0], N.place[1]) < 0.5)
        return;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.range_nm = 100;
    c.ncentres = 1;
    c.lat[0] = N.place[0] = o.lat;
    c.lon[0] = N.place[1] = o.lon;
    N.place_at = now;
    (void)oa_set_controller(K(), &c);
}

static void CALLBACK on_tick(HWND h, UINT msg, UINT_PTR id, DWORD t)
{
    (void)h; (void)msg; (void)id; (void)t;
    OAN_TRY {
        int64_t now = sw.q_now_ms();
        oa_own own;
        int have_own = sw_sim_own(&own) == 0;
        size_t i;
        if (N.nc != NULL && now - N.slow_at >= SLOW_MS) {
            N.slow_at = now;
            own_slow();
        }
        if (N.phase == UP && N.online) {
            own_place(now);
            if (have_own || N.observer) {
                N.nowhere_since = 0;
            } else if (N.nowhere_since == 0) {
                N.nowhere_since = now;
            } else if (N.nowhere_since > 0 && now - N.nowhere_since > NOWHERE_MS) {
                N.nowhere_since = -1; /* said once */
                sw_say(SW_SAY_WARNING, T(swift_message_nowhere));
            }
            for (i = 0; i < N.n; i++) {
                peer *p = N.peers[i];
                oa_pose o;
                if (!is_aircraft(p)) {
                    if (now - p->atc_told >= ATC_AGAIN_MS)
                        tell_atc(p, now);
                    continue;
                }
                if (sw_sim_pose(p->info.session, &o) != 0)
                    continue;
                tell_place(p, &o, have_own ? &own : NULL, now);
                if (p->told && !p->own_config && (!p->have_look || p->look != look_of(&o))) {
                    p->look = look_of(&o);
                    p->have_look = 1;
                    tell_config(p, &o);
                }
                if (p->plane_asked != 0 && now - p->plane_asked > PLANE_WAIT_MS)
                    tell_plane(p, p->info.aircraft, "", "", "");
            }
        }
    } OAN_END;
}

/* ---- connect and disconnect ---------------------------------------------- */

static void end_it(void)
{
    N.phase = OFF;
    N.online = 0;
    forget_all();
}

/* swift's own way down: tells everything in it that it is disconnected. Nothing is sent, its socket was never open. */
static void swift_disconnect(void) { sw.h_disconnect(N.nc); }

static void failed(void *text)
{
    if (N.phase == UP && !N.online) {
        end_it();
        sw_say(SW_SAY_ERROR, text);
        sw_ui_state(SW_UI_OFFLINE, text);
        swift_disconnect();
    }
}

static int start(void)
{
    oa_login l;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = N.observer ? OA_OBSERVER : OA_PILOT;
    l.callsign = N.callsign;
    l.rating = 1;
    l.sim_type = N.sim_type;
    return oan_connect(&l);
}

void sw_net_connect(void *nc, uint32_t sim_type)
{
    sw_mode mode;
    sw_strs v;
    size_t i;
    if (N.nc != nc) {
        N.nc = nc;
        if (oan_home_here() != 0)
            oan_log(TE(swift_log_wrong_thread));
        oan_log(TE(swift_log_network_part));
        sw_voice_start();
    }
    if (N.timer == 0)
        N.timer = SetTimer(NULL, 0, TICK_MS, on_tick);
    N.observer = sw.mode_observer(sw.n_mode(nc, &mode)) != 0;
    N.sim_type = sim_type;
    N.callsign[0] = '\0';
    sw.n_presets(nc, &v); /* model, livery, type, airline, callsign, partner */
    if (v.n >= 5)
        (void)sw_u8(&v.p[4], N.callsign, sizeof N.callsign);
    sw_strs_free(&v);
    for (i = 0; N.callsign[i] != '\0'; i++)
        if (N.callsign[i] >= 'a' && N.callsign[i] <= 'z')
            N.callsign[i] = (char)(N.callsign[i] - 'a' + 'A');
    N.slow_at = N.place_at = N.nowhere_since = 0;
    N.online = 0;
    sw_ui_state(SW_UI_CONNECTING, "");
    if (N.phase == LEAVING) { /* the last session still says goodbye */
        N.phase = UP;
        N.again = 1;
        return;
    }
    N.phase = UP;
    N.again = 0;
    oan_log(N.observer ? TE(swift_log_connect_observer) : TE(swift_log_connect_pilot), N.callsign, (unsigned)sim_type);
    if (start() != 0)
        (void)oan_post(failed, (void *)(uintptr_t)T(swift_offline_callsign_invalid));
}

void sw_net_disconnect(void *nc)
{
    if (nc != N.nc || N.phase != UP)
        return;
    oan_log(TE(swift_log_disconnect));
    if (N.again) { /* the new session never started: the old one is still leaving */
        N.again = 0;
        N.phase = LEAVING;
    } else {
        end_it();
        N.phase = LEAVING;
        oa_disconnect(K());
    }
    sw_ui_state(SW_UI_OFFLINE, "");
}

static void offline(const oa_event *ev)
{
    char why[400];
    int was_online = N.online;
    if (N.again) {
        N.again = 0;
        oan_log(TE(swift_log_connect_after), N.callsign);
        if (start() != 0)
            failed((void *)(uintptr_t)T(swift_offline_still_ending));
        return;
    }
    if (N.phase == LEAVING) {
        N.phase = OFF;
        return;
    }
    if (N.phase != UP)
        return;
    sw_clean_text(ev->text, 200, why, sizeof why);
    oan_log(TE(swift_log_offline), (int)ev->code, (int)ev->error, why);
    end_it();
    if (ev->code != OA_OFF_REQUESTED) {
        char line[1000];
        const char *net = oan_get_settings()->network;
        if (ev->code == OA_OFF_KILLED)
            tell(sw.n_kill, why);
        else {
            if (net[0])
                text_snprintf(line, sizeof line, was_online ? T(swift_offline_disconnected) : T(swift_offline_could_not_connect),
                              net, why);
            else
                text_snprintf(line, sizeof line, was_online ? T(swift_offline_disconnected_unnamed)
                                                            : T(swift_offline_could_not_connect_unnamed), why);
            sw_say(SW_SAY_ERROR, line);
        }
    }
    sw_ui_state(SW_UI_OFFLINE, why);
    swift_disconnect();
}

/* ---- messages ------------------------------------------------------------ */

static void got_private(const char *from, const char *to, const char *text)
{
    sw_text t;
    sw_str s;
    sw_callsign f, d;
    sw_make_callsign(&f, from, SW_CS_ANY);
    sw_make_callsign(&d, to, SW_CS_ANY);
    sw.txt_private(&t, sw_qs(&s, text), &f, &d);
    sw.ts_set((char *)&t + 0x10, sw.q_now_ms());
    sw.n_text_merge(N.nc, &t);
    sw.txt_dtor(&t);
    sw.q_str_dtor(&s);
    sw.cs_dtor(&d);
    sw.cs_dtor(&f);
}

static void got_radio(const oa_msg *m)
{
    uint32_t i, com[2];
    com[0] = sw_sim_com(0);
    com[1] = sw_sim_com(1);
    for (i = 0; i < m->nfreq && i < 8; i++) {
        uint32_t khz = sw_channel_khz(m->freq_khz[i]);
        sw_text t;
        sw_texts list;
        sw_num f;
        sw_callsign from;
        sw_str s;
        if (khz == 0 || (khz != com[0] && khz != com[1]))
            continue;
        sw_make_callsign(&from, m->from_name, SW_CS_ANY);
        sw_make_frequency(&f, khz);
        sw.txt_radio(&t, sw_qs(&s, m->text), &f, &from);
        sw.ts_set((char *)&t + 0x10, sw.q_now_ms());
        sw.txts_ctor(&list, &t);
        sw.n_texts(N.nc, &list);
        sw.txts_dtor(&list);
        sw.txt_dtor(&t);
        sw.q_str_dtor(&s);
        sw.cs_dtor(&from);
        return; /* both radios on it: once is enough */
    }
}

static void got_atis(peer *p, const oa_msg *m)
{
    size_t have, more = strlen(m->text);
    if (p == NULL || is_aircraft(p))
        return;
    if (m->op == 2) {
        if (p->atis == NULL && (p->atis = calloc(1, ATIS_MAX)) == NULL)
            return;
        have = strlen(p->atis);
        if (have + more + 2 < ATIS_MAX) {
            if (have > 0)
                p->atis[have++] = '\n';
            memcpy(p->atis + have, m->text, more + 1);
        }
        return;
    }
    if (m->op == 3 || (m->op == 5 && p->atis != NULL)) {
        sw_callsign c;
        sw_str s;
        sw_make_callsign(&c, p->info.callsign, SW_CS_ATC);
        sw_qs(&s, m->op == 3 ? m->text : p->atis);
        if (m->op == 3) {
            sw.n_atis_logoff(N.nc, &c, &s);
        } else {
            sw_info info;
            sw.atis_ctor(&info, SW_INFO_ATIS, &s);
            sw.n_atis(N.nc, &c, &info);
            sw.atis_dtor(&info);
            free(p->atis);
            p->atis = NULL;
        }
        sw.q_str_dtor(&s);
        sw.cs_dtor(&c);
    }
}

static void got_plan(const oa_msg *m)
{
    const char *cs = m->target_name[0] ? m->target_name : N.callsign;
    sw_plan *plan;
    sw_callsign c;
    if (m->plan == NULL || (plan = malloc(sizeof *plan)) == NULL)
        return;
    sw_make_plan(plan, cs, m->plan, sw.q_now_ms());
    sw_make_callsign(&c, cs, SW_CS_AIRCRAFT);
    sw.n_plan(N.nc, &c, plan);
    sw.cs_dtor(&c);
    sw.plan_dtor(plan);
    free(plan);
}

static void got_plane(peer *p, const oa_msg *m)
{
    const char *type = "", *airline = "", *livery = "", *model = "";
    uint32_t i;
    if (p == NULL)
        return;
    for (i = 0; i + 1 < m->argc; i += 2) {
        if (strcmp(m->argv[i], "EQUIPMENT") == 0) type = m->argv[i + 1];
        else if (strcmp(m->argv[i], "AIRLINE") == 0) airline = m->argv[i + 1];
        else if (strcmp(m->argv[i], "LIVERY") == 0) livery = m->argv[i + 1];
        else if (strcmp(m->argv[i], "CSL") == 0) model = m->argv[i + 1];
    }
    tell_plane(p, type[0] ? type : p->info.aircraft, airline, livery, model);
}

static void reply(const oa_msg *q, int type, const char *const *argv, uint32_t n)
{
    oa_msg m;
    uint32_t i;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = type;
    m.op = type == OA_MSG_REPLY ? q->op : 0;
    m.dest = OA_TO_PEER;
    m.to = q->from;
    m.to_name = q->from_name;
    for (i = 0; i < n; i++)
        m.argv[i] = argv[i];
    m.argc = n;
    (void)oa_send(K(), &m);
}

static void asked(const oa_msg *q)
{
    if (q->type == OA_MSG_PLANE_REQUEST) {
        sw_strs v;
        char type[16], airline[16], livery[256], model[256];
        const char *a[8];
        uint32_t n = 0;
        sw.n_presets(N.nc, &v);
        if (v.n >= 4) {
            (void)sw_u8(&v.p[0], model, sizeof model);
            (void)sw_u8(&v.p[1], livery, sizeof livery);
            (void)sw_u8(&v.p[2], type, sizeof type);
            (void)sw_u8(&v.p[3], airline, sizeof airline);
            if (type[0]) { a[n++] = "EQUIPMENT"; a[n++] = type; }
            if (airline[0]) { a[n++] = "AIRLINE"; a[n++] = airline; }
            if (livery[0]) { a[n++] = "LIVERY"; a[n++] = livery; }
            if (model[0]) { a[n++] = "CSL"; a[n++] = model; }
            if (n > 0)
                reply(q, OA_MSG_PLANE_INFO, a, n);
        }
        sw_strs_free(&v);
        return;
    }
    switch (q->op) {
    case OA_Q_COM1: {
        char f[16];
        const char *a[1];
        uint32_t khz = sw_sim_com(0);
        (void)snprintf(f, sizeof f, "%u.%03u", (unsigned)(khz / 1000), (unsigned)(khz % 1000));
        a[0] = f;
        if (khz != 0)
            reply(q, OA_MSG_REPLY, a, 1);
        break;
    }
    case OA_Q_REALNAME: {
        const char *a[3];
        a[0] = oan_get_settings()->real_name;
        a[1] = "";
        a[2] = "1";
        reply(q, OA_MSG_REPLY, a, 3);
        break;
    }
    case OA_Q_CAPS: {
        static const char *const a[] = {"ATCINFO=1", "MODELDESC=1", "ACCONFIG=1", "ICAOEQ=1"};
        reply(q, OA_MSG_REPLY, a, 4);
        break;
    }
    case OA_Q_ACC: { /* clients of the old protocol, until the server translates this */
        char text[2000];
        const char *a[1];
        sw_json j;
        peer *p = by_session(q->from);
        if (q->argc == 0)
            break;
        if (strstr(q->argv[0], "\"request\"") != NULL) {
            sw_aircraft *own = malloc(sizeof *own);
            if (own == NULL)
                break;
            sw.aware_aircraft((const char *)N.nc + NC_OWN_AIRCRAFT, own);
            a[0] = text;
            if (sw_config_to_text(sw.ac_parts(own), text, sizeof text) == 0) {
                oa_msg m;
                memset(&m, 0, sizeof m);
                m.size = sizeof m;
                m.type = OA_MSG_QUERY;
                m.op = OA_Q_ACC;
                m.dest = OA_TO_PEER;
                m.to = q->from;
                m.argv[m.argc++] = a[0];
                (void)oa_send(K(), &m);
            }
            sw.ac_dtor(own);
            free(own);
        } else if (p != NULL && p->told && sw_config_from_text(q->argv[0], &j) == 0) {
            sw_str s;
            p->own_config = 1;
            sw.n_config(N.nc, sw_qs(&s, p->info.callsign), &j, 0);
            sw.q_str_dtor(&s);
            sw.q_json_dtor(&j);
        }
        break;
    }
    default: break;
    }
}

static void answered(const oa_msg *m)
{
    const char *a = m->argc > 0 ? m->argv[0] : "";
    peer *p;
    if (m->op == OA_Q_COM1) {
        double mhz = strtod(a, NULL);
        sw_num f;
        sw_str s;
        if (mhz > 100 && mhz < 200) {
            sw_make_frequency(&f, sw_channel_khz((uint32_t)(mhz * 1000 + 0.5)));
            sw.n_com1(N.nc, sw_qs(&s, m->from_name), &f);
            sw.q_str_dtor(&s);
        }
    } else if (m->op == OA_Q_REALNAME && (p = by_session(m->from)) != NULL) {
        (void)snprintf(p->info.real_name, sizeof p->info.real_name, "%s", a);
        tell_name(p);
    }
}

static void got_message(const oa_msg *m)
{
    peer *p = by_session(m->from);
    switch (m->type) {
    case OA_MSG_TEXT:
        if (m->dest == OA_TO_FREQUENCY)
            got_radio(m);
        else
            got_private(m->from_name[0] ? m->from_name : "SERVER", m->dest == OA_TO_PEER ? N.callsign : "*", m->text);
        break;
    case OA_MSG_NOTICE: got_private("SERVER", N.callsign, m->text); break;
    case OA_MSG_ERROR: {
        char line[400];
        const char *about = m->target_name[0] ? m->target_name : m->name;
        (void)snprintf(line, sizeof line, "%.40s%s%.300s", about, about[0] ? ": " : "", m->text);
        sw_say(SW_SAY_WARNING, line);
        break;
    }
    case OA_MSG_QUERY:
    case OA_MSG_PLANE_REQUEST: asked(m); break;
    case OA_MSG_REPLY: answered(m); break;
    case OA_MSG_PLANE_INFO: got_plane(p, m); break;
    case OA_MSG_ATIS: got_atis(p, m); break;
    case OA_MSG_METAR: sw_ui_metar(m->name, m->text); break;
    case OA_MSG_FLIGHT_PLAN: got_plan(m); break;
    case OA_MSG_ATC_CONFIG:
        if (p != NULL && !is_aircraft(p)) {
            p->have_config = 1;
            p->khz = m->nfreq > 0 ? m->freq_khz[0] : 0;
            p->range_nm = m->range_nm;
            p->facility = m->facility;
            tell_atc(p, sw.q_now_ms());
        }
        break;
    default: break;
    }
}

/* ---- client.h ------------------------------------------------------------ */

void sw_on_event(const oa_event *ev)
{
    peer *p;
    if (sw_voice_event(ev))
        return;
    if (ev->type == OA_EV_OFFLINE) {
        offline(ev);
        return;
    }
    if (N.phase != UP || N.again)
        return; /* the user is off already: what the old session still says is of no interest */
    switch (ev->type) {
    case OA_EV_ONLINE:
        sw_ui_state(SW_UI_ONLINE, "");
        if (!N.online) {
            N.online = 1;
            oan_log(TE(swift_log_online));
            sw_ui_online_as(N.callsign);
            status(SW_CONNECTED);
        }
        break;
    case OA_EV_RECONNECTING:
        oan_log(TE(swift_log_reconnecting), ev->text);
        sw_ui_state(SW_UI_RECONNECTING, "");
        break;
    case OA_EV_PEER_APPEAR: appear(&ev->peer); break;
    case OA_EV_PEER_RENAMED:
        if ((p = by_session(ev->peer.session)) != NULL)
            forget(p, 1);
        appear(&ev->peer);
        break;
    case OA_EV_PEER_CHANGED:
        if ((p = by_session(ev->peer.session)) != NULL) {
            p->info = ev->peer;
            if (p->told)
                tell_name(p);
            if (p->told && is_aircraft(p) && !p->plane_known && p->plane_asked == 0 && p->info.aircraft[0])
                tell_plane(p, p->info.aircraft, "", "", "");
        }
        break;
    case OA_EV_PEER_LEAVE:
        if ((p = by_session(ev->peer.session)) != NULL)
            forget(p, 1);
        break;
    case OA_EV_POSITION:
        if ((p = by_session(ev->peer.session)) != NULL && !is_aircraft(p)) {
            p->have_place = 1;
            p->lat = ev->pose.lat;
            p->lon = ev->pose.lon;
            tell_atc(p, sw.q_now_ms());
        }
        break;
    case OA_EV_MESSAGE: got_message(&ev->msg); break;
    default: break;
    }
}

#ifdef SW_TEST_DO /* tests/fault */
void sw_test_start(void);
#endif

int sw_on_loaded(void)
{
#ifdef SW_TEST_DO
    sw_test_start();
#endif
    return 0;
}

void sw_on_shutdown(void)
{
    sw_sim_report();
    sw_voice_end(0);
}

void sw_on_disabled(const char *why)
{
    int up = N.phase == UP;
    sw_voice_end(1);
    sw_ui_closed();
    end_it();
    if (up) {
        char line[1000];
        text_snprintf(line, sizeof line, T(swift_message_adapter_stopped), why);
        sw_say(SW_SAY_ERROR, line);
        sw_ui_state(SW_UI_OFFLINE, why);
        swift_disconnect();
    }
}
