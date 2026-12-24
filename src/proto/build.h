/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Builders for packets the server originates. Each appends one complete line
 * (with CRLF) to a buf. Variable text is sanitized: CR, LF and NUL are always
 * dropped, and ':' is dropped from every field except the trailing free-text
 * field, so a hostile value can never inject a field or a second line.
 */
#ifndef OPENFSD_PROTO_BUILD_H
#define OPENFSD_PROTO_BUILD_H

#include "core/buf.h"
#include "core/slice.h"

/* Append a field: drops ':' CR LF NUL. */
void fsd_put_field(buf *b, slice s);
/* Append trailing free text: drops CR LF NUL (keeps ':'). */
void fsd_put_text(buf *b, slice s);

/* $DISERVER:CLIENT:<version>:<challenge> */
void fsd_build_server_ident(buf *b, slice version, slice initial_challenge);
/* $ERserver:<to>:<code, 3 digits>:<param>:<message> */
void fsd_build_error(buf *b, slice to, int code, slice param, slice message);
/* #TM<from>:<to>:<message> */
void fsd_build_text(buf *b, slice from, slice to, slice message);
/* #AP<cs>:SERVER:<cid>::<rating>:<rev>:<simtype>:<realname>  (password blanked) */
void fsd_build_add_pilot(buf *b, slice cs, int cid, int rating, int rev, int simtype, slice realname);
/* #AA<cs>:SERVER:<realname>:<cid>::<rating>:<rev>  (password blanked) */
void fsd_build_add_atc(buf *b, slice cs, slice realname, int cid, int rating, int rev);
/* #DP<cs>:<cid> or #DA<cs>:<cid> */
void fsd_build_delete(buf *b, int is_atc, slice cs, int cid);
/* $SFSERVER:<to>:<0|1> */
void fsd_build_send_fast(buf *b, slice to, int enabled);
/* $CQSERVER:<to>:ACC:{"request":"full"} */
void fsd_build_config_request(buf *b, slice to);
/* $ARserver:<to>:METAR:<metar> */
void fsd_build_metar(buf *b, slice to, slice metar);
/* $CRSERVER:<to>:ATC:<Y|N>:<callsign> */
void fsd_build_cr_atc(buf *b, slice to, int valid, slice callsign);
/* $CRSERVER:<to>:<type>:<payload> (payload may contain ':') */
void fsd_build_cr(buf *b, slice to, const char *type, slice payload);
/* $CRSERVER:<to>:IP:<ip> */
void fsd_build_cr_ip(buf *b, slice to, slice ip);
/* $ZRSERVER:<to>:<response> */
void fsd_build_auth_response(buf *b, slice to, slice response);
/* $FP<cs>:<to>:<plan fields verbatim> */
void fsd_build_flight_plan(buf *b, slice cs, slice to, slice plan);
/* $AM<from>:<to>:<cs>:<plan fields verbatim> */
void fsd_build_fp_amendment(buf *b, slice from, slice to, slice cs, slice plan);
/* #PC<from>:<to>:CCP:BC:<cs>:<code> */
void fsd_build_beacon_code(buf *b, slice from, slice to, slice cs, slice code);
/* $POSERVER:<to>:<payload> */
void fsd_build_pong(buf *b, slice to, slice payload);

#endif
