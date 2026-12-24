/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "proto/build.h"

#define CRLF "\r\n"

static void put_filtered(buf *b, slice s, int allow_colon)
{
    size_t i, run = 0;
    for (i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (c == '\r' || c == '\n' || c == '\0' || (c == ':' && !allow_colon)) {
            buf_put(b, s.p + run, i - run);
            run = i + 1u;
        }
    }
    buf_put(b, s.p + run, s.n - run);
}

void fsd_put_field(buf *b, slice s) { put_filtered(b, s, 0); }
void fsd_put_text(buf *b, slice s) { put_filtered(b, s, 1); }

static void sep(buf *b) { buf_putc(b, ':'); }

void fsd_build_server_ident(buf *b, slice version, slice initial_challenge)
{
    buf_puts(b, "$DISERVER:CLIENT:");
    fsd_put_field(b, version);
    sep(b);
    fsd_put_field(b, initial_challenge);
    buf_puts(b, CRLF);
}

void fsd_build_error(buf *b, slice to, int code, slice param, slice message)
{
    char digits[3];
    buf_puts(b, "$ERserver:");
    fsd_put_field(b, to);
    sep(b);
    /* FSD formats the code as three digits (%03d); VRC and vatSys expect it. */
    if (code < 0 || code > 999)
        code = 0;
    digits[0] = (char)('0' + code / 100);
    digits[1] = (char)('0' + code / 10 % 10);
    digits[2] = (char)('0' + code % 10);
    buf_put(b, digits, 3);
    sep(b);
    fsd_put_field(b, param);
    sep(b);
    fsd_put_text(b, message);
    buf_puts(b, CRLF);
}

void fsd_build_text(buf *b, slice from, slice to, slice message)
{
    buf_puts(b, "#TM");
    fsd_put_field(b, from);
    sep(b);
    fsd_put_field(b, to);
    sep(b);
    fsd_put_text(b, message);
    buf_puts(b, CRLF);
}

void fsd_build_add_pilot(buf *b, slice cs, int cid, int rating, int rev, int simtype, slice realname)
{
    buf_puts(b, "#AP");
    fsd_put_field(b, cs);
    buf_puts(b, ":SERVER:");
    buf_put_i64(b, cid);
    buf_puts(b, "::");
    buf_put_i64(b, rating);
    sep(b);
    buf_put_i64(b, rev);
    sep(b);
    buf_put_i64(b, simtype);
    sep(b);
    fsd_put_text(b, realname);
    buf_puts(b, CRLF);
}

void fsd_build_add_atc(buf *b, slice cs, slice realname, int cid, int rating, int rev)
{
    buf_puts(b, "#AA");
    fsd_put_field(b, cs);
    buf_puts(b, ":SERVER:");
    fsd_put_field(b, realname);
    sep(b);
    buf_put_i64(b, cid);
    buf_puts(b, "::");
    buf_put_i64(b, rating);
    sep(b);
    buf_put_i64(b, rev);
    buf_puts(b, CRLF);
}

void fsd_build_delete(buf *b, int is_atc, slice cs, int cid)
{
    buf_puts(b, is_atc ? "#DA" : "#DP");
    fsd_put_field(b, cs);
    sep(b);
    buf_put_i64(b, cid);
    buf_puts(b, CRLF);
}

void fsd_build_send_fast(buf *b, slice to, int enabled)
{
    buf_puts(b, "$SFSERVER:");
    fsd_put_field(b, to);
    buf_puts(b, enabled ? ":1" CRLF : ":0" CRLF);
}

void fsd_build_config_request(buf *b, slice to)
{
    buf_puts(b, "$CQSERVER:");
    fsd_put_field(b, to);
    buf_puts(b, ":ACC:{\"request\":\"full\"}" CRLF);
}

void fsd_build_metar(buf *b, slice to, slice metar)
{
    buf_puts(b, "$ARserver:");
    fsd_put_field(b, to);
    buf_puts(b, ":METAR:");
    fsd_put_text(b, metar);
    buf_puts(b, CRLF);
}

void fsd_build_cr_atc(buf *b, slice to, int valid, slice callsign)
{
    buf_puts(b, "$CRSERVER:");
    fsd_put_field(b, to);
    buf_puts(b, valid ? ":ATC:Y:" : ":ATC:N:");
    fsd_put_field(b, callsign);
    buf_puts(b, CRLF);
}

void fsd_build_cr(buf *b, slice to, const char *type, slice payload)
{
    buf_puts(b, "$CRSERVER:");
    fsd_put_field(b, to);
    sep(b);
    buf_puts(b, type);
    sep(b);
    fsd_put_text(b, payload);
    buf_puts(b, CRLF);
}

void fsd_build_cr_ip(buf *b, slice to, slice ip)
{
    buf_puts(b, "$CRSERVER:");
    fsd_put_field(b, to);
    buf_puts(b, ":IP:");
    fsd_put_field(b, ip);
    buf_puts(b, CRLF);
}

void fsd_build_auth_response(buf *b, slice to, slice response)
{
    buf_puts(b, "$ZRSERVER:");
    fsd_put_field(b, to);
    sep(b);
    fsd_put_field(b, response);
    buf_puts(b, CRLF);
}

void fsd_build_flight_plan(buf *b, slice cs, slice to, slice plan)
{
    buf_puts(b, "$FP");
    fsd_put_field(b, cs);
    sep(b);
    fsd_put_field(b, to);
    sep(b);
    fsd_put_text(b, plan);
    buf_puts(b, CRLF);
}

void fsd_build_fp_amendment(buf *b, slice from, slice to, slice cs, slice plan)
{
    buf_puts(b, "$AM");
    fsd_put_field(b, from);
    sep(b);
    fsd_put_field(b, to);
    sep(b);
    fsd_put_field(b, cs);
    sep(b);
    fsd_put_text(b, plan);
    buf_puts(b, CRLF);
}

void fsd_build_beacon_code(buf *b, slice from, slice to, slice cs, slice code)
{
    buf_puts(b, "#PC");
    fsd_put_field(b, from);
    sep(b);
    fsd_put_field(b, to);
    buf_puts(b, ":CCP:BC:");
    fsd_put_field(b, cs);
    sep(b);
    fsd_put_field(b, code);
    buf_puts(b, CRLF);
}

void fsd_build_pong(buf *b, slice to, slice payload)
{
    buf_puts(b, "$POSERVER:");
    fsd_put_field(b, to);
    sep(b);
    fsd_put_text(b, payload);
    buf_puts(b, CRLF);
}
