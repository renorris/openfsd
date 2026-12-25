/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* swift's values from openfsd's and back, with swift's own constructors and getters. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sw_glue.h"

/* where a value's time stamp is (checked by the type test) */
#define SIT_TIME(s) ((char *)(s) + 0x18)

sw_str *sw_qs(sw_str *q, const char *s)
{
    if (s == NULL)
        s = "";
    return sw.q_str_utf8(q, s, (int64_t)strlen(s));
}

const char *sw_u8(const sw_str *q, char *out, size_t cap)
{
    out[0] = '\0';
    if (q != NULL && q->p != NULL && q->n > 0)
        (void)sw_utf16_to_utf8(q->p, (size_t)q->n, out, cap);
    return out;
}

void sw_strs_free(sw_strs *v)
{
    int64_t i;
    /* Qt shares lists: the one who drops the last reference (the first word) cleans up */
    if (v->d != NULL && __atomic_sub_fetch((int *)v->d, 1, __ATOMIC_ACQ_REL) == 0) {
        for (i = 0; i < v->n; i++)
            sw.q_str_dtor(&v->p[i]);
        sw.q_array_free(v->d, sizeof(sw_str), 8);
    }
    v->d = NULL;
    v->p = NULL;
    v->n = 0;
}

int sw_config_to_text(const void *parts, char *out, size_t cap)
{
    sw_json o;
    sw_doc d;
    sw_bytes b;
    int n;
    sw.parts_full_json(parts, &o);
    sw.q_doc_ctor(&d, &o);
    sw.q_doc_text(&d, &b, 1); /* compact */
    n = snprintf(out, cap, "{\"config\":%.*s}", (int)sw.q_bytes_size(&b), sw.q_bytes_data(&b));
    sw.q_bytes_dtor(&b);
    sw.q_doc_dtor(&d);
    sw.q_json_dtor(&o);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

int sw_config_from_text(const char *text, sw_json *out)
{
    const char *key = strstr(text, "\"config\""), *from = key != NULL ? strchr(key, '{') : NULL, *to = strrchr(text, '}');
    sw_bytes b;
    sw_doc d;
    if (from == NULL || to == NULL || strlen(text) > 4000)
        return -1;
    for (to--; to > from && *to != '}'; to--) {} /* without the last one, which closes the outer object */
    if (to <= from)
        return -1;
    sw.q_bytes_ctor(&b, from, (int64_t)(to - from + 1));
    sw.q_doc_parse(&d, &b, NULL);
    sw.q_doc_object(&d, out); /* empty when it was not JSON: swift ignores that */
    sw.q_doc_dtor(&d);
    sw.q_bytes_dtor(&b);
    return 0;
}

void sw_make_callsign(sw_callsign *c, const char *s, int hint)
{
    sw_str q;
    sw.cs_ctor(c, sw_qs(&q, s), hint);
    sw.q_str_dtor(&q);
}

void sw_make_situation(sw_sit *s, const char *callsign, const oa_pose *p, int64_t now, int ahead)
{
    sw_unit deg, ft, kts;
    sw_callsign cs;
    sw_coord pos;
    sw_heading hdg;
    sw_num pitch, bank, gs;
    sw_elev elev;
    sw_alt palt;
    sw_ground gnd;
    sw.u_deg(&deg);
    sw.u_ft(&ft);
    sw_make_callsign(&cs, callsign, SW_CS_AIRCRAFT);
    sw.coord_ctor(&pos, p->lat, p->lon, p->alt_ft);
    sw.heading_ctor(&hdg, p->heading, SW_TRUE, &deg);
    sw.angle_ctor(&pitch, p->pitch, &deg);
    sw.angle_ctor(&bank, p->bank, &deg);
    sw.speed_ctor(&gs, p->gs_kt, sw.u_kts(&kts));
    sw.elev_ctor(&elev);
    sw.sit_ctor(s, &cs, &pos, &hdg, &pitch, &bank, &gs, &elev);
    sw.alt_ctor(&palt, p->pressure_alt_ft, SW_MSL, SW_PRESSURE_ALT, &ft);
    sw.sit_set_palt(s, &palt);
    sw.gnd_ctor(&gnd, p->on_ground ? SW_GND_YES : SW_GND_NO, SW_GND_NETWORK);
    sw.sit_set_gnd(s, &gnd);
    sw.ts_set(SIT_TIME(s), now);
    sw.ts_set_off(SIT_TIME(s), ahead);
    sw.elev_dtor(&elev);
    sw.coord_dtor(&pos);
    sw.cs_dtor(&cs);
}

void sw_make_transponder(sw_xpdr *x, const oa_pose *p)
{
    int mode = p->xpdr == OA_XPDR_IDENT ? SW_XPDR_IDENT : p->xpdr == OA_XPDR_MODE_C ? SW_XPDR_C : SW_XPDR_STANDBY;
    int code = p->squawk, d = code, ok = code >= 0 && code <= 7777;
    for (; ok && d > 0; d /= 10)
        ok = d % 10 < 8;
    sw.xpdr_ctor(x, ok ? code : 2000, ok ? mode : SW_XPDR_STANDBY);
}

void sw_make_parts(sw_parts *out, int l, int config, int flaps, int engines, int on_ground, int64_t ms)
{
    sw_lights li;
    sw_engines en;
    int i, n = 4;
#define ON(bit) ((l & (bit)) != 0)
    sw.lights_ctor(&li, ON(OA_LIGHT_STROBE), ON(OA_LIGHT_LANDING), ON(OA_LIGHT_TAXI), ON(OA_LIGHT_BEACON),
                   ON(OA_LIGHT_NAV), ON(OA_LIGHT_LOGO), 0, 0);
#undef ON
    /* the network says which engines run, not how many there are: up to the last one that runs */
    while (n > 1 && engines != 0 && (engines & (1 << (n - 1))) == 0)
        n--;
    sw.engines_ctor(&en);
    for (i = 1; i <= n; i++) {
        sw_engine e;
        sw.engine_ctor(&e, i, (engines & (1 << (i - 1))) != 0);
        sw.engines_push(&en, &e);
    }
    if (flaps < 0) flaps = 0;
    if (flaps > 100) flaps = 100;
    sw.parts_ctor(out, &li, (config & OA_CFG_GEAR_DOWN) != 0, flaps, (config & OA_CFG_SPOILERS) != 0, &en, on_ground != 0, ms);
    sw.engines_dtor(&en);
}

void sw_make_frequency(sw_num *f, uint32_t khz)
{
    sw_unit u;
    sw.freq_ctor(f, khz / 1000.0, sw.u_mhz(&u));
}

uint32_t sw_khz(const void *f)
{
    sw_unit u;
    double v = sw.freq_value(f, sw.u_khz(&u));
    return v > 0 && v < 1e6 ? sw_channel_khz((uint32_t)(v + 0.5)) : 0;
}

static double deg_of(const void *angle)
{
    sw_unit u;
    return sw.angle_value(angle, sw.u_deg(&u));
}

static double ft_of(const void *length)
{
    sw_unit u;
    return sw.length_value(length, sw.u_ft(&u));
}

void sw_read_situation(const void *sit, oa_own *o)
{
    sw_num n;
    o->lat = deg_of(sw.sit_lat(sit, &n));
    o->lon = deg_of(sw.sit_lon(sit, &n));
    o->alt_ft = ft_of(sw.sit_alt(sit));
    o->pressure_alt_ft = ft_of(sw.sit_palt(sit));
    /* swift's null altitude has the value 0 */
    o->have_pressure_alt = o->pressure_alt_ft > -5000 && o->pressure_alt_ft < 200000 && o->pressure_alt_ft != 0;
    o->pitch = deg_of(sw.sit_pitch(sit));
    o->bank = deg_of(sw.sit_bank(sit));
    o->heading = deg_of(sw.sit_heading(sit));
    if (o->heading < 0)
        o->heading += 360;
    if ((o->have_ground = sw.sit_has_elev(sit) != 0) != 0)
        o->ground_alt_ft = ft_of(sw.sit_ground_elev(sit));
    if (sw.sit_ground_known(sit))
        o->on_ground = sw.sit_on_ground(sit);
    o->have_velocity = 0;
    o->vn = o->ve = o->vu = o->pitch_rate = o->bank_rate = o->yaw_rate = 0;
    if (sw.sit_has_velocity(sit)) {
        const void *v = sw.sit_velocity(sit);
        sw_unit mps, rad, sec;
        double lin[3], ang[3];
        sw.u_mps(&mps);
        sw.u_rad(&rad);
        sw.u_s(&sec);
        lin[0] = sw.vel_x(v, &mps);
        lin[1] = sw.vel_y(v, &mps);
        lin[2] = sw.vel_z(v, &mps);
        ang[0] = sw.vel_pitch(v, &rad, &sec);
        ang[1] = sw.vel_roll(v, &rad, &sec);
        ang[2] = sw.vel_heading(v, &rad, &sec);
        sw_own_velocity(lin, ang, o);
    }
}

void sw_read_slow(const sw_aircraft *a, oa_own *o, uint32_t com[2])
{
    const void *parts = sw.ac_parts(a);
    int mode = sw.ac_xpdr_mode(a), i, n;
    sw_lights li;
    sw_num f;
    o->squawk = sw.ac_xpdr_code(a);
    o->xpdr = mode == SW_XPDR_IDENT ? OA_XPDR_IDENT : mode == SW_XPDR_C ? OA_XPDR_MODE_C : OA_XPDR_STANDBY;
    sw.parts_lights(parts, &li);
    o->lights = (sw.light_nav(&li) ? OA_LIGHT_NAV : 0) | (sw.light_beacon(&li) ? OA_LIGHT_BEACON : 0) |
                (sw.light_strobe(&li) ? OA_LIGHT_STROBE : 0) | (sw.light_landing(&li) ? OA_LIGHT_LANDING : 0) |
                (sw.light_taxi(&li) ? OA_LIGHT_TAXI : 0) | (sw.light_logo(&li) ? OA_LIGHT_LOGO : 0);
    o->config = (sw.parts_gear(parts) ? OA_CFG_GEAR_DOWN : 0) | (sw.parts_spoilers(parts) ? OA_CFG_SPOILERS : 0);
    o->flaps = sw.parts_flaps(parts);
    o->on_ground = sw.parts_ground(parts);
    o->engines = 0;
    n = sw.parts_engines(parts);
    for (i = 1; i <= n && i <= 8; i++)
        if (sw.parts_engine_on(parts, i))
            o->engines |= 1 << (i - 1);
    com[0] = sw_khz(sw.com_active(sw.ac_com1(a), &f));
    com[1] = sw_khz(sw.com_active(sw.ac_com2(a), &f));
}

static int number(const char *s)
{
    int v = 0;
    if (s == NULL)
        return 0;
    while (*s >= '0' && *s <= '9' && v < 100000)
        v = v * 10 + (*s++ - '0');
    return v;
}

void sw_make_plan(sw_plan *out, const char *callsign, const oa_plan *p, int64_t now)
{
    sw_unit u;
    sw_callsign cs;
    sw_str s;
    sw_plan_info info;
    sw_airport apt[3];
    sw_time off[2];
    sw_num enroute, fuel, tas;
    sw_alt alt;
    sw_str route, remarks;
    char text[64];
    const char *ports[3], *times[2];
    int i, rules = SW_RULES_UNKNOWN;
    char r = p->rules != NULL ? p->rules[0] : 'I';
    switch (r) {
    case 'I': rules = SW_RULES_IFR; break;
    case 'V': rules = SW_RULES_VFR; break;
    case 'S': rules = SW_RULES_SVFR; break;
    case 'D': rules = SW_RULES_DVFR; break;
    default: break;
    }
    ports[0] = p->dep;
    ports[1] = p->dest;
    ports[2] = p->alternate;
    times[0] = p->dep_time;
    times[1] = p->act_dep_time;
    sw_make_callsign(&cs, callsign, SW_CS_AIRCRAFT);
    sw.info_ctor(&info, sw_qs(&s, p->aircraft)); /* takes the string */
    for (i = 0; i < 3; i++) {
        sw.apt_ctor(&apt[i], sw_qs(&s, ports[i]));
        sw.q_str_dtor(&s);
    }
    for (i = 0; i < 2; i++) {
        int m = sw_hhmm_minutes(times[i]);
        sw.q_dt_from_ms(&off[i], sw_minutes_to_ms(m < 0 ? 0 : m, now));
    }
    sw.time_ctor(&enroute, number(p->hrs_enroute) * 60 + number(p->min_enroute), sw.u_min(&u));
    sw.time_ctor(&fuel, number(p->hrs_fuel) * 60 + number(p->min_fuel), sw.u_min(&u));
    sw.speed_ctor(&tas, number(p->tas), sw.u_kts(&u));
    sw_plan_altitude(p->alt, rules == SW_RULES_IFR, text, sizeof text);
    sw.alt_parse(&alt, sw_qs(&s, text), 2); /* guess the separators */
    sw.q_str_dtor(&s);
    sw_qs(&route, p->route);
    sw_qs(&remarks, p->remarks);
    sw.plan_ctor(out, &cs, &info, &apt[0], &apt[1], &apt[2], &off[0], &off[1], &enroute, &fuel, &alt, &tas, rules,
                 &route, &remarks);
    sw.q_str_dtor(&remarks);
    sw.q_str_dtor(&route);
    for (i = 0; i < 2; i++)
        sw.q_dt_dtor(&off[i]);
    for (i = 0; i < 3; i++)
        sw.apt_dtor(&apt[i]);
    sw.info_dtor(&info);
    sw.cs_dtor(&cs);
}
