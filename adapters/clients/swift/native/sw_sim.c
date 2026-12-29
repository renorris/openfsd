/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The simulator. Every driver of swift asks one function for the place of every other aircraft right before it writes
 * it (per frame for FSX, P3D and MSFS, on the plugin's frame signal for X-Plane and FlightGear) and gives every own
 * sample to one other function. The first answers with oa_pose_now; the second feeds oa_set_own. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sw_glue.h"
#include "text/swift.h"

#define PEERS_MAX 2048
#define SIT_TIME(s) ((char *)(s) + 0x18)
#define GROUND_S 1.0          /* on or off the ground: so long until the wheels are fully there */
#define SAME_AGAIN_MS 500     /* a sample that says the same as the last one: not before */
#define IDENT_MS 5000         /* swift lets go of its button by itself after this */

typedef struct {
    char cs[16];
    uint64_t session;
    int jumped_net, jumped_sim;
    int placed;
    double ground;
    double ground_ms;
    double shift, shift_ms;   /* feet, for the difference between its scenery's ground and ours */
    double sunk, sunk_ms;     /* feet, below its altitude while our ground is not known */
    sw_ground_seen ours;      /* our ground below it */
    double heard;             /* the simulator's last answer about it, feet; 0: used */
    const void *asks;         /* who asked last where it is: swift's copy of it in the simulator */
    int queued;               /* swift puts it into the simulator later */
} target;

static SRWLOCK lock = SRWLOCK_INIT;     /* everything here */
static target *T[PEERS_MAX];
static size_t nt;
static oa_own slow, last;
static int have_slow, have_last;
static uint32_t com[2];
static int paused;
static volatile LONG there; /* swift is connected to a simulator */
int sw_sim_there(void) { return there != 0; }

static sw_gate gate;
static double ident_until;
static struct { unsigned long own, own_all, own_same, frames, writes, missing; double own_first, own_last, frame_last, frame_worst; } stat;

static double ms(void)
{
    static double per;
    LARGE_INTEGER c;
    if (per == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        per = 1000.0 / (double)f.QuadPart;
    }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * per;
}

/* ---- who is there -------------------------------------------------------- */

static target *find(const char *cs)
{
    size_t i;
    for (i = 0; i < nt; i++)
        if (strcmp(T[i]->cs, cs) == 0)
            return T[i];
    return NULL;
}

void sw_sim_peer(const char *cs, uint64_t session)
{
    target *t;
    AcquireSRWLockExclusive(&lock);
    t = find(cs);
    if (session == 0) {
        size_t i;
        for (i = 0; t != NULL && i < nt; i++)
            if (T[i] == t) {
                T[i] = T[--nt];
                free(t);
                break;
            }
    } else {
        if (t == NULL && nt < PEERS_MAX && (t = malloc(sizeof *t)) != NULL)
            T[nt++] = t;
        if (t != NULL) {
            memset(t, 0, sizeof *t);
            strncpy(t->cs, cs, sizeof t->cs - 1);
            t->session = session;
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

void sw_sim_clear(void)
{
    AcquireSRWLockExclusive(&lock);
    while (nt > 0)
        free(T[--nt]);
    ReleaseSRWLockExclusive(&lock);
}

/* The library says once that an aircraft jumped, to whoever asks first: both sides here need to know. */
static int pose(target *t, oa_pose *o, int *mine)
{
    if (oa_pose_now(oan_session(), t->session, o) != 0)
        return -1;
    if (o->teleported)
        t->jumped_net = t->jumped_sim = 1;
    o->teleported = *mine;
    *mine = 0;
    return 0;
}

int sw_sim_pose(uint64_t session, oa_pose *out)
{
    size_t i;
    int r = -1;
    AcquireSRWLockExclusive(&lock);
    for (i = 0; i < nt; i++)
        if (T[i]->session == session) {
            r = pose(T[i], out, &T[i]->jumped_net);
            break;
        }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

/* ---- writing the others -------------------------------------------------- */

/* Where the aircraft is now. ground: 0 in the air to 1 with the wheels fully on it. */
static int look_up(const void *callsign, double now, int frame, oa_pose *o, double *ground)
{
    char cs[24];
    target *t;
    int got = 0;
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if (frame) {
        if (now - stat.frame_last > 1) { /* the aircraft of one frame come right after each other */
            if (stat.frame_last > 0 && now - stat.frame_last > stat.frame_worst)
                stat.frame_worst = now - stat.frame_last;
            stat.frames++;
        }
        stat.frame_last = now;
    }
    t = find(cs);
    if (t != NULL && pose(t, o, &t->jumped_sim) == 0) {
        double want = o->on_ground ? 1 : 0, step = (now - t->ground_ms) / 1000 / GROUND_S;
        if (!t->placed || o->teleported)
            t->ground = want;
        else if (t->ground < want)
            t->ground = t->ground + step < want ? t->ground + step : want;
        else
            t->ground = t->ground - step > want ? t->ground - step : want;
        t->ground_ms = now;
        t->placed = 1;
        *ground = t->ground;
        got = 1;
    }
    if (frame)
        got ? stat.writes++ : stat.missing++;
    ReleaseSRWLockExclusive(&lock);
    return got;
}

/* Two altitudes are in use. The network's is the one a simulator's altimetry gives; the simulator's own, in which its
 * ground lies too, can differ from it by a hundred feet and more in cold weather. These drivers keep the difference, the
 * simulator's less the network's, take it off the own aircraft's altitude and add it to that of others before they write,
 * less so for those far above or below. Their ground elevations are the simulator's. */
/* xplane: adds nothing on the ground, and its plug-in, and no other, lifts what is below the ground */
typedef struct { const char *driver; size_t at; int xplane; } air_kind;
#define UNKNOWN_SAID 100      /* samples */
static const air_kind air_kinds[] = {
    {"swift::simplugin::xplane::CSimulatorXPlane", 0xe90, 1},
    {"swift::simplugin::fsxcommon::CSimulatorFsxCommon", 0xe18, 0},
};
static struct {
    void *driver;
    const air_kind *k;
    int known, unknown;       /* 0: the difference could not be read; so many times */
    double ft, own_ft;        /* the difference; the own aircraft's altitude, the network's */
} air;

/* On the driver's thread, with each position of the own aircraft: it has just worked the difference out. */
static void read_air(void *driver, const sw_sit *sit)
{
    size_t i;
    double d = 0;
    int known = 1;
    sw_unit ft;
    oa_own o;
    if (air.driver != driver) {
        air.k = NULL;
        for (i = 0; i < sizeof air_kinds / sizeof air_kinds[0]; i++)
            if (sw.q_inherits(driver, air_kinds[i].driver))
                air.k = &air_kinds[i];
    }
    if (air.k != NULL) {
        /* a length is told by its unit's type, two words after its value */
        const char *p = (const char *)driver + air.k->at;
        sw_num like;
        sw.length_ctor(&like, 1, sw.u_ft(&ft));
        known = memcmp(p + 16, (const char *)&like + 16, sizeof(void *)) == 0;
        if (known)
            d = sw.length_value(p, sw.u_ft(&ft));
        if (!isfinite(d) || fabs(d) > 10000)
            known = 0;
    }
    /* the first samples come before the simulator's first answers */
    if (air.driver != driver)
        air.unknown = 0;
    if (known ? air.unknown >= UNKNOWN_SAID : ++air.unknown == UNKNOWN_SAID) {
        oan_log(known ? TE(swift_log_altitude_found) : TE(swift_log_altitude_not_found));
        air.unknown = known ? 0 : UNKNOWN_SAID;
    }
    memset(&o, 0, sizeof o);
    sw_read_situation(sit, &o);
    AcquireSRWLockExclusive(&lock);
    air.driver = driver;
    air.known = known;
    air.ft = known ? d : 0;
    air.own_ft = o.alt_ft;
    ReleaseSRWLockExclusive(&lock);
}

/* What the driver adds to an aircraft at that altitude (the network's). */
static double air_at(double alt_ft)
{
    double apart = fabs(alt_ft - air.own_ft);
    return air.ft * (apart <= 3000 ? 1 : apart >= 6000 ? 0 : 2 - apart / 3000);
}

/* Our ground below it, NAN when not known. The situation gets it too: without the last answer an aircraft would go up and
 * down with every new one. Exactly 0 is what X-Plane's plug-in says when it does not know. */
static double hold_ground(void *in, const void *callsign, const oa_pose *o)
{
    char cs[24];
    sw_unit ft;
    double v = sw.sit_has_elev(in) ? sw.length_value(sw.sit_ground_elev(in), sw.u_ft(&ft)) : NAN;
    int given = isfinite(v) && fabs(v) > 0.01;
    target *t;
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if ((t = find(cs)) != NULL) {
        if (t->heard != 0) { /* newer than what is in the situation */
            v = t->heard;
            given = 0;
            t->heard = 0;
        } else if (!given) {
            v = NAN;
        }
        v = sw_ground_below(&t->ours, v, o->lat, o->lon, ms());
    }
    ReleaseSRWLockExclusive(&lock);
    if (isfinite(v) && !given) {
        sw_alt alt;
        sw.alt_ctor(&alt, v, SW_MSL, SW_TRUE_ALT, sw.u_ft(&ft));
        (void)sw.sit_set_elev(in, &alt, SW_ELEV_CACHE, 0);
    }
    return v;
}

/* Low aircraft are as high above our ground as above their own. Both grounds come in steps (theirs up to 3 s old), so the
 * difference comes in over a second or so. alt_ft: where it would be without this, in the simulator's altitude. */
static double lift(const void *callsign, const oa_pose *o, double alt_ft, double our_ground_ft, int placing)
{
    char cs[24];
    double want = 0, now = ms(), r = 0;
    target *t;
    if (o->have_ground && isfinite(our_ground_ft))
        want = sw_ground_shift(alt_ft, alt_ft - (o->alt_ft - o->ground_alt_ft), our_ground_ft);
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if ((t = find(cs)) != NULL) {
        t->shift = t->shift_ms == 0 || o->teleported || placing ? want : sw_ground_ease(t->shift, want, now - t->shift_ms);
        t->shift_ms = now;
        r = t->shift;
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

/* The same for one on the ground where ours is not known (sw_ground_sink). */
static double sink(const void *callsign, const oa_pose *o, double ground, int placing)
{
    char cs[24];
    double now = ms(), r = SW_SINK_FT * ground;
    target *t;
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if ((t = find(cs)) != NULL) {
        if (t->sunk_ms != 0 && !o->teleported && !placing)
            r = sw_ground_sink(t->sunk, ground, now - t->sunk_ms);
        t->sunk = r;
        t->sunk_ms = now;
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

/* What swift found out about the ground below and the height of the wheels stays. */
static void put(void *in, const void *callsign, const oa_pose *o, double ground, int64_t now_utc, int placing)
{
    sw_unit deg, kts, ft;
    sw_coord pos;
    sw_heading hdg;
    sw_num a;
    sw_ground gnd;
    sw_alt alt, low;
    /* in the simulator's altitude, as its ground is, until the driver's own part comes off again at the end */
    double alt_ft = o->alt_ft + air_at(o->alt_ft), off_ft, our_ground;
    int i;
    sw.u_deg(&deg);
    sw.u_ft(&ft);
    if (sw.sit_is_null(in))
        sw.sit_set_callsign(in, callsign);
    sw.coord_ctor(&pos, o->lat, o->lon, alt_ft);
    sw.sit_set_pos(in, &pos);
    sw.coord_dtor(&pos);
    sw.alt_ctor(&alt, alt_ft, SW_MSL, SW_TRUE_ALT, &ft);
    sw.sit_set_alt(in, &alt);
    our_ground = hold_ground(in, callsign, o);
    alt_ft += lift(callsign, o, alt_ft, our_ground, placing);
    sw.alt_ctor(&alt, alt_ft, SW_MSL, SW_TRUE_ALT, &ft);
    sw.sit_set_alt(in, &alt);
    sw.heading_ctor(&hdg, o->heading, SW_TRUE, &deg);
    sw.sit_set_heading(in, &hdg);
    sw.angle_ctor(&a, o->pitch, &deg);
    sw.sit_set_pitch(in, &a);
    sw.angle_ctor(&a, o->bank, &deg);
    sw.sit_set_bank(in, &a);
    sw.speed_ctor(&a, o->gs_kt, sw.u_kts(&kts));
    sw.sit_set_gs(in, &a);
    /* Never below the ground, and on the ground exactly on it: swift's own rule and its knowledge of the scenery,
     * which differs from the other user's by some feet. In between the difference comes in over a second. */
    sw.gnd_ctor(&gnd, SW_GND_YES, SW_GND_NETWORK);
    sw.sit_set_gnd(in, &gnd);
    if (isfinite(our_ground)) {
        double free_ft = sw.length_value(sw.sit_corrected(in, &alt, 0, NULL), &ft);
        if (ground > 0)
            free_ft += ground * (sw.length_value(sw.sit_corrected(in, &low, 1, NULL), &ft) - free_ft);
        alt_ft = free_ft;
    } else if (air.k != NULL && air.k->xplane) {
        /* On the ground, and swift got no answer about ours: X-Plane's plug-in lifts what is below the ground onto it, but
         * leaves in the air what is above. So below it. MSFS and P3D go by the "on ground" they are given. */
        alt_ft -= sink(callsign, o, ground, placing);
    }
    off_ft = alt_ft - o->alt_ft;
    if (placing) /* the driver adds nothing when it puts a new aircraft into the simulator */
        off_ft = 0;
    for (i = 0; i < 4 && !placing; i++) /* what the driver adds depends on what it is given */
        off_ft = air_at(alt_ft - off_ft) * (air.k != NULL && air.k->xplane ? 1 - ground : 1);
    sw.alt_ctor(&alt, alt_ft - off_ft, SW_MSL, SW_TRUE_ALT, &ft);
    sw.sit_set_alt(in, &alt);
    sw.gnd_factor_ctor(&gnd, ground);
    sw.sit_set_gnd(in, &gnd);
    sw.ts_set(SIT_TIME(in), now_utc);
    sw.ts_set_off(SIT_TIME(in), 0);
}

/* The driver takes the situation and its status out of ret, right away: put ours there. Gear, flaps and lights are
 * swift's business. */
/* Does swift ask for the place where a new aircraft is put into the simulator? The SimConnect part asks once from inside
 * h_add, or later when it has queued the aircraft: then somebody asks who is not the aircraft's copy in the simulator. */
static int adding; /* in h_add: 1, and 2 once it has asked. Only the simulator driver's thread */

static int first_place(const void *callsign, const void *who)
{
    char cs[24];
    int first = adding != 0;
    target *t;
    if (adding)
        adding = 2;
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if ((t = find(cs)) != NULL) {
        if (!first)
            first = t->queued && t->asks != who;
        t->queued = 0;
        t->asks = who;
    }
    ReleaseSRWLockExclusive(&lock);
    return first;
}

static void queued(const void *callsign)
{
    char cs[24];
    target *t;
    (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
    AcquireSRWLockExclusive(&lock);
    if ((t = find(cs)) != NULL)
        t->queued = 1;
    ReleaseSRWLockExclusive(&lock);
}

void *hk_h_interpolate(void *self, sw_result *ret, int64_t now, const void *setup, uint32_t number)
{
    void *r = sw.h_interpolate(self, ret, now, setup, number);
    if (sw_net_up()) {
        OAN_TRY {
            const void *callsign = sw.setup_callsign(setup);
            oa_pose o;
            double ground;
            if (look_up(callsign, ms(), 1, &o, &ground)) {
                void *in = (void *)(uintptr_t)sw.res_situation(ret);
                put(in, callsign, &o, ground, now, first_place(callsign, self));
                sw.ist_check((void *)(uintptr_t)sw.res_status(ret), 1, in);
            }
        } OAN_END;
    }
    return r;
}

/* A new aircraft starts at the last situation swift got from the network, and those lie up to a second ahead, for its
 * interpolator. The aircraft is a copy made for this call. */
void hk_h_add(void *driver, const sw_aircraft *aircraft)
{
    if (sw_net_up()) {
        OAN_TRY {
            const void *callsign = sw.ac_callsign(aircraft);
            void *in = (void *)(uintptr_t)sw.ac_situation(aircraft);
            oa_pose o;
            double ground;
            if (!sw.sit_is_null(in) && look_up(callsign, ms(), 0, &o, &ground))
                put(in, callsign, &o, ground, sw.q_now_ms(), 1);
        } OAN_END;
        adding = 1;
    }
    sw.h_add(driver, aircraft);
    if (adding == 1 && air.k != NULL && !air.k->xplane) {
        OAN_TRY {
            queued(sw.ac_callsign(aircraft));
        } OAN_END;
    }
    adding = 0;
}

/* ---- the own aircraft ---------------------------------------------------- */

/* Drivers whose plugin in the simulator gives a signal on every second frame, on which they write the others, and which
 * read the own aircraft on a timer of their own. Both on the simulator's beat instead: write on the signal and halfway
 * to the next one, which is once per frame; read between two frames, where the answer to the last question is always
 * there and equally old. All of it on the driver's thread. */
typedef struct { const char *name, *driver, *proxy; int measured; } kind;
static const kind kinds[] = {
    {"X-Plane", "swift::simplugin::xplane::CSimulatorXPlane", "swift::simplugin::xplane::CXSwiftBusTrafficProxy", 1},
    /* which way its turning rates count is not known: the library derives the velocities */
    {"FlightGear", "swift::simplugin::flightgear::CSimulatorFlightgear", "swift::simplugin::flightgear::CFGSwiftBusTrafficProxy", 0},
};
#define TIMER_MS 34           /* read so often while there is no beat */
#define SLOW_FRAMES_MS 22     /* signals closer together than this are enough by themselves */

static struct {
    void *driver, *proxy, *timer;
    const kind *k;
    double last, period;      /* of the signal */
    double held;              /* when the driver's own timer was last put off */
    sw_gate gate;             /* 30 questions a second */
    int ours;                 /* the signal is our own */
    int reading, ask, fresh;  /* the driver reads because of us; it may ask; the values it has are new */
    int asked;
    double asked_at;
    unsigned long signals, between, reads;
} beat;

static void on_signal(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret);
static void on_between(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret);
static void on_read(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret);
/* never destroyed: Qt counts its uses down from here */
static sw_slot signal_slot = {1 << 30, 0, on_signal}, between_slot = {1 << 30, 0, on_between}, read_slot = {1 << 30, 0, on_read};

static int emit_signal(void *object, const char *name)
{
    const void *meta = (*(const void *(***)(const void *))object)[0](object);
    int i = sw.q_signal_index(meta, name) - sw.q_method_offset(meta);
    void *args[1] = {NULL};
    if (i < 0)
        return -1;
    sw.q_activate(object, meta, i, args);
    return 0;
}

static void later(double ms_, void *receiver, sw_slot *slot) { sw.q_single_shot((int)(ms_ + 0.5), 0, receiver, slot); }

static void on_signal(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    (void)self; (void)args; (void)ret;
    if (which != 1 || beat.ours || receiver != beat.proxy || !sw_net_up())
        return;
    OAN_TRY {
        double now = ms(), d = now - beat.last;
        if (beat.last == 0 || d > 3) { /* else connected twice */
            beat.last = now;
            beat.signals++;
            beat.period = beat.period > 0 && fabs(d - beat.period) < beat.period / 3 ? beat.period + (d - beat.period) / 8 : d;
            if (d < 250) {
                int slow_frames = beat.period > SLOW_FRAMES_MS;
                if (slow_frames)
                    later(beat.period / 2, receiver, &between_slot);
                later(beat.period * 0.3, beat.driver, &read_slot);
                if (slow_frames)
                    later(beat.period * 0.8, beat.driver, &read_slot);
            }
        }
    } OAN_END;
}

static void on_between(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    (void)self; (void)args; (void)ret;
    if (which != 1 || !sw_net_up())
        return;
    OAN_TRY {
        beat.ours = 1;
        beat.between++;
        (void)emit_signal(receiver, "simFrame()");
    } OAN_END;
    beat.ours = 0;
}

/* The driver's timer function takes the answers it has and asks for new ones. */
static void on_read(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    (void)self; (void)receiver; (void)args; (void)ret;
    if (which != 1 || beat.timer == NULL || !sw_net_up())
        return;
    OAN_TRY {
        double now = ms();
        /* swift was held up: the answer has lain there, nobody knows how long. The next one is there in a moment. */
        beat.fresh = beat.asked && now - beat.asked_at < (beat.period > 32 ? 2.5 * beat.period : 80);
        beat.ask = beat.asked = sw_gate_open(&beat.gate, now);
        if (beat.ask)
            beat.asked_at = now;
        if (beat.fresh || beat.ask) {
            beat.reading = 1;
            beat.reads++;
            if (now - beat.held > 40) {
                beat.held = now;
                sw.h_timer_start(beat.timer, 100);
            }
            (void)emit_signal(beat.timer, "timeout()");
        }
    } OAN_END;
    beat.reading = 0;
}

static const kind *kind_of(void *driver)
{
    if (driver != beat.driver) {
        size_t i;
        void *timer = beat.timer;
        memset(&beat, 0, sizeof beat);
        beat.driver = driver;
        beat.timer = timer; /* started before the first sample */
        for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
            if (sw.q_inherits(driver, kinds[i].driver))
                beat.k = &kinds[i];
        if (beat.k != NULL)
            oan_log(TE(swift_log_driver), beat.k->name);
        else
            oan_log(TE(swift_log_driver_other));
    }
    return beat.k;
}

static void find_beat(void)
{
    const sw_ptrs *c = sw.q_children(beat.driver);
    int64_t i;
    for (i = 0; i < c->n; i++)
        if (sw.q_inherits(c->p[i], beat.k->proxy)) {
            void *p = c->p[i], *made[1] = {NULL};
            int no = sw.q_signal_no(((void **)p)[1], "simFrame()", NULL);
            if (no < 0)
                return;
            sw.q_connect_fn(made, p, no, p, &signal_slot, 0);
            sw.q_conn_dtor(made);
            beat.proxy = p;
            beat.last = beat.period = 0;
            oan_log(TE(swift_log_on_beat));
            return;
        }
}

static int same(const oa_own *a, const oa_own *b)
{
    return memcmp(&a->lat, &b->lat, offsetof(oa_own, on_ground) - offsetof(oa_own, lat)) == 0 &&
           a->on_ground == b->on_ground && a->paused == b->paused;
}

/* What a simulator says before a flight is loaded, or a driver before its first answer: 0,0 or a few metres from it. No
 * airport is there. Nobody must be shown at it. */
static int is_place(const oa_own *o)
{
    return isfinite(o->lat) && isfinite(o->lon) && fabs(o->lat) <= 90 && fabs(o->lon) <= 180 &&
           (fabs(o->lat) > 0.02 || fabs(o->lon) > 0.02);
}

/* swift asks these simulators only every 5 s whether they are paused, and X-Plane leaves the speeds as they were: others
 * would see the aircraft fly on and be pulled back again and again. An aircraft with speed that is where it was, frame
 * after frame, is paused; one that moves is not. Without speed there is nothing to see, and swift's word counts. */
static struct { double lat, lon, alt, since, read; int same, moves, fast; } still;
static int said; /* swift's word */

static int is_paused(const oa_own *o, double now)
{
    int here = o->lat == still.lat && o->lon == still.lon && o->alt_ft == still.alt;
    if (beat.k == NULL)
        return said; /* the others say it at once */
    still.read = now;
    still.fast = o->have_velocity && fabs(o->vn) + fabs(o->ve) + fabs(o->vu) > 3;
    if (here) {
        still.same++;
        still.moves = 0;
    } else {
        still.lat = o->lat;
        still.lon = o->lon;
        still.alt = o->alt_ft;
        still.since = now;
        still.same = 0;
        still.moves++;
    }
    if (!still.fast)
        return said;
    if (here)
        return paused || said || (still.same >= 3 && now - still.since >= (beat.reading ? 100 : 300));
    return still.moves >= 2 ? 0 : paused;
}

static void sample(void *driver, const sw_sit *sit)
{
    const kind *k = kind_of(driver);
    oa_own o;
    double now = ms();
    int take;
    if (beat.reading ? !beat.fresh : beat.held != 0) /* the driver's own timer, off the beat: swift was held up, the values are old */
        return;
    AcquireSRWLockShared(&lock);
    o = slow;
    take = have_slow;
    o.paused = paused;
    ReleaseSRWLockShared(&lock);
    if (!take) {
        memset(&o, 0, sizeof o);
        o.paused = paused;
        o.squawk = 2000;
    }
    o.size = sizeof o;
    sw_read_situation(sit, &o);
    if (!is_place(&o))
        return;
    o.ground_alt_ft -= air.ft; /* the ground's, in the altitude the network has */
    if (!air.known)
        o.have_ground = 0;
    if (k != NULL && !k->measured)
        o.have_velocity = 0;
    AcquireSRWLockExclusive(&lock);
    o.paused = is_paused(&o, now);
    if (o.paused != paused)
        oan_log(o.paused ? TE(swift_log_paused) : TE(swift_log_goes_on));
    paused = o.paused;
    if (o.paused)
        o.vn = o.ve = o.vu = o.pitch_rate = o.bank_rate = o.yaw_rate = 0;
    stat.own_all++;
    take = !(have_last && same(&o, &last) && now - stat.own_last < SAME_AGAIN_MS);
    if (!take)
        stat.own_same++;
    else if ((take = beat.reading || sw_gate_open(&gate, now)) != 0) { /* on the beat the questions are counted */
        last = o;
        have_last = 1;
        if (stat.own++ == 0)
            stat.own_first = now;
        stat.own_last = now;
    }
    ReleaseSRWLockExclusive(&lock);
    if (take)
        (void)oa_set_own(oan_session(), &o);
}

/* MSFS and P3D say once a second how high the ground is below an aircraft that is lower than 250 ft, and every frame below
 * 100 ft. swift puts that into the situation only when the aircraft stands: too late to land it on our runway. */
void hk_h_ground(void *driver, const void *callsign, const void *model, sw_bool on_ground, const sw_elev *elev, const void *wheels)
{
    OAN_TRY {
        if (sw_net_up() && !sw.elev_is_null(elev)) {
            char cs[24];
            sw_unit ft;
            double v = sw.elev_value(elev, sw.u_ft(&ft));
            target *t;
            (void)sw_u8(sw.cs_string(callsign), cs, sizeof cs);
            AcquireSRWLockExclusive(&lock);
            if (isfinite(v) && fabs(v) > 0.01 && (t = find(cs)) != NULL)
                t->heard = v;
            ReleaseSRWLockExclusive(&lock);
        }
    } OAN_END;
    sw.h_ground(driver, callsign, model, on_ground, elev, wheels);
}

sw_bool hk_h_own_situation(void *driver, const sw_sit *sit)
{
    OAN_TRY {
        if (!sw.sit_is_null(sit)) {
            read_air(driver, sit);
            sample(driver, sit);
        }
        if (kind_of(driver) != NULL) {
            if (beat.proxy == NULL)
                find_beat();
            if (beat.held != 0 && ms() - beat.held > 350) { /* no frames any more, or no session */
                beat.held = 0;
                beat.asked = 0;
                sw.h_timer_start(beat.timer, TIMER_MS);
            }
        }
    } OAN_END;
    return sw.h_own_situation(driver, sit);
}

static void again(void)
{
    oa_own o;
    int have;
    AcquireSRWLockExclusive(&lock);
    last.squawk = slow.squawk;
    last.xpdr = slow.xpdr;
    last.lights = slow.lights;
    last.config = slow.config;
    last.flaps = slow.flaps;
    last.engines = slow.engines;
    last.paused = paused;
    if (paused)
        last.vn = last.ve = last.vu = last.pitch_rate = last.bank_rate = last.yaw_rate = 0;
    o = last;
    have = have_last;
    ReleaseSRWLockExclusive(&lock);
    if (have)
        (void)oa_set_own(oan_session(), &o);
}

/* swift's button for ident: X-Plane's driver does not tell the simulator, whose "no ident" would end it at the next
 * look. For as long as swift keeps the button lit, a plain "mode C" from the simulator does not count. */
void hk_h_ident(void *selector)
{
    AcquireSRWLockExclusive(&lock);
    ident_until = ms() + IDENT_MS;
    ReleaseSRWLockExclusive(&lock);
    sw.h_ident(selector);
}

void sw_sim_slow(const oa_own *s, const uint32_t khz[2])
{
    int changed;
    AcquireSRWLockExclusive(&lock);
    changed = !have_slow || slow.squawk != s->squawk || slow.xpdr != s->xpdr || slow.lights != s->lights ||
              slow.config != s->config || slow.flaps != s->flaps || slow.engines != s->engines;
    slow = *s;
    have_slow = 1;
    com[0] = khz[0];
    com[1] = khz[1];
    ReleaseSRWLockExclusive(&lock);
    if (changed) /* at once, not with the next frame: there may be none while the simulator is paused */
        again();
}

static int is_ident(const void *aware)
{
    sw_aircraft *a = malloc(sizeof *a);
    int32_t mode;
    if (a == NULL)
        return 0;
    sw.aware_aircraft(aware, a);
    mode = sw.ac_xpdr_mode(a);
    sw.ac_dtor(a);
    free(a);
    return mode == SW_XPDR_IDENT;
}

/* What a driver read of the radios, for swift's own aircraft */
sw_bool hk_h_cockpit(void *aware, const void *com1, const void *com2, const sw_xpdr *xpdr, const void *who)
{
    OAN_TRY {
        int hold;
        AcquireSRWLockShared(&lock);
        hold = ms() < ident_until;
        ReleaseSRWLockShared(&lock);
        if (hold && sw.xpdr_mode(xpdr) == SW_XPDR_C && is_ident(aware))
            (void)sw.xpdr_set_mode((sw_xpdr *)(uintptr_t)xpdr, SW_XPDR_IDENT); /* a copy made for this call */
    } OAN_END;
    return sw.h_cockpit(aware, com1, com2, xpdr, who);
}

uint32_t sw_sim_com(int i)
{
    uint32_t v;
    AcquireSRWLockShared(&lock);
    v = com[i & 1];
    ReleaseSRWLockShared(&lock);
    return v;
}

int sw_sim_own(oa_own *out)
{
    int r;
    AcquireSRWLockShared(&lock);
    *out = last;
    r = have_last ? 0 : -1;
    ReleaseSRWLockShared(&lock);
    return r;
}

void hk_h_sim_status(void *driver, uint32_t status)
{
    OAN_TRY {
        int is = (status & SW_SIM_PAUSED) != 0, was;
        AcquireSRWLockExclusive(&lock);
        was = paused;
        said = is;
        if (beat.k == NULL || !still.fast || ms() - still.read > 300) /* else its frames have the last word */
            paused = is;
        is = paused;
        ReleaseSRWLockExclusive(&lock);
        oan_log(TE(swift_log_simulator_status), (unsigned)status);
        if (InterlockedExchange(&there, (status & SW_SIM_CONNECTED) != 0) != ((status & SW_SIM_CONNECTED) != 0))
            sw_ui_sim();
        if (is != was)
            again();
        if (!(status & SW_SIM_CONNECTED)) { /* closed: stand still where we were; the next flight begins somewhere else */
            AcquireSRWLockExclusive(&lock);
            paused = 1;
            ReleaseSRWLockExclusive(&lock);
            again();
            AcquireSRWLockExclusive(&lock);
            paused = said = have_last = have_slow = 0;
            memset(&still, 0, sizeof still);
            air.driver = NULL; /* the next one may be of another kind */
            ReleaseSRWLockExclusive(&lock);
        }
        sw_sim_report();
    } OAN_END;
    sw.h_sim_status(driver, status);
}

void sw_sim_report(void)
{
    double s;
    AcquireSRWLockExclusive(&lock);
    s = (stat.own_last - stat.own_first) / 1000;
    if (stat.own > 1)
        oan_log(TE(swift_log_rates), stat.own_all, stat.own, s > 0 ? (double)(stat.own - 1) / s : 0, stat.own_same,
                stat.writes, stat.frames, stat.frame_worst, stat.missing);
    if (beat.signals != 0)
        oan_log(TE(swift_log_beat), beat.signals, beat.period, beat.between, beat.reads);
    memset(&stat, 0, sizeof stat);
    ReleaseSRWLockExclusive(&lock);
}

/* ---- X-Plane and FlightGear: ask 30 times a second ------------------------ */

static int is_name(const void *object, const char *end)
{
    sw_str s;
    char b[128];
    size_t n, e = strlen(end);
    (void)sw_u8(sw.q_obj_name(object, &s), b, sizeof b);
    sw.q_str_dtor(&s);
    n = strlen(b);
    return n >= e && strcmp(b + n - e, end) == 0;
}

void hk_h_timer_start(void *timer, int every)
{
    volatile int fast = 0;
    if (every == 100) {
        OAN_TRY {
            if (is_name(timer, ":m_fastTimer")) {
                sw.q_timer_type(timer, 0); /* exact */
                fast = 1;
                beat.timer = timer;
                beat.proxy = NULL; /* it may be another one now */
                beat.held = 0;
            }
        } OAN_END;
    }
    sw.h_timer_start(timer, fast ? TIMER_MS : every);
}

/* The SimConnect drivers look into their queue every 10 ms or so, so whatever they do for a frame comes up to 10 ms after
 * it, each time another: at 250 kt that is a metre back and forth. Look every 2 ms; an empty look costs next to nothing. */
int hk_h_start_timer(void *object, int every, int type)
{
    volatile int often = 0;
    if (every == 10) {
        OAN_TRY {
            if (sw.q_inherits(object, "swift::simplugin::fsxcommon::CSimulatorFsxCommon")) {
                often = 1;
                oan_log(TE(swift_log_every_2_ms));
            }
        } OAN_END;
    }
    return often ? sw.h_start_timer(object, 2, 0) : sw.h_start_timer(object, every, type);
}

/* X-Plane's and FlightGear's read the radios in the same breath: keep those at swift's own rate. The driver keeps the last values
 * when a call fails. */
static int too_soon(const char *method)
{
    static const char *const radios[] = {"getOwnAircraftCom", "getOwnAircraftXpdr", "getCom", "getTransponder"};
    static struct { char name[28]; double at; } asked[24];
    double now = ms();
    size_t i;
    for (i = 0; i < sizeof radios / sizeof radios[0] && strncmp(method, radios[i], strlen(radios[i])) != 0; i++) {}
    if (i == sizeof radios / sizeof radios[0])
        return 0;
    for (i = 0; i < sizeof asked / sizeof asked[0]; i++) {
        if (asked[i].name[0] == '\0')
            strncpy(asked[i].name, method, sizeof asked[i].name - 1);
        else if (strncmp(asked[i].name, method, sizeof asked[i].name - 1) != 0)
            continue;
        if (now - asked[i].at < 95)
            return 1;
        asked[i].at = now;
        return 0;
    }
    return 0;
}

/* swift keeps the object of every answered velocity request for as long as X-Plane is connected. Asking three times as
 * often would lose three times the memory: give back the ones that were answered long ago. */
static void sweep(void *iface)
{
    static unsigned calls;
    const sw_ptrs *c;
    int64_t i;
    if (++calls % 128 != 0)
        return;
    c = sw.q_children(iface); /* oldest first; they go when this event is done, so the list stays as it is */
    for (i = 0; i < c->n - 64; i++)
        if (sw.q_inherits(c->p[i], "QDBusPendingCallWatcher"))
            sw.q_delete_later(c->p[i]);
}

static int refused(sw_call *ret, const sw_str *method)
{
    char b[32];
    sw_call_error e;
    sw_str why;
    if (!(beat.reading && !beat.ask) && !too_soon(sw_u8(method, b, sizeof b)))
        return 0;
    sw.d_error_ctor(&e, 1, sw_qs(&why, "not yet"));
    sw.d_failed(ret, &e);
    sw.d_error_dtor(&e);
    sw.q_str_dtor(&why);
    return 1;
}

sw_call *hk_h_dbus_call(void *iface, sw_call *ret, const sw_str *method, const void *args)
{
    sw_call *volatile r = ret;
    volatile int skip = 0;
    if (method != NULL && method->n >= 12 && method->n < 28 && method->p[0] == 'g') {
        OAN_TRY {
            skip = refused(ret, method);
            if (method->n == 26) /* getOwnAircraftVelocityData */
                sweep(iface);
        } OAN_END;
    }
    return skip ? r : sw.h_dbus_call(iface, r, method, args);
}
