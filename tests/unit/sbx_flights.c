/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sbx_flights.h"

#include <math.h>
#include <stdlib.h>

#include "adapter/track.h"
#include "fms_fly.h"
#include "gui/sbxpose.h"
#include "v2/filter.h"
#include "v2/state.h"
#include "v2/sweatbox.h"
#include "v2srv/sweatbox.h"

typedef struct {
    double at;               /* seconds on the wall */
    const char *line;        /* a command for it; "p", "u": pause, unpause; "r 30": back, "s 20": forward in time */
} told;

typedef struct {
    const char *name;
    uint8_t nav;             /* in the world of nav_world.h */
    const char *add;         /* `add` with this, or */
    const char *type, *fix;  /* one in the air, at a fix of that world, */
    double brg, nm, alt, hdg, kt; /* so far from it */
    double secs;
    told t[24];
} script;

static const script ALL[] = {
    {"jet: turns", 0, "i l j -90 18 5000 A320", NULL, NULL, 0, 0, 0, 0, 0, 330,
     {{3, "tl 90"}, {28, "tr 300"}, {75, "orbit l"}, {150, "fph"}, {160, "cm 7000"}, {200, "spd 210"}, {215, "cm 6500"}, {240, "trd 30"},
      {252, "tld 30"}, {264, "fh 90"}, {267, "fph"}, {300, "trd 5"}}},
    {"light aircraft: turns", 0, "v s p -90 8 2500 C172", NULL, NULL, 0, 0, 0, 0, 0, 220,
     {{3, "tl 90"}, {14, "tr 300"}, {50, "orbit r"}, {100, "fph"}, {110, "cm 3500"}, {150, "cm 3000"}, {160, "trd 90"}, {168, "tld 90"}}},
    {"heavy: turns", 0, "i h j -90 25 9000 B744", NULL, NULL, 0, 0, 0, 0, 0, 200,
     {{3, "tl 90"}, {40, "tr 300"}, {120, "orbit r"}, {180, "fph"}}},
    {"helicopter", 0, "v s h @GA1 R22", NULL, NULL, 0, 0, 0, 0, 0, 520,
     {{3, "ctopp 250"}, {60, "tl 90"}, {90, "orbit r"}, {130, "land @GA1"}}},
    {"hold", 1, NULL, "A320", "KUGAN", 200, 5, 9000, 20, 230, 560, {{1, "hfix kugan 060 l 1"}}},
    {"approach with an arc of constant radius", 1, NULL, "DH8D", "LODNI", 300, 5, 5000, 120, 200, 620, {{1, "app rnp16 lodni"}}},
    {"circuits", 0, "v s p @GA1 C172", NULL, NULL, 0, 0, 0, 0, 0, 1500,
     {{2, "taxi 28L"}, {4, "ctomlt"}, {5, "cross 16"}, {160, "tg"}, {600, "sg 5"}, {850, "fs"}, {1100, "taxi @GA2"}, {1200, "res"}}},
    {"airliner: from stand to stand", 0, "i l j @203 A320", NULL, NULL, 0, 0, 0, 0, 0, 1700,
     {{3, "push m 270"}, {100, "taxi 28R"}, {102, "cross 16"}, {104, "cto"}, {600, "cm 4000"}, {640, "tr 100"}, {760, "tr 190"}, {800, "app 28R"},
      {1100, "taxi @101"}, {1250, "res"}, {1350, "res"}}},
    {"corners", 0, "v s p @GA1 C172", NULL, NULL, 0, 0, 0, 0, 0, 200,
     {{2, "taxi 53.42922/-6.25279 53.42922/-6.25141 53.42840/-6.25141 53.42911/-6.25210 53.42829/-6.25210 53.42829/-6.25072"}}},
    {"time: pause, back, forward", 0, "i l j -90 18 5000 A320", NULL, NULL, 0, 0, 0, 0, 0, 160,
     {{3, "tl 90"}, {12, "p"}, {17, "u"}, {25, "p"}, {25.6, "u"}, {40, "orbit l"}, {60, "r 30"}, {64, "u"}, {90, "s 20"}, {110, "tr 200"},
      {112, "p"}, {113, "u"}, {130, "r 15"}, {131, "u"}}},
};
#define COUNT (sizeof ALL / sizeof ALL[0])

size_t flights_count(void) { return COUNT; }
const char *flights_name(size_t i) { return ALL[i].name; }

void flight_free(flight *f)
{
    free(f->v);
    memset(f, 0, sizeof *f);
}

int flight_fly(size_t i, flight *f)
{
    const script *c = &ALL[i];
    sbx_sim *s = c->nav ? fly_world() : play_start(3);
    size_t n = (size_t)(c->secs * 1000.0 / SBX_STEP_MS), k, next = 0;
    uint32_t id, jumps;
    if (!c->nav && fly_weather != NULL)
        fly_weather(s);
    memset(f, 0, sizeof *f);
    f->name = c->name;
    if ((f->v = calloc(n + 1u, sizeof *f->v)) == NULL) {
        sbx_sim_free(s);
        return -1;
    }
    if (c->add != NULL)
        id = play_add(s, c->add);
    else
        id = fly_ac(s, c->type, sbx_offset(fly_pt(s, c->fix).pos, c->brg, c->nm), c->alt, c->hdg, c->kt)->pub.id;
    sim_get(s, id)->pilot = 0; /* as fast as is usual: the limits in test_sbx_motion.c were measured with these flights */
    jumps = play_at(s, id)->jumps;
    for (k = 0; k <= n; k++) {
        flight_step *q = &f->v[f->n];
        sbx_sim_state st;
        const sbx_ac *a;
        uint32_t was;
        int skipped = 0;
        while (next < sizeof c->t / sizeof c->t[0] && c->t[next].line != NULL && c->t[next].at * 1000.0 <= (double)(k * SBX_STEP_MS)) {
            const char *l = c->t[next++].line;
            if (strcmp(l, "p") == 0 || strcmp(l, "u") == 0)
                sbx_sim_set_paused(s, l[0] == 'p');
            else if (l[0] == 'r' && l[1] == ' ')
                T_ASSERT(sbx_sim_rewind(s, atoi(l + 2)) >= 0);
            else if (l[0] == 's' && l[1] == ' ') {
                int m;
                for (m = 0; m < atoi(l + 2) * 1000 / (int)SBX_STEP_MS; m++)
                    sbx_sim_step(s);
                skipped = 1; /* it is somewhere else at once */
            } else if (play_cmd(s, id, l) != 0 && getenv("FLIGHTS_SAY") != NULL)
                printf("%s, %g s: \"%s\": %s\n", c->name, c->t[next - 1u].at, l, play_said);
        }
        sbx_sim_get_state(s, &st);
        was = st.elapsed_ms;
        if (k > 0)
            sbx_sim_step(s);
        sbx_sim_get_state(s, &st);
        if ((a = sbx_sim_get(s, id)) == NULL)
            break;
        q->at = (uint32_t)(k * SBX_STEP_MS);
        q->ms = st.elapsed_ms;
        q->paused = st.elapsed_ms == was;
        q->jump = skipped || a->jumps != jumps;
        q->a = *a;
        jumps = a->jumps;
        f->n++;
    }
    sbx_sim_free(s);
    return 0;
}

/* ---- the exact flight ------------------------------------------------------------------- */

#define FT_DEG 364566.929 /* the simulation's sphere is a mile a minute; the difference over a flight does not matter here */

void flight_place(const flight *f, sbx_pt at, double *x, double *y)
{
    sbx_pt o = f->v[0].a.pos;
    *x = (at.lon - o.lon) * FT_DEG * cos(o.lat * 3.14159265358979323846 / 180.0);
    *y = (at.lat - o.lat) * FT_DEG;
}

static void step_pose(const flight *f, size_t k, flight_pose *o)
{
    const sbx_ac *a = &f->v[k].a;
    flight_place(f, a->pos, &o->x, &o->y);
    o->alt = a->alt_ft;
    o->hdg = a->hdg;
    o->bank = a->bank;
    o->pitch = a->pitch;
}

static double mid(double a, double b, double c, double d, double t) /* between b and c, through a and d too */
{
    double m0 = (c - a) * 0.5, m1 = (d - b) * 0.5, t2 = t * t, t3 = t2 * t;
    return (2.0 * t3 - 3.0 * t2 + 1.0) * b + (t3 - 2.0 * t2 + t) * m0 + (3.0 * t2 - 2.0 * t3) * c + (t3 - t2) * m1;
}

/* Where it would be a step after b, as it went from a. */
static void beyond(const flight_pose *a, const flight_pose *b, flight_pose *o)
{
    *o = *b;
    o->x += b->x - a->x;
    o->y += b->y - a->y;
}

int flight_at(const flight *f, double ms, flight_pose *o)
{
    size_t k;
    double t;
    flight_pose p[4];
    if (ms < 0.0 || f->n < 2 || ms > (double)f->v[f->n - 1u].at)
        return 0;
    k = (size_t)(ms / SBX_STEP_MS);
    if (k + 1u >= f->n)
        k = f->n - 2u;
    t = ms / SBX_STEP_MS - (double)k;
    if (f->v[k + 1u].jump)
        return 0;
    step_pose(f, k, &p[1]);
    step_pose(f, k + 1u, &p[2]);
    if (f->v[k + 1u].paused) { /* it stood */
        *o = p[2];
        return 1;
    }
    if (k > 0 && !f->v[k].jump && !f->v[k].paused)
        step_pose(f, k - 1u, &p[0]);
    else
        beyond(&p[2], &p[1], &p[0]);
    if (k + 2u < f->n && !f->v[k + 2u].jump && !f->v[k + 2u].paused)
        step_pose(f, k + 2u, &p[3]);
    else
        beyond(&p[1], &p[2], &p[3]);
    /* the place on a curve; the rest changes evenly during a step */
    o->x = mid(p[0].x, p[1].x, p[2].x, p[3].x, t);
    o->y = mid(p[0].y, p[1].y, p[2].y, p[3].y, t);
    o->alt = p[1].alt + (p[2].alt - p[1].alt) * t;
    o->hdg = sbx_norm360(p[1].hdg + sbx_angle(p[1].hdg, p[2].hdg) * t);
    o->bank = p[1].bank + (p[2].bank - p[1].bank) * t;
    o->pitch = p[1].pitch + (p[2].pitch - p[1].pitch) * t;
    return 1;
}

/* ---- what was shown ---------------------------------------------------------------------- */

const char *score_axis(int axis)
{
    static const char *const N[FL_AXES] = {"heading", "bank", "pitch", "altitude", "position"};
    return N[axis];
}

static double part(const flight_pose *a, const flight_pose *b, int axis) /* from a to b */
{
    switch (axis) {
    case FL_HDG: return sbx_angle(a->hdg, b->hdg);
    case FL_BANK: return b->bank - a->bank;
    case FL_PITCH: return b->pitch - a->pitch;
    case FL_ALT: return b->alt - a->alt;
    default: return hypot(b->x - a->x, b->y - a->y);
    }
}

/* From the steps of the flight: how much its rates change from one to the next. */
static void own_jumps(flight_score *s)
{
    const flight *f = s->f;
    size_t k;
    int i;
    for (k = 2; k < f->n; k++) {
        flight_pose a, b, c;
        if (f->v[k].jump || f->v[k - 1u].jump || f->v[k].paused || f->v[k - 1u].paused)
            continue;
        step_pose(f, k - 2u, &a);
        step_pose(f, k - 1u, &b);
        step_pose(f, k, &c);
        for (i = 0; i < FL_AXES; i++)
            s->own[i] = fmax(s->own[i], fabs(part(&b, &c, i) - part(&a, &b, i)) * 1000.0 / SBX_STEP_MS);
    }
}

void score_begin(flight_score *s, const flight *f, double late_ms)
{
    memset(s, 0, sizeof *s);
    s->f = f;
    s->late_ms = late_ms;
    own_jumps(s);
}

/* The state of the flight changes at once there: a pause begins or ends, or it is put somewhere. */
static int broken(const flight *f, double from, double to)
{
    size_t k, a = from <= 0.0 ? 0 : (size_t)(from / SBX_STEP_MS), b = (size_t)(to / SBX_STEP_MS) + 1u;
    if (from < 0.0)
        return 1;
    for (k = a; k <= b && k < f->n; k++)
        if (f->v[k].jump || (k > 0 && f->v[k].paused != f->v[k - 1u].paused))
            return 1;
    return 0;
}

void score_frame(flight_score *s, double ms, double truth_ms, const flight_pose *shown, int placed)
{
    flight_pose exact;
    int i, known = flight_at(s->f, truth_ms, &exact);
    unsigned k;
    if (placed)
        s->nhad = 0;
    if (!known || broken(s->f, truth_ms - s->late_ms - V2_BLEND_MAX_MS - SBX_STEP_MS, truth_ms)) {
        s->nhad = 0;
        return;
    }
    s->n++;
    for (i = 0; i < FL_AXES; i++) {
        double e = fabs(part(shown, &exact, i));
        s->off2[i] += e * e;
        if (e > s->err[i]) {
            s->err[i] = e;
            s->err_at[i] = ms / 1000.0;
        }
    }
    for (k = FL_BACK; k > 0; k--) {
        s->had[k] = s->had[k - 1u];
        s->was[k] = s->was[k - 1u];
        s->t[k] = s->t[k - 1u];
    }
    s->had[0] = *shown;
    s->was[0] = exact;
    s->t[0] = ms;
    s->nhad += s->nhad <= FL_BACK;
    if (s->nhad <= FL_BACK || broken(s->f, truth_ms, truth_ms + 200.0))
        return;
    {
        unsigned h = FL_BACK / 2u;
        double a = (s->t[h] - s->t[FL_BACK]) / 1000.0, b = (s->t[0] - s->t[h]) / 1000.0, w0, w1, r;
        for (i = 0; i < FL_AXES; i++) {
            double j = fabs(part(&s->had[h], &s->had[0], i) / b - part(&s->had[FL_BACK], &s->had[h], i) / a);
            if (j > s->jump[i]) {
                s->jump[i] = j;
                s->jump_at[i] = ms / 1000.0;
            }
        }
        w0 = part(&s->was[FL_BACK], &s->was[h], FL_HDG) / a;
        w1 = part(&s->was[h], &s->was[0], FL_HDG) / b;
        r = part(&s->had[h], &s->had[0], FL_HDG) / b;
        if (fabs(w0) > 1.5 && fabs(w1) > 1.5 && w0 * w1 > 0.0 && r * w1 < 0.2 * w1 * w1) {
            if (s->stood++ == 0)
                s->stood_at = ms / 1000.0;
        }
    }
}

void score_print(const flight_score *s, const char *what)
{
    int i;
    for (i = 0; i < FL_AXES; i++)
        printf("%-42s %-14s %-9s off %8.3f (rms %7.3f) at %7.2f   rate jumps %8.3f at %7.2f, itself %7.3f%s\n", s->f->name, what,
               score_axis(i), s->err[i], sqrt(s->off2[i] / (double)(s->n ? s->n : 1u)), s->err_at[i], s->jump[i], s->jump_at[i],
               s->own[i], i == FL_HDG && s->stood > 0 ? "  STANDS" : "");
    if (s->stood > 0)
        printf("%-42s %-14s stands still in a turn: %lu of %lu frames, the first at %.2f\n", s->f->name, what, s->stood, s->n,
               s->stood_at);
}

/* ---- how it is shown ----------------------------------------------------------------------- */

#define BASE_MS 4294900000u /* the network's time at its beginning: it goes over 2^32 on the way */
#define FRAME_MS (1000.0 / 60.0)
#define QUEUE 64u

static unsigned any(uint32_t *rng, unsigned n) /* 0..n */
{
    *rng = *rng * 1664525u + 1013904223u;
    return n == 0 ? 0 : (*rng >> 8) % (n + 1u);
}

static void last_of(const sbx_ac *a, sb_last *l)
{
    l->have = 1;
    l->gs_kt = a->gs_kt;
    l->vs_fpm = a->vs_fpm;
    l->bank = a->bank;
    l->pitch = a->pitch;
}

static void step_motion(const flight *f, size_t k, v2_motion *m)
{
    sb_last l;
    if (k > 0)
        last_of(&f->v[k - 1u].a, &l);
    sb_motion(&f->v[k].a, k > 0 ? &l : NULL, BASE_MS + f->v[k].at, f->v[k].paused, f->v[k].jump, m);
}

static void shown_at(flight_score *s, double ms, const flight_pose *shown, int placed, flight_look look, void *ud)
{
    flight_pose exact;
    int known = flight_at(s->f, ms, &exact);
    score_frame(s, ms, ms, shown, placed);
    if (look != NULL)
        look(ud, ms, shown, known ? &exact : NULL);
}

/* What plane_record in v2srv/sweatbox.c says of where it is. */
static void step_record(const flight *f, size_t k, int older, v2_sbx_aircraft *r)
{
    const sbx_ac *a = &f->v[k].a;
    v2_motion m;
    memset(r, 0, sizeof *r);
    r->session = 1;
    r->lat_e7 = (int32_t)(a->pos.lat * 1e7);
    r->lon_e7 = (int32_t)(a->pos.lon * 1e7);
    r->alt_ft = (int32_t)a->alt_ft;
    r->vs_fpm = (int32_t)a->vs_fpm;
    r->gs_kt = (uint32_t)(a->gs_kt + 0.5);
    r->hdg = (uint32_t)(a->hdg + 0.5) % 360u;
    r->track = (uint32_t)(sbx_norm360(a->track) + 0.5) % 360u;
    r->on_ground = a->on_ground != 0;
    r->st = (uint8_t)a->st;
    r->fms_leg = r->next_nm10 = r->next_s = -1;
    if (older)
        return;
    step_motion(f, k, &m);
    v2_sbx_motion_put(r, &m);
}

static size_t record_bytes(const v2_sbx_aircraft *r, v2_sbx_aircraft *back) /* over the wire and back */
{
    v2_sbx_record w, got;
    size_t at = 0, n;
    buf b;
    memset(&w, 0, sizeof w);
    w.kind = V2_SBX_K_AIRCRAFT;
    w.u.ac = *r;
    buf_init(&b, V2_SBX_BODY_MAX);
    T_EQ_INT(v2_sbx_put(&b, &w), 0);
    T_ASSERT(v2_sbx_next(slice_make(b.p, b.len), &at, &got) > 0);
    n = b.len;
    buf_free(&b);
    *back = got.u.ac;
    return n;
}

void flight_on_map(const flight *f, int older, unsigned late_ms, flight_score *s, flight_cost *c, flight_look look, void *ud)
{
    struct {
        double at;
        v2_sbx_aircraft r;
        int paused;
    } q[QUEUE];
    size_t head = 0, tail = 0, k = 0;
    uint32_t said = 0, rng = 4711;
    double ms, was_ms = 0.0, last = 0.0;
    sbp_pose shown, was;
    v2_sbx_aircraft have;
    int is = 0, paused = 0, placed = 0;
    score_begin(s, f, late_ms);
    memset(c, 0, sizeof *c);
    memset(&have, 0, sizeof have);
    for (ms = 0.0; ms <= (double)f->v[f->n - 1u].at; ms += FRAME_MS) {
        flight_pose o;
        sbp_frame now;
        for (; k < f->n && (double)f->v[k].at <= ms; k++) {
            const flight_step *v = &f->v[k];
            const sbx_ac *a = &v->a, *b = k > 0 ? &f->v[k - 1u].a : NULL;
            int other = b == NULL || a->st != b->st || a->on_ground != b->on_ground || strcmp(a->status, b->status) != 0 ||
                        v->paused != f->v[k - 1u].paused || (v->jump && !older);
            if (!other && v->at - said < 1000)
                continue;
            said = v->at;
            last = fmax(last, v->at + (double)any(&rng, late_ms));
            T_ASSERT(tail - head < QUEUE);
            q[tail % QUEUE].at = last;
            q[tail % QUEUE].paused = v->paused;
            step_record(f, k, older, &q[tail % QUEUE].r);
            c->told++;
            c->bytes += (unsigned long)record_bytes(&q[tail % QUEUE].r, &q[tail % QUEUE].r);
            tail++;
        }
        for (; head < tail && q[head % QUEUE].at <= ms; head++) {
            v2_motion m;
            have = q[head % QUEUE].r;
            paused = q[head % QUEUE].paused;
            placed |= v2_sbx_motion(&have, &m) && (m.flags & V2_MF_TELEPORT) != 0;
        }
        if (head == 0)
            continue;
        now.dt = (ms - was_ms) / 1000.0;
        now.net_ms = BASE_MS + (uint32_t)ms;
        now.magvar = 0.0;
        now.paused = paused;
        was_ms = ms;
        (void)sbp_step(&shown, is ? &was : NULL, &have, &now);
        flight_place(f, shown.at, &o.x, &o.y);
        o.alt = shown.alt_ft;
        o.hdg = shown.dir;
        o.bank = shown.told ? shown.bank : 0.0;
        o.pitch = shown.told ? shown.pitch : 0.0;
        shown_at(s, (double)(uint32_t)ms, &o, !is || placed, look, ud);
        placed = 0;
        was = shown;
        is = 1;
    }
}

void flight_on_network(const flight *f, int tier, uint32_t dist_cm, unsigned late_ms, flight_score *s, flight_cost *c,
                       flight_look look, void *ud)
{
    struct {
        double at;
        v2_motion m;
    } q[QUEUE];
    size_t head = 0, tail = 0, k = 0;
    uint32_t rng = 4711;
    double ms, last = 0.0;
    v2_filter fl;
    v2_filter_params fp;
    v2_demand d;
    v2_motion m, out, have;
    v2_blend blend;
    uint16_t seq = 0;
    int is = 0, placed = 0;
    score_begin(s, f, late_ms);
    memset(c, 0, sizeof *c);
    memset(&blend, 0, sizeof blend);
    memset(&have, 0, sizeof have);
    v2_filter_params_default(&fp);
    v2_filter_init(&fl, &fp);
    v2_demand_default(tier, dist_cm, &d);
    v2_filter_set_demand(&fl, &d);
    for (ms = 0.0; ms <= (double)f->v[f->n - 1u].at; ms += FRAME_MS) {
        flight_pose o;
        oa_pose p;
        sbx_pt at;
        for (; k < f->n && (double)f->v[k].at <= ms; k++) {
            uint8_t b[V2_STATE_RECORD_MAX + V2_STATE_HEADER];
            v2_state_writer w;
            step_motion(f, k, &m);
            if (v2_filter_step(&fl, &m, &out) == 0)
                continue;
            out.seq = ++seq;
            v2_filter_commit(&fl, &out);
            last = fmax(last, f->v[k].at + (double)any(&rng, late_ms));
            T_ASSERT(tail - head < QUEUE);
            q[tail % QUEUE].at = last;
            q[tail % QUEUE].m = out;
            c->told++;
            v2_state_begin(&w, b, sizeof b, out.t0);
            T_EQ_INT(v2_state_put_full(&w, 300, &out, 0), 0);
            c->bytes += (unsigned long)v2_state_end(&w);
            tail++;
        }
        for (; head < tail && q[head % QUEUE].at <= ms; head++) {
            const v2_motion *n = &q[head % QUEUE].m;
            uint32_t now = BASE_MS + (uint32_t)ms;
            v2_pose shown;
            if (is) {
                v2_blend_pose(&blend, &have, now, &shown);
                v2_blend_start(&blend, &shown, n, now, 50u, 30u);
            }
            placed |= (n->flags & V2_MF_TELEPORT) != 0;
            have = *n;
            is = 1;
        }
        if (!is)
            continue;
        track_pose(&have, &blend, (uint64_t)((double)BASE_MS * 1000.0 + ms * 1000.0), &p);
        at.lat = p.lat;
        at.lon = p.lon;
        flight_place(f, at, &o.x, &o.y);
        o.alt = p.alt_ft;
        o.hdg = p.heading;
        o.bank = p.bank;
        o.pitch = p.pitch;
        shown_at(s, ms, &o, placed, look, ud);
        placed = 0;
    }
}
