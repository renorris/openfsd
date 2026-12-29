/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Test only. A stand-in for X-Plane and the xPilot plug-in: our own code, speaking the interface the
 * client's published source describes. It is not X-Plane: what it says about X-Plane's own behaviour is what the
 * documentation says.
 *
 *   xpsim OUTDIR [--fps N] [--no-rpos] [--xp11] [--seconds N]
 *
 * UDP 127.0.0.1:49000: subscriptions of single values (RREF), the position message (RPOS), DREF and CMND.
 * Named pipe: the message socket the plug-in listens on. UDP 127.0.0.1:49160: commands for the test, plain text:
 *   track parked|straight|turn|climb|roll    set REF VALUE    say TEXT    msg CALLSIGN TEXT    metar ICAO
 *   atis CALLSIGN    wallop TEXT    shutdown    quit
 *   ptt SECONDS      the key is down for so long           hang SECONDS     it says nothing for so long, as when it loads
 *   tune 1|2 KHZ     com 1|2   the radio that transmits    listen 1|2 0|1   it receives    volume 1|2 0..1    power 0|1
 * Written to OUTDIR, times in seconds of the system clock:
 *   sim.log      connections, subscriptions, commands, and every message except motion
 *   moves.csv    every motion update received: t, callsign and its numbers
 *   frames.csv   every frame, each aircraft as the plug-in would draw it (plugmodel.c)
 *   own.csv      every frame, the own aircraft's true motion */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plugmodel.h"

#define RAD 0.017453292519943295
/* Metres to degrees on a sphere of its own, with the height: X-Plane's earth is a sphere, its radius is not public.
 * On a steady heading the way east is that of the line of constant heading, not of one parallel. */
static double g_earth = 6378000;
static double to_lat(double lat0, double n, double alt) { return lat0 + n / ((g_earth + alt) * RAD); }
static double to_lon(double lon0, double lat0, double lat, double e, double n, int steady, double alt)
{
    double q = steady && fabs(n) > 1 ? (log(tan((90 + lat) / 2 * RAD)) - log(tan((90 + lat0) / 2 * RAD))) / ((lat - lat0) * RAD) : 1 / cos(lat * RAD);
    return lon0 + e / ((g_earth + alt) * RAD) * q;
}

static FILE *g_log, *g_moves, *g_frames, *g_ownf;
static double now(void)
{
    FILETIME f;
    GetSystemTimePreciseAsFileTime(&f);
    return (double)((((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) - 116444736000000000ull) / 1e7;
}
static void say(const char *fmt, ...)
{
    va_list a;
    fprintf(g_log, "%.4f ", now());
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}

/* ---- the simulated values -------------------------------------------------- */

typedef struct { const char *name; double v; } ref;
static ref R[] = {
    {"sim/cockpit2/switches/avionics_power_on", 1}, {"sim/cockpit2/radios/actuators/audio_com_selection", 6},
    {"sim/cockpit2/radios/actuators/audio_selection_com1", 1}, {"sim/cockpit2/radios/actuators/audio_selection_com2", 0},
    {"sim/cockpit2/radios/actuators/com1_frequency_hz_833", 118605}, {"sim/cockpit2/radios/actuators/com2_frequency_hz_833", 121500},
    {"sim/cockpit2/radios/actuators/audio_volume_com1", 0.5}, {"sim/cockpit2/radios/actuators/audio_volume_com2", 0.5},
    {"sim/cockpit/radios/transponder_mode", 0}, {"sim/cockpit/radios/transponder_id", 0}, {"sim/cockpit/radios/transponder_code", 2000},
    {"sim/cockpit2/switches/beacon_on", 1}, {"sim/cockpit2/switches/landing_lights_on", 0}, {"sim/cockpit2/switches/taxi_light_on", 0},
    {"sim/cockpit2/switches/navigation_lights_on", 1}, {"sim/cockpit2/switches/strobe_lights_on", 0},
    {"sim/flightmodel/position/latitude", 0}, {"sim/flightmodel/position/longitude", 0}, {"sim/flightmodel/position/elevation", 0},
    {"sim/flightmodel/position/y_agl", 0}, {"sim/flightmodel2/position/pressure_altitude", 0}, {"sim/weather/barometer_sealevel_inhg", 30.10},
    {"sim/weather/aircraft/altimeter_temperature_error", -120}, {"sim/flightmodel/position/theta", 0}, {"sim/flightmodel/position/psi", 0},
    {"sim/flightmodel/position/phi", 0}, {"sim/flightmodel/position/local_vx", 0}, {"sim/flightmodel/position/local_vy", 0},
    {"sim/flightmodel/position/local_vz", 0}, {"sim/flightmodel/position/Qrad", 0}, {"sim/flightmodel/position/Rrad", 0},
    {"sim/flightmodel/position/Prad", 0}, {"sim/flightmodel/position/groundspeed", 0}, {"sim/aircraft/engine/acf_num_engines", 2},
    {"sim/flightmodel/engine/ENGN_running[0]", 1}, {"sim/flightmodel/engine/ENGN_running[1]", 1},
    {"sim/flightmodel/failures/onground_any", 1}, {"sim/cockpit/switches/gear_handle_status", 1}, {"sim/flightmodel/controls/flaprat", 0},
    {"sim/cockpit2/controls/speedbrake_ratio", 0}, {"sim/operation/prefs/replay_mode", 0}, {"sim/time/paused", 0},
    {"sim/version/xplane_internal_version", 121100}, {"sim/operation/misc/frame_rate_period", 0.025},
    {"xpilot/ptt", 0}, {"xpilot/audio/com1_on_headset", 1}, {"xpilot/audio/com2_on_headset", 1}, {"xpilot/audio/split_audio_channels", 0},
    {"xpilot/audio/com1_rx", 0}, {"xpilot/audio/com2_rx", 0}, {"xpilot/audio/vu", 0}, {"xpilot/selcal_mute_override", 0},
};
enum { NR = sizeof R / sizeof R[0] };
static ref *find_ref(const char *n)
{
    size_t i;
    for (i = 0; i < NR; i++)
        if (strcmp(R[i].name, n) == 0)
            return &R[i];
    return NULL;
}
static void set_ref(const char *n, double v)
{
    ref *r = find_ref(n);
    if (r != NULL)
        r->v = v;
}

/* The own aircraft: exact motion by time, so every frame's numbers belong together. */
static struct { char track[16]; double t0, lat0, lon0, alt0, hdg0; } own = {"parked", 0, 53.42, -6.27, 74, 70};
static struct { double lat, lon, alt, pitch, bank, hdg, vn, ve, vu, p, q, r, lx, ly, lz; } o; /* l: as X-Plane gives them */
/* X-Plane's speeds are along the axes at a reference point nearby (east, up, south THERE), not at the aircraft. */
static double g_ref_lat = 53.5, g_ref_lon = -6.5;
static void axes(double lat, double lon, double e[3], double n[3], double u[3])
{
    double a = lat * RAD, b = lon * RAD;
    e[0] = -sin(b); e[1] = cos(b); e[2] = 0;
    n[0] = -sin(a) * cos(b); n[1] = -sin(a) * sin(b); n[2] = cos(a);
    u[0] = cos(a) * cos(b); u[1] = cos(a) * sin(b); u[2] = sin(a);
}
static void to_local(void)
{
    double e[3], n[3], u[3], E[3], N[3], U[3];
    int i;
    axes(o.lat, o.lon, e, n, u);
    axes(g_ref_lat, g_ref_lon, E, N, U);
    o.lx = o.ly = o.lz = 0;
    for (i = 0; i < 3; i++) {
        double v = o.ve * e[i] + o.vn * n[i] + o.vu * u[i];
        o.lx += v * E[i]; o.ly += v * U[i]; o.lz -= v * N[i];
    }
}
/* The simulator's own time: stands in a pause, runs twice as fast at twice the rate. The speeds it gives stay as they are. */
static double g_rate = 1, g_simt, g_simlast;
static double simtime(double t)
{
    if (g_simlast > 0 && t > g_simlast) g_simt += (t - g_simlast) * g_rate;
    if (t > g_simlast) g_simlast = t;
    return g_simt;
}
static void fly(double t)
{
    double s = simtime(t) - own.t0, h = own.hdg0 * RAD, v = 128.6, n = 0, e = 0, c;
    memset(&o, 0, sizeof o);
    o.alt = own.alt0;
    o.hdg = own.hdg0;
    if (strcmp(own.track, "parked") != 0) {
        o.pitch = 2;
        o.vn = v * cos(h);
        o.ve = v * sin(h);
        n = o.vn * s;
        e = o.ve * s;
    }
    if (strcmp(own.track, "turn") == 0) {
        double w = 3 * RAD, b = 25 * RAD;
        n = v / w * (sin(h + w * s) - sin(h));
        e = v / w * (cos(h) - cos(h + w * s));
        o.hdg = fmod(own.hdg0 + 3 * s, 360);
        o.bank = 25;
        o.vn = v * cos(h + w * s);
        o.ve = v * sin(h + w * s);
        c = cos(2 * RAD);
        o.p = -w * sin(2 * RAD);
        o.q = w * sin(b) * c;
        o.r = w * cos(b) * c;
    } else if (strcmp(own.track, "climb") == 0) {
        o.vu = 12;
        o.alt += 12 * s;
        o.pitch = 7;
    } else if (strcmp(own.track, "roll") == 0) {
        double x = fmod(s, 8);
        o.bank = x < 2 ? 15 * x : x < 4 ? 30 : x < 6 ? 30 - 15 * (x - 4) : 0;
        o.p = (x < 2 ? 15 : x < 4 ? 0 : x < 6 ? -15 : 0) * RAD;
    }
    o.lat = to_lat(own.lat0, n, o.alt);
    o.lon = to_lon(own.lon0, own.lat0, o.lat, e, n, strcmp(own.track, "turn") != 0, o.alt);
    to_local();
    set_ref("sim/flightmodel/position/latitude", o.lat);
    set_ref("sim/flightmodel/position/longitude", o.lon);
    set_ref("sim/flightmodel/position/elevation", o.alt);
    set_ref("sim/flightmodel/position/y_agl", strcmp(own.track, "parked") == 0 ? 0 : o.alt - 74);
    /* The altimeter, set to the local pressure, shows the true altitude plus its temperature error; set to standard
     * pressure it shows the pressure altitude. */
    set_ref("sim/flightmodel2/position/pressure_altitude", o.alt * 3.28084 + find_ref("sim/weather/aircraft/altimeter_temperature_error")->v +
            (1013.25 - find_ref("sim/weather/barometer_sealevel_inhg")->v * 33.8639) * 30);
    set_ref("sim/flightmodel/position/theta", o.pitch);
    set_ref("sim/flightmodel/position/psi", o.hdg);
    set_ref("sim/flightmodel/position/phi", o.bank);
    set_ref("sim/flightmodel/position/local_vx", o.lx);
    set_ref("sim/flightmodel/position/local_vy", o.ly);
    set_ref("sim/flightmodel/position/local_vz", o.lz);
    set_ref("sim/flightmodel/position/Prad", o.p);
    set_ref("sim/flightmodel/position/Qrad", o.q);
    set_ref("sim/flightmodel/position/Rrad", o.r);
    set_ref("sim/flightmodel/position/groundspeed", sqrt(o.vn * o.vn + o.ve * o.ve));
    set_ref("sim/flightmodel/failures/onground_any", strcmp(own.track, "parked") == 0);
}

/* ---- UDP -------------------------------------------------------------------- */

static struct { int used, id, hz; ref *r; double due; struct sockaddr_in to; } subs[256];
static struct { int hz; double due; struct sockaddr_in to; } rpos;
static SOCKET g_udp, g_ctl;
static int g_no_rpos;
static double g_key_until, g_hang_until; /* the key and a simulator that stands still: 0, or when it is over */
static double g_vu;                      /* the highest since the last line about it */
static double g_ident_until;

static void on_udp(const char *d, int n, const struct sockaddr_in *from)
{
    if (n >= 14 && memcmp(d, "RREF", 5) == 0) {
        int32_t hz, id;
        char name[401];
        int i, k = -1;
        ref *r;
        memcpy(&hz, d + 5, 4);
        memcpy(&id, d + 9, 4);
        memset(name, 0, sizeof name);
        memcpy(name, d + 13, (size_t)(n - 13 > 400 ? 400 : n - 13));
        r = find_ref(name);
        for (i = 0; i < 256; i++) {
            if (subs[i].used && subs[i].id == id && subs[i].to.sin_port == from->sin_port) { k = i; break; }
            if (!subs[i].used && k < 0) k = i;
        }
        if (k < 0) return;
        if (!subs[k].used || subs[k].hz != hz)
            say("subscribe id %d at %d Hz: %s%s", (int)id, (int)hz, name, r ? "" : " (not simulated: 0)");
        subs[k].used = hz > 0;
        subs[k].id = id;
        subs[k].hz = hz;
        subs[k].r = r;
        subs[k].to = *from;
    } else if (n >= 6 && memcmp(d, "RPOS", 5) == 0) {
        char num[12] = {0};
        memcpy(num, d + 5, (size_t)(n - 5 > 10 ? 10 : n - 5));
        if (g_no_rpos) return;
        if (rpos.hz != atoi(num))
            say("position message at %s Hz", num);
        rpos.hz = atoi(num);
        rpos.to = *from;
    } else if (n >= 10 && memcmp(d, "DREF", 5) == 0) {
        float v;
        char name[501];
        memcpy(&v, d + 5, 4);
        memset(name, 0, sizeof name);
        memcpy(name, d + 9, (size_t)(n - 9 > 500 ? 500 : n - 9));
        if (strcmp(name, "sim/cockpit2/radios/actuators/transponder_code") == 0)
            set_ref("sim/cockpit/radios/transponder_code", v);
        if (strcmp(name, "xpilot/audio/vu") == 0) { /* a hundred times a second */
            if (v > g_vu) g_vu = v;
        } else if (strncmp(name, "xpilot/audio/com", 16) != 0 || strstr(name, "_rx") == NULL)
            say("set %s = %g", name, v);
        else if (find_ref(name) != NULL && (find_ref(name)->v > 0) != (v > 0)) /* its lamp, twenty times a second */
            say("lamp %s %s", name, v > 0 ? "on" : "off");
        set_ref(name, v);
    } else if (n >= 6 && memcmp(d, "CMND", 5) == 0) {
        char name[256];
        memset(name, 0, sizeof name);
        memcpy(name, d + 5, (size_t)(n - 5 > 255 ? 255 : n - 5));
        say("command %s", name);
        if (strcmp(name, "sim/transponder/transponder_ident") == 0) {
            set_ref("sim/cockpit/radios/transponder_id", 1);
            g_ident_until = now() + 18;
        }
    }
}
static unsigned long n_rref, n_rpos;
static void udp_out(double t)
{
    char pkt[1400];
    int i, n = 5;
    struct sockaddr_in to;
    if (t < g_hang_until) return;
    memset(&to, 0, sizeof to);
    memcpy(pkt, "RREF,", 5);
    for (i = 0; i < 256; i++) {
        float v;
        if (!subs[i].used || t < subs[i].due) continue;
        subs[i].due = (subs[i].due < t - 0.5 ? t : subs[i].due) + 1.0 / subs[i].hz;
        v = subs[i].r ? (float)subs[i].r->v : 0;
        memcpy(pkt + n, &subs[i].id, 4);
        memcpy(pkt + n + 4, &v, 4);
        n += 8;
        to = subs[i].to;
        if (n > 1390) {
            sendto(g_udp, pkt, n, 0, (struct sockaddr *)&to, sizeof to);
            n = 5;
        }
    }
    if (n > 5) {
        sendto(g_udp, pkt, n, 0, (struct sockaddr *)&to, sizeof to);
        n_rref++;
    }
    if (rpos.hz > 0 && t >= rpos.due) {
        double d[3];
        float f[10];
        rpos.due = (rpos.due < t - 0.5 ? t : rpos.due) + 1.0 / rpos.hz;
        d[0] = o.lon; d[1] = o.lat; d[2] = o.alt;
        f[0] = (float)(o.alt - 74);
        f[1] = (float)o.pitch; f[2] = (float)o.hdg; f[3] = (float)o.bank;
        f[4] = (float)o.lx; f[5] = (float)o.ly; f[6] = (float)o.lz;
        f[7] = (float)o.p; f[8] = (float)o.q; f[9] = (float)o.r;
        memcpy(pkt, "RPOS4", 5);
        memcpy(pkt + 5, d, 24);
        memcpy(pkt + 29, f, 40);
        sendto(g_udp, pkt, 69, 0, (struct sockaddr *)&rpos.to, sizeof rpos.to);
        n_rpos++;
    }
}

/* ---- MessagePack ------------------------------------------------------------ */

typedef struct { unsigned char b[70000]; size_t n; } mp;
static void mp_u8(mp *m, unsigned v) { if (m->n < sizeof m->b) m->b[m->n++] = (unsigned char)v; }
static void mp_arr(mp *m, unsigned n) { mp_u8(m, 0x90 | n); }
static void mp_str(mp *m, const char *s)
{
    size_t n = strlen(s);
    if (n < 32) mp_u8(m, 0xa0 | (unsigned)n);
    else { mp_u8(m, 0xda); mp_u8(m, (unsigned)(n >> 8)); mp_u8(m, (unsigned)n & 255); }
    while (*s) mp_u8(m, (unsigned char)*s++);
}
static void mp_int(mp *m, int v) { mp_u8(m, 0xd2); mp_u8(m, (unsigned)v >> 24); mp_u8(m, (unsigned)v >> 16 & 255); mp_u8(m, (unsigned)v >> 8 & 255); mp_u8(m, (unsigned)v & 255); }

typedef struct { const unsigned char *p, *end; int bad; } rd;
static uint64_t be(rd *r, int n)
{
    uint64_t v = 0;
    if (r->end - r->p < n) { r->bad = 1; return 0; }
    while (n-- > 0) v = v << 8 | *r->p++;
    return v;
}
/* One value as text, and as a number. Arrays in brackets. */
static void val(rd *r, char *out, size_t cap, double *num, int depth)
{
    unsigned c;
    size_t n = 0, i;
    int arr = 0, str = 0;
    double d = 0;
    if (num) *num = 0;
    if (cap) out[0] = 0;
    if (depth > 6 || r->p >= r->end) { r->bad = 1; return; }
    c = *r->p++;
    if (c < 0x80) d = c;
    else if (c >= 0xe0) d = (int)c - 256;
    else if (c >= 0xa0 && c < 0xc0) { n = c & 31; str = 1; }
    else if (c >= 0x90 && c < 0xa0) { n = c & 15; arr = 1; }
    else switch (c) {
        case 0xc0: snprintf(out, cap, "nil"); return;
        case 0xc2: snprintf(out, cap, "false"); return;
        case 0xc3: snprintf(out, cap, "true"); if (num) *num = 1; return;
        case 0xca: { uint32_t u = (uint32_t)be(r, 4); float f; memcpy(&f, &u, 4); d = f; break; }
        case 0xcb: { uint64_t u = be(r, 8); memcpy(&d, &u, 8); break; }
        case 0xcc: d = (double)be(r, 1); break;
        case 0xcd: d = (double)be(r, 2); break;
        case 0xce: d = (double)be(r, 4); break;
        case 0xcf: d = (double)be(r, 8); break;
        case 0xd0: d = (int8_t)be(r, 1); break;
        case 0xd1: d = (int16_t)be(r, 2); break;
        case 0xd2: d = (int32_t)be(r, 4); break;
        case 0xd3: d = (double)(int64_t)be(r, 8); break;
        case 0xd9: n = (size_t)be(r, 1); str = 1; break;
        case 0xda: n = (size_t)be(r, 2); str = 1; break;
        case 0xdb: n = (size_t)be(r, 4); str = 1; break;
        case 0xdc: n = (size_t)be(r, 2); arr = 1; break;
        default: r->bad = 1; return;
        }
    if (str) {
        if ((size_t)(r->end - r->p) < n) { r->bad = 1; return; }
        snprintf(out, cap, "%.*s", (int)n, (const char *)r->p);
        r->p += n;
    } else if (arr) {
        size_t k = (size_t)snprintf(out, cap, "[");
        for (i = 0; i < n && !r->bad; i++) {
            char s[400];
            val(r, s, sizeof s, NULL, depth + 1);
            if (k < cap) k += (size_t)snprintf(out + k, cap - k, "%s%s", i ? " | " : "", s);
        }
        if (k < cap) snprintf(out + k, cap - k, "]");
    } else {
        snprintf(out, cap, "%.9g", d);
        if (num) *num = d;
    }
}

/* ---- the message socket: nng "pair1" over a named pipe ----------------------- */

static HANDLE g_pipe = INVALID_HANDLE_VALUE;
static volatile LONG g_up;
static CRITICAL_SECTION g_q;
static struct { size_t n; unsigned char *b; double t; } q[4096];
static size_t q_head, q_n;
static unsigned long q_lost;

static int io(HANDLE p, int wr, void *b, DWORD n)
{
    OVERLAPPED ov;
    unsigned char *at = b;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    while (n > 0) {
        DWORD got = 0;
        BOOL ok = wr ? WriteFile(p, at, n, NULL, &ov) : ReadFile(p, at, n, NULL, &ov);
        if ((!ok && GetLastError() != ERROR_IO_PENDING) || !GetOverlappedResult(p, &ov, &got, TRUE) || got == 0) break;
        at += got;
        n -= got;
    }
    CloseHandle(ov.hEvent);
    return n == 0 ? 0 : -1;
}
static void pipe_send(const mp *m)
{
    unsigned char h[13];
    uint64_t n = m->n + 4;
    int i;
    if (!g_up) return;
    h[0] = 1;
    for (i = 0; i < 8; i++) h[1 + i] = (unsigned char)(n >> (56 - 8 * i));
    h[9] = h[10] = h[11] = 0;
    h[12] = 1; /* hops */
    if (io(g_pipe, 1, h, 13) != 0 || io(g_pipe, 1, (void *)m->b, (DWORD)m->n) != 0) InterlockedExchange(&g_up, 0);
}
static DWORD WINAPI pipe_thread(void *arg)
{
    (void)arg;
    for (;;) {
        static const unsigned char HELLO[8] = {0, 'S', 'P', 0, 0, 0x11, 0, 0};
        unsigned char b[13];
        OVERLAPPED ov;
        DWORD got;
        g_pipe = CreateNamedPipeA("\\\\.\\pipe\\/tmp//xpilot.ipc", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 20, 1 << 20, 0, NULL);
        if (g_pipe == INVALID_HANDLE_VALUE) { say("cannot make the pipe: %lu", GetLastError()); Sleep(1000); continue; }
        memset(&ov, 0, sizeof ov);
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!ConnectNamedPipe(g_pipe, &ov) && GetLastError() == ERROR_IO_PENDING) (void)GetOverlappedResult(g_pipe, &ov, &got, TRUE);
        CloseHandle(ov.hEvent);
        memcpy(b, HELLO, 8);
        if (io(g_pipe, 1, b, 8) == 0 && io(g_pipe, 0, b, 8) == 0) {
            say("client connected (greeting %02x %c%c %02x proto %02x%02x)", b[0], b[1], b[2], b[3], b[4], b[5]);
            InterlockedExchange(&g_up, 1);
            while (io(g_pipe, 0, b, 13) == 0) {
                uint64_t n = 0;
                unsigned char *m;
                int i;
                for (i = 0; i < 8; i++) n = n << 8 | b[1 + i];
                if (b[0] != 1 || n < 4 || n > 1 << 20) { say("bad frame"); break; }
                m = malloc((size_t)n);
                if (m == NULL || io(g_pipe, 0, m, (DWORD)n - 4) != 0) { free(m); break; }
                EnterCriticalSection(&g_q);
                if (q_n < 4096) { size_t k = (q_head + q_n++) % 4096; q[k].b = m; q[k].n = (size_t)n - 4; q[k].t = now(); }
                else { q_lost++; free(m); }
                LeaveCriticalSection(&g_q);
            }
        }
        InterlockedExchange(&g_up, 0);
        say("client gone");
        DisconnectNamedPipe(g_pipe);
        CloseHandle(g_pipe);
    }
    return 0;
}

/* ---- the plug-in -------------------------------------------------------------- */

static struct ac { int used; char cs[32]; plug_ac m; double heard; unsigned long moves; plug_gnd g; } A[512];
static double g_field = 74 * 3.28084; /* the scenery is flat; "field FT" changes it */
static struct ac *ac(const char *cs)
{
    int i;
    for (i = 0; i < 512; i++) if (A[i].used && strcmp(A[i].cs, cs) == 0) return &A[i];
    return NULL;
}
static void reply1(const char *type, const char *s)
{
    static mp m;
    m.n = 0;
    mp_arr(&m, 2); mp_str(&m, type); mp_arr(&m, 1); mp_str(&m, s);
    pipe_send(&m);
}
static void message(const unsigned char *b, size_t n, double got, double t)
{
    rd r;
    char type[32], f[20][1200];
    double v[20];
    unsigned c, k = 0, i;
    static mp m;
    r.p = b; r.end = b + n; r.bad = 0;
    if (n < 2 || *r.p++ != 0x92) { say("message that is no pair"); return; }
    val(&r, type, sizeof type, NULL, 0);
    c = r.p < r.end ? *r.p++ : 0;
    if (c >= 0x90 && c < 0xa0) k = c & 15;
    else if (c == 0xdc) k = (unsigned)be(&r, 2);
    memset(v, 0, sizeof v);
    for (i = 0; i < k && i < 20; i++) val(&r, f[i], sizeof f[i], &v[i], 0);
    for (; i < 20; i++) f[i][0] = 0;
    if (r.bad) { say("%s: cannot be read", type); return; }
    if (strcmp(type, "FSTPOS") == 0) {
        struct ac *a = ac(f[0]);
        fprintf(g_moves, "%.4f,%s", got, f[0]);
        for (i = 1; i < 16; i++) fprintf(g_moves, ",%.9g", v[i]);
        fprintf(g_moves, ",%d\n", a != NULL);
        if (a != NULL) {
            /* lat lon alt agl heading bank pitch vx vy vz vp vh vb wheel speed */
            plug_update(&a->m, t, v[1], v[2], v[3], v[7], v[6], v[5], v[8], v[9], v[10], -v[11], v[12], -v[13]);
            a->moves++;
            a->g.has_agl = 1;
            a->g.agl = v[4];
            a->g.keep_s = 1.75; /* 3.0.2 */
            plug_ground_update(&a->g, &a->m, t);
        }
        return;
    }
    if (strcmp(type, "HB") == 0) {
        struct ac *a = ac(f[0]);
        if (a != NULL) a->heard = t;
        return;
    }
    if (strcmp(type, "STATION_CALLSIGN") == 0) return; /* every second */
    if (strcmp(type, "ATC") == 0) {
        static char last[1200] = "?";
        if (strcmp(last, f[0]) != 0) { snprintf(last, sizeof last, "%s", f[0]); say("ATC %s", f[0]); }
        return;
    }
    {
        static char line[8000];
        size_t at = 0;
        for (i = 0; i < k && i < 20 && at < sizeof line - 1300; i++) at += (size_t)snprintf(line + at, sizeof line - at, " <%s>", f[i]);
        line[at] = 0;
        say("%s%s", type, line);
    }
    if (strcmp(type, "VER") == 0) { m.n = 0; mp_arr(&m, 2); mp_str(&m, "VER"); mp_arr(&m, 1); mp_int(&m, 1000000000); pipe_send(&m); }
    else if (strcmp(type, "CSL") == 0) { m.n = 0; mp_arr(&m, 2); mp_str(&m, "CSL"); mp_arr(&m, 1); mp_u8(&m, 0xc3); pipe_send(&m); }
    else if (strcmp(type, "ADD") == 0) {
        struct ac *a = ac(f[0]);
        if (a != NULL) { a->used = 0; reply1("DELETED", f[0]); return; }
        for (i = 0; i < 512 && A[i].used; i++) ;
        if (i == 512) return;
        memset(&A[i], 0, sizeof A[i]);
        A[i].used = 1;
        snprintf(A[i].cs, sizeof A[i].cs, "%.31s", f[0]);
        A[i].heard = t;
        memset(&A[i].g, 0, sizeof A[i].g);
        /* callsign airline type lat lon alt heading bank pitch */
        plug_update(&A[i].m, t, v[3], v[4], v[5], v[8], v[7], v[6], 0, 0, 0, 0, 0, 0);
        reply1("ADDED", f[0]);
    } else if (strcmp(type, "DEL") == 0) {
        struct ac *a = ac(f[0]);
        if (a != NULL) { a->used = 0; reply1("DELETED", f[0]); }
    } else if (strcmp(type, "ACCONF") == 0) {
        struct ac *a = ac(f[0]);
        if (a != NULL && strcmp(f[4], "nil") != 0) a->g.ground = strcmp(f[4], "true") == 0;
    } else if (strcmp(type, "DELALL") == 0)
        for (i = 0; i < 512; i++) A[i].used = 0;
}

/* ---- the test's commands ------------------------------------------------------ */

static int g_quit;
static void command(char *c)
{
    char *a = strchr(c, ' ');
    if (a != NULL) *a++ = 0; else a = c + strlen(c);
    say("test: %s %s", c, a);
    if (strcmp(c, "track") == 0) {
        fly(now());
        own.lat0 = o.lat; own.lon0 = o.lon; own.hdg0 = strcmp(a, "parked") == 0 ? 70 : o.hdg; own.alt0 = strcmp(a, "parked") == 0 ? 74 : o.alt < 1000 ? 2438.4 : o.alt;
        own.t0 = simtime(now());
        snprintf(own.track, sizeof own.track, "%s", a);
    } else if (strcmp(c, "height") == 0) { /* FT: only the height changes, at once */
        own.alt0 = atof(a) / 3.28084;
    } else if (strcmp(c, "refpoint") == 0) {
        (void)sscanf(a, "%lf %lf", &g_ref_lat, &g_ref_lon);
    } else if (strcmp(c, "rate") == 0) { /* 0: paused, 2: twice as fast */
        (void)simtime(now());
        g_rate = atof(a);
        set_ref("sim/time/paused", g_rate == 0);
    } else if (strcmp(c, "earth") == 0) { /* its radius in km */
        if (atof(a) > 6000) g_earth = atof(a) * 1000;
    } else if (strcmp(c, "field") == 0) {
        g_field = atof(a);
    } else if (strcmp(c, "place") == 0) { /* 0 0: no flight is loaded */
        if (sscanf(a, "%lf %lf", &own.lat0, &own.lon0) != 2) say("place LAT LON");
        own.t0 = simtime(now());
    } else if (strcmp(c, "set") == 0) {
        char *v = strrchr(a, ' ');
        if (v != NULL) { *v++ = 0; if (find_ref(a) == NULL) say("no such value: %s", a); set_ref(a, atof(v)); }
    } else if (strcmp(c, "ptt") == 0) {
        g_key_until = now() + atof(a);
        set_ref("xpilot/ptt", 1);
    } else if (strcmp(c, "hang") == 0) {
        g_hang_until = now() + atof(a);
    } else if (strcmp(c, "tune") == 0) {
        set_ref(atoi(a) == 2 ? "sim/cockpit2/radios/actuators/com2_frequency_hz_833" : "sim/cockpit2/radios/actuators/com1_frequency_hz_833",
                strchr(a, ' ') != NULL ? atof(strchr(a, ' ')) : 118605);
    } else if (strcmp(c, "com") == 0) {
        set_ref("sim/cockpit2/radios/actuators/audio_com_selection", atoi(a) == 2 ? 7 : 6);
    } else if (strcmp(c, "listen") == 0) {
        set_ref(atoi(a) == 2 ? "sim/cockpit2/radios/actuators/audio_selection_com2" : "sim/cockpit2/radios/actuators/audio_selection_com1",
                strchr(a, ' ') != NULL && atof(strchr(a, ' ')) > 0);
    } else if (strcmp(c, "volume") == 0) {
        set_ref(atoi(a) == 2 ? "sim/cockpit2/radios/actuators/audio_volume_com2" : "sim/cockpit2/radios/actuators/audio_volume_com1",
                strchr(a, ' ') != NULL ? atof(strchr(a, ' ')) : 1);
    } else if (strcmp(c, "power") == 0) {
        set_ref("sim/cockpit2/switches/avionics_power_on", atof(a) > 0);
    } else if (strcmp(c, "say") == 0) reply1("RDIOSENT", a);
    else if (strcmp(c, "wallop") == 0) reply1("WALLOP", a);
    else if (strcmp(c, "metar") == 0) reply1("REQMETAR", a);
    else if (strcmp(c, "atis") == 0) reply1("REQSTATION", a);
    else if (strcmp(c, "msg") == 0) {
        static mp m;
        char *t = strchr(a, ' ');
        if (t == NULL) return;
        *t++ = 0;
        m.n = 0; mp_arr(&m, 2); mp_str(&m, "PRIVSENT"); mp_arr(&m, 2); mp_str(&m, a); mp_str(&m, t);
        pipe_send(&m);
    } else if (strcmp(c, "shutdown") == 0) { static mp m; m.n = 0; mp_arr(&m, 2); mp_str(&m, "SHUTDOWN"); mp_arr(&m, 0); pipe_send(&m); memset(subs, 0, sizeof subs); rpos.hz = 0; }
    else if (strcmp(c, "quit") == 0) g_quit = 1;
    else say("unknown command");
}

static SOCKET udp(int port)
{
    struct sockaddr_in a;
    u_long nb = 1;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { fprintf(stderr, "port %d is taken\n", port); exit(1); }
    ioctlsocket(s, FIONBIO, &nb);
    return s;
}
static FILE *file(const char *dir, const char *name)
{
    char p[600];
    FILE *f;
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { /* a recording is never overwritten: it moves to DIR\kept */
        char k[640];
        snprintf(k, sizeof k, "%s\\kept", dir);
        CreateDirectoryA(k, NULL);
        snprintf(k, sizeof k, "%s\\kept\\%.0f-%s", dir, now(), name);
        if (!MoveFileA(p, k)) { fprintf(stderr, "%s is there and cannot be moved: not overwritten\n", p); exit(1); }
    }
    f = fopen(p, "w");
    if (f == NULL) { fprintf(stderr, "cannot write %s\n", p); exit(1); }
    return f;
}
int main(int argc, char **argv)
{
    WSADATA w;
    double fps = 40, t, last, next, end = 1e18, stat = 0;
    unsigned rs = 1, frame = 0;
    int i;
    if (argc < 2) { fprintf(stderr, "usage: xpsim OUTDIR [--fps N] [--no-rpos] [--xp11] [--seconds N]\n"); return 2; }
    CreateDirectoryA(argv[1], NULL);
    g_log = file(argv[1], "sim.log");
    g_moves = file(argv[1], "moves.csv");
    g_frames = file(argv[1], "frames.csv");
    g_ownf = file(argv[1], "own.csv");
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) fps = atof(argv[++i]);
        else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) end = now() + atof(argv[++i]);
        else if (strcmp(argv[i], "--place") == 0 && i + 2 < argc) { own.lat0 = atof(argv[++i]); own.lon0 = atof(argv[++i]); }
        else if (strcmp(argv[i], "--no-rpos") == 0) g_no_rpos = 1;
        else if (strcmp(argv[i], "--xp11") == 0) set_ref("sim/version/xplane_internal_version", 115500);
    }
    set_ref("sim/operation/misc/frame_rate_period", 1 / fps);
    WSAStartup(0x202, &w);
    InitializeCriticalSection(&g_q);
    timeBeginPeriod(1);
    g_udp = udp(49000);
    g_ctl = udp(49160);
    CloseHandle(CreateThread(NULL, 0, pipe_thread, NULL, 0, NULL));
    say("running at %.0f frames a second%s", fps, g_no_rpos ? ", without the position message" : "");
    last = next = now();
    while (!g_quit && (t = now()) < end) {
        char b[2048];
        struct sockaddr_in from;
        int fl = sizeof from, n;
        fly(t);
        if (g_ident_until > 0 && t > g_ident_until) { g_ident_until = 0; set_ref("sim/cockpit/radios/transponder_id", 0); }
        if (g_key_until > 0 && t > g_key_until) { g_key_until = 0; set_ref("xpilot/ptt", 0); say("key up"); }
        while ((n = recvfrom(g_udp, b, sizeof b, 0, (struct sockaddr *)&from, &fl)) != 0) {
            if (n < 0) { if (WSAGetLastError() == WSAECONNRESET) continue; break; }
            on_udp(b, n, &from);
            fl = sizeof from;
        }
        while ((n = recvfrom(g_ctl, b, sizeof b - 1, 0, (struct sockaddr *)&from, &fl)) > 0) { b[n] = 0; b[strcspn(b, "\r\n")] = 0; command(b); }
        udp_out(t);
        for (;;) {
            unsigned char *m;
            size_t len;
            double got;
            EnterCriticalSection(&g_q);
            if (q_n == 0) { LeaveCriticalSection(&g_q); break; }
            m = q[q_head].b; len = q[q_head].n; got = q[q_head].t;
            q_head = (q_head + 1) % 4096;
            q_n--;
            LeaveCriticalSection(&g_q);
            message(m, len, got, t);
            free(m);
        }
        for (i = 0; i < 512; i++) if (A[i].used) {
            if (!A[i].m.drawn) say("first frame: %s, %s", A[i].cs, A[i].moves > 0 ? "its motion is there" : "WITHOUT ITS MOTION");
            plug_frame(&A[i].m, t, t - last);
            fprintf(g_frames, "%.4f,%s,%.8f,%.8f,%.2f,%.3f,%.3f,%.3f\n", t, A[i].cs, A[i].m.lat, A[i].m.lon, plug_ground(&A[i].g, &A[i].m, g_field, t - last), A[i].m.pitch, A[i].m.bank, A[i].m.hdg);
            if (t - A[i].heard > 30) { say("stale: %s", A[i].cs); A[i].used = 0; }
        }
        fprintf(g_ownf, "%.4f,%.8f,%.8f,%.2f,%.3f,%.3f,%.3f\n", t, o.lat, o.lon, o.alt * 3.28084 + (find_ref("sim/version/xplane_internal_version")->v >= 120000 ? find_ref("sim/weather/aircraft/altimeter_temperature_error")->v : 0), o.pitch, o.bank, o.hdg);
        last = t;
        if (t > stat) {
            stat = t + 10;
            say("frames %u, value packets %lu, position messages %lu, messages lost %lu, microphone level up to %.2f", frame, n_rref, n_rpos, q_lost, g_vu);
            g_vu = 0;
            fflush(g_moves); fflush(g_frames); fflush(g_ownf);
        }
        frame++;
        rs = rs * 1103515245u + 12345u;
        next = t + (1 / fps) * (0.85 + 0.3 * ((rs >> 8) & 0xffff) / 65536.0); /* frames do not come evenly */
        while ((t = now()) < next) Sleep(next - t > 0.003 ? 1 : 0);
    }
    say("end: frames %u, value packets %lu, position messages %lu", frame, n_rref, n_rpos);
    fclose(g_log); fclose(g_moves); fclose(g_frames); fclose(g_ownf);
    return 0;
}
