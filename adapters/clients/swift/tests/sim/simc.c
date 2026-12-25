/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* SimConnect.MSFS.dll for tests: a synthetic MSFS behind the public SimConnect functions, inside swift's process. The test build
 * loads it first (state directory: file "simc"), so swift's own by the same name is never loaded and nothing is copied into its
 * directory. The own aircraft and the other pilot fly the tracks of a running simtest --port 0, on the same clock. Written from
 * the public SDK documentation; nothing of swift is in it. Results in the state directory: simc-events.txt, simc-report.txt,
 * simc-written.csv, simc-shown.csv. */
#define WIN32_LEAN_AND_MEAN
#define _USE_MATH_DEFINES
#include <windows.h>
#include <mmsystem.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "simtrack.h"

#define API __declspec(dllexport) HRESULT WINAPI
#define USER 0u

#pragma pack(push, 1)
typedef struct { DWORD size, version, id; } recv_;
typedef struct { recv_ r; char name[256]; DWORD app[4], sc[4], more[2]; } recv_open;
typedef struct { recv_ r; DWORD group, event, data; } recv_event;
typedef struct { recv_event e; DWORD type; } recv_object;
typedef struct { recv_event e; float rate, speed; } recv_frame;
typedef struct { recv_ r; DWORD request, object; } recv_assigned;
typedef struct { recv_ r; DWORD request, object, define, flags, entry, of, count; unsigned char data[1400]; } recv_data;
typedef struct { double lat, lon, alt_ft, pitch, bank, hdg; DWORD ground, airspeed; } initpos;
#pragma pack(pop)
enum { ID_OPEN = 2, ID_EVENT = 4, ID_OBJECT = 5, ID_FRAME = 7, ID_DATA = 8, ID_ASSIGNED = 12 };

typedef struct { char what[64], units[32]; DWORD type; } datum;
typedef struct { DWORD id; int n; datum d[64]; } define;
typedef struct { DWORD request, define, object, period, flags; double next; int sent, size; unsigned char last[1400]; } request;
typedef struct { DWORD id; char name[32]; } event_;
typedef struct { DWORD id; char tail[16], title[128]; initpos p; int set, moved; DWORD put_ground; } object;

typedef struct {
    int open, no;
    define def[64]; int ndef;
    request req[256]; int nreq;
    event_ ev[32]; int nev;
    unsigned char q[1 << 18]; size_t qn;  /* messages, each with its size first */
} client;

typedef void(CALLBACK *dispatch_)(void *data, DWORD size, void *context);

static CRITICAL_SECTION cs;
static client C[4];
static object O[128];
static int no;
static DWORD next_object = 1000;
static track own_track, fly_track;
static state own;
static char fly_cs[32], profile[32], dir[200];
static double alt_offset_m, qnh_hpa = 1013.25, fps = 50, seconds, ident_at = -1, t0;
static int have_track, frames, deaf;
static FILE *events;
static stats written = {.what = "swift writes the pilot into the simulator"}, shown = {.what = "in swift's simulator, every frame"};
static int set_other, own_sent; static double own_first, own_last;
#define PALT_FT(alt_m) (((alt_m) + alt_offset_m) / 0.3048 + (1013.25 - qnh_hpa) * 30.0)

static void note(const char *f, const char *a, const char *b)
{
    if (!events) return;
    fprintf(events, "%.3f ", unix_s() - t0); fprintf(events, f, a, b); fputc('\n', events); fflush(events);
}

static void send(client *c, void *m, size_t n, DWORD id)
{
    recv_ *r = m;
    r->size = (DWORD)n; r->version = 5; r->id = id;
    if (c->qn + n <= sizeof c->q) { memcpy(c->q + c->qn, m, n); c->qn += n; }
}

static event_ *event_named(client *c, const char *name)
{
    int i;
    for (i = 0; i < c->nev; i++) if (_stricmp(c->ev[i].name, name) == 0) return &c->ev[i];
    return NULL;
}

static define *define_of(client *c, DWORD id)
{
    int i;
    for (i = 0; i < c->ndef; i++) if (c->def[i].id == id) return &c->def[i];
    if (c->ndef == 64) return NULL;
    memset(&c->def[c->ndef], 0, sizeof c->def[0]);
    c->def[c->ndef].id = id;
    return &c->def[c->ndef++];
}

static object *object_of(DWORD id)
{
    int i;
    for (i = 0; i < no; i++) if (O[i].id == id) return &O[i];
    return NULL;
}

/* MSFS counts nose down and left wing down as positive, also in the turning rates about its right and forward axes */
static double value(const char *w, const state *s, int *known)
{
    int other = s != &own;
    *known = 1;
#define IS(x) (_stricmp(w, x) == 0)
    if (IS("PLANE LATITUDE")) return s->lat;
    if (IS("PLANE LONGITUDE")) return s->lon;
    if (IS("PLANE ALTITUDE")) return s->alt_m / 0.3048;
    if (IS("PLANE ALT ABOVE GROUND")) return (s->alt_m - OUR_GROUND) / 0.3048;
    if (IS("PRESSURE ALTITUDE")) return PALT_FT(s->alt_m) * 0.3048;
    if (IS("INDICATED ALTITUDE CALIBRATED")) return (s->alt_m + alt_offset_m) / 0.3048;
    if (IS("GROUND ALTITUDE")) return OUR_GROUND / 0.3048;
    if (IS("STATIC CG TO GROUND")) return 8;
    if (IS("PLANE HEADING DEGREES TRUE")) return s->hdg;
    if (IS("PLANE PITCH DEGREES")) return -s->pitch;
    if (IS("PLANE BANK DEGREES")) return -s->bank;
    if (IS("GROUND VELOCITY")) return s->gs / 0.514444;
    if (IS("SIM ON GROUND")) return s->ground;
    if (IS("VELOCITY WORLD X")) return s->ve / 0.3048;
    if (IS("VELOCITY WORLD Y")) return s->vu / 0.3048;
    if (IS("VELOCITY WORLD Z")) return s->vn / 0.3048;
    if (IS("ROTATION VELOCITY BODY X")) return -s->q * RAD;
    if (IS("ROTATION VELOCITY BODY Y")) return s->r * RAD;
    if (IS("ROTATION VELOCITY BODY Z")) return -s->p * RAD;
    if (IS("TRANSPONDER CODE:1")) return 0x2000; /* BCD */
    if (IS("TRANSPONDER STATE:1")) return 4;
    if (IS("TRANSPONDER IDENT:1")) return ident_at >= 0 && unix_s() - t0 >= ident_at && unix_s() - t0 < ident_at + 18;
    if (IS("COM ACTIVE FREQUENCY:1")) return 118.5;
    if (IS("COM ACTIVE FREQUENCY:2") || IS("COM STANDBY FREQUENCY:2")) return 121.5;
    if (IS("COM STANDBY FREQUENCY:1")) return 122.8;
    if (IS("COM TRANSMIT:1") || IS("COM RECEIVE ALL")) return 1;
    if (IS("NUMBER OF ENGINES")) return 2;
    if (IS("GENERAL ENG COMBUSTION:1") || IS("GENERAL ENG COMBUSTION:2")) return 1;
    if (IS("LIGHT STROBE") || IS("LIGHT BEACON") || IS("LIGHT NAV")) return !other;
    *known = 0;
    return 0;
#undef IS
}

static size_t text_size(DWORD type)
{
    static const size_t n[] = {8, 32, 64, 128, 256, 260};
    return type >= 5 && type <= 10 ? n[type - 5] : 0;
}

static int fill(client *c, const request *r, unsigned char *out, size_t cap)
{
    define *d = define_of(c, r->define);
    size_t n = 0;
    int i, known;
    state s = own;
    if (r->object != USER) {
        object *o = object_of(r->object);
        if (o == NULL) return -1;
        memset(&s, 0, sizeof s);
        s.lat = o->p.lat; s.lon = o->p.lon; s.alt_m = o->p.alt_ft * 0.3048; s.hdg = o->p.hdg; s.pitch = -o->p.pitch; s.bank = -o->p.bank;
    }
    for (i = 0; d != NULL && i < d->n; i++) {
        size_t t = text_size(d->d[i].type);
        if (n + (t ? t : 8) > cap) return -1;
        if (t) {
            memset(out + n, 0, t);
            snprintf((char *)out + n, t, "%s", strcmp(d->d[i].what, "TITLE") == 0 ? "Airbus A320 Neo Asobo" : "");
            n += t;
        } else {
            double v = value(d->d[i].what, r->object == USER ? &own : &s, &known);
            memcpy(out + n, &v, 8);
            n += 8;
        }
    }
    return (int)n;
}

static void answer(client *c, request *r, int only_changed)
{
    static recv_data m;
    int n = fill(c, r, m.data, sizeof m.data);
    if (n < 0) return;
    if (only_changed && r->sent && n == r->size && memcmp(r->last, m.data, (size_t)n) == 0) return;
    memcpy(r->last, m.data, (size_t)n);
    r->size = n; r->sent = 1;
    m.request = r->request; m.object = r->object; m.define = r->define; m.flags = 0; m.entry = m.of = 1;
    m.count = (DWORD)define_of(c, r->define)->n;
    if (r->object == USER && n > 300) { double t = unix_s(); if (own_sent++ == 0) own_first = t; own_last = t; }
    send(c, &m, offsetof(recv_data, data) + (size_t)n, ID_DATA);
}

static void report_now(void)
{
    char p[MAX_PATH];
    FILE *f;
    snprintf(p, sizeof p, "%s\\simc-report.txt", dir);
    if ((f = freopen(p, "w", stdout)) == NULL) return;
    printf("%d frames, profile %s, QNH %.1f, the air makes %.0f ft\n", frames, profile, qnh_hpa, alt_offset_m / 0.3048);
    printf("own aircraft given %d times (%.1f a second), writes for others %d\n", own_sent, own_sent > 1 ? (own_sent - 1) / (own_last - own_first) : 0, set_other);
    report(&written);
    report(&shown);
    fflush(stdout);
}

static int asks_ground(const client *c, DWORD id)
{
    int i, k;
    for (i = 0; i < c->ndef; i++)
        for (k = 0; c->def[i].id == id && k < c->def[i].n; k++)
            if (strcmp(c->def[i].d[k].what, "GROUND ALTITUDE") == 0) return 1;
    return 0;
}

static DWORD WINAPI world(void *arg)
{
    double next;
    (void)arg;
    timeBeginPeriod(1);
    next = unix_s();
    for (;;) {
        double now = unix_s();
        int i, k;
        if (now < next) { if (next - now > 0.002) Sleep(1); else SwitchToThread(); continue; }
        next += 1 / fps;
        if (next < now) next = now + 1 / fps;
        EnterCriticalSection(&cs);
        own = at(&own_track, now);
        frames++;
        for (i = 0; i < no; i++)
            if (O[i].set && strcmp(O[i].tail, fly_cs) == 0) {
                state t = at(&fly_track, now);
                compare(&shown, &t, now, O[i].p.lat, O[i].p.lon, O[i].p.alt_ft * 0.3048, O[i].p.hdg, -O[i].p.pitch, -O[i].p.bank);
            }
        for (i = 0; i < 4; i++) {
            client *c = &C[i];
            event_ *e;
            if (!c->open) continue;
            for (k = 0; k < c->nreq; k++) {
                request *r = &c->req[k];
                if (r->period == 0 || (deaf && r->object != USER && asks_ground(c, r->define))) continue;
                if (r->period == 4 && now < r->next) continue;
                r->next = now + 1;
                answer(c, r, (r->flags & 1) != 0);
                if (r->period == 1) r->period = 0;
            }
            if ((e = event_named(c, "Frame")) != NULL) {
                recv_frame m;
                memset(&m, 0, sizeof m);
                m.e.event = e->id; m.rate = (float)fps; m.speed = 1;
                send(c, &m, sizeof m, ID_FRAME);
            }
        }
        if (frames % 100 == 0) report_now();
        LeaveCriticalSection(&cs);
    }
    return 0;
}

static int start(void)
{
    char user[64] = "pilot", p[MAX_PATH];
    FILE *f;
    if (have_track) return 0;
    f = fopen(TRACK_FILE, "r");
    if (f == NULL) return -1;
    if (fscanf(f, "%lf %lf %31s %31s %lf %lf %lf %lf %lf", &t0, &seconds, profile, fly_cs, &alt_offset_m, &qnh_hpa, &fps, &ident_at, &lower) != 9 ||
        unix_s() > t0 + seconds) { fclose(f); return -1; } /* the run is over: no simulator */
    fclose(f);
    earth = ON_WGS84;
    GetEnvironmentVariableA("USERNAME", user, sizeof user);
    snprintf(dir, sizeof dir, "C:\\openfsd-test\\swift\\state-%s", user);
    snprintf(p, sizeof p, "%s\\simc-events.txt", dir); events = fopen(p, "w");
    snprintf(p, sizeof p, "%s\\simc-written.csv", dir); written.csv = fopen(p, "w");
    snprintf(p, sizeof p, "%s\\simc-shown.csv", dir); shown.csv = fopen(p, "w");
    two_tracks(profile, seconds, t0, &own_track, &fly_track);
    deaf = strcmp(profile, "landingdeaf") == 0;
    own = at(&own_track, unix_s());
    have_track = 1;
    CloseHandle(CreateThread(NULL, 0, world, NULL, 0, NULL));
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void *r)
{
    (void)h; (void)r;
    if (why == DLL_PROCESS_ATTACH) InitializeCriticalSection(&cs);
    return TRUE;
}

#undef IN
#undef OUT
#define ME client *c = h; if (c < C || c >= C + 4 || !c->open) return E_FAIL
#define IN EnterCriticalSection(&cs)
#define OUT LeaveCriticalSection(&cs)

API SimConnect_Open(HANDLE *h, const char *name, HWND w, DWORD m, HANDLE e, DWORD i_)
{
    int i;
    (void)w; (void)m; (void)e; (void)i_;
    IN;
    if (start() != 0) { OUT; return E_FAIL; }
    for (i = 0; i < 4 && C[i].open; i++) {}
    if (i == 4) { OUT; return E_FAIL; }
    memset(&C[i], 0, sizeof C[i]);
    C[i].open = 1;
    {
        recv_open o;
        memset(&o, 0, sizeof o);
        snprintf(o.name, sizeof o.name, "KittyHawk"); /* how MSFS calls itself */
        o.app[0] = 11; o.app[2] = 282174; o.app[3] = 999; o.sc[0] = 11; o.sc[2] = 62651; o.sc[3] = 3;
        send(&C[i], &o, sizeof o, ID_OPEN);
    }
    *h = &C[i];
    OUT;
    note("opened by %s%s", name, "");
    return S_OK;
}
API SimConnect_Close(HANDLE h) { ME; IN; c->open = 0; OUT; note("closed%s%s", "", ""); return S_OK; }

API SimConnect_AddToDataDefinition(HANDLE h, DWORD def, const char *what, const char *units, DWORD type, float eps, DWORD id)
{
    define *d;
    ME;
    (void)eps; (void)id;
    IN;
    d = define_of(c, def);
    if (d != NULL && d->n < 64) {
        int known;
        snprintf(d->d[d->n].what, sizeof d->d[0].what, "%s", what);
        snprintf(d->d[d->n].units, sizeof d->d[0].units, "%s", units ? units : "");
        d->d[d->n++].type = type;
        (void)value(what, &own, &known);
        if (!known && text_size(type) == 0 && type != 12) note("a value that is always 0 here: %s (%s)", what, units ? units : "");
    }
    OUT;
    return S_OK;
}

API SimConnect_RequestDataOnSimObject(HANDLE h, DWORD req, DWORD def, DWORD obj, DWORD period, DWORD flags, DWORD o, DWORD iv, DWORD lim)
{
    int i;
    ME;
    (void)o; (void)iv; (void)lim;
    IN;
    for (i = 0; i < c->nreq && c->req[i].request != req; i++) {}
    if (i < 256) {
        if (i == c->nreq) c->nreq++;
        memset(&c->req[i], 0, sizeof c->req[i]);
        c->req[i].request = req; c->req[i].define = def; c->req[i].object = obj; c->req[i].period = period; c->req[i].flags = flags;
    }
    OUT;
    return S_OK;
}

API SimConnect_SubscribeToSystemEvent(HANDLE h, DWORD id, const char *name)
{
    ME;
    IN;
    if (c->nev < 32) { c->ev[c->nev].id = id; snprintf(c->ev[c->nev++].name, 32, "%s", name); }
    if (_stricmp(name, "Sim") == 0) {
        recv_event m;
        memset(&m, 0, sizeof m);
        m.event = id; m.data = 1;
        send(c, &m, sizeof m, ID_EVENT);
    }
    OUT;
    return S_OK;
}

static HRESULT create(client *c, const char *title, const char *tail, const initpos *p, DWORD req)
{
    recv_assigned m;
    IN;
    if (no < 128) {
        object *o = &O[no++];
        memset(o, 0, sizeof *o);
        o->id = next_object++; o->p = *p; o->put_ground = p->ground; o->set = 1;
        snprintf(o->tail, sizeof o->tail, "%s", tail); snprintf(o->title, sizeof o->title, "%s", title);
        if (strcmp(tail, fly_cs) == 0) { /* the first place counts like any other */
            state t = at(&fly_track, unix_s());
            compare(&written, &t, unix_s(), p->lat, p->lon, p->alt_ft * 0.3048, p->hdg, -p->pitch, -p->bank);
        }
        memset(&m, 0, sizeof m);
        m.request = req; m.object = o->id;
        send(c, &m, sizeof m, ID_ASSIGNED);
    }
    OUT;
    note("add %s as %s", tail, title);
    return S_OK;
}
API SimConnect_AICreateNonATCAircraft(HANDLE h, const char *title, const char *tail, initpos p, DWORD req) { ME; return create(c, title, tail, &p, req); }
API SimConnect_AICreateSimulatedObject(HANDLE h, const char *title, initpos p, DWORD req) { ME; return create(c, title, "(object)", &p, req); }

API SimConnect_AIRemoveObject(HANDLE h, DWORD id, DWORD req)
{
    int i, k;
    ME;
    (void)req;
    IN;
    for (i = 0; i < no && O[i].id != id; i++) {}
    if (i < no) {
        note("remove %s%s", O[i].tail, "");
        O[i] = O[--no];
        for (k = 0; k < 4; k++) {
            event_ *e = C[k].open ? event_named(&C[k], "ObjectRemoved") : NULL;
            recv_object m;
            if (e == NULL) continue;
            memset(&m, 0, sizeof m);
            m.e.event = e->id; m.e.data = id; m.type = 2; /* aircraft */
            send(&C[k], &m, sizeof m, ID_OBJECT);
        }
    }
    OUT;
    return S_OK;
}

API SimConnect_SetDataOnSimObject(HANDLE h, DWORD def, DWORD obj, DWORD flags, DWORD count, DWORD size, void *data)
{
    define *d;
    object *o;
    ME;
    (void)flags; (void)count;
    IN;
    d = define_of(c, def);
    o = object_of(obj);
    if (o != NULL && d != NULL && d->n == 1 && d->d[0].type == 12 && size == sizeof(initpos)) {
        double now = unix_s(), was = o->p.alt_ft;
        memcpy(&o->p, data, sizeof o->p);
        if (!o->moved) {
            char a[120];
            o->moved = 1;
            snprintf(a, sizeof a, "%.1f ft%s, and first moved to %.1f ft%s", was, o->put_ground ? " (on the ground)" : "", o->p.alt_ft, o->p.ground ? " (on the ground)" : "");
            note("%s was put at %s", o->tail, a);
        }
        o->set = 1;
        if (strcmp(o->tail, fly_cs) == 0) {
            state t = at(&fly_track, now);
            static int marked = -1;
            if (marked != (int)o->p.ground)
                note("written with the on-ground mark %s, on the ground at home: %s", (marked = (int)o->p.ground) ? "1" : "0", t.ground ? "yes" : "no");
            compare(&written, &t, now, o->p.lat, o->p.lon, o->p.alt_ft * 0.3048, o->p.hdg, -o->p.pitch, -o->p.bank);
        } else {
            set_other++;
        }
    }
    OUT;
    return S_OK;
}

API SimConnect_CallDispatch(HANDLE h, dispatch_ fn, void *context)
{
    static __thread unsigned char now[1 << 18];
    size_t n, i;
    ME;
    IN;
    n = c->qn;
    memcpy(now, c->q, n);
    c->qn = 0;
    OUT;
    for (i = 0; i < n;) {
        DWORD size;
        memcpy(&size, now + i, 4);
        fn(now + i, size, context);
        i += size;
    }
    return S_OK;
}

API SimConnect_GetLastSentPacketID(HANDLE h, DWORD *id) { static DWORD n; ME; (void)c; *id = ++n; return S_OK; }
API SimConnect_TransmitClientEvent(HANDLE h, DWORD o, DWORD e, DWORD d, DWORD g, DWORD f) { ME; (void)c; (void)o; (void)e; (void)d; (void)g; (void)f; return S_OK; }
API SimConnect_MapClientEventToSimEvent(HANDLE h, DWORD e, const char *n) { ME; (void)c; (void)e; (void)n; return S_OK; }
API SimConnect_Text(HANDLE h, DWORD t, float s, DWORD e, DWORD n, void *d) { ME; (void)c; (void)t; (void)s; (void)e; (void)n; (void)d; return S_OK; }
API SimConnect_WeatherSetModeCustom(HANDLE h) { ME; (void)c; return S_OK; }
API SimConnect_WeatherSetModeGlobal(HANDLE h) { ME; (void)c; return S_OK; }
API SimConnect_WeatherSetObservation(HANDLE h, DWORD s, const char *m) { ME; (void)c; (void)s; (void)m; return S_OK; }
API SimConnect_SetClientData(HANDLE h, DWORD i, DWORD d, DWORD f, DWORD r, DWORD n, void *p) { ME; (void)c; (void)i; (void)d; (void)f; (void)r; (void)n; (void)p; return S_OK; }
API SimConnect_RequestClientData(HANDLE h, DWORD i, DWORD q, DWORD d, DWORD p, DWORD f, DWORD o, DWORD v, DWORD l) { ME; (void)c; (void)i; (void)q; (void)d; (void)p; (void)f; (void)o; (void)v; (void)l; return S_OK; }
API SimConnect_SubscribeToFacilities(HANDLE h, DWORD t, DWORD r) { ME; (void)c; (void)t; (void)r; return S_OK; }
API SimConnect_AIReleaseControl(HANDLE h, DWORD o, DWORD r) { ME; (void)c; (void)o; (void)r; return S_OK; }
API SimConnect_AICreateEnrouteATCAircraft(HANDLE h, const char *t, const char *n, int f, const char *p, double l, BOOL g, DWORD r) { ME; (void)c; (void)t; (void)n; (void)f; (void)p; (void)l; (void)g; (void)r; return E_FAIL; }
API SimConnect_AICreateParkedATCAircraft(HANDLE h, const char *t, const char *n, const char *a, DWORD r) { ME; (void)c; (void)t; (void)n; (void)a; (void)r; return E_FAIL; }
API SimConnect_MapClientDataNameToID(HANDLE h, const char *n, DWORD i) { ME; (void)c; (void)n; (void)i; return S_OK; }
API SimConnect_CreateClientData(HANDLE h, DWORD i, DWORD n, DWORD f) { ME; (void)c; (void)i; (void)n; (void)f; return S_OK; }
API SimConnect_AddToClientDataDefinition(HANDLE h, DWORD d, DWORD o, DWORD n, float e, DWORD i) { ME; (void)c; (void)d; (void)o; (void)n; (void)e; (void)i; return S_OK; }
