/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What swift sends: every function of its network client above the text of the old protocol. Nothing of it reaches
 * a socket. On another thread than the client's the original runs: it calls itself again on the right one. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

static uint32_t sim_flags;

static int ours(void *nc) { return sw.in_this_thread(nc) != 0; }

static void message(oa_msg *m, int type)
{
    memset(m, 0, sizeof *m);
    m->size = sizeof *m;
    m->type = type;
}

static int send_(const oa_msg *m) { return sw_net_up() ? oa_send(oan_session(), m) : -1; }

/* ---- connect ------------------------------------------------------------- */

/* The caller gave us a shared pointer of its own: let go of it as the function we stand in for would. */
void sw_let_go(void **shared)
{
    struct control { void (**table)(struct control *); volatile long uses, weaks; } *c = shared[1];
    if (c == NULL)
        return;
    if (InterlockedDecrement(&c->uses) == 0) {
        c->table[0](c);
        if (InterlockedDecrement(&c->weaks) == 0)
            c->table[1](c);
    }
}

void hk_h_initiate(void *nc, void **socket, const sw_str *host)
{
    (void)host;
    OAN_TRY {
        sw_net_connect(nc, sw_sim_type(sim_flags));
    } OAN_END;
    sw_let_go(socket); /* never swift's own connection, also when the adapter is off: see sw_ui.c */
}

/* swift gives a server 7.5 s; how long ours may take is the library's business */
void hk_h_pending(void *nc)
{
    if (!oan_enabled())
        sw.h_pending(nc);
}

void hk_h_disconnect(void *nc)
{
    OAN_TRY {
        if (ours(nc))
            sw_net_disconnect(nc);
    } OAN_END;
    sw.h_disconnect(nc);
}

void hk_h_simtype(void *nc, uint32_t simulator)
{
    sim_flags = simulator;
    sw.h_simtype(nc, simulator);
}

/* Lines of the old protocol that some function not hooked here still makes: they go nowhere. */
void hk_h_line(void *nc, const sw_str *line)
{
    static volatile long said;
    (void)nc;
    OAN_TRY {
        char b[24];
        if (InterlockedIncrement(&said) <= 20)
            oan_log("dropped a line of the old protocol: %.8s", sw_u8(line, b, sizeof b));
    } OAN_END;
}

/* ---- text ---------------------------------------------------------------- */

static void one_text(void *nc, const void *t)
{
    char text[2048], to[32];
    oa_msg m;
    sw_text copy;
    message(&m, OA_MSG_TEXT);
    m.text = sw_u8(sw.txt_text(t), text, sizeof text);
    if (text[0] == '\0')
        return;
    if (sw.txt_is_radio(t)) {
        m.dest = OA_TO_FREQUENCY;
        m.freq_khz[0] = sw_khz(sw.txt_freq(t));
        m.nfreq = 1;
        if (m.freq_khz[0] == 0)
            return;
    } else {
        m.dest = OA_TO_PEER;
        m.to_name = sw_u8(sw.cs_string(sw.txt_to(t)), to, sizeof to);
        if (to[0] == '\0')
            return;
    }
    if (send_(&m) != 0) {
        sw_say(SW_SAY_WARNING, "Not connected: your message was not sent.");
        return;
    }
    sw.txt_copy(&copy, t);
    sw.txt_mark_sent(&copy);
    sw.n_text_sent(nc, &copy);
    sw.txt_dtor(&copy);
}

void hk_h_texts(void *nc, const sw_texts *list)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours(nc)) {
            int i, n = sw.txts_size(list), radio;
            done = 1;
            for (radio = 0; radio < 2; radio++) /* private ones first, as swift does it */
                for (i = 0; i < n; i++)
                    if ((sw.txt_is_radio(sw.txts_at(list, i)) != 0) == radio)
                        one_text(nc, sw.txts_at(list, i));
        }
    } OAN_END;
    if (!done)
        sw.h_texts(nc, list);
}

void hk_h_text_group(void *nc, int group, const sw_str *text)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours(nc)) {
            static const int dest[] = {OA_TO_ALL, OA_TO_ALL_ATC, OA_TO_ALL_PILOTS, OA_TO_SUPERVISORS};
            char b[2048];
            oa_msg m;
            done = 1;
            message(&m, OA_MSG_TEXT);
            m.text = sw_u8(text, b, sizeof b);
            if (b[0] != '\0' && group >= 0 && group < 4) {
                m.dest = dest[group];
                if (send_(&m) == 0 && m.dest == OA_TO_SUPERVISORS) { /* the only one swift shows */
                    sw_text t;
                    sw_callsign from, to;
                    sw_strs v;
                    char own[16] = "";
                    sw.n_presets(nc, &v);
                    if (v.n >= 5)
                        (void)sw_u8(&v.p[4], own, sizeof own);
                    sw_strs_free(&v);
                    sw_make_callsign(&from, own, SW_CS_AIRCRAFT);
                    sw_make_callsign(&to, "*S", SW_CS_ANY);
                    sw.txt_private(&t, text, &from, &to);
                    sw.txt_mark_sent(&t);
                    sw.n_text_sent(nc, &t);
                    sw.txt_dtor(&t);
                    sw.cs_dtor(&to);
                    sw.cs_dtor(&from);
                }
            }
        }
    } OAN_END;
    if (!done)
        sw.h_text_group(nc, group, text);
}

/* ---- flight plan --------------------------------------------------------- */

static void hhmm(const sw_time *t, char *out, size_t cap)
{
    int64_t min = sw.q_dt_to_ms(t) / 60000 % 1440;
    if (min < 0)
        min += 1440;
    (void)snprintf(out, cap, "%02d%02d", (int)(min / 60), (int)(min % 60));
}

static void parts_of(const void *time, char *h, char *m, size_t cap)
{
    sw_unit u;
    int min = (int)(sw.time_value(time, sw.u_min(&u)) + 0.5);
    if (min < 0 || min > 99 * 60)
        min = 0;
    (void)snprintf(h, cap, "%d", min / 60);
    (void)snprintf(m, cap, "%d", min % 60);
}

static void no_colons(char *s)
{
    char *o = s;
    for (; *s != '\0'; s++)
        if (*s != ':')
            *o++ = *s;
    *o = '\0';
}

static void file_plan(const sw_plan *p)
{
    static char route[4096], remarks[4096]; /* one thread only */
    char aircraft[64], tas[16], dep[16], dest[16], alternate[16], off[8], off2[8], alt[32], eh[8], em[8], fh[8], fm[8];
    static const char *const rules[] = {"V", "I", "S", "D"};
    int r = sw.plan_rules(p);
    sw_plan_info info;
    sw_str s;
    sw_unit u;
    oa_plan o;
    oa_msg m;
    memset(&o, 0, sizeof o);
    o.rules = r >= 0 && r < 4 ? rules[r] : "I";
    sw.plan_info(p, &info);
    o.aircraft = sw_u8(sw.info_faa(&info, &s), aircraft, sizeof aircraft);
    sw.q_str_dtor(&s);
    sw.info_dtor(&info);
    (void)snprintf(tas, sizeof tas, "%d", (int)(sw.speed_value(sw.plan_tas(p), sw.u_kts(&u)) + 0.5));
    o.tas = tas;
    o.dep = sw_u8(sw.apt_string(sw.plan_dep(p)), dep, sizeof dep);
    o.dest = sw_u8(sw.apt_string(sw.plan_dest(p)), dest, sizeof dest);
    o.alternate = sw_u8(sw.apt_string(sw.plan_alt_apt(p)), alternate, sizeof alternate);
    hhmm(sw.plan_off_plan(p), off, sizeof off);
    hhmm(sw.plan_off_actual(p), off2, sizeof off2);
    o.dep_time = off;
    o.act_dep_time = off2;
    o.alt = sw_u8(sw.alt_fp_string(sw.plan_altitude(p), &s), alt, sizeof alt);
    sw.q_str_dtor(&s);
    parts_of(sw.plan_enroute(p), eh, em, sizeof eh);
    parts_of(sw.plan_fuel(p), fh, fm, sizeof fh);
    o.hrs_enroute = eh;
    o.min_enroute = em;
    o.hrs_fuel = fh;
    o.min_fuel = fm;
    (void)sw_u8(sw.plan_route(p), route, sizeof route);
    (void)sw_u8(sw.plan_remarks(p), remarks, sizeof remarks);
    no_colons(route);
    no_colons(remarks);
    o.route = route;
    o.remarks = remarks;
    message(&m, OA_MSG_FLIGHT_PLAN);
    m.op = 1;
    m.plan = &o;
    if (send_(&m) != 0)
        sw_say(SW_SAY_ERROR, "Not connected: your flight plan was not filed.");
}

void hk_h_plan(void *nc, const sw_plan *p)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours(nc)) {
            done = 1;
            file_plan(p);
        }
    } OAN_END;
    if (!done)
        sw.h_plan(nc, p);
}

/* ---- questions ----------------------------------------------------------- */

void hk_h_query(void *nc, int type, const sw_callsign *about, const sw_strs *data)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours(nc)) {
            char cs[32], arg[64] = "";
            done = 1;
            (void)sw_u8(sw.cs_string(about), cs, sizeof cs);
            if (data != NULL && data->n > 0)
                (void)sw_u8(&data->p[0], arg, sizeof arg);
            switch (sw_net_up() ? type : SW_ASK_UNKNOWN) {
            case SW_ASK_CAPS: sw_net_answer(cs, SW_ASK_FOR_CAPS); break;
            case SW_ASK_NAME: sw_net_answer(cs, SW_ASK_FOR_NAME); break;
            case SW_ASK_SERVER: sw_net_answer(cs, SW_ASK_FOR_SERVER); break;
            case SW_ASK_CONFIG: sw_net_answer(cs, SW_ASK_FOR_CONFIG); break;
            case SW_ASK_COM1: sw_net_query(cs, OA_Q_COM1, NULL); break;
            case SW_ASK_ATIS: sw_net_query(cs, OA_Q_ATIS, NULL); break;
            case SW_ASK_PLAN:
                if (arg[0] != '\0') {
                    oa_msg m;
                    message(&m, OA_MSG_PLAN_REQUEST);
                    m.target_name = arg;
                    (void)send_(&m);
                }
                break;
            default: break; /* who is a controller, public addresses and the like: openfsd has no use for them */
            }
        }
    } OAN_END;
    if (!done)
        sw.h_query(nc, type, about, data);
}

void hk_h_plane_req(void *nc, const sw_callsign *about)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours(nc)) {
            char cs[32];
            done = 1;
            if (sw_net_up())
                sw_net_answer(sw_u8(sw.cs_string(about), cs, sizeof cs), SW_ASK_FOR_PLANE);
        }
    } OAN_END;
    if (!done)
        sw.h_plane_req(nc, about);
}

/* the same question in another client's form: answered together with the first */
void hk_h_plane_req2(void *nc, const sw_callsign *about)
{
    if (!oan_enabled())
        sw.h_plane_req2(nc, about);
}
