/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Do swift's own constructors, getters and destructors work from C? One of every value the glue uses is built,
 * read back and destroyed, between guard words. Nothing of swift's state is touched and nothing is sent.
 * tests/typetest/build.sh makes an openfsd-swift.exe that only does this. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

int sw_self_test(void);

/* ---- one of each --------------------------------------------------------- */

#define GUARD 0xA5u
#define PAD 64u

static int bad, done;

static void check(int ok, const char *what)
{
    done++;
    if (!ok) {
        bad++;
        oan_log("types: WRONG: %s", what);
    }
}

static int near_(double a, double b, double eps) { return fabs(a - b) <= eps; }

static void near_check(double got, double want, double eps, const char *what)
{
    done++;
    if (!near_(got, want, eps)) {
        bad++;
        oan_log("types: WRONG: %s: %.12g, not %.12g", what, got, want);
    }
}

static int text_is(const sw_str *s, const char *want)
{
    char b[512];
    if (s == NULL || s->n < 0 || s->n > 400 || (s->n > 0 && s->p == NULL))
        return 0;
    (void)sw_utf16_to_utf8(s->p, (size_t)s->n, b, sizeof b);
    return strcmp(b, want) == 0;
}

/* A value between guard words. at() gives it filled with a pattern, so that bytes nobody wrote show. */
#define VALUE(type, name)                                                      \
    struct { unsigned char before[PAD]; type v; unsigned char after[PAD]; } name; \
    memset(&name, GUARD, sizeof name)
#define GUARDS(name) check(guards(name.before) && guards(name.after), #name ": guard words")

static int guards(const unsigned char *p)
{
    size_t i;
    for (i = 0; i < PAD; i++)
        if (p[i] != GUARD)
            return 0;
    return 1;
}

static sw_str *str(sw_str *out, const char *s) { return sw.q_str_utf8(out, s, (int64_t)strlen(s)); }

static void quantities(void)
{
    sw_unit u;
    VALUE(sw_num, n);
    VALUE(sw_alt, alt);
    VALUE(sw_heading, hdg);
    VALUE(sw_velocity, vel);
    sw.angle_ctor(&n.v, 90, sw.u_deg(&u));
    near_check(sw.angle_value(&n.v, sw.u_rad(&u)), 1.5707963267949, 1e-9, "90 degrees in radians");
    GUARDS(n);
    sw.speed_ctor(&n.v, 100, sw.u_kts(&u));
    near_check(sw.speed_value(&n.v, sw.u_mps(&u)), 51.4444, 1e-3, "100 kt in m/s");
    sw.length_ctor(&n.v, 1, sw.u_nm(&u));
    near_check(sw.length_value(&n.v, sw.u_ft(&u)), 6076.115, 1e-2, "1 nm in ft");
    sw.freq_ctor(&n.v, 118.6, sw.u_mhz(&u));
    near_check(sw.freq_value(&n.v, sw.u_khz(&u)), 118600, 1e-6, "118.6 MHz in kHz");
    sw.time_ctor(&n.v, 90, sw.u_min(&u));
    near_check(sw.time_value(&n.v, sw.u_s(&u)), 5400, 1e-6, "90 min in s");
    sw.alt_ctor(&alt.v, 12345.678, SW_MSL, SW_TRUE_ALT, sw.u_ft(&u));
    near_check(sw.length_value(&alt.v, sw.u_ft(&u)), 12345.678, 1e-6, "altitude");
    GUARDS(alt);
    sw.heading_ctor(&hdg.v, 271.25, SW_TRUE, sw.u_deg(&u));
    near_check(sw.angle_value(&hdg.v, sw.u_deg(&u)), 271.25, 1e-9, "heading");
    GUARDS(hdg);
    {
        sw_unit speed, angle, second;
        sw.vel_ctor(&vel.v, 1, 2, 3, sw.u_mps(&speed), 0.1, 0.2, 0.3, sw.u_rad(&angle), sw.u_s(&second));
        near_check(sw.vel_x(&vel.v, sw.u_mps(&speed)), 1, 1e-9, "velocity x");
        near_check(sw.vel_y(&vel.v, sw.u_mps(&speed)), 2, 1e-9, "velocity y");
        near_check(sw.vel_z(&vel.v, sw.u_mps(&speed)), 3, 1e-9, "velocity z");
        near_check(sw.vel_pitch(&vel.v, sw.u_rad(&angle), sw.u_s(&second)), 0.1, 1e-9, "pitch rate");
        near_check(sw.vel_roll(&vel.v, sw.u_rad(&angle), sw.u_s(&second)), 0.2, 1e-9, "roll rate");
        near_check(sw.vel_heading(&vel.v, sw.u_rad(&angle), sw.u_s(&second)), 0.3, 1e-9, "yaw rate");
        GUARDS(vel);
    }
}

static void situations(void)
{
    sw_unit u;
    sw_str s;
    sw_num pitch, bank, gs, lat, lon;
    sw_ground gnd;
    sw_alt palt;
    int64_t now = sw.q_now_ms();
    int corr = -1;
    VALUE(sw_callsign, cs);
    VALUE(sw_coord, pos);
    VALUE(sw_elev, elev);
    VALUE(sw_heading, hdg);
    VALUE(sw_sit, sit);
    VALUE(sw_sit, copy);
    VALUE(sw_xpdr, xp);
    VALUE(sw_result, res);
    sw.cs_ctor(&cs.v, str(&s, "EIN123"), SW_CS_AIRCRAFT);
    sw.q_str_dtor(&s);
    check(text_is(sw.cs_string(&cs.v), "EIN123"), "callsign");
    GUARDS(cs);
    sw.coord_ctor(&pos.v, 53.421234567, -6.270123456, 3500);
    GUARDS(pos);
    sw.elev_ctor(&elev.v);
    GUARDS(elev);
    sw.heading_ctor(&hdg.v, 100, SW_TRUE, sw.u_deg(&u));
    sw.angle_ctor(&pitch, -2.5, sw.u_deg(&u));
    sw.angle_ctor(&bank, 25, sw.u_deg(&u));
    sw.speed_ctor(&gs, 180, sw.u_kts(&u));
    sw.sit_ctor(&sit.v, &cs.v, &pos.v, &hdg.v, &pitch, &bank, &gs, &elev.v);
    GUARDS(sit);
    near_check(sw.angle_value(sw.sit_lat(&sit.v, &lat), sw.u_deg(&u)), 53.421234567, 1e-9, "situation: latitude");
    near_check(sw.angle_value(sw.sit_lon(&sit.v, &lon), sw.u_deg(&u)), -6.270123456, 1e-9, "situation: longitude");
    near_check(sw.length_value(sw.sit_alt(&sit.v), sw.u_ft(&u)), 3500, 1e-6, "situation: altitude");
    near_check(sw.angle_value(sw.sit_heading(&sit.v), sw.u_deg(&u)), 100, 1e-9, "situation: heading");
    near_check(sw.angle_value(sw.sit_pitch(&sit.v), sw.u_deg(&u)), -2.5, 1e-9, "situation: pitch");
    near_check(sw.angle_value(sw.sit_bank(&sit.v), sw.u_deg(&u)), 25, 1e-9, "situation: bank");
    near_check(sw.speed_value(sw.sit_gs(&sit.v), sw.u_kts(&u)), 180, 1e-9, "situation: ground speed");
    check(text_is(sw.cs_string(sw.sit_callsign(&sit.v)), "EIN123"), "situation: callsign");
    check(!sw.sit_is_null(&sit.v), "situation: not null");
    check(!sw.sit_has_elev(&sit.v), "situation: no elevation");
    sw.alt_ctor(&palt, 3611, SW_MSL, SW_PRESSURE_ALT, sw.u_ft(&u));
    sw.sit_set_palt(&sit.v, &palt);
    near_check(sw.length_value(sw.sit_palt(&sit.v), sw.u_ft(&u)), 3611, 1e-6, "situation: pressure altitude");
    sw.gnd_ctor(&gnd, SW_GND_YES, SW_GND_NETWORK);
    sw.sit_set_gnd(&sit.v, &gnd);
    check(sw.sit_ground_known(&sit.v) && sw.sit_on_ground(&sit.v), "situation: on the ground");
    sw.gnd_factor_ctor(&gnd, 0.5);
    sw.sit_set_gnd(&sit.v, &gnd);
    check(!sw.sit_on_ground(&sit.v), "situation: half way is not on the ground");
    sw.ts_set((char *)&sit.v + 0x18, now);
    sw.ts_set_off((char *)&sit.v + 0x18, 1500);
    check(sw.ts_get((char *)&sit.v + 0x18) == now && sw.ts_get_adj((char *)&sit.v + 0x18) == now + 1500, "situation: time");
    sw.sit_copy(&copy.v, &sit.v);
    GUARDS(copy);
    check(sw.ts_get_adj((char *)&copy.v + 0x18) == now + 1500, "situation: a copy keeps the time");
    /* the setters used on every frame */
    sw.coord_dtor(&pos.v);
    sw.coord_ctor(&pos.v, -33.9, 151.2, 700);
    sw.sit_set_pos(&copy.v, &pos.v);
    sw.alt_ctor(&palt, 701, SW_MSL, SW_TRUE_ALT, sw.u_ft(&u));
    sw.sit_set_alt(&copy.v, &palt);
    sw.angle_ctor(&pitch, 5, sw.u_deg(&u));
    sw.sit_set_pitch(&copy.v, &pitch);
    sw.angle_ctor(&bank, -30, sw.u_deg(&u));
    sw.sit_set_bank(&copy.v, &bank);
    sw.heading_ctor(&hdg.v, 359.5, SW_TRUE, sw.u_deg(&u));
    sw.sit_set_heading(&copy.v, &hdg.v);
    sw.speed_ctor(&gs, 250, sw.u_kts(&u));
    sw.sit_set_gs(&copy.v, &gs);
    near_check(sw.angle_value(sw.sit_lat(&copy.v, &lat), sw.u_deg(&u)), -33.9, 1e-9, "setters: latitude");
    near_check(sw.angle_value(sw.sit_lon(&copy.v, &lon), sw.u_deg(&u)), 151.2, 1e-9, "setters: longitude");
    near_check(sw.length_value(sw.sit_alt(&copy.v), sw.u_ft(&u)), 701, 1e-6, "setters: altitude");
    near_check(sw.angle_value(sw.sit_pitch(&copy.v), sw.u_deg(&u)), 5, 1e-9, "setters: pitch");
    near_check(sw.angle_value(sw.sit_bank(&copy.v), sw.u_deg(&u)), -30, 1e-9, "setters: bank");
    near_check(sw.angle_value(sw.sit_heading(&copy.v), sw.u_deg(&u)), -0.5, 1e-9, "setters: heading"); /* swift keeps -180..180 */
    near_check(sw.speed_value(sw.sit_gs(&copy.v), sw.u_kts(&u)), 250, 1e-9, "setters: ground speed");
    near_check(sw.length_value(sw.sit_corrected(&copy.v, &palt, 1, &corr), sw.u_ft(&u)), 701, 1e-6, "no elevation: no correction");
    near_check(sw.angle_value(sw.sit_lat(&sit.v, &lat), sw.u_deg(&u)), 53.421234567, 1e-9, "the original did not change");
    /* the interpolator's result, whose size has no type record */
    sw.res_ctor(&res.v);
    GUARDS(res);
    {
        const unsigned char *p = (const unsigned char *)&res.v;
        size_t n = sizeof res.v;
        while (n > 0 && p[n - 1] == GUARD)
            n--;
        oan_log("types: the interpolation result has about %u bytes", (unsigned)n);
        check(n < sizeof res.v - 64, "interpolation result: fits");
    }
    check(sw.sit_is_null(sw.res_situation(&res.v)), "interpolation result: empty at first");
    check(!sw.ist_valid(sw.res_status(&res.v)), "interpolation result: not valid at first");
    {
        void *in = (void *)(uintptr_t)sw.res_situation(&res.v), *st = (void *)(uintptr_t)sw.res_status(&res.v);
        sw.sit_set_callsign(in, &cs.v);
        sw.sit_set_pos(in, &pos.v);
        sw.sit_set_alt(in, &palt);
        sw.sit_set_pitch(in, &pitch);
        sw.sit_set_bank(in, &bank);
        sw.sit_set_heading(in, &hdg.v);
        sw.sit_set_gs(in, &gs);
        sw.ist_check(st, 1, in);
        check(!sw.sit_is_null(in) && sw.ist_valid(st), "interpolation result: valid after the setters");
        near_check(sw.angle_value(sw.sit_lon(in, &lon), sw.u_deg(&u)), 151.2, 1e-9, "interpolation result: longitude");
    }
    sw.res_dtor(&res.v);
    GUARDS(res);
    sw.xpdr_ctor(&xp.v, 7000, SW_XPDR_C);
    GUARDS(xp);
    sw.sit_dtor(&copy.v);
    sw.sit_dtor(&sit.v);
    sw.elev_dtor(&elev.v);
    sw.coord_dtor(&pos.v);
    sw.cs_dtor(&cs.v);
    GUARDS(sit);
}

static void parts(void)
{
    sw_engine e;
    sw_lights back;
    sw_json json;
    int i;
    VALUE(sw_lights, li);
    VALUE(sw_engines, en);
    VALUE(sw_parts, pa);
    sw.lights_ctor(&li.v, 1, 0, 1, 0, 1, 0, 1, 0);
    GUARDS(li);
    sw.engines_ctor(&en.v);
    for (i = 1; i <= 3; i++) {
        sw.engine_ctor(&e, i, i != 2);
        sw.engines_push(&en.v, &e);
    }
    GUARDS(en);
    sw.parts_ctor(&pa.v, &li.v, 1, 40, 0, &en.v, 1, 1766500000000LL);
    GUARDS(pa);
    sw.parts_lights(&pa.v, &back);
    check(sw.light_strobe(&back) && !sw.light_landing(&back) && sw.light_taxi(&back) && !sw.light_beacon(&back) &&
          sw.light_nav(&back) && !sw.light_logo(&back), "parts: lights");
    check(sw.parts_gear(&pa.v) && !sw.parts_spoilers(&pa.v) && sw.parts_ground(&pa.v), "parts: gear, spoilers, ground");
    check(sw.parts_flaps(&pa.v) == 40, "parts: flaps");
    check(sw.parts_engines(&pa.v) == 3 && sw.parts_engine_on(&pa.v, 1) && !sw.parts_engine_on(&pa.v, 2) &&
          sw.parts_engine_on(&pa.v, 3), "parts: engines");
    sw.parts_full_json(&pa.v, &json);
    check(json.p != NULL, "parts: JSON");
    sw.q_json_dtor(&json);
    sw.parts_dtor(&pa.v);
    sw.engines_dtor(&en.v);
    GUARDS(pa);
}

static void texts(void)
{
    sw_unit u;
    sw_str s, s2, s3, s4;
    sw_num freq;
    sw_callsign from, to;
    int corr = 0;
    (void)corr;
    VALUE(sw_text, t);
    VALUE(sw_text, r);
    VALUE(sw_texts, l);
    VALUE(sw_info, info);
    VALUE(sw_user, user);
    VALUE(sw_setup, setup);
    VALUE(sw_server, server);
    VALUE(sw_status, st);
    VALUE(sw_msg, msg);
    sw.cs_ctor(&from, str(&s, "EIDW_TWR"), SW_CS_ATC);
    sw.q_str_dtor(&s);
    sw.cs_ctor(&to, str(&s, "EIN123"), SW_CS_AIRCRAFT);
    sw.q_str_dtor(&s);
    str(&s, "Gr\xc3\xbc\xc3\x9f Gott \xe2\x9c\x88");
    sw.txt_private(&t.v, &s, &from, &to);
    GUARDS(t);
    check(!sw.txt_is_radio(&t.v) && text_is(sw.txt_text(&t.v), "Gr\xc3\xbc\xc3\x9f Gott \xe2\x9c\x88"), "private text");
    check(text_is(sw.cs_string(sw.txt_to(&t.v)), "EIN123"), "private text: recipient");
    sw.freq_ctor(&freq, 118.6, sw.u_mhz(&u));
    sw.txt_radio(&r.v, &s, &freq, &from);
    GUARDS(r);
    check(sw.txt_is_radio(&r.v), "radio text");
    near_check(sw.freq_value(sw.txt_freq(&r.v), sw.u_khz(&u)), 118600, 1e-3, "radio text: frequency");
    sw.ts_set((char *)&r.v + 0x10, 1766500000000LL);
    check(sw.ts_get((char *)&r.v + 0x10) == 1766500000000LL, "radio text: time");
    sw.txts_ctor(&l.v, &r.v);
    GUARDS(l);
    check(sw.txts_size(&l.v) == 1 && sw.txt_is_radio(sw.txts_at(&l.v, 0)), "text list");
    sw.txts_dtor(&l.v);
    sw.txt_dtor(&r.v);
    sw.txt_dtor(&t.v);
    sw.atis_ctor(&info.v, SW_INFO_ATIS, &s);
    GUARDS(info);
    sw.atis_dtor(&info.v);
    sw.q_str_dtor(&s);
    str(&s, "15");
    str(&s2, "Test Pilot");
    str(&s3, "");
    str(&s4, "x");
    sw.user_ctor(&user.v, &s, &s2, &s3, &s4, &to);
    GUARDS(user);
    sw.setup_ctor(&setup.v, 0);
    GUARDS(setup);
    sw.server_ctor(&server.v, &s2, &s2, &s, 6809, &user.v, &setup.v, sw.eco_private(), SW_SERVER_FSD, 1);
    GUARDS(server);
    sw.server_dtor(&server.v);
    sw.setup_dtor(&setup.v);
    sw.user_dtor(&user.v);
    sw.q_str_dtor(&s4);
    sw.q_str_dtor(&s3);
    sw.q_str_dtor(&s2);
    sw.q_str_dtor(&s);
    sw.status_ctor(&st.v, SW_CONNECTED);
    check(sw.status_get(&st.v) == SW_CONNECTED, "connection status");
    GUARDS(st);
    sw.msg_text(&msg.v, SW_SAY_INFO, str(&s, "openfsd: type test"));
    GUARDS(msg);
    sw.msg_dtor(&msg.v);
    sw.q_str_dtor(&s);
    sw.cs_dtor(&from);
    sw.cs_dtor(&to);
}

static void plans(void)
{
    sw_unit u;
    sw_str s, route, remarks, back;
    sw_callsign cs;
    sw_airport dep, dest, alternate;
    sw_time off, off2;
    sw_num enroute, fuel, tas;
    sw_alt alt, parsed;
    int64_t t0 = 1766500020000LL;
    VALUE(sw_plan_info, info);
    VALUE(sw_plan_info, info2);
    VALUE(sw_plan, plan);
    sw.cs_ctor(&cs, str(&s, "EIN123"), SW_CS_AIRCRAFT);
    sw.q_str_dtor(&s);
    sw.apt_ctor(&dep, str(&s, "EIDW"));
    sw.q_str_dtor(&s);
    sw.apt_ctor(&dest, str(&s, "EGLL"));
    sw.q_str_dtor(&s);
    sw.apt_ctor(&alternate, str(&s, "EGKK"));
    sw.q_str_dtor(&s);
    sw.info_ctor(&info.v, str(&s, "A320/L")); /* takes the string */
    GUARDS(info);
    sw.q_dt_from_ms(&off, t0);
    sw.q_dt_from_ms(&off2, t0 + 60000);
    sw.time_ctor(&enroute, 65, sw.u_min(&u));
    sw.time_ctor(&fuel, 180, sw.u_min(&u));
    sw.speed_ctor(&tas, 440, sw.u_kts(&u));
    sw.alt_parse(&parsed, str(&s, "FL240"), 2);
    sw.q_str_dtor(&s);
    near_check(sw.length_value(&parsed, sw.u_ft(&u)), 24000, 1, "FL240 parsed");
    sw.alt_ctor(&alt, 24000, SW_MSL, SW_PRESSURE_ALT, sw.u_ft(&u));
    str(&route, "LIFFY L975 WAL");
    str(&remarks, "/V/ TEST");
    sw.plan_ctor(&plan.v, &cs, &info.v, &dep, &dest, &alternate, &off, &off2, &enroute, &fuel, &parsed, &tas, SW_RULES_IFR, &route, &remarks);
    GUARDS(plan);
    check(sw.plan_rules(&plan.v) == SW_RULES_IFR, "plan: rules");
    check(text_is(sw.apt_string(sw.plan_dep(&plan.v)), "EIDW") && text_is(sw.apt_string(sw.plan_dest(&plan.v)), "EGLL") &&
          text_is(sw.apt_string(sw.plan_alt_apt(&plan.v)), "EGKK"), "plan: airports");
    check(text_is(sw.plan_route(&plan.v), "LIFFY L975 WAL") && text_is(sw.plan_remarks(&plan.v), "/V/ TEST"), "plan: route, remarks");
    near_check(sw.speed_value(sw.plan_tas(&plan.v), sw.u_kts(&u)), 440, 1e-6, "plan: speed");
    near_check(sw.time_value(sw.plan_enroute(&plan.v), sw.u_min(&u)), 65, 1e-6, "plan: time enroute");
    near_check(sw.time_value(sw.plan_fuel(&plan.v), sw.u_min(&u)), 180, 1e-6, "plan: fuel");
    near_check(sw.length_value(sw.plan_altitude(&plan.v), sw.u_ft(&u)), 24000, 1, "plan: altitude");
    check(sw.q_dt_to_ms(sw.plan_off_plan(&plan.v)) == t0 && sw.q_dt_to_ms(sw.plan_off_actual(&plan.v)) == t0 + 60000, "plan: times");
    sw.alt_fp_string(sw.plan_altitude(&plan.v), &back);
    check(back.n > 0, "plan: altitude as text");
    {
        char b[64];
        (void)sw_utf16_to_utf8(back.p, (size_t)back.n, b, sizeof b);
        oan_log("types: a filed altitude of 24000 ft is written \"%s\"", b);
    }
    sw.q_str_dtor(&back);
    sw.plan_info(&plan.v, &info2.v);
    GUARDS(info2);
    sw.info_faa(&info2.v, &back);
    {
        char b[64];
        (void)sw_utf16_to_utf8(back.p, (size_t)back.n, b, sizeof b);
        oan_log("types: the aircraft \"A320/L\" is written \"%s\"", b);
        check(strstr(b, "A320") != NULL, "plan: aircraft");
    }
    sw.q_str_dtor(&back);
    sw.info_dtor(&info2.v);
    sw.plan_dtor(&plan.v);
    sw.info_dtor(&info.v);
    sw.q_str_dtor(&route);
    sw.q_str_dtor(&remarks);
    sw.q_dt_dtor(&off);
    sw.q_dt_dtor(&off2);
    sw.apt_dtor(&dep);
    sw.apt_dtor(&dest);
    sw.apt_dtor(&alternate);
    sw.cs_dtor(&cs);
    GUARDS(plan);
}

/* What the voice part gives to swift: a set of callsigns from a list that is ours, with a view for its data. */
static void callsign_sets(void)
{
    sw_str s[3];
    sw_strs list;
    int i;
    VALUE(sw_callsigns, some);
    VALUE(sw_callsigns, none);
    (void)str(&s[0], "EIN123");
    (void)str(&s[1], "BAW7");
    (void)str(&s[2], "EIN123");
    list.d = NULL;
    list.p = s;
    list.n = 3;
    sw.set_ctor(&some.v, &list, SW_CS_ANY);
    list.n = 0;
    sw.set_ctor(&none.v, &list, SW_CS_ANY);
    GUARDS(some);
    GUARDS(none);
    for (i = 0; i < 3; i++) { /* they are copies: ours are still ours */
        check(text_is(&s[i], i == 1 ? "BAW7" : "EIN123"), "set of callsigns: the list");
        sw.q_str_dtor(&s[i]);
    }
    sw.set_dtor(&some.v);
    sw.set_dtor(&none.v);
    GUARDS(some);
    GUARDS(none);
}

int sw_self_test(void)
{
    static const struct { const char *name; void (*run)(void); } all[] = {
        {"quantities", quantities}, {"situations", situations}, {"parts", parts}, {"texts", texts}, {"plans", plans},
        {"callsign sets", callsign_sets},
    };
    size_t i;
    int k;
    char why[300];
    bad = done = 0;
    if (sw_check_sizes(why, sizeof why) != 0) {
        oan_log("types: WRONG: %s", why);
        return 1;
    }
    oan_log("types: all sizes are as expected");
    for (i = 0; i < sizeof all / sizeof all[0]; i++) {
        oan_log("types: %s", all[i].name); /* before it, so that a fault has a place */
        for (k = 0; k < 100; k++) /* a wrong destructor shows on repetition */
            all[i].run();
    }
    oan_log("types: %d checks, %d wrong", done, bad);
    return bad;
}
