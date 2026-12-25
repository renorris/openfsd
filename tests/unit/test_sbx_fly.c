/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox flown at random: many seeds, commands that come at any moment,
 * and after every step what must be true of every aircraft (sbx_check.h).
 *
 * OPENFSD_SWEATBOX_CORPUS=DIR also flies every airport and scenario below
 * DIR. SBX_FLY_SEEDS=N flies more seeds, SBX_FLY_SEED=N only that one,
 * SBX_FLY_MINUTES=M for longer. */
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_check.h"
#include "suites.h"

typedef struct {
    uint64_t x;
} rnd;

static uint32_t any(rnd *r, uint32_t n)
{
    r->x ^= r->x << 13;
    r->x ^= r->x >> 7;
    r->x ^= r->x << 17;
    return n == 0 ? 0 : (uint32_t)((r->x >> 20) % n);
}

/* A name of that kind, or "". */
static const char *surface(const sbx_sim *s, rnd *r, int kind)
{
    size_t i, n = 0;
    uint32_t k;
    for (i = 0; i < s->apt.ns; i++)
        n += (int)s->apt.s[i].kind == kind;
    if (n == 0)
        return "";
    k = any(r, (uint32_t)n);
    for (i = 0; i < s->apt.ns; i++)
        if ((int)s->apt.s[i].kind == kind && k-- == 0)
            return kind == SBX_RUNWAY && any(r, 2) ? s->apt.s[i].name2 : s->apt.s[i].name;
    return "";
}

/* A taxi instruction that has a chance: from where it is over surfaces that meet. */
static void path(const sbx_sim *s, rnd *r, const ac *c, char *out, size_t cap)
{
    int at = c->surf >= 0 ? c->surf : sim_surface_at(s, c->p, 3000.0, SBX_TAXIWAY);
    unsigned steps = 1u + any(r, 6), i, tries;
    size_t n = 0;
    out[0] = '\0';
    if (at < 0)
        return;
    if (c->surf < 0 || any(r, 2))
        n += (size_t)snprintf(out + n, cap - n, "%s ", s->apt.s[at].name);
    for (i = 0; i < steps; i++) {
        size_t a = s->g.first[at], b = s->g.first[at + 1];
        for (tries = 0; tries < 30; tries++) {
            size_t p = a + any(r, (uint32_t)(b - a)), k = s->g.lat[p + 1u] - s->g.lat[p];
            int to;
            if (k == 0)
                continue;
            to = s->g.surf[s->g.link[s->g.lat[p] + any(r, (uint32_t)k)].to];
            if (s->g.head[to] == s->g.head[at] || (s->apt.s[to].kind != SBX_TAXIWAY && s->apt.s[to].kind != SBX_RUNWAY))
                continue;
            at = to;
            n += (size_t)snprintf(out + n, cap - n, "%s ", s->apt.s[at].kind == SBX_RUNWAY && any(r, 2) ? s->apt.s[at].name2 : s->apt.s[at].name);
            break;
        }
        if (s->apt.s[at].kind == SBX_RUNWAY && any(r, 3) != 0)
            break;
    }
    if (any(r, 4) == 0 && s->apt.s[at].kind == SBX_TAXIWAY)
        n += (size_t)snprintf(out + n, cap - n, "@%s ", surface(s, r, SBX_PARKING));
    if (any(r, 4) == 0)
        snprintf(out + n, cap - n, "hs %s", surface(s, r, any(r, 2) ? SBX_RUNWAY : SBX_TAXIWAY));
}

/* Something to say to that aircraft. */
static void command(const sbx_sim *s, rnd *r, const ac *c, char *out, size_t cap)
{
    static const char *const ground[] = {"hold",  "res", "pos", "cto", "cto 90", "ctomlt", "ctomrt", "ctoc", "hs", "nostop",
                                         "pass",  "tg",  "sg 10", "la", "fs",    "go",     "mlt",    "mrt",  "el", "er",
                                         "ctopp", "ctopp 270", "res", "res", "cto", "cto", "ctomlt", "pos"};
    static const char *const air[] = {"ext", "tc",  "td",  "tb",  "msa", "mna", "ml3", "mr3", "m2",  "no270", "mls", "mrs 2", "mls 3",
                                      "tg",  "sg 5", "la", "fs",  "ga",  "fph", "tg",  "el",  "er",  "nostop", "sg", "orbit l", "orbit r",
                                      "ps 0.5", "ps 1", "ps 2.5", "land", "tc", "td", "tb", "msa", "fs", "fs", "mlt", "mrt"};
    static const char *const enter[] = {"erc", "erd", "erb", "elc", "eld", "elb", "ef", "app", "dct"};
    uint32_t k = any(r, 100);
    if (c->pub.on_ground) {
        char p[SBX_LINE_MAX + 1];
        if (k < (c->way == NULL ? 60u : 8u)) {
            path(s, r, c, p, 300);
            snprintf(out, cap, "taxi %s", p);
        } else if (k < 72)
            snprintf(out, cap, "cross %s", surface(s, r, any(r, 2) ? SBX_RUNWAY : SBX_TAXIWAY));
        else
            snprintf(out, cap, "%s", ground[any(r, sizeof ground / sizeof ground[0])]);
        return;
    }
    if (k < 25)
        snprintf(out, cap, "%s %s", enter[any(r, sizeof enter / sizeof enter[0])], surface(s, r, SBX_RUNWAY));
    else if (k < 33)
        snprintf(out, cap, "%s %u", any(r, 3) == 0 ? "fh" : any(r, 2) ? "tl" : "tr", any(r, 361));
    else if (k < 38)
        snprintf(out, cap, "cm %.0f", s->apt.field_ft + 200.0 + any(r, 60) * 100.0);
    else if (k < 43)
        snprintf(out, cap, "spd %u", 40u + any(r, 260));
    else if (k < 45)
        snprintf(out, cap, "lahso %s", surface(s, r, SBX_RUNWAY));
    else if (k < 46)
        snprintf(out, cap, "land @%s", surface(s, r, SBX_PARKING));
    else
        snprintf(out, cap, "%s", air[any(r, sizeof air / sizeof air[0])]);
}

typedef struct {
    unsigned commands, done, landings, takeoffs, parked, stuck;
    char last[8][120];
    unsigned nlast;
} tally;

static void heard(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    tally *t = ud;
    (void)id;
    (void)khz;
    (void)kind;
    if (strstr(text, "Parked at") != NULL || strstr(text, "reached parking") != NULL)
        t->parked++;
}

static void add_some(sbx_sim *s, sbx_sim *twin, rnd *r, unsigned n)
{
    char line[120];
    static const char *const kind[] = {"s p", "s t", "s j", "m p", "m t", "m j", "l t", "l j", "h j", "s h"};
    unsigned i;
    for (i = 0; i < n; i++) {
        const char *k = kind[any(r, 10)];
        switch (any(r, 5)) {
        case 0: snprintf(line, sizeof line, "add %c %s %s %u", any(r, 2) ? 'v' : 'i', k, surface(s, r, SBX_RUNWAY), 2u + any(r, 25)); break;
        case 1:
            snprintf(line, sizeof line, "add %c %s -%u %u %.0f", any(r, 2) ? 'v' : 'i', k, any(r, 361), 2u + any(r, 30),
                     s->apt.field_ft + 700.0 + any(r, 80) * 100.0);
            break;
        default: snprintf(line, sizeof line, "add %c %s @%s", any(r, 2) ? 'v' : 'i', k, surface(s, r, SBX_PARKING)); break;
        }
        sbx_sim_command(s, 0, line, NULL, NULL);
        if (twin != NULL)
            sbx_sim_command(twin, 0, line, NULL, NULL);
    }
}

/* Saved and loaded: it has to go on as the one it was made from. */
static sbx_sim *twin_of(const sbx_sim *s)
{
    sbx_sim_config cfg;
    sbx_sim *b;
    buf text;
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    b = sbx_sim_new(&cfg);
    buf_init(&text, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &text), 0);
    if (sbx_sim_load(b, buf_slice(&text), err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "%s", err);
    T_ASSERT(b->st.paused);
    sbx_sim_set_paused(b, s->st.paused);
    buf_free(&text);
    return b;
}

/* The same session? */
static int alike(const sbx_sim *a, const sbx_sim *b, char *why, size_t cap)
{
    size_t i, k;
    buf x, y;
    int same;
    why[0] = '\0';
    if (a->st.n != b->st.n) {
        snprintf(why, cap, "%zu and %zu aircraft", a->st.n, b->st.n);
        return 0;
    }
    for (i = 0; i < a->st.n; i++) {
        const sbx_ac *p = &a->st.a[i].pub, *q = &b->st.a[i].pub;
        if (strcmp(p->status, q->status) != 0 || strcmp(p->todo, q->todo) != 0 || strcmp(p->on, q->on) != 0 ||
            strcmp(p->runway, q->runway) != 0 || strcmp(p->hold_short, q->hold_short) != 0 || p->flaps != q->flaps ||
            p->gear_down != q->gear_down || p->want_alt != q->want_alt || p->want_hdg != q->want_hdg || p->want_kt != q->want_kt) {
            snprintf(why, cap, "%s: \"%s\", %s; \"%s\", %s", p->callsign, p->status, p->todo, q->status, q->todo);
            return 0;
        }
    }
    buf_init(&x, 1u << 24);
    buf_init(&y, 1u << 24);
    sbx_sim_save(a, &x);
    sbx_sim_save(b, &y);
    same = slice_eq(buf_slice(&x), buf_slice(&y));
    if (!same) {
        for (i = 0; i < x.len && i < y.len && x.p[i] == y.p[i]; i++)
            ;
        for (k = i; k > 0 && x.p[k - 1u] != '\n'; k--)
            ;
        snprintf(why, cap, "%.40s: %.60s and %.60s", x.p + k, x.p + (i > 20u ? i - 20u : 0), y.p + (i > 20u ? i - 20u : 0));
    }
    buf_free(&x);
    buf_free(&y);
    return same;
}

/* Flies it for that long. Returns 0, or -1 when something was not right. */
static int fly(sbx_sim *s, rnd *r, tally *t, double minutes, unsigned keep, const char *what, uint64_t seed)
{
    static sbx_check k;
    int steps = (int)(minutes * 300.0), i;
    sbx_sim *twin = NULL;
    char why[300] = "";
    sbx_check_init(&k);
    sbx_sim_set_paused(s, 0);
    for (i = 0; i < steps; i++) {
        char line[SBX_LINE_MAX + 1];
        sbx_sim_step(s);
        sbx_check_step(&k, s);
        if (k.bad > 0)
            break;
        if (twin != NULL)
            sbx_sim_step(twin);
        if (i % 1000 == 999 && twin != NULL && !alike(s, twin, why, sizeof why)) {
            t_fail(__FILE__, __LINE__, "%s, seed %llu, at %.1f s, the loaded one is another: %s", what, (unsigned long long)seed,
                   s->st.ms / 1000.0, why);
            break;
        }
        if (i % 3000 == 999) { /* the next one */
            sbx_sim_free(twin);
            twin = twin_of(s);
        }
        if (sbx_sim_count(s) < keep && any(r, 50) == 0)
            add_some(s, twin, r, 1);
        if (sbx_sim_count(s) > 0 && any(r, 10 + 300 / (uint32_t)sbx_sim_count(s)) == 0) {
            ac *c = &s->st.a[any(r, (uint32_t)s->st.n)];
            command(s, r, c, line, sizeof line);
            t->commands++;
            snprintf(t->last[t->nlast++ % 8u], sizeof t->last[0], "%.1f %s %.80s", s->st.ms / 1000.0, c->pub.callsign, line);
            {
                uint32_t id = c->pub.id;
                if (sbx_sim_command(s, id, line, NULL, NULL) == 0) {
                    t->done++;
                    sbx_check_text(&k, s, id); /* before any step */
                }
                if (twin != NULL)
                    sbx_sim_command(twin, id, line, NULL, NULL);
            }
        }
    }
    sbx_sim_free(twin);
    t->landings += s->st.arrivals;
    t->takeoffs += s->st.departures;
    if (k.bad > 0 || why[0] != '\0') {
        unsigned j;
        if (k.bad > 0)
            t_fail(__FILE__, __LINE__, "%s, seed %llu, %s", what, (unsigned long long)seed, k.first);
        for (j = t->nlast < 8u ? 0 : t->nlast - 8u; j < t->nlast; j++)
            fprintf(stderr, "    %s\n", t->last[j % 8u]);
        return -1;
    }
    t_checks++;
    return 0;
}

/* A whole file, to be freed. */
static buf load_file(const char *file)
{
    FILE *f = fopen(file, "rb");
    char b[8192];
    size_t n;
    buf out;
    buf_init(&out, SBX_FILE_MAX);
    while (f != NULL && (n = fread(b, 1, sizeof b, f)) > 0)
        buf_put(&out, b, n);
    if (f != NULL)
        fclose(f);
    return out;
}

static sbx_sim *start(slice apt, uint64_t seed, tally *t)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    char err[200];
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = seed;
    cfg.say = heard;
    cfg.ud = t;
    s = sbx_sim_new(&cfg);
    if (s != NULL && sbx_sim_set_airport_file(s, apt, err, sizeof err) != 0) {
        t_fail(__FILE__, __LINE__, "%s", err);
        sbx_sim_free(s);
        return NULL;
    }
    return s;
}

static unsigned env(const char *name, unsigned otherwise)
{
    const char *v = getenv(name);
    int n;
    return v != NULL && slice_to_int(slice_cstr(v), 0, 1000000000, &n) == 0 ? (unsigned)n : otherwise;
}

static void one_seed(slice a, uint64_t seed, double minutes, const char *what, tally *t)
{
    rnd r;
    sbx_sim *s = start(a, seed, t);
    t->nlast = 0;
    if (s == NULL)
        return;
    r.x = seed * UINT64_C(0x9e3779b97f4a7c15) + 1u;
    if (any(&r, 4) == 0)
        sbx_sim_command(s, 0, "autodel off", NULL, NULL);
    if (any(&r, 8) == 0)
        sbx_sim_command(s, 0, "spacing off", NULL, NULL);
    add_some(s, NULL, &r, 12);
    fly(s, &r, t, minutes, 15, what, seed);
    sbx_sim_free(s);
}

/* ---- the corpus: real airports and scenarios, not in the repository ---------- */

static void corpus(const char *dir, int depth, double minutes, tally *t)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (d == NULL)
        return;
    while ((e = readdir(d)) != NULL) {
        char p[1024];
        size_t n = strlen(e->d_name);
        buf a;
        if (e->d_name[0] == '.')
            continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".apt") == 0) {
            unsigned i;
            a = load_file(p);
            for (i = 1; i <= env("SBX_FLY_SEEDS", 3); i++)
                one_seed(buf_slice(&a), i, minutes, e->d_name, t);
            buf_free(&a);
        } else if (depth < 6 && strchr(e->d_name, '.') == NULL)
            corpus(p, depth + 1, minutes, t);
    }
    closedir(d);
}

void suite_sbx_fly(void)
{
    buf a;
    tally t;
    unsigned seeds = env("SBX_FLY_SEEDS", 12), i, only = env("SBX_FLY_SEED", 0);
    double minutes = env("SBX_FLY_MINUTES", 60);
    const char *dir = getenv("OPENFSD_SWEATBOX_CORPUS");
    memset(&t, 0, sizeof t);
    T_CASE("random commands");
    a = load_file("tests/fixtures/sweatbox/EIDW.apt");
    if (only != 0)
        one_seed(buf_slice(&a), only, minutes, "EIDW.apt", &t);
    else if (dir == NULL)
        for (i = 1; i <= seeds; i++)
            one_seed(buf_slice(&a), i, minutes, "EIDW.apt", &t);
    buf_free(&a);
    if (dir != NULL)
        corpus(dir, 0, minutes, &t);
    if (dir != NULL || getenv("SBX_FLY_SEEDS") != NULL)
        fprintf(stderr, "sbx_fly: %u commands, %u done, %u landings, %u takeoffs, %u parked\n", t.commands, t.done, t.landings,
                t.takeoffs, t.parked);
    T_ASSERT(only != 0 || (t.landings > 20 && t.takeoffs > 20));
}
