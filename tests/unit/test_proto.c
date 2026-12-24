/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "proto/build.h"
#include "proto/fsd.h"

#define FIXTURE_DIR "tests/fixtures/packets/"

static slice next_tab(slice *rest)
{
    const char *t = memchr(rest->p, '\t', rest->n);
    slice out;
    if (t == NULL) {
        out = *rest;
        *rest = slice_drop(*rest, rest->n);
        return out;
    }
    out = slice_make(rest->p, (size_t)(t - rest->p));
    *rest = slice_drop(*rest, out.n + 1u);
    return out;
}

static void run_fixture_file(const char *name)
{
    char path[256], linebuf[8192];
    FILE *fp;
    int count = 0;
    snprintf(path, sizeof path, FIXTURE_DIR "%s", name);
    fp = fopen(path, "rb");
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    while (fgets(linebuf, sizeof linebuf, fp) != NULL) {
        slice rest = slice_cstr(linebuf), type, nf, src, raw;
        fsd_packet pkt;
        int want_nf;
        if (rest.n && rest.p[rest.n - 1] == '\n')
            rest.n--;
        if (rest.n == 0 || rest.p[0] == '#')
            continue;
        type = next_tab(&rest);
        nf = next_tab(&rest);
        src = next_tab(&rest);
        raw = rest;
        T_ASSERT(slice_to_int(nf, 1, 10000, &want_nf) == 0);
        T_EQ_INT(fsd_parse(raw, &pkt), 0);
        if (!slice_eq_cstr(type, fsd_type_name(pkt.type)))
            t_fail(__FILE__, __LINE__, "%s: type %s, want %.*s", path, fsd_type_name(pkt.type),
                   (int)type.n, type.p);
        T_EQ_INT(pkt.nf, want_nf);
        if (!slice_eq(fsd_source(&pkt), src))
            t_fail(__FILE__, __LINE__, "%s: source of %.*s wrong", path, (int)raw.n, raw.p);
        count++;
    }
    fclose(fp);
    T_ASSERT(count > 0);
}

static void test_framing(void)
{
    slice line;
    size_t used;
    char big[FSD_MAX_LINE + 8];

    T_CASE("framing");
    T_EQ_INT(fsd_next_line(slice_cstr("$PIA:B:1\r\n$PO"), &line, &used), 1);
    T_EQ_SLICE(line, "$PIA:B:1");
    T_EQ_INT(used, 10);
    T_EQ_INT(fsd_next_line(slice_cstr("#TMA:B:hi\n"), &line, &used), 1);
    T_EQ_SLICE(line, "#TMA:B:hi");
    T_EQ_INT(used, 10);
    T_EQ_INT(fsd_next_line(slice_cstr("partial"), &line, &used), 0);
    T_EQ_INT(fsd_next_line(slice_cstr(""), &line, &used), 0);
    T_EQ_INT(fsd_next_line(slice_cstr("\r\n"), &line, &used), 1);
    T_EQ_INT(line.n, 0);

    T_CASE("framing limit");
    memset(big, 'A', sizeof big);
    T_EQ_INT(fsd_next_line(slice_make(big, FSD_MAX_LINE), &line, &used), 0);
    T_EQ_INT(fsd_next_line(slice_make(big, FSD_MAX_LINE + 2u), &line, &used), -1);
    big[FSD_MAX_LINE] = '\r';
    big[FSD_MAX_LINE + 1u] = '\n';
    T_EQ_INT(fsd_next_line(slice_make(big, FSD_MAX_LINE + 2u), &line, &used), 1);
    T_EQ_INT(line.n, FSD_MAX_LINE);
    big[FSD_MAX_LINE] = 'A';
    big[FSD_MAX_LINE + 1u] = '\r';
    big[FSD_MAX_LINE + 2u] = '\n';
    T_EQ_INT(fsd_next_line(slice_make(big, FSD_MAX_LINE + 3u), &line, &used), -1);
}

static void test_parse(void)
{
    fsd_packet p;

    T_CASE("parse text message keeps colons via rest");
    T_EQ_INT(fsd_parse(slice_cstr("#TMN1:@22800:hello: world"), &p), 0);
    T_EQ_INT(p.type, FSD_TEXT_MESSAGE);
    T_EQ_INT(p.nf, 4);
    T_EQ_SLICE(fsd_source(&p), "N1");
    T_EQ_SLICE(fsd_field(&p, 1), "@22800");
    T_EQ_SLICE(fsd_rest(&p, 2), "hello: world");
    T_EQ_SLICE(fsd_field(&p, 9), "");
    T_EQ_SLICE(fsd_rest(&p, 9), "");

    T_CASE("parse unknown and short");
    T_EQ_INT(fsd_parse(slice_cstr("#Z"), &p), 0);
    T_EQ_INT(p.type, FSD_UNKNOWN);
    T_EQ_INT(fsd_parse(slice_cstr("$QQA:B"), &p), 0);
    T_EQ_INT(p.type, FSD_UNKNOWN);
    T_EQ_SLICE(fsd_field(&p, 0), "$QQA");
    T_EQ_INT(fsd_parse(slice_cstr(""), &p), -1);

    T_CASE("parse empty fields");
    T_EQ_INT(fsd_parse(slice_cstr("$CRSERVER:N1:ATC:"), &p), 0);
    T_EQ_INT(p.nf, 4);
    T_EQ_SLICE(fsd_field(&p, 3), "");

    T_CASE("parse more than FSD_MAX_FIELDS");
    {
        char line[400];
        size_t i, n = 0;
        line[n++] = '#';
        line[n++] = 'S';
        line[n++] = 'B';
        for (i = 0; i < 60; i++) {
            line[n++] = (char)('a' + (char)(i % 26u));
            line[n++] = ':';
        }
        line[n++] = 'z';
        T_EQ_INT(fsd_parse(slice_make(line, n), &p), 0);
        T_EQ_INT(p.nf, 61);
        T_EQ_SLICE(fsd_rest(&p, 59), "h:z");
        T_EQ_SLICE(fsd_rest(&p, 60), "z");
        T_EQ_SLICE(fsd_field(&p, 50), "");
    }
}

static void test_validate(void)
{
    T_CASE("callsigns");
    T_ASSERT(fsd_callsign_valid(slice_cstr("N7938C")));
    T_ASSERT(fsd_callsign_valid(slice_cstr("EIDW_TWR")));
    T_ASSERT(fsd_callsign_valid(slice_cstr("EWR-P_APP")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("N")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("ABCDEFGHIJK")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("n7938c")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("SERVER")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("FP")));
    T_ASSERT(!fsd_callsign_valid(slice_cstr("A:B")));

    T_CASE("facilities");
    T_ASSERT(fsd_facility_allowed(FSD_RATING_OBSERVER, FSD_FACILITY_OBS));
    T_ASSERT(!fsd_facility_allowed(FSD_RATING_OBSERVER, FSD_FACILITY_DEL));
    T_ASSERT(fsd_facility_allowed(FSD_RATING_S1, FSD_FACILITY_GND));
    T_ASSERT(!fsd_facility_allowed(FSD_RATING_S1, FSD_FACILITY_TWR));
    T_ASSERT(fsd_facility_allowed(FSD_RATING_S3, FSD_FACILITY_APP));
    T_ASSERT(!fsd_facility_allowed(FSD_RATING_S3, FSD_FACILITY_CTR));
    T_ASSERT(fsd_facility_allowed(FSD_RATING_C1, FSD_FACILITY_FSS));
    T_ASSERT(!fsd_facility_allowed(FSD_RATING_ADMINISTRATOR, 7));
    T_ASSERT(!fsd_facility_allowed(FSD_RATING_ADMINISTRATOR, -1));
}

static void test_pbh(void)
{
    fsd_pbh a, b;
    uint32_t packed;
    T_CASE("pbh roundtrip");
    a.pitch = -2.5;
    a.bank = 10.0;
    a.heading = 271.0;
    a.on_ground = 1;
    packed = fsd_pbh_pack(&a);
    fsd_pbh_unpack(packed, &b);
    T_ASSERT(fabs(b.pitch - a.pitch) < 0.36);
    T_ASSERT(fabs(b.bank - a.bank) < 0.36);
    T_ASSERT(fabs(b.heading - a.heading) < 0.36);
    T_EQ_INT(b.on_ground, 1);
    T_EQ_INT(fsd_pbh_pack(&b), packed);

    T_CASE("pbh fixture value");
    /* @S:GTI8197:...:4290776072 from docs: nearly level, heading ~ 358 */
    fsd_pbh_unpack(4290776072u, &b);
    T_ASSERT(b.pitch > -3.0 && b.pitch < 3.0);
    T_ASSERT(b.heading >= 0.0 && b.heading < 360.0);

    T_CASE("pbh wraps heading");
    a.pitch = 0;
    a.bank = 0;
    a.heading = -90.0;
    a.on_ground = 0;
    fsd_pbh_unpack(fsd_pbh_pack(&a), &b);
    T_ASSERT(fabs(b.heading - 270.0) < 0.36);
    a.heading = 720.0;
    fsd_pbh_unpack(fsd_pbh_pack(&a), &b);
    T_ASSERT(b.heading < 0.36);

    T_CASE("pbh pack tolerates non-finite and huge angles");
    a.pitch = NAN;
    a.bank = HUGE_VAL;
    a.heading = 1e300; /* (long) of this was UB; long is 32-bit on Windows */
    a.on_ground = 1;
    packed = fsd_pbh_pack(&a);
    fsd_pbh_unpack(packed, &b);
    T_ASSERT(b.heading >= 0.0 && b.heading < 360.0);
    T_EQ_INT(b.on_ground, 1);
    a.pitch = -HUGE_VAL;
    a.bank = -1e300;
    a.heading = NAN;
    T_EQ_INT(fsd_pbh_pack(&a) >> 1, 1);
    a.heading = 5e9; /* > LONG_MAX on LLP64 */
    a.pitch = 0;
    a.bank = 0;
    fsd_pbh_unpack(fsd_pbh_pack(&a), &b);
    T_ASSERT(b.heading >= 0.0 && b.heading < 360.0);

    T_CASE("pbh unpack/pack roundtrip for every 10-bit value");
    {
        uint32_t v;
        int bad = 0;
        for (v = 0; v < 1024u; v++) {
            uint32_t x = (v << 22) | (((v * 7u) & 0x3FFu) << 12) | (((v * 13u) & 0x3FFu) << 2) | ((v & 1u) << 1);
            fsd_pbh_unpack(x, &b);
            if (fsd_pbh_pack(&b) != x)
                bad++;
        }
        T_EQ_INT(bad, 0);
    }
}

static void test_build(void)
{
    buf b;
    buf_init(&b, 4096);

#define EXPECT(call, want)                \
    do {                                  \
        buf_reset(&b);                    \
        call;                             \
        T_EQ_MEM(b.p, b.len, want);       \
    } while (0)

    T_CASE("build server-originated packets");
    EXPECT(fsd_build_server_ident(&b, slice_cstr("openfsd"), slice_cstr("6f70656e667364")),
           "$DISERVER:CLIENT:openfsd:6f70656e667364\r\n");
    EXPECT(fsd_build_error(&b, slice_cstr("unknown"), 6, slice_cstr(""), slice_cstr("Invalid CID/password")),
           "$ERserver:unknown:006::Invalid CID/password\r\n");
    EXPECT(fsd_build_error(&b, slice_cstr("EIDW_GND"), 8, slice_cstr("AAL1"), slice_cstr("No flightplan")),
           "$ERserver:EIDW_GND:008:AAL1:No flightplan\r\n");
    EXPECT(fsd_build_add_pilot(&b, slice_cstr("N7938C"), 100000, 1, 101, 2, slice_cstr("John Doe")),
           "#APN7938C:SERVER:100000::1:101:2:John Doe\r\n");
    EXPECT(fsd_build_add_atc(&b, slice_cstr("RN_OBS"), slice_cstr("John Doe"), 100000, 2, 100),
           "#AARN_OBS:SERVER:John Doe:100000::2:100\r\n");
    EXPECT(fsd_build_delete(&b, 0, slice_cstr("AAL325"), 1400000), "#DPAAL325:1400000\r\n");
    EXPECT(fsd_build_delete(&b, 1, slice_cstr("EIDW_TWR"), 1555555), "#DAEIDW_TWR:1555555\r\n");
    EXPECT(fsd_build_send_fast(&b, slice_cstr("N1"), 1), "$SFSERVER:N1:1\r\n");
    EXPECT(fsd_build_send_fast(&b, slice_cstr("N1"), 0), "$SFSERVER:N1:0\r\n");
    EXPECT(fsd_build_config_request(&b, slice_cstr("N1")), "$CQSERVER:N1:ACC:{\"request\":\"full\"}\r\n");
    EXPECT(fsd_build_metar(&b, slice_cstr("EIDW_GND"), slice_cstr("EIDW 092330Z 28012KT")),
           "$ARserver:EIDW_GND:METAR:EIDW 092330Z 28012KT\r\n");
    EXPECT(fsd_build_cr_atc(&b, slice_cstr("EIDW_GND"), 1, slice_cstr("EIDW_TWR")),
           "$CRSERVER:EIDW_GND:ATC:Y:EIDW_TWR\r\n");
    EXPECT(fsd_build_cr_ip(&b, slice_cstr("JBU325"), slice_cstr("127.0.0.1")),
           "$CRSERVER:JBU325:IP:127.0.0.1\r\n");
    EXPECT(fsd_build_auth_response(&b, slice_cstr("N1"), slice_cstr("4d87482917dc9c2395bd2df151835734")),
           "$ZRSERVER:N1:4d87482917dc9c2395bd2df151835734\r\n");
    EXPECT(fsd_build_flight_plan(&b, slice_cstr("AAL1"), slice_cstr("*A"), slice_cstr("I:H/B772/L:487")),
           "$FPAAL1:*A:I:H/B772/L:487\r\n");
    EXPECT(fsd_build_fp_amendment(&b, slice_cstr("EIDW_TWR"), slice_cstr("*A"), slice_cstr("AAL1"), slice_cstr("I:B738")),
           "$AMEIDW_TWR:*A:AAL1:I:B738\r\n");
    EXPECT(fsd_build_beacon_code(&b, slice_cstr("server"), slice_cstr("EIDW_GND"), slice_cstr("AAL1"), slice_cstr("4321")),
           "#PCserver:EIDW_GND:CCP:BC:AAL1:4321\r\n");
    EXPECT(fsd_build_pong(&b, slice_cstr("N1"), slice_cstr("1736029820")), "$POSERVER:N1:1736029820\r\n");
    EXPECT(fsd_build_text(&b, slice_cstr("server"), slice_cstr("N1"), slice_cstr("Welcome: enjoy")),
           "#TMserver:N1:Welcome: enjoy\r\n");

    T_CASE("build sanitizes injected separators");
    EXPECT(fsd_build_text(&b, slice_cstr("ser:ver"), slice_cstr("N1\r\n$!!"), slice_cstr("a\r\n#DPX:1")),
           "#TMserver:N1$!!:a#DPX:1\r\n");
    EXPECT(fsd_build_add_pilot(&b, slice_cstr("N1"), 1, 1, 101, 0, slice_cstr("Eve\r\n$!!SERVER:X")),
           "#APN1:SERVER:1::1:101:0:Eve$!!SERVER:X\r\n");
    EXPECT(fsd_build_add_atc(&b, slice_cstr("A_OBS"), slice_cstr("Eve:1:2"), 1, 1, 100),
           "#AAA_OBS:SERVER:Eve12:1::1:100\r\n");
#undef EXPECT
    buf_free(&b);
}

void suite_proto(void)
{
    test_framing();
    test_parse();
    test_validate();
    test_pbh();
    test_build();
    T_CASE("docs-examples fixtures");
    run_fixture_file("docs-examples.tsv");
}
