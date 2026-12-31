/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's view model (src/gui/model.c), settings file
 * (src/gui/settings.c) and screenshot writer (src/gui/png.c): text
 * formatting, globe projection round trips, pan and zoom, label placement,
 * chat routing, client core events into state, picking, filtering, redraw
 * pacing. No window, socket or clock. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "gui/model.h"
#include "gui/png.h"
#include "gui/settings.h"
#include "text/gui.h"

/* ---- text ---------------------------------------------------------------------------------- */

static void test_text(void)
{
    char b[32], small[6];
    gm_str s;
    uint32_t khz = 0;
    T_CASE("gui text: numbers without printf, truncation, sanitizing");
    gm_str_init(&s, b, sizeof b);
    gm_str_u64(&s, 0);
    gm_str_putc(&s, ' ');
    gm_str_u64(&s, 18446744073709551615ull);
    T_EQ_STR(b, "0 18446744073709551615");
    gm_str_init(&s, b, sizeof b);
    gm_str_i64(&s, -42);
    gm_str_putc(&s, ' ');
    gm_str_i64(&s, (int64_t)(-9223372036854775807LL - 1));
    T_EQ_STR(b, "-42 -9223372036854775808");
    gm_str_init(&s, b, sizeof b);
    gm_str_fixed(&s, 50.033333, 4);
    gm_str_putc(&s, ' ');
    gm_str_fixed(&s, -8.5, 1);
    gm_str_putc(&s, ' ');
    gm_str_fixed(&s, 2.5, 0);
    gm_str_putc(&s, ' ');
    gm_str_fixed(&s, -0.0001, 2);
    T_EQ_STR(b, "50.0333 -8.5 3 0.00");
    gm_str_init(&s, b, sizeof b);
    gm_str_hex(&s, 0x0001ae1fc1817ba6ull, 16);
    gm_str_putc(&s, ' ');
    gm_str_zpad(&s, 7, 3);
    T_EQ_STR(b, "0001ae1fc1817ba6 007");
    /* cut at the end, still terminated */
    gm_str_init(&s, small, sizeof small);
    gm_str_puts(&s, "ABCDEFGH");
    T_EQ_STR(small, "ABCDE");
    T_EQ_INT(s.n, 5);
    /* control bytes from the network are never shown */
    gm_str_init(&s, b, sizeof b);
    gm_str_text(&s, "a\r\nb\x1b[2Jc\x7f", 10);
    T_EQ_STR(b, "a??b?[2Jc?");
    /* frequencies */
    gm_str_init(&s, b, sizeof b);
    gm_fmt_freq(&s, 122800);
    gm_str_putc(&s, ' ');
    gm_fmt_freq(&s, 118005);
    T_EQ_STR(b, "122.800 118.005");
    T_EQ_INT(gm_parse_freq("122.8", &khz), 0);
    T_EQ_INT(khz, 122800);
    T_EQ_INT(gm_parse_freq("121.725", &khz), 0);
    T_EQ_INT(khz, 121725);
    T_EQ_INT(gm_parse_freq("122800", &khz), 0);
    T_EQ_INT(khz, 122800);
    T_EQ_INT(gm_parse_freq("122.8000", &khz), -1);
    T_EQ_INT(gm_parse_freq("12x.8", &khz), -1);
    T_EQ_INT(gm_parse_freq("", &khz), -1);
}

/* ---- the map ------------------------------------------------------------------------------- */

static void test_projection(void)
{
    static const double centres[][2] = {{0, 0}, {53.42, -6.27}, {-33.9, 151.2}, {70, -150}, {10, 179.9}, {-60, -0.5}};
    static const double dists[] = {0.5, 10, 250, 1500, 4000, 5300};
    const double R = 180.0 / 3.14159265358979323846 * 60.0; /* nm per radian */
    gm_view v;
    size_t c, d;
    int b, ok_rt = 1, ok_dist = 1, ok_north = 1, ok_far = 1;
    double worst = 0;
    T_CASE("gui map: orthographic (globe) projection round trips");
    for (c = 0; c < sizeof centres / sizeof centres[0]; c++) {
        gm_view_init(&v, centres[c][0], centres[c][1], 100.0, 1200, 800);
        for (d = 0; d < sizeof dists / sizeof dists[0]; d++) {
            for (b = 0; b < 360; b += 15) {
                double lat, lon, lat2, lon2, dx, dy, r, dl;
                float x, y;
                gm_destination(v.lat0, v.lon0, (double)b, dists[d], &lat, &lon);
                if (gm_project(&v, lat, lon, &x, &y) != 0) {
                    ok_rt = 0;
                    continue;
                }
                gm_unproject(&v, x, y, &lat2, &lon2);
                dl = fabs(lon2 - lon);
                if (dl > 180.0)
                    dl = 360.0 - dl;
                /* float screen coordinates: about 1e-7 of the distance */
                if (fabs(lat2 - lat) > 1e-3 || dl * cos(lat * 3.14159265358979 / 180.0) > 1e-3)
                    ok_rt = 0;
                if (fabs(lat2 - lat) > worst)
                    worst = fabs(lat2 - lat);
                /* d nm from the centre is sin(d / R) * R out on the screen */
                dx = (double)x - 600.0;
                dy = (double)y - 400.0;
                r = sqrt(dx * dx + dy * dy) / v.ppnm;
                if (fabs(r - R * sin(dists[d] / R)) > dists[d] * 1e-5 + 0.01)
                    ok_dist = 0;
                /* north is up and east is right at the centre */
                if (b == 0 && dists[d] <= 250 && (fabs(dx) > 0.01 || dy >= 0))
                    ok_north = 0;
                if (b == 90 && dists[d] <= 10 && (dx <= 0 || fabs(dy) > 0.5))
                    ok_north = 0;
            }
        }
        /* the far side has no position */
        for (b = 0; b < 360; b += 15) {
            double lat, lon;
            float x, y;
            gm_destination(v.lat0, v.lon0, (double)b, 5500.0, &lat, &lon);
            if (gm_project(&v, lat, lon, &x, &y) != -1)
                ok_far = 0;
        }
    }
    T_ASSERT(ok_rt);
    T_ASSERT(ok_dist);
    T_ASSERT(ok_north);
    T_ASSERT(ok_far);
    T_ASSERT(worst < 1e-3);
    /* the centre is the viewport's middle, also when the viewport moves */
    gm_view_init(&v, 50, 8, 40, 800, 600);
    gm_view_set_rect(&v, 100, 50, 800, 600);
    {
        float x, y;
        double lat, lon;
        double r;
        T_EQ_INT(gm_project(&v, 50, 8, &x, &y), 0);
        T_ASSERT(fabsf(x - 500.0f) < 0.001f && fabsf(y - 350.0f) < 0.001f);
        T_EQ_INT(gm_unproject(&v, 500, 350, &lat, &lon), 0);
        T_ASSERT(fabs(lat - 50) < 1e-9 && fabs(lon - 8) < 1e-9);
        /* the antipode has no position */
        T_EQ_INT(gm_project(&v, -50, -172, &x, &y), -1);
        /* range: 40 nm (great circle) to the nearer edge */
        T_ASSERT(fabs(v.ppnm - 300.0 / (R * sin(40.0 / R))) < 1e-9);
        T_ASSERT(fabs(gm_view_radius_nm(&v) - R * asin(500.0 / v.ppnm / R)) < 1e-9);
        T_ASSERT(fabs(gm_view_range_nm(&v) - 40.0) < 1e-9);
        T_EQ_INT(gm_view_whole(&v), 0);
        T_ASSERT(fabs(gm_globe_px(&v) - R * v.ppnm) < 1e-9);
        /* ranges round trip up to the horizon and past it (the whole globe) */
        for (r = 100.0; r < 9000.0; r += 700.0) {
            gm_view_init(&v, 50, 8, r, 800, 600);
            if (fabs(gm_view_range_nm(&v) - r) > 1e-6)
                break;
            if (gm_view_whole(&v) != (r > R * 3.14159265358979323846 / 2.0))
                break;
            /* the farthest corner is at most the horizon */
            if (gm_view_radius_nm(&v) > R * 3.14159265358979323846 / 2.0 + 1e-9)
                break;
        }
        T_ASSERT(r >= 9000.0);
        /* off the globe: the point on its edge in that direction, and -1 */
        gm_view_init(&v, 0, 0, 8000, 800, 600);
        T_EQ_INT(gm_unproject(&v, 795, 300, &lat, &lon), -1);
        T_ASSERT(fabs(lat) < 1e-6 && fabs(lon - 90.0) < 1e-6);
        T_EQ_INT(gm_unproject(&v, 450, 300, &lat, &lon), 0);
        T_ASSERT(lon > 0.0 && lon < 90.0);
    }
    /* binary angles */
    T_EQ_INT(gm_lat_bin(-90.0), 0);
    T_EQ_INT(gm_lat_bin(0.0), V2_LAT_EQUATOR);
    T_EQ_INT(gm_lat_bin(90.0), V2_LAT_MAX);
    T_ASSERT(fabs(gm_lat_deg(gm_lat_bin(51.4775)) - 51.4775) < 1e-6);
    T_ASSERT(fabs(gm_lon_deg(gm_lon_bin(-0.4614)) + 0.4614) < 1e-6);
    T_ASSERT(fabs(gm_lon_deg(gm_lon_bin(179.99)) - 179.99) < 1e-6);
    T_ASSERT(fabs(gm_lon_deg(gm_lon_bin(190.0)) + 170.0) < 1e-6);
    /* distance and bearing */
    T_ASSERT(fabs(gm_dist_nm(0, 0, 1, 0) - 60.0) < 0.01);
    T_ASSERT(fabs(gm_bearing_deg(0, 0, 0, 1) - 90.0) < 1e-6);
    T_ASSERT(fabs(gm_dist_nm(51.47, -0.46, 40.64, -73.78) - 2992.0) < 5.0); /* LHR-JFK */
}

static void test_pan_zoom(void)
{
    gm_view v;
    double lat, lon, la2, lo2;
    float x, y;
    int i, ok = 1;
    T_CASE("gui map: zoom keeps the point under the cursor, pan follows the drag");
    gm_view_init(&v, 53.42, -6.27, 40, 1000, 700);
    gm_unproject(&v, 830, 120, &lat, &lon);
    for (i = 0; i < 20; i++) {
        gm_view_zoom(&v, i % 3 == 2 ? 0.7 : 1.25, 830, 120);
        if (gm_project(&v, lat, lon, &x, &y) != 0 || fabsf(x - 830.0f) > 0.05f || fabsf(y - 120.0f) > 0.05f)
            ok = 0;
    }
    T_ASSERT(ok);
    /* clamped */
    for (i = 0; i < 100; i++)
        gm_view_zoom(&v, 2.0, 500, 350);
    T_ASSERT(v.ppnm <= GM_PPNM_MAX);
    for (i = 0; i < 100; i++)
        gm_view_zoom(&v, 0.5, 500, 350);
    T_ASSERT(v.ppnm >= GM_PPNM_MIN);
    /* off the globe the zoom is about the centre: the globe does not spin */
    gm_view_init(&v, 53.42, -6.27, 7000, 1000, 700);
    gm_view_zoom(&v, 0.8, 990, 20);
    T_ASSERT(fabs(v.lat0 - 53.42) < 1e-9 && fabs(v.lon0 - -6.27) < 1e-9);
    gm_view_zoom(&v, 1.25, 990, 20);
    T_ASSERT(fabs(v.lat0 - 53.42) < 1e-9 && fabs(v.lon0 - -6.27) < 1e-9);
    /* pan */
    gm_view_init(&v, 53.42, -6.27, 40, 1000, 700);
    gm_unproject(&v, 300, 400, &lat, &lon);
    gm_view_pan(&v, 120, -45);
    T_EQ_INT(gm_project(&v, lat, lon, &x, &y), 0);
    T_ASSERT(fabsf(x - 420.0f) < 0.5f && fabsf(y - 355.0f) < 0.5f);
    gm_unproject(&v, 500, 350, &la2, &lo2);
    T_ASSERT(fabs(la2 - v.lat0) < 1e-9 && fabs(lo2 - v.lon0) < 1e-9);
    /* grid and rings get coarser as the map zooms out */
    {
        double g1 = gm_grid_step_deg(&v), r1 = gm_ring_step_nm(&v);
        gm_view_zoom(&v, 0.1, 500, 350);
        T_ASSERT(gm_grid_step_deg(&v) > g1);
        T_ASSERT(gm_ring_step_nm(&v) > r1);
        T_ASSERT(gm_ring_step_nm(&v) * v.ppnm >= 70.0);
    }
}

/* ---- labels ----------------------------------------------------------------------------------- */

static float total_overlap(const gm_label *ls, size_t n)
{
    size_t i, j;
    float t = 0;
    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++) {
            float w = fminf(ls[i].lx + ls[i].w, ls[j].lx + ls[j].w) - fmaxf(ls[i].lx, ls[j].lx);
            float h = fminf(ls[i].ly + ls[i].h, ls[j].ly + ls[j].h) - fmaxf(ls[i].ly, ls[j].ly);
            if (w > 0 && h > 0)
                t += w * h;
        }
    return t;
}

static void label_at(gm_label *l, float x, float y)
{
    memset(l, 0, sizeof *l);
    l->x = x;
    l->y = y;
    l->w = 60;
    l->h = 30;
    l->prev = -1;
}

static void test_labels(void)
{
    gm_label ls[12];
    size_t i;
    T_CASE("gui map: data block placement");
    /* alone: upper right */
    label_at(&ls[0], 400, 300);
    gm_place_labels(ls, 1, 0, 0, 800, 600, 6, 4);
    T_EQ_INT(ls[0].slot, 0);
    T_ASSERT(ls[0].lx > 400 && ls[0].ly + ls[0].h < 300);
    /* two side by side: the labels do not overlap each other or the symbols */
    label_at(&ls[0], 400, 300);
    label_at(&ls[1], 440, 300);
    gm_place_labels(ls, 2, 0, 0, 800, 600, 6, 4);
    T_ASSERT(total_overlap(ls, 2) == 0.0f);
    T_ASSERT(!(ls[0].lx < 444 && ls[0].lx + ls[0].w > 436 && ls[0].ly < 304 && ls[0].ly + ls[0].h > 296));
    /* at the right edge: the label goes left */
    label_at(&ls[0], 795, 300);
    gm_place_labels(ls, 1, 0, 0, 800, 600, 6, 4);
    T_ASSERT(ls[0].lx + ls[0].w <= 800.0f);
    T_ASSERT(ls[0].slot >= 4 && ls[0].slot <= 6);
    /* at the top edge: below */
    label_at(&ls[0], 400, 3);
    gm_place_labels(ls, 1, 0, 0, 800, 600, 6, 4);
    T_ASSERT(ls[0].ly >= 0.0f);
    /* a cluster of twelve with room around it: no overlaps */
    for (i = 0; i < 12; i++)
        label_at(&ls[i], 200.0f + (float)(i % 4) * 90.0f, 200.0f + (float)(i / 4) * 70.0f);
    gm_place_labels(ls, 12, 0, 0, 800, 600, 6, 4);
    T_ASSERT(total_overlap(ls, 12) == 0.0f);
    /* stable: last frame's slot stays when it is as good */
    label_at(&ls[0], 400, 300);
    ls[0].prev = 3;
    gm_place_labels(ls, 1, 0, 0, 800, 600, 6, 4);
    T_EQ_INT(ls[0].slot, 3);
    /* ...but not when it now collides */
    label_at(&ls[0], 400, 300);
    label_at(&ls[1], 400, 345); /* placed first, right below */
    ls[0].prev = 3;
    {
        gm_label two[2];
        two[0] = ls[1];
        two[1] = ls[0];
        gm_place_labels(two, 2, 0, 0, 800, 600, 6, 4);
        T_ASSERT(two[1].slot != 3);
        T_ASSERT(total_overlap(two, 2) == 0.0f);
    }
}

/* ---- events into state ------------------------------------------------------------------------- */

static v2c_aircraft mk_ac(uint64_t session, uint32_t handle, const char *label, const char *type, uint8_t kind)
{
    v2c_aircraft a;
    memset(&a, 0, sizeof a);
    a.session = session;
    a.handle = handle;
    a.kind = kind;
    memcpy(a.label, label, strlen(label) + 1u);
    memcpy(a.aircraft, type, strlen(type) + 1u);
    return a;
}

static void ev_simple(gm_model *m, v2c_event_type type, int code, const char *text, uint32_t t)
{
    v2c_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.text = text;
    gm_on_event(m, &ev, t);
}

static void ev_ac(gm_model *m, v2c_event_type type, v2c_aircraft *a)
{
    v2c_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.ac = a;
    gm_on_event(m, &ev, 1000);
}

static void ev_msg(gm_model *m, const v2_msg *msg, uint32_t t)
{
    v2c_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_MESSAGE;
    ev.msg = msg;
    gm_on_event(m, &ev, t);
}

static void test_events(void)
{
    gm_model *m = gm_new();
    char said[160];
    v2c_aircraft a = mk_ac(0x0001000000000011ull, 5, "DLH123", "A320", V2_ROLE_PILOT);
    v2c_aircraft b = mk_ac(0x0001000000000022ull, 6, "EDDF_TWR", "", V2_ROLE_ATC);
    v2c_event ev;
    v2_pose p;
    v2_discrete disc;
    v2_msg msg;
    gm_traffic *t;
    gm_plan *pl;
    char name[32];
    gm_str s;
    unsigned lines;
    T_CASE("gui model: client core events become what the window shows");
    T_ASSERT(m != NULL);
    if (m == NULL)
        return;
    gm_connecting(m, "127.0.0.1:6810", "OBS1");
    T_EQ_INT(m->st.state, GM_CONNECTING);
    T_EQ_STR(m->st.server, "127.0.0.1:6810");
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_ONLINE;
    ev.session = 0x0001aaaaaaaaaaaaull;
    ev.code = V2_AUTH_PASSWORD;
    gm_on_event(m, &ev, 500);
    T_EQ_INT(m->st.state, GM_ONLINE);
    T_EQ_INT(m->st.logins, 1);
    T_ASSERT(m->st.session == 0x0001aaaaaaaaaaaaull);
    (void)text_snprintf(said, sizeof said, T(gui_map_events_online), "OBS1", "0001aaaaaaaaaaaa");
    T_EQ_STR(gm_log_at(m, m->log_count - 1u)->text, said);
    /* binds */
    ev_ac(m, V2C_EV_BIND, &a);
    ev_ac(m, V2C_EV_BIND, &b);
    T_EQ_INT(m->ntr, 2);
    t = gm_find(m, a.session);
    T_ASSERT(t != NULL && strcmp(t->label, "DLH123") == 0 && strcmp(t->aircraft, "A320") == 0);
    T_ASSERT(t != NULL && !t->have_pose);
    /* a rebind with a new label changes it in place */
    memcpy(a.label, "DLH9X", 6);
    ev_ac(m, V2C_EV_BIND, &a);
    T_EQ_INT(m->ntr, 2);
    T_EQ_STR(gm_find(m, a.session)->label, "DLH9X");
    /* the shown pose */
    memset(&p, 0, sizeof p);
    memset(&disc, 0, sizeof disc);
    p.lat = gm_lat_bin(50.0);
    p.lon = gm_lon_bin(8.5);
    p.alt = (int32_t)(35000 * 30.48);
    p.vn = 0;
    p.ve = (int32_t)(450 * 51.4444);
    p.vu = (int32_t)(-1000 * 30.48 / 60);
    p.hdg = 16384; /* 90 degrees */
    disc.xpdr_code = 02000;
    disc.xpdr_mode = V2_XPDR_MODE_C;
    gm_set_pose(m, a.session, &p, 0, &disc, 1234);
    t = gm_find(m, a.session);
    T_ASSERT(t->have_pose);
    T_ASSERT(fabs(t->lat - 50.0) < 1e-6 && fabs(t->lon - 8.5) < 1e-6);
    T_ASSERT(fabs(t->alt_ft - 35000) < 0.5 && fabs(t->gs_kt - 450) < 0.1);
    T_ASSERT(fabs(t->trk_deg - 90) < 0.01 && fabs(t->hdg_deg - 90) < 0.01);
    T_ASSERT(fabs(t->vs_fpm + 1000) < 5);
    T_EQ_INT(t->squawk, 02000);
    T_EQ_INT(t->updates, 1);
    gm_set_pose(m, a.session, &p, V2_MF_ON_GROUND, &disc, 1234); /* the same state, a later frame */
    T_EQ_INT(gm_find(m, a.session)->updates, 1);
    T_ASSERT(gm_find(m, a.session)->on_ground);
    /* a controller's frequencies */
    v2_msg_init(&msg, V2_MSG_ATC_CONFIG);
    msg.u.atc_config.from = b.session;
    msg.u.atc_config.facility = 4;
    msg.u.atc_config.range_nm = 30;
    msg.u.atc_config.nfreq = 1;
    msg.u.atc_config.freq_khz[0] = 119900;
    ev_msg(m, &msg, 1100);
    T_EQ_INT(gm_find(m, b.session)->facility, 4);
    T_EQ_INT(gm_find(m, b.session)->freq_khz[0], 119900);
    /* flight plans: asked, then the answer; a missing one */
    gm_plan_asked(m, a.session, 1200);
    T_EQ_INT(gm_plan_find(m, a.session)->state, GM_PLAN_ASKED);
    v2_msg_init(&msg, V2_MSG_FLIGHT_PLAN);
    msg.u.fp.op = V2_FP_RESULT;
    msg.u.fp.subject = a.session;
    msg.u.fp.revision = 3;
    msg.u.fp.plan.dep = slice_cstr("EDDF");
    msg.u.fp.plan.dest = slice_cstr("EGLL");
    msg.u.fp.plan.route = slice_cstr("SULUS UZ29 TORPI");
    msg.u.fp.plan.aircraft = slice_cstr("A320/M");
    ev_msg(m, &msg, 1300);
    pl = gm_plan_find(m, a.session);
    T_ASSERT(pl != NULL && pl->state == GM_PLAN_HAVE && pl->revision == 3);
    T_EQ_STR(pl->dep, "EDDF");
    T_EQ_STR(pl->route, "SULUS UZ29 TORPI");
    v2_msg_init(&msg, V2_MSG_ERROR);
    msg.u.error.code = V2_EC_NO_FLIGHT_PLAN;
    msg.u.error.ref_type = V2_MSG_FLIGHT_PLAN_QUERY;
    msg.u.error.subject = b.session;
    msg.u.error.message = slice_cstr("No flightplan");
    ev_msg(m, &msg, 1400);
    T_EQ_INT(gm_plan_find(m, b.session)->state, GM_PLAN_MISSING);
    /* label search: only the answer to the newest query counts */
    {
        uint32_t q = gm_search_begin(m, "DLH9X");
        v2_msg_init(&msg, V2_MSG_LABEL_RESULT);
        msg.u.result.query_id = q + 7u;
        msg.u.result.count = 1;
        msg.u.result.c[0].session = 0x0002000000000099ull;
        msg.u.result.c[0].kind = V2_ROLE_PILOT;
        msg.u.result.c[0].label = slice_cstr("DLH9X");
        ev_msg(m, &msg, 1500);
        T_EQ_INT(m->search.state, GM_SEARCH_PENDING);
        msg.u.result.query_id = q;
        msg.u.result.count = 2;
        msg.u.result.c[1] = msg.u.result.c[0];
        msg.u.result.c[0].session = a.session;
        msg.u.result.c[0].distance_dnm = 15;
        ev_msg(m, &msg, 1500);
        T_EQ_INT(m->search.state, GM_SEARCH_DONE);
        T_EQ_INT(m->search.count, 2);
        T_ASSERT(m->search.c[0].session == a.session && m->search.c[0].distance_dnm == 15);
    }
    /* names: in view, a search result's, or a short id */
    gm_str_init(&s, name, sizeof name);
    gm_name_of(m, a.session, &s);
    gm_str_putc(&s, ' ');
    gm_name_of(m, 0x0002000000000099ull, &s);
    gm_str_putc(&s, ' ');
    gm_name_of(m, 0x00030000004321abull, &s);
    gm_str_putc(&s, ' ');
    gm_name_of(m, 0, &s);
    T_EQ_STR(name, "DLH9X DLH9X #4321ab SERVER");
    /* unbind */
    ev_ac(m, V2C_EV_UNBIND, &b);
    T_EQ_INT(m->ntr, 1);
    T_ASSERT(gm_find(m, b.session) == NULL && gm_find(m, a.session) != NULL);
    /* the device key */
    v2_msg_init(&msg, V2_MSG_DEVICE_KEY_RESULT);
    msg.u.device_key_result.result = V2_EC_OK;
    ev_msg(m, &msg, 1600);
    T_EQ_INT(m->st.device_registered, 1);
    ev_simple(m, V2C_EV_DEVICE_REFUSED, 0, NULL, 1700);
    T_EQ_INT(m->st.device_registered, 0);
    /* drops, failover, resume, refusals, kills */
    ev_simple(m, V2C_EV_OFFLINE, 1, "timeout", 2000);
    T_EQ_INT(m->st.state, GM_RECONNECTING);
    T_EQ_STR(m->st.reason, "timeout");
    T_EQ_INT(m->st.drops, 1);
    ev_simple(m, V2C_EV_FAILOVER, 1, NULL, 2100);
    T_EQ_INT(m->st.failovers, 1);
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_ONLINE;
    ev.session = 0x0001aaaaaaaaaaaaull;
    ev.resumed = 1;
    ev.code = V2_AUTH_RESUME;
    gm_on_event(m, &ev, 2200);
    T_EQ_INT(m->st.state, GM_ONLINE);
    T_EQ_INT(m->st.resumes, 1);
    /* a server that was started again, and said so before: not a word */
    ev.quiet = 1;
    lines = m->log_count;
    gm_on_event(m, &ev, 2250);
    T_ASSERT(m->log_count == lines && m->st.state == GM_ONLINE && m->st.resumes == 1);
    ev_simple(m, V2C_EV_LOGIN_FAILED, V2_EC_AUTH_FAILED, "Invalid CID/password", 2300);
    T_EQ_INT(m->st.state, GM_FAILED);
    T_EQ_STR(m->st.reason, "Invalid CID/password");
    T_EQ_INT(m->ntr, 0); /* a refused login forgets the view */
    ev_simple(m, V2C_EV_KILLED, 0, "bye", 2400);
    (void)text_snprintf(said, sizeof said, T(gui_map_events_disconnected_said), "bye");
    T_EQ_STR(m->st.reason, said);
    gm_free(m);
}

static void test_index(void)
{
    gm_model *m = gm_new();
    uint64_t live[300];
    size_t nlive = 0, i, step;
    unsigned seed = 12345u;
    int ok = 1;
    T_CASE("gui model: the traffic index under many binds and unbinds");
    if (m == NULL)
        return;
    for (step = 0; step < 5000; step++) {
        seed = seed * 1103515245u + 12345u;
        if (nlive < 300 && ((seed >> 16) % 3u != 0 || nlive == 0)) {
            v2c_aircraft a;
            /* sessions that collide in the low bits */
            uint64_t sess = ((uint64_t)(seed >> 8) << 32) | ((seed >> 4) & 0x3fu);
            if (gm_find(m, sess) != NULL || sess == 0)
                continue;
            a = mk_ac(sess, 1, "AB12", "", V2_ROLE_PILOT);
            T_ASSERT(gm_bind(m, &a) != NULL);
            live[nlive++] = sess;
        } else {
            size_t k = (seed >> 16) % nlive;
            gm_unbind(m, live[k]);
            live[k] = live[--nlive];
        }
        if (m->ntr != nlive)
            ok = 0;
    }
    for (i = 0; i < nlive; i++)
        if (gm_find(m, live[i]) == NULL || gm_find(m, live[i])->session != live[i])
            ok = 0;
    T_ASSERT(ok);
    gm_free(m);
}

static void test_chat(void)
{
    gm_model *m = gm_new();
    v2_text t;
    v2_dest d;
    int ch, ch2, i;
    uint64_t own = 0x0001000000000001ull, peer = 0x0001000000000002ull;
    T_CASE("gui model: text goes to the right channel");
    if (m == NULL)
        return;
    m->st.session = own;
    memset(&t, 0, sizeof t);
    /* private: incoming by sender, outgoing by recipient, one channel */
    t.from = peer;
    t.to.kind = V2_DEST_SESSION;
    t.to.session = own;
    ch = gm_chat_route(m, &t, own, 0);
    T_ASSERT(ch > 0);
    T_EQ_INT(m->ch[ch].kind, GM_CH_PRIVATE);
    T_ASSERT(m->ch[ch].session == peer);
    t.from = own;
    t.to.session = peer;
    T_EQ_INT(gm_chat_route(m, &t, own, 1), ch);
    T_EQ_INT(gm_chat_dest(m, ch, &d), 0);
    T_ASSERT(d.kind == V2_DEST_SESSION && d.session == peer);
    /* frequencies: an open channel for any of them, else the first */
    memset(&t, 0, sizeof t);
    t.from = peer;
    t.to.kind = V2_DEST_FREQUENCY;
    t.to.nfreq = 1;
    t.to.freq_khz[0] = 122800;
    ch2 = gm_chat_route(m, &t, own, 0);
    T_EQ_INT(m->ch[ch2].kind, GM_CH_FREQ);
    T_EQ_STR(m->ch[ch2].title, "122.800");
    t.to.nfreq = 2;
    t.to.freq_khz[0] = 121500;
    t.to.freq_khz[1] = 122800;
    T_EQ_INT(gm_chat_route(m, &t, own, 0), ch2);
    T_EQ_INT(gm_chat_dest(m, ch2, &d), 0);
    T_ASSERT(d.kind == V2_DEST_FREQUENCY && d.nfreq == 1 && d.freq_khz[0] == 122800);
    /* the server, broadcasts, ATC, nearby */
    t.from = 0;
    t.to.kind = V2_DEST_SESSION;
    T_EQ_INT(gm_chat_route(m, &t, own, 0), 0);
    T_EQ_INT(gm_chat_dest(m, 0, &d), -1); /* nobody to answer */
    t.from = peer;
    t.to.kind = V2_DEST_ALL;
    i = gm_chat_route(m, &t, own, 0);
    T_EQ_INT(m->ch[i].kind, GM_CH_BROADCAST);
    t.to.kind = V2_DEST_ALL_ATC;
    T_EQ_INT(gm_chat_route(m, &t, own, 0), i);
    t.to.kind = V2_DEST_ATC_CHAT;
    T_EQ_INT(m->ch[gm_chat_route(m, &t, own, 0)].kind, GM_CH_ATC);
    t.to.kind = V2_DEST_NEARBY;
    T_EQ_INT(m->ch[gm_chat_route(m, &t, own, 0)].kind, GM_CH_NEARBY);
    /* incoming text through the event path; unread until opened */
    {
        v2_msg msg;
        v2c_event ev;
        v2_msg_init(&msg, V2_MSG_TEXT);
        msg.u.text.from = peer;
        msg.u.text.to.kind = V2_DEST_FREQUENCY;
        msg.u.text.to.nfreq = 1;
        msg.u.text.to.freq_khz[0] = 122800;
        msg.u.text.text = slice_cstr("hello on 122.8");
        memset(&ev, 0, sizeof ev);
        ev.type = V2C_EV_MESSAGE;
        ev.msg = &msg;
        gm_on_event(m, &ev, 4000);
        T_EQ_INT(m->ch[ch2].count, 1);
        T_EQ_INT(m->ch[ch2].unread, 1);
        T_EQ_STR(gm_chat_line(m, ch2, 0)->text, "hello on 122.8");
        T_EQ_STR(gm_chat_line(m, ch2, 0)->who, "#000002");
        gm_chat_open(m, ch2);
        T_EQ_INT(m->ch[ch2].unread, 0);
        gm_on_event(m, &ev, 4100);
        T_EQ_INT(m->ch[ch2].unread, 0); /* on the screen */
        /* a server notice lands in the server channel */
        v2_msg_init(&msg, V2_MSG_SERVER_NOTICE);
        msg.u.notice.kind = V2_NOTICE_MOTD;
        msg.u.notice.text = slice_cstr("Welcome");
        gm_on_event(m, &ev, 4200);
        T_EQ_STR(gm_chat_line(m, 0, m->ch[0].count - 1u)->text, "Welcome");
    }
    /* the ring keeps the newest lines */
    for (i = 0; i < GM_CHAN_LINES + 10; i++) {
        char z[16];
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "line ");
        gm_str_u64(&s, (uint64_t)i);
        gm_chat_add(m, ch, (uint32_t)i, peer, 0, "X", z, s.n);
    }
    T_EQ_INT(m->ch[ch].count, GM_CHAN_LINES);
    T_EQ_STR(gm_chat_line(m, ch, 0)->text, "line 10");
    /* full: the quietest channel goes, never the server's or the open one */
    for (i = 0; i < GM_CHANNELS + 5; i++) {
        int k = gm_chat_channel(m, GM_CH_FREQ, 0, 130000u + (uint32_t)i);
        T_ASSERT(k > 0);
        gm_chat_add(m, k, 10000u + (uint32_t)i, peer, 0, "X", "x", 1);
    }
    T_EQ_INT(m->ch[0].kind, GM_CH_SERVER);
    T_EQ_INT(m->ch[ch2].freq_khz, 122800);
    gm_free(m);
}

static void test_pick_filter_anim(void)
{
    gm_model *m = gm_new();
    const char *labels[] = {"DLH123", "BAW45", "dlh9", "AFR1"};
    size_t i, idx[8], n;
    gm_view v;
    T_CASE("gui model: picking, the list filter and redraw pacing");
    if (m == NULL)
        return;
    for (i = 0; i < 4; i++) {
        v2c_aircraft a = mk_ac(100u + i, (uint32_t)i + 1u, labels[i], i == 1 ? "B738" : "A320", V2_ROLE_PILOT);
        gm_traffic *t = gm_bind(m, &a);
        t->sx = 100.0f * (float)(i + 1);
        t->sy = 100.0f;
        t->on_screen = 1;
        t->have_pose = 1;
    }
    T_ASSERT(gm_pick(m, 205, 98, 10) == 101u);
    T_ASSERT(gm_pick(m, 250, 100, 10) == 0u);
    n = gm_filter(m, "dlh", idx, 8);
    T_EQ_INT(n, 2);
    T_EQ_STR(m->tr[idx[0]].label, "DLH123");
    T_EQ_STR(m->tr[idx[1]].label, "dlh9");
    n = gm_filter(m, "b73", idx, 8); /* also by type */
    T_EQ_INT(n, 1);
    n = gm_filter(m, "", idx, 8);
    T_EQ_INT(n, 4);
    T_EQ_STR(m->tr[idx[0]].label, "AFR1");
    /* nothing moves: no timer */
    gm_view_init(&v, 50, 8, 40, 800, 600);
    T_EQ_INT(gm_anim_interval_ms(m, &v), -1);
    /* 450 kt at 10 px/nm: 1.25 px/s, half a pixel every 400 ms */
    v.ppnm = 10.0;
    m->tr[0].gs_kt = 450.0;
    T_EQ_INT(gm_anim_interval_ms(m, &v), 400);
    v.ppnm = 400.0; /* fast: at most 60 frames a second */
    T_EQ_INT(gm_anim_interval_ms(m, &v), 16);
    v.ppnm = 0.05; /* slow: at least once a second */
    T_EQ_INT(gm_anim_interval_ms(m, &v), 1000);
    m->tr[0].on_screen = 0; /* off the screen it does not count */
    T_EQ_INT(gm_anim_interval_ms(m, &v), -1);
    {
        /* a window on the screen: 1080 pixels high, 60 of them the taskbar's, at 150 % */
        static const struct {
            int at, size, min, want_at, want_size;
        } f[] = {
            {100, 800, 520, 100, 800},   /* it fits: where it is, as it is */
            {300, 800, 520, 208, 800},   /* its end is under the taskbar */
            {-20, 800, 520, 45, 800},    /* its title bar is off the screen */
            {150, 1020, 520, 45, 963},   /* too big: all there is */
            {150, 1020, 1000, 45, 1000}, /* but never below its least size, and the title bar stays */
        };
        size_t k;
        for (k = 0; k < sizeof f / sizeof f[0]; k++) {
            int at = f[k].at, size = f[k].size;
            gm_fit(&at, &size, 45, 12, f[k].min, 0, 1020);
            T_EQ_INT(at, f[k].want_at);
            T_EQ_INT(size, f[k].want_size);
        }
        {
            int at = 50, size = 400; /* a screen to the left of the first, below its top */
            gm_fit(&at, &size, 8, 8, 100, -1920, 1920);
            T_EQ_INT(at, -408);
            T_EQ_INT(size, 400);
        }
    }
    {
        /* with a graphics driver nothing is measured, and the pace is the screen's */
        gm_pace p = {0, 0.0};
        int k;
        T_ASSERT(gm_pace_gap(&p, 0.016) == 0.016 && !gm_pace_slow(&p));
        for (k = 0; k < 40; k++)
            gm_pace_add(&p, 0.0625); /* without: half the time is for the rest */
        T_ASSERT(gm_pace_gap(&p, 0.016) == 0.125 && !gm_pace_slow(&p));
        gm_pace_add(&p, 1.0); /* one hiccup is not a slow computer */
        T_ASSERT(!gm_pace_slow(&p));
        p.n = 0;
        p.avg = 0.0;
        for (k = 0; k < 9; k++)
            gm_pace_add(&p, 0.5);
        T_ASSERT(!gm_pace_slow(&p));
        gm_pace_add(&p, 0.5);
        T_ASSERT(gm_pace_slow(&p));
    }
    gm_free(m);
}

/* ---- settings ------------------------------------------------------------------------------------ */

static void test_settings(void)
{
    gset a, b;
    char text[GSET_MAX], net[65];
    int n;
    const char *link = "openfsd://127.0.0.1:6810#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE";
    T_CASE("gui settings: round trip, bad lines skipped, no password");
    gset_defaults(&a);
    memcpy(a.link, link, strlen(link) + 1u);
    a.cid = 1234567;
    memcpy(a.label, "OBS_1", 6);
    memcpy(a.real_name, "Jane Doe", 9);
    a.p2p = V2_P2P_GROUP;
    memcpy(a.p2p_group, "club7", 6);
    a.have_view = 1;
    a.lat = 53.42139;
    a.lon = -6.27007;
    a.range_nm = 40;
    T_EQ_INT(gset_network_of(link, net), 0);
    T_EQ_INT(strlen(net), 64);
    gset_set_device(&a, net, 1234567, 1);
    gset_set_device(&a, net, 1234567, 1); /* once */
    T_EQ_INT(a.ndev, 1);
    n = gset_format(&a, text, sizeof text);
    T_ASSERT(n > 0);
    T_ASSERT(strstr(text, "password") == NULL || strstr(text, "No password") != NULL);
    gset_defaults(&b);
    T_EQ_INT(gset_parse(&b, text, (size_t)n), 0);
    T_EQ_STR(b.link, link);
    T_EQ_INT(b.cid, 1234567);
    T_EQ_STR(b.label, "OBS_1");
    T_EQ_STR(b.real_name, "Jane Doe");
    T_EQ_INT(b.p2p, V2_P2P_GROUP);
    T_EQ_STR(b.p2p_group, "club7");
    T_ASSERT(b.have_view && fabs(b.lat - 53.42139) < 1e-5 && fabs(b.lon + 6.27007) < 1e-5 && b.range_nm == 40.0);
    T_EQ_INT(gset_device_registered(&b, net, 1234567), 1);
    T_EQ_INT(gset_device_registered(&b, net, 1234568), 0);
    gset_set_device(&b, net, 1234567, 0);
    T_EQ_INT(gset_device_registered(&b, net, 1234567), 0);
    /* bad values keep the defaults; unknown lines and CRLF are fine */
    gset_defaults(&b);
    {
        const char *bad = "cid -4\r\nlabel lower case\r\np2p sometimes\r\nview 95 0 10\r\nfuture-key 1\r\n"
                          "device 12 34\r\nlink has space\r\ncid 77\r\n";
        T_EQ_INT(gset_parse(&b, bad, strlen(bad)), 0);
    }
    T_EQ_INT(b.cid, 77);
    T_EQ_STR(b.label, "");
    T_EQ_INT(b.p2p, V2_P2P_OFF);
    T_EQ_INT(b.have_view, 0);
    T_EQ_INT(b.ndev, 0);
    T_EQ_STR(b.link, "");
    T_EQ_INT(gset_format(&a, text, 20), -1);
    T_EQ_INT(gset_p2p_parse("nearby"), V2_P2P_NEARBY);
    T_EQ_INT(gset_p2p_parse("on"), -1);
}

/* ---- screenshots ---------------------------------------------------------------------------------- */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Walk the chunks, check every CRC, and inflate the stored blocks. 0 ok. */
static int png_check(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h, uint8_t *raw, size_t cap, size_t *rawn)
{
    size_t off = 8;
    int seen_end = 0;
    *rawn = 0;
    if (n < 8 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0)
        return -1;
    while (off + 12 <= n) {
        uint32_t len = be32(p + off);
        const uint8_t *type = p + off + 4, *data = p + off + 8;
        if (off + 12 + len > n || gpng_crc32(0, type, 4 + (size_t)len) != be32(data + len))
            return -1;
        if (memcmp(type, "IHDR", 4) == 0) {
            *w = be32(data);
            *h = be32(data + 4);
            if (data[8] != 8 || data[9] != 6)
                return -1;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            size_t i = 2;
            uint32_t a1 = 1, a2 = 0, k;
            if (data[0] != 0x78)
                return -1;
            for (;;) {
                uint8_t final = data[i];
                uint32_t blen = (uint32_t)data[i + 1] | (uint32_t)data[i + 2] << 8;
                uint32_t nlen = (uint32_t)data[i + 3] | (uint32_t)data[i + 4] << 8;
                if ((blen ^ 0xffffu) != nlen || *rawn + blen > cap)
                    return -1;
                memcpy(raw + *rawn, data + i + 5, blen);
                *rawn += blen;
                i += 5u + blen;
                if (final & 1u)
                    break;
            }
            for (k = 0; k < *rawn; k++) {
                a1 = (a1 + raw[k]) % 65521u;
                a2 = (a2 + a1) % 65521u;
            }
            if (be32(data + i) != ((a2 << 16) | a1))
                return -1;
        } else if (memcmp(type, "IEND", 4) == 0) {
            seen_end = 1;
        }
        off += 12u + len;
    }
    return seen_end && off == n ? 0 : -1;
}

static void test_png(void)
{
    uint8_t px[3 * 2 * 4], raw[200 * 101 * 4 + 200];
    uint8_t *big;
    buf b;
    uint32_t w = 0, h = 0, i;
    size_t rawn = 0;
    T_CASE("gui screenshots: PNG with stored deflate blocks");
    for (i = 0; i < sizeof px; i++)
        px[i] = (uint8_t)(i * 9u);
    buf_init(&b, 1u << 20);
    T_EQ_INT(gpng_encode(&b, px, 3, 2, 0), 0);
    T_EQ_INT(png_check((const uint8_t *)b.p, b.len, &w, &h, raw, sizeof raw, &rawn), 0);
    T_EQ_INT(w, 3);
    T_EQ_INT(h, 2);
    T_EQ_INT(rawn, 2 * 13);
    T_ASSERT(raw[0] == 0 && memcmp(raw + 1, px, 12) == 0 && raw[13] == 0 && memcmp(raw + 14, px + 12, 12) == 0);
    /* flipped: the last row first */
    buf_reset(&b);
    T_EQ_INT(gpng_encode(&b, px, 3, 2, 1), 0);
    T_EQ_INT(png_check((const uint8_t *)b.p, b.len, &w, &h, raw, sizeof raw, &rawn), 0);
    T_ASSERT(memcmp(raw + 1, px + 12, 12) == 0);
    /* more than one deflate block */
    big = malloc(200u * 101u * 4u);
    T_ASSERT(big != NULL);
    if (big != NULL) {
        for (i = 0; i < 200u * 101u * 4u; i++)
            big[i] = (uint8_t)(i * 31u + (i >> 9));
        buf_reset(&b);
        T_EQ_INT(gpng_encode(&b, big, 200, 101, 0), 0);
        T_EQ_INT(png_check((const uint8_t *)b.p, b.len, &w, &h, raw, sizeof raw, &rawn), 0);
        T_EQ_INT(rawn, 101u * 801u);
        T_ASSERT(memcmp(raw + 801u * 100u + 1u, big + 800u * 100u, 800) == 0);
        free(big);
    }
    /* refused: empty, and too big for the buffer */
    buf_reset(&b);
    T_EQ_INT(gpng_encode(&b, px, 0, 2, 0), -1);
    buf_free(&b);
    buf_init(&b, 64);
    T_EQ_INT(gpng_encode(&b, px, 3, 2, 0), -1);
    T_EQ_INT(b.len, 0);
    buf_free(&b);
}

static void test_title(void)
{
    char z[200], want[200], small[12];
    gm_map_title(z, sizeof z, "EIN123", "Dublin Network");
    text_snprintf(want, sizeof want, T(gui_map_title), "EIN123", "Dublin Network");
    T_EQ_STR(z, want);
    T_ASSERT(strstr(z, "EIN123") != NULL && strstr(z, "Dublin Network") != NULL);
    gm_map_title(z, sizeof z, "EIN123", "fsd.example.org:6810"); /* a network without a name: its address */
    T_ASSERT(strstr(z, "fsd.example.org:6810") != NULL);
    gm_map_title(z, sizeof z, "EIN123", "");
    text_snprintf(want, sizeof want, T(gui_map_title_alone), "EIN123");
    T_EQ_STR(z, want);
    gm_map_title(small, sizeof small, "EIN123", "Dublin Network"); /* cut, not over the end */
    T_ASSERT(strlen(small) < sizeof small && memcmp(small, "EIN123", 6) == 0);
}

void suite_gui_model(void)
{
    test_title();
    test_text();
    test_projection();
    test_pan_zoom();
    test_labels();
    test_events();
    test_index();
    test_chat();
    test_pick_filter_anim();
    test_settings();
    test_png();
}
