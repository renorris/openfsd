/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* simtest: a synthetic X-Plane for swift (the plugin's side of its D-Bus link, peer to peer, loopback only) and, in the
 * same process and on the same clock, another pilot on openfsd who flies a known track. It compares what swift writes
 * into the simulator with where that pilot really was, and what the pilot sees of swift's aircraft with where the
 * synthetic simulator had it. For tests only; written from the interface, with nothing of swift in it.
 *
 *   simtest --join LINK --state DIR --cid N --password P [--fly CS] [--own CS] [--fps 50] [--seconds 120]
 *           [--runway-lower M: the pilot's, 18] [--port 45001 | 0: no X-Plane, simc.c is the simulator] [--out DIR] [--profile level|flight|ground|landing] [--pause-at S] [--alt-offset-ft N]
 * Without --join it is only the simulator. */
#define WIN32_LEAN_AND_MEAN
#define _USE_MATH_DEFINES
#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/adapter.h"

#include "simtrack.h"

/* ---- D-Bus, as much as this needs ---------------------------------------- */

typedef struct { unsigned char b[65536]; size_t n; } out_buf;

static void o_pad(out_buf *o, size_t a) { while (o->n % a) o->b[o->n++] = 0; }
static void o_u32(out_buf *o, uint32_t v) { o_pad(o, 4); memcpy(o->b + o->n, &v, 4); o->n += 4; }
static void o_dbl(out_buf *o, double v) { o_pad(o, 8); memcpy(o->b + o->n, &v, 8); o->n += 8; }
static void o_str(out_buf *o, const char *s) { size_t l = strlen(s); o_u32(o, (uint32_t)l); memcpy(o->b + o->n, s, l + 1); o->n += l + 1; }
static void o_sig(out_buf *o, const char *s) { size_t l = strlen(s); o->b[o->n++] = (unsigned char)l; memcpy(o->b + o->n, s, l + 1); o->n += l + 1; }
static void o_field(out_buf *o, int code, const char *type, const char *v)
{
    o_pad(o, 8);
    o->b[o->n++] = (unsigned char)code;
    o_sig(o, type);
    if (type[0] == 'g') o_sig(o, v); else o_str(o, v);
}

typedef struct {
    SOCKET s;
    int stage; /* 0 waits for the NUL, 1 text, 2 messages */
    unsigned char in[1 << 20];
    size_t n;
    uint32_t serial;
} link_;

static link_ L[4];

static void put_bytes(link_ *l, const void *p, size_t n)
{
    const char *c = p;
    while (n > 0) {
        int k = send(l->s, c, (int)n, 0);
        if (k <= 0) {
            if (WSAGetLastError() == WSAEWOULDBLOCK) { Sleep(0); continue; }
            return;
        }
        c += k; n -= (size_t)k;
    }
}

static void emit(link_ *l, int type, uint32_t reply_to, const char *path, const char *iface, const char *member, const char *sig, const out_buf *body)
{
    static out_buf h;
    uint32_t len, at_;
    h.n = 0;
    h.b[h.n++] = 'l'; h.b[h.n++] = (unsigned char)type; h.b[h.n++] = type == 4 ? 1 : 0; h.b[h.n++] = 1;
    o_u32(&h, body ? (uint32_t)body->n : 0);
    o_u32(&h, ++l->serial);
    at_ = (uint32_t)h.n;
    o_u32(&h, 0);
    if (path) o_field(&h, 1, "o", path);
    if (iface) o_field(&h, 2, "s", iface);
    if (member) o_field(&h, 3, "s", member);
    if (type == 3) o_field(&h, 4, "s", "org.freedesktop.DBus.Error.UnknownMethod");
    if (reply_to) { o_pad(&h, 8); h.b[h.n++] = 5; o_sig(&h, "u"); o_u32(&h, reply_to); }
    if (sig && sig[0]) o_field(&h, 8, "g", sig);
    len = (uint32_t)h.n - at_ - 4;
    memcpy(h.b + at_, &len, 4);
    o_pad(&h, 8);
    put_bytes(l, h.b, h.n);
    if (body && body->n) put_bytes(l, body->b, body->n);
}

/* reading a body */
typedef struct { const unsigned char *b; size_t n, at; int bad; } in_buf;
static uint32_t i_u32(in_buf *i) { uint32_t v = 0; i->at = (i->at + 3) & ~(size_t)3; if (i->at + 4 > i->n) { i->bad = 1; return 0; } memcpy(&v, i->b + i->at, 4); i->at += 4; return v; }
static double i_dbl(in_buf *i) { double v = 0; i->at = (i->at + 7) & ~(size_t)7; if (i->at + 8 > i->n) { i->bad = 1; return 0; } memcpy(&v, i->b + i->at, 8); i->at += 8; return v; }
static const char *i_str(in_buf *i) { uint32_t l = i_u32(i); const char *s = (const char *)i->b + i->at; if (i->bad || i->at + l + 1 > i->n) { i->bad = 1; return ""; } i->at += l + 1; return s; }

/* ---- the simulator ------------------------------------------------------- */

#define MAXCS 64
static long elevations;
static int landing, deaf, xp11; /* X-Plane 11 has no pressure altitude of its own */
static double ground_worst;
static long ground_n;
static track own_track, fly_track;
static const char *fly_cs = "", *own_cs = "";
static double t0, frame_t;
/* The weather. In cold air an aircraft whose altimeter is right flies lower than it reads: swift sends what the altimeter would
 * read with the right setting (the simulator's altitude + alt_offset_m), and takes the same off again for the others. */
static double alt_offset_m, qnh_hpa = 1013.25;
#define PALT_FT(alt_m) (((alt_m) + alt_offset_m) / 0.3048 + (1013.25 - qnh_hpa) * 30.0)
static int earth_named(const char *s) { return strcmp(s, "wgs84") == 0 ? ON_WGS84 : strcmp(s, "model") == 0 ? ON_MODEL : ON_XPLANE; }

/* X-Plane gives speeds along the axes of its scenery's reference point, not of the aircraft. in and out: east, north, up. */
static void axes(double lat, double lon, double a[3][3])
{
    double sa = sin(lat * RAD), ca = cos(lat * RAD), so = sin(lon * RAD), co = cos(lon * RAD);
    a[0][0] = -so; a[0][1] = co; a[0][2] = 0;
    a[1][0] = -sa * co; a[1][1] = -sa * so; a[1][2] = ca;
    a[2][0] = ca * co; a[2][1] = ca * so; a[2][2] = sa;
}

static void at_reference(double lat, double lon, double ref_lat, double ref_lon, const double in[3], double out[3])
{
    double a[3][3], r[3][3], w[3];
    int i, k;
    axes(lat, lon, a);
    axes(ref_lat, ref_lon, r);
    for (i = 0; i < 3; i++) w[i] = in[0] * a[0][i] + in[1] * a[1][i] + in[2] * a[2][i];
    for (k = 0; k < 3; k++) out[k] = w[0] * r[k][0] + w[1] * r[k][1] + w[2] * r[k][2];
}

static state own_now;
static int tour;
static double jump_t, jump_other_t, jump_side_t;
static double ref_east, ref_north; /* where X-Plane's axes belong, degrees from where the flight begins */
static int up, up_other; /* files "up" and "up-other": swift's aircraft, or the other pilot's, is 10,000 ft higher */
static int away; /* a file "hop" beside the output: swift's aircraft goes on over Cork, without it over Dublin */

static state fly_at(double now)
{
    state s = at(&fly_track, now);
    if (up_other) s.alt_m += 3048;
    return s;
}

static int aside, stopped, fast; /* files "aside": swift's aircraft is 0.1 degree further north; "pause"; "fast": twice the simulation rate */
static double clock_was, clock_at, rate = 1; /* the time of swift's aircraft */

static double own_clock(double now) { return clock_was + (now - clock_at) * rate; }

static state own_at(double now)
{
    state s = at(&own_track, own_clock(now));
    if (up) s.alt_m += 3048;
    if (aside) s.lat += 0.1;
    if (away) { s.lat += 51.8413 - 53.42; s.lon = -8.4911 + (s.lon + 6.27) * cos(53.42 * RAD) / cos(51.8413 * RAD); }
    return s;
}

static int paused, frames, own_reads, vel_reads, com_reads, planes, writes_other;
static double own_last_read, own_gap, own_first;
static stats swift_writes = {.what = "swift writes the pilot into the simulator"}, shown = {.what = "in swift's simulator, every frame"}, pilot_sees = {.what = "the pilot sees swift's aircraft"};
static char planes_cs[MAXCS][16];
static FILE *events;
static int squawk = 2000, xmode = 2, ident;

static void note(const char *f, const char *a, const char *b)
{
    if (events) { fprintf(events, "%.3f ", unix_s() - t0); fprintf(events, f, a, b); fputc('\n', events); fflush(events); }
}

static const char TRAFFIC[] = "/xswiftbus/traffic", TRAFFIC_I[] = "org.swift_project.xswiftbus.traffic";

/* what stands on the screen: the last values written, looked at in every frame */
static double there[6];
static int have_there;

static uint32_t com_khz[2] = {118500, 121500};
static int typeless; /* the simulator does not say what the own aircraft is */

/* the first two heights written for each aircraft */
static void first_two(const char *who, double alt_ft)
{
    static struct { char cs[16]; double ft; int n; } W[MAXCS];
    int k;
    for (k = 0; k < MAXCS && W[k].cs[0] && strcmp(W[k].cs, who); k++) ;
    if (k == MAXCS || W[k].n > 1) return;
    snprintf(W[k].cs, sizeof W[k].cs, "%.15s", who);
    if (W[k].n++ == 0) W[k].ft = alt_ft;
    else { char a[80]; snprintf(a, sizeof a, "%.1f ft, then at %.1f ft", W[k].ft, alt_ft); note("%s is first written at %s", who, a); }
}

static void positions(in_buf *i)
{
    static char cs[MAXCS][16];
    static double v[6][MAXCS];
    uint32_t end, n = 0, k, a;
    double now = unix_s();
    end = i_u32(i);
    end += (uint32_t)i->at;
    while (i->at < end && !i->bad && n < MAXCS)
        snprintf(cs[n++], 16, "%s", i_str(i));
    for (a = 0; a < 6; a++) {
        uint32_t len = i_u32(i);
        i->at = (i->at + 7) & ~(size_t)7;
        if (len / 8 != n) { i->bad = 1; return; }
        for (k = 0; k < n; k++) v[a][k] = i_dbl(i);
    }
    for (k = 0; k < n && !i->bad; k++) {
        first_two(cs[k], v[2][k]);
        if (strcmp(cs[k], fly_cs) == 0) {
            state t = fly_at(now);
            /* only when the session has settled: the first second after it appears is left out by the caller's flag */
            compare(&swift_writes, &t, now, v[0][k], v[1][k], v[2][k] * 0.3048, v[5][k], v[3][k], v[4][k]);
            for (a = 0; a < 6; a++) there[a] = v[a][k];
            have_there = 1;
        } else {
            writes_other++;
        }
    }
}

/* From 165 to 195 s swift's own aircraft, and from 195 to 225 s the other pilot, has everything out and on. */
static int all_out(int which)
{
    double t = unix_s() - own_track.t0 - (which ? 195 : 165);
    return t >= 0 && t < 30;
}

/* gears flaps spoilers brakes slats sweeps thrusts elevators rudders ailerons, then land taxi beacon strobe nav, all by aircraft */
static void surfaces(in_buf *i)
{
    static char was[160];
    static char cs[MAXCS][16];
    char now[160];
    double v[10];
    uint32_t end = i_u32(i), n = 0, k, a, len, lamp[5];
    int me = -1;
    end += (uint32_t)i->at;
    while (i->at < end && !i->bad && n < MAXCS) snprintf(cs[n++], 16, "%s", i_str(i));
    for (k = 0; k < n; k++) if (strcmp(cs[k], fly_cs) == 0) me = (int)k;
    if (me < 0) return;
    for (a = 0; a < 10; a++) {
        len = i_u32(i); i->at = (i->at + 7) & ~(size_t)7;
        if (len / 8 != n) { i->bad = 1; return; }
        for (k = 0; k < n; k++) { double d = i_dbl(i); if ((int)k == me) v[a] = d; }
    }
    for (a = 0; a < 5; a++) {
        len = i_u32(i);
        if (len / 4 != n) { i->bad = 1; return; }
        for (k = 0; k < n; k++) { uint32_t d = i_u32(i); if ((int)k == me) lamp[a] = d; }
    }
    if (i->bad) return;
    snprintf(now, sizeof now, "gear %.0f flaps %.2f spoilers %.0f thrust %.2f landing %u taxi %u beacon %u strobe %u nav %u", v[0], v[1], v[2], v[6],
             (unsigned)lamp[0], (unsigned)lamp[1], (unsigned)lamp[2], (unsigned)lamp[3], (unsigned)lamp[4]);
    if (strcmp(was, now) != 0) { strcpy(was, now); note("swift shows %s: %s", fly_cs, now); }
}

static void call(link_ *l, uint32_t serial, int no_reply, const char *path, const char *iface, const char *m, in_buf *a)
{
    static out_buf r;
    const char *sig = "";
    int known = 1, signal_added = 0;
    char cs[16] = "";
    r.n = 0;
    (void)path;
#define IS(x) (strcmp(m, x) == 0)
    if (IS("getOwnAircraftSituationData")) {
        double now = unix_s();
        if (own_reads++ > 0) { if (now - own_last_read > own_gap) own_gap = now - own_last_read; } else own_first = now;
        own_last_read = now;
        o_dbl(&r, own_now.lat); o_dbl(&r, own_now.lon); o_dbl(&r, own_now.alt_m); o_dbl(&r, own_now.gs);
        o_dbl(&r, own_now.pitch); o_dbl(&r, own_now.bank); o_dbl(&r, own_now.hdg); o_dbl(&r, qnh_hpa / 33.8638866667);
        sig = "dddddddd";
    } else if (IS("getOwnAircraftVelocityData")) {
        double z = paused && !stopped ? 0 : 1; /* a pause by file leaves the speeds as they were, as X-Plane does */ /* the simulator's own axes: z is south, rates in rad/s: nose up, right wing down, nose right */
        vel_reads++;
        double in[3], v[3];
        if (tour) { /* profile "even": the reference point here, 1 degree east (flying west, then north), half a degree north */
            double s = unix_s() - t0;
            int now_at = s < 100 ? 0 : s < 232 ? 1 : 2;
            ref_east = now_at == 1; ref_north = now_at == 2 ? 0.5 : 0;
            if (now_at != tour - 1) { tour = now_at + 1; note("the axes belong to a point %s%s", now_at == 1 ? "1 degree east" : now_at == 2 ? "0.5 degrees north" : "here", ""); }
        }
        in[0] = z * own_now.ve; in[1] = z * own_now.vn; in[2] = z * own_now.vu;
        at_reference(own_now.lat, own_now.lon, 53.42 + ref_north, -6.27 + ref_east, in, v);
        o_dbl(&r, v[0]); o_dbl(&r, v[2]); o_dbl(&r, -v[1]);
        o_dbl(&r, z * own_now.q * RAD); o_dbl(&r, z * own_now.p * RAD); o_dbl(&r, z * own_now.r * RAD);
        sig = "dddddd";
    } else if (IS("getOwnAircraftCom1Data") || IS("getOwnAircraftCom2Data")) {
        com_reads++;
        o_u32(&r, com_khz[strstr(m, "Com1") ? 0 : 1]); o_u32(&r, 122800); o_dbl(&r, 1); o_u32(&r, 1); o_u32(&r, strstr(m, "Com1") != NULL);
        sig = "iidbb";
    } else if (IS("getOwnAircraftXpdr")) { o_u32(&r, (uint32_t)squawk); o_u32(&r, (uint32_t)xmode); o_u32(&r, (uint32_t)ident); sig = "iib";
    } else if (IS("getOwnAircraftLights")) { uint32_t x = (uint32_t)all_out(0); o_u32(&r, 1); o_u32(&r, x); o_u32(&r, 1); o_u32(&r, 1); o_u32(&r, x); sig = "bbbbb";
    } else if (IS("getOwnAircraftParts")) { double x = all_out(0); o_dbl(&r, x * 0.5); o_dbl(&r, own_now.ground ? 1 : x); o_dbl(&r, x); o_u32(&r, 16); o_dbl(&r, 80); o_dbl(&r, 80); sig = "dddad";
    } else if (IS("getOwnAircraftModelData")) { o_str(&r, typeless ? "C:\\sim\\Nameless.acf" : "C:\\sim\\B738.acf"); o_str(&r, typeless ? "" : "B738"); sig = "ss";
    } else if (IS("getAircraftIcaoCode")) { o_str(&r, typeless ? "" : "B738"); sig = "s";
    } else if (IS("getAircraftModelString") || IS("getAircraftName") || IS("getAircraftDescription")) { o_str(&r, "Boeing 737-800"); sig = "s";
    } else if (IS("getAircraftModelPath") || IS("getAircraftModelFilename")) { o_str(&r, typeless ? "C:\\sim\\Nameless.acf" : "C:\\sim\\B738.acf"); sig = "s";
    } else if (IS("getVersionNumber")) { o_str(&r, "0.15.170"); sig = "s";
    } else if (IS("getCommitHash") || IS("getAircraftLivery") || IS("getXPlaneInstallationPath") || IS("getXPlanePreferencesPath")) { o_str(&r, ""); sig = "s";
    } else if (IS("getSettingsJson")) { o_str(&r, "{}"); sig = "s";
    } else if (IS("getXPlaneVersionMajor")) { o_u32(&r, 12); sig = "i";
    } else if (IS("getXPlaneVersionMinor")) { o_u32(&r, 0); sig = "i";
    } else if (IS("isPaused")) { o_u32(&r, (uint32_t)paused); sig = "b";
    } else if (IS("isUsingRealTime")) { o_u32(&r, 0); sig = "b";
    } else if (IS("getFrameStats")) { o_dbl(&r, 50); o_dbl(&r, 1); o_dbl(&r, 0); o_dbl(&r, 0); sig = "dddd";
    } else if (IS("getAllWheelsOnGround") || IS("getAnyWheelOnGround")) { o_u32(&r, (uint32_t)own_now.ground); sig = "b";
    } else if (IS("getHeightAglM")) { o_dbl(&r, landing ? own_now.alt_m - OUR_GROUND : own_now.ground ? 0 : own_now.alt_m - 74); sig = "d";
    } else if (IS("getPressureAltitudeFt")) { o_dbl(&r, xp11 ? NAN : PALT_FT(own_now.alt_m)); sig = "d";
    } else if (IS("initialize") || IS("isDrawingLabels") || IS("loadPlanesPackage")) { o_u32(&r, 1); sig = "b"; if (IS("loadPlanesPackage")) note("load %s%s", i_str(a), "");
    } else if (IS("acquireMultiplayerPlanes")) { o_u32(&r, 1); o_str(&r, ""); sig = "bs";
    } else if (IS("setPlanesPositions")) { positions(a);
    } else if (IS("setPlanesSurfaces")) { surfaces(a);
    } else if (IS("addPlane")) {
        const char *model;
        snprintf(cs, sizeof cs, "%s", i_str(a));
        model = i_str(a);
        note("add %s as %s", cs, model);
        if (planes < MAXCS) snprintf(planes_cs[planes++], 16, "%s", cs);
        signal_added = 1;
    } else if (IS("removePlane")) { snprintf(cs, sizeof cs, "%s", i_str(a)); note("remove %s%s", cs, "");
    } else if (IS("removeAllPlanes")) { note("remove all%s%s", "", ""); planes = 0;
    } else if (IS("getElevationAtPosition")) {
        double lat, lon;
        snprintf(cs, sizeof cs, "%s", i_str(a));
        lat = i_dbl(a); lon = i_dbl(a); (void)i_dbl(a);
        if (elevations++ == 0) note("swift asks for the ground below %s%s", cs, "");
        o_str(&r, cs); o_dbl(&r, deaf ? NAN : OUR_GROUND); o_dbl(&r, lat); o_dbl(&r, lon); o_u32(&r, 0); sig = "sdddb";
    } else if (IS("getRemoteAircraftData")) {
        static char want[MAXCS][16];
        uint32_t end = i_u32(a), n = 0, k;
        end += (uint32_t)a->at;
        while (a->at < end && !a->bad && n < MAXCS) snprintf(want[n++], 16, "%s", i_str(a));
        { size_t at_, s0; o_pad(&r, 4); at_ = r.n; o_u32(&r, 0); s0 = r.n; for (k = 0; k < n; k++) o_str(&r, want[k]); { uint32_t len = (uint32_t)(r.n - s0); memcpy(r.b + at_, &len, 4); } }
        { int c; for (c = 0; c < 3; c++) { o_u32(&r, n * 8); o_pad(&r, 8); for (k = 0; k < n; k++) { state t = at(&fly_track, unix_s()); o_dbl(&r, c == 0 ? t.lat : c == 1 ? t.lon : deaf ? 0 : OUR_GROUND); } } }
        o_u32(&r, n * 4); for (k = 0; k < n; k++) o_u32(&r, 0);
        o_u32(&r, n * 8); o_pad(&r, 8); for (k = 0; k < n; k++) o_dbl(&r, 2.5);
        sig = "asadadadabad";
    } else if (strncmp(m, "set", 3) == 0 || IS("cleanup") || IS("addTextMessage") || IS("resetFrameTotals")) {
        if (IS("setFlightNetworkConnected")) note("network connected: %s%s", i_u32(a) ? "yes" : "no", "");
        else if (IS("setOwnCallsign")) note("own callsign %s%s", i_str(a), "");
        else if (IS("setTransponderCode")) squawk = (int)i_u32(a);
        else if (IS("setCom1ActiveKhz") || IS("setCom2ActiveKhz")) { /* the user has tuned in swift: it stays so, as in a real simulator */
            uint32_t khz = i_u32(a), *com = &com_khz[m[6] == '1' ? 0 : 1];
            if (khz != *com) { char t[40]; snprintf(t, sizeof t, "%u", (unsigned)khz); note("swift tunes %s to %s", com == com_khz ? "COM1" : "COM2", t); }
            *com = khz;
        }
    } else {
        known = 0;
        note("unknown call %s.%s", iface ? iface : "?", m);
    }
    if (!no_reply)
        emit(l, known ? 2 : 3, serial, NULL, NULL, NULL, sig, &r);
    if (signal_added) {
        r.n = 0;
        o_str(&r, cs);
        emit(l, 4, 0, TRAFFIC, TRAFFIC_I, "remoteAircraftAdded", "s", &r);
    }
}

static size_t message(link_ *l)
{
    in_buf h;
    uint32_t body, serial, fields, hend;
    const char *path = NULL, *iface = NULL, *member = NULL;
    size_t total;
    int type;
    if (l->n < 16) return 0;
    if (l->in[0] != 'l') { fprintf(stderr, "not little endian\n"); return l->n; }
    type = l->in[1];
    memcpy(&body, l->in + 4, 4); memcpy(&serial, l->in + 8, 4); memcpy(&fields, l->in + 12, 4);
    hend = (16 + fields + 7) & ~7u;
    total = (size_t)hend + body;
    if (total > sizeof l->in) { fprintf(stderr, "message too long\n"); return l->n; }
    if (l->n < total) return 0;
    h.b = l->in; h.n = 16 + fields; h.at = 16; h.bad = 0;
    while (h.at < h.n && !h.bad) {
        int code;
        char ty;
        h.at = (h.at + 7) & ~(size_t)7;
        if (h.at + 4 > h.n) break;
        code = h.b[h.at++];
        ty = (char)h.b[h.at + 1];
        h.at += (size_t)h.b[h.at] + 2;
        if (ty == 'g') h.at += (size_t)h.b[h.at] + 2;
        else if (ty == 'u') (void)i_u32(&h);
        else { const char *s = i_str(&h); if (code == 1) path = s; else if (code == 2) iface = s; else if (code == 3) member = s; }
    }
    if (type == 1 && member) {
        in_buf a;
        a.b = l->in + hend; a.n = body; a.at = 0; a.bad = 0;
        call(l, serial, l->in[2] & 1, path, iface, member, &a);
        if (a.bad) note("could not read %s%s", member, "");
    }
    return total;
}

static void take(link_ *l)
{
    size_t used = 0;
    for (;;) {
        if (l->stage == 0) { if (l->n < 1) break; used = 1; l->stage = 1; }
        else if (l->stage == 1) {
            unsigned char *e = l->n >= 2 ? memchr(l->in, '\n', l->n) : NULL;
            if (!e) break;
            used = (size_t)(e - l->in) + 1;
            if (memcmp(l->in, "AUTH", 4) == 0) put_bytes(l, "OK 0123456789abcdef0123456789abcdef\r\n", 37);
            else if (memcmp(l->in, "BEGIN", 5) == 0) l->stage = 2;
            else put_bytes(l, "ERROR\r\n", 7);
        } else {
            used = message(l);
            if (used == 0) break;
        }
        memmove(l->in, l->in + used, l->n - used);
        l->n -= used;
    }
}

static void traffic_signal(void)
{
    int i;
    for (i = 0; i < 4; i++)
        if (L[i].s != INVALID_SOCKET && L[i].stage == 2)
            emit(&L[i], 4, 0, TRAFFIC, TRAFFIC_I, "simFrame", "", NULL);
}

/* ---- the other pilot ----------------------------------------------------- */

static oa *K;
static volatile long online;
static uint64_t seen;
static double seen_at;

static void lib_log(void *ud, int32_t level, const char *line) { (void)ud; (void)level; fprintf(stderr, "lib: %s\n", line); }

/* After a jump: how long until the new height is shown, and was it ever shown at heights in between? */
static void jumped(double *jump, int *between, double now, double wrong_m, double size, const char *who)
{
    if (*jump == 0) return;
    if (fabs(wrong_m) > 20) { if (fabs(fabs(wrong_m) - size) > size / 100) ++*between; }
    else if (now - *jump > 0.05) {
        char a[80];
        snprintf(a, sizeof a, "%.2f s after the jump, %d looks at places in between", now - *jump, *between);
        note("%s is shown at its new place %s", who, a);
        *jump = 0; *between = 0;
    }
}

static void pilot_send(double now)
{
    state s = fly_at(now);
    oa_own o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.have_velocity = 1;
    o.lat = s.lat; o.lon = s.lon; o.alt_ft = (s.alt_m + alt_offset_m) / 0.3048;
    o.pitch = s.pitch; o.bank = s.bank; o.heading = s.hdg;
    o.vn = s.vn; o.ve = s.ve; o.vu = s.vu;
    o.pitch_rate = s.q; o.bank_rate = s.p; o.yaw_rate = s.r;
    o.on_ground = s.ground;
    o.squawk = 4321; o.xpdr = OA_XPDR_MODE_C;
    o.lights = OA_LIGHT_NAV | OA_LIGHT_BEACON | OA_LIGHT_STROBE;
    o.config = s.ground ? OA_CFG_GEAR_DOWN : 0;
    if (all_out(1)) {
        o.config = OA_CFG_GEAR_DOWN | OA_CFG_SPOILERS;
        o.lights |= OA_LIGHT_LANDING | OA_LIGHT_TAXI;
        o.flaps = 50;
    }
    o.engines = 3;
    if (landing) { /* its scenery has the runway at another height than swift's */
        o.have_ground = 1;
        o.ground_alt_ft = (OUR_GROUND - lower + alt_offset_m) / 0.3048; /* in the altitude it gives */
    }
    o.have_pressure_alt = 1;
    o.pressure_alt_ft = PALT_FT(s.alt_m);
    (void)oa_set_own(K, &o);
}

static void pilot_events(void)
{
    static oa_event ev;
    ev.size = sizeof ev;
    while (oa_next(K, &ev)) {
        switch (ev.type) {
        case OA_EV_ONLINE: InterlockedExchange(&online, 1); note("pilot online%s%s", "", ""); break;
        case OA_EV_RECONNECTING: note("pilot reconnecting: %s%s", ev.text ? ev.text : "", ""); break;
        case OA_EV_OFFLINE: note("pilot offline: %s%s", ev.text ? ev.text : "", ""); InterlockedExchange(&online, 0); break;
        case OA_EV_PEER_APPEAR: note("pilot sees %s (%s)", ev.peer.callsign, ev.peer.aircraft); if (strcmp(ev.peer.callsign, own_cs) == 0) { seen = ev.peer.session; seen_at = unix_s(); } break;
        case OA_EV_PEER_LEAVE: note("pilot loses %s%s", ev.peer.callsign, ""); if (ev.peer.session == seen) seen = 0; break;
        case OA_EV_MESSAGE:
            if (ev.msg.type == OA_MSG_TEXT) note("pilot got a text from %s: %s", ev.msg.from_name, ev.msg.text);
            break;
        default: break;
        }
    }
}

static double palt_worst;

static void pilot_look(double now)
{
    oa_pose p;
    static int32_t squawk_seen = -1, xpdr_seen = -1;
    state t;
    if (seen == 0 || oa_pose_now(K, seen, &p) != 0)
        return;
    if (p.squawk != squawk_seen || p.xpdr != xpdr_seen) {
        char a[16], b[16];
        snprintf(a, sizeof a, "%04d", (int)p.squawk); snprintf(b, sizeof b, "%d", (int)p.xpdr);
        note("pilot sees squawk %s mode %s", a, b);
        squawk_seen = p.squawk; xpdr_seen = p.xpdr;
    }
    {
        static char was[80];
        char look[80];
        snprintf(look, sizeof look, "gear %d spoilers %d flaps %d lights 0x%x engines 0x%x", (p.config & OA_CFG_GEAR_DOWN) != 0, (p.config & OA_CFG_SPOILERS) != 0,
                 (int)p.flaps, (unsigned)p.lights, (unsigned)p.engines);
        if (strcmp(was, look) != 0) { strcpy(was, look); note("pilot sees %s: %s", own_cs, look); }
    }
    if (now - seen_at < 5)
        return;
    t = own_at(now);
    { static int n; jumped(&jump_t, &n, now, p.alt_ft * 0.3048 - alt_offset_m - t.alt_m, 3048, own_cs); }
    { static int n; jumped(&jump_side_t, &n, now, (p.lat - t.lat) * RAD * EARTH, 0.1 * RAD * EARTH, own_cs); }
    compare(&pilot_sees, &t, now, p.lat, p.lon, p.alt_ft * 0.3048 - alt_offset_m, p.heading, p.pitch, p.bank);
    if (landing) {
        static double next_ground;
        double true_agl = t.alt_m - OUR_GROUND, agl = (p.alt_ft - p.ground_alt_ft) * 0.3048;
        if (p.have_ground && true_agl < 150 && (ground_n++ == 0 || fabs(agl - true_agl) > ground_worst)) ground_worst = fabs(agl - true_agl);
        if (now >= next_ground && true_agl < 200) {
            char a[80];
            next_ground = now + 5;
            snprintf(a, sizeof a, "%.1f m above its ground, has %s %.1f m", true_agl, p.have_ground ? "ground" : "no ground:", agl);
            note("pilot sees %s %s", own_cs, a);
        }
    }
    if (fabs(p.pressure_alt_ft - PALT_FT(t.alt_m)) > palt_worst) palt_worst = fabs(p.pressure_alt_ft - PALT_FT(t.alt_m));
}

/* ------------------------------------------------------------------------- */

static int there_is(const char *dir, const char *name)
{
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

static void remove_file(const char *dir, const char *name)
{
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    DeleteFileA(p);
}

static FILE *file(const char *dir, const char *name)
{
    char p[MAX_PATH];
    FILE *f;
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    f = fopen(p, "w");
    return f;
}

int main(int argc, char **argv)
{
    const char *join = NULL, *state_dir = NULL, *password = "", *out = ".", *profile = "flight";
    double fps = 50, seconds = 120, pause_at = -1, ident_at = -1, next, end, next_pilot = 0, next_look = 0;
    int port = 45001, i, earth_set = 0;
    uint32_t cid = 0;
    WSADATA w;
    SOCKET s;
    struct sockaddr_in a;
    char hop[MAX_PATH];
    for (i = 1; i + 1 < argc; i += 2) {
        const char *o = argv[i], *v = argv[i + 1];
        if (!strcmp(o, "--join")) join = v; else if (!strcmp(o, "--state")) state_dir = v;
        else if (!strcmp(o, "--cid")) cid = (uint32_t)atoi(v); else if (!strcmp(o, "--password")) password = v;
        else if (!strcmp(o, "--fly")) fly_cs = v; else if (!strcmp(o, "--own")) own_cs = v;
        else if (!strcmp(o, "--fps")) fps = atof(v); else if (!strcmp(o, "--seconds")) seconds = atof(v);
        else if (!strcmp(o, "--port")) port = atoi(v); else if (!strcmp(o, "--out")) out = v;
        else if (!strcmp(o, "--profile")) profile = v; else if (!strcmp(o, "--runway-lower")) lower = atof(v); else if (!strcmp(o, "--pause-at")) pause_at = atof(v);
        else if (!strcmp(o, "--qnh")) qnh_hpa = atof(v);
        else if (!strcmp(o, "--xp11")) xp11 = atoi(v);
        else if (!strcmp(o, "--typeless")) typeless = atoi(v);
        else if (!strcmp(o, "--ident-at")) ident_at = atof(v);
        else if (!strcmp(o, "--earth")) { earth = earth_named(v); earth_set = 1; }
        else if (!strcmp(o, "--axes-tour")) tour = atoi(v) ? 9 : 0;
        else if (!strcmp(o, "--ref-east")) ref_east = atof(v); else if (!strcmp(o, "--ref-north")) ref_north = atof(v);
        else if (!strcmp(o, "--alt-offset-ft")) alt_offset_m = atof(v) * 0.3048;
        else { fprintf(stderr, "unknown option %s\n", o); return 2; }
    }
    if (port == 0 && !earth_set) earth = ON_WGS84; /* simc.c is the simulator */
    CreateDirectoryA(out, NULL);
    snprintf(hop, sizeof hop, "%s\\hop", out);
    DeleteFileA(hop);
    remove_file(out, "up"); remove_file(out, "up-other"); remove_file(out, "aside"); remove_file(out, "pause"); remove_file(out, "fast");
    events = file(out, "events.txt");
    swift_writes.csv = file(out, "written.csv");
    pilot_sees.csv = file(out, "seen.csv");
    shown.csv = file(out, "shown.csv");
    t0 = unix_s();
    two_tracks(profile, seconds, t0, &own_track, &fly_track);
    landing = is_landing(profile);
    deaf = strcmp(profile, "landingdeaf") == 0;
    {
        FILE *f = fopen(TRACK_FILE, "w");
        if (f) { fprintf(f, "%.6f %.0f %s %s %.3f %.3f %.1f %.1f %.1f\n", t0, seconds, profile, fly_cs, alt_offset_m, qnh_hpa, fps, ident_at, lower); fclose(f); }
    }
    {
        FILE *f = file(out, "t0.txt");
        if (f) { fprintf(f, "%.6f\n", t0); fclose(f); }
    }
    WSAStartup(MAKEWORD(2, 2), &w);
    s = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((u_short)port);
    if (port != 0 && (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 4) != 0)) { fprintf(stderr, "port %d is taken\n", port); return 1; }
    for (i = 0; i < 4; i++) L[i].s = INVALID_SOCKET;
    if (join) {
        oa_config c;
        oa_login l;
        char err[200] = "";
        oa_config_init(&c);
        c.join_link = join; c.state_dir = state_dir; c.client_name = "simtest"; c.log = lib_log; c.log_level = OA_LOG_WARN;
        if ((K = oa_new(&c, err, sizeof err)) == NULL) { fprintf(stderr, "library: %s\n", err); return 1; }
        memset(&l, 0, sizeof l);
        l.size = sizeof l; l.role = OA_PILOT; l.callsign = fly_cs; l.password = password; l.real_name = "Sim Test"; l.cid = cid; l.rating = 1;
        pilot_send(unix_s());
        if (oa_connect(K, &l) != 0) { fprintf(stderr, "cannot connect\n"); return 1; }
    }
    timeBeginPeriod(1);
    next = t0;
    end = t0 + seconds;
    while (frame_t < end) {
        fd_set r;
        struct timeval tv = {0, 0};
        double now = unix_s();
        if (now < next) { if (next - now > 0.002) Sleep(1); else SwitchToThread(); continue; }
        next += 1 / fps;
        if (next < now) next = now + 1 / fps;
        frame_t = now;
        /* one frame of the simulator: the world moves, then it answers what came since the last one */
        if (pause_at >= 0 && now - t0 >= pause_at) paused = 1;
        if (frames % 25 == 0) {
            int is = GetFileAttributesA(hop) != INVALID_FILE_ATTRIBUTES;
            int u = there_is(out, "up"), o = there_is(out, "up-other");
            if (u != up) { up = u; jump_t = now; note("swift's aircraft is put 10,000 ft %s%s", u ? "up" : "down", ""); }
            if (o != up_other) { up_other = o; jump_other_t = now; note("the other pilot's aircraft is put 10,000 ft %s%s", o ? "up" : "down", ""); }
            if ((u = there_is(out, "aside")) != aside) { aside = u; jump_side_t = now; note("swift's aircraft is put 11 km %s%s", u ? "north" : "south", ""); }
            if ((u = there_is(out, "pause")) != stopped || (o = there_is(out, "fast")) != fast) {
                clock_was = own_clock(now); clock_at = now;
                stopped = paused = there_is(out, "pause"); fast = there_is(out, "fast");
                rate = stopped ? 0 : fast ? 2 : 1;
                note("swift's simulator: %s%s", stopped ? "paused" : fast ? "twice the rate" : "goes on", "");
            }
            if (is != away) { away = is; note("swift's aircraft is put down at %s%s", is ? "Cork" : "Dublin", ""); }
        }
        if (!paused) own_now = own_at(now);
        FD_ZERO(&r);
        if (port != 0) FD_SET(s, &r);
        for (i = 0; i < 4; i++) if (L[i].s != INVALID_SOCKET) FD_SET(L[i].s, &r);
        if (port != 0 && select(0, &r, NULL, NULL, &tv) > 0) {
            if (FD_ISSET(s, &r))
                for (i = 0; i < 4; i++)
                    if (L[i].s == INVALID_SOCKET) {
                        u_long one = 1;
                        BOOL nd = TRUE;
                        L[i].s = accept(s, NULL, NULL);
                        ioctlsocket(L[i].s, FIONBIO, &one);
                        setsockopt(L[i].s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nd, sizeof nd);
                        L[i].stage = 0; L[i].n = 0;
                        note("swift connects%s%s", "", "");
                        break;
                    }
            for (i = 0; i < 4; i++)
                if (L[i].s != INVALID_SOCKET && FD_ISSET(L[i].s, &r)) {
                    int k = recv(L[i].s, (char *)L[i].in + L[i].n, (int)(sizeof L[i].in - L[i].n), 0);
                    if (k <= 0) { if (k == 0 || WSAGetLastError() != WSAEWOULDBLOCK) { closesocket(L[i].s); L[i].s = INVALID_SOCKET; note("swift disconnects%s%s", "", ""); } continue; }
                    L[i].n += (size_t)k;
                    take(&L[i]);
                }
        }
        if (ident_at >= 0) {
            int is = now - t0 >= ident_at && now - t0 < ident_at + 18;
            if (is != ident) { ident = is; note("the simulator's own ident: %s%s", is ? "on" : "off", ""); }
        }
        if (have_there) {
            static int n;
            state t = fly_at(now);
            jumped(&jump_other_t, &n, now, there[2] * 0.3048 - t.alt_m, 3048, fly_cs);
            compare(&shown, &t, now, there[0], there[1], there[2] * 0.3048, there[5], there[3], there[4]);
        }
        if (++frames % 2 == 0) traffic_signal();
        if (K) {
            pilot_events();
            if (now >= next_pilot) { next_pilot = now + 0.0333; pilot_send(unix_s()); }
            if (now >= next_look) { next_look = now + 0.0333; pilot_look(unix_s()); }
        }
    }
    printf("%d frames, %.1f a second, profile %s, earth %d, axes %.1f east %.1f north\n", frames, frames / seconds, profile, earth, ref_east, ref_north);
    printf("own aircraft read %d times (%.1f a second, longest gap %.0f ms), velocities %d, radios %d\n", own_reads,
           own_reads > 1 ? (own_reads - 1) / (own_last_read - own_first) : 0, own_gap * 1000, vel_reads, com_reads);
    printf("aircraft added %d, writes for others %d, questions for the ground %ld\n", planes, writes_other, elevations);
    report(&swift_writes);
    report(&shown);
    report(&pilot_sees);
    printf("weather: QNH %.1f hPa, the air makes %.0f ft; the pressure altitude the pilot sees of swift is wrong by at most %.1f ft\n",
           qnh_hpa, alt_offset_m / 0.3048, palt_worst);
    if (landing) printf("height of swift's aircraft above its own ground, as the pilot gets it: %ld looks, wrong by at most %.2f m\n", ground_n, ground_worst);
    if (K) { oa_disconnect(K); Sleep(500); pilot_events(); oa_free(K); }
    return 0;
}
