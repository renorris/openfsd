/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD <-> v2 translation: the fixtures (both directions), every docs example
 * line, positions, resolver failures and malformed input. */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2_fixture.h"

#include "core/buf.h"
#include "proto/fsd.h"
#include "v2/fsdmap.h"
#include "v2/msg.h"

/* ---- resolvers ------------------------------------------------------------------ */

/* The fixture table, plus callsigns learned on first sight (for docs examples
 * whose callsigns the fixtures do not list). */
#define LEARN_MAX 128
static struct {
    char cs[16];
    uint64_t id;
} g_learn[LEARN_MAX];
static size_t g_nlearn;

static int learn_to_session(void *user, slice cs, uint64_t *out)
{
    size_t i;
    if (v2fx_to_session(user, cs, out) == 0)
        return 0;
    for (i = 0; i < g_nlearn; i++) {
        if (slice_eq_cstr(cs, g_learn[i].cs)) {
            *out = g_learn[i].id;
            return 0;
        }
    }
    if (!fsd_callsign_valid(cs) || g_nlearn >= LEARN_MAX || cs.n >= sizeof g_learn[0].cs)
        return -1;
    memcpy(g_learn[g_nlearn].cs, cs.p, cs.n);
    g_learn[g_nlearn].cs[cs.n] = '\0';
    g_learn[g_nlearn].id = 0x0003000000000000ull + g_nlearn + 1;
    *out = g_learn[g_nlearn++].id;
    return 0;
}

static int learn_to_callsign(void *user, uint64_t sid, char *out, size_t cap)
{
    size_t i, n;
    int r = v2fx_to_callsign(user, sid, out, cap);
    if (r >= 0)
        return r;
    for (i = 0; i < g_nlearn; i++) {
        if (g_learn[i].id == sid) {
            n = strlen(g_learn[i].cs);
            if (n > cap)
                return -1;
            memcpy(out, g_learn[i].cs, n);
            return (int)n;
        }
    }
    return -1;
}

static v2_resolver fixture_resolver(const char *self)
{
    v2_resolver r;
    memset(&r, 0, sizeof r);
    r.to_session = v2fx_to_session;
    r.to_callsign = v2fx_to_callsign;
    r.self = self && *self ? v2fx_session(self) : 0;
    return r;
}

static v2_resolver learning_resolver(slice self)
{
    v2_resolver r;
    memset(&r, 0, sizeof r);
    r.to_session = learn_to_session;
    r.to_callsign = learn_to_callsign;
    if (self.n && learn_to_session(NULL, self, &r.self) != 0)
        r.self = 0;
    return r;
}

/* ---- shared state ----------------------------------------------------------------- */

static v2_fsdmap g_map;
static v2_fsd_result g_res;

typedef struct {
    buf scratch, out, enc;
    int both, to_fsd, no_fsd;
} fx_state;

/* Expect `line` + CRLF in b. */
static void expect_line(const char *where, const buf *b, const char *line, size_t n)
{
    if (b->len != n + 2 || memcmp(b->p, line, n) != 0 || memcmp(b->p + n, "\r\n", 2) != 0)
        t_fail(__FILE__, __LINE__, "%s: rendered \"%.*s\", want \"%.*s\"", where, (int)b->len, b->p, (int)n, line);
}

static void check_fixture(const v2_fixture *fx, void *user)
{
    fx_state *st = user;
    v2_resolver r = fixture_resolver(fx->self);
    v2_msg m;
    int rc;
    const char *want;
    size_t want_n;
    t_current = fx->name;
    if (fx->dir[0] == '\0')
        return;
    v2_fsdmap_init(&g_map, &r, &st->scratch);
    g_map.di_challenge = slice_cstr(fx->di);

    /* FSD -> v2 */
    if (strcmp(fx->dir, "both") == 0) {
        st->both++;
        T_ASSERT(fx->has_fsd);
        rc = v2_fsd_to_v2(&g_map, slice_make(fx->fsd, fx->fsd_n), &g_res);
        if (rc != V2_FSD_MSG) {
            t_fail(__FILE__, __LINE__, "%s/%s: to_v2 %s", fx->file, fx->name, v2_fsd_result_name(rc));
        } else {
            buf_reset(&st->enc);
            T_EQ_INT(v2_msg_encode(&st->enc, &g_res.msg), 0);
            if (st->enc.len != fx->hex_n || memcmp(st->enc.p, fx->hex, fx->hex_n) != 0) {
                char hex[3 * 512 + 1];
                size_t k;
                for (k = 0; k < st->enc.len && k < 512; k++)
                    snprintf(hex + 3 * k, 4, "%02x ", (unsigned char)st->enc.p[k]);
                hex[3 * k] = '\0';
                t_fail(__FILE__, __LINE__, "%s/%s: to_v2 gave %s (%s)", fx->file, fx->name,
                       v2_msg_name(g_res.msg.type) ? v2_msg_name(g_res.msg.type) : "?", hex);
            }
        }
    } else if (strcmp(fx->dir, "to-fsd") == 0) {
        st->to_fsd++;
    } else if (strcmp(fx->dir, "no-fsd") == 0) {
        st->no_fsd++;
    } else {
        t_fail(__FILE__, __LINE__, "%s/%s: unknown dir %s", fx->file, fx->name, fx->dir);
        return;
    }

    /* v2 -> FSD */
    T_EQ_INT(v2_msg_decode(slice_make((const char *)fx->hex, fx->hex_n), &m), 0);
    buf_reset(&st->out);
    buf_puts(&st->out, "keep");
    rc = v2_fsd_from_v2(&g_map, &m, &st->out);
    if (strcmp(fx->dir, "no-fsd") == 0) {
        T_EQ_INT(rc, 0);
        T_EQ_INT(st->out.len, 4);
        return;
    }
    if (rc != 1) {
        t_fail(__FILE__, __LINE__, "%s/%s: from_v2 %d", fx->file, fx->name, rc);
        return;
    }
    T_EQ_MEM(st->out.p, 4, "keep");
    want = fx->has_fsd_out ? fx->fsd_out : fx->fsd;
    want_n = fx->has_fsd_out ? fx->fsd_out_n : fx->fsd_n;
    {
        buf tail;
        tail = st->out;
        tail.p += 4;
        tail.len -= 4;
        expect_line(fx->name, &tail, want, want_n);
    }
}

static void test_fixtures(void)
{
    fx_state st;
    int n;
    T_CASE("v2 fsdmap fixtures");
    memset(&st, 0, sizeof st);
    buf_init(&st.scratch, FSD_MAX_LINE + 2);
    buf_init(&st.out, 2 * FSD_MAX_LINE);
    buf_init(&st.enc, V2_MSG_MAX);
    n = v2fx_each(check_fixture, &st);
    t_current = "v2 fsdmap fixtures";
    T_ASSERT(n > 100);
    T_ASSERT(st.both >= 90);
    T_ASSERT(st.to_fsd >= 8);
    T_EQ_INT(st.no_fsd, 1);
    buf_free(&st.scratch);
    buf_free(&st.out);
    buf_free(&st.enc);
}

/* ---- every docs example ---------------------------------------------------------- */

/* Types whose v2 form is canonical (normalized) rather than byte-verified. */
static int canonical(fsd_type t)
{
    switch (t) {
    case FSD_ADD_ATC: case FSD_ADD_PILOT: case FSD_DELETE_ATC: case FSD_DELETE_PILOT: case FSD_CLIENT_IDENT:
    case FSD_SERVER_IDENT: case FSD_KILL: case FSD_SECONDARY_VIS: return 1;
    default: return 0;
    }
}

static void test_docs_examples(void)
{
    static char linebuf[8192];
    FILE *fp;
    buf scratch, out;
    int lines = 0, msgs = 0, pos = 0, local = 0, tunnelled = 0, modelled = 0;
    T_CASE("v2 fsdmap docs examples");
    fp = fopen("tests/fixtures/packets/docs-examples.tsv", "rb");
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    buf_init(&scratch, FSD_MAX_LINE + 2);
    buf_init(&out, 2 * FSD_MAX_LINE);
    while (fgets(linebuf, sizeof linebuf, fp) != NULL) {
        slice rest = slice_cstr(linebuf), raw, src;
        const char *t1, *t2, *t3;
        v2_resolver r;
        v2_msg m;
        int rc;
        if (rest.n && rest.p[rest.n - 1] == '\n')
            rest.n--;
        if (rest.n == 0 || rest.p[0] == '#')
            continue;
        t1 = memchr(rest.p, '\t', rest.n);
        t2 = t1 ? memchr(t1 + 1, '\t', rest.n - (size_t)(t1 + 1 - rest.p)) : NULL;
        t3 = t2 ? memchr(t2 + 1, '\t', rest.n - (size_t)(t2 + 1 - rest.p)) : NULL;
        if (t3 == NULL) {
            t_fail(__FILE__, __LINE__, "bad docs-examples line");
            continue;
        }
        src = slice_make(t2 + 1, (size_t)(t3 - t2 - 1));
        raw = slice_make(t3 + 1, rest.n - (size_t)(t3 + 1 - rest.p));
        lines++;
        /* the sender is "self", as for an adapter reading its client */
        r = learning_resolver(fsd_callsign_valid(src) ? src : slice_make("", 0));
        v2_fsdmap_init(&g_map, &r, &scratch);
        g_map.di_challenge = slice_cstr("76617473696d");
        rc = v2_fsd_to_v2(&g_map, raw, &g_res);
        if (rc == V2_FSD_POSITION) {
            pos++;
            buf_reset(&out);
            T_EQ_INT(v2_fsd_put_position(&out, g_res.callsign, &g_res.pos), 0);
            /* numerically the same: re-parse gives the same struct */
            {
                v2_fsd_position p1 = g_res.pos;
                slice again = slice_make(out.p, out.len - 2);
                T_EQ_INT(v2_fsd_to_v2(&g_map, again, &g_res), V2_FSD_POSITION);
                T_ASSERT(memcmp(&p1, &g_res.pos, sizeof p1) == 0 || p1.kind == V2_POS_PILOT);
            }
            continue;
        }
        if (rc == V2_FSD_LOCAL) {
            local++;
            continue;
        }
        if (rc != V2_FSD_MSG) {
            t_fail(__FILE__, __LINE__, "docs example %.*s: %s", (int)raw.n, raw.p, v2_fsd_result_name(rc));
            continue;
        }
        msgs++;
        if (g_res.msg.type == V2_MSG_TUNNEL)
            tunnelled++;
        else
            modelled++;
        /* survives the wire */
        buf_reset(&out);
        T_EQ_INT(v2_msg_encode(&out, &g_res.msg), 0);
        {
            static char enc[V2_MSG_MAX];
            size_t en = out.len;
            memcpy(enc, out.p, en);
            T_EQ_INT(v2_msg_decode(slice_make(enc, en), &m), 0);
            buf_reset(&out);
            rc = v2_fsd_from_v2(&g_map, &m, &out);
            if (canonical(g_res.fsd)) {
                T_ASSERT(rc == 1 || rc == 0);
                continue;
            }
            T_EQ_INT(rc, 1);
            if (rc == 1)
                expect_line("docs example", &out, raw.p, raw.n);
        }
    }
    fclose(fp);
    t_current = "v2 fsdmap docs examples";
    T_EQ_INT(lines, 110);
    T_EQ_INT(pos, 5);
    T_EQ_INT(local, 2);
    T_EQ_INT(msgs, lines - pos - local);
    /* most lines are modelled; the tunnel carries the rest */
    T_ASSERT(modelled >= 80);
    T_ASSERT(tunnelled >= 10);
    buf_free(&scratch);
    buf_free(&out);
}

/* ---- positions -------------------------------------------------------------------- */

static int to_v2(const char *self, const char *line)
{
    static buf scratch;
    static int init;
    v2_resolver r = fixture_resolver(self);
    if (!init) {
        buf_init(&scratch, FSD_MAX_LINE + 2);
        init = 1;
    }
    v2_fsdmap_init(&g_map, &r, &scratch);
    return v2_fsd_to_v2(&g_map, slice_cstr(line), &g_res);
}

static void test_positions(void)
{
    v2_fsd_position p;
    buf b;
    T_CASE("v2 fsdmap positions");
    buf_init(&b, 1024);

    T_EQ_INT(to_v2(NULL, "@S:GTI8197:2000:1:53.42730:-6.24410:242:0:4290776072:359"), V2_FSD_POSITION);
    p = g_res.pos;
    T_EQ_SLICE(g_res.callsign, "GTI8197");
    T_EQ_INT(g_res.fsd, FSD_PILOT_POSITION);
    T_EQ_INT(p.kind, V2_POS_PILOT);
    T_EQ_INT(p.xpdr_mode, 'S');
    T_EQ_INT(p.squawk, 02000);
    T_EQ_INT(p.rating, 1);
    T_EQ_INT(p.lat_e7, 534273000);
    T_EQ_INT(p.lon_e7, -62441000);
    T_EQ_INT(p.alt_ft_e2, 24200);
    T_EQ_INT(p.groundspeed_kt, 0);
    T_ASSERT(p.pbh == 4290776072u);
    T_EQ_INT(p.flags, V2_POS_HAS_PDELTA);
    T_EQ_INT(p.pdelta_ft, 359);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("GTI8197"), &p), 0);
    T_EQ_MEM(b.p, b.len, "@S:GTI8197:2000:1:53.4273000:-6.2441000:242:0:4290776072:359\r\n");

    T_EQ_INT(to_v2(NULL, "^DAL1151:53.4209815:-6.2869431:250.81:8.10:12582828:0.0015:0.0001:0.0005:0.0001:0.0000:"
                         "-0.0029:-0.40"), V2_FSD_POSITION);
    p = g_res.pos;
    T_EQ_INT(p.kind, V2_POS_FAST);
    T_EQ_INT(p.lat_e7, 534209815);
    T_EQ_INT(p.lon_e7, -62869431);
    T_EQ_INT(p.alt_ft_e2, 25081);
    T_EQ_INT(p.agl_ft_e2, 810);
    T_EQ_INT(p.pbh, 12582828);
    T_EQ_INT(p.vel_e4[0], 15);
    T_EQ_INT(p.vel_e4[1], 1);
    T_EQ_INT(p.vel_e4[2], 5);
    T_EQ_INT(p.rot_e4[0], 1);
    T_EQ_INT(p.rot_e4[1], 0);
    T_EQ_INT(p.rot_e4[2], -29);
    T_EQ_INT(p.flags, V2_POS_HAS_NOSE_GEAR);
    T_EQ_INT(p.nose_gear_e2, -40);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("DAL1151"), &p), 0);
    T_EQ_MEM(b.p, b.len,
             "^DAL1151:53.4209815:-6.2869431:250.81:8.10:12582828:0.0015:0.0001:0.0005:0.0001:0.0000:-0.0029:-0.40\r\n");

    T_EQ_INT(to_v2(NULL, "#SLPRM4211:53.6912070:-5.6531940:26684.57:26961.66:4269806144:196.8918:-1.4936:174.1947:"
                         "-0.0000:-0.0000:-0.0001:-2.11"), V2_FSD_POSITION);
    p = g_res.pos;
    T_EQ_INT(p.kind, V2_POS_SLOW);
    T_EQ_INT(p.vel_e4[0], 1968918);
    T_EQ_INT(p.vel_e4[1], -14936);
    T_EQ_INT(p.rot_e4[0], 0); /* -0.0000 */
    T_EQ_INT(p.rot_e4[2], -1);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("PRM4211"), &p), 0);
    T_EQ_MEM(b.p, b.len, "#SLPRM4211:53.6912070:-5.6531940:26684.57:26961.66:4269806144:196.8918:-1.4936:174.1947:"
                         "0.0000:0.0000:-0.0001:-2.11\r\n");

    T_EQ_INT(to_v2(NULL, "#STDAL2119:53.4251400:-6.2504600:242.56:-0.03:29360076:0.00"), V2_FSD_POSITION);
    p = g_res.pos;
    T_EQ_INT(p.kind, V2_POS_STOPPED);
    T_EQ_INT(p.agl_ft_e2, -3);
    T_EQ_INT(p.flags, V2_POS_HAS_NOSE_GEAR);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("DAL2119"), &p), 0);
    T_EQ_MEM(b.p, b.len, "#STDAL2119:53.4251400:-6.2504600:242.56:-0.03:29360076:0.00\r\n");
    /* without the nose gear field */
    T_EQ_INT(to_v2(NULL, "#STDAL2119:53.4251400:-6.2504600:242.56:-0.03:29360076"), V2_FSD_POSITION);
    T_EQ_INT(g_res.pos.flags, 0);

    T_EQ_INT(to_v2(NULL, "%EIDW_P_APP:28550:5:150:4:53.42140:-6.27000:0"), V2_FSD_POSITION);
    p = g_res.pos;
    T_EQ_INT(p.kind, V2_POS_ATC);
    T_EQ_INT(p.nfreq, 1);
    T_EQ_INT(p.freq_khz[0], 128550);
    T_EQ_INT(p.facility, 5);
    T_EQ_INT(p.vis_range_nm, 150);
    T_EQ_INT(p.rating, 4);
    T_EQ_INT(p.flags, V2_POS_HAS_ELEVATION);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("EIDW_P_APP"), &p), 0);
    T_EQ_MEM(b.p, b.len, "%EIDW_P_APP:28550:5:150:4:53.4214000:-6.2700000:0\r\n");
    /* multiple frequencies, the "none" frequency, huge range clamped */
    T_EQ_INT(to_v2(NULL, "%EIDW_APP:24500&99998:5:99999999:4:53.4:-6.3"), V2_FSD_POSITION);
    T_EQ_INT(g_res.pos.nfreq, 2);
    T_EQ_INT(g_res.pos.freq_khz[1], 199998);
    T_EQ_INT(g_res.pos.vis_range_nm, 65535);
    T_EQ_INT(g_res.pos.flags, 0);

    /* rounding: extra digits round half away from zero */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40.123456749:-73.123456750:1000:120:0"), V2_FSD_POSITION);
    T_EQ_INT(g_res.pos.lat_e7, 401234567);
    T_EQ_INT(g_res.pos.lon_e7, -731234568);
    T_EQ_INT(g_res.pos.flags, 0);
    /* altitude with decimals (some clients) keeps them in alt_ft_e2; @ renders whole feet */
    T_EQ_INT(to_v2(NULL, "@Y:N7938C:7777:1:40:-73:1000.5:120:0"), V2_FSD_POSITION);
    T_EQ_INT(g_res.pos.alt_ft_e2, 100050);
    T_EQ_INT(g_res.pos.squawk, 07777);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("N7938C"), &g_res.pos), 0);
    T_EQ_MEM(b.p, b.len, "@Y:N7938C:7777:1:40.0000000:-73.0000000:1001:120:0\r\n");

    /* malformed positions */
    T_EQ_INT(to_v2(NULL, "@X:N7938C:1200:1:40:-73:1000:120:0"), V2_FSD_MALFORMED);   /* mode */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1280:1:40:-73:1000:120:0"), V2_FSD_MALFORMED);   /* not octal */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:91:-73:1000:120:0"), V2_FSD_MALFORMED);   /* lat */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40:-181:1000:120:0"), V2_FSD_MALFORMED);  /* lon */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40:-73:1000:120"), V2_FSD_MALFORMED);     /* short */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40:-73:1e3:120:0"), V2_FSD_MALFORMED);    /* exponent */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:nan:-73:1000:120:0"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "@N:n7938c:1200:1:40:-73:1000:120:0"), V2_FSD_MALFORMED);   /* callsign */
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40:-73:1000:120:99999999999"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:99999999999999.9999999:-73:1000:120:0"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:40.:-73:1000:120:0"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:.5:-73:1000:120:0"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "@N:N7938C:1200:1:+40.5:-73:1000:120:0"), V2_FSD_POSITION);
    T_EQ_INT(g_res.pos.lat_e7, 405000000);
    T_EQ_INT(to_v2(NULL, "^DAL1151:40.6:-73.7:16.81:8.10:12582828:0.0015:0.0001:0.0005:0.0001:0.0000"),
             V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "%EIDW_P_APP:28550:7:150:4:53.42140:-6.27000"), V2_FSD_MALFORMED); /* facility */
    T_EQ_INT(to_v2(NULL, "%EIDW_P_APP:128550:5:150:4:53.42140:-6.27000"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "%EIDW_P_APP:28550:5:-1:4:53.42140:-6.27000"), V2_FSD_MALFORMED);

    /* put_position refuses what FSD cannot carry */
    memset(&p, 0, sizeof p);
    buf_reset(&b);
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("N7938C"), &p), V2_FSD_MALFORMED);
    p.kind = V2_POS_PILOT;
    p.xpdr_mode = 'N';
    p.squawk = 010000;
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("N7938C"), &p), V2_FSD_MALFORMED);
    p.kind = V2_POS_ATC;
    p.nfreq = 1;
    p.freq_khz[0] = 99999;
    T_EQ_INT(v2_fsd_put_position(&b, slice_cstr("N7938C"), &p), V2_FSD_MALFORMED);
    T_EQ_INT(b.len, 0);
    buf_free(&b);
    {
        buf small;
        buf_init(&small, 10);
        p.freq_khz[0] = 122800;
        T_EQ_INT(v2_fsd_put_position(&small, slice_cstr("N7938C"), &p), V2_FSD_NOSPACE);
        T_EQ_INT(small.len, 0);
        buf_free(&small);
    }
}

/* ---- classification and errors --------------------------------------------------- */

static void test_local_and_errors(void)
{
    static char longline[FSD_MAX_LINE + 2];
    T_CASE("v2 fsdmap local and errors");
    T_EQ_INT(to_v2("N7938C", "$ZCN7938C:SERVER:0123456789abcdef"), V2_FSD_LOCAL);
    T_EQ_INT(to_v2("N7938C", "$ZRSERVER:N7938C:4d87482917dc9c2395bd2df151835734"), V2_FSD_LOCAL);
    T_EQ_INT(to_v2("N7938C", "$SFN7938C:SERVER:1"), V2_FSD_LOCAL);
    T_EQ_INT(to_v2("N7938C", "$XXSERVER:N7938C:other.example:6809"), V2_FSD_LOCAL);
    T_EQ_INT(to_v2("N7938C", "$PIN7938C:SERVER:1736029820"), V2_FSD_LOCAL);
    T_EQ_INT(to_v2("N7938C", "$POSERVER:N7938C:1736029820"), V2_FSD_MSG); /* to a client: tunnelled */
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(to_v2("N7938C", "$PON7938C:SERVER:1736029820"), V2_FSD_LOCAL);

    T_EQ_INT(to_v2("N7938C", ""), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:N172SP:a\rb"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:N172SP:a\nb"), V2_FSD_MALFORMED);
    {
        v2_resolver r = fixture_resolver("N7938C");
        v2_fsdmap_init(&g_map, &r, NULL);
        T_EQ_INT(v2_fsd_to_v2(&g_map, slice_make("#TMN7938C:N172SP:a\0b", 20), &g_res), V2_FSD_MALFORMED);
        /* one trailing NUL is tolerated */
        T_EQ_INT(v2_fsd_to_v2(&g_map, slice_make("#TMN7938C:N172SP:ab\0", 20), &g_res), V2_FSD_MSG);
        T_EQ_SLICE(g_res.msg.u.text.text, "ab");
    }
    memset(longline, 'x', sizeof longline);
    memcpy(longline, "#TMN7938C:N172SP:", 17);
    longline[FSD_MAX_LINE + 1] = '\0';
    T_EQ_INT(to_v2("N7938C", longline), V2_FSD_MALFORMED);
    longline[FSD_MAX_LINE] = '\0';
    T_EQ_INT(to_v2("N7938C", longline), V2_FSD_MSG);
    /* 4079 bytes of text exceed nothing in TEXT (4096) */
    T_EQ_INT(g_res.msg.type, V2_MSG_TEXT);

    /* unresolved recipients, sources and subjects */
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:NOBODY:hello"), V2_FSD_UNRESOLVED);
    T_EQ_SLICE(g_res.callsign, "NOBODY");
    /* an unknown aircraft inside a payload is not an error: the line is tunnelled */
    T_EQ_INT(to_v2("N7938C", "$HOEIDW_APP:EISN_E_CTR:NOBODY"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(g_res.msg.u.tunnel.flags, V2_TUNNEL_HEADER | V2_TUNNEL_HAS_BODY);
    T_EQ_SLICE(g_res.msg.u.tunnel.body, "NOBODY");
    /* a recipient that is not a callsign at all is not "unresolved": raw tunnel */
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:nobody:hi"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(g_res.msg.u.tunnel.flags, V2_TUNNEL_HAS_BODY);
    T_EQ_INT(to_v2("N7938C", "$!!ABC_SUP:NOBODY:bye"), V2_FSD_UNRESOLVED);
    T_EQ_SLICE(g_res.callsign, "NOBODY");
    T_EQ_INT(to_v2("N7938C", "$CQEIDW_GND:SERVER:FP:NOBODY"), V2_FSD_UNRESOLVED);
    T_EQ_SLICE(g_res.callsign, "NOBODY");
    /* an unknown $ER parameter is just a parameter */
    T_EQ_INT(to_v2("EIDW_GND", "$ERserver:EIDW_GND:008:NOBODY:No flightplan"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_ERROR);
    T_EQ_INT(g_res.msg.u.error.subject, 0);
    T_EQ_SLICE(g_res.msg.u.error.param, "NOBODY");

    /* canonical types that cannot be normalized are malformed */
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:abc:pw:1:101:2:John"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:100000:pw:1:101"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "#APn7938c:SERVER:100000:pw:1:101:2:John"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "#AARN_OBS:SERVER:John:100000:pw:256:100"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "$IDN172SP:SERVER:88e4x:vPilot:3:8:123456:x"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "$IDN172SP:SERVER:88e4:vPilot:3:8:123456"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "'EIDW_APP:16:53.4:-6.3"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "'EIDW_APP:1:53.4"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "$!!ABC_SUP"), V2_FSD_MALFORMED);
    T_EQ_INT(to_v2(NULL, "$DISERVER:CLIENT"), V2_FSD_MALFORMED);

    /* the password and token forms of #AP */
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:100000:a.b.c:1:101:2:John Doe"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.u.login.auth, V2_AUTH_TOKEN);
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:100000:a.b:1:101:2:John Doe"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.u.login.auth, V2_AUTH_PASSWORD);
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:100000:a.b.c=:1:101:2:John Doe"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.u.login.auth, V2_AUTH_PASSWORD);
    /* a real name with colons is kept, colons and all (FSD clients send it as the rest) */
    T_EQ_INT(to_v2(NULL, "#APN7938C:SERVER:100000:pw:1:101:2:John: Doe EIDW"), V2_FSD_MSG);
    T_EQ_SLICE(g_res.msg.u.login.real_name, "John: Doe EIDW");
}

/* Lines a modelled mapper cannot reproduce byte for byte go to the tunnel. */
static void test_tunnel_fallback(void)
{
    buf out;
    v2_resolver r;
    T_CASE("v2 fsdmap tunnel fallback");
    buf_init(&out, 2 * FSD_MAX_LINE);

    /* 'SERVER' (upper case) as an $ER source renders as 'server' in both the
     * modelled and the header-tunnel form: raw tunnel */
    T_EQ_INT(to_v2("EIDW_GND", "$ERSERVER:EIDW_GND:008:JBU325:No flightplan"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(g_res.msg.u.tunnel.flags, V2_TUNNEL_HAS_BODY);
    T_EQ_INT(g_res.msg.u.tunnel.tag.n, 0);
    T_EQ_SLICE(g_res.msg.u.tunnel.body, "$ERSERVER:EIDW_GND:008:JBU325:No flightplan");
    T_ASSERT(g_res.msg.u.tunnel.from == v2fx_session("EIDW_GND"));
    T_EQ_INT(g_res.msg.u.tunnel.to.kind, V2_DEST_SERVER);
    /* a header-mode tunnel: #WX has no model */
    T_EQ_INT(to_v2("AAL365", "#WXAAL365:SERVER:EIDW"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.u.tunnel.flags, V2_TUNNEL_HEADER | V2_TUNNEL_HAS_BODY);
    T_EQ_SLICE(g_res.msg.u.tunnel.tag, "#WX");
    T_EQ_SLICE(g_res.msg.u.tunnel.body, "EIDW");
    /* a non-octal IPC stays a query; a non-canonical frequency list is tunnelled */
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:@22800&@22800:dup"), V2_FSD_MSG);
    T_ASSERT(g_res.msg.type == V2_MSG_TEXT || g_res.msg.type == V2_MSG_TUNNEL);
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:@022800:lead"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:@122800:six"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    /* text with a control character cannot be v2 TEXT */
    T_EQ_INT(to_v2("N7938C", "#TMN7938C:N172SP:bell\x07"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_SLICE(g_res.msg.u.tunnel.body, "bell\x07");
    /* the tunnelled line renders back byte for byte */
    r = fixture_resolver("N7938C");
    v2_fsdmap_init(&g_map, &r, NULL);
    T_EQ_INT(v2_fsd_from_v2(&g_map, &g_res.msg, &out), 1);
    T_EQ_MEM(out.p, out.len, "#TMN7938C:N172SP:bell\x07\r\n");
    /* to a pseudo address: raw mode */
    T_EQ_INT(to_v2("JBU325", "$CQJBU325:CLIENT:XYZ"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TUNNEL);
    T_EQ_INT(g_res.msg.u.tunnel.flags, V2_TUNNEL_HAS_BODY);
    T_EQ_INT(g_res.msg.u.tunnel.from, v2fx_session("JBU325"));
    /* a sender that is not this client's callsign still maps (the server checks it) */
    T_EQ_INT(to_v2("JBU325", "#TMN7938C:JBU325:hi"), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_TEXT);
    T_ASSERT(g_res.msg.u.text.from == v2fx_session("N7938C"));
    /* verification off: the mapper's result is used as is */
    v2_fsdmap_init(&g_map, &r, NULL);
    T_EQ_INT(v2_fsd_to_v2(&g_map, slice_cstr("$ERSERVER:EIDW_GND:008:JBU325:No flightplan"), &g_res), V2_FSD_MSG);
    T_EQ_INT(g_res.msg.type, V2_MSG_ERROR);
    buf_free(&out);
}

/* ---- v2 -> FSD specifics ----------------------------------------------------------- */

static void test_render(void)
{
    v2_resolver r = fixture_resolver("N7938C");
    v2_msg m;
    buf out;
    T_CASE("v2 fsdmap render");
    buf_init(&out, 2 * FSD_MAX_LINE);
    v2_fsdmap_init(&g_map, &r, NULL);

    /* UTF-8 beyond Latin-1 becomes '?' */
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = v2fx_session("N172SP");
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = v2fx_session("N7938C");
    m.u.text.text = slice_cstr("5 \xe2\x82\xac caf\xc3\xa9 \xf0\x9f\x98\x80!");
    T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
    T_EQ_MEM(out.p, out.len, "#TMN172SP:N7938C:5 ? caf\xe9 ?!\r\n");

    /* a session with no callsign */
    buf_reset(&out);
    buf_puts(&out, "x");
    m.u.text.to.session = 0x00FF000000000001ull;
    T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), V2_FSD_UNRESOLVED);
    T_EQ_INT(out.len, 1);

    /* no room */
    {
        buf small;
        buf_init(&small, 8);
        m.u.text.to.session = v2fx_session("N7938C");
        T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &small), V2_FSD_NOSPACE);
        T_EQ_INT(small.len, 0);
        buf_free(&small);
    }

    /* messages with no FSD form */
    {
        static const uint32_t none[] = {V2_MSG_RESUME_TOKEN, V2_MSG_EDGE_LIST, V2_MSG_LABEL_SET, V2_MSG_LANGUAGE, V2_MSG_SERVER_AWAY,
                                        V2_MSG_LABEL_SEARCH, V2_MSG_LABEL_RESULT, V2_MSG_SESSION_NAME,
                                        V2_MSG_PRESSURE_DELTA, V2_MSG_GROUND, V2_MSG_ATC_CONFIG,
                                        V2_MSG_SECTOR_CLAIM, V2_MSG_SECTOR_RELEASE, V2_MSG_SECTOR_RESULT,
                                        V2_MSG_DEVICE_KEY_REGISTER, V2_MSG_DEVICE_KEY_RESULT,
                                        V2_MSG_P2P_PREFS, V2_MSG_PEER_TICKET_REQUEST, V2_MSG_PEER_TICKET,
                                        V2_MSG_PEER_TICKET_REVOKE, V2_MSG_RENDEZVOUS,
                                        V2_MSG_RADIO_SET, V2_MSG_SITE_SET, V2_MSG_VOICE_STATE,
                                        V2_MSG_VOICE_TALK, V2_MSG_VOICE_MUTE, V2_MSG_LOOP_PUT,
                                        V2_MSG_LOOP_DROP, 0x67, V2_MSG_SWEATBOX_COMMAND,
                                        V2_MSG_SWEATBOX_REPLY, V2_MSG_SWEATBOX_FILE, V2_MSG_SWEATBOX_STATE, 0x74};
        size_t i;
        for (i = 0; i < sizeof none / sizeof none[0]; i++) {
            v2_msg_init(&m, none[i]);
            buf_reset(&out);
            T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 0);
            T_EQ_INT(out.len, 0);
        }
    }

    /* text from the server and to every dest kind */
    {
        static const struct {
            uint8_t kind;
            const char *want;
        } kinds[] = {{V2_DEST_SERVER, "#TMserver:SERVER:x\r\n"},
                     {V2_DEST_ALL, "#TMserver:*:x\r\n"},
                     {V2_DEST_SUPERVISORS, "#TMserver:*S:x\r\n"},
                     {V2_DEST_ALL_ATC, "#TMserver:*A:x\r\n"},
                     {V2_DEST_ALL_PILOTS, "#TMserver:*P:x\r\n"},
                     {V2_DEST_ATC_CHAT, "#TMserver:@49999:x\r\n"},
                     {V2_DEST_ATC_NEARBY, "#TMserver:@94835:x\r\n"},
                     {V2_DEST_NEARBY, "#TMserver:@94836:x\r\n"}};
        size_t i;
        v2_msg_init(&m, V2_MSG_TEXT);
        m.u.text.text = slice_cstr("x");
        for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
            m.u.text.to.kind = kinds[i].kind;
            buf_reset(&out);
            T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
            T_EQ_MEM(out.p, out.len, kinds[i].want);
        }
        /* frequencies outside 100.000-199.999 MHz cannot be rendered */
        m.u.text.to.kind = V2_DEST_FREQUENCY;
        m.u.text.to.nfreq = 1;
        m.u.text.to.freq_khz[0] = 99999;
        buf_reset(&out);
        T_ASSERT(v2_fsd_from_v2(&g_map, &m, &out) < 0);
        T_EQ_INT(out.len, 0);
    }

    /* ERROR: every v2-only code renders as an FSD code */
    {
        static const struct {
            uint8_t code;
            const char *want;
        } codes[] = {{V2_EC_RATE_LIMITED, "012"}, {V2_EC_UNKNOWN_MESSAGE, "004"}, {V2_EC_TOO_LARGE, "004"},
                     {V2_EC_AMBIGUOUS_LABEL, "007"}, {V2_EC_SECTOR_TAKEN, "014"}, {V2_EC_UNAVAILABLE, "012"},
                     {V2_EC_RESUME_EXPIRED, "006"}, {V2_EC_TICKET_INVALID, "004"},
                     {V2_EC_P2P_REFUSED, "004"}, {V2_EC_INTERNAL, "012"}, {V2_EC_AUTH_TIMEOUT, "017"}};
        size_t i;
        char want[64];
        for (i = 0; i < sizeof codes / sizeof codes[0]; i++) {
            v2_msg_init(&m, V2_MSG_ERROR);
            m.u.error.code = codes[i].code;
            m.u.error.message = slice_cstr("m");
            buf_reset(&out);
            T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
            snprintf(want, sizeof want, "$ERserver:N7938C:%s::m\r\n", codes[i].want);
            T_EQ_MEM(out.p, out.len, want);
        }
    }

    /* a v2 message too long for one FSD line has no FSD form */
    {
        static char big[4096];
        memset(big, 'x', sizeof big);
        v2_msg_init(&m, V2_MSG_TEXT);
        m.u.text.from = v2fx_session("N172SP");
        m.u.text.to.kind = V2_DEST_ALL;
        m.u.text.text = slice_make(big, sizeof big);
        buf_reset(&out);
        T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), V2_FSD_MALFORMED);
        T_EQ_INT(out.len, 0);
        m.u.text.text = slice_make(big, FSD_MAX_LINE - 12); /* "#TMN172SP:*:" is 12 */
        T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
        T_EQ_INT(out.len, FSD_MAX_LINE + 2);
        m.u.text.text = slice_make(big, FSD_MAX_LINE - 11);
        buf_reset(&out);
        T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), V2_FSD_MALFORMED);
    }

    /* KILL with no reason, handle unbind of an ATC */
    v2_msg_init(&m, V2_MSG_KILL);
    m.u.kill.from = v2fx_session("ABC_SUP");
    m.u.kill.target = v2fx_session("N7938C");
    buf_reset(&out);
    T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
    T_EQ_MEM(out.p, out.len, "$!!ABC_SUP:N7938C\r\n");
    v2_msg_init(&m, V2_MSG_HANDLE_UNBIND);
    m.u.unbind.session = v2fx_session("EIDW_TWR");
    m.u.unbind.kind = V2_ROLE_ATC;
    m.u.unbind.handle = 1;
    m.u.unbind.reason = V2_UNBIND_OUT_OF_VIEW;
    buf_reset(&out);
    T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
    T_EQ_MEM(out.p, out.len, "#DAEIDW_TWR:0\r\n");
    /* HANDLE_BIND falls back to the label when the resolver has no alias */
    v2_msg_init(&m, V2_MSG_HANDLE_BIND);
    m.u.bind.session = 0x00FF000000000002ull;
    m.u.bind.kind = V2_ROLE_PILOT;
    m.u.bind.label = slice_cstr("BAW123");
    m.u.bind.handle = 9;
    buf_reset(&out);
    T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
    T_EQ_MEM(out.p, out.len, "#APBAW123:SERVER:0::0:101:0:\r\n");
    /* CLIENT_INFO needs a callsign for this client */
    {
        v2_resolver none = fixture_resolver(NULL);
        v2_fsdmap_init(&g_map, &none, NULL);
        v2_msg_init(&m, V2_MSG_CLIENT_INFO);
        buf_reset(&out);
        T_ASSERT(v2_fsd_from_v2(&g_map, &m, &out) < 0);
        T_EQ_INT(out.len, 0);
        /* SERVER_NOTICE and METAR before login: "unknown" is not used, they fail */
        v2_msg_init(&m, V2_MSG_ERROR);
        m.u.error.code = 6;
        T_EQ_INT(v2_fsd_from_v2(&g_map, &m, &out), 1);
        T_EQ_MEM(out.p, out.len, "$ERserver:unknown:006::\r\n");
    }
    buf_free(&out);
}

/* ---- deterministic mutation: no crashes, tunnel and verified messages render back ---- */

static uint32_t rnd(uint64_t *st)
{
    *st = *st * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(*st >> 33);
}

static void test_mutations(void)
{
    static const char *const seeds[] = {
        "#TMN7938C:N172SP:hello there",
        "#TMN7938C:@22800&@21950:radio",
        "$CQEIDW_GND:SERVER:ATC:EIDW_GND",
        "$CRSERVER:EIDW_GND:ATC:Y:EIDW_GND",
        "$CQJBU325:PRM4211:ACC:{\"a\":1}",
        "$CREIDW_ATIS:JBU325:ATIS:T:hello: there",
        "#PCEIDW_F_APP:@94835:CCP:SC:ROU1887:/ASP=/",
        "$CQEIDW_S_APP:@94835:EST:ROU1887:ZZOOO:0:1:2025",
        "$HOEIDW_APP:EISN_E_CTR:ROU1887",
        "#SBDAL625:N7938C:PI:GEN:EQUIPMENT=B738:AIRLINE=DAL",
        "$FPAAL152:SERVER:I:B738:450:EIDW:1:1:35000:KJFK:2:40:4:5:KBOS:RMK:DCT",
        "$AMEIDW_TWR:SERVER:AAL123:I:B738:450:EIDW:1:1:35000:KJFK:2:40:4:5:KBOS:RMK:DCT",
        "$ERserver:EIDW_GND:008:JBU325:No flightplan",
        "$CQEISN_CTR:ACA365:IPC:W:852:4372",
        "#APN7938C:SERVER:100000:pw:1:101:2:John Doe",
        "@S:GTI8197:2000:1:53.42730:-6.24410:242:0:4290776072:359",
        "^DAL1151:53.4209815:-6.2869431:250.81:8.10:12582828:0.0015:0.0001:0.0005:0.0001:0.0000:-0.0029:-0.40",
        "%EIDW_P_APP:28550:5:150:4:53.42140:-6.27000:0",
        "'EIDW_APP:1:53.4213900:-6.2700700",
        "#WDSERVER:EIDW_DEL:-1:-1:0:0:0:0",
    };
    static const char alphabet[] = ":@&*#$%^'ABCNSPTMQR0123456789.-_\xe9\x80 ";
    char line[512];
    uint64_t st = 0xfeed;
    buf scratch, out, enc;
    v2_resolver r = fixture_resolver("N7938C");
    int iter, msgs = 0;
    T_CASE("v2 fsdmap mutations");
    buf_init(&scratch, FSD_MAX_LINE + 2);
    buf_init(&out, 2 * FSD_MAX_LINE);
    buf_init(&enc, V2_MSG_MAX);
    for (iter = 0; iter < 40000; iter++) {
        const char *s = seeds[rnd(&st) % (sizeof seeds / sizeof seeds[0])];
        size_t n = strlen(s), j, k = 1 + rnd(&st) % 3;
        int rc;
        memcpy(line, s, n);
        for (j = 0; j < k; j++) {
            size_t at = rnd(&st) % n;
            switch (rnd(&st) % 3) {
            case 0: line[at] = alphabet[rnd(&st) % (sizeof alphabet - 1)]; break;
            case 1:
                memmove(line + at, line + at + 1, n - at - 1);
                if (n > 1)
                    n--;
                break;
            default:
                if (n + 1 < sizeof line) {
                    memmove(line + at + 1, line + at, n - at);
                    line[at] = alphabet[rnd(&st) % (sizeof alphabet - 1)];
                    n++;
                }
                break;
            }
        }
        v2_fsdmap_init(&g_map, &r, &scratch);
        rc = v2_fsd_to_v2(&g_map, slice_make(line, n), &g_res);
        if (rc == V2_FSD_MSG) {
            v2_msg m;
            msgs++;
            buf_reset(&enc);
            if (v2_msg_encode(&enc, &g_res.msg) != 0) {
                t_fail(__FILE__, __LINE__, "mapped message does not encode: %.*s", (int)n, line);
                break;
            }
            T_EQ_INT(v2_msg_decode(slice_make(enc.p, enc.len), &m), 0);
            buf_reset(&out);
            rc = v2_fsd_from_v2(&g_map, &m, &out);
            if (!canonical(g_res.fsd) &&
                (rc != 1 || out.len != n + 2 || memcmp(out.p, line, n) != 0)) {
                t_fail(__FILE__, __LINE__, "not byte-identical: %.*s -> %.*s", (int)n, line, (int)out.len, out.p);
                break;
            }
        } else if (rc == V2_FSD_POSITION) {
            buf_reset(&out);
            T_EQ_INT(v2_fsd_put_position(&out, g_res.callsign, &g_res.pos), 0);
        } else {
            T_ASSERT(rc == V2_FSD_LOCAL || rc == V2_FSD_MALFORMED || rc == V2_FSD_UNRESOLVED);
        }
    }
    T_ASSERT(msgs > 10000);
    buf_free(&scratch);
    buf_free(&out);
    buf_free(&enc);
}

void suite_v2_fsdmap(void)
{
    test_fixtures();
    test_docs_examples();
    test_positions();
    test_local_and_errors();
    test_tunnel_fallback();
    test_render();
    test_mutations();
}
