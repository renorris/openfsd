/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The own aircraft, thirty times a second, from the client's own connection to the simulator.
 *
 * The client subscribes to single values at 5 Hz, as 32-bit floats: the place is then good to half a metre. X-Plane
 * also sends a position message with the place in doubles and everything in it from one frame ("RPOS": lon, lat,
 * elevation in m as doubles; height above ground, pitch, true heading, roll, speed east, up, south in m/s, rates of
 * roll, pitch and yaw in rad/s as floats; little-endian). Its layout is from the documentation of two open-source
 * programs that use it (xppython3, xpudpc) and was never seen from a real X-Plane here. So every message is checked:
 * sender, length, ranges, and against the values the client gets. When none that fits comes, the values of the
 * client's subscriptions are used, which are raised to 30 Hz as well. */
#include "xp.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { RPOS_LEN = 5 + 3 * 8 + 10 * 4, ID_LAT = 16, ID_AGL = 19, ID_KEY = 49, ID_FRAME = 9001 };
#define RAD 0.017453292519943295
#define FT 3.28084 /* the client's own figure */

oa_own g_own;
double g_frame = 1 / 40.0;
own_stats g_own_stats;
void (*o_sim_data)(void *);
void (*o_sim_sub)(void *, void *, uint32_t, uint32_t);
int64_t (*o_udp_read)(void *, char *, int64_t, void *, uint16_t *);
int64_t (*o_udp_write)(void *, const char *, int64_t, const void *, uint16_t);

static void *g_sim;
static int g_reading;            /* inside the client's reader of simulator packets */
static float g_ref[64];          /* newest of the client's values, by its ids, as X-Plane sends them */
static uint64_t g_have;          /* which have come */
static struct { double lon, lat, ele; float v[10]; } g_rpos;
static int g_got_rpos, g_got_refs;
static double g_rpos_at = -1e9, g_ref_at = -1e9, g_next;
static int g_pending;
static oa_own g_wait;
static double g_told = -1e9;
static double g_own_at = -1e9;   /* when g_own came from the simulator */
static double g_none_at;         /* online without a place since then; 0: there is one, or the user knows */
static volatile LONG g_flight_over; /* the simulator went away: nothing from before counts. Set on any thread */
static double g_first_at;        /* online since then, and no place given yet; 0: one was */
static int g_new_place;          /* a new flight began: others see the aircraft vanish and appear, not fly there */

int own_xp12(void) { return g_sim != NULL && AT(g_sim, SIM_VERSION, int32_t) >= 120000; }
void own_reset(void)
{
    g_have = 0;
    g_got_rpos = g_got_refs = g_pending = 0;
    g_rpos_at = -1e9;
    g_own_at = -1e9;
    memset(&g_own, 0, sizeof g_own);
}
void own_online(void) { g_first_at = clock_s(); own_push(); }
void own_lost(void) { InterlockedExchange(&g_flight_over, 1); }
/* Is there a place from the simulator, and from now? Loading takes X-Plane minutes, in which it says nothing. */
int own_fresh(void) { return g_own.size != 0 && !g_flight_over && clock_s() - g_own_at < 2; }

void own_push(void)
{
    if (!own_fresh() || g_state == ST_OFFLINE || g_observer)
        return;
    g_own.teleported = g_new_place;
    (void)oa_set_own(oan_session(), &g_own);
    if (g_state == ST_ONLINE) {
        g_new_place = 0;
        if (g_first_at > 0) {
            oan_log("own aircraft: its place went to the network %.0f ms after the login", (clock_s() - g_first_at) * 1000);
            g_first_at = 0;
        }
    }
}
/* Never more than 30 a second, on average and in any second. A sample that comes too early waits for its turn, and
 * a newer one takes its place. */
static void offer(const oa_own *o, double now)
{
    g_own_stats.taken++;
    if (now < g_next - 0.012) { /* frames do not come evenly */
        if (g_pending)
            g_own_stats.dropped++;
        g_wait = *o;
        g_pending = 1;
        return;
    }
    if (g_pending)
        g_own_stats.dropped++;
    g_pending = 0;
    g_own = *o;
    g_own_at = now;
    g_next = (g_next < now - 0.05 ? now : g_next) + 1 / 30.0;
    g_own_stats.sent++;
    own_push();
}
void own_tick(double now)
{
    if (g_pending && now >= g_next - 0.012) {
        oa_own o = g_wait;
        g_pending = 0;
        g_own_stats.taken--;
        offer(&o, now);
    }
    if (g_state != ST_ONLINE || g_observer || own_fresh())
        g_none_at = 0;
    else if (g_none_at <= 0 && g_none_at > -1)
        g_none_at = now;
    else if (g_none_at > 0 && now > g_none_at + 8) {
        g_none_at = -1; /* said once, until there was a place again */
        note(MSG_ERROR, "X-Plane does not give a position. Load a flight: until then the others do not see you, and you do not see them.");
    }
    if (now >= g_told + 60) {
        g_told = now;
        oan_log("own aircraft: %u samples, %u sent on, %u replaced by newer ones, %u messages not usable, %s, frame %.1f ms",
                (unsigned)g_own_stats.taken, (unsigned)g_own_stats.sent, (unsigned)g_own_stats.dropped,
                (unsigned)g_own_stats.bad, now - g_rpos_at < 2 ? "exact places" : "places from single values", g_frame * 1000);
    }
}

/* What does not depend on the source of the place. */
static void rest(oa_own *o, double agl_m)
{
    const xp_config *c = &AT(g_sim, SIM_CONFIG, xp_config);
    const xp_radio *r = &AT(g_sim, SIM_RADIO, xp_radio);
    const xp_user *u = &AT(g_sim, SIM_DATA, xp_user);
    int i, reversing = 0, n = c->engines;
    double msl_ft = o->alt_ft;
    o->size = sizeof *o;
    o->have_velocity = 1;
    if (own_xp12())
        o->alt_ft += u->temp_err_ft; /* the client's rule: X-Plane 12 moves aircraft with the temperature */
    /* The terrain in the same frame as the altitude, so that the difference is what the simulator shows. */
    o->ground_alt_ft = o->alt_ft - agl_m * FT;
    o->have_ground = agl_m > -30 && agl_m < 40000; /* no for a NaN too */
    o->have_pressure_alt = 1;
    o->pressure_alt_ft = own_xp12() ? u->pressure_ft : msl_ft + (1013.25 - u->baro_mb) * 30;
    if (!own_xp12() && u->baro_mb < 800)
        o->have_pressure_alt = 0; /* not known yet */
    o->on_ground = c->on_ground != 0;
    o->paused = (g_have >> 48 & 1) && g_ref[48] > 0;
    if (o->paused)
        o->vn = o->ve = o->vu = o->pitch_rate = o->bank_rate = o->yaw_rate = 0;
    o->squawk = r->code;
    o->xpdr = r->ident ? OA_XPDR_IDENT : r->mode_c ? OA_XPDR_MODE_C : OA_XPDR_STANDBY;
    o->lights = (c->nav ? OA_LIGHT_NAV : 0) | (c->beacon ? OA_LIGHT_BEACON : 0) | (c->strobe ? OA_LIGHT_STROBE : 0) |
                (c->landing ? OA_LIGHT_LANDING : 0) | (c->taxi ? OA_LIGHT_TAXI : 0);
    for (i = 0; i < 4 && i < n; i++) {
        o->engines |= c->running[i] ? 1 << i : 0;
        reversing |= c->reversing[i];
    }
    o->config = (c->gear ? OA_CFG_GEAR_DOWN : 0) | (c->speedbrake > 0 ? OA_CFG_SPOILERS : 0) | (reversing ? OA_CFG_REVERSERS : 0);
    o->flaps = c->flaps < 0 ? 0 : c->flaps > 1 ? 100 : (int32_t)lround(c->flaps * 100);
}
static int fine(const oa_own *o)
{
    return isfinite(o->lat) && isfinite(o->lon) && isfinite(o->alt_ft) && fabs(o->lat) <= 90 && fabs(o->lon) <= 180.0001 &&
           o->alt_ft > -2000 && o->alt_ft < 200000 && fabs(o->pitch) <= 90.01 && fabs(o->bank) <= 180.01 && isfinite(o->heading) &&
           fabs(o->vn) < 1000 && fabs(o->ve) < 1000 && fabs(o->vu) < 1000 && fabs(o->pitch_rate) < 2000 &&
           fabs(o->bank_rate) < 2000 && fabs(o->yaw_rate) < 2000 &&
           (fabs(o->lat) > 0.001 || fabs(o->lon) > 0.001); /* 0/0: X-Plane has no flight yet */
}
static void from_rpos(double now)
{
    oa_own o;
    memset(&o, 0, sizeof o);
    o.lat = g_rpos.lat;
    o.lon = g_rpos.lon;
    o.alt_ft = g_rpos.ele * FT;
    o.pitch = g_rpos.v[1];
    o.heading = g_rpos.v[2];
    o.bank = g_rpos.v[3];
    o.ve = g_rpos.v[4];
    o.vu = g_rpos.v[5];
    o.vn = -g_rpos.v[6];
    o.bank_rate = g_rpos.v[7] / RAD;
    o.pitch_rate = g_rpos.v[8] / RAD;
    o.yaw_rate = g_rpos.v[9] / RAD;
    /* Against the client's own value: a field order that is not what we think does not pass. */
    if (!fine(&o) || (now - g_ref_at < 1 && (g_have >> ID_LAT & 7) == 7 &&
                      (fabs(o.lat - (double)g_ref[ID_LAT]) > 0.05 || fabs(o.alt_ft - (double)g_ref[18] * FT) > 3000))) {
        if (g_own_stats.bad++ == 0)
            oan_log("a position message from the simulator does not fit: single values are used instead");
        return;
    }
    g_rpos_at = now;
    rest(&o, (double)g_rpos.v[0]);
    offer(&o, now);
}
static void from_refs(double now)
{
    oa_own o;
    if ((g_have >> 16 & 0x7) != 7 || (g_have >> 24 & 0x1ff) != 0x1ff)
        return;
    memset(&o, 0, sizeof o);
    o.lat = (double)g_ref[16];
    o.lon = (double)g_ref[17];
    o.alt_ft = (double)g_ref[18] * FT;
    o.pitch = (double)g_ref[24];
    o.heading = (double)g_ref[25];
    o.bank = (double)g_ref[26];
    o.vn = -(double)g_ref[27];
    o.vu = (double)g_ref[28];
    o.ve = (double)g_ref[29];
    o.pitch_rate = (double)g_ref[30] / RAD;
    o.yaw_rate = (double)g_ref[31] / RAD;
    o.bank_rate = (double)g_ref[32] / RAD;
    if (!fine(&o))
        return;
    rest(&o, g_have >> ID_AGL & 1 ? (double)g_ref[ID_AGL] : 1e9);
    offer(&o, now);
}

static void parse(const char *d, int64_t n)
{
    if (n >= 5 && memcmp(d, "RREF", 4) == 0) {
        int64_t i;
        for (i = 5; i + 8 <= n; i += 8) {
            int32_t id;
            float v;
            memcpy(&id, d + i, 4);
            memcpy(&v, d + i + 4, 4);
            if (id == ID_FRAME && v > 0.002f && v < 0.2f)
                g_frame += ((double)v - g_frame) * 0.2;
            if (id < 0 || id >= 64)
                continue;
            g_ref[id] = v;
            g_have |= (uint64_t)1 << id;
            if (id == ID_LAT)
                g_got_refs = 1;
        }
    } else if (n >= 4 && memcmp(d, "RPOS", 4) == 0) {
        if (n != RPOS_LEN) {
            if (g_own_stats.bad++ == 0)
                oan_log("a position message of %d bytes from the simulator is not what was expected", (int)n);
            return;
        }
        memcpy(&g_rpos.lon, d + 5, 8);
        memcpy(&g_rpos.lat, d + 13, 8);
        memcpy(&g_rpos.ele, d + 21, 8);
        memcpy(g_rpos.v, d + 29, sizeof g_rpos.v);
        g_got_rpos = 1;
    }
}
int64_t h_udp_read(void *sock, char *data, int64_t max, void *host, uint16_t *port)
{
    int64_t n = o_udp_read(sock, data, max, host, port);
    if (g_reading && n > 0) {
        OAN_TRY {
            if (sock == AT(g_sim, SIM_SOCKET, void *) && host != NULL &&
                f_host_ip4(host, NULL) == f_host_ip4((char *)g_sim + SIM_HOST, NULL))
                parse(data, n < max ? n : max);
        } OAN_END;
    }
    return n;
}
void h_sim_data(void *sim)
{
    g_sim = sim;
    g_got_rpos = g_got_refs = 0;
    g_reading = 1;
    o_sim_data(sim); /* reads one packet and stores its values */
    g_reading = 0;
    OAN_TRY {
        double now = clock_s();
#ifdef XP_FAULT_TEST
        static double first;
        if (first <= 0)
            first = now;
        if (now > first + 25) {
            fault_at("later");
            fault_at("quiet");
        }
#endif
        if (InterlockedExchange(&g_flight_over, 0)) {
            own_reset();
            g_new_place = 1;
        }
        if (g_got_rpos)
            from_rpos(now);
        if (g_got_refs) {
            g_ref_at = now;
            if (now - g_rpos_at > 1) /* values of one frame may come in several packets: this one has the place */
                from_refs(now);
        }
    } OAN_END;
}

/* The client asks for its values again and again until the simulator answers. */
static void ask(void *sim, uint16_t port)
{
    char m[413];
    int32_t hz = 2, id = ID_FRAME;
    memset(m, 0, sizeof m);
    memcpy(m, "RPOS", 4);
    memcpy(m + 5, "30", 2);
    (void)o_udp_write(AT(sim, SIM_SOCKET, void *), m, 8, (char *)sim + SIM_HOST, port);
    memset(m, 0, sizeof m);
    memcpy(m, "RREF", 4);
    memcpy(m + 5, &hz, 4);
    memcpy(m + 9, &id, 4);
    (void)snprintf(m + 13, sizeof m - 13, "sim/operation/misc/frame_rate_period");
    (void)o_udp_write(AT(sim, SIM_SOCKET, void *), m, sizeof m, (char *)sim + SIM_HOST, port);
}
static uint16_t g_port;
int64_t h_udp_write(void *sock, const char *data, int64_t n, const void *host, uint16_t port)
{
    if (g_sim != NULL && sock == AT(g_sim, SIM_SOCKET, void *))
        g_port = port;
    return o_udp_write(sock, data, n, host, port);
}
void h_sim_sub(void *sim, void *name, uint32_t id, uint32_t hz)
{
    volatile uint32_t rate = hz;
    OAN_TRY {
        g_sim = sim;
        /* Place, attitude, speeds, rates, and what is needed with them. */
        if ((id >= 16 && id <= 20) || (id >= 22 && id <= 32) || id == 42)
            rate = 30;
        if (voice_there() && id == ID_KEY) /* every one of these is time that the first word loses */
            rate = 30;
        if (voice_there() && id >= 1 && id <= 5) /* frequencies, and which radio receives and transmits */
            rate = 10;
    } OAN_END;
    o_sim_sub(sim, name, id, rate);
    OAN_TRY {
        if (id == ID_LAT && g_port != 0)
            ask(sim, g_port);
    } OAN_END;
}
