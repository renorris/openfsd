/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Role drill probe (tests/roles/drill.sh): three v2 clients, two on edge A
 * and one on edge B, in one process (one clock), measuring what a user
 * would see while the drill breaks things:
 *
 *   roles-probe --a LINK --b LINK --cid N --secret S [--seconds 30]
 *               [--lat 53.42 --lon -6.27] [--every-ms 200] [--file-plans] [--voice]
 *
 * Every --every-ms, the first client on A (a1) sends a text to the other
 * one on A (a2, same edge) and to b1 (across edges), b1 sends one to a1,
 * and a1 changes its transponder code. The receivers note the one-way
 * latency of each (texts: the reliable path; transponder codes: the
 * position path, STATE through both edges' worlds). Each client also gets
 * the other edge as a failover server, and the EDGE_LIST adds the rest.
 *
 * With --file-plans each client files a flight plan (route "PROBE <label>")
 * when it first comes online. Every client reports a stored plan the server
 * attaches to it (relinked at a login or resume, docs/v2-server.md "Flight
 * plans") as "flight plan relinked".
 *
 * With --voice a1 and b1 talk all the time, 50 frames a second, a1 on a
 * channel that a2 and b1 listen to and b1 on another one that a1 listens to.
 * A frame says when it was sent. (No codec and no sound device: the frames
 * are not speech.) Frames that never came are counted too. Every 9 s they let
 * go of the key: "over" counts how often the other side heard that at once.
 *
 * Printed: events as they happen (t=seconds: client online/resumed/offline/
 * failover, flight plans), and at the end per path: samples, p50, p95, max (ms), and the
 * longest gap between two deliveries (the outage a user saw). Exit 0.
 * Not part of the test suite (real sockets, real time).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "core/log.h"
#include "core/slice.h"
#include "net/loop.h"

#define MAXS 20000
#define NCL 3

enum { P_TEXT_SAME, P_TEXT_CROSS, P_TEXT_BACK, P_POS_SAME, P_POS_CROSS, P_VOICE_SAME, P_VOICE_CROSS, P_VOICE_BACK,
       NPATH };
static const char *const path_name[NPATH] = {"text a1->a2 (same edge)", "text a1->b1 (across edges)",
                                             "text b1->a1 (across edges)", "position a1->a2 (same edge)",
                                             "position a1->b1 (across edges)",
                                             "voice a1->a2 (same edge)",
                                             "voice a1->b1 (across edges)",
                                             "voice b1->a1 (across edges)"};

typedef struct {
    double v[MAXS];
    int n;
    long long last_us, gap_us, first_us;
    long long lost;              /* voice: frames that did not come */
    uint16_t seq;                /* the newest one */
    unsigned long long got;      /* it and the 63 before it, by bits */
    uint16_t tx;                 /* the transmission, 0: it is over */
    long long over;              /* times that the talker's end of it came */
} series;

typedef struct {
    v2c *c;
    const char *name, *label;
    int idx, online, filed;
    long long offline_at;
    uint32_t say;                /* --voice: the radios it talks on; 0: it listens */
    uint16_t seq;
    long long next_say, key_at;
    int ends;                    /* datagrams that still say that the transmission is over */
} pcl;

static int file_plans;

static series S[NPATH];
static pcl C[NCL];
static long long t_start;
static uint16_t code_now;
static long long code_at;
static int code_seen[NCL];

static long long now_us(void) { return loop_now_us(); }
static double rel(long long t) { return (double)(t - t_start) / 1e6; }

static void add(int path, long long sent, long long now)
{
    series *s = &S[path];
    if (s->n < MAXS)
        s->v[s->n++] = (double)(now - sent) / 1000.0;
    if (s->last_us && now - s->last_us > s->gap_us)
        s->gap_us = now - s->last_us;
    if (!s->first_us)
        s->first_us = now;
    s->last_us = now;
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    pcl *p = ud;
    long long now = now_us();
    switch (ev->type) {
    case V2C_EV_ONLINE:
        printf("t=%.2f %s online%s (session %016llx)", rel(now), p->name, ev->resumed ? ", resumed" : "",
               (unsigned long long)ev->session);
        if (p->offline_at)
            printf(" after %.2f s offline", (double)(now - p->offline_at) / 1e6);
        printf("\n");
        p->online = 1;
        p->offline_at = 0;
        if (file_plans && !p->filed) {
            char route[48];
            v2_msg m;
            snprintf(route, sizeof route, "PROBE %s", p->label);
            v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
            m.u.fp.op = V2_FP_FILE;
            m.u.fp.to.kind = V2_DEST_ALL_ATC;
            m.u.fp.plan.rules = slice_cstr("I");
            m.u.fp.plan.aircraft = slice_cstr("B738");
            m.u.fp.plan.dep = slice_cstr("EIDW");
            m.u.fp.plan.dest = slice_cstr("EGLL");
            m.u.fp.plan.route = slice_cstr(route);
            if (v2c_send(c, &m) == 0) {
                p->filed = 1;
                printf("t=%.2f %s flight plan filed (%s)\n", rel(now), p->name, route);
            }
        }
        break;
    case V2C_EV_OFFLINE:
        printf("t=%.2f %s offline (%s)\n", rel(now), p->name, ev->code ? "resuming" : "final");
        p->online = 0;
        p->offline_at = now;
        break;
    case V2C_EV_FAILOVER: printf("t=%.2f %s failover to server %d\n", rel(now), p->name, ev->code); break;
    case V2C_EV_LOGIN_FAILED:
        printf("t=%.2f %s login failed: %d %s\n", rel(now), p->name, ev->code, ev->text ? ev->text : "");
        break;
    case V2C_EV_KILLED: printf("t=%.2f %s killed: %s\n", rel(now), p->name, ev->text ? ev->text : ""); break;
    case V2C_EV_STATE:
        if (ev->ac && ev->ac->session == v2c_session(C[0].c) && ev->ac->m.disc.xpdr_code == code_now &&
            !code_seen[p->idx] && code_at) {
            code_seen[p->idx] = 1;
            add(p->idx == 1 ? P_POS_SAME : P_POS_CROSS, code_at, now);
        }
        break;
    case V2C_EV_MESSAGE:
        if (ev->msg && ev->msg->type == V2_MSG_FLIGHT_PLAN && ev->msg->u.fp.op == V2_FP_RESULT &&
            ev->msg->u.fp.subject == v2c_session(c)) {
            slice r = ev->msg->u.fp.plan.route;
            printf("t=%.2f %s flight plan relinked (revision %u, route %.*s)\n", rel(now), p->name,
                   (unsigned)ev->msg->u.fp.revision, (int)r.n, r.p);
        }
        if (ev->msg && ev->msg->type == V2_MSG_TEXT) {
            slice t = ev->msg->u.text.text;
            int64_t sent = 0;
            int path = -1;
            if (t.n > 3 && t.p[0] == 'T') {
                path = t.p[1] - '0';
                if (slice_to_i64(slice_make(t.p + 3, t.n - 3), &sent) != 0)
                    path = -1;
            }
            if (path >= 0 && path < NPATH)
                add(path, (long long)sent, now);
        }
        break;
    default: break;
    }
}

/* ---- voice ---- */

#define FRAME 60u
#define KEY_US 9000000LL /* then it lets go of the key for a moment */

static void on_voice(void *ud, v2c *c, const v2_voice_down *d, uint64_t t)
{
    const pcl *p = ud;
    long long now = now_us();
    unsigned i;
    (void)c;
    (void)t;
    if (d->audio.n == 0) {
        series *s = &S[p->idx == 0 ? P_VOICE_BACK : p->idx == 1 ? P_VOICE_SAME : P_VOICE_CROSS];
        if (s->tx == d->tx) {
            s->tx = 0;
            s->over += now - s->last_us < 200000; /* else the server gave up waiting for more */
        }
    }
    for (i = 0; i < d->audio.n; i++) {
        const uint8_t *f = (const uint8_t *)d->audio.frame[i].p;
        long long sent = 0;
        int k, path, step;
        series *s;
        if (d->audio.frame[i].n != FRAME)
            continue;
        path = f[1] == 0 ? (p->idx == 1 ? P_VOICE_SAME : P_VOICE_CROSS) : P_VOICE_BACK;
        s = &S[path];
        step = s->n > 0 ? (int16_t)(uint16_t)(d->audio.seq + i - (unsigned)s->seq) : 1;
        if (step > 0) {
            s->lost += step - 1;
            s->got = step < 64 ? s->got << step | 1u : 1u;
            s->seq = (uint16_t)(d->audio.seq + i);
        } else {
            if (step <= -64 || (s->got >> -step & 1u))
                continue; /* it came before */
            s->got |= 1ull << -step; /* late, not lost */
            s->lost--;
        }
        for (k = 0; k < 8; k++)
            sent = sent << 8 | f[2 + k];
        s->tx = d->tx;
        add(path, sent, now);
    }
}

static void say(pcl *p, long long now)
{
    uint8_t f[FRAME];
    v2_voice_audio a;
    v2c_voice_info in;
    int k;
    if (p->say == 0 || now < p->next_say)
        return;
    p->next_say = (now - p->next_say > 200000 ? now : p->next_say) + 20000;
    if (!p->online)
        return;
    if (now - p->key_at > KEY_US) {
        p->ends = p->key_at ? 3 : 0;
        p->key_at = now;
    }
    v2c_voice_get(p->c, &in);
    memset(&a, 0, sizeof a);
    if (p->ends > 0) {
        p->ends--;
        a.seq = (uint16_t)(p->seq + 1u); /* the frame that would come next */
    } else {
        memset(f, 0x55, sizeof f);
        f[0] = 0x78; /* one frame of 20 ms, mono */
        f[1] = (uint8_t)p->idx;
        for (k = 0; k < 8; k++)
            f[2 + k] = (uint8_t)((unsigned long long)now >> (56 - 8 * k));
        a.seq = ++p->seq;
        a.n = 1;
        a.frame[0] = slice_make((const char *)f, sizeof f);
    }
    (void)v2c_voice_send(p->c, p->say, in.gen, &a, (uint64_t)now);
}

static int tune(v2c *c)
{
    v2c_radio r[2];
    memset(r, 0, sizeof r);
    r[0].freq_khz = 122800;
    r[1].index = 1;
    r[1].freq_khz = 118600;
    r[0].flags = r[1].flags = V2_RADIO_RX | V2_RADIO_TX;
    return v2c_voice_radios(c, r, 2, (uint64_t)now_us());
}

static void text(pcl *from, pcl *to, int path)
{
    char b[40];
    if (!from->online || !to->online)
        return;
    snprintf(b, sizeof b, "T%d:%lld", path, now_us());
    (void)v2c_text_to(from->c, v2c_session(to->c), b);
}

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t deg_lon(double d)
{
    double v = d * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

static void own(pcl *p, double lat, double lon, uint16_t code)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_STATIC;
    m.flags = V2_MF_ON_GROUND;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = 2000;
    m.disc.lights = V2_LIGHT_NAV;
    m.disc.xpdr_code = code;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    v2_motion_canon(&m);
    (void)v2c_set_own(p->c, &m, (uint64_t)now_us());
}

static void usage(void)
{
    fprintf(stderr, "usage: roles-probe --a LINK --b LINK --cid N --secret S [--seconds 30] [--lat D --lon D] "
                    "[--every-ms 200] [--file-plans] [--voice]\n");
    exit(2);
}

static void num(const char *s, int min, int max, int *out)
{
    if (slice_to_int(slice_cstr(s), min, max, out) != 0)
        usage();
}

static void real(const char *s, double *out)
{
    if (slice_to_double(slice_cstr(s), out) != 0)
        usage();
}

int main(int argc, char **argv)
{
    const char *la = NULL, *lb = NULL, *secret = NULL;
    int cid = 0, seconds = 30, every_ms = 200, i, voice = 0;
    double lat = 53.42, lon = -6.27; /* EIDW, Dublin Airport */
    loop *l;
    long long next_send = 0, end;
    uint16_t seq = 0;
    int k = 1;
    for (i = 1; i < argc; i++) { /* the flags without a value */
        if (strcmp(argv[i], "--file-plans") == 0)
            file_plans = 1;
        else if (strcmp(argv[i], "--voice") == 0)
            voice = 1;
        else
            argv[k++] = argv[i];
    }
    argc = k;
    for (i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--a") == 0)
            la = argv[i + 1];
        else if (strcmp(argv[i], "--b") == 0)
            lb = argv[i + 1];
        else if (strcmp(argv[i], "--cid") == 0)
            num(argv[i + 1], 1, 0x7fffffff, &cid);
        else if (strcmp(argv[i], "--secret") == 0)
            secret = argv[i + 1];
        else if (strcmp(argv[i], "--seconds") == 0)
            num(argv[i + 1], 1, 86400, &seconds);
        else if (strcmp(argv[i], "--every-ms") == 0)
            num(argv[i + 1], 10, 60000, &every_ms);
        else if (strcmp(argv[i], "--lat") == 0)
            real(argv[i + 1], &lat);
        else if (strcmp(argv[i], "--lon") == 0)
            real(argv[i + 1], &lon);
        else
            usage();
    }
    if (la == NULL || lb == NULL || secret == NULL || cid <= 0 || every_ms < 10)
        usage();
    setvbuf(stdout, NULL, _IOLBF, 0);
    log_set_level(LOG_WARN);
    l = loop_new();
    if (l == NULL)
        return 1;
    t_start = now_us();
    for (i = 0; i < NCL; i++) {
        v2c_config cc;
        static const char *const names[NCL] = {"a1", "a2", "b1"};
        static const char *const labels[NCL] = {"PRB1A", "PRB2A", "PRB1B"};
        const char *home = i < 2 ? la : lb, *other = i < 2 ? lb : la;
        v2c_config_defaults(&cc);
        if (v2c_config_link(&cc, home) != 0 || v2c_config_link(&cc, other) != 0) {
            fprintf(stderr, "roles-probe: bad link\n");
            return 1;
        }
        cc.cid = (uint32_t)cid;
        cc.secret = secret;
        cc.label = labels[i];
        cc.role = V2_ROLE_PILOT;
        cc.rating = 1;
        cc.real_name = "Drill Probe";
        cc.on_event = on_event;
        cc.on_voice = voice ? on_voice : NULL;
        cc.ud = &C[i];
        C[i].name = names[i];
        C[i].label = labels[i];
        C[i].idx = i;
        C[i].say = !voice ? 0u : i == 0 ? 1u : i == 2 ? 2u : 0u;
        C[i].c = v2c_new(&cc, (uint64_t)now_us());
        if (C[i].c == NULL || (voice && tune(C[i].c) != 0) || v2c_attach(C[i].c, l) != 0 || v2c_start(C[i].c, (uint64_t)now_us()) != 0) {
            fprintf(stderr, "roles-probe: client %s did not start\n", names[i]);
            return 1;
        }
    }
    end = t_start + (long long)seconds * 1000000;
    while (now_us() < end) {
        long long now = now_us();
        int wait = 20;
        for (i = 0; i < NCL; i++) {
            wait = v2c_timeout_ms(C[i].c, wait);
            if (C[i].say && C[i].next_say - now < wait * 1000LL)
                wait = C[i].next_say > now ? (int)((C[i].next_say - now + 999) / 1000) : 0;
        }
        loop_run_once(l, wait);
        now = now_us();
        for (i = 0; i < NCL; i++) {
            (void)v2c_poll(C[i].c, (uint64_t)now);
            say(&C[i], now);
            v2c_service(C[i].c);
        }
        if (now >= next_send) {
            next_send = now + (long long)every_ms * 1000;
            text(&C[0], &C[1], P_TEXT_SAME);
            text(&C[0], &C[2], P_TEXT_CROSS);
            text(&C[2], &C[0], P_TEXT_BACK);
            seq = (uint16_t)((seq + 1u) & 0777u);
            code_now = seq;
            code_at = now;
            memset(code_seen, 0, sizeof code_seen);
        }
        if (C[0].online)
            own(&C[0], lat, lon, code_now);
        if (C[1].online)
            own(&C[1], lat + 0.01, lon, 01200);
        if (C[2].online)
            own(&C[2], lat + 0.02, lon, 01200);
        for (i = 0; i < NCL; i++)
            v2c_service(C[i].c);
    }
    printf("%-32s %7s %8s %8s %8s %12s\n", "path", "samples", "p50 ms", "p95 ms", "max ms", "longest gap");
    for (i = 0; i < NPATH; i++) {
        series *s = &S[i];
        if (s->n == 0) {
            printf("%-32s %7d\n", path_name[i], 0);
            continue;
        }
        qsort(s->v, (size_t)s->n, sizeof s->v[0], cmp);
        printf("%-32s %7d %8.1f %8.1f %8.1f %9.0f ms", path_name[i], s->n, s->v[s->n / 2],
               s->v[(int)floor((double)s->n * 0.95)], s->v[s->n - 1], (double)s->gap_us / 1000.0);
        if (i >= P_VOICE_SAME)
            printf("  %lld missing, %lld over", s->lost, s->over);
        printf("\n");
    }
    for (i = 0; i < NCL; i++) {
        v2c_stop(C[i].c, (uint64_t)now_us());
        v2c_service(C[i].c);
        v2c_free(C[i].c);
    }
    loop_free(l);
    return 0;
}
