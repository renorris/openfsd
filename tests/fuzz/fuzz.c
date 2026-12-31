/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Self-contained mutation fuzzer for the parsers that see untrusted bytes.
 *
 * Apple clang ships no libFuzzer, so this is a plain random/mutation driver:
 * it seeds a corpus per target (FSD lines from the fixture TSV files,
 * built-in JSON documents and numbers), mutates, runs each input in-process
 * and checks invariants. Build it with -fsanitize=address,undefined so memory
 * and UB errors abort; `make fuzz` does that.
 *
 *   fuzz [-n iterations] [-t seconds] [-s seed] [-o crash-dir] [-f target] seed.tsv...
 *   fuzz -r <target> <file>     replay one input (as saved on a crash)
 *
 * On an invariant failure or sanitizer abort the current input is written to
 * <crash-dir>/crash-<target>-<seed>-<iteration>.bin. Runs are deterministic
 * for a given seed, so `fuzz -s <seed> -n <iteration+1> ...` reproduces a
 * crash exactly; -r replays the saved bytes (targets that draw extra random
 * choices, such as codec, may take a different path on replay).
 *
 * The crypto targets feed bytes to the receiving side of a fixed Noise IK
 * handshake (both messages), to aead_open, and to the join-link parser; the
 * invariant is that nothing but the untouched seed message is ever accepted.
 * v2 targets: "v2msg" decodes arbitrary bytes as a v2 message (seeds: the
 * hex in the tests/fixtures/v2/messages files) and "v2fsd" translates arbitrary
 * FSD lines to v2 and back (seeds: the FSD lines of both fixture sets).
 * "v2state" and "v2demand" decode arbitrary STATE / DEMAND datagram bodies
 * (seeds: tests/fixtures/v2/state/bodies.tsv); whatever decodes must
 * re-encode to exactly the same bytes (one encoding per value).
 * "acconfig" reads arbitrary bytes as an aircraft configuration (the JSON of
 * FSD's ACC queries): refused ones change nothing, and what is written back,
 * whole or as a change, must read as the same configuration.
 * "opus" reads arbitrary bytes as an Opus packet: what it says about a well-
 * formed one must add up, and without its padding it is the same packet.
 *
 * "v2voice" reads arbitrary bytes as each kind of VOICE body and as a loop
 * recording (seeds: tests/fixtures/v2/voice/bodies.tsv); whatever is accepted
 * must re-encode to the same bytes, and a client's body forwarded behind a
 * listener's head must read as the same audio.
 * "ctlvoice" reads arbitrary bytes as what servers say to each other about
 * voice (seeds: tests/fixtures/ctl/voice.tsv): what is accepted stays within
 * the limits, and written again it reads the same.
 *
 * "stun" reads answers of STUN servers; "router" reads what a home router
 * may say when asked for a port: PCP, NAT-PMP, and UPnP's search replies, HTTP
 * responses (in two pieces, cut anywhere) and XML.
 *
 * "sweatbox" gives command lines, one a line, to the aircraft of a small
 * airport with time between them; "session" reads bytes as a saved sweatbox
 * session. Whatever is accepted has to fly on with finite numbers, and to be
 * saved and read again as the same session.
 *
 * The files of the sweatbox: "apt" and "air" (TWRTrainer's), "airport" and
 * "scenario" (openfsd's, JSON), "aptdat" (X-Plane's airport data: the index in
 * pieces of any size, the parser, the conversion) and "aptindex" (an index kept
 * on disk, with its checksum put right). What is read has to be written and read
 * again as the same, and an airport that was converted has no errors. Seeds are
 * the files in tests/fixtures/sweatbox/.
 * "aptpack" reads bytes as a pack of airports, as they are and with their checksums
 * put right (tests/unit/apt_pack.h): what is found in one lies in it, and is as
 * long as the list says.
 * "nav" reads bytes as a file of navigation data, with its length and checksum
 * put right (seeds: the invented world of tests/unit/nav_world.h, whole and cut
 * small). What is read has only numbers that are finite and only points that are
 * there, answers every question, and is the same file when it is written again.
 * "navxp" reads bytes as the files of an X-Plane navigation data folder, one behind
 * the other with a line "=== NAME" before each, "nav424" as ARINC 424 records (seeds:
 * tests/fixtures/sweatbox/nav/): read in pieces of any size they are the same as
 * read at once, and what is cut out of them can be written and read again.
 * "zip" reads bytes as a zip with such files, "inflate" as what is compressed in
 * one: nothing is ever written beyond the room there is, and less room gives the
 * beginning of the same.
 * "grib" reads bytes as a weather model's file of the winds aloft (seeds:
 * tests/fixtures/sweatbox/wind/grib.tsv), "gribidx" as the list of what is in one,
 * "metar" as a weather report: what is accepted is wind that can blow.
 *
 * The v2 transport targets: "v2packet" parses headers and frames (decoded
 * fields must re-encode and decode the same) and feeds the bytes as a
 * datagram to a server endpoint that holds a live connection; "v2frames"
 * injects the bytes as the decrypted payload of a packet into one side of an
 * established in-memory connection, then lets the pair exchange packets.
 * v2frames keeps its connection between inputs (it is re-made when an input
 * closes it), so -r replays may take a different path.
 *
 * Fuzzing found, and the unit tests now pin: escaped NUL accepted by the JSON
 * reader, invalid UTF-8 from json_put_string, infinite slice_to_double
 * results, UB in buf_put_fixed near 9e15 and UB in fsd_pbh_pack for NaN.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apt_pack.h"
#include "client/stun.h"
#include "cluster/raft.h"
#include "core/buf.h"
#include "core/inflate.h"
#include "core/json.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "crypto/noise.h"
#include "ctl/vwire.h"
#include "ctl/wire.h"
#include "gui/unzip.h"
#include "nav_world.h"
#include "net/portmap_wire.h"
#include "proto/build.h"
#include "proto/fsd.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/aptpack.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/nav424.h"
#include "sweatbox/navdata.h"
#include "sweatbox/navxp.h"
#include "sweatbox/sim.h"
#include "sweatbox/wind.h"
#include "sweatbox/windgrib.h"
#include "v2/acconfig.h"
#include "v2/fsdmap.h"
#include "v2/msg.h"
#include "v2/opus.h"
#include "transport/internal.h"
#include "transport/transport.h"
#include "v2/packet.h"
#include "v2/state.h"
#include "v2/voice.h"

#if defined(__SANITIZE_ADDRESS__)
#define FUZZ_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define FUZZ_SANITIZER 1
#endif
#endif
#ifdef FUZZ_SANITIZER
void __sanitizer_set_death_callback(void (*cb)(void));
#endif

#define MAX_INPUT (3u * FSD_MAX_LINE + 64u)
#define MAX_SEEDS 4096

enum {
    T_FSD, T_JSON, T_NUMBER, T_CODEC, T_NOISE, T_AEAD, T_LINK, T_V2MSG, T_V2FSD, T_V2PKT, T_V2FRAMES, T_V2STATE,
    T_V2DEMAND, T_RAFT, T_ACCONFIG, T_OPUS, T_V2VOICE, T_CTLVOICE, T_STUN, T_ROUTER, T_SWEATBOX, T_SESSION, T_APT, T_AIR,
    T_AIRPORT, T_SCENARIO, T_APTDAT, T_APTINDEX, T_APTPACK, T_NAV, T_NAVXP, T_NAV424, T_ZIP, T_INFLATE, T_GRIB, T_GRIBIDX, T_METAR,
    T_COUNT
};
static const char *const TARGET_NAMES[T_COUNT] = {"fsd",   "json",  "number",   "codec",    "noise",   "aead",
                                                  "link",  "v2msg", "v2fsd",    "v2packet", "v2frames", "v2state",
                                                  "v2demand", "raft", "acconfig", "opus", "v2voice", "ctlvoice", "stun", "router", "sweatbox", "session",
                                                  "apt",   "air",   "airport",  "scenario", "aptdat",  "aptindex", "aptpack", "nav",
                                                  "navxp", "nav424", "zip", "inflate", "grib", "gribidx", "metar"};

typedef struct {
    char *p;
    size_t n;
} blob;

static blob g_seeds[T_COUNT][MAX_SEEDS];
static size_t g_nseeds[T_COUNT];
static unsigned long g_iter_count[T_COUNT], g_accept[T_COUNT];

/* The input under test, saved on a crash. */
static char g_input[MAX_INPUT];
static size_t g_input_n;
static int g_target;
static unsigned long long g_seed;
static unsigned long g_iter;
static const char *g_crash_dir = ".";
static int g_replay; /* -r: say what happens */

static void save_crash(void)
{
    char path[512];
    FILE *fp;
    snprintf(path, sizeof path, "%s/crash-%s-%llu-%lu.bin", g_crash_dir, TARGET_NAMES[g_target], g_seed, g_iter);
    fp = fopen(path, "wb");
    if (fp == NULL)
        return;
    fwrite(g_input, 1, g_input_n, fp);
    fclose(fp);
    fprintf(stderr, "fuzz: input saved to %s (replay: fuzz -r %s %s)\n", path, TARGET_NAMES[g_target], path);
}

static void fail(const char *what, int line)
{
    fprintf(stderr, "fuzz: invariant failed at fuzz.c:%d: %s\n", line, what);
    save_crash();
    exit(1);
}

#define CHECK(c)                     \
    do {                             \
        if (!(c))                    \
            fail(#c, __LINE__);      \
    } while (0)

/* ---- PRNG (xorshift64*) ---------------------------------------------------- */

static unsigned long long g_rng;

static unsigned long long rnd64(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}

static size_t rnd(size_t n) { return n ? (size_t)(rnd64() % n) : 0; }

/* ---- helpers --------------------------------------------------------------- */

static int within(slice inner, const char *base, size_t n)
{
    return inner.p >= base && inner.n <= n && (size_t)(inner.p - base) <= n - inner.n;
}

static size_t count_byte(const char *p, size_t n, char c)
{
    size_t i, k = 0;
    for (i = 0; i < n; i++)
        k += p[i] == c;
    return k;
}

/* Strict UTF-8 (RFC 3629), independent of the code under test. */
static int utf8_valid(const unsigned char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned long cp;
        size_t k, need;
        unsigned char c = p[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        if ((c & 0xE0) == 0xC0) {
            need = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            need = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            need = 3;
            cp = c & 0x07u;
        } else {
            return 0;
        }
        if (n - i <= need)
            return 0;
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (p[i + k] & 0x3Fu);
        }
        if ((need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) || (need == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += need + 1;
    }
    return 1;
}

/* ---- target: FSD framing, tokenizing and building ------------------------- */

static void check_built(const buf *b, size_t limit, fsd_type want_type, size_t min_nf, int exact)
{
    fsd_packet p;
    CHECK(b->len <= limit);
    if (b->err)
        return; /* sticky error: prefix only; callers must check err */
    CHECK(b->len >= 2 && b->p[b->len - 2] == '\r' && b->p[b->len - 1] == '\n');
    CHECK(count_byte(b->p, b->len, '\r') == 1);
    CHECK(count_byte(b->p, b->len, '\n') == 1);
    CHECK(memchr(b->p, '\0', b->len) == NULL);
    CHECK(fsd_parse(slice_make(b->p, b->len - 2), &p) == 0);
    CHECK(p.type == want_type);
    CHECK(exact ? p.nf == min_nf : p.nf >= min_nf);
}

static void fuzz_builders(const fsd_packet *src)
{
    buf b;
    slice f[6];
    size_t i, limit = rnd(4) == 0 ? 1 + rnd(80) : 64u * 1024u;
    for (i = 0; i < 6; i++)
        f[i] = src->nf ? fsd_field(src, rnd(src->nf + 1)) : slice_make("", 0);
    if (rnd(4) == 0)
        f[rnd(6)] = src->line;
    buf_init(&b, limit);
#define BUILT(call, type, nf, exact) \
    do {                             \
        buf_reset(&b);               \
        call;                        \
        check_built(&b, limit, type, nf, exact); \
    } while (0)
    BUILT(fsd_build_server_ident(&b, f[0], f[1]), FSD_SERVER_IDENT, 4, 1);
    BUILT(fsd_build_error(&b, f[0], (int)rnd(2000) - 500, f[1], f[2]), FSD_ERROR, 5, 0);
    BUILT(fsd_build_text(&b, f[0], f[1], f[2]), FSD_TEXT_MESSAGE, 3, 0);
    BUILT(fsd_build_add_pilot(&b, f[0], (int)rnd64(), (int)rnd64(), (int)rnd64(), (int)rnd64(), f[1]),
          FSD_ADD_PILOT, 8, 0);
    BUILT(fsd_build_add_atc(&b, f[0], f[1], (int)rnd64(), (int)rnd64(), (int)rnd64()), FSD_ADD_ATC, 7, 1);
    BUILT(fsd_build_delete(&b, 0, f[0], (int)rnd64()), FSD_DELETE_PILOT, 2, 1);
    BUILT(fsd_build_delete(&b, 1, f[0], (int)rnd64()), FSD_DELETE_ATC, 2, 1);
    BUILT(fsd_build_send_fast(&b, f[0], (int)rnd(2)), FSD_SEND_FAST, 3, 1);
    BUILT(fsd_build_metar(&b, f[0], f[1]), FSD_METAR_RESPONSE, 4, 0);
    BUILT(fsd_build_cr_atc(&b, f[0], (int)rnd(2), f[1]), FSD_CLIENT_RESPONSE, 5, 1);
    BUILT(fsd_build_cr(&b, f[0], "CAPS", f[1]), FSD_CLIENT_RESPONSE, 4, 0);
    BUILT(fsd_build_cr_ip(&b, f[0], f[1]), FSD_CLIENT_RESPONSE, 4, 1);
    BUILT(fsd_build_auth_response(&b, f[0], f[1]), FSD_AUTH_RESPONSE, 3, 1);
    BUILT(fsd_build_flight_plan(&b, f[0], f[1], f[2]), FSD_FLIGHT_PLAN, 3, 0);
    BUILT(fsd_build_fp_amendment(&b, f[0], f[1], f[2], f[3]), FSD_FP_AMENDMENT, 4, 0);
    BUILT(fsd_build_beacon_code(&b, f[0], f[1], f[2], f[3]), FSD_PRO_CONTROLLER, 6, 1);
    BUILT(fsd_build_pong(&b, f[0], f[1]), FSD_PONG, 3, 0);
#undef BUILT
    buf_free(&b);
}

static void check_packet(slice line)
{
    fsd_packet p;
    size_t i, pre, colons;
    slice s;
    if (fsd_parse(line, &p) != 0) {
        CHECK(line.n == 0);
        return;
    }
    g_accept[T_FSD]++;
    pre = strlen(fsd_prefix(p.type));
    CHECK(pre <= line.n);
    CHECK(memcmp(line.p, fsd_prefix(p.type), pre) == 0);
    CHECK(fsd_type_name(p.type) != NULL);
    colons = count_byte(line.p + pre, line.n - pre, ':');
    CHECK(p.nf == colons + 1u);
    for (i = 0; i < p.nf + 2u; i++) {
        s = fsd_field(&p, i);
        CHECK(within(s, line.p, line.n));
        CHECK(memchr(s.p, ':', s.n) == NULL);
        if (i >= p.nf || i >= FSD_MAX_FIELDS)
            CHECK(s.n == 0);
    }
    /* fsd_rest walks from the last stored field, so beyond FSD_MAX_FIELDS
     * each call is O(i): test the first 64 and the last few indices. */
    for (i = 0; i < p.nf + 2u; i = (i == 63 && p.nf > 70) ? p.nf - 3u : i + 1u) {
        s = fsd_rest(&p, i);
        CHECK(within(s, line.p, line.n));
        if (i >= p.nf) {
            CHECK(s.n == 0);
            continue;
        }
        CHECK(s.p + s.n == line.p + line.n);
        CHECK(count_byte(s.p, s.n, ':') == p.nf - 1u - i);
        CHECK(s.p == line.p + pre || s.p[-1] == ':');
        if (i < FSD_MAX_FIELDS)
            CHECK(s.p == p.f[i].p);
    }
    s = fsd_source(&p);
    CHECK(within(s, line.p, line.n));
    (void)fsd_callsign_valid(s);
    for (i = 0; i < p.nf && i < FSD_MAX_FIELDS; i++) {
        int iv;
        int64_t v;
        uint64_t u;
        double d;
        (void)slice_to_int(p.f[i], -1000, 1000, &iv);
        (void)slice_to_i64(p.f[i], &v);
        if (slice_to_u64(p.f[i], 10, &u) == 0 && u <= 0xffffffffu) {
            fsd_pbh pbh;
            fsd_pbh_unpack((uint32_t)u, &pbh);
            CHECK(pbh.heading >= 0.0 && pbh.heading < 360.0);
        }
        (void)slice_to_u64(p.f[i], 16, &u);
        if (slice_to_double(p.f[i], &d) == 0)
            CHECK(d == d && d <= 1.7976931348623157e308 && d >= -1.7976931348623157e308);
    }
    if (rnd(8) == 0)
        fuzz_builders(&p);
}

static void fuzz_fsd(const char *data, size_t n)
{
    slice rest = slice_make(data, n), line;
    size_t used;
    int r;
    while ((r = fsd_next_line(rest, &line, &used)) == 1) {
        CHECK(used >= 1 && used <= rest.n);
        CHECK(line.p == rest.p && line.n < used && line.n <= FSD_MAX_LINE);
        CHECK(memchr(line.p, '\n', line.n) == NULL);
        CHECK(rest.p[used - 1] == '\n');
        check_packet(line);
        rest = slice_drop(rest, used);
    }
    if (r == 0)
        CHECK(memchr(rest.p, '\n', rest.n < FSD_MAX_LINE + 2u ? rest.n : FSD_MAX_LINE + 2u) == NULL);
    else
        CHECK(r == -1 && rest.n > FSD_MAX_LINE);
    /* The tail without a terminator, as a whole line. */
    check_packet(slice_make(rest.p, rest.n < FSD_MAX_LINE ? rest.n : FSD_MAX_LINE));
}

/* ---- target: JSON ---------------------------------------------------------- */

/* Lower bound on the decoded length of a string token: every escape and every
 * raw byte yields at least one non-NUL byte. Catches embedded NULs. */
static size_t json_units(slice raw)
{
    size_t i = 0, units = 0;
    while (i < raw.n) {
        if (raw.p[i] == '\\')
            i += raw.p[i + 1] == 'u' ? 6u : 2u;
        else
            i++;
        units++;
    }
    return units;
}

static void check_json_tokens(const json_tok *t, int n, slice in)
{
    static char out[8192];
    int i, k;
    for (i = 0; i < n; i++) {
        CHECK(within(t[i].raw, in.p, in.n));
        CHECK(t[i].end > i && t[i].end <= n);
        if (t[i].kind == JSON_OBJECT || t[i].kind == JSON_ARRAY) {
            int child = i + 1, count = 0;
            while (child < t[i].end) {
                if (t[i].kind == JSON_OBJECT) {
                    CHECK(t[child].kind == JSON_STRING && t[child].end == child + 1);
                    child++;
                    CHECK(child < t[i].end);
                }
                child = t[child].end;
                count++;
            }
            CHECK(child == t[i].end && count == t[i].size);
            for (k = -1; k <= t[i].size; k++) {
                int e = json_at(t, i, k);
                if (t[i].kind != JSON_ARRAY || k < 0 || k >= t[i].size)
                    CHECK(e == -1);
                else
                    CHECK(e > i && e < t[i].end);
            }
            if (t[i].kind == JSON_OBJECT && t[i].size > 0) {
                /* Look up the first key by its raw bytes. */
                slice key = t[i + 1].raw;
                if (key.n < 64) {
                    char kb[64];
                    memcpy(kb, key.p, key.n);
                    kb[key.n] = '\0';
                    CHECK(json_get(t, i, kb) == i + 2);
                }
            }
        } else if (t[i].kind == JSON_STRING) {
            size_t cap = rnd(3) == 0 ? 1 + rnd(16) : sizeof out;
            if (json_string(&t[i], out, cap) == 0) {
                size_t len = strlen(out);
                CHECK(len < cap);
                CHECK(len >= json_units(t[i].raw));
                g_accept[T_JSON]++;
            }
        } else if (t[i].kind == JSON_NUMBER) {
            int64_t v;
            if (json_int(&t[i], INT64_MIN, INT64_MAX, &v) == 0) {
                char tmp[32];
                CHECK(t[i].raw.n < sizeof tmp);
                memcpy(tmp, t[i].raw.p, t[i].raw.n);
                tmp[t[i].raw.n] = '\0';
                CHECK(strtoll(tmp, NULL, 10) == v);
            }
        } else {
            int bv;
            CHECK(json_bool(&t[i], &bv) == (t[i].kind == JSON_NULL ? -1 : 0));
        }
    }
}

static void fuzz_json(const char *data, size_t n)
{
    static json_tok toks[512];
    static const int caps[] = {1, 4, 64, 512};
    static char dec[MAX_INPUT * 4u + 16u];
    slice in = slice_make(data, n);
    int cap = caps[rnd(4)], r;
    buf b;

    r = json_parse(in, toks, cap);
    CHECK(r >= -1 && r <= cap);
    if (r > 0)
        check_json_tokens(toks, r, in);

    /* Writer: any bytes must come out as one valid JSON string in UTF-8,
     * and round-trip when the input was already NUL-free UTF-8. */
    buf_init(&b, 8u * MAX_INPUT + 16u);
    json_put_string_n(&b, data, n);
    CHECK(!b.err);
    CHECK(utf8_valid((const unsigned char *)b.p, b.len));
    r = json_parse(buf_slice(&b), toks, 2);
    CHECK(r == 1 && toks[0].kind == JSON_STRING);
    if (memchr(data, '\0', n) == NULL && utf8_valid((const unsigned char *)data, n)) {
        CHECK(json_string(&toks[0], dec, sizeof dec) == 0);
        CHECK(strlen(dec) == n && memcmp(dec, data, n) == 0);
    }
    buf_free(&b);
}

/* ---- target: Opus framing ---------------------------------------------------- */

static void fuzz_opus(const char *data, size_t n)
{
    static char bare[MAX_INPUT];
    slice pkt = slice_make(data, n);
    v2_opus_info in, again;
    size_t counting = 1;
    if (v2_opus_parse(pkt, &in) != 0) {
        CHECK(v2_opus_parse(pkt, NULL) == -1 && v2_opus_check(pkt, 20000, n) == -1);
        return;
    }
    g_accept[T_OPUS]++;
    CHECK(n >= 1 && in.config == (unsigned char)data[0] >> 3 && in.stereo <= 1 && in.vbr <= 1);
    CHECK(in.frames >= 1 && in.frames <= 48 && in.us >= in.frames * 2500u && in.us <= 120000);
    CHECK(in.largest <= V2_OPUS_FRAME_MAX && (size_t)in.largest + in.padding < n);
    CHECK(n <= 100u + in.padding + (size_t)in.frames * in.largest); /* TOC, count, 47 lengths of two bytes */
    CHECK((v2_opus_check(pkt, in.us, n) == 0) == (!in.stereo && in.padding == 0));
    CHECK(v2_opus_check(pkt, in.us, n - 1) == -1 && v2_opus_check(pkt, in.us + 1, n) == -1);
    if (in.padding == 0)
        return;
    CHECK((data[0] & 3) == 3 && (data[1] & 0x40) != 0);
    while (data[1 + counting] == '\xff')
        counting++;
    bare[0] = data[0];
    bare[1] = (char)(data[1] & ~0x40);
    memcpy(bare + 2, data + 2 + counting, n - 2 - in.padding);
    CHECK(v2_opus_parse(slice_make(bare, n - in.padding), &again) == 0 && again.padding == 0);
    in.padding = 0;
    CHECK(memcmp(&in, &again, sizeof in) == 0);
}

/* ---- target: aircraft configuration ----------------------------------------- */

static int acc_ok(const v2_acc *a)
{
    return a->gear_down <= 1 && a->spoilers <= 1 && a->on_ground <= 1 && a->flaps <= 100;
}

static void fuzz_acconfig(const char *data, size_t n)
{
    v2_motion m;
    v2_acc was, a, back;
    v2_discrete d;
    buf b;
    int rc;
    memset(&m, 0, sizeof m);
    m.flags = (uint8_t)(rnd(2) ? V2_MF_ON_GROUND : 0);
    m.disc.lights = (uint8_t)rnd(256);
    m.disc.config = (uint8_t)rnd(8);
    m.disc.flaps = (uint8_t)rnd(101);
    m.disc.engines = (uint8_t)rnd(256);
    v2_acc_from_motion(&m, &was);
    CHECK(acc_ok(&was));
    a = was;
    rc = v2_acc_read(slice_make(data, n), &a);
    CHECK(rc >= -1 && rc <= V2_ACC_FULL);
    if (rc < V2_ACC_CHANGE) {
        CHECK(memcmp(&a, &was, sizeof a) == 0);
        return;
    }
    g_accept[T_ACCONFIG]++;
    CHECK(n <= V2_ACC_JSON_MAX && acc_ok(&a));
    v2_acc_to_discrete(&a, &d);
    CHECK((d.config & ~V2_CFG_ALL) == 0 && d.flaps <= 100);
    /* what FSD has no words for: other lights, engines beyond the fourth */
    a.lights &= (uint8_t)~(V2_LIGHT_WING | V2_LIGHT_OTHER);
    a.engines &= 15;
    a.reversing &= 15;
    was.lights &= (uint8_t)~(V2_LIGHT_WING | V2_LIGHT_OTHER);
    was.engines &= 15;
    was.reversing &= 15;
    buf_init(&b, 2u * V2_ACC_WRITE_MAX);
    back = was;
    CHECK(v2_acc_write(&b, &a, NULL) == 1 && !b.err && b.len <= V2_ACC_WRITE_MAX);
    CHECK(v2_acc_read(buf_slice(&b), &back) == V2_ACC_FULL && memcmp(&back, &a, sizeof a) == 0);
    buf_reset(&b);
    back = was;
    rc = v2_acc_write(&b, &a, &was);
    CHECK(rc == (memcmp(&a, &was, sizeof a) != 0));
    if (rc == 1)
        CHECK(v2_acc_read(buf_slice(&b), &back) == V2_ACC_CHANGE);
    CHECK(memcmp(&back, &a, sizeof a) == 0);
    buf_free(&b);
}

/* ---- target: numbers ------------------------------------------------------- */

static int all_in(slice s, const char *set)
{
    size_t i;
    for (i = 0; i < s.n; i++)
        if (s.p[i] == '\0' || strchr(set, s.p[i]) == NULL)
            return 0;
    return 1;
}

static void fuzz_number(const char *data, size_t n)
{
    char tmp[512];
    slice s = slice_make(data, n), body;
    int64_t v;
    uint64_t u;
    double d;
    int iv, sign;

    if (n >= sizeof tmp)
        s.n = n = sizeof tmp - 1;
    memcpy(tmp, data, n);
    tmp[n] = '\0';
    sign = n > 0 && (s.p[0] == '-' || s.p[0] == '+');
    body = slice_drop(s, sign ? 1u : 0u);

    /* i64: reference is strtoll on the same text when it is [+-]digits. */
    if (slice_to_i64(s, &v) == 0) {
        g_accept[T_NUMBER]++;
        CHECK(body.n > 0 && all_in(body, "0123456789"));
        CHECK(strtoll(tmp, NULL, 10) == v);
    } else if (body.n > 0 && body.n < 19 && all_in(body, "0123456789")) {
        fail("slice_to_i64 rejected a short decimal", __LINE__);
    }
    {
        int lo = (int)rnd(2001) - 1000, hi = lo + (int)rnd(2001);
        if (slice_to_int(s, lo, hi, &iv) == 0)
            CHECK(iv >= lo && iv <= hi);
    }
    if (slice_to_u64(s, 10, &u) == 0) {
        CHECK(all_in(s, "0123456789"));
        CHECK(strtoull(tmp, NULL, 10) == u);
    }
    if (slice_to_u64(s, 16, &u) == 0) {
        CHECK(all_in(s, "0123456789abcdefABCDEF"));
        CHECK(strtoull(tmp, NULL, 16) == u);
    }
    if (slice_to_double(s, &d) == 0) {
        /* Fraction digits past the 18th are ignored by design. */
        double ref = strtod(tmp, NULL), tol = fabs(ref) * 1e-12 + 1e-17;
        CHECK(all_in(body, "0123456789.") && count_byte(body.p, body.n, '.') <= 1);
        CHECK(d == d && fabs(d) <= 1.7976931348623157e308);
        CHECK(fabs(d - ref) <= tol);
    }
}

/* ---- target: codecs (fixed-point output, PBH, log escaping) --------------- */

static double bits_to_double(uint64_t x)
{
    double d;
    memcpy(&d, &x, sizeof d);
    return d;
}

static void fuzz_codec(const char *data, size_t n)
{
    static const double specials[] = {0.0, -0.0, 0.5, -0.5, 9e15, -9e15, 8.999999999999999e15, 1e300, 1e-300,
                                      179.999995, -179.999995, 90.0, 0.9999999999};
    uint64_t x = 0;
    size_t i;
    double v;
    int dec = (int)rnd(12) - 1;
    buf b;
    char esc[256];

    for (i = 0; i < n && i < 8; i++)
        x = (x << 8) | (unsigned char)data[i];
    switch (rnd(4)) {
    case 0: v = bits_to_double(x ^ rnd64()); break;
    case 1: v = specials[rnd(sizeof specials / sizeof specials[0])]; break;
    case 2: v = ((double)(int64_t)rnd64()) / pow(10.0, (double)rnd(20)); break;
    default: v = rnd(2) ? HUGE_VAL * (rnd(2) ? 1 : -1) : (double)NAN; break;
    }

    /* buf_put_fixed: shape and value. */
    buf_init(&b, 64);
    buf_put_fixed(&b, v, dec);
    CHECK(!b.err && b.len > 0);
    if (!(v == v) || v > 9e15 || v < -9e15) {
        CHECK(b.len == 1 && b.p[0] == '0');
    } else {
        int d = dec < 0 ? 0 : dec > 9 ? 9 : dec;
        double back;
        const char *dot = memchr(b.p, '.', b.len);
        CHECK(d == 0 ? dot == NULL : dot != NULL && (size_t)(b.p + b.len - dot - 1) == (size_t)d);
        CHECK(slice_to_double(buf_slice(&b), &back) == 0);
        CHECK(fabs(back - v) <= 0.5 * pow(10.0, -d) + fabs(v) * 4e-16 + 1e-9);
        g_accept[T_CODEC]++;
    }
    buf_free(&b);

    /* PBH: every packed value unpacks into range and packs back bit-exact
     * (bit 0 is unused); packing arbitrary doubles is defined. */
    {
        uint32_t packed = (uint32_t)(x ^ rnd64());
        fsd_pbh p;
        fsd_pbh_unpack(packed, &p);
        CHECK(p.pitch > -180.0 && p.pitch <= 180.0);
        CHECK(p.bank > -180.0 && p.bank <= 180.0);
        CHECK(p.heading >= 0.0 && p.heading < 360.0);
        CHECK(fsd_pbh_pack(&p) == (packed & ~1u));
        p.pitch = v;
        p.bank = bits_to_double(rnd64());
        p.heading = rnd(2) ? v : -v;
        packed = fsd_pbh_pack(&p);
        fsd_pbh_unpack(packed, &p);
        CHECK(p.heading >= 0.0 && p.heading < 360.0);
    }

    /* log_escape: printable ASCII only, bounded, terminated. */
    {
        size_t cap = 1 + rnd(sizeof esc), len = log_escape(esc, cap, data, n);
        CHECK(len < cap && esc[len] == '\0');
        for (i = 0; i < len; i++)
            CHECK((unsigned char)esc[i] >= 0x20 && (unsigned char)esc[i] < 0x7f);
    }
}

/* ---- targets: Noise IK, AEAD, join links ------------------------------------ */

/* A fixed handshake, built once: the responder before message 1, the
 * initiator before message 2, and the two genuine messages (also seeds). */
static noise_handshake g_res0, g_ini1;
static uint8_t g_msg1[128], g_msg2[128];
static size_t g_msg1_n, g_msg2_n;
static const uint8_t FUZZ_PROLOGUE[] = "openfsd fuzz";
static const uint8_t FUZZ_P1[] = "client hello";
static const uint8_t FUZZ_P2[] = "server hello";

static const uint8_t AEAD_KEY[32] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
static const uint8_t AEAD_AD[] = "header";
static const uint8_t AEAD_PT[] = "position report 51.4775 -0.4614 FL350";
static uint8_t g_sealed[sizeof AEAD_PT - 1 + AEAD_TAG_LEN];

static void fixed_keypair(noise_keypair *kp, uint8_t fill)
{
    uint8_t priv[32];
    memset(priv, fill, sizeof priv);
    noise_keypair_from_private(kp, priv);
}

static void crypto_setup(void)
{
    noise_keypair is, ie, rs, re;
    noise_handshake ini, res;
    uint8_t got[64];
    size_t n;
    fixed_keypair(&is, 0x11);
    fixed_keypair(&ie, 0x22);
    fixed_keypair(&rs, 0x33);
    fixed_keypair(&re, 0x44);
    if (noise_ik_init(&ini, NOISE_INITIATOR, &is, rs.pub, FUZZ_PROLOGUE, sizeof FUZZ_PROLOGUE) != 0 ||
        noise_ik_init(&res, NOISE_RESPONDER, &rs, NULL, FUZZ_PROLOGUE, sizeof FUZZ_PROLOGUE) != 0)
        fail("noise setup", __LINE__);
    noise_ik_set_ephemeral(&ini, &ie);
    noise_ik_set_ephemeral(&res, &re);
    g_res0 = res;
    if (noise_ik_write_message(&ini, FUZZ_P1, sizeof FUZZ_P1, g_msg1, sizeof g_msg1, &g_msg1_n) != 0)
        fail("noise setup", __LINE__);
    g_ini1 = ini;
    if (noise_ik_read_message(&res, g_msg1, g_msg1_n, got, sizeof got, &n) != 0 ||
        noise_ik_write_message(&res, FUZZ_P2, sizeof FUZZ_P2, g_msg2, sizeof g_msg2, &g_msg2_n) != 0 ||
        noise_ik_read_message(&ini, g_msg2, g_msg2_n, got, sizeof got, &n) != 0)
        fail("noise setup", __LINE__);
    aead_seal(AEAD_KEY, 7, AEAD_AD, sizeof AEAD_AD, AEAD_PT, sizeof AEAD_PT - 1, g_sealed,
              g_sealed + sizeof AEAD_PT - 1);
}

static int all_bytes(const uint8_t *p, size_t n, uint8_t v)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

static void fuzz_noise(const char *data, size_t n)
{
    static uint8_t payload[MAX_INPUT];
    const uint8_t *msg = (const uint8_t *)data;
    noise_handshake hs;
    size_t cap = rnd(4) == 0 ? rnd(n + 1) : sizeof payload, plen = 12345;
    int r, second = (int)rnd(2);

    /* Message 1 to the responder, or message 2 to the initiator. */
    hs = second ? g_ini1 : g_res0;
    memset(payload, 0xa5, sizeof payload);
    r = noise_ik_read_message(&hs, msg, n, payload, cap, &plen);
    if (r == 0) {
        const uint8_t *want = second ? g_msg2 : g_msg1;
        size_t want_n = second ? g_msg2_n : g_msg1_n;
        const uint8_t *want_p = second ? FUZZ_P2 : FUZZ_P1;
        g_accept[T_NOISE]++;
        CHECK(n == want_n && memcmp(msg, want, n) == 0);
        CHECK(plen == want_n - (second ? NOISE_IK_MSG2_OVERHEAD : NOISE_IK_MSG1_OVERHEAD));
        CHECK(memcmp(payload, want_p, plen) == 0);
        CHECK(second ? noise_ik_complete(&hs) : noise_ik_remote_static(&hs) != NULL);
    } else {
        size_t over = second ? NOISE_IK_MSG2_OVERHEAD : NOISE_IK_MSG1_OVERHEAD;
        CHECK(r == -1);
        CHECK(!noise_ik_complete(&hs));
        /* No plaintext escapes: the buffer is untouched or wiped. */
        if (n >= over && n - over <= cap) {
            size_t i;
            for (i = 0; i < n - over; i++)
                CHECK(payload[i] == 0xa5 || payload[i] == 0);
        } else {
            CHECK(all_bytes(payload, n < sizeof payload ? n : sizeof payload, 0xa5));
        }
    }
}

static void fuzz_aead(const char *data, size_t n)
{
    static uint8_t work[MAX_INPUT], out[MAX_INPUT];
    const uint8_t *in = (const uint8_t *)data;
    size_t len;
    int r, in_place = (int)rnd(2);
    if (n < AEAD_TAG_LEN) {
        uint8_t tag[AEAD_TAG_LEN] = {0};
        memcpy(tag, in, n);
        CHECK(aead_open(AEAD_KEY, 7, AEAD_AD, sizeof AEAD_AD, NULL, 0, tag, NULL) == -1);
        return;
    }
    len = n - AEAD_TAG_LEN;
    memcpy(work, in, len);
    memset(out, 0xa5, len);
    r = aead_open(AEAD_KEY, rnd(8) == 0 ? rnd64() : 7, AEAD_AD, sizeof AEAD_AD, work, len, in + len,
                  in_place ? work : out);
    if (r == 0) {
        g_accept[T_AEAD]++;
        CHECK(n == sizeof g_sealed && memcmp(in, g_sealed, n) == 0);
        CHECK(memcmp(in_place ? work : out, AEAD_PT, len) == 0);
    } else {
        CHECK(r == -1);
        CHECK(all_bytes(in_place ? work : out, len, 0));
    }
}

static void fuzz_link(const char *data, size_t n)
{
    joinlink jl, back;
    char text[JOINLINK_MAX + 1];
    int r = joinlink_parse(slice_make(data, n), &jl), m;
    uint8_t key[32];
    if (r != 0) {
        CHECK(r == -1 && jl.port == 0 && jl.host[0] == '\0');
    } else {
        g_accept[T_LINK]++;
        CHECK(strlen(jl.host) > 0 && strlen(jl.host) <= JOINLINK_HOST_MAX); /* port 0: it has none */
        m = joinlink_format(text, sizeof text, jl.host, jl.port, jl.pub);
        CHECK(m > 0 && (size_t)m <= JOINLINK_MAX && (size_t)m <= n);
        CHECK(joinlink_parse(slice_make(text, (size_t)m), &back) == 0);
        CHECK(strcmp(back.host, jl.host) == 0 && back.port == jl.port && memcmp(back.pub, jl.pub, 32) == 0);
    }
    if (key_text_parse(slice_make(data, n), key) == 0) {
        char kt[KEY_TEXT_LEN + 1];
        key_text_format(kt, key);
        CHECK(n == KEY_TEXT_LEN && memcmp(kt, data, n) == 0);
    }
}

/* ---- targets: STUN and home routers ------------------------------------------- */

static void fuzz_stun(const char *data, size_t n)
{
    uint8_t id[STUN_TXID_LEN], ip[16], family = 0;
    uint16_t port = 0;
    if (stun_read_response((const uint8_t *)data, n, id, &family, ip, &port)) {
        g_accept[T_STUN]++;
        CHECK(n >= 20 && (family == 4 || family == 6) && memcmp(id, data + 8, sizeof id) == 0);
    }
}

static void check_url(const pmw_url *u)
{
    size_t i, n = strlen(u->path);
    CHECK(u->port > 0 && n > 0 && n < PMW_PATH_MAX && u->path[0] == '/');
    for (i = 0; i < n; i++) /* nothing that could end the request line */
        CHECK(u->path[i] > ' ' && u->path[i] < 0x7f);
}

static void fuzz_router(const char *data, size_t n)
{
    static const char *const names[] = {"NewExternalIPAddress", "NewLeaseDuration", "errorCode", "URLBase"};
    slice in = slice_make(data, n), out;
    pmw_reply r;
    pmw_url u, base;
    pmw_service s[PMW_SERVICE_TYPES];
    pmw_http h;
    udp_addr a;
    size_t cut = rnd(n + 1u);
    int i, k;
    if (pmw_reply_parse(&r, (const uint8_t *)data, n) != PMW_NOTHING)
        g_accept[T_ROUTER]++;
    CHECK(r.kind >= PMW_NOTHING && r.kind <= PMW_PMP_ADDRESS);
    if (pmw_search_location(in, &out) == 0)
        CHECK(within(out, data, n));
    if (pmw_url_parse(&u, in) == 0)
        check_url(&u);
    CHECK(pmw_url_parse(&base, slice_cstr("http://192.168.1.1:5000/a/b.xml")) == 0);
    if (pmw_url_resolve(&u, &base, in) == 0)
        check_url(&u);
    k = pmw_services(in, &base, s, PMW_SERVICE_TYPES);
    CHECK(k >= 0 && k <= PMW_SERVICE_TYPES);
    for (i = 0; i < k; i++) {
        CHECK(s[i].type >= 0 && s[i].type < PMW_SERVICE_TYPES);
        check_url(&s[i].control);
    }
    for (i = 0; i < 4; i++)
        if (pmw_xml_text(in, names[i], &out) == 0)
            CHECK(within(out, data, n));
    (void)pmw_ip4_parse(&a, in);
    pmw_http_init(&h);
    buf_put(&h.in, data, cut);
    i = pmw_http_step(&h, 0);
    if (i == 0) {
        buf_put(&h.in, data + cut, n - cut);
        i = pmw_http_step(&h, 1);
    }
    if (i == 1) {
        g_accept[T_ROUTER]++;
        CHECK(within(h.body, h.in.p, h.in.len));
        (void)pmw_call_result(h.status, h.body, "AddPortMapping");
    }
    pmw_http_free(&h);
}

/* ---- targets: v2 messages and the FSD mapping ------------------------------ */

/* A resolver that knows every callsign it is asked about (ids are handed out
 * in order and forgotten after each input), so mutated lines reach the
 * mappers instead of stopping at UNRESOLVED. */
#define FUZZ_CS_MAX 256
static char g_cs[FUZZ_CS_MAX][16];
static size_t g_ncs;

static int fz_to_session(void *user, slice cs, uint64_t *out)
{
    size_t i;
    (void)user;
    for (i = 0; i < g_ncs; i++) {
        if (slice_eq_cstr(cs, g_cs[i])) {
            *out = 0x0001000000000000ull + i + 1u;
            return 0;
        }
    }
    if (rnd(32) == 0 || g_ncs >= FUZZ_CS_MAX || cs.n >= sizeof g_cs[0])
        return -1; /* sometimes nobody has it */
    memcpy(g_cs[g_ncs], cs.p, cs.n);
    g_cs[g_ncs][cs.n] = '\0';
    *out = 0x0001000000000000ull + ++g_ncs;
    return 0;
}

static int fz_to_callsign(void *user, uint64_t sid, char *out, size_t cap)
{
    size_t i = (size_t)(sid - 0x0001000000000000ull), n;
    (void)user;
    if (sid <= 0x0001000000000000ull || i > g_ncs) {
        /* an unknown session: invent a callsign for it, or fail */
        if (rnd(4) == 0 || cap < 8)
            return -1;
        memcpy(out, "ZZ", 2);
        for (n = 2; n < 8; n++)
            out[n] = (char)('A' + (sid >> (4 * n)) % 26u);
        return 8;
    }
    n = strlen(g_cs[i - 1]);
    if (n > cap)
        return -1;
    memcpy(out, g_cs[i - 1], n);
    return (int)n;
}

static v2_fsdmap g_map;
static v2_fsd_result g_res;

/* A rendered FSD line is one well-formed line no longer than FSD allows. */
static void check_rendered(const buf *b, size_t start, int rc)
{
    slice line;
    fsd_packet p;
    if (rc != 1) {
        CHECK(b->len == start);
        CHECK(rc == 0 || rc == V2_FSD_MALFORMED || rc == V2_FSD_UNRESOLVED || rc == V2_FSD_NOSPACE);
        return;
    }
    CHECK(b->len >= start + 3 && b->len - start <= FSD_MAX_LINE + 2u);
    line = slice_make(b->p + start, b->len - start - 2);
    CHECK(memcmp(b->p + b->len - 2, "\r\n", 2) == 0);
    CHECK(memchr(line.p, '\r', line.n) == NULL && memchr(line.p, '\n', line.n) == NULL);
    CHECK(memchr(line.p, '\0', line.n) == NULL);
    CHECK(fsd_parse(line, &p) == 0);
}

/* Raft messages and configurations (src/cluster/raft_wire.c): decoding
 * never reads outside the input, and whatever decodes re-encodes to the
 * same bytes. */
static void fuzz_raft(const char *data, size_t n)
{
    static raft_entry ents[64];
    const unsigned char *u = (const unsigned char *)data;
    raft_msg m;
    raft_conf c;
    buf b;
    uint32_t i;
    int st = raft_msg_decode(u, n, &m, ents, 1u + (size_t)rnd(64));
    CHECK(st == RAFT_OK || st == RAFT_EINVAL || st == RAFT_ETOOBIG);
    if (st == RAFT_OK) {
        g_accept[T_RAFT]++;
        for (i = 0; i < m.n_entries; i++) {
            CHECK(m.entries[i].index == m.index + 1 + i && m.entries[i].term <= m.term);
            if (m.entries[i].len)
                CHECK(within(slice_make((const char *)m.entries[i].data, m.entries[i].len), data, n));
        }
        if (m.chunk_len)
            CHECK(within(slice_make((const char *)m.chunk, m.chunk_len), data, n));
        buf_init(&b, n + 16u);
        CHECK(raft_msg_encode(&m, &b) == RAFT_OK);
        CHECK(!b.err && b.len == n && memcmp(b.p, data, n) == 0);
        buf_free(&b);
    }
    if (raft_conf_decode(u, n, &c) == RAFT_OK) {
        CHECK(raft_conf_valid(&c));
        buf_init(&b, n + 16u);
        CHECK(raft_conf_encode(&c, &b) == RAFT_OK);
        CHECK(!b.err && b.len == n && memcmp(b.p, data, n) == 0);
        buf_free(&b);
    }
}

static void fuzz_v2msg(const char *data, size_t n)
{
    static char again[V2_MSG_MAX + 16];
    v2_msg m, m2;
    v2_resolver r;
    buf b;
    size_t len = 0;
    int st = v2_msg_decode(slice_make(data, n), &m);
    CHECK(st <= 0 && st >= V2_MSG_NOSPACE);
    if (st == V2_MSG_UNKNOWN) {
        CHECK(!v2_msg_known(m.type) && m.type != 0);
        CHECK(within(m.ext, data, n));
        return;
    }
    if (st != V2_MSG_OK)
        return;
    g_accept[T_V2MSG]++;
    CHECK(v2_msg_known(m.type));
    CHECK(within(m.ext, data, n));
    /* lossless: what decodes re-encodes to the same bytes */
    CHECK(v2_msg_check(&m, &len) == 0 && len == n);
    buf_init(&b, V2_MSG_MAX + 16u);
    CHECK(v2_msg_encode(&b, &m) == 0);
    CHECK(b.len == n && memcmp(b.p, data, n) == 0);
    memcpy(again, b.p, b.len);
    CHECK(v2_msg_decode(slice_make(again, b.len), &m2) == 0 && m2.type == m.type);
    /* a short buffer: NOSPACE, nothing appended */
    {
        buf small;
        buf_init(&small, rnd(n + 1));
        st = v2_msg_encode(&small, &m);
        CHECK(st == 0 ? small.len == n : (st == V2_MSG_NOSPACE && small.len == 0));
        buf_free(&small);
    }
    /* rendering for an FSD client never breaks framing */
    memset(&r, 0, sizeof r);
    r.to_session = fz_to_session;
    r.to_callsign = fz_to_callsign;
    r.self = rnd(4) ? 0x0001000000000001ull : 0;
    g_ncs = 0;
    v2_fsdmap_init(&g_map, &r, NULL);
    g_map.di_challenge = slice_cstr("0123abcd");
    buf_reset(&b);
    buf_puts(&b, "x");
    check_rendered(&b, 1, v2_fsd_from_v2(&g_map, &m, &b));
    buf_free(&b);
}

/* ---- targets: v2 STATE and DEMAND bodies ------------------------------------- */

static int hexval(int c);

/* A valid baseline with the given seq for a delta record. */
static void fz_base(const v2_state_rec *rec, v2_motion *b)
{
    memset(b, 0, sizeof *b);
    b->seq = rec->base_seq;
    b->t0 = rec->m.t0 - (uint32_t)rnd(400000);
    b->kind = (uint8_t)rnd(4);
    b->flags = (uint8_t)(rnd(4) == 0 ? V2_MF_ON_GROUND : 0);
    b->lat = (uint32_t)(rnd64() % 0x80000001ull);
    b->lon = (uint32_t)rnd64();
    b->alt = (int32_t)rnd(1000000);
    b->hdg = (uint16_t)rnd64();
    b->pitch = (int16_t)(int32_t)(rnd(4096) - 2048);
    b->bank = (int16_t)(int32_t)(rnd(8192) - 4096);
    b->vn = (int32_t)rnd(60000) - 30000;
    b->ve = (int32_t)rnd(60000) - 30000;
    b->vu = (int32_t)rnd(4000) - 2000;
    b->yaw_rate = (int32_t)rnd(20000) - 10000;
    b->acc_along = (int32_t)rnd(1000) - 500;
    b->acc_vert = (int32_t)rnd(1000) - 500;
    b->roll_rate = (int32_t)rnd(40000) - 20000;
    b->pitch_rate = (int32_t)rnd(10000) - 5000;
    b->disc.flaps = (uint8_t)rnd(101);
    v2_motion_canon(b);
}

static void fuzz_v2state(const char *data, size_t n)
{
    static uint8_t again[MAX_INPUT + V2_STATE_RECORD_MAX];
    const uint8_t *p = (const uint8_t *)data;
    v2_state_reader rd;
    v2_state_writer w;
    v2_state_rec rec;
    int r, exact = 1;
    if (v2_state_open(&rd, p, n) != 0) {
        CHECK(n < V2_STATE_HEADER || p[4] == 0);
        return;
    }
    v2_state_begin(&w, again, sizeof again, rd.tref);
    while ((r = v2_state_next(&rd, &rec)) == 1) {
        v2_motion out, base;
        CHECK(rd.pos <= n && rec.handle <= V2_HANDLE_MAX);
        if (!rec.delta) {
            CHECK(v2_state_resolve(&rec, NULL, NULL, &out) == 0 && v2_motion_valid(&out));
            CHECK(v2_state_put_full(&w, rec.handle, &rec.m, rec.has_disc) == 0);
            continue;
        }
        CHECK(rec.base_seq != rec.m.seq);
        fz_base(&rec, &base);
        CHECK(v2_state_resolve(&rec, NULL, NULL, &out) == -1);
        if (v2_state_resolve(&rec, &base, NULL, &out) != 0) {
            exact = 0; /* this baseline puts the result out of range */
            continue;
        }
        CHECK(v2_motion_valid(&out) && out.seq == rec.m.seq && out.t0 == rec.m.t0);
        CHECK(v2_state_put_delta(&w, rec.handle, &out, &base, rec.has_disc) == 0);
    }
    CHECK(r == 0 || r == -1);
    if (r == 0 && exact) {
        g_accept[T_V2STATE]++;
        CHECK(v2_state_end(&w) == n && memcmp(again, p, n) == 0);
    }
}

static void fuzz_v2demand(const char *data, size_t n)
{
    static uint8_t again[MAX_INPUT + V2_DEMAND_RECORD_MAX];
    const uint8_t *p = (const uint8_t *)data;
    v2_demand_reader rd;
    v2_demand_writer w;
    v2_demand d;
    uint32_t h;
    int r;
    if (v2_demand_open(&rd, p, n) != 0)
        return;
    v2_demand_begin(&w, again, sizeof again);
    while ((r = v2_demand_next(&rd, &h, &d)) == 1) {
        CHECK(v2_demand_valid(&d) && h <= V2_HANDLE_MAX);
        CHECK(v2_demand_put(&w, h, &d) == 0);
    }
    if (r == 0) {
        g_accept[T_V2DEMAND]++;
        CHECK(v2_demand_end(&w) == n && memcmp(again, p, n) == 0);
    }
}

/* ---- target: v2 VOICE bodies and recordings ------------------------------------ */

static int same_audio(const v2_voice_audio *a, const v2_voice_audio *b)
{
    unsigned i;
    if (a->seq != b->seq || a->n != b->n)
        return 0;
    for (i = 0; i < a->n; i++)
        if (!slice_eq(a->frame[i], b->frame[i]))
            return 0;
    return 1;
}

static void check_audio(const v2_voice_audio *a, const char *data, size_t n)
{
    unsigned i;
    CHECK(a->n <= 2);
    for (i = 0; i < a->n; i++)
        CHECK(a->frame[i].n >= 1 && a->frame[i].n <= V2_VOICE_FRAME_MAX && within(a->frame[i], data, n));
}

static void fuzz_v2voice(const char *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint8_t again[V2_VOICE_DOWN_MAX];
    v2_voice_up up;
    v2_voice_down down;
    size_t len, pos = 0;
    slice frame;
    buf b;
    int r;
    if (v2_voice_up_decode(p, n, &up) == 0) {
        v2_voice_heard heard[V2_VOICE_HEARD_MAX];
        size_t i, k = 1 + rnd(V2_VOICE_HEARD_MAX), first = rnd(32);
        uint16_t tx = (uint16_t)(1 + rnd(65535));
        g_accept[T_V2VOICE]++;
        CHECK(n <= V2_VOICE_UP_MAX && up.radios != 0);
        check_audio(&up.audio, data, n);
        len = v2_voice_up_encode(again, sizeof again, up.gen, up.radios, &up.audio);
        CHECK(len == n && memcmp(again, p, n) == 0);
        CHECK(v2_voice_up_encode(again, n - 1, up.gen, up.radios, &up.audio) == 0);
        /* as a server forwards it */
        CHECK(within(up.tail, data, n) && up.tail.p + up.tail.n == data + n && up.tail.n <= V2_VOICE_TAIL_MAX);
        for (i = 0; i < k; i++) {
            heard[i].radio = (uint8_t)((first + i) % 32u);
            heard[i].quality = (uint8_t)(V2_VOICE_QUALITY_MIN + rnd(230));
        }
        len = v2_voice_put_head(again, V2_VOICE_HEAD_MAX, tx, up.audio.n, (int)rnd(2), heard, k);
        CHECK(len == 3 + 2 * k);
        memcpy(again + len, up.tail.p, up.tail.n);
        CHECK(v2_voice_down_decode(again, len + up.tail.n, &down) == 0);
        CHECK(down.tx == tx && down.nheard == k && memcmp(down.heard, heard, 2 * k) == 0);
        CHECK(same_audio(&up.audio, &down.audio));
        /* and with the frame before it, of a transmission this one goes on with */
        {
            static v2_voice_run run;
            v2_voice_tails t;
            v2_voice_audio a;
            uint16_t was = run.top;
            int had = run.seen != 0;
            if (rnd(4) == 0)
                run.top = (uint16_t)(up.audio.seq - 1u + rnd(4) - rnd(4));
            else if (rnd(8) == 0)
                v2_voice_run_init(&run);
            had = had && run.seen != 0;
            was = run.top;
            if (v2_voice_forward(&run, &up.audio, up.tail, &t) == 0) {
                CHECK(up.audio.n != 0 && had);
            } else {
                CHECK(t.one.p != NULL || t.two.p != NULL);
                CHECK(run.seen != 0 || up.audio.n == 0);
                /* never back; a packet of two that jumps as far ahead as numbers go ends one further */
                CHECK(!had || (uint16_t)(run.top - was) <= (up.audio.n == 2 ? 0x8000u : 0x7fffu));
                for (i = 1; i <= 2; i++) {
                    slice tail = i == 1 ? t.one : t.two;
                    if (tail.p == NULL)
                        continue;
                    CHECK(tail.n <= V2_VOICE_TAIL_MAX);
                    len = v2_voice_put_head(again, V2_VOICE_HEAD_MAX, tx, i == 1 ? t.one_frames : 2u, 0, heard, 1);
                    memcpy(again + len, tail.p, tail.n);
                    CHECK(v2_voice_down_decode(again, len + tail.n, &down) == 0);
                    a = down.audio;
                    CHECK(a.n == (i == 1 ? t.one_frames : 2u));
                    CHECK(a.n == 0 || v2_voice_run_add(&run, &a) == 0); /* all of it was taken in */
                }
            }
        }
    }
    if (v2_voice_down_decode(p, n, &down) == 0) {
        g_accept[T_V2VOICE]++;
        CHECK(n <= V2_VOICE_DOWN_MAX && down.tx != 0);
        check_audio(&down.audio, data, n);
        len = v2_voice_put_head(again, sizeof again, down.tx, down.audio.n, down.coupled, down.heard, down.nheard);
        CHECK(len != 0);
        len += v2_voice_put_tail(again + len, sizeof again - len, &down.audio);
        CHECK(len == n && memcmp(again, p, n) == 0);
    }
    buf_init(&b, n + 1);
    while ((r = v2_voice_rec_next(slice_make(data, n), &pos, &frame)) == 1) {
        CHECK(within(frame, data, n) && pos <= n);
        CHECK(v2_voice_rec_put(&b, frame) == 0);
        CHECK(b.len == pos && memcmp(b.p, data, pos) == 0);
    }
    CHECK(r == -1 || (r == 0 && pos == n));
    buf_free(&b);
}

static void check_radios(const v2srv_voice_radio *r, size_t n)
{
    size_t i;
    CHECK(n <= VW_RADIOS);
    for (i = 0; i < n; i++) {
        CHECK(r[i].freq_khz != 0 && r[i].nplaces <= VW_PLACES);
        CHECK(r[i].nplaces == 0 || r[i].place != NULL);
    }
}

static void fuzz_ctlvoice(const char *data, size_t n)
{
    static vw_room room, room2;
    const uint8_t *p = (const uint8_t *)data;
    uint8_t one[VW_INFO_MAX], two[VW_INFO_MAX];
    v2srv_voice_tx t, u;
    ctl_hello h;
    vw_rec r;
    size_t k, m, pos = VW_HEAD, a, b;
    uint32_t inc;
    uint16_t number;
    int rc;
    if (vw_info_get(p, n, &room, &t) == 0) {
        g_accept[T_CTLVOICE]++;
        CHECK(t.session != 0 && t.nradios > 0 && (t.label == NULL || strlen(t.label) <= V2_LABEL_MAX));
        check_radios(t.radio, t.nradios);
        a = vw_info_put(one, sizeof one, &t);
        CHECK(a > 0 && a <= n); /* a place twice, or one nobody has, is not written again */
        CHECK(vw_info_get(one, a, &room2, &u) == 0);
        CHECK(u.session == t.session && u.nradios == t.nradios && u.kind == t.kind && u.recording == t.recording);
        b = vw_info_put(two, sizeof two, &u);
        CHECK(b == a && memcmp(one, two, a) == 0);
    }
    if (vw_radios_get(p, n, &room, &k) == 0) {
        static vw_table t1;
        g_accept[T_CTLVOICE]++;
        CHECK(vw_radios_table(p, n, &t1) == 0 && t1.nradios == k && t1.nplaces <= VW_PLACES);
        check_radios(room.radio, k);
        a = vw_radios_put(one, sizeof one, room.radio, k);
        CHECK(a > 0 && a <= n);
        CHECK(vw_radios_get(one, a, &room2, &m) == 0 && m == k);
        b = vw_radios_put(two, sizeof two, room2.radio, m);
        CHECK(b == a && memcmp(one, two, a) == 0);
    }
    if (vw_head_get(p, n, &inc, &number) == 0) {
        g_accept[T_CTLVOICE]++;
        vw_head_put(one, inc, number);
        CHECK(memcmp(one, p, VW_HEAD) == 0);
        while ((rc = vw_rec_get(p, n, &pos, &r)) == 1) {
            CHECK(r.body + r.n == p + pos && pos <= n);
            vw_rec_put(one, r.kind, r.tx, r.n);
            CHECK(memcmp(one, r.body - VW_REC, VW_REC) == 0);
        }
        CHECK(rc == -1 || (rc == 0 && pos == n));
    }
    if (n >= VW_CELL) {
        vw_cell c;
        vw_cell_get(p, &c);
        vw_cell_put(one, &c);
        CHECK(memcmp(one, p, VW_CELL) == 0);
    }
    if (n >= VW_MUTE) {
        vw_mute w;
        vw_mute_get(p, &w);
        vw_mute_put(one, &w);
        CHECK(memcmp(one, p, VW_MUTE) == 0);
    }
    if (ctl_hello_decode(p, n, &h) == 0) {
        g_accept[T_CTLVOICE]++;
        CHECK(ctl_hello_encode(&h, one, sizeof one) == CTL_HELLO_LEN && memcmp(one, p, CTL_HELLO_MIN) == 0);
    }
}

static int fz_canonical(fsd_type t)
{
    switch (t) {
    case FSD_ADD_ATC: case FSD_ADD_PILOT: case FSD_DELETE_ATC: case FSD_DELETE_PILOT: case FSD_CLIENT_IDENT:
    case FSD_SERVER_IDENT: case FSD_KILL: case FSD_SECONDARY_VIS: return 1;
    default: return 0;
    }
}

static void fuzz_v2fsd(const char *data, size_t n)
{
    static char enc[V2_MSG_MAX];
    static buf scratch, out;
    static int init;
    v2_resolver r;
    v2_msg m;
    size_t en;
    int rc;
    if (!init) {
        buf_init(&scratch, FSD_MAX_LINE + 2u);
        buf_init(&out, 2u * FSD_MAX_LINE + 16u);
        init = 1;
    }
    /* one line: the seeds end in CRLF */
    if (n >= 2 && data[n - 2] == '\r' && data[n - 1] == '\n')
        n -= 2;
    memset(&r, 0, sizeof r);
    r.to_session = fz_to_session;
    r.to_callsign = fz_to_callsign;
    g_ncs = 0;
    {
        slice src = slice_make(data, n);
        fsd_packet p;
        if (n <= FSD_MAX_LINE && fsd_parse(src, &p) == 0 && fz_to_session(NULL, fsd_source(&p), &r.self) != 0)
            r.self = 0;
    }
    v2_fsdmap_init(&g_map, &r, rnd(8) ? &scratch : NULL);
    rc = v2_fsd_to_v2(&g_map, slice_make(data, n), &g_res);
    switch (rc) {
    case V2_FSD_MSG:
        g_accept[T_V2FSD]++;
        CHECK(v2_msg_check(&g_res.msg, &en) == 0);
        buf_reset(&out);
        CHECK(v2_msg_encode(&out, &g_res.msg) == 0 && out.len == en);
        memcpy(enc, out.p, en);
        CHECK(v2_msg_decode(slice_make(enc, en), &m) == 0);
        buf_reset(&out);
        rc = v2_fsd_from_v2(&g_map, &m, &out);
        check_rendered(&out, 0, rc);
        /* modelled and tunnelled lines come back byte for byte */
        if (g_map.scratch && !fz_canonical(g_res.fsd)) {
            size_t ln = n && data[n - 1] == '\0' ? n - 1 : n; /* one trailing NUL is dropped */
            CHECK(rc == 1 && out.len == ln + 2 && memcmp(out.p, data, ln) == 0);
        }
        break;
    case V2_FSD_POSITION: {
        v2_fsd_position p1 = g_res.pos;
        static char cs[16];
        CHECK(v2_label_valid(g_res.callsign));
        memcpy(cs, g_res.callsign.p, g_res.callsign.n);
        buf_reset(&out);
        CHECK(v2_fsd_put_position(&out, slice_make(cs, g_res.callsign.n), &p1) == 0);
        check_rendered(&out, 0, 1);
        memcpy(enc, out.p, out.len - 2);
        CHECK(v2_fsd_to_v2(&g_map, slice_make(enc, out.len - 2), &g_res) == V2_FSD_POSITION);
        CHECK(g_res.pos.lat_e7 == p1.lat_e7 && g_res.pos.lon_e7 == p1.lon_e7 && g_res.pos.pbh == p1.pbh);
        if (p1.kind != V2_POS_PILOT)
            CHECK(memcmp(&g_res.pos, &p1, sizeof p1) == 0);
        break;
    }
    case V2_FSD_UNRESOLVED:
        CHECK(g_res.callsign.n > 0 && within(g_res.callsign, data, n));
        break;
    default:
        CHECK(rc == V2_FSD_LOCAL || rc == V2_FSD_MALFORMED);
        break;
    }
}

/* ---- corpus and mutation --------------------------------------------------- */

static void add_seed(int target, const char *p, size_t n)
{
    blob *s;
    if (g_nseeds[target] >= MAX_SEEDS || n > MAX_INPUT)
        return;
    s = &g_seeds[target][g_nseeds[target]++];
    s->p = malloc(n ? n : 1);
    if (s->p == NULL) {
        g_nseeds[target]--;
        return;
    }
    memcpy(s->p, p, n);
    s->n = n;
}

static void add_seed_cstr(int target, const char *s) { add_seed(target, s, strlen(s)); }

static size_t mutate(char *buf_, size_t n, int target);

/* ---- targets: the sweatbox's commands and saved sessions ------------------- */

/* Two runways that cross, a taxiway along one and one across, stands. */
static const char SWEATBOX_APT[] =
    "icao=EITT\nmagnetic variation=2\nfield elevation=100\npattern elevation=1100\npattern size=1\n"
    "initial climb props=3000\ninitial climb jets=4000\njet airlines=EIN,RYR\nturboprop airlines=EAI\nregistration=E\n"
    "[RUNWAY 09/27]\ndisplaced threshold=0/300\nturnoff=right\n53.42 -6.28\n53.42 -6.27\n53.42 -6.26\n53.42 -6.25\n"
    "[RUNWAY 01/19]\nturnoff=none\n53.413 -6.27\n53.42 -6.27\n53.43 -6.27\n"
    "[TAXIWAY A]\n53.418 -6.28\n53.418 -6.27\n53.418 -6.26\n53.418 -6.25\n"
    "[TAXIWAY B]\n53.42 -6.28\n53.418 -6.28\n53.416 -6.28\n[TAXIWAY C]\n53.42 -6.26\n53.418 -6.26\n53.416 -6.26\n"
    "[TAXIWAY D]\n53.42 -6.25\n53.418 -6.25\n[HOLD H1]\n53.419 -6.26\n"
    "[PARKING 1]\n53.4155 -6.28\n[PARKING 2]\n53.4155 -6.26\n[PARKING 3]\n53.4155 -6.262\n";

static void sweatbox_text(const char *line)
{
    CHECK(v2_text_valid(slice_cstr(line)));
}

static void sweatbox_said(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    (void)ud;
    (void)kind;
    (void)id;
    (void)khz;
    sweatbox_text(text);
}

/* With the navigation data of the invented world, which is around that airport too. */
static const sbx_nav *sweatbox_nav(void)
{
    static const sbx_nav *n;
    if (n == NULL)
        n = nav_world();
    CHECK(n != NULL);
    return n;
}

/* The same airport 30 miles to the north, by the name of EITU. */
static sbx_field *sweatbox_second(void)
{
    static sbx_field *f;
    if (f == NULL) {
        char text[sizeof SWEATBOX_APT], err[200], *p = text;
        memcpy(text, SWEATBOX_APT, sizeof text);
        memcpy(strstr(text, "EITT"), "EITU", 4);
        while ((p = strstr(p, "\n53.4")) != NULL)
            *(p += 4) = '9';
        f = sbx_field_make(slice_cstr(text), 0, err, sizeof err);
        CHECK(f != NULL);
    }
    return f;
}

static int sweatbox_name(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1])
{
    (void)ctx;
    snprintf(name, SBX_LAYOUT_NAME_MAX + 1u, "%s 0123456789abcdef", sbx_field_apt(f)->icao);
    return 1;
}

static sbx_field *sweatbox_layout(void *ctx, const char *icao, const char *name) /* it is there, or gone */
{
    (void)ctx;
    (void)name;
    return rnd(2) && strcmp(icao, "EITU") == 0 ? sbx_field_keep(sweatbox_second()) : NULL;
}

static sbx_sim *sweatbox_new(void)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    char err[200];
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 7;
    cfg.max_aircraft = 40;
    cfg.say = sweatbox_said;
    s = sbx_sim_new(&cfg);
    /* As the server does it: with the file, which a saved session then has as it is. */
    CHECK(s != NULL && sbx_sim_set_airport_file(s, slice_cstr(SWEATBOX_APT), err, sizeof err) == 0);
    CHECK(sbx_sim_add_field(s, sweatbox_second(), err, sizeof err) == 0); /* as long as nothing is there, it is not saved */
    sbx_sim_set_nav(s, sweatbox_nav(), "world");
    sbx_sim_wind_source(s, 1);
    return s;
}

static void sweatbox_line(void *ctx, const char *line)
{
    size_t *n = ctx;
    (*n)++;
    if (g_replay)
        fprintf(stderr, "    %s\n", line);
    sweatbox_text(line);
}

static void sweatbox_sane(const sbx_sim *s)
{
    size_t i;
    for (i = 0; i < sbx_sim_count(s); i++) {
        const sbx_ac *a = sbx_sim_at(s, i);
        CHECK(a->id != 0 && sbx_sim_get(s, a->id) == a && a->callsign[0] != '\0');
        CHECK(isfinite(a->pos.lat) && isfinite(a->pos.lon) && fabs(a->pos.lat) <= 90.0 && fabs(a->pos.lon) <= 360.0);
        CHECK(isfinite(a->alt_ft) && a->alt_ft > -6000.0 && a->alt_ft < 110000.0);
        CHECK(isfinite(a->gs_kt) && a->gs_kt >= 0.0 && a->gs_kt < 1100.0 && isfinite(a->vs_fpm) && fabs(a->vs_fpm) < 21000.0);
        CHECK(a->hdg >= 0.0 && a->hdg <= 360.0 && a->track >= 0.0 && a->track <= 360.0);
        CHECK(isfinite(a->pitch) && isfinite(a->bank) && fabs(a->bank) < 91.0 && isfinite(a->turn_dps));
        CHECK(a->st > 0 && a->st < SBX_ST_COUNT && a->status[0] != '\0');
        sweatbox_text(a->status);
        sweatbox_text(a->todo);
        sweatbox_text(a->on);
        sweatbox_text(a->type);
        sweatbox_text(a->route);
        sweatbox_text(a->remarks);
    }
}

static void sweatbox_same(const sbx_sim *s)
{
    sbx_sim_config cfg;
    sbx_sim *b;
    buf x, y;
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    b = sbx_sim_new(&cfg);
    CHECK(b != NULL);
    buf_init(&x, 1u << 22);
    buf_init(&y, 1u << 22);
    CHECK(sbx_sim_save(s, &x) == 0);
    if (sbx_sim_load(b, buf_slice(&x), err, sizeof err) != 0) {
        fprintf(stderr, "fuzz: %s\n", err);
        fail("a saved session loads", __LINE__);
    }
    CHECK(sbx_sim_save(b, &y) == 0);
    if (x.len != y.len || memcmp(x.p, y.p, x.len) != 0) {
        size_t i = 0;
        while (i < x.len && i < y.len && x.p[i] == y.p[i])
            i++;
        i = i > 30u ? i - 30u : 0;
        fprintf(stderr, "fuzz: \"%.60s\" is now \"%.60s\"\n", x.p + i, y.p + i);
        fail("a session that was read again is the same", __LINE__);
    }
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(b);
}

/* The next part of a line, up to a '|', as a string of its own. */
static char *sweatbox_part(char **p)
{
    char *q = *p, *e = strchr(q, '|');
    *p = e != NULL ? e + 1 : q + strlen(q);
    if (e != NULL)
        *e = '\0';
    return q;
}

static int sweatbox_number(char **p)
{
    int v = 0;
    (void)slice_to_int(slice_cstr(sweatbox_part(p)), -2147483647, 2147483647, &v);
    return v;
}

/* A flight plan changed on the network, and a scenario, with anything in them:
 * nothing has looked at them before. */
static void sweatbox_amend(sbx_sim *s, char *p)
{
    char *v[6];
    int cruise = sweatbox_number(&p);
    size_t i, n = sbx_sim_count(s);
    for (i = 0; i < 6; i++)
        v[i] = sweatbox_part(&p);
    if (n > 0)
        (void)sbx_sim_amend(s, sbx_sim_at(s, (size_t)(unsigned)cruise % n)->id, v[0], v[1], v[2], cruise, v[3][0], v[4], v[5]);
}

static void sweatbox_scenario(sbx_sim *s, char *p)
{
    sbx_air air;
    sbx_air_entry e;
    sbx_issues is;
    size_t i;
    sbx_air_init(&air);
    memset(&e, 0, sizeof e);
    e.is_ac = 1;
    sbx_acdef_init(&e.ac);
#define PART(field) snprintf(e.ac.field, sizeof e.ac.field, "%s", sweatbox_part(&p))
    PART(callsign);
    PART(at_name);
    PART(type);
    PART(remarks);
    PART(route);
#undef PART
    e.ac.at = SBX_AT_PARKING;
    e.ac.cruise_ft = sweatbox_number(&p);
    e.ac.squawk = sweatbox_number(&p);
    e.ac.delay_s = sweatbox_number(&p);
    e.ac.engine = *p != '\0' ? *p++ : 'J';
    e.ac.rules = *p != '\0' ? *p++ : 'I';
    e.ac.mode = *p != '\0' ? *p++ : 'N';
    for (i = 0; i < SBX_AIR_MAX_DO && *p != '\0'; i++)
        e.ac.cmd[e.ac.ncmd++] = sweatbox_part(&p);
    if (sbx_type_find(e.ac.type) == NULL)
        snprintf(e.ac.type, sizeof e.ac.type, "A320");
    air.e = &e;
    air.n = 1;
    sbx_issues_init(&is);
    (void)sbx_sim_add_scenario(s, &air, &is);
    for (i = 0; i < is.n; i++)
        sweatbox_text(is.v[i].text);
    sbx_issues_free(&is);
}

static int sweatbox_stop(void *ctx)
{
    (void)ctx;
    return 0;
}

static int g_pieces; /* carry out what is due one by one */

static void sweatbox_step(sbx_sim *s)
{
    if (!g_pieces)
        sbx_sim_step(s);
    else
        while (!sbx_sim_step_some(s, sweatbox_stop, NULL)) {}
}

/* Each line is a command for one of the aircraft; "wait N" lets time pass. */
static void sweatbox_run(sbx_sim *s, slice text, int check)
{
    char line[SBX_LINE_MAX + 80u];
    uint32_t turn = 0;
    int done = 0;
    while (text.n > 0) {
        size_t n = 0, k, lines = 0;
        int rc, i, secs;
        while (n < text.n && text.p[n] != '\n')
            n++;
        k = n < sizeof line - 1u ? n : sizeof line - 1u;
        for (i = 0; (size_t)i < k; i++)
            line[i] = (unsigned char)text.p[i] < 0x20 || text.p[i] == 0x7f ? ' ' : text.p[i]; /* the server lets no others by */
        line[k] = '\0';
        text = slice_drop(text, n + 1u);
        if (strncmp(line, "wait ", 5) == 0 && slice_to_int(slice_cstr(line + 5), 0, 300, &secs) == 0) {
            for (i = 0; i < secs * 5; i++)
                sweatbox_step(s);
            continue;
        }
        if (strncmp(line, "amend ", 6) == 0) {
            sweatbox_amend(s, line + 6);
            continue;
        }
        if (strncmp(line, "scenario ", 9) == 0) {
            sweatbox_scenario(s, line + 9);
            continue;
        }
        n = sbx_sim_count(s);
        if (g_replay)
            fprintf(stderr, "%s: %s\n", n > 0 ? sbx_sim_at(s, turn % n)->callsign : "-", line);
        rc = sbx_sim_command(s, n > 0 ? sbx_sim_at(s, turn++ % n)->id : 0, line, sweatbox_line, &lines);
        CHECK(rc == 0 || (rc == -1 && lines == 1));
        done += rc == 0;
        for (i = 0; i < 5; i++) {
            if (g_replay)
                sweatbox_same(s);
            sweatbox_step(s);
        }
        if (check)
            sweatbox_sane(s);
    }
    if (done > 0 && check)
        g_accept[T_SWEATBOX]++;
}

static void sweatbox_fly(sbx_sim *s, const char *data, size_t n)
{
    size_t lines = 0;
    int i;
    CHECK(sbx_sim_command(s, 0, "add v s p @1", sweatbox_line, &lines) == 0);
    CHECK(sbx_sim_command(s, 0, "add i l j 27 6", sweatbox_line, &lines) == 0);
    CHECK(sbx_sim_command(s, 0, "add v s p -90 4 1500", sweatbox_line, &lines) == 0);
    sweatbox_run(s, slice_make(data, n), 1);
    for (i = 0; i < 300; i++)
        sweatbox_step(s);
    sweatbox_sane(s);
    sweatbox_same(s);
}

static void fuzz_sweatbox(const char *data, size_t n)
{
    sbx_sim *s = sweatbox_new(), *t;
    buf x, y;
    sweatbox_fly(s, data, n);
    if (g_replay || rnd(4) == 0) { /* in pieces it comes out the same */
        t = sweatbox_new();
        g_pieces = 1;
        sweatbox_fly(t, data, n);
        g_pieces = 0;
        buf_init(&x, 1u << 22);
        buf_init(&y, 1u << 22);
        CHECK(sbx_sim_save(s, &x) == 0 && sbx_sim_save(t, &y) == 0);
        CHECK(slice_eq(buf_slice(&x), buf_slice(&y)));
        buf_free(&x);
        buf_free(&y);
        sbx_sim_free(t);
    }
    sbx_sim_free(s);
}

static void fuzz_session(const char *data, size_t n)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    char err[200] = "";
    sbx_wind_need need;
    int i;
    memset(&cfg, 0, sizeof cfg);
    s = sbx_sim_new(&cfg);
    CHECK(s != NULL);
    if (sbx_sim_load_with(s, slice_make(data, n), sweatbox_layout, NULL, err, sizeof err) != 0) {
        CHECK(err[0] != '\0' && sbx_sim_count(s) == 0 && sbx_sim_airport(s) == NULL);
        sbx_sim_free(s);
        return;
    }
    g_accept[T_SESSION]++;
    sweatbox_same(s);
    if (rnd(2) && sbx_sim_wind_need(s, 1767268800, &need) && need.nstation > 0)
        sbx_sim_wind_report(s, need.station[0], slice_cstr("EITT 011200Z 27015G25KT"), 1767268800);
    sbx_sim_set_paused(s, 0);
    for (i = 0; i < 200; i++)
        sbx_sim_step(s);
    sweatbox_sane(s);
    sweatbox_same(s);
    if (rnd(2)) {
        sbx_sim_command(s, 0, "delall", NULL, NULL);
    } else {
        size_t k;
        for (k = 0; k < sbx_sim_count(s); k++)
            sbx_sim_command(s, sbx_sim_at(s, k)->id, sbx_cmd_at(rnd(sbx_cmd_count()))->example, NULL, NULL);
        for (i = 0; i < 100; i++)
            sbx_sim_step(s);
        sweatbox_sane(s);
    }
    sbx_sim_free(s);
}

/* Some lines of other seeds one after the other. */
static size_t mutate_lines(char *p, size_t n)
{
    int k = 1 + (int)rnd(8);
    if (rnd(3) != 0)
        n = 0;
    while (k-- > 0) {
        const blob *o = &g_seeds[T_SWEATBOX][rnd(g_nseeds[T_SWEATBOX])];
        size_t from = rnd(3) ? 0 : rnd(o->n);
        while (from > 0 && o->p[from - 1u] != '\n')
            from--;
        if (n + o->n - from + 10u > MAX_INPUT)
            break;
        memcpy(p + n, o->p + from, o->n - from);
        n += o->n - from;
        if (rnd(4) == 0) {
            memcpy(p + n, "\nwait 30", 8);
            n += 8;
        }
        p[n++] = '\n';
    }
    return rnd(3) == 0 ? mutate(p, n, T_SWEATBOX) : n;
}

/* Another value for some of the fields of a session. */
static size_t mutate_session(char *p, size_t n)
{
    int rounds = 1 + (int)rnd(3);
    while (rounds-- > 0) {
        size_t at = rnd(n), e, len;
        char v[40];
        double d;
        uint64_t bits;
        while (at < n && p[at] != '=')
            at++;
        if (at++ >= n)
            continue;
        for (e = at; e < n && p[e] != ' ' && p[e] != '\n'; e++)
            ;
        if (e - at == 16 || rnd(8) == 0) { /* a double */
            d = (double)rnd(2000000) / 100.0 - (rnd(2) ? 10000.0 : 0.0);
            if (rnd(4) == 0)
                d *= rnd(2) ? 1000.0 : 0.001;
            memcpy(&bits, &d, sizeof bits);
            snprintf(v, sizeof v, "%016llx", (unsigned long long)bits);
        } else
            snprintf(v, sizeof v, "%d", (int)rnd(rnd(4) == 0 ? 100000 : 20) - 2);
        len = strlen(v);
        if (n - (e - at) + len > MAX_INPUT)
            continue;
        memmove(p + at + len, p + e, n - e);
        memcpy(p + at, v, len);
        n = n - (e - at) + len;
    }
    return n;
}

/* ---- targets: the sweatbox's files ----------------------------------------- */

#define FZ_FILE_TIME 1760000000
#define FZ_FILE_SIZE 1000000u

static int fz_place(sbx_pt p) { return fabs(p.lat) <= 90 && fabs(p.lon) <= 180; }

static void airport_sane(const sbx_apt *a)
{
    size_t i, k;
    CHECK(a->ns <= SBX_APT_MAX_SURFACES && a->nring <= SBX_APT_MAX_RINGS);
    CHECK(isfinite(a->magvar) && isfinite(a->field_ft) && isfinite(a->pattern_ft) && isfinite(a->pattern_nm));
    for (i = 0; i < a->ns; i++) {
        CHECK(a->s[i].npt <= SBX_APT_MAX_POINTS && a->s[i].name[0] != '\0');
        for (k = 0; k < a->s[i].npt; k++)
            CHECK(fz_place(a->s[i].pt[k]));
    }
    for (i = 0; i < a->nring; i++)
        for (k = 0; k < a->ring[i].npt; k++)
            CHECK(fz_place(a->ring[i].pt[k]));
}

/* a, written (as an .apt or as openfsd's) and read, is a. */
static void airport_same(const sbx_apt *a, int apt)
{
    sbx_apt b, c;
    buf out;
    buf_init(&out, 4u << 20);
    if (!apt) /* reading one works out where taxiways meet */
        CHECK(sbx_apt_copy(&c, a) == 0 && sbx_apt_join(&c, -1) >= 0);
    if ((apt ? sbx_apt_write(a, &out, NULL) : sbx_airport_write(a, &out)) == 0) {
        CHECK(sbx_airport_read(buf_slice(&out), &b, NULL, NULL) == 0);
        if (apt) { /* it holds less: what is left of it stays */
            buf_reset(&out);
            CHECK(sbx_apt_write(&b, &out, NULL) == 0 && sbx_apt_read(buf_slice(&out), &c, NULL) == 0);
            CHECK(sbx_apt_equal(&b, &c));
        } else {
            CHECK(sbx_apt_equal(&c, &b));
        }
        sbx_apt_free(&b);
        sbx_apt_free(&c);
    } else if (!apt) {
        sbx_apt_free(&c);
    }
    buf_free(&out);
}

static void fuzz_airport(const char *data, size_t n, int apt)
{
    sbx_apt a;
    sbx_issues is;
    sbx_issues_init(&is);
    if ((apt ? sbx_apt_read(slice_make(data, n), &a, &is) : sbx_airport_read(slice_make(data, n), &a, &is, NULL)) != 0) {
        CHECK(a.ns == 0 && a.s == NULL);
        sbx_issues_free(&is);
        return;
    }
    g_accept[apt ? T_APT : T_AIRPORT]++;
    airport_sane(&a);
    airport_same(&a, 0);
    airport_same(&a, 1);
    sbx_apt_check(&a, &is);
    if (rnd(4) == 0) {
        CHECK(sbx_apt_join(&a, -1) >= 0);
        airport_sane(&a);
        airport_same(&a, 0);
    }
    sbx_apt_free(&a);
    sbx_issues_free(&is);
}

static void scenario_same(const sbx_air *a, int air)
{
    sbx_air b, c;
    buf out;
    buf_init(&out, 4u << 20);
    if ((air ? sbx_air_write(a, &out, NULL) : sbx_scenario_write(a, &out)) == 0) {
        CHECK(sbx_scenario_read(buf_slice(&out), &b, NULL, NULL) == 0);
        if (air) {
            buf_reset(&out);
            CHECK(sbx_air_write(&b, &out, NULL) == 0 && sbx_air_read(buf_slice(&out), &c, NULL) == 0);
            CHECK(sbx_air_equal(&b, &c));
            sbx_air_free(&c);
        } else {
            CHECK(sbx_air_equal(a, &b));
        }
        sbx_air_free(&b);
    }
    buf_free(&out);
}

/* Every second airport is there. */
static const sbx_apt *scenario_apt(void *ctx, const char *icao) { return icao[0] % 2 == 0 ? NULL : ctx; }

static void fuzz_scenario(const char *data, size_t n, int air)
{
    static sbx_apt apt;
    static int have;
    sbx_air a;
    sbx_issues is;
    if (!have)
        CHECK(sbx_apt_read(slice_cstr(SWEATBOX_APT), &apt, NULL) == 0);
    have = 1;
    sbx_issues_init(&is);
    if ((air ? sbx_air_read(slice_make(data, n), &a, &is) : sbx_scenario_read(slice_make(data, n), &a, &is, NULL)) != 0) {
        CHECK(a.n == 0);
        sbx_issues_free(&is);
        return;
    }
    g_accept[air ? T_AIR : T_SCENARIO]++;
    CHECK(a.n <= SBX_AIR_MAX_ENTRIES);
    scenario_same(&a, 0);
    sbx_air_check(&a, a.own_airport != NULL ? a.own_airport : &apt, &is);
    if (rnd(2)) {
        sbx_scenario_name_places(&a, &apt);
        scenario_same(&a, 0);
    }
    if (rnd(2)) {
        sbx_air_resolve(&a, a.own_airport != NULL ? a.own_airport : &apt, &is);
    } else {
        char v[SBX_SIM_FIELDS][SBX_NAME_MAX + 1];
        CHECK(sbx_air_airports(&a, v) <= SBX_SIM_FIELDS);
        sbx_air_resolve_all(&a, scenario_apt, &apt, &is);
    }
    scenario_same(&a, 1);
    if (rnd(4) == 0) {
        sbx_sim *s = sweatbox_new();
        (void)sbx_sim_add_scenario(s, &a, &is);
        for (n = 0; n < 5; n++)
            sbx_sim_step(s);
        sweatbox_sane(s);
        sbx_sim_free(s);
    }
    sbx_air_free(&a);
    sbx_issues_free(&is);
}

static void index_sane(const aptdat_index *x, uint64_t size)
{
    size_t i;
    for (i = 0; i < aptdat_index_count(x); i++) {
        const aptdat_entry *e = aptdat_index_at(x, i), *found[4];
        CHECK(e->off <= size && e->len <= size - e->off && e->id[0] != '\0');
        CHECK(aptdat_index_find(x, e->id) != NULL);
        if (i < 8)
            CHECK(aptdat_index_search(x, e->id, found, 4) > 0 && aptdat_index_search(x, e->name, found, 4) <= 4);
    }
}

static void fuzz_aptdat(const char *data, size_t n)
{
    aptdat_index *x = aptdat_index_new(), *y = aptdat_index_new();
    const size_t piece = 1u + rnd(rnd(2) ? 8 : 600);
    size_t i;
    int rx, ry;
    CHECK(x != NULL && y != NULL && aptdat_index_feed(x, data, n) == 0);
    for (i = 0; i < n; i += piece)
        CHECK(aptdat_index_feed(y, data + i, n - i < piece ? n - i : piece) == 0);
    rx = aptdat_index_done(x);
    ry = aptdat_index_done(y);
    CHECK(rx == ry && (rx != 0 || aptdat_index_count(x) == aptdat_index_count(y)));
    if (rx == 0)
        index_sane(x, n);
    for (i = 0; rx == 0 && i < aptdat_index_count(x) && i < 12; i++) {
        const aptdat_entry *e = aptdat_index_at(x, i), *f = aptdat_index_at(y, i);
        aptdat_airport d;
        aptdat_options o;
        sbx_apt a;
        sbx_issues is;
        CHECK(e->off == f->off && e->len == f->len && strcmp(e->id, f->id) == 0 && strcmp(e->name, f->name) == 0);
        if (aptdat_parse(slice_make(data + e->off, (size_t)e->len), &d) != 0)
            continue;
        aptdat_options_init(&o);
        if (rnd(4) == 0) {
            o.name_unnamed = rnd(2) != 0;
            o.hold_points = rnd(2) != 0;
            o.pavement = rnd(2) != 0;
            o.simplify_ft = (double)rnd(50);
        }
        sbx_issues_init(&is);
        if (aptdat_convert(&d, &o, &a, NULL) == 0) {
            g_accept[T_APTDAT]++;
            airport_sane(&a);
            sbx_apt_check(&a, &is);
            CHECK(is.errors == 0);
            airport_same(&a, 0);
            airport_same(&a, 1);
        }
        sbx_apt_free(&a);
        sbx_issues_free(&is);
        aptdat_free(&d);
    }
    aptdat_index_free(x);
    aptdat_index_free(y);
}

/* The bytes as a file, with the right size, time and checksum: none of them would be read otherwise. */
static void fuzz_aptindex(const char *data, size_t n)
{
    static char p[MAX_INPUT];
    uint64_t h = 14695981039346656037u;
    aptdat_index *x;
    size_t i;
    memcpy(p, data, n);
    x = aptdat_index_load(slice_make(p, n), FZ_FILE_SIZE, FZ_FILE_TIME);
    aptdat_index_free(x);
    if (n < 24u + 8u)
        return;
    for (i = 0; i < 8; i++) {
        p[8u + i] = (char)(unsigned char)((uint64_t)FZ_FILE_SIZE >> (8u * i));
        p[16u + i] = (char)(unsigned char)((uint64_t)FZ_FILE_TIME >> (8u * i));
    }
    for (i = 0; i < n - 8u; i++)
        h = (h ^ (unsigned char)p[i]) * 1099511628211u;
    for (i = 0; i < 8; i++)
        p[n - 8u + i] = (char)(unsigned char)(h >> (8u * i));
    x = aptdat_index_load(slice_make(p, n), FZ_FILE_SIZE, FZ_FILE_TIME);
    if (x == NULL)
        return;
    g_accept[T_APTINDEX]++;
    index_sane(x, FZ_FILE_SIZE);
    aptdat_index_free(x);
}

/* All of a pack: its texts, its list, and some of its airports. 1: it has a list. */
static int pack_read(const char *p, size_t n)
{
    aptpack a;
    aptpack_about about;
    aptdat_index *x;
    int damaged = 0, tries;
    slice list;
    if (aptpack_open(slice_make(p, n), n, &a) != 0)
        return 0;
    CHECK(a.first < n && a.index.off + a.index.packed == a.first && a.licence.off + a.licence.packed == a.index.off &&
          APTPACK_HEAD + aptpack_texts_len(&a) == a.licence.off);
    if (aptpack_texts(&a, slice_make(p + APTPACK_HEAD, aptpack_texts_len(&a)), &about) != 0)
        return 0;
    CHECK(utf8_valid((const unsigned char *)about.title, strlen(about.title)) && within(about.head, p, n));
    list = slice_make(p + a.index.off, a.index.packed);
    x = aptpack_index(&a, list, &damaged);
    if (x == NULL)
        return 0;
    CHECK(aptdat_index_count(x) == a.airports);
    for (tries = 0; tries < 4; tries++) {
        const aptdat_entry *e = aptdat_index_at(x, rnd(aptdat_index_count(x)));
        aptpack_piece w;
        size_t len = 0;
        char *t;
        CHECK(fabs(e->lat) <= 90 && fabs(e->lon) <= 180 && e->id[0] != '\0');
        CHECK(aptpack_find(&a, list, e->id, &w, &damaged) == 1);
        CHECK(w.off >= a.first && w.off <= n && w.packed <= n - w.off);
        t = aptpack_unpack(&w, slice_make(p + w.off, w.packed), about.head, &len, &damaged);
        CHECK(t == NULL || (len == about.head.n + w.len && t[len] == '\0'));
        free(t);
    }
    aptdat_index_free(x);
    return 1;
}

static void fuzz_aptpack(const char *data, size_t n)
{
    char *p = malloc(n ? n : 1u);
    CHECK(p != NULL);
    memcpy(p, data, n);
    (void)pack_read(p, n);
    if (n >= APTPACK_HEAD) {
        /* its own length, as the length is the first thing that a change makes wrong */
        apt_pack_u32(p + 16, (uint32_t)n);
        apt_pack_u32(p + 20, 0);
        apt_pack_seal(p, n);
        g_accept[T_APTPACK] += (unsigned long)pack_read(p, n);
    }
    free(p);
}

/* ---- target: navigation data -------------------------------------------------- */

#define NAV_HEAD 16u /* the magic, the version, the length; the checksum is the last 4 bytes */

static void nav_u32(char *p, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++)
        p[i] = (char)(unsigned char)(v >> (8 * i));
}

static uint32_t nav_len(const char *p)
{
    const unsigned char *u = (const unsigned char *)p;
    return u[0] | (uint32_t)u[1] << 8 | (uint32_t)u[2] << 16 | (uint32_t)u[3] << 24;
}

/* The length and the checksum that go with the bytes. */
static void nav_seal(char *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;
    if (n < NAV_HEAD + 4u)
        return;
    nav_u32(p + 12, (uint32_t)n);
    for (i = 0; i < n - 4u; i++) {
        c ^= (unsigned char)p[i];
        for (k = 0; k < 8; k++)
            c = c >> 1 ^ (c & 1u ? 0xEDB88320u : 0u);
    }
    nav_u32(p + n - 4u, ~c);
}

/* Bytes of one section changed, and its length put right, so that what comes behind it is still read. */
static size_t mutate_nav(char *p, size_t n)
{
    size_t at[16], count = 0, x = NAV_HEAD, from, len, pos, k;
    int rounds = 1 + (int)rnd(rnd(3) ? 3 : 12);
    static const unsigned char odd[] = {0, 1, 2, 0x3F, 0x40, 0x7E, 0x7F, 0x80, 0x81, 0xFE, 0xFF};
    while (rounds-- > 0) {
        for (count = 0, x = NAV_HEAD; count < 16 && x + 12u <= n && nav_len(p + x + 4) <= n - 12u - x; x += 8u + nav_len(p + x + 4))
            at[count++] = x;
        if (count == 0)
            break;
        x = at[rnd(count)];
        from = x + 8u;
        len = nav_len(p + x + 4);
        pos = from + (len ? rnd(len) : 0);
        switch (rnd(12)) {
        case 0: /* bytes gone */
            k = 1u + rnd(4);
            if (len < k + (pos - from))
                break;
            memmove(p + pos, p + pos + k, n - pos - k);
            n -= k;
            nav_u32(p + x + 4, (uint32_t)(len - k));
            break;
        case 1: /* bytes more */
            k = 1u + rnd(4);
            if (n + k > MAX_INPUT)
                break;
            memmove(p + pos + k, p + pos, n - pos);
            while (k-- > 0) {
                p[pos + k] = (char)odd[rnd(sizeof odd)];
                n++;
                len++;
            }
            nav_u32(p + x + 4, (uint32_t)len);
            break;
        case 2: /* the section's end, or all of it, gone */
            k = rnd(4) ? len - (pos - from) : len;
            memmove(p + from + len - k, p + from + len, n - from - len);
            n -= k;
            nav_u32(p + x + 4, (uint32_t)(len - k));
            break;
        case 3: /* a name nobody knows, or one that is there already */
            if (rnd(4) == 0)
                memcpy(p + x, rnd(2) ? "NEW1" : p + at[rnd(count)], 4);
            break;
        case 4:
        case 5:
        case 6: /* a number a little different */
            if (len > 0)
                p[pos] = (char)(unsigned char)((unsigned char)p[pos] + 1u + rnd(5) - 3u);
            break;
        case 7:
            if (len > 0)
                p[pos] = (char)odd[rnd(sizeof odd)];
            break;
        default:
            if (len > 0)
                p[pos] = (char)((unsigned char)p[pos] ^ 1u << rnd(8));
            break;
        }
    }
    return n;
}

static int nav_seen(void *ud, uint32_t i)
{
    const sbx_nav *const *n = ud;
    CHECK(sbx_nav_point(*n, i) != NULL);
    return 0;
}

static void nav_there(const sbx_nav *n, uint32_t i) { CHECK(i == SBX_NAV_NONE || sbx_nav_point(n, i) != NULL); }

/* Everything of a set, and every question that can be asked of it. */
static void nav_sane(const sbx_nav *n)
{
    sbx_nav_about a;
    const sbx_nav_route *r;
    const sbx_nav_hold *h;
    const sbx_nav_space *sp;
    char region[3];
    sbx_nav_pt q;
    sbx_pt mid = {53.42, -6.27};
    uint32_t v[8], i;
    size_t k, j;
    sbx_nav_get_about(n, &a);
    CHECK(a.points == sbx_nav_points(n) && a.airways == sbx_nav_airways(n) && a.holds == sbx_nav_holds(n, &h));
    for (i = 0; i < a.points; i++) {
        const sbx_nav_pt *p = sbx_nav_point(n, i);
        CHECK(isfinite(p->pos.lat) && isfinite(p->pos.lon) && fabs(p->pos.lat) <= 90 && fabs(p->pos.lon) <= 180 && !isinf(p->var));
        CHECK(isfinite(p->elev_ft) && isfinite(p->course) && isfinite(p->gs) && isfinite(p->length_ft));
        CHECK(p->id[0] != '\0' && p->kind > 0 && p->kind < SBX_NV_KINDS);
        CHECK(memchr(p->id, 0, sizeof p->id) != NULL && memchr(p->region, 0, sizeof p->region) != NULL);
        CHECK(memchr(p->apt, 0, sizeof p->apt) != NULL && memchr(p->name, 0, sizeof p->name) != NULL);
        if (i % 7u == 0) {
            nav_there(n, sbx_nav_find(n, p->id, mid, a.icao, 0));
            if (sbx_nav_place(n, p->id, p->pos, p->apt, &q, &v[0]) == 0)
                nav_there(n, v[0]);
        }
    }
    for (k = 0; k < a.airways; k++) {
        const sbx_nav_airway *w = sbx_nav_airway_at(n, k);
        CHECK(w != NULL && w->n > 1 && sbx_nav_airway_find(n, w->id) == w && w->p[w->n - 1u].end);
        for (j = 0; j < w->n; j++)
            CHECK(sbx_nav_point(n, w->p[j].pt) != NULL && w->p[j].dir <= 2);
    }
    for (i = 0; i < a.points; i++) {
        if (sbx_nav_point(n, i)->kind != SBX_NV_AIRPORT)
            continue;
        k = sbx_nav_routes(n, sbx_nav_point(n, i)->id, &r);
        for (; k > 0; k--, r++) {
            CHECK(sbx_nav_route_find(n, sbx_nav_point(n, i)->id, r->kind, r->id, r->part, r->trans) != NULL && r->nleg > 0);
            for (j = 0; j < r->nleg; j++) {
                const sbx_nav_leg *l = &r->leg[j];
                CHECK(l->term > 0 && l->term < SBX_PT_COUNT);
                nav_there(n, l->fix);
                nav_there(n, l->rec);
                nav_there(n, l->center);
                CHECK(isfinite(l->theta) && isfinite(l->rho) && isfinite(l->course) && isfinite(l->dist));
                CHECK(isfinite(l->radius) && isfinite(l->rnp) && isfinite(l->vangle));
            }
        }
    }
    for (k = 0; k < a.holds; k++)
        CHECK(sbx_nav_point(n, h[k].fix) != NULL && sbx_nav_hold_at(n, h[k].fix) != NULL && isfinite(h[k].inbound));
    k = sbx_nav_spaces(n, &sp);
    CHECK(k == a.spaces && (k == 0 || a.have_spaces));
    for (; k > 0; k--, sp++) {
        CHECK(sp->kind >= SBX_NA_A && sp->kind < SBX_NA_KINDS && sp->low_ft <= sp->high_ft && (sp->n >= 3 || (sp->n == 0 && sp->apt != SBX_NAV_NONE)));
        nav_there(n, sp->apt);
        CHECK(isfinite(sp->south) && isfinite(sp->north) && isfinite(sp->west) && isfinite(sp->wide));
        for (j = 0; j < sp->n; j++)
            CHECK(fabs(sp->p[j].lat) <= 90 && fabs(sp->p[j].lon) <= 180 && sbx_nav_space_near(sp, sp->p[j], 0.01));
        (void)sbx_nav_space_has(sp, mid);
    }
    sbx_nav_region(n, mid, 200, region);
    CHECK(strlen(region) <= 2);
    k = sbx_nav_complete(n, "D", mid, rnd(2) ? "XXDB" : "", 0, v, 8);
    CHECK(k <= 8);
    while (k-- > 0)
        CHECK(sbx_nav_point(n, v[k]) != NULL);
    sbx_nav_around(n, mid, 100, 0, nav_seen, &n);
    CHECK(sbx_nav_mora_ft(n, mid) >= 0);
}

static void fuzz_nav(const char *data, size_t n)
{
    static char p[MAX_INPUT];
    const sbx_nav *set = NULL, *again = NULL;
    sbx_nav_about head;
    char err[300] = "";
    buf a, b;
    if (sbx_nav_read(slice_make(data, n), &set, TEXT_ENGLISH, err, sizeof err) == 0)
        sbx_nav_drop(set);
    else
        CHECK(set == NULL && err[0] != '\0');
    memcpy(p, data, n);
    nav_seal(p, n);
    (void)sbx_nav_peek(slice_make(p, n), &head);
    if (sbx_nav_read(slice_make(p, n), &set, TEXT_ENGLISH, err, sizeof err) != 0)
        return;
    g_accept[T_NAV]++;
    nav_sane(set);
    buf_init(&a, SBX_NAV_FILE_MAX);
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(sbx_nav_write(set, &a) == 0);
    CHECK(sbx_nav_read(buf_slice(&a), &again, TEXT_ENGLISH, err, sizeof err) == 0);
    CHECK(sbx_nav_write(again, &b) == 0 && a.len == b.len && memcmp(a.p, b.p, a.len) == 0);
    sbx_nav_drop(set);
    sbx_nav_drop(again);
    buf_free(&a);
    buf_free(&b);
}

/* The invented world, whole and in smaller pieces. */
static void nav_seeds(void)
{
    static const struct {
        const char *icao;
        unsigned radius, apt;
    } cuts[] = {{"XXDB", 600, 100}, {"XXDB", 30, 1}, {"XXFA", 60, 10}, {"XXDK", 40, 5}};
    static const sbx_navb_level level[] = {{0, 1}, {2500, 0}, {1500, 1}, {9500, 0}};
    sbx_navb *b = sbx_navb_new();
    size_t i;
    CHECK(b != NULL && nav_world_fill_in(b, "K2") == 0); /* the USA, where rules ask about airspaces */
    for (i = 0; i < 8; i++) {
        sbx_pt p[12], mid = {53.42 + 0.1 * (double)(i / 4u), -6.27};
        size_t k;
        for (k = 0; k < 12; k++)
            p[k] = sbx_offset(mid, 30.0 * (double)k, 5.0 + 4.0 * (double)i);
        CHECK(sbx_navb_space(b, SBX_NA_A + (int)(i % (SBX_NA_KINDS - SBX_NA_A)), level[i % 3u], level[3], p, 12) == 0);
    }
    sbx_navb_have_spaces(b);
    for (i = 0; i < sizeof cuts / sizeof cuts[0]; i++) {
        sbx_navb_cut c;
        const sbx_nav *n = NULL;
        char err[300];
        buf f;
        memset(&c, 0, sizeof c);
        c.icao = cuts[i].icao;
        c.radius_nm = cuts[i].radius;
        c.apt_nm = cuts[i].apt;
        buf_init(&f, MAX_INPUT);
        CHECK(sbx_navb_make(b, &c, &n, NULL, TEXT_ENGLISH, err, sizeof err) == 0 && sbx_nav_write(n, &f) == 0);
        add_seed(T_NAV, f.p, f.len);
        buf_free(&f);
        sbx_nav_drop(n);
    }
    sbx_navb_free(b);
}

/* ---- targets: the sources of navigation data ------------------------------------ */

/* The same out of both builders, and a file that can be read. */
static void nav_cuts(sbx_navb *one, sbx_navb *two, int target)
{
    sbx_navb *const from[2] = {one, two};
    buf f[2];
    int i, r[2], whole = rnd(2) != 0;
    for (i = 0; i < 2; i++) {
        const sbx_nav *n = NULL, *again = NULL;
        sbx_navb_cut c;
        char err[400] = "";
        memset(&c, 0, sizeof c);
        c.icao = whole ? NULL : "XXDB"; /* NULL: all of it */
        buf_init(&f[i], SBX_NAV_FILE_MAX);
        r[i] = sbx_navb_make(from[i], &c, &n, NULL, TEXT_ENGLISH, err, sizeof err);
        CHECK(r[i] == 0 || err[0] != '\0');
        if (r[i] != 0)
            continue;
        g_accept[target]++;
        nav_sane(n);
        CHECK(sbx_nav_write(n, &f[i]) == 0 && sbx_nav_read(buf_slice(&f[i]), &again, TEXT_ENGLISH, err, sizeof err) == 0);
        sbx_nav_drop(n);
        sbx_nav_drop(again);
    }
    CHECK(r[0] == r[1] && f[0].len == f[1].len && (f[0].len == 0 || memcmp(f[0].p, f[1].p, f[0].len) == 0));
    buf_free(&f[0]);
    buf_free(&f[1]);
}

static const char *const navxp_info[] = {"cycle_info.txt", "XXDB.dat", "XXNB.dat"};

static void navxp_all(sbx_navxp *x, const char *data, size_t n, size_t piece)
{
    slice rest = slice_make(data, n), line, body;
    int file = -1;
    size_t i;
    while (rest.n > 0 || file >= 0) {
        const char *start = rest.p;
        slice whole;
        int next = -1;
        line = slice_make(rest.p, 0);
        body = slice_make(start, 0);
        while (slice_next_line(&rest, &line)) {
            if (slice_has_prefix(line, "=== ")) {
                whole = slice_drop(line, 4);
                for (i = 0; i < SBX_NAVXP_FILES + 3u; i++)
                    if (slice_eq_cstr(whole, i < SBX_NAVXP_FILES ? sbx_navxp_name[i] : navxp_info[i - SBX_NAVXP_FILES]))
                        next = (int)i;
                break;
            }
            body.n = (size_t)(rest.p - start);
        }
        if (file >= 0 && file < SBX_NAVXP_FILES) {
            int r = 0;
            for (i = 0; i < body.n && r == 0; i += piece)
                r = sbx_navxp_feed(x, file, body.p + i, body.n - i < piece ? body.n - i : piece);
            CHECK((r != 0 ? r : sbx_navxp_end(x, file)) != SBX_NAVXP_MEMORY);
        } else if (file == SBX_NAVXP_FILES) {
            sbx_navxp_info(x, body);
        } else if (file > SBX_NAVXP_FILES) {
            CHECK(sbx_navxp_airport(x, file == SBX_NAVXP_FILES + 1 ? "XXDB" : "XXNB", body) >= 0);
        }
        file = next;
    }
}

static void fuzz_navxp(const char *data, size_t n)
{
    sbx_navb *a = sbx_navb_new(), *b = sbx_navb_new();
    sbx_navxp *x = sbx_navxp_new(a), *y = sbx_navxp_new(b);
    char names[4][5];
    CHECK(x != NULL && y != NULL);
    navxp_all(x, data, n, MAX_INPUT);
    navxp_all(y, data, n, 1u + rnd(rnd(2) ? 8 : 600));
    CHECK(sbx_navxp_airports(x, names, 4) <= 4 && sbx_navxp_done(x) == 0 && sbx_navxp_done(y) == 0);
    CHECK(memcmp(sbx_navxp_got(x)->left, sbx_navxp_got(y)->left, sizeof sbx_navxp_got(x)->left) == 0);
    nav_cuts(a, b, T_NAVXP);
    sbx_navxp_free(x);
    sbx_navxp_free(y);
    sbx_navb_free(a);
    sbx_navb_free(b);
}

static void fuzz_nav424(const char *data, size_t n)
{
    sbx_navb *a = sbx_navb_new(), *b = sbx_navb_new();
    sbx_nav424 *x = sbx_nav424_new(a), *y = sbx_nav424_new(b);
    const size_t piece = 1u + rnd(rnd(2) ? 8 : 600);
    size_t i;
    CHECK(x != NULL && y != NULL);
    (void)sbx_nav424_is(slice_make(data, n));
    CHECK(sbx_nav424_feed(x, data, n) == 0);
    for (i = 0; i < n; i += piece)
        CHECK(sbx_nav424_feed(y, data + i, n - i < piece ? n - i : piece) == 0);
    i = (size_t)sbx_nav424_end(x);
    CHECK((int)i >= 0 && sbx_nav424_end(y) == (int)i);
    CHECK(memcmp(sbx_nav424_got(x)->left, sbx_nav424_got(y)->left, sizeof sbx_nav424_got(x)->left) == 0);
    nav_cuts(a, b, T_NAV424);
    sbx_nav424_free(x);
    sbx_nav424_free(y);
    sbx_navb_free(a);
    sbx_navb_free(b);
}

static void fuzz_inflate(const char *data, size_t n)
{
    enum { ROOM = 60000 };
    uint8_t *in = malloc(n ? n : 1u), *out = malloc(ROOM), *less;
    size_t len = 0, len2 = 0, cap;
    int r, r2;
    CHECK(in != NULL && out != NULL);
    memcpy(in, data, n);
    r = inf_raw(in, n, out, ROOM, &len);
    CHECK(len <= ROOM && (r == 0 || r == INF_DAMAGED || (r == INF_MORE && len == ROOM)));
    CHECK(len <= n * INF_MOST);
    cap = rnd((unsigned)len + 2u);
    less = malloc(cap ? cap : 1u); /* no larger: the sanitizers look on */
    CHECK(less != NULL);
    r2 = inf_raw(in, n, less, cap, &len2);
    CHECK(len2 <= cap && len2 <= len && memcmp(less, out, len2) == 0);
    CHECK(cap > len ? r2 == r : r2 != 0 || len == cap);
    g_accept[T_INFLATE] += r == 0;
    free(in);
    free(out);
    free(less);
}

static void fuzz_zip(const char *data, size_t n)
{
    uint8_t *z = malloc(n ? n : 1u), some[64];
    uint32_t off, len, at;
    size_t i = 0;
    guz_file f;
    int files = 0;
    CHECK(z != NULL);
    memcpy(z, data, n);
    if (guz_end(z, n, n, &off, &len) == 0) {
        CHECK(off <= n && len <= n - off);
        while (files++ < 50 && guz_list(z + off, len, &i, &f) == 1) {
            CHECK((const uint8_t *)f.name >= z + off && (const uint8_t *)f.name + f.nname <= z + off + len);
            if ((size_t)f.off + GUZ_HEAD > n || guz_data(z + f.off, &f, n, &at) != 0)
                continue;
            CHECK(at <= n && f.csize <= n - at);
            CHECK(guz_peek(&f, z + at, f.csize, some, sizeof some) <= sizeof some);
            if (guz_possible(&f) && f.usize <= 1u << 20) {
                uint8_t *out = malloc(f.usize ? f.usize : 1u);
                CHECK(out != NULL);
                g_accept[T_ZIP] += guz_take(&f, z + at, out) == 0;
                free(out);
            }
        }
    }
    free(z);
}

/* "abcabc..." compressed, in a zip with a file that is not. */
static void zip_seeds(void)
{
    static const char fixed[] = "\x4b\x4c\x4a\x4e\x44\x41\x0a\x89\x79\x29\x0a\x89\xe9\x89\x99\x79\x56\x50\x51\x00";
    static const char stored[] = "\x00\x03\x00\xfc\xff" "abc\x01\x02\x00\xfd\xff" "de";
    static const char name[] = "earth_fix.dat";
    buf b, list;
    uint32_t start[2];
    int i, k;
    add_seed(T_INFLATE, fixed, sizeof fixed - 1u);
    add_seed(T_INFLATE, stored, sizeof stored - 1u);
    add_seed(T_INFLATE, "\x03\x00", 2);
    buf_init(&b, MAX_INPUT);
    buf_init(&list, MAX_INPUT);
    for (i = 0; i < 2; i++) {
        const char *data = i ? stored : "Hello";
        size_t n = i ? sizeof stored - 1u : 5u, whole = 5u;
        uint32_t crc = guz_crc32((const uint8_t *)(i ? "abcde" : "Hello"), whole);
        char h[30] = "PK\3\4\24\0\10\0", c[46] = "PK\1\2\24\0\24\0\10\0";
        start[i] = (uint32_t)b.len;
        h[8] = c[10] = i ? 8 : 0;
        h[26] = c[28] = (char)(sizeof name - 1u);
        for (k = 0; k < 4; k++)
            c[16 + k] = (char)(unsigned char)(crc >> (8 * k));
        c[20] = (char)n;
        c[24] = (char)whole;
        c[42] = (char)start[i];
        buf_put(&b, h, sizeof h);
        buf_puts(&b, name);
        buf_put(&b, data, n);
        buf_put(&list, c, sizeof c);
        buf_puts(&list, name);
    }
    {
        char e[22] = "PK\5\6\0\0\0\0\2\0\2\0";
        e[12] = (char)list.len;
        e[16] = (char)b.len;
        buf_put(&b, list.p, list.len);
        buf_put(&b, e, sizeof e);
    }
    add_seed(T_ZIP, b.p, b.len);
    buf_free(&b);
    buf_free(&list);
}

/* The lines of a file that are of one kind of procedure or of none: all of them are too long for one input.
 * What says the kind is at `at`, and behind it comes `kinds`: "SID", "STAR", "APPCH" or "D", "E", "F". */
static size_t lines_of(char *out, size_t cap, const char *b, size_t n, size_t at, const char *const kinds[3], int kind)
{
    size_t k, len, have = 0;
    int i;
    for (; n > 0; b += len, n -= len) {
        for (len = 0; len < n && b[len] != '\n'; len++)
            ;
        len += len < n;
        for (i = 0; i < 3; i++) {
            k = strlen(kinds[i]);
            if (i != kind && len > at + k && memcmp(b + at, kinds[i], k) == 0 && (at == 0 || b[4] == 'P'))
                break;
        }
        if (i < 3 || have + len > cap)
            continue;
        memcpy(out + have, b, len);
        have += len;
    }
    return have;
}

/* X-Plane's files are all in one input, a line before each says which it is. */
static void navxp_seed(const char *path, const char *b, size_t n)
{
    static const char *const kinds[] = {"SID", "STAR", "APPCH"};
    static char all[MAX_INPUT];
    static size_t have;
    size_t k = strlen(path), head;
    int m, i, cifp = strstr(path, "/CIFP/") != NULL;
    while (k > 0 && path[k - 1u] != '/')
        k--;
    if (strstr(path, "/airspaces/") != NULL)
        k -= strlen("airspaces/");
    m = snprintf(all + have, sizeof all - have, "=== %s\n", path + k);
    head = have + (size_t)m;
    if (m < 0 || head > sizeof all)
        return;
    for (i = 0; i < (cifp ? 3 : 1); i++) { /* with those that came before it, but an airport alone */
        size_t len = lines_of(all + head, sizeof all - head, b, n, 0, kinds, i);
        add_seed(T_NAVXP, all, head + len);
        if (!cifp)
            have = head + len;
    }
}

static void nav424_seed(const char *b, size_t n)
{
    static const char *const kinds[] = {"D", "E", "F"};
    static char some[MAX_INPUT];
    int i;
    for (i = 0; i < 3; i++)
        add_seed(T_NAV424, some, lines_of(some, sizeof some, b, n, 12, kinds, i));
}

/* A seed for a file format by what the file is called. */
static void load_sweatbox(const char *path)
{
    static char b[4u * MAX_INPUT];
    static const struct {
        const char *end;
        int target;
    } kinds[] = {{".airport.json", T_AIRPORT}, {".scenario.json", T_SCENARIO}, {".apt", T_APT}, {".air", T_AIR}, {"apt.dat", T_APTDAT}};
    FILE *fp = fopen(path, "rb");
    size_t n, k, len = strlen(path);
    if (fp == NULL) {
        fprintf(stderr, "fuzz: cannot open %s\n", path);
        exit(2);
    }
    n = fread(b, 1, sizeof b, fp);
    fclose(fp);
    for (k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
        if (len > strlen(kinds[k].end) && strcmp(path + len - strlen(kinds[k].end), kinds[k].end) == 0)
            add_seed(kinds[k].target, b, n);
    if (strstr(path, "/xplane/") != NULL)
        navxp_seed(path, b, n);
    if (strstr(path, "/arinc424.txt") != NULL)
        nav424_seed(b, n);
}

static void file_seeds(void)
{
    static const char dat[] =
        "I\n1200 made up\n\n1 100 1 0 ZZZA Field\n100 45 1 0 0.25 0 0 0 09 1.0 2.0 0 0 0 0 0 0 27 1.0 2.02 0 0 0 0 0 0\n"
        "1200\n1201 1.0 2.0 both 0\n1201 1.002 2.0 both 1\n1201 1.002 2.01 both 2\n1201 1.0 2.01 both 3\n1202 0 1 twoway taxiway_C A\n"
        "1202 1 2 twoway taxiway_C\n1202 2 3 twoway taxiway_C B\n1300 1.003 2.005 90.0 gate jets Gate 1\n1301 C airline aal\n99\n";
    aptdat_index *x;
    size_t i;
    buf b;
    nav_seeds();
    zip_seeds();
    add_seed_cstr(T_APT, SWEATBOX_APT);
    add_seed_cstr(T_AIR, "; one\nEIN1:A320:J:I:EIDW:EGLL:24000:X:/V/:2000:S:53.4155:-6.28:100:0:90\n");
    add_seed_cstr(T_AIRPORT, "{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"ZZZA\"}");
    add_seed_cstr(T_SCENARIO, "{\"format\": \"openfsd scenario\", \"version\": 2, \"airport\": \"EITT\", \"airports\": [{\"icao\": \"EITU\", \"run\": \"by itself\", "
                              "\"top_altitudes\": {\"LUMI\": 5000}}, \"EITV\"], \"aircraft\": [{\"callsign\": \"A1\", \"at\": {\"airport\": \"EITU\", \"stand\": \"1\"}}, "
                              "{\"callsign\": \"A2\", \"at\": {\"airport\": \"EITU\", \"final\": \"27\", \"distance\": 5}, \"after\": 1}]}");
    add_seed_cstr(T_SCENARIO, "{\"format\": \"openfsd scenario\", \"version\": 1, \"aircraft\": [{\"callsign\": \"A1\", \"at\": {\"stand\": \"1\"}}]}");
    add_seed_cstr(T_APTDAT, dat);
    buf_init(&b, MAX_INPUT);
    for (i = 0; i < g_nseeds[T_APTDAT]; i++) {
        x = aptdat_index_new();
        buf_reset(&b);
        CHECK(x != NULL && aptdat_index_feed(x, g_seeds[T_APTDAT][i].p, g_seeds[T_APTDAT][i].n) == 0 && aptdat_index_done(x) == 0 &&
              aptdat_index_save(x, FZ_FILE_SIZE, FZ_FILE_TIME, &b) == 0);
        add_seed(T_APTINDEX, b.p, b.len);
        buf_reset(&b);
        if (apt_pack_make(slice_make(g_seeds[T_APTDAT][i].p, g_seeds[T_APTDAT][i].n), "Seed", &b) == 0)
            add_seed(T_APTPACK, b.p, b.len);
        aptdat_index_free(x);
    }
    buf_free(&b);
}

/* Files are rows: whole ones lost, twice, elsewhere or from another file, and other numbers. */
static size_t mutate_rows(char *p, size_t n, int target)
{
    static const char *const numbers[] = {"0", "-0", "1", "-1", "0.0000001", "89.9999999", "90", "-90.0000001", "180", "-180", "181",
                                          "359.6", "360", "1e308", "-1e-308", "99999999999999999999", "65536", "2147483648", "nan", ""};
    static char row[MAX_INPUT];
    int rounds = 1 + (int)rnd(rnd(3) ? 4 : 30);
    while (rounds-- > 0 && n > 0) {
        size_t from = rnd(n), to, at, len;
        const char *v;
        char near[40];
        switch (rnd(5)) {
        case 0: /* another number */
        case 1:
            while (from < n && !(p[from] >= '0' && p[from] <= '9'))
                from++;
            for (to = from; to < n && ((p[to] >= '0' && p[to] <= '9') || p[to] == '.'); to++)
                ;
            v = numbers[rnd(sizeof numbers / sizeof numbers[0])];
            if (to > from && to - from < 24 && rnd(2)) { /* close to what it was: places move a little */
                char was[32];
                memcpy(was, p + from, to - from);
                was[to - from] = '\0';
                snprintf(near, sizeof near, "%.7f", strtod(was, NULL) + ((double)rnd(2001) - 1000) * (rnd(2) ? 1e-6 : 1e-4));
                v = near;
            }
            len = strlen(v);
            if (from >= n || n - (to - from) + len > MAX_INPUT)
                break;
            memmove(p + from + len, p + to, n - to);
            memcpy(p + from, v, len);
            n = n - (to - from) + len;
            break;
        case 2: { /* a row or some of another file, or of this one */
            const blob *o = &g_seeds[target][rnd(g_nseeds[target])];
            const char *src = rnd(2) ? o->p : p;
            size_t m = src == p ? n : o->n, some = 1u + rnd(4);
            if (m == 0)
                break;
            at = rnd(m);
            while (at > 0 && src[at - 1u] != '\n')
                at--;
            for (len = 0; at + len < m && some > 0; len++)
                some -= src[at + len] == '\n';
            memcpy(row, src + at, len);
            for (; from > 0 && p[from - 1u] != '\n'; from--)
                ;
            if (n + len > MAX_INPUT)
                break;
            memmove(p + from + len, p + from, n - from);
            memcpy(p + from, row, len);
            n += len;
            break;
        }
        default: /* a row gone */
            for (to = from; to < n && p[to] != '\n'; to++)
                ;
            for (; from > 0 && p[from - 1u] != '\n'; from--)
                ;
            to += to < n;
            memmove(p + from, p + to, n - to);
            n -= to - from;
            break;
        }
    }
    return rnd(4) == 0 ? mutate(p, n, target) : n;
}

static void seed_net(void)
{
    static const uint8_t v4[] = {1, 1, 0, 12, 0x21, 0x12, 0xa4, 0x42, 1, 2, 3, 4, 5, 6, 7, 8,
                                 9, 10, 11, 12, 0, 0x20, 0, 8, 0, 1, 0xa1, 0x47, 0xe1, 0x12, 0xa6, 0x43};
    static const uint8_t old[] = {1, 1, 0, 24, 0x21, 0x12, 0xa4, 0x42, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
                                  0x80, 0x22, 0, 5, 'a', 'b', 'c', 'd', 'e', 0, 0, 0, 0, 1, 0, 8, 0, 1, 1, 2, 3, 4, 5, 6};
    static const uint8_t pmp[] = {0, 129, 0, 0, 0, 0, 1, 0, 0x9c, 0x40, 0x9c, 0x40, 0, 0, 0x1c, 0x20};
    static const uint8_t addr[] = {0, 128, 0, 0, 0, 0, 1, 0, 198, 51, 100, 7};
    uint8_t pcp[60] = {2, 0x81, 0, 0, 0, 0, 0x1c, 0x20, 0, 0, 1, 0};
    memset(pcp + 24, 7, 12);
    pcp[36] = 17;
    pcp[40] = pcp[42] = 0x9c;
    pcp[41] = pcp[43] = 0x40;
    pcp[54] = pcp[55] = 0xff;
    pcp[56] = 198;
    add_seed(T_STUN, (const char *)v4, sizeof v4);
    add_seed(T_STUN, (const char *)old, sizeof old);
    add_seed(T_ROUTER, (const char *)pmp, sizeof pmp);
    add_seed(T_ROUTER, (const char *)addr, sizeof addr);
    add_seed(T_ROUTER, (const char *)pcp, sizeof pcp);
    add_seed_cstr(T_ROUTER, "HTTP/1.1 200 OK\r\nST: upnp:rootdevice\r\nLOCATION: http://192.168.1.1:5000/rootDesc.xml\r\n\r\n");
    add_seed_cstr(T_ROUTER, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;x=y\r\n world\r\n0\r\n\r\n");
    add_seed_cstr(T_ROUTER, "HTTP/1.1 500 Error\r\nContent-Length: 66\r\n\r\n<s:Fault><detail><errorCode>725</errorCode></detail></s:Fault>");
    add_seed_cstr(T_ROUTER, "<root><URLBase>http://192.168.1.1:80/</URLBase><service><serviceType>urn:schemas-upnp-org:service:"
                            "WANIPConnection:1</serviceType><controlURL>/ctl/IPConn</controlURL></service><service>"
                            "<serviceType>urn:schemas-upnp-org:service:WANPPPConnection:1</serviceType>"
                            "<controlURL>ctl?x=1</controlURL></service></root>");
    add_seed_cstr(T_ROUTER, "<u:R xmlns:u=\"x\"><NewExternalIPAddress>198.51.100.7</NewExternalIPAddress></u:R>");
    add_seed_cstr(T_ROUTER, "http://192.168.1.1:5000/ctl/IPConn");
}

static void raft_seeds(void)
{
    static const unsigned char payload[] = "0123456789abcdef";
    raft_entry e[3];
    raft_msg m;
    raft_conf c;
    buf b;
    int t, i;
    memset(&c, 0, sizeof c);
    c.n = 3;
    for (i = 0; i < 3; i++) {
        c.m[i].id = 1u + (uint64_t)i;
        c.m[i].kind = (uint8_t)i;
    }
    buf_init(&b, 4096);
    if (raft_conf_encode(&c, &b) == RAFT_OK)
        add_seed(T_RAFT, b.p, b.len);
    for (t = RAFT_MSG_APPEND; t <= RAFT_MSG_TYPE_MAX; t++) {
        memset(&m, 0, sizeof m);
        m.type = (uint8_t)t;
        m.from = 1;
        m.to = 2;
        m.term = 5;
        m.index = 9;
        m.log_term = 4;
        m.commit = 8;
        m.ctx = 77;
        m.ts = 1000;
        if (t == RAFT_MSG_APPEND) {
            for (i = 0; i < 3; i++) {
                e[i].index = 10u + (uint64_t)i;
                e[i].term = 4u + (uint64_t)(i > 0);
                e[i].type = (uint8_t)i;
                e[i].data = payload;
                e[i].len = (uint32_t)(5 * i);
            }
            m.entries = e;
            m.n_entries = 3;
        } else if (t == RAFT_MSG_SNAPSHOT) {
            m.snap.index = 9;
            m.snap.term = 4;
            m.snap.conf = c;
            m.offset = 4;
            m.total = 20;
            m.chunk = payload;
            m.chunk_len = 16;
            m.flags = RAFT_F_LAST;
        } else if (t == RAFT_MSG_APPEND_RESP) {
            m.flags = RAFT_F_REJECT;
            m.hint_index = 7;
            m.hint_term = 3;
        }
        buf_reset(&b);
        if (raft_msg_encode(&m, &b) == RAFT_OK)
            add_seed(T_RAFT, b.p, b.len);
    }
    buf_free(&b);
}

/* ---- v2 transport ------------------------------------------------------------ */

static const tp_addr FZ_SRV = {4, {10, 0, 0, 1}, 1, 0, 0}, FZ_CLI = {4, {10, 0, 0, 2}, 2, 0, 0};
static tp_endpoint *g_fsrv, *g_fcli;
static uint8_t g_fpub[32]; /* the server's public key */
static tp_conn *g_fconn[2]; /* [0] server side, [1] client side */
static uint64_t g_fnow, g_frng = 1;

static void fz_random(void *ud, void *out, size_t n)
{
    uint8_t *p = out;
    (void)ud;
    while (n--) {
        g_frng ^= g_frng << 13;
        g_frng ^= g_frng >> 7;
        g_frng ^= g_frng << 17;
        *p++ = (uint8_t)g_frng;
    }
}

static void fz_event(void *ud, const tp_event *ev)
{
    int side = ud == (void *)&g_fsrv ? 0 : 1;
    if (ev->type == TP_EV_ESTABLISHED)
        g_fconn[side] = ev->conn;
    else if (ev->type == TP_EV_CLOSED && g_fconn[side] == ev->conn)
        g_fconn[side] = NULL;
    else if (ev->type == TP_EV_MESSAGE)
        CHECK(ev->len <= TP_MAX_MESSAGE);
    else if (ev->type == TP_EV_DATAGRAM)
        CHECK(ev->len <= TP_MAX_DATAGRAM);
}

/* Move every due datagram both ways, `rounds` times, 1 ms apart. */
static void fz_pump(int rounds)
{
    static uint8_t pkt[V2_MAX_PACKET];
    int r, k;
    for (r = 0; r < rounds; r++) {
        for (k = 0; k < 64; k++) {
            tp_addr to;
            size_t n = tp_endpoint_send(g_fsrv, g_fnow, pkt, sizeof pkt, &to);
            if (n == 0)
                break;
            CHECK(n <= V2_MAX_PACKET);
            tp_endpoint_receive(g_fcli, g_fnow, &FZ_SRV, pkt, n);
        }
        for (k = 0; k < 64; k++) {
            tp_addr to;
            size_t n = tp_endpoint_send(g_fcli, g_fnow, pkt, sizeof pkt, &to);
            if (n == 0)
                break;
            CHECK(n <= V2_MAX_PACKET);
            tp_endpoint_receive(g_fsrv, g_fnow, &FZ_CLI, pkt, n);
        }
        g_fnow += 1000;
        tp_endpoint_on_timeout(g_fsrv, g_fnow);
        tp_endpoint_on_timeout(g_fcli, g_fnow);
    }
}

static void fz_teardown(void)
{
    tp_endpoint_free(g_fcli);
    tp_endpoint_free(g_fsrv);
    g_fcli = g_fsrv = NULL;
    g_fconn[0] = g_fconn[1] = NULL;
}

/* An established pair, made fresh when the last one closed. */
static int fz_pair(void)
{
    tp_config cfg;
    noise_keypair sk, ck;
    tp_peer peer;
    if (g_fsrv != NULL && g_fconn[0] != NULL && g_fconn[1] != NULL)
        return 0;
    fz_teardown();
    fixed_keypair(&sk, 0x31);
    fixed_keypair(&ck, 0x32);
    g_fnow = 1000000000ull;
    tp_config_default(&cfg);
    cfg.random = fz_random;
    cfg.on_event = fz_event;
    cfg.static_key = sk;
    cfg.accept_incoming = 1;
    cfg.ud = &g_fsrv;
    g_fsrv = tp_endpoint_new(&cfg, g_fnow);
    cfg.static_key = ck;
    cfg.accept_incoming = 0;
    cfg.ud = &g_fcli;
    g_fcli = tp_endpoint_new(&cfg, g_fnow);
    if (g_fsrv == NULL || g_fcli == NULL)
        return -1;
    peer.addr = FZ_SRV;
    memcpy(peer.pub, sk.pub, 32);
    memcpy(g_fpub, sk.pub, 32);
    if (tp_endpoint_connect(g_fcli, g_fnow, &peer, 1, "hi", 2, NULL, 0, NULL) == NULL)
        return -1;
    fz_pump(10);
    CHECK(g_fconn[0] != NULL && g_fconn[1] != NULL);
    return g_fconn[0] && g_fconn[1] ? 0 : -1;
}

/* Decoded frame -> bytes -> frame: the fields must survive. */
static void check_frame_roundtrip(const v2_frame *f)
{
    static uint8_t b[V2_MAX_PACKET + 64];
    v2_writer w;
    v2_reader r;
    v2_frame g;
    v2_writer_init(&w, b, sizeof b);
    switch (f->type) {
    case V2_FRAME_PADDING: v2_put_padding(&w, f->padding_len); break;
    case V2_FRAME_PING: v2_put_ping(&w); break;
    case V2_FRAME_ACK: v2_put_ack(&w, f->ranges, f->nranges, f->ack_delay_us); break;
    case V2_FRAME_STREAM: v2_put_stream(&w, f->offset, f->data, f->len); break;
    case V2_FRAME_DATAGRAM: v2_put_datagram(&w, f->dgram_type, f->data, f->len); break;
    case V2_FRAME_VOICE: v2_put_voice(&w, f->dgram_type, f->data, f->len); break;
    case V2_FRAME_TIME_REQUEST: v2_put_time_request(&w, f->t1); break;
    case V2_FRAME_TIME_RESPONSE: v2_put_time_response(&w, f->t1, f->t2, f->t3); break;
    case V2_FRAME_CLOSE: v2_put_close(&w, f->code, f->data, f->len); break;
    case V2_FRAME_RESUME_TOKEN: v2_put_resume_token(&w, f->data, f->len); break;
    case V2_FRAME_ACK_FREQUENCY: v2_put_ack_frequency(&w, f->ack_seq, f->ack_threshold); break;
    default: v2_put_path(&w, f->type, f->data); break;
    }
    if (w.err) /* only a padding run longer than the buffer may not fit */
    {
        CHECK(f->type == V2_FRAME_PADDING);
        return;
    }
    v2_reader_init(&r, b, w.len);
    CHECK(v2_frame_next(&r, &g) == 1);
    CHECK(g.type == f->type && r.off == w.len);
    switch (f->type) {
    case V2_FRAME_ACK:
        CHECK(g.nranges == f->nranges && memcmp(g.ranges, f->ranges, f->nranges * sizeof f->ranges[0]) == 0);
        CHECK(g.ack_delay_us == (f->ack_delay_us >> V2_ACK_DELAY_EXPONENT) << V2_ACK_DELAY_EXPONENT);
        break;
    case V2_FRAME_STREAM: CHECK(g.offset == f->offset); /* fall through */
    case V2_FRAME_CLOSE:
    case V2_FRAME_RESUME_TOKEN:
    case V2_FRAME_DATAGRAM:
    case V2_FRAME_VOICE:
        CHECK(g.len == f->len && memcmp(g.data, f->data, f->len) == 0);
        CHECK(f->type != V2_FRAME_CLOSE || g.code == f->code);
        CHECK((f->type != V2_FRAME_DATAGRAM && f->type != V2_FRAME_VOICE) || g.dgram_type == f->dgram_type);
        break;
    case V2_FRAME_TIME_RESPONSE: CHECK(g.t2 == f->t2 && g.t3 == f->t3); /* fall through */
    case V2_FRAME_TIME_REQUEST: CHECK(g.t1 == f->t1); break;
    case V2_FRAME_ACK_FREQUENCY: CHECK(g.ack_seq == f->ack_seq && g.ack_threshold == f->ack_threshold); break;
    default: break;
    }
}

static void fuzz_v2packet(const char *data, size_t n)
{
    static uint8_t b[V2_MAX_PACKET + 1];
    const uint8_t *p = (const uint8_t *)data;
    v2_header h;
    v2_reader r;
    v2_frame f;
    uint64_t dcid;
    int guard = 0, rc;
    if (v2_parse_header(p, n, &h) == 0) {
        g_accept[T_V2PKT]++;
        if (h.type == V2_PKT_UNKNOWN) /* the connection it names is the other side's: it is for nobody by that */
            CHECK(v2_peek_dcid(p, n, &dcid) == -1);
        else
            CHECK(v2_peek_dcid(p, n, &dcid) == 0 && dcid == h.dcid);
        CHECK(h.token_len <= V2_MAX_TOKEN && h.nversions <= V2_MAX_VERSIONS);
        if (h.type == V2_PKT_SHORT)
            CHECK(h.pn_len >= 1 && h.pn_len <= 4 && h.header_len + V2_TAG_LEN < n);
        if (h.body_len)
            CHECK(h.body >= p && h.body + h.body_len <= p + n);
    }
    /* The bytes as a frame sequence. */
    v2_reader_init(&r, p, n);
    while ((rc = v2_frame_next(&r, &f)) == 1 && guard++ < 2000) {
        CHECK(r.off <= n);
        if (f.len)
            CHECK(f.data >= p && f.data + f.len <= p + n);
        CHECK(f.type != V2_FRAME_ACK || (f.nranges >= 1 && f.nranges <= V2_MAX_ACK_RANGES));
        check_frame_roundtrip(&f);
    }
    /* The bytes as a datagram to a server with a live connection; sometimes
     * aimed at that connection's ID, or an INITIAL of whoever has the server's
     * key: nobody else gets as far as an answer. */
    if (n > V2_MAX_PACKET || fz_pair() != 0)
        return;
    memcpy(b, p, n);
    if (n >= 9 && rnd(2) && g_fconn[0] != NULL) {
        uint64_t cid = g_fconn[0]->local_cid;
        int i;
        b[0] = (uint8_t)(0x40u | (b[0] & 3u));
        for (i = 0; i < 8; i++)
            b[1 + i] = (uint8_t)(cid >> (56 - 8 * i));
    } else if (n == V2_INITIAL_SIZE && rnd(2)) {
        v2_header ini;
        if (v2_parse_header(b, n, &ini) == 0 && ini.type == V2_PKT_INITIAL && ini.dcid == 0 &&
            knock_make(b + V2_LONG_HEADER_LEN + 1u, g_fpub, ini.version, ini.scid) == 0)
            b[V2_LONG_HEADER_LEN] = TP_KNOCK_LEN;
    }
    tp_endpoint_receive(g_fsrv, g_fnow, rnd(4) ? &FZ_CLI : &FZ_SRV, b, n);
    fz_pump(1);
}

static void fuzz_v2frames(const char *data, size_t n)
{
    int side;
    tp_conn *c;
    if (n > V2_MAX_PACKET || fz_pair() != 0)
        return;
    side = (int)rnd(2);
    c = g_fconn[side];
    if (tp_conn_inject_plaintext(c, g_fnow, (const uint8_t *)data, n) == 0)
        g_accept[T_V2FRAMES]++;
    /* the pair keeps working (or closes cleanly) after whatever that was */
    fz_pump(1 + (int)rnd(3));
    if (g_fconn[0] != NULL && g_fconn[1] != NULL) {
        CHECK(tp_conn_stream_pending(g_fconn[0]) <= 256u * 1024u + TP_MAX_MESSAGE + 8u);
        if (rnd(8) == 0)
            (void)tp_conn_send_message(g_fconn[1], "ping", 4);
    }
}

static int hexdigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

/* Frame sequences and packets for the v2 seeds. */
static void v2_seeds(void)
{
    static uint8_t b[V2_MAX_PACKET];
    v2_writer w;
    v2_range rr[3] = {{1010, 1000}, {995, 990}, {500, 500}};
    size_t n;
    FILE *fp;
    v2_writer_init(&w, b, sizeof b);
    v2_put_ping(&w);
    v2_put_ack(&w, rr, 3, 25000);
    v2_put_stream(&w, 0, "\x05hello", 6);
    v2_put_datagram(&w, 7, "pos", 3);
    v2_put_time_request(&w, 1000000123);
    v2_put_time_response(&w, 1, 2, 3);
    v2_put_resume_token(&w, "tok", 3);
    v2_put_path(&w, V2_FRAME_PATH_CHALLENGE, (const uint8_t *)"abcdefgh");
    v2_put_path(&w, V2_FRAME_PATH_RESPONSE, (const uint8_t *)"abcdefgh");
    v2_put_padding(&w, 5);
    add_seed(T_V2FRAMES, (const char *)b, w.len);
    add_seed(T_V2PKT, (const char *)b, w.len);
    v2_writer_init(&w, b, sizeof b);
    v2_put_stream(&w, 6, "\x03" "abc\x02xy", 7);
    v2_put_close(&w, 0x100, "bye", 3);
    add_seed(T_V2FRAMES, (const char *)b, w.len);
    n = v2_write_initial(b, sizeof b, V2_VERSION, 0, 0x0102030405060708ull, NULL, 0, b + 600, 200);
    add_seed(T_V2PKT, (const char *)b, n);
    n = v2_write_short_header(b, sizeof b, 0x0102030405060708ull, 5, 1);
    memset(b + n, 0x5a, 40);
    add_seed(T_V2PKT, (const char *)b, n + 40);
    /* the golden fixtures, when run from the repository root */
    fp = fopen("tests/fixtures/v2/transport.tsv", "rb");
    if (fp != NULL) {
        char line[4096];
        while (fgets(line, sizeof line, fp) != NULL) {
            char *hex = strchr(line, '\t');
            size_t k = 0;
            if (line[0] == '#' || hex == NULL)
                continue;
            hex++;
            while (k < sizeof b && hexdigit(hex[2 * k]) >= 0 && hexdigit(hex[2 * k + 1]) >= 0) {
                b[k] = (uint8_t)(hexdigit(hex[2 * k]) * 16 + hexdigit(hex[2 * k + 1]));
                k++;
            }
            add_seed(T_V2PKT, (const char *)b, k);
            if (strncmp(line, "frame-", 6) == 0)
                add_seed(T_V2FRAMES, (const char *)b, k);
        }
        fclose(fp);
    }
}

/* Fixture TSVs: the raw line is the 4th tab-separated column. */
static void load_tsv(const char *path)
{
    char line[8192];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "fuzz: cannot open %s\n", path);
        exit(2);
    }
    while (fgets(line, sizeof line, fp) != NULL) {
        char *raw = line;
        int tabs = 0;
        size_t n;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        while (tabs < 3 && (raw = strchr(raw, '\t')) != NULL) {
            raw++;
            tabs++;
        }
        if (raw == NULL)
            continue;
        n = strcspn(raw, "\r\n");
        memcpy(raw + n, "\r\n", 2);
        add_seed(T_FSD, raw, n + 2);
        add_seed(T_V2FSD, raw, n + 2);
        { /* every field is a number seed; the line, quoted, a JSON seed */
            char *f = raw, *end = raw + n, q[8192];
            while (f <= end) {
                char *c = memchr(f, ':', (size_t)(end - f));
                if (c == NULL)
                    c = end;
                add_seed(T_NUMBER, f, (size_t)(c - f));
                f = c + 1;
            }
            q[0] = '"';
            memcpy(q + 1, raw, n);
            q[n + 1] = '"';
            add_seed(T_JSON, q, n + 2);
        }
    }
    fclose(fp);
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* v2 fixture files: records of `key value` lines; hex lines are concatenated
 * into one message, fsd lines are FSD seeds. */
static void load_v2(const char *path)
{
    static char line[16384];
    static char msg[V2_MSG_MAX + 1];
    size_t mn = 0;
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "fuzz: cannot open %s\n", path);
        exit(2);
    }
    for (;;) {
        char *got = fgets(line, sizeof line, fp);
        size_t n;
        if (got == NULL || line[0] == '\n' || line[0] == '\r') {
            if (mn)
                add_seed(T_V2MSG, msg, mn);
            mn = 0;
            if (got == NULL)
                break;
            continue;
        }
        n = strcspn(line, "\r\n");
        line[n] = '\0';
        if (strncmp(line, "hex ", 4) == 0) {
            const char *h = line + 4;
            while (*h) {
                if (*h == ' ') {
                    h++;
                    continue;
                }
                if (hexval(h[0]) < 0 || hexval(h[1]) < 0 || mn >= V2_MSG_MAX)
                    break;
                msg[mn++] = (char)(hexval(h[0]) * 16 + hexval(h[1]));
                h += 2;
            }
        } else if (strncmp(line, "fsd ", 4) == 0 || strncmp(line, "fsd-out ", 8) == 0) {
            char *v = strchr(line, ' ');
            while (*v == ' ')
                v++;
            add_seed(T_V2FSD, v, strlen(v)); /* \xNN escapes stay literal: still FSD text */
        }
    }
    fclose(fp);
}

/* Body fixtures (tests/fixtures/v2/state, voice, tests/fixtures/ctl): name, state|demand or a kind of voice body, hex body. */
static void load_v2_bodies(const char *path)
{
    char line[8192], body[4096];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "fuzz: cannot open %s\n", path);
        exit(2);
    }
    while (fgets(line, sizeof line, fp) != NULL) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        size_t bn = 0;
        if (line[0] == '#' || t2 == NULL)
            continue;
        for (t2++; hexval(t2[0]) >= 0 && hexval(t2[1]) >= 0 && bn < sizeof body; t2 += 2)
            body[bn++] = (char)(hexval(t2[0]) * 16 + hexval(t2[1]));
        add_seed(strstr(path, "fixtures/ctl/") != NULL ? T_CTLVOICE
                 : strstr(path, "v2/voice/") != NULL ? T_V2VOICE
                 : strncmp(t1 + 1, "demand", 6) == 0 ? T_V2DEMAND : T_V2STATE, body, bn);
    }
    fclose(fp);
}

/* ---- target: the wind ------------------------------------------------------------------------- */

static void wind_sane(const sbx_windgrid *g)
{
    static const double alts[] = {-1000.0, 0.0, 5000.0, 33333.0, 70000.0};
    sbx_wind w;
    size_t i;
    memset(&w, 0, sizeof w);
    w.real = 1;
    w.t0 = sbx_windgrid_valid(g);
    w.g[0] = g;
    for (i = 0; i < 20; i++) {
        sbx_air_now a;
        sbx_pt p;
        p.lat = i < 2 ? (i ? 90.0 : -90.0) : (double)rnd(1801) / 10.0 - 90.0;
        p.lon = i < 2 ? 180.0 : (double)rnd(3601) / 10.0 - 180.0;
        sbx_wind_at(&w, p, alts[i % 5u], 0, &a);
        CHECK(isfinite(a.w.u) && isfinite(a.w.v) && isfinite(a.temp_c) && isfinite(a.gust));
        CHECK(fabs(a.w.u) < 700.0 && fabs(a.w.v) < 700.0 && fabs(a.temp_c) < 205.0 && a.gust >= 0.0);
    }
}

static void fuzz_grib(const char *data, size_t n)
{
    static char t[SBX_WG_TILE_TEXT + 1u];
    unsigned char have[SBX_WG_TILES];
    sbx_windgrid *g = NULL, *part;
    unsigned tile = (unsigned)rnd(SBX_WG_TILES), k = (unsigned)rnd(3);
    int rc = sbx_grib_winds(slice_make(data, n), &g);
    CHECK(rc >= SBX_GRIB_OK && rc <= SBX_GRIB_MEMORY && (rc == SBX_GRIB_OK) == (g != NULL));
    if (g == NULL)
        return;
    g_accept[T_GRIB]++;
    wind_sane(g);
    sbx_windgrid_tile_write(g, tile, t);
    CHECK(strlen(t) == SBX_WG_TILE_TEXT);
    while (k-- > 0)
        t[rnd(SBX_WG_TILE_TEXT)] = (char)rnd(256);
    part = sbx_windgrid_new(sbx_windgrid_valid(g));
    CHECK(part != NULL);
    if (sbx_windgrid_tile_read(part, tile, slice_make(t, SBX_WG_TILE_TEXT - (rnd(8) == 0))) == 0) {
        memset(have, 0, sizeof have);
        have[tile] = 1;
        sbx_windgrid_tiles_finish(part, have);
        wind_sane(part);
    }
    sbx_windgrid_drop(part);
    sbx_windgrid_drop(g);
}

static void fuzz_gribidx(const char *data, size_t n)
{
    sbx_grib_piece p[SBX_GRIB_PIECES_MAX];
    size_t i, k = sbx_grib_pieces(slice_make(data, n), p);
    CHECK(k <= SBX_GRIB_PIECES_MAX);
    g_accept[T_GRIBIDX] += k > 0;
    for (i = 0; i < k; i++)
        CHECK(p[i].from <= p[i].to);
}

static void fuzz_metar(const char *data, size_t n)
{
    const int64_t now = 1767268800; /* 2026-01-01 12:00 */
    int64_t at = sbx_wind_metar_time(slice_make(data, n), now);
    sbx_wind_report r;
    CHECK(at <= now + 3600 && at > now - 32 * 86400);
    if (sbx_wind_metar(slice_make(data, n), &r) == 0) {
        sbx_blow b = sbx_blow_of(&r);
        g_accept[T_METAR]++;
        CHECK(isfinite(b.w.u) && isfinite(b.w.v) && b.gust >= 0.0 && fabs(b.w.u) < 251.0 && fabs(b.w.v) < 251.0);
    }
    (void)sbx_wind_group(slice_make(data, n), &r);
}

/* "file NAME BASE64" */
static void load_grib(const char *path)
{
    static char line[4u * MAX_INPUT];
    static unsigned char f[4u * MAX_INPUT];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "fuzz: cannot open %s\n", path);
        exit(2);
    }
    while (fgets(line, sizeof line, fp) != NULL) {
        const char *t = strchr(line, '\t'), *u = t != NULL ? strchr(t + 1, '\t') : NULL;
        if (strncmp(line, "file\t", 5) == 0 && u != NULL)
            add_seed(T_GRIB, (const char *)f, base64_decode(slice_make(u + 1, strcspn(u + 1, "\r\n")), f, sizeof f));
    }
    fclose(fp);
}

static void wind_seeds(void)
{
    add_seed_cstr(T_GRIBIDX, "355:22000000:d=2026122900:TMP:500 mb:12 hour fcst:\n356:22131193:d=2026122900:UGRD:500 mb:12 hour fcst:\n"
                             "357:22231193:d=2026122900:VGRD:500 mb:12 hour fcst:\n358:22331193:d=2026122900:HGT:500 mb:12 hour fcst:\n");
    add_seed_cstr(T_GRIBIDX, "1:0:d=2026122900:UGRD:1000 mb:12 hour fcst:\n2:99:d=2026122900:VGRD:850 mb:anl:");
    add_seed_cstr(T_METAR, "EIDW 291730Z 27015G25KT 240V300 9999 FEW025 08/04 Q1011 NOSIG");
    add_seed_cstr(T_METAR, "METAR UUEE 291730Z 27008G12MPS CAVOK");
    add_seed_cstr(T_METAR, "KJFK 291751Z VRB03KT 10SM");
    add_seed_cstr(T_METAR, "EIDW 291730Z /////KT 00000KT P199KT 360100KMH");
    add_seed_cstr(T_METAR, "27015g25kt");
}

static void sweatbox_seeds(void)
{
    static const char *const flights[] = {
        "taxi b a d 27 hs c\nadd v s p @2\nwait 60\ncto\nres\nef 09\nwait 120\nctomlt\ntg",
        "taxi b 09 19 hs a\nel c\nerd 09\nin 5 say 118.6 hello\ncross 01\nwait 100\npos\nlahso 01\nps 1.5\nwait 200\nga",
        "arrivals 27 3 5 jj\nwait 60\ndepartures 3\nwait 100\nback 60\nskip 30\ntaxi a c @3\nml3\nmls",
        "amend 9999900|A320|EIDW|EGLL|I|DCT \xc3\xa9|caf\xc3\xa9 \xff\nwait 5\namend -7||||V||\nun",
        "scenario EIN9|2|A320|\xe2\x82\xac \xff|DCT|9999900|9999|0|JIS|taxi c a b 09|in 3 remarks \xc3|p\nun\nwait 9\ncto",
        "scenario EIN8|3|B738|x|y|100|1200|5|JIS|in 1 un|p|del\nscenario EIN7|1|C172|x|y|100|1200|2147483647|PVN|taxi b\nun\nwait 9",
        "p\nadd i l j LUMIX 9000\nun\ncfix kugan above 8000 250\nrte kugan x7 xdb\nat xdb fh 120\ndvia\nwait 200\nhhere\nefc 5\nwait 60\natx\nxhold",
        "p\nadd i l j KUGAN 9000\nfp b738 90 eidw kugan cav xdb brv velbo xxxx\nfh 200\nun\nwait 60\non course\nproceed dct lumix, proceed on course",
        "p\nadd i l j KUGAN 9000 B738\nun\ndct lumix then banor\ndct lumix banor xdb onc\ndct lumix only\ncleared as filed\nat lumix resume own navigation\nwait 200",
        "dct xdb\nthen kugan banor\nthen after kugan velbo\nskipfix velbo\nhfix xdb 280 l 1\noffset r 5\nvia x7 banor\narc xdb 12 l until 190\nwait 300",
        "add i h j -90 20 6000\nint xdb 280\nradial xdb 100 out\nat 5nm from xdb at 3000 dct kugan\nreport 5000\ncm 9000 by xdb\nspd 210 until xdb\nwait 200",
        "expect 27\napp 27 straight\nptac 250 3000 27\nloc 27\nvisual 27\ncircle 19\nsidestep 09\ncapp\nmissed\nwait 100\nga 120 3000\nrejoin",
        "add v s h @3\nadd i h j 09 10\nwait 5\nrename EINAB\norbit l\ndct @2\nctopp 90\nwait 60\nland @2\nwait 100",
        "wind 270/15g25\nadd i l j 27 6\nwind fl300 280/90 fl100 250/40\nwind xxdk 100/20\nwait 60\nwind\nwind fl100 off\nwind real\nwait 5",
        "add i l j eitu/27 6\nadd v s p @eitu/1\nadd i l j @eitu/2\nel 27\nct\ntaxi 27\ntaxi eitu/27\ncto\nin 200 add i l j eitu/27 9\nwait 60\ncl 27\nelb 27\nwait 60",
        "wind eitu 290/20\nadd i l j 27 9\ncl eitu/27\nadd v s p eitu/27 4\nreturn eitu/09\nfp a320 60 eitt dct eitu\nerb eitu/27\nin 30 taxi 09\nwait 90\nhold",
        "wind real\nwind eitt 030/10\nadd i l j 27 6\nwait 20\nwind eitt real\nwind none\nwind 5000 vrb/3",
    };
    sbx_air air;
    sbx_issues is;
    size_t i;
    buf b, named;
    buf_init(&b, 1u << 20);
    for (i = 0; i < sbx_cmd_count(); i++)
        add_seed_cstr(T_SWEATBOX, sbx_cmd_at(i)->example);
    for (i = 0; i < sizeof flights / sizeof flights[0]; i++) {
        sbx_sim *s = sweatbox_new();
        size_t lines = 0;
        add_seed_cstr(T_SWEATBOX, flights[i]);
        sbx_sim_command(s, 0, "add v s p @1", sweatbox_line, &lines);
        sbx_sim_command(s, 0, "add i l j 27 6", sweatbox_line, &lines);
        sbx_sim_command(s, 0, "add v s p -90 4 1500", sweatbox_line, &lines);
        sweatbox_run(s, slice_cstr(flights[i]), 0);
        buf_reset(&b);
        CHECK(sbx_sim_save(s, &b) == 0 && b.len < MAX_INPUT);
        add_seed(T_SESSION, b.p, b.len);
        CHECK(sbx_scenario_read(slice_cstr("{\"format\":\"openfsd scenario\",\"version\":2,\"aircraft\":[{\"callsign\":\"EIN99\",\"type\":\"A320\","
                                           "\"after\":300,\"at\":{\"airport\":\"EITU\",\"stand\":\"3\"}}]}"), &air, NULL, NULL) == 0);
        sbx_issues_init(&is);
        CHECK(sbx_sim_add_scenario(s, &air, &is) == 1);
        sbx_issues_free(&is);
        sbx_air_free(&air);
        buf_reset(&b);
        CHECK(sbx_sim_save(s, &b) == 0 && b.len < MAX_INPUT);
        CHECK(slice_has_prefix(buf_slice(&b), "openfsd sweatbox session 3\n"));
        add_seed(T_SESSION, b.p, b.len);
        buf_init(&named, b.len - 100u); /* so that the second layout is only named */
        CHECK(sbx_sim_save_with(s, &named, sweatbox_name, NULL) == 0);
        add_seed(T_SESSION, named.p, named.len);
        buf_free(&named);
        sbx_sim_free(s);
    }
    buf_free(&b);
}

static void builtin_seeds(void)
{
    static const char *const json[] = {
        "{\"cid\": 100000, \"password\": \"hunter2\"}",
        "{\"first_name\":\"Jos\\u00e9\",\"last_name\":\"\\ud83d\\ude00\",\"network_rating\":-1}",
        "[true,false,null,0,-0,1.5e10,-2E-5,\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"]",
        "{\"a\":{\"b\":{\"c\":[[[[[]]]]]}},\"d\":[{},{}]}",
        "{\"alg\":\"HS256\",\"typ\":\"JWT\"}",
        "{\"iss\":\"openfsd\",\"sub\":100000,\"exp\":1767225600,\"token_type\":\"fsd\"}",
        "{\"key\":\"welcome_message\",\"value\":\"Hello\\nworld\"}",
        "\"caf\xc3\xa9 \xe9 \xed\xa0\x80 \xf4\x90\x80\x80\"",
        "9223372036854775807",
        "[-9223372036854775808, 9223372036854775808, 1e400]",
    };
    static const char *const nums[] = {"41.0844150", "-73.1060790", "+5", "-", ".", "5.", ".5", "88e4",
                                       "9223372036854775807", "-9223372036854775808", "18446744073709551615",
                                       "18446744073709551616", "ffffffffffffffff", "4290776072", "0x10",
                                       "1e5", "nan", "-inf", " 1", "00012", "-0.0000"};
    static const char *const configs[] = {
        "{\"request\":\"full\"}",
        "{\"config\":{\"is_full_data\":true,\"lights\":{\"strobe_on\":false,\"landing_on\":true,\"taxi_on\":false,"
        "\"beacon_on\":true,\"nav_on\":true,\"logo_on\":false},\"engines\":{\"1\":{\"on\":true,\"is_reversing\":"
        "false},\"2\":{\"on\":true,\"is_reversing\":true}},\"gear_down\":true,\"flaps_pct\":15,\"spoilers_out\":"
        "false,\"on_ground\":true,\"static_cg_height\":10.4399995803833}}",
        "{\"config\":{\"flaps_pct\":10}}",
        "{\"config\":{\"is_full_data\":false,\"engines\":{\"4\":{\"on\":false}},\"gear_down\":null}}",
    };
    size_t i;
    for (i = 0; i < sizeof json / sizeof json[0]; i++)
        add_seed_cstr(T_JSON, json[i]);
    for (i = 0; i < sizeof configs / sizeof configs[0]; i++)
        add_seed_cstr(T_ACCONFIG, configs[i]);
    for (i = 0; i < sizeof nums / sizeof nums[0]; i++) {
        add_seed_cstr(T_NUMBER, nums[i]);
        add_seed_cstr(T_CODEC, nums[i]);
    }
    add_seed_cstr(T_FSD, "$CQA:B:CAPS\r\n#TMA:B:x\n\r\n@S:N1:1200:1:40.6:-73.7:100:0:0:0\r\n");

    crypto_setup();
    add_seed(T_NOISE, (const char *)g_msg1, g_msg1_n);
    add_seed(T_NOISE, (const char *)g_msg2, g_msg2_n);
    add_seed(T_AEAD, (const char *)g_sealed, sizeof g_sealed);
    {
        char link[JOINLINK_MAX + 1];
        noise_keypair kp;
        static const char *const hosts[] = {"fsd.example.org", "192.0.2.1", "2001:db8::1", "a-b.c"};
        fixed_keypair(&kp, 0x55);
        for (i = 0; i < sizeof hosts / sizeof hosts[0]; i++) {
            int m = joinlink_format(link, sizeof link, hosts[i], (uint16_t)(6809 + i), kp.pub);
            if (m > 0)
                add_seed(T_LINK, link, (size_t)m);
        }
        add_seed_cstr(T_LINK, "OPENFSD://[::ffff:192.0.2.1]:1/#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    }
    add_seed(T_V2MSG, "\x18\x00\x00\x00\x00\x00\x00\x00\x01\x02\x01x", 12);
    add_seed(T_V2MSG, "\x67\x01\x02", 3);
    /* one parked full record, one empty delta; one tier-A demand */
    add_seed(T_V2STATE, "\x40\x42\x0f\x00\x02\x01\x10\x01\x00\x27\xf0\xd8\x3a\x5d\x35\xab\x85\xcb\xb0\x04\x00"
                        "\x00\x40\x00\x00\x01\x14\x02\x00\x01\x00\x00", 32);
    add_seed(T_V2DEMAND, "\x01\x01\x01\x00\x00\x00\xb0\xea\x01\x28\xa1\x03\xb0\x0b\x1e\x98\x75", 17);
    /* a client's frame, two frames and END; a server's frame, for two radios */
    add_seed(T_V2VOICE, "\x00\x05\x02\xe8\x03xyz", 8);
    add_seed(T_V2VOICE, "\x02\x05\x81\x80\x80\x80\x08\xe8\x03\x02xyzz", 14);
    add_seed(T_V2VOICE, "\x01\x05\x02\xec\x03", 5);
    add_seed(T_V2VOICE, "\x24\x02\xff\x00\x1a\x2c\x01\xe9\x03x", 10);
    add_seed_cstr(T_V2FSD, "#TMN1:N2:caf\xe9");
    /* one frame; two; two with a length; three, padded; four with lengths (2, 252, 1, then 17 are left), padded */
    add_seed_cstr(T_OPUS, "\x48Shamrock one two three");
    add_seed_cstr(T_OPUS, "\x41" "aaaabbbb");
    add_seed_cstr(T_OPUS, "\x42\x03" "aaabbbbb");
    add_seed(T_OPUS, "\x43\x43\x05" "aabbcc\0\0\0\0\0", 14);
    {
        static const char four[280] = "\xe3\xc4\x01\x02\xfc\x00\x01";
        add_seed(T_OPUS, four, sizeof four);
    }
    v2_seeds();
    raft_seeds();
    seed_net();
    sweatbox_seeds();
    file_seeds();
}

static const char *const DICT[] = {
    ":", "\r\n", "\n", "\r", "\\", "\"", "\\u", "\\ud800", "\\udc00", "\\ud83d\\ude00", "\\u0000",
    "{\"a\":", "[", "]", "{", "}", ",", "-", "+", ".", "e", "E", "1e999", "999999999999999999999",
    "nan", "inf", "#AP", "#AA", "$CQ", "$CR", "#TM", "$FP", "@", "%", "^", "'", "SERVER", "*S", "@49999",
    "\xff", "\xc3\xa9", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe0\x80\x80", "\x1b[31m", "true", "null",
    "openfsd://", "[", "]:", "#", "/#", "-_", "::",
};

static const char INTERESTING[] = ":\r\n\0\\\"{}[],-+.eEu0123456789@#$%^'\x7f\x80\xc3\xff";

static size_t mutate(char *buf_, size_t n, int target)
{
    int rounds = rnd(2) ? 1 : 2 + (int)rnd(7), r;
    for (r = 0; r < rounds; r++) {
        size_t pos = rnd(n + 1), len;
        switch (rnd(10)) {
        case 0: /* flip a bit */
            if (n)
            {
                size_t k = rnd(n);
                buf_[k] = (char)((unsigned char)buf_[k] ^ (1u << rnd(8)));
            }
            break;
        case 1: /* overwrite with an interesting byte */
            if (n)
                buf_[rnd(n)] = INTERESTING[rnd(sizeof INTERESTING - 1)];
            break;
        case 2: /* insert an interesting byte */
            if (n < MAX_INPUT) {
                memmove(buf_ + pos + 1, buf_ + pos, n - pos);
                buf_[pos] = INTERESTING[rnd(sizeof INTERESTING - 1)];
                n++;
            }
            break;
        case 3: /* delete a range */
            len = rnd(n - (pos < n ? pos : n) + 1);
            if (pos < n) {
                memmove(buf_ + pos, buf_ + pos + len, n - pos - len);
                n -= len;
            }
            break;
        case 4: /* duplicate a range */
            if (n) {
                size_t from = rnd(n), cnt = 1 + rnd(n - from);
                if (cnt > MAX_INPUT - n)
                    cnt = MAX_INPUT - n;
                memmove(buf_ + pos + cnt, buf_ + pos, n - pos);
                memmove(buf_ + pos, buf_ + (from >= pos ? from + cnt : from), cnt);
                n += cnt;
            }
            break;
        case 5: /* splice in part of another seed */
            if (g_nseeds[target]) {
                const blob *o = &g_seeds[target][rnd(g_nseeds[target])];
                size_t from = rnd(o->n + 1), cnt = rnd(o->n - from + 1);
                if (cnt > MAX_INPUT - n)
                    cnt = MAX_INPUT - n;
                memmove(buf_ + pos + cnt, buf_ + pos, n - pos);
                memcpy(buf_ + pos, o->p + from, cnt);
                n += cnt;
            }
            break;
        case 6: /* long run of one byte: limits, depth, digit overflow */
            len = rnd(4) == 0 ? rnd(FSD_MAX_LINE + 64u) : rnd(400);
            if (len > MAX_INPUT - n)
                len = MAX_INPUT - n;
            {
                char c = rnd(2) ? INTERESTING[rnd(sizeof INTERESTING - 1)] : (char)rnd(256);
                memmove(buf_ + pos + len, buf_ + pos, n - pos);
                memset(buf_ + pos, c, len);
                n += len;
            }
            break;
        case 7: /* truncate */
            n = pos;
            break;
        default: /* insert a dictionary token */
        {
            const char *t = DICT[rnd(sizeof DICT / sizeof DICT[0])];
            len = strlen(t);
            if (strcmp(t, "\\u0000") != 0 && rnd(16) == 0)
                len = 1; /* sometimes just the first byte */
            if (len <= MAX_INPUT - n) {
                memmove(buf_ + pos + len, buf_ + pos, n - pos);
                memcpy(buf_ + pos, t, len);
                n += len;
            }
            break;
        }
        }
    }
    return n;
}

static void run_target(int target, const char *p, size_t n)
{
    switch (target) {
    case T_FSD: fuzz_fsd(p, n); break;
    case T_JSON: fuzz_json(p, n); break;
    case T_NUMBER: fuzz_number(p, n); break;
    case T_NOISE: fuzz_noise(p, n); break;
    case T_AEAD: fuzz_aead(p, n); break;
    case T_LINK: fuzz_link(p, n); break;
    case T_STUN: fuzz_stun(p, n); break;
    case T_ROUTER: fuzz_router(p, n); break;
    case T_V2MSG: fuzz_v2msg(p, n); break;
    case T_V2FSD: fuzz_v2fsd(p, n); break;
    case T_V2PKT: fuzz_v2packet(p, n); break;
    case T_V2FRAMES: fuzz_v2frames(p, n); break;
    case T_V2STATE: fuzz_v2state(p, n); break;
    case T_V2DEMAND: fuzz_v2demand(p, n); break;
    case T_RAFT: fuzz_raft(p, n); break;
    case T_ACCONFIG: fuzz_acconfig(p, n); break;
    case T_OPUS: fuzz_opus(p, n); break;
    case T_V2VOICE: fuzz_v2voice(p, n); break;
    case T_CTLVOICE: fuzz_ctlvoice(p, n); break;
    case T_SWEATBOX: fuzz_sweatbox(p, n); break;
    case T_SESSION: fuzz_session(p, n); break;
    case T_APT: fuzz_airport(p, n, 1); break;
    case T_AIRPORT: fuzz_airport(p, n, 0); break;
    case T_AIR: fuzz_scenario(p, n, 1); break;
    case T_SCENARIO: fuzz_scenario(p, n, 0); break;
    case T_APTDAT: fuzz_aptdat(p, n); break;
    case T_APTINDEX: fuzz_aptindex(p, n); break;
    case T_APTPACK: fuzz_aptpack(p, n); break;
    case T_NAV: fuzz_nav(p, n); break;
    case T_NAVXP: fuzz_navxp(p, n); break;
    case T_NAV424: fuzz_nav424(p, n); break;
    case T_ZIP: fuzz_zip(p, n); break;
    case T_INFLATE: fuzz_inflate(p, n); break;
    case T_GRIB: fuzz_grib(p, n); break;
    case T_GRIBIDX: fuzz_gribidx(p, n); break;
    case T_METAR: fuzz_metar(p, n); break;
    default: fuzz_codec(p, n); break;
    }
}

static int arg_num(const char *s, unsigned long long *out)
{
    int64_t v;
    if (slice_to_i64(slice_cstr(s), &v) != 0 || v < 0)
        return -1;
    *out = (unsigned long long)v;
    return 0;
}

static int replay(const char *target, const char *path)
{
    FILE *fp = fopen(path, "rb");
    int t;
    for (t = 0; t < T_COUNT; t++)
        if (strcmp(target, TARGET_NAMES[t]) == 0)
            break;
    if (fp == NULL || t == T_COUNT) {
        fprintf(stderr, "fuzz: usage: fuzz -r fsd|json|number|codec|noise|aead|link|v2msg|v2fsd|v2packet|v2frames|"
                        "v2state|v2demand|raft|acconfig|opus|v2voice|ctlvoice|stun|router|sweatbox|session|"
                        "apt|air|airport|scenario|aptdat|aptindex|aptpack|nav|navxp|nav424|zip|inflate|grib|gribidx|metar <file>\n");
        if (fp)
            fclose(fp);
        return 2;
    }
    g_replay = 1;
    g_input_n = fread(g_input, 1, sizeof g_input, fp);
    fclose(fp);
    g_target = t;
    g_rng = 0x9E3779B97F4A7C15ull;
    crypto_setup();
    run_target(t, g_input, g_input_n);
    printf("fuzz: replay of %s passed\n", path);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long long max_iter = 0, seconds = 60, seed = (unsigned long long)time(NULL), v;
    unsigned long total = 0;
    time_t start = time(NULL);
    int i, t, only = -1;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { /* that target alone */
            for (only = 0, i++; only < T_COUNT - 1 && strcmp(argv[i], TARGET_NAMES[only]) != 0; only++)
                ;
            continue;
        }
        if (strcmp(argv[i], "-r") == 0 && i + 2 < argc)
            return replay(argv[i + 1], argv[i + 2]);
        if (i + 1 < argc && argv[i][0] == '-' && argv[i][1] != '\0' && strchr("ntso", argv[i][1]) &&
            argv[i][2] == '\0') {
            char opt = argv[i][1];
            const char *val = argv[++i];
            if (opt == 'o') {
                g_crash_dir = val;
                continue;
            }
            if (arg_num(val, &v) != 0) {
                fprintf(stderr, "fuzz: bad number %s\n", val);
                return 2;
            }
            if (opt == 'n')
                max_iter = v;
            else if (opt == 't')
                seconds = v;
            else
                seed = v;
            continue;
        }
        {
            size_t len = strlen(argv[i]);
            if (strstr(argv[i], "/sweatbox/wind/") != NULL)
                load_grib(argv[i]);
            else if (strstr(argv[i], "/sweatbox/") != NULL)
                load_sweatbox(argv[i]);
            else if (len > 4 && strcmp(argv[i] + len - 4, ".txt") == 0)
                load_v2(argv[i]);
            else if (strstr(argv[i], "v2/state/") != NULL || strstr(argv[i], "v2/voice/") != NULL ||
                     strstr(argv[i], "fixtures/ctl/") != NULL)
                load_v2_bodies(argv[i]);
            else
                load_tsv(argv[i]);
        }
    }
    builtin_seeds();
    wind_seeds();
#ifdef FUZZ_SANITIZER
    __sanitizer_set_death_callback(save_crash);
#endif
    g_seed = seed;
    g_rng = seed * 0x9E3779B97F4A7C15ull + 1u;
    printf("fuzz: seed %llu, %llu s, %llu iterations max (0 = no limit), seeds", seed, seconds, max_iter);
    for (t = 0; t < T_COUNT; t++)
        printf(" %s=%zu", TARGET_NAMES[t], g_nseeds[t]);
    printf("\n");
    fflush(stdout);

    for (g_iter = 0; max_iter == 0 || g_iter < max_iter; g_iter++) {
        const blob *s;
        if ((g_iter & (only < 0 ? 4095u : 63u)) == 0 && seconds && (unsigned long long)(time(NULL) - start) >= seconds)
            break;
        t = only >= 0 ? only : (int)(g_iter % T_COUNT);
        g_target = t;
        s = &g_seeds[t][rnd(g_nseeds[t])];
        memcpy(g_input, s->p, s->n);
        g_input_n = s->n;
        if (t == T_FSD && rnd(4) == 0) { /* several lines per read */
            const blob *o = &g_seeds[t][rnd(g_nseeds[t])];
            if (o->n <= MAX_INPUT - g_input_n) {
                memcpy(g_input + g_input_n, o->p, o->n);
                g_input_n += o->n;
            }
        }
        if (((t >= T_APT && t <= T_APTDAT) || t == T_NAVXP || t == T_NAV424) && rnd(4) != 0)
            g_input_n = mutate_rows(g_input, g_input_n, t);
        else if (t == T_NAV && rnd(8) != 0)
            g_input_n = mutate_nav(g_input, g_input_n);
        else if (t == T_SESSION && rnd(4) != 0)
            g_input_n = mutate_session(g_input, g_input_n);
        else if (t == T_SWEATBOX && rnd(4) != 0)
            g_input_n = mutate_lines(g_input, g_input_n);
        else if (rnd(16) != 0)
            g_input_n = mutate(g_input, g_input_n, t);
        run_target(t, g_input, g_input_n);
        g_iter_count[t]++;
        total++;
    }
    printf("fuzz: %lu iterations in %ld s, 0 failures\n", total, (long)(time(NULL) - start));
    for (t = 0; t < T_COUNT; t++)
        printf("  %-8s %10lu runs, %10lu accepted\n", TARGET_NAMES[t], g_iter_count[t], g_accept[t]);
    return 0;
}
