#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Generate the v2 message fixtures and the catalog section of docs/protocol-v2.md.

This is an independent implementation of the v2 message encoding: it does not
read the C code. The C tests (tests/unit/test_v2_msg.c, test_v2_fsdmap.c)
decode every fixture, re-encode it, and check the FSD translation in both
directions, so the C encoder, decoder and mapper are checked against this
file, and the docs are generated from the same schema and fixtures.

    python3 tests/fixtures/v2/gen.py          # rewrite fixtures and the doc section
    python3 tests/fixtures/v2/gen.py --check  # fail if anything would change

Fixture files: tests/fixtures/v2/messages/<type>-<NAME>.txt, records separated
by blank lines, one `key value` per line:
    name     fixture id
    desc     what it shows
    self     callsign of the receiving/sending client (resolver "self"), optional
    di       $DI challenge the adapter renders, optional
    fsd      FSD line (without CRLF; \\xNN escapes) that maps to this message
    fsd-out  what the message renders as, when not the same as `fsd`
    dir      both (default) | to-fsd (only v2 -> FSD is checked) | none
    hex      the encoded message (may repeat; concatenated)
Sessions: tests/fixtures/v2/sessions.txt maps callsigns to session ids.
The records inside SWEATBOX_STATE: tests/fixtures/v2/sweatbox.tsv, and their
section of the document.
"""
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
DOC = os.path.join(ROOT, "docs", "protocol-v2.md")

# ---------------------------------------------------------------------------
# sessions: deterministic ids, edge number in the top 16 bits

CALLSIGNS = """N7938C N172SP EIDW_GND JBU325 JBU1005 JBU617 ABC_SUP EIDW_ATIS EISN_CTR ACA365
EIDW_S_APP ROU1887 PRM4211 SKW3272 EIDW_APP EISN_E_CTR AAL152 EIDW_TWR AAL123 EIDW_F_APP DAL625
N505GS GTI8197 DAL1151 DLH478 GBOZI EIDW_P_APP DAL2119 AAL365 EIDW_DEL AAL325 RN_OBS BAW123""".split()


def session_of(cs):
    edge = 1 if (len(cs) % 3) else 2
    rnd = int.from_bytes(hashlib.sha256(cs.encode()).digest()[:6], "big") or 1
    return (edge << 48) | rnd


SESSIONS = {cs: session_of(cs) for cs in CALLSIGNS}

# ---------------------------------------------------------------------------
# wire primitives


def varint(v):
    assert v >= 0
    out = bytearray()
    while v >= 0x80:
        out.append(0x80 | (v & 0x7F))
        v >>= 7
    out.append(v)
    return bytes(out)


DEST_KINDS = {"SERVER": 0, "*": 2, "*S": 3, "*A": 4, "*P": 5, "@49999": 7, "@94835": 8, "@94836": 9}
DEST_NAMES = ["SERVER", "SESSION", "ALL", "SUPERVISORS", "ALL_ATC", "ALL_PILOTS", "FREQUENCY",
              "ATC_CHAT", "ATC_NEARBY", "NEARBY"]


def sid(v):
    if isinstance(v, str):
        return SESSIONS[v]
    return v


def label_ok(s):
    return 2 <= len(s) <= 10 and re.fullmatch(rb"[A-Z0-9_-]+", s) and s not in (b"SERVER", b"CLIENT", b"FP")


def text_ok(s):
    try:
        t = s.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return all(ord(ch) >= 0x20 and ord(ch) != 0x7F for ch in t)


CLASS_CHECK = {
    "TEXT": text_ok,
    "LABEL": label_ok,
    "TOKEN": lambda s: all(0x21 <= b <= 0x7E and b != 0x3A for b in s),
    "KEY": lambda s: re.fullmatch(rb"[A-Z0-9_]*", s) is not None,
    "LINE": lambda s: all(b not in (0, 10, 13) for b in s),
}


def as_bytes(v):
    if isinstance(v, bytes):
        return v
    return v.encode("utf-8")


def enc(ftype, v, sub=None):
    kind, *args = ftype.split(":")
    if kind == "u8" or kind == "flags8":
        return struct.pack(">B", v)
    if kind == "u16":
        return struct.pack(">H", v)
    if kind == "u32":
        return struct.pack(">I", v)
    if kind == "i32":
        return struct.pack(">i", v)
    if kind == "u64":
        return struct.pack(">Q", sid(v))
    if kind in ("vu", "vu64"):
        return varint(v)
    if kind == "svu":
        return varint(2 * v if v >= 0 else -2 * v - 1)
    if kind == "str":
        cls, lo, hi = args[0], int(args[1]), int(args[2])
        b = as_bytes(v)
        assert lo <= len(b) <= hi, (ftype, v)
        assert CLASS_CHECK[cls](b), (ftype, v)
        return varint(len(b)) + b
    if kind == "bytes":
        b = as_bytes(v)
        assert int(args[0]) <= len(b) <= int(args[1])
        return varint(len(b)) + b
    if kind == "sized":
        b = encode_fields(sub, v)
        return varint(len(b)) + b
    if kind == "fix":
        b = as_bytes(v)
        assert len(b) == int(args[0])
        return b
    if kind == "dest":
        if isinstance(v, tuple) and v[0] == "freq":
            return bytes([6]) + varint(len(v[1])) + b"".join(varint(k) for k in v[1])
        if isinstance(v, str) and v in DEST_KINDS:
            return bytes([DEST_KINDS[v]])
        return bytes([1]) + struct.pack(">Q", sid(v))
    if kind == "list":
        lo, hi = int(args[0]), int(args[1])
        assert lo <= len(v) <= hi
        out = varint(len(v))
        was = {}
        for item in v:
            if len(args) > 2 and args[2]:  # numbers that are written as how far they are from the item before
                item = dict(item)
                for name in args[2].split("+"):
                    item[name], was[name] = item[name] - was.get(name, 0), item[name]
            if len(args) > 3:  # each item behind its length
                out += enc("sized", item, sub)
                continue
            if len(sub) == 1 and not isinstance(item, dict):
                item = {sub[0].name: item}
            out += encode_fields(sub, item)
        return out
    raise ValueError(ftype)


class Field:
    def __init__(self, name, ftype, desc, sub=None):
        self.name, self.ftype, self.desc, self.sub = name, ftype, desc, sub


def encode_fields(fields, values):
    unknown = set(values) - {f.name for f in fields}
    assert not unknown, unknown
    out = b""
    for f in fields:
        out += enc(f.ftype, values[f.name], f.sub)
    return out


def wire_type(f):
    kind, *a = f.ftype.split(":")
    if kind == "str":
        return "str %s, %s..%s bytes" % (a[0], a[1], a[2])
    if kind == "bytes":
        return "bytes, %s..%s" % (a[0], a[1])
    if kind == "fix":
        return "fix[%s]" % a[0]
    if kind == "list":
        return "list, %s..%s" % (a[0], a[1])
    if kind == "dest":
        return "dest"
    return kind


# ---------------------------------------------------------------------------
# the catalog

S = Field
L = "str:LABEL:2:10"


def T(lo, hi):
    return "str:TEXT:%d:%d" % (lo, hi)


def K(lo, hi):
    return "str:TOKEN:%d:%d" % (lo, hi)


SID_FROM = "Sender session; 0 = the server. Clients send their own id or 0; the server overwrites it."


class Msg:
    def __init__(self, num, name, direction, purpose, fields, fsd="", notes=""):
        self.num, self.name, self.dir, self.purpose, self.fields, self.fsd = num, name, direction, purpose, fields, fsd
        self.notes = notes  # markdown after the example (server behavior)
        self.fixtures = []


CATALOG = [
    Msg(0x01, "SERVER_INFO", "S→C", "First message from the server after the handshake (the v2 `$DI`).", [
        S("version", "vu", "Application protocol version, 1..255. This document is version 1."),
        S("edge", "u16", "Edge number of the server the client is connected to (0 in all-in-one)."),
        S("caps", "vu64", "Capability bits the server supports (see Capabilities)."),
        S("software", T(0, 64), "Server software and version."),
        S("network", T(0, 64), "Network name for display."),
    ], "`$DI`: `software` is the version field; the adapter supplies its own challenge."),
    Msg(0x02, "CLIENT_INFO", "C→S", "Client identification, sent before LOGIN (the v2 `$ID`).", [
        S("version", "vu", "Application protocol version the client speaks."),
        S("client_id", "u16", "Registered client software id (FSD `$ID` field 2), 0 if none."),
        S("name", T(0, 32), "Client software name."),
        S("ver_major", "vu", "Client version, major (0..65535)."),
        S("ver_minor", "vu", "Client version, minor (0..65535)."),
        S("cid", "vu", "Account the client will log in as (0..2^31-1); must match LOGIN."),
        S("machine_id", T(0, 64), "Opaque machine identifier (FSD system UID)."),
        S("sim", T(0, 32), "Simulator name, free text."),
        S("caps", "vu64", "Capability bits the client supports."),
    ], "`$ID`; the VATSIM-auth challenge (field 8) is consumed by the adapter."),
    Msg(0x03, "LOGIN", "C→S", "Log in on the encrypted session.", [
        S("role", "u8", "1 pilot, 2 ATC, 3 observer."),
        S("cid", "vu", "Account id (0..2^31-1)."),
        S("auth", "u8", "1 password, 2 token (JWT), 3 device key, 4 resume token."),
        S("secret", "bytes:0:2048", "Password or token bytes; for auth 3 exactly 96 bytes: device public key (32) then an Ed25519 signature (64) over the transport handshake hash; for auth 4 the resume token (16..128)."),
        S("label", L, "Requested label (callsign)."),
        S("real_name", T(0, 64), "User's name for display."),
        S("rating", "u8", "Requested rating (FSD network rating)."),
        S("sim_type", "vu", "FSD simulator type (0..65535), 0 if none."),
        S("fsd_rev", "vu", "FSD protocol revision the client speaks through an adapter (100, 101), 0 for native clients."),
    ], "`#AP` (role 1) and `#AA` (role 2)."),
    Msg(0x04, "LOGIN_RESULT", "S→C", "Answer to LOGIN.", [
        S("result", "u8", "0 success, else an error code (see Errors)."),
        S("session", "u64", "Assigned session id; 0 on failure."),
        S("cid", "vu", "Account id."),
        S("rating", "u8", "Granted rating."),
        S("role", "u8", "Granted role (0 on failure)."),
        S("message", T(0, 256), "Human-readable reason or greeting."),
    ], "Failure renders as `$ER`; success has no FSD form (FSD logins succeed silently)."),
    Msg(0x05, "RESUME_TOKEN", "S→C", "Issue (or replace) the token that resumes this session after a reconnect.", [
        S("token", "bytes:16:128", "Opaque token, signed by the core; present it in LOGIN auth=4."),
        S("lifetime_s", "vu", "Seconds the token stays valid after the connection is lost."),
    ]),
    Msg(0x06, "LOGOFF", "C→S", "Orderly logoff before closing.", [
        S("from", "u64", SID_FROM),
        S("role", "u8", "1 pilot, 2 ATC, 3 observer (selects `#DP` or `#DA`)."),
        S("cid", "vu", "Account id, as FSD sends it."),
        S("reason", T(0, 128), "Optional reason."),
    ], "`#DP` / `#DA`."),
    Msg(0x07, "SERVER_NOTICE", "S→C", "Message of the day and other server notices to this client.", [
        S("kind", "u8", "1 MOTD, 2 information, 3 warning, 4 maintenance (drain or restart)."),
        S("text", T(0, 1024), "One line of text."),
    ], "`#TMserver:<self>:<text>`."),
    Msg(0x08, "ERROR", "S→C", "An error caused by this client.", [
        S("code", "u8", "Error code (see Errors), 1..41."),
        S("flags", "flags8", "Bit 0: fatal, the server closes the session after sending it."),
        S("ref_type", "vu", "Type of the message that caused it, 0 if unknown."),
        S("subject", "u64", "Session the error is about (FSD puts its callsign in the parameter), 0 if none."),
        S("param", T(0, 64), "Parameter when it is not a session (a station, a field)."),
        S("message", T(0, 256), "Human-readable text."),
    ], "`$ER`; codes 1..17 are the FSD codes, the others map to the nearest FSD code."),
    Msg(0x09, "KILL", "both", "Supervisor removes a session (C→S); the victim is told why (S→C).", [
        S("from", "u64", SID_FROM),
        S("target", "u64", "Session removed."),
        S("reason", T(0, 256), "Reason shown to the victim."),
    ], "`$!!`."),
    Msg(0x0A, "EDGE_LIST", "S→C", "Join information: the nodes a client may connect or fail over to.", [
        S("serial", "u32", "Increases with every change; a client keeps the highest it has seen."),
        S("edges", "list:0:16", "Entries:", [
            S("edge", "u16", "Edge number."),
            S("flags", "flags8", "Bit 0 draining (do not connect), bit 1 relay."),
            S("host", K(1, 255), "Host name or IPv4 address, or an IPv6 address in brackets with `-` for each colon: `[2001-db8--1]`."),
            S("port", "u16", "UDP port, 1..65535."),
            S("key", "fix:32", "Static public key of the edge (pinned by the client)."),
        ]),
        S("sig", "bytes:0:64", "Empty, or an Ed25519 signature by the network key over the message bytes before this field."),
    ]),
    Msg(0x0B, "LABEL_SET", "both", "Change this session's label (C→S); the server echoes the accepted label (S→C).", [
        S("label", L, "New label."),
    ]),
    Msg(0x0C, "LANGUAGE", "both", "The [language](#language) that the user reads (C→S), and the one that their account has (S→C). Capability `LANGUAGE`.", [
        S("tag", K(0, 35), "The language, as a BCP 47 tag (`de`, `pt-BR`). Empty: none."),
        S("chosen", "u8", "C→S: 1 the user chose it in the program, 0 it is the language of their computer. S→C: 1 the user chose it for the account, 0 they chose none (`tag` is empty)."),
    ]),
    Msg(0x0D, "SERVER_AWAY", "both", "The server is about to [restart or to move](#a-server-that-restarts-or-moves) (S→C), and the client's answer (C→S): nothing more comes from it on this connection. Capability `AWAY`.", [
        S("kind", "u8", "0 it stays after all, 1 it restarts, 2 another server goes on in its place. The answer has the same three values."),
        S("quiet_s", "u16", "For so many seconds the client tells its user nothing about it, and shows what it showed."),
        S("keep_s", "u16", "For so many seconds the session is kept: its newest `RESUME_TOKEN` is good for that long."),
    ]),
    Msg(0x10, "HANDLE_BIND", "S→C", "A session enters this client's view: binds a per-receiver state handle and carries its identity. Re-sent with the same handle when the label or other fields change.", [
        S("handle", "vu", "Handle used for this session in STATE datagrams, 1..2^21-1 (at most 3 bytes)."),
        S("session", "u64", "Session id."),
        S("kind", "u8", "1 pilot, 2 ATC, 3 observer."),
        S("flags", "flags8", "Bit 0 verified ATC (owns the sector its label names). Bit 1 is reserved and never set: whether a session takes part in P2P is not disclosed."),
        S("label", L, "Label (not unique)."),
        S("cid", "vu", "Account id, or 0 if the server withholds it."),
        S("rating", "u8", "Rating."),
        S("sim_type", "vu", "FSD simulator type, 0 if unknown."),
        S("aircraft", K(0, 16), "ICAO aircraft type, empty if unknown."),
        S("real_name", T(0, 64), "Name, or empty if the server withholds it."),
    ], "Synthesized `#AP` / `#AA` (peer add) with the receiver's alias."),
    Msg(0x11, "HANDLE_UNBIND", "S→C", "A session leaves this client's view; the handle is free.", [
        S("handle", "vu", "Handle being released."),
        S("session", "u64", "Session id."),
        S("reason", "u8", "1 out of view, 2 logged off, 3 killed, 4 timed out."),
        S("kind", "u8", "1 pilot, 2 ATC, 3 observer."),
        S("cid", "vu", "Account id or 0."),
    ], "Synthesized `#DP` / `#DA`."),
    Msg(0x12, "LABEL_SEARCH", "C→S", "Find sessions by label.", [
        S("query_id", "vu", "Echoed in LABEL_RESULT."),
        S("label", L, "Exact label to look for."),
        S("max", "u8", "Most candidates wanted, 1..16."),
    ]),
    Msg(0x13, "LABEL_RESULT", "S→C", "Candidates for a LABEL_SEARCH, nearest first.", [
        S("query_id", "vu", "From the search."),
        S("candidates", "list:0:16", "Entries:", [
            S("session", "u64", "Session id."),
            S("kind", "u8", "1 pilot, 2 ATC, 3 observer."),
            S("distance_dnm", "vu", "Distance from the searcher in tenths of a nautical mile; 4294967295 = unknown."),
            S("label", L, "Label."),
        ]),
    ]),
    Msg(0x14, "SESSION_NAME", "S→C", "Who a session is, for a client that has no handle bound to it. The server sends it by itself, right before a message from or about that session (see [Session names](#session-names)). Capability `SESSION_NAMES`.", [
        S("session", "u64", "Session id."),
        S("kind", "u8", "1 pilot, 2 ATC, 3 observer."),
        S("label", L, "Its label."),
    ]),
    Msg(0x15, "PRESSURE_DELTA", "both", "Pressure altitude minus the altitude in the motion state, for one aircraft (see [Pressure altitude](#pressure-altitude)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `PRESSURE_DELTA`.", [
        S("handle", "vu", "The aircraft's handle at the receiving client (1..2097151); 0 from a client: its own aircraft."),
        S("delta_ft", "i32", "Pressure altitude − altitude, feet (±10000). 0: no difference known."),
    ]),
    Msg(0x16, "GROUND", "both", "The terrain below one aircraft, as its own simulator has it, while it is low (see [Ground elevation](#ground-elevation)). A client sends it for its own aircraft; the server sends it to everyone who sees that aircraft. Capability `GROUND`.", [
        S("handle", "vu", "The aircraft's handle at the receiving client (1..2097151); 0 from a client: its own aircraft."),
        S("known", "u8", "1: `ground_ft` is the terrain. 0: not known, or the aircraft is not low."),
        S("ground_ft", "i32", "Feet above mean sea level (±30000); 0 when `known` is 0."),
    ]),
    Msg(0x18, "TEXT", "both", "Text: private, radio (frequencies), broadcast, ATC chat, wallop.", [
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient (any dest kind)."),
        S("text", T(0, 4096), "The message."),
    ], "`#TM`."),
    Msg(0x20, "QUERY", "both", "A client query (FSD `$CQ`), generalized: every FSD query type travels in this shape.", [
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient."),
        S("kind", "u8", "Query kind (see Query kinds), 0 = other."),
        S("name", K(0, 16), "FSD type name when kind is 0, else empty."),
        S("target", "u64", "Session the query is about, for kinds that name one (ATC, FP), else 0."),
        S("args", "list:0:32", "Remaining FSD fields; a kind's trailing free-text argument keeps its colons.",
          [S("arg", T(0, 4096), "One argument.")]),
    ], "`$CQ`."),
    Msg(0x21, "REPLY", "both", "A client query response (FSD `$CR`); same layout as QUERY.", [
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient."),
        S("kind", "u8", "Query kind, 0 = other."),
        S("name", K(0, 16), "FSD type name when kind is 0."),
        S("target", "u64", "Session the reply is about (ATC: the controller), else 0."),
        S("args", "list:0:32", "Remaining FSD fields.", [S("arg", T(0, 4096), "One argument.")]),
    ], "`$CR`."),
    Msg(0x22, "PLANE_INFO_REQUEST", "both", "Ask a pilot for model-matching information.", [
        S("from", "u64", SID_FROM),
        S("to", "u64", "Session asked."),
    ], "`#SB … PIR`."),
    Msg(0x23, "PLANE_INFO", "both", "Model-matching information.", [
        S("from", "u64", SID_FROM),
        S("to", "u64", "Session told."),
        S("pairs", "list:0:16", "Key/value pairs:", [
            S("key", "str:KEY:1:16", "A-Z 0-9 _ (EQUIPMENT, AIRLINE, LIVERY, CSL, ...)."),
            S("value", T(0, 128), "Value."),
        ]),
    ], "`#SB … PI:GEN`."),
    Msg(0x24, "ATIS", "both", "One part of a controller's ATIS / controller info reply.", [
        S("from", "u64", SID_FROM),
        S("to", "u64", "Session that asked (QUERY kind ATIS)."),
        S("part", "u8", "1 letter (A), 2 text line (T), 3 logoff time (Z), 4 voice server (V), 5 end marker with count (E)."),
        S("value", T(0, 1024), "The part's value."),
    ], "`$CR … ATIS:<A|T|Z|V|E>:<value>`."),
    Msg(0x30, "ATC_CONFIG", "both", "A controller's frequencies, facility and visibility range (C→S when they change; S→C for controllers in view). Its position travels in STATE datagrams.", [
        S("from", "u64", SID_FROM),
        S("facility", "u8", "0 OBS, 1 FSS, 2 DEL, 3 GND, 4 TWR, 5 APP, 6 CTR."),
        S("range_nm", "vu", "Visibility range in nm, 0..65535 (the server clamps)."),
        S("freqs", "list:0:8", "Frequencies:", [S("freq_khz", "vu", "kHz, 1..999999: 122.800 MHz = 122800.")]),
    ], "The non-positional fields of `%`."),
    Msg(0x31, "VIS_CENTER", "C→S", "An additional visibility centre: for multi-sector controllers, and for an observer whose map moves.", [
        S("from", "u64", SID_FROM),
        S("index", "u8", "Centre index, 0..15."),
        S("lat_e7", "i32", "Latitude, degrees × 10^7 (±900000000)."),
        S("lon_e7", "i32", "Longitude, degrees × 10^7 (±1800000000)."),
    ], "`'`."),
    Msg(0x32, "SECTOR_CLAIM", "C→S", "Claim ATC authority for a sector.", [
        S("sector", K(1, 32), "Sector id (for example `EIDW_TWR`)."),
        S("facility", "u8", "Facility, 0..6."),
        S("freq_khz", "vu", "Primary frequency in kHz, 0 if none."),
    ]),
    Msg(0x33, "SECTOR_RELEASE", "C→S", "Give a sector up.", [
        S("sector", K(1, 32), "Sector id."),
    ]),
    Msg(0x34, "SECTOR_RESULT", "S→C", "Outcome of a claim or release, or a change imposed by the server.", [
        S("sector", K(1, 32), "Sector id."),
        S("result", "u8", "1 granted, 2 denied, 3 released, 4 revoked, 5 held for resume."),
        S("term", "u64", "Fencing term of the grant (increases with every new owner)."),
        S("owner", "u64", "Current owner session (on denial), else 0."),
        S("message", T(0, 256), "Human-readable reason."),
    ]),
    Msg(0x35, "HANDOFF", "both", "ATC handoff of a target between two controllers.", [
        S("op", "u8", "1 request, 2 accept, 3 refuse, 4 cancel."),
        S("from", "u64", SID_FROM),
        S("to", "u64", "Other controller."),
        S("target", "u64", "Aircraft handed off."),
    ], "`$HO` (1), `$HA` (2), `#PC … CCP:HC` (3, 4)."),
    Msg(0x36, "POINTOUT", "both", "Point a target out to another controller.", [
        S("from", "u64", SID_FROM),
        S("to", "u64", "Controller."),
        S("target", "u64", "Aircraft pointed out."),
    ], "`#PC … CCP:PT`."),
    Msg(0x37, "ATC_DATA", "both", "Shared ATC state about a target (tracking, labels, estimates) and controller-to-controller signals.", [
        S("from", "u64", SID_FROM),
        S("to", "dest", "Usually ATC_NEARBY (`@94835`) or a controller."),
        S("op", "u8", "Operation (see ATC operations), 1..18."),
        S("flags", "flags8", "Bit 0: the FSD form was `#PC CCP` rather than `$CQ` (a hint for adapters; ignored otherwise)."),
        S("target", "u64", "Aircraft the data is about, 0 for operations without one."),
        S("args", "list:0:16", "Remaining FSD fields.", [S("arg", T(0, 1024), "One argument.")]),
    ], "`$CQ` to `@94835` and `#PC … CCP:<op>`."),
    Msg(0x38, "SQUAWK_ASSIGN", "both", "Ask a pilot client to set its transponder code.", [
        S("from", "u64", SID_FROM),
        S("to", "u64", "Pilot."),
        S("code", "u16", "Code as an octal value, 0..4095 (07777)."),
        S("flags", "flags8", "Bit 0: force (set it without asking)."),
    ], "`$CQ … IPC:W:852:<code>`."),
    Msg(0x40, "FLIGHT_PLAN", "both", "File, amend, or deliver a flight plan. The server stores it against the subject's account and label, and attaches it again (filed anew to controllers) when that account comes online with that label within the relink window.", [
        S("op", "u8", "1 file, 2 amend, 3 result (the server delivering a plan: query answer or relay)."),
        S("from", "u64", SID_FROM),
        S("to", "dest", "SERVER, a session, ALL_ATC (`*A`) or ATC_NEARBY."),
        S("subject", "u64", "Aircraft the plan belongs to."),
        S("revision", "vu", "Server-assigned revision, 0 from clients."),
        S("rules", T(0, 4), "Flight rules (I, V, D, S)."),
        S("aircraft", T(0, 64), "Aircraft type / equipment (`H/B772/L`)."),
        S("tas", T(0, 8), "Filed true airspeed."),
        S("dep", T(0, 8), "Departure aerodrome."),
        S("dep_time", T(0, 8), "Estimated departure time."),
        S("act_dep_time", T(0, 8), "Actual departure time."),
        S("alt", T(0, 16), "Cruise altitude."),
        S("dest", T(0, 8), "Destination aerodrome."),
        S("hrs_enroute", T(0, 4), "Hours en route."),
        S("min_enroute", T(0, 4), "Minutes en route."),
        S("hrs_fuel", T(0, 4), "Hours of fuel."),
        S("min_fuel", T(0, 4), "Minutes of fuel."),
        S("alternate", T(0, 8), "Alternate aerodrome."),
        S("remarks", T(0, 1024), "Remarks."),
        S("route", T(0, 2048), "Route."),
    ], "`$FP` (file / result) and `$AM` (amend). Plan fields stay text so every FSD value survives."),
    Msg(0x41, "FLIGHT_PLAN_QUERY", "C→S", "Ask the server for a session's flight plan.", [
        S("from", "u64", SID_FROM),
        S("subject", "u64", "Aircraft."),
    ], "`$CQ … SERVER:FP:<callsign>`. Answer: FLIGHT_PLAN op 3, or ERROR 8 with the subject."),
    Msg(0x48, "METAR_REQUEST", "C→S", "Ask for a METAR.", [
        S("from", "u64", SID_FROM),
        S("station", K(1, 8), "ICAO station."),
    ], "`$AX … SERVER:METAR:<station>`."),
    Msg(0x49, "METAR", "S→C", "A METAR for this client.", [
        S("station", K(0, 8), "Station, empty if unknown (FSD does not carry it)."),
        S("text", T(0, 1024), "The report."),
    ], "`$ARserver:<self>:METAR:<text>`. No report: ERROR 9."),
    Msg(0x50, "DEVICE_KEY_REGISTER", "C→S", "Register a device identity key to the account (after a password or token login).", [
        S("key", "fix:32", "Ed25519 public key."),
        S("name", T(0, 32), "Device name for the user's key list."),
        S("proof", "fix:64", "Signature by the key over the transport handshake hash (proof of possession)."),
    ], notes="""Server behavior: the proof is checked against the handshake hash of the connection the message
arrived on; the key is stored against the account and bound to its current credential epoch (a
password change retires it). `DEVICE_KEY_RESULT.result` is 0, `SYNTAX` (4) for a malformed key or
name, `AUTH_FAILED` (6) for a bad proof or an account the server's store does not hold,
`SERVER_FULL` (12) for a new key when the account already holds as many as the server keeps
(openfsd: 16 of its current credential epoch; registering one of them again is not refused),
`RATE_LIMITED` (32) after four registrations in one session, `UNAVAILABLE` (37) when the store
cannot write, or `INTERNAL` (41). A later `LOGIN` with auth 3 succeeds while
the key is stored and the epoch unchanged; otherwise it fails with `AUTH_FAILED` and the client
logs in with its password again.

A session that registered a key, or logged in with auth 3, has proven a device key: only such a
session can take part in peer to peer ([p2p.md](p2p.md)). A client registers its key only once the
user takes part (a client set to Off sends nothing for P2P)."""),
    Msg(0x51, "DEVICE_KEY_RESULT", "S→C", "Answer to DEVICE_KEY_REGISTER.", [
        S("result", "u8", "0 registered, else an error code."),
        S("key", "fix:32", "The key concerned."),
    ]),
    Msg(0x52, "P2P_PREFS", "C→S", "The user's peer-to-peer choice (asked once, changeable at any time).", [
        S("mode", "u8", "0 off, 1 my group, 2 nearby (vetted)."),
        S("group", K(0, 32), "Group code the user shares with the members of their group (a formation, a squadron); empty for none. Required for mode 1."),
    ]),
    Msg(0x53, "PEER_TICKET_REQUEST", "C→S", "Ask for a peering ticket with a session in close range now (the server also issues tickets on its own).", [
        S("peer", "u64", "Session to peer with."),
    ]),
    Msg(0x54, "PEER_TICKET", "S→C", "A peering ticket, sent to both peers; re-sent with the same id and a later `not_after` to renew it.", [
        S("ticket_id", "u64", "Ticket id (random, never 0)."),
        S("not_before", "u32", "Valid from (Unix time, seconds)."),
        S("not_after", "u32", "Valid until (Unix time, seconds; minutes later)."),
        S("session_a", "u64", "First peer: the Noise IK initiator."),
        S("key_a", "fix:32", "First peer's transport static key (X25519), as it proved it in its own handshake with the server."),
        S("session_b", "u64", "Second peer: the responder."),
        S("key_b", "fix:32", "Second peer's transport static key (X25519)."),
        S("allowed", "vu64", "Bit n set: datagram type n may flow between the peers (STATE only: 0x02)."),
        S("sig", "fix:64", "Core signature (Ed25519) over the message bytes before this field; nothing may follow it (a ticket with extension bytes is invalid)."),
    ]),
    Msg(0x55, "PEER_TICKET_REVOKE", "S→C", "A ticket ends early; peers drop the link.", [
        S("ticket_id", "u64", "Ticket id."),
        S("reason", "u8", "0 ended (no reason given: what the other peer did is never disclosed), 1 expired, 2 out of range, 3 you blocked the peer, 4 you were banned, 5 your setting changed."),
    ]),
    Msg(0x56, "RENDEZVOUS", "both", "Candidate addresses: a client reports its own (ticket 0), the server sends each peer the other's.", [
        S("ticket_id", "u64", "Ticket the addresses are for, 0 for the client's own report."),
        S("addrs", "list:0:4", "Addresses, IPv6 first:", [
            S("family", "u8", "4 or 6."),
            S("addr", "bytes:4:16", "4 bytes (IPv4) or 16 (IPv6), network order."),
            S("port", "u16", "UDP port."),
        ]),
    ]),
    Msg(0x57, "PEER_STATUS", "C→S", "How a ticketed peer reaches this client: lets the server stop counting a directly connected peer as an observer of this client's own aircraft.", [
        S("ticket_id", "u64", "Ticket id."),
        S("path", "u8", "0 connecting, 1 direct (receiving the peer's state peer to peer), 2 relayed (direct failed: the server path carries it), 3 closed."),
    ]),
    Msg(0x58, "PEER_SAMPLE", "C→S", "A state a peer sent directly, reported for the server's spot check against that peer's own uplink.", [
        S("ticket_id", "u64", "Ticket id."),
        S("state", "bytes:6:101", "A STATE body with exactly one full record, handle 0, as the peer sent it."),
    ]),
    Msg(0x59, "USER_BLOCK", "C→S", "Block (or unblock) the account behind a session for peer to peer: no ticket is ever issued between the two accounts again.", [
        S("subject", "u64", "Session whose account is blocked."),
        S("block", "u8", "1 block, 0 unblock."),
    ]),
    Msg(0x60, "RADIO_SET", "C→S", "The radios of this client: what each is tuned to, and whether it receives and transmits (see [voice](protocol-v2-voice.md)). The whole set each time; it replaces the one before. Capability `VOICE`.", [
        S("gen", "u8", "Generation of the set, 0..255: the client's `VOICE` datagrams carry that of the set they were sent under."),
        S("radios", "list:0:32", "Radios, no two with the same index:", [
            S("index", "u8", "The client's number for the radio, 0..31."),
            S("freq_khz", "vu", "Tuned frequency in kHz, 1..999999."),
            S("flags", "flags8", "Bit 0 receives, bit 1 may transmit. Neither: the radio is off."),
            S("group", "u8", "0 none, else 1..32: radios of the same group are cross-coupled."),
            S("sites", "bytes:0:64", "Where the radio's antennas are: `SITE_SET` ids, one byte each, no two the same. Empty: at the client's position."),
        ]),
    ], notes="""The server ignores a site id that the last `SITE_SET` does not have; a radio with sites, all of them
unknown, neither hears nor is heard. So a client sends a new site in `SITE_SET` first."""),
    Msg(0x61, "SITE_SET", "C→S", "Antenna sites of a controller or an observer, which its radios and loops name by id. The whole set each time; it replaces the one before. Capability `VOICE`.", [
        S("sites", "list:0:64", "Sites, no two with the same id:", [
            S("id", "u8", "The client's number for the site, 0..255."),
            S("lat_e7", "i32", "Latitude, degrees × 10^7 (±900000000)."),
            S("lon_e7", "i32", "Longitude, degrees × 10^7 (±1800000000)."),
            S("height_ft", "i32", "Height of the antenna in feet, ±60000; not negative above ground."),
            S("ref", "u8", "What the height is measured from: 0 mean sea level, 1 the ground (the server adds the terrain)."),
        ]),
    ]),
    Msg(0x62, "VOICE_STATE", "S→C", "What this session may do with voice, now. Sent after the login and at every change. Capability `VOICE`.", [
        S("state", "u8", "0 no voice on this server, 1 receive only: the server knows no place for the client's radios yet, 2 ready, 3 muted by a supervisor, 4 the transmission was cut: it took too long."),
        S("max_radios", "u8", "Most radios the server takes in `RADIO_SET`, 0..32."),
        S("max_sites", "u8", "Most sites the server takes in `SITE_SET`, 0..64."),
        S("seconds", "vu", "State 3: how long the mute lasts from now. Else the longest transmission. 0: not said."),
    ]),
    Msg(0x63, "VOICE_TALK", "S→C", "Who talks: a transmission this client hears has begun or ended. The talker may be far outside the client's view: the message needs no handle and no position. The audio does not wait for it. Capability `VOICE`.", [
        S("tx", "u16", "The server's number for the transmission, 1..65535, as in its `VOICE` datagrams."),
        S("session", "u64", "Who talks. If the client has no handle for it, `SESSION_NAME` comes first and gives its callsign (see [Session names](#session-names))."),
        S("freq_khz", "vu", "The frequency the client hears it on, in kHz, 1..999999."),
        S("on", "u8", "1 begins, 0 ended (or out of reach)."),
    ]),
    Msg(0x64, "VOICE_MUTE", "C→S", "A supervisor stops an account from transmitting, or lets it transmit again. Capability `VOICE`.", [
        S("session", "u64", "A session of that account."),
        S("minutes", "vu", "How long, 0..65535. 0 lifts the mute."),
        S("reason", T(0, 256), "Reason, shown to the user."),
    ]),
    Msg(0x65, "LOOP_PUT", "C→S", "A part of a recording that the server repeats on a frequency (an ATIS). Capability `VOICE`.", [
        S("loop", "u8", "Which of the session's recordings, 0..3."),
        S("freq_khz", "vu", "Frequency in kHz, 1..999999."),
        S("sites", "bytes:0:64", "Antenna sites, as in `RADIO_SET`."),
        S("total", "vu", "Bytes of the whole recording, 1..262144."),
        S("offset", "vu", "Where in the recording these bytes go."),
        S("data", "bytes:1:4096", "The bytes; `offset` plus their number is at most `total`."),
    ], notes="""A recording is a row of Opus packets of 20 ms, each behind its length (`vu`, 1..160): see
[recordings](protocol-v2-voice.md#recordings). A client sends its parts in order, beginning with `offset` 0, and with
the same `freq_khz`, `sites` and `total` in each. The server begins to play it when it has all of it; until then it
goes on with the one before."""),
    Msg(0x66, "LOOP_DROP", "C→S", "Stop and forget a recording. Capability `VOICE`.", [
        S("loop", "u8", "Which of the session's recordings, 0..3."),
    ]),
    Msg(0x70, "SWEATBOX_COMMAND", "C→S", "A command for the server's sweatbox (see [Sweatbox](#sweatbox)). Capability `SWEATBOX`.", [
        S("id", "vu", "The command's number, 1..: the answers carry it."),
        S("aircraft", "u64", "The simulated aircraft it is for (its session id), 0 for none."),
        S("line", T(1, 1024), "The command line, as typed."),
    ]),
    Msg(0x71, "SWEATBOX_REPLY", "S→C", "A line of the answer to a command or transfer, or something an operator should know. Only to clients that set the capability `SWEATBOX`.", [
        S("id", "vu", "The command or transfer answered; 0: not an answer."),
        S("kind", "u8", "1 a line, more follows; 2 done (the last line, may be empty); 3 refused, and why (the last line); with id 0: 4 a pilot's report, 5 a notice from the session, 6 a command another operator gave."),
        S("aircraft", "u64", "The aircraft it is about, 0 for none."),
        S("text", T(0, 1024), "The line."),
    ]),
    Msg(0x72, "SWEATBOX_FILE", "both", "A piece of a file: stored in the server's library (PUT), asked for (GET), sent (DATA), or an airport or the navigation data of the session the operator is in (LIVE). The server sends openfsd's own formats; a PUT may also be a TWRTrainer file. Capability `SWEATBOX`.", [
        S("id", "vu", "The transfer's number, counted with the commands. Never 0, which the server refuses, but in LIVE."),
        S("op", "u8", "1 PUT (C→S), 2 GET (C→S, no data), 3 DATA (S→C), 4 LIVE (S→C)."),
        S("kind", "u8", "1 airport, 2 scenario, 3 saved session, 4 navigation data (only if the server's `SERVER` record has `max_navdata`, and LIVE only to a client that sent `watch navdata live`), 5 [where the airports are](#where-the-airports-are) of the server's airport data (GET and DATA only, and only if `SOURCE` has `places`)."),
        S("name", T(0, 48), "Its name in the library: letters, digits, blank and `. _ - ( )`, neither first nor last a blank or a dot. LIVE: empty if it is not from the library; to a client that sent `watch` with `airports`, the ICAO code of the airport."),
        S("total", "vu", "Bytes in the whole file, 0..1048576, navigation data 0..33554432; 0 in a GET. LIVE with 0: there is no airport, or no navigation data."),
        S("offset", "vu", "Where `data` goes: the pieces come in order, without gaps. 0 in a GET."),
        S("data", "bytes:0:7168", "The piece; `offset` and its length are at most `total` together."),
    ]),
    Msg(0x73, "SWEATBOX_STATE", "S→C", "What an operator's client is told about the sweatbox: [records](#sweatbox-records). Only to clients that set the capability `SWEATBOX`.", [
        S("body", "bytes:1:7168", "Records, one after another."),
    ]),
    Msg(0x7F, "TUNNEL", "both", "Legacy tunnel: an FSD line the catalog does not model, carried verbatim.", [
        S("flags", "flags8", "Bit 0 header mode (from/to taken out of the line), bit 1 the line had fields after `to`."),
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient; SERVER in raw mode."),
        S("tag", K(0, 3), "FSD prefix (`#PC`, `$PI`, ...); empty in raw mode."),
        S("body", "str:LINE:0:4096", "Header mode: the line after `<to>:`; raw mode: the whole line. Opaque bytes, no CR, LF or NUL."),
    ], "Any line not modelled, or modelled but not reproduced byte for byte."),
]
BY_NAME = {m.name: m for m in CATALOG}

# ---------------------------------------------------------------------------
# the records inside SWEATBOX_STATE: u8 kind, vu length, fields

FLAG = "u8"


class Record:
    """lone_end: so many fields at the end of a record are left out, from the last one on, while they say nothing (0, empty)."""
    def __init__(self, num, name, purpose, fields, lone_end=0):
        self.num, self.name, self.purpose, self.fields, self.lone_end = num, name, purpose, fields, lone_end


SBX_FILE_ID = [
    S("kind", "u8", "1 airport, 2 scenario, 3 saved session, 4 navigation data (only to a client that sent `watch navdata`)."),
    S("name", T(0, 48), "Name in the library."),
]


def sbx_winds(note):
    return S("winds", "list:0:24::sized", note, [
        S("ft", "vu", "The altitude, feet."),
        S("dir", "vu", "Where it blows from, magnetic, 1 to 360; 0: calm."),
        S("kt", "vu", "Knots."),
        S("hand", FLAG, "1: set by hand for this altitude."),
    ])


SBX_RECORDS = [
    Record(1, "SERVER", "What this operator may do here. The first record a client gets, and again when it changes.", [
        S("enabled", FLAG, "1: the sweatbox is on."),
        S("forced", FLAG, "1: the server's options decide that; nobody can switch it."),
        S("may_operate", FLAG, "1: this account may run sessions."),
        S("may_admin", FLAG, "1: it may switch the sweatbox on and off."),
        S("min_rating", "u8", "The rating it takes to run sessions."),
        S("max_sessions", "vu", "Sessions at once."),
        S("max_aircraft", "vu", "Aircraft in one session."),
        S("max_navdata", "vu", "Bytes that a file with navigation data may have; 0: this server knows no such files."),
        S("max_airports", "vu", "Airports that one session may have. Only to a client that sent `watch` with `airports`; to others it is left out. Left out or 0: `AIRPORT` records do not come, the session has one airport, and `SESSION` tells of it."),
    ], lone_end=1),
    Record(2, "SESSION", "One of the training sessions running: new, or changed.", [
        S("id", "vu", "Its number, 1.."),
        S("name", T(0, 32), "Its name."),
        S("icao", T(0, 7), "Its primary airport, empty before one is loaded."),
        S("airport", T(0, 48), "That airport's name in the library, empty if it is not from there."),
        S("owner", T(0, 10), "Callsign of the operator who opened it."),
        S("owner_cid", "vu", "Account."),
        S("paused", FLAG, "1: nothing moves."),
        S("mine", FLAG, "1: this operator may steer it."),
        S("delete_parked", FLAG, "1: arrivals leave when they reach their parking space."),
        S("spacing", FLAG, "1: taxiing aircraft stop behind others."),
        S("reports", FLAG, "1: pilots report on the command frequency."),
        S("elapsed_s", "vu", "Seconds it has run, pauses not counted."),
        S("arrivals", "vu", "Landings so far."),
        S("departures", "vu", "Takeoffs so far."),
        S("aircraft", "vu", "Aircraft there now."),
        S("waiting", "vu", "Aircraft of the scenario still to come."),
        S("next_s", "vu", "Seconds to the next of them."),
        S("freq_khz", "vu", "The command frequency, kHz."),
        S("rewind_s", "vu", "How many seconds it can go back."),
        S("operators", T(0, 159), "Callsigns of the operators in it, a blank between."),
        S("taxi_kt", "vu", "How fast aircraft taxi at most, knots. 0: each type its usual speed."),
        S("navdata", T(0, 48), "The name of its navigation data in the library. Empty: none, or `nav_private` is set."),
        S("nav_cycle", T(0, 7), "The cycle of that, such as `2601`, or empty."),
        S("nav_to", T(0, 11), "The last day of that cycle, such as `2026-02-18`, or empty."),
        S("nav_private", FLAG, "Always 0. From older servers 1: the session flies by another account's file, and this client gets its cycle and last day, not its name or bytes."),
        S("wind", T(0, 23), "The wind on the ground at its airport, magnetic: `270/15G25` (from 270 degrees at 15 knots with gusts of 25), `VRB/3`. Empty: calm, or an older server."),
        S("wind_base", "u8", "The wind that nobody has set by hand: 1 is the real one, 2 is none. 0: an older server, and the fields after it say nothing."),
        S("wind_from", "u8", "Where `wind` is from: 1 set by hand, 2 the airport's weather report, 3 an estimate from the forecast. 0: none of them, and it is calm."),
        S("wind_lack", "u8", "Why it is calm where the real wind should be: 1 this server gets no real weather, 2 the forecast is not there yet, 3 it cannot be had at the moment. 0: there is a forecast, or `wind_base` is 2."),
        S("forecast_min", "svu", "Minutes since the forecast was made; -1: there is none."),
        S("report_min", "svu", "Minutes since the airport's weather report was made; -1: there is none."),
        sbx_winds("The wind above its airport, from low to high: at the standard altitudes and at those set by hand. Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows."),
        S("airports", T(0, 127), "The ICAO codes of the airports that are worked, the primary one first, a blank between. Left out while that is `icao` alone."),
    ], lone_end=1),
    Record(3, "CURRENT", "The session this operator is in now.", [
        S("id", "vu", "Its number, 0: none."),
        S("at", T(0, 7), "The airport of the session where this operator works, by its ICAO code: commands that name none are about that one. Only to a client that sent `watch` with `airports`, and again when it changes. Left out or empty: the primary one."),
    ], lone_end=1),
    Record(4, "SESSION_GONE", "A session was closed.", [
        S("id", "vu", "Its number."),
    ]),
    Record(5, "AIRCRAFT", "An aircraft of the session the operator is in: new, or changed (where it is and how it moves once a second).", [
        S("session", "u64", "Its session id on the network, as in `HANDLE_BIND`."),
        S("callsign", T(0, 10), "Callsign."),
        S("type", T(0, 15), "Type as filed, with prefix and equipment suffix."),
        S("engine", "u8", "`P` piston, `T` turboprop, `J` jet, `H` helicopter (ASCII)."),
        S("weight", "u8", "`S` small, `M` small+, `L` large, `H` heavy."),
        S("rules", "u8", "Flight rules: `V`, `I`, `D`, `S`."),
        S("dep", T(0, 7), "Departure aerodrome."),
        S("arr", T(0, 7), "Destination aerodrome."),
        S("cruise_ft", "vu", "Cruise altitude, feet."),
        S("route", T(0, 255), "Route: its first 255 bytes; `route_rest` has the rest."),
        S("remarks", T(0, 127), "Remarks (cut to fit)."),
        S("squawk", "vu", "Transponder code, its four digits read as a decimal number."),
        S("xpdr", "u8", "0 standby, 1 normal, 2 identing."),
        S("lat_e7", "i32", "Latitude, degrees × 10^7."),
        S("lon_e7", "i32", "Longitude, degrees × 10^7."),
        S("alt_ft", "i32", "Altitude above mean sea level, feet."),
        S("vs_fpm", "i32", "Vertical speed, feet a minute."),
        S("gs_kt", "vu", "Ground speed, knots."),
        S("hdg", "vu", "Heading, magnetic, whole degrees."),
        S("track", "vu", "Track, true, whole degrees."),
        S("on_ground", FLAG, "1: on the ground."),
        S("st", "u8", "What it is doing: 1 parked, 2 taxiing, 3 holding, 4 holding short, 5 stopped behind someone, 6 lining up or lined up, 7 taking off, 8 departing, 9 flying where it was sent, 10 upwind, 11 crosswind, 12 downwind, 13 base, 14 final, 15 landing, 16 stopped on the runway, 17 leaving the runway, 18 clear of the runway."),
        S("status", T(0, 63), "The same for people: `Holding short of 28L`."),
        S("todo", T(0, 95), "Its instruction."),
        S("runway", T(0, 15), "Runway it departs from or lands on, or empty."),
        S("hold_short", T(0, 15), "What it holds short of now, or empty."),
        S("on", T(0, 15), "Parking space, taxiway or runway it is on, or empty."),
        S("want_hdg", "i32", "Heading it was given, magnetic; -1: none."),
        S("want_alt", "i32", "Altitude it was given, feet; -1: none."),
        S("want_kt", "i32", "Speed it was given, knots; on the ground the most it taxies at. -1: none."),
        S("landing", "u8", "0 full stop, 1 touch and go, 2 stop and go, 3 low approach."),
        S("cleared_takeoff", FLAG, "1: cleared for takeoff."),
        S("traffic", "i32", "Pattern: -1 left, 1 right, 0 not in it."),
        S("helo", FLAG, "1: a helicopter."),
        S("way", "vu", "The number of the way it taxies along, as in `ROUTE`; 0: none."),
        S("way_ft", "vu", "How far along it, feet."),
        S("way_held", "vu", "The holds of that way that still hold it: bit 0 for the first."),
        S("fms", "vu", "The number of the flight plan it has, as in `FMS`; 0: none, and the fields after this one say nothing."),
        S("fms_leg", "svu", "The leg of that `FMS` it flies, 0 for the first; -1: it does not fly along its plan now."),
        S("lnav", "u8", "Along the plan: 0 no, 1 yes, 2 on a heading until it meets a course or the localizer, 3 in a hold."),
        S("vnav", "u8", "Altitudes: 0 as it was told, 1 as the procedure says, 2 as it was told, in time for a crossing restriction, 3 down an approach."),
        S("next", T(0, 11), "The fix it flies to, or empty."),
        S("next_nm10", "svu", "How far that is along the plan, tenths of a nautical mile; -1: not known."),
        S("next_s", "svu", "Seconds until it is there; -1: not known."),
        S("approach", T(0, 7), "The approach in its plan, or empty."),
        S("app_cleared", "u8", "1: cleared for that approach; 2: for the localizer only."),
        S("missed", FLAG, "1: it flies the missed approach of its plan."),
        S("motion", FLAG, "1: the fields after this one, up to `acc_vert`, are its motion, a `FULL` state of [v2 motion](protocol-v2-motion.md) in the units used there, with `lat_e7` and `lon_e7` as its place; 0: an older server, they say nothing."),
        S("mflags", "u8", "Bit 0 on the ground, bit 1 paused, bit 2 teleport: it was put there, and is not to be drawn on the way."),
        S("t0", "vu", "Network time of that state, ms."),
        S("alt_cm", "svu", "Altitude, cm."),
        S("hdg16", "vu", "Heading, true, 16-bit binary angle."),
        S("pitch16", "svu", "Pitch, nose up, 16-bit binary angle."),
        S("bank16", "svu", "Bank, right wing down, 16-bit binary angle."),
        S("vn", "svu", "Velocity north, cm/s."),
        S("ve", "svu", "Velocity east, cm/s."),
        S("vu", "svu", "Velocity up, cm/s."),
        S("yaw_rate", "svu", "How fast the heading changes, 2^-19 turn/s."),
        S("roll_rate", "svu", "How fast the bank changes, 2^-19 turn/s."),
        S("pitch_rate", "svu", "How fast the pitch changes, 2^-19 turn/s."),
        S("acc_along", "svu", "Acceleration along the way, cm/s²."),
        S("acc_vert", "svu", "Acceleration up, cm/s²."),
        S("exit", T(0, 15), "Taxiway along which it was told to leave the runway after the landing, or empty. Empty again when it has left it."),
        S("exit_side", "svu", "Side to which it was told to leave the runway: -1 left, 1 right, 0 none."),
        S("waits", "u8", "Does it go on by itself? 0: yes, or it is parked. 1: it stands behind another aircraft, and goes on when that does. 2: it waits for an instruction, nothing happens before that. 3: it stands because it was told to hold position."),
        S("waits_s", "svu", "Since when it waits, in seconds as `elapsed_s` of `SESSION`; -1: it does not wait. `waits` and `waits_s` both 0: an older server, which does not say."),
        S("behind", T(0, 10), "Callsign of the aircraft that it stands behind, or in the circuit is to land behind, or empty."),
        S("cleared_land", FLAG, "1: an operator noted that it is cleared to land. 0 again when it has landed, goes around or gets another approach. It lands without it too."),
        S("contact", T(0, 23), "Who its pilot talks to, as an operator wrote it (`TOWER 118.6`), or empty."),
        S("route_rest", T(0, 256), "What follows `route` when the route is longer than that has room for, or empty."),
        S("rerouted", FLAG, "1: an operator has given it another route since the one in `route` was filed."),
        S("sid_top", "vu", "With a departure in its flight plan, until it has flown that: the altitude its climb on it ends at, feet. 0: no departure ahead."),
        S("sid_top_by", "u8", "Where `sid_top` is from. 0: there is none, or an older server. 1: the altitude that this aircraft was given. 2: the top altitude an operator or the scenario set for that departure. 3: the path of the departure ends at it. 4: the airport's initial climb altitude."),
        S("ias_kt", "vu", "Its indicated airspeed, knots, which is what `want_kt` is about; `gs_kt` is its speed over the ground. 0: on the ground, or an older server."),
        S("clearance", "u8", "Its IFR clearance. 0: an older server, which has none. 1: it needs none, or none any more. 2: it is under IFR, before its departure and has none yet. 3: it has the one in `clr`."),
        S("clr", T(0, 319), "What it is cleared for, as the command `clr` of the sweatbox takes it ([sweatbox commands](sweatbox-commands.md#the-ifr-clearance)), or empty."),
        S("atc_squawk", "vu", "The squawk code that a controller entered for it last, digits as a decimal number; 0: none."),
        S("atc_temp_ft", "vu", "The temporary altitude that a controller entered for it last, feet; 0: none."),
        S("atc_cruise_ft", "vu", "The final altitude that a controller entered for it last, feet; 0: none."),
        S("at", T(0, 7), "The ICAO code of the airport it belongs to. Empty, or left out at the end of the record, while that is the primary one, the `icao` of `SESSION`."),
        S("tod_nm10", "svu", "While it cruises along its flight plan: how far it is to its top of descent, where it has to begin its descent or does so by itself, tenths of a nautical mile along the plan. Below 0: it is past that point and waits to be told to descend. Left out or 0: there is none, or an older server."),
        S("circuit", "vu", "In the traffic circuit, what it was told about this round, added up: 1 it makes a short approach, 2 it extends the leg that it is on until it is told to turn, 4 it will turn to the next leg by a 270. Left out or 0: nothing of that, or an older server."),
        S("circuit_nm10", "vu", "In the traffic circuit, the size of that: how far beside the runway its downwind is, tenths of a nautical mile (jets fly wider). Left out or 0: it is in none, or an older server."),
    ], lone_end=4),
    Record(6, "GONE", "An aircraft of that session is gone.", [
        S("session", "u64", "Its session id."),
    ]),
    Record(7, "FILE", "A file of the server's library: new, or changed.", SBX_FILE_ID + [
        S("icao", T(0, 7), "Airport it is, or is for. Empty for navigation data: it is that of the whole world."),
        S("owner", T(0, 32), "Name of who stored it."),
        S("owner_cid", "vu", "Account."),
        S("mine", FLAG, "1: this operator may replace or delete it."),
        S("size", "vu", "Bytes."),
        S("aircraft", "vu", "Aircraft in it (scenario, saved session)."),
        S("changed", "vu64", "Unix time, seconds."),
        S("cycle", T(0, 7), "Navigation data: the cycle, such as `2601`, or empty."),
        S("from", T(0, 11), "Its first day, such as `2026-01-22`, or empty."),
        S("to", T(0, 11), "Its last day, or empty."),
        S("shared", FLAG, "Navigation data: always 1, everybody who may use the sweatbox may have it. From older servers 0: only its owner may."),
        S("closed", FLAG, "Always 0. From older servers 1: another account's navigation data, shown to administrators. They can delete it, but not fetch or use it; the fields hold its name, size and owner, and are empty or 0 otherwise."),
        S("source", T(0, 47), "Navigation data: where it is from, as the file says."),
    ]),
    Record(8, "FILE_GONE", "A file was deleted.", SBX_FILE_ID + [
        S("owner_cid", "vu", "Account. Navigation data is told apart by kind, name and account: each account has names of its own. Other files by kind and name."),
    ]),
    Record(9, "RESET", "Forget the aircraft; all of them follow (the operator joined another session, or it went back in time).", []),
    Record(10, "ROUTE", "The way that an aircraft of the session taxies along, and the one that comes after it: sent when it gets another one. It holds as long as `way` of its `AIRCRAFT` is the same number.", [
        S("session", "u64", "The aircraft's session id."),
        S("way", "vu", "The number of this way; 0: it does not taxi yet, and there is only `then_points`."),
        S("length_ft", "vu", "Its length, feet."),
        S("back", "vu", "Up to this point the aircraft is pushed back, tail first; 0: not at all."),
        S("points", "list:0:240", "Points from its start to its end; between them the way is straight within some feet.", [
            S("lat_e7", "i32", "Latitude, degrees × 10^7."),
            S("lon_e7", "i32", "Longitude, degrees × 10^7."),
        ]),
        S("holds", "list:0:11", "Where it holds short, in their order.", [
            S("at", "vu", "The number of its point, 0 for the first."),
            S("name", T(0, 15), "What it holds short of; empty: clear of the runway that it leaves."),
        ]),
        S("push", FLAG, "1: a pushback, all of it. After the point `back` a tug pulls the aircraft forward."),
        S("then_back", "vu", "As `back`, for `then_points`."),
        S("then_points", "list:0:240", "The way that it was told for after this one: behind a pushback, or once it has landed. After a landing it begins where the aircraft is expected to leave the runway, and is sent again when that is another place.", [
            S("lat_e7", "i32", "Latitude, degrees × 10^7."),
            S("lon_e7", "i32", "Longitude, degrees × 10^7."),
        ]),
        S("then_holds", "list:0:11", "Where it holds short on that, in their order.", [
            S("at", "vu", "The number of its point, 0 for the first."),
            S("name", T(0, 15), "What it holds short of; empty: clear of the runway that it leaves."),
        ]),
    ]),
    Record(11, "FMS", "The flight plan that an aircraft of the session flies by, as it is now: sent when it gets another one, and when something about it changed, such as the leg it flies. It holds as long as `fms` of its `AIRCRAFT` is the same number.", [
        S("session", "u64", "The aircraft's session id."),
        S("fms", "vu", "The number of this plan."),
        S("dep", T(0, 7), "Departure airport, or empty."),
        S("arr", T(0, 7), "Destination, or empty."),
        S("rwy_dep", T(0, 7), "Runway of the departure, or empty."),
        S("rwy_arr", T(0, 7), "Runway of the arrival, or empty."),
        S("sid", T(0, 7), "Departure procedure, or empty."),
        S("sid_trans", T(0, 7), "Its transition, or empty."),
        S("star", T(0, 7), "Arrival procedure, or empty."),
        S("star_trans", T(0, 7), "Its transition, or empty."),
        S("app", T(0, 7), "Approach, or empty."),
        S("app_trans", T(0, 7), "Its transition, or empty."),
        S("legs", "list:0:120:lat_e5+lon_e5:sized", "Its legs, from a few before the one it flies. Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows.", [
            S("name", T(0, 11), "Where it ends: `NEVRI`, `28L`; `(3000)` where that is an altitude."),
            S("via", T(0, 7), "The procedure or airway it belongs to; empty: direct."),
            S("sec", "u8", "0 en route, 1 departure, 2 arrival, 3 approach, 4 missed approach."),
            S("flags", "vu", "Bits: 0 flown already, 1 it flies this one, 2 fly over its end, 3 a hold, 4 nothing leads on from here, 5 a limit is the operator's, 6 initial approach fix, 7 final approach fix, 8 missed approach point, 9 a heading or course without an end. What the operator did to the plan: 10 told instead of it, and \"on course\" takes it out again, 11 a place put in front of it, 12 with bit 4: nothing is to follow, 13 with bit 0: passed over, not flown; without it: to be flown once more, 14 one of the places told last, which another \"direct to\" replaces."),
            S("lat_e5", "svu", "Latitude of its end, degrees × 10^5, less that of the leg before (of the first: less 0)."),
            S("lon_e5", "svu", "Longitude, the same."),
            S("alt", "u8", "Altitude there: 0 any, 1 at, 2 at or above, 3 at or below, 4 between `alt1` and `alt2`, 5 `alt1` at the fix, and `alt2` where the leg meets the glide path."),
            S("alt1", "svu", "Feet; of two the higher one."),
            S("alt2", "svu", "Feet, the lower one."),
            S("spd", "u8", "Speed there: 0 any, 1 at, 2 at most, 3 at least."),
            S("kt", "vu", "Knots."),
            S("crs", "svu", "Course of the leg, magnetic; -1: none."),
            S("nm10", "vu", "Its length, tenths of a nautical mile."),
            S("turn", "u8", "`L` or `R`: the turns of a hold, or the turn onto the leg where that is published; else 0."),
        ]),
    ]),
    Record(12, "FMS_LINE", "The line that an aircraft will fly along its plan, with turns, arcs and holds, from about where it was at that time. Sent with `FMS`, and again when the line is another one now.", [
        S("session", "u64", "The aircraft's session id."),
        S("fms", "vu", "The number of the plan."),
        S("points", "list:0:400:lat_e5+lon_e5", "Points of the line; between them it is straight. None: it is not known.", [
            S("lat_e5", "svu", "Latitude, degrees × 10^5, less that of the point before (of the first: less 0)."),
            S("lon_e5", "svu", "Longitude, the same."),
        ]),
    ]),
    Record(13, "AIRPORT", "An airport of the session the operator is in: new, or changed. Only to a client that sent `watch` with `airports`.", [
        S("icao", T(0, 7), "Its ICAO code, by which it is known here."),
        S("name", T(0, 47), "Its name, empty if it is not known."),
        S("lat_e7", "i32", "Latitude of about its middle, degrees × 10^7."),
        S("lon_e7", "i32", "Longitude, degrees × 10^7. Both 0: not known."),
        S("field_ft", "svu", "Elevation, feet."),
        S("var10", "svu", "Magnetic variation, tenths of a degree, east positive."),
        S("state", "u8", "Its layout: 1 on its way to the server, 2 there, 3 nobody has it."),
        S("primary", FLAG, "1: the primary airport, the `icao` of `SESSION`. One of them is."),
        S("worked", FLAG, "1: its arrivals wait for a clearance to land; 0: it runs by itself."),
        S("source", "u8", "Where the layout is from: 1 the server's library, 2 the server's [airport data](#record-15-source), 3 a scenario or a saved session; 0 not known."),
        S("file", T(0, 48), "Its name in the library, empty if it is not from there."),
        S("gen", "vu", "The number of its layout: with another one, another layout follows (`SWEATBOX_FILE`, LIVE). 0: there is none yet."),
        S("aircraft", "vu", "Aircraft that belong to it."),
        S("inbound", "vu", "Aircraft filed to it that are near."),
        S("waiting", "vu", "Of its aircraft, those that wait for an instruction."),
        S("wind", T(0, 23), "The wind on the ground there, magnetic, as in `SESSION`. Empty: calm, or there is no layout yet."),
        S("wind_from", "u8", "Where `wind` is from, as in `SESSION`."),
        S("report_min", "svu", "Minutes since its weather report was made; -1: there is none."),
        sbx_winds("The wind above it, as in `SESSION`. None while there is no layout. What is the same for the whole session is only there: `wind_base`, `wind_lack`, `forecast_min`."),
        S("runways", T(0, 95), "The ends of its runways that are in use, with a blank between them: the active runway, then the end in use of each other one. Empty: there is no layout yet."),
        S("runway_from", "u8", "Why that runway is the active one: 1 set by hand (`active 28L`), 2 the wind, 3 the traffic there while the wind is light, 4 neither: it stays as it was, at first the longest. 0: there is none."),
    ]),
    Record(14, "AIRPORT_GONE", "The session does not have that airport any more.", [
        S("icao", T(0, 7), "Its ICAO code."),
    ]),
    Record(15, "SOURCE", "The airports that the server has beside those of its library: X-Plane's airport data, which an administrator adds. Only to a client that sent `watch` with `airports`: after `SERVER`, and when it changes.", [
        S("state", "u8", "0 this server cannot have them, 1 an administrator has not added them, 2 on their way to the server, 3 there, 4 they could not be fetched, and the server tries again by itself."),
        S("percent", "u8", "How much of them is there, 0 to 100, while `state` is 2."),
        S("places", FLAG, "1: a GET of kind 5 gives the list of [where they are](#where-the-airports-are). Older servers do not send it."),
    ]),
    Record(16, "FOUND", "The airports that the command `find` found, those that fit best first. It comes before the `SWEATBOX_REPLY` that ends the command. Only to a client that sent `watch` with `airports`.", [
        S("id", "vu", "The number of the command."),
        S("coming", FLAG, "1: the list of the server's airport data is not there yet, and these are from the library. The same command finds more later."),
        S("airports", "list:0:20::sized", "Each is a length (`vu`) and that many bytes of fields: a reader skips what follows the last field it knows.", [
            S("icao", T(0, 7), "Its ICAO code, or the one that it is known by where it has none: what `center` and `airport` take."),
            S("name", T(0, 47), "Its name, empty if it is not known."),
            S("lat_e7", "i32", "Latitude of about its middle, degrees × 10^7."),
            S("lon_e7", "i32", "Longitude, degrees × 10^7. Both 0: not known."),
            S("library", FLAG, "1: it is in the server's library."),
        ]),
    ]),
]
SBX_BY_NAME = {r.name: r for r in SBX_RECORDS}
SBX_FIXTURES = []


def sbx_record(record, values, last=None):
    """One record, as bytes. last: the last field of an older server."""
    r = SBX_BY_NAME[record]
    fields = r.fields
    if last is not None:
        fields = fields[:[f.name for f in fields].index(last) + 1]
    else:
        for _ in range(r.lone_end):
            if values.get(fields[-1].name):
                break
            fields = fields[:-1]
    body = encode_fields(fields, values)
    return bytes([r.num]) + varint(len(body)) + body


def sbx_fx(fixture, desc, record, values, last=None):
    SBX_FIXTURES.append((fixture, sbx_record(record, values, last), desc))


def fx(msg, name, desc, values, fsd=None, fsd_out=None, self=None, di=None, direction="both"):
    m = BY_NAME[msg]
    m.fixtures.append(dict(name=name, desc=desc, values=values, fsd=fsd, fsd_out=fsd_out, self=self, di=di,
                           dir=direction if (fsd or direction == "no-fsd") else "none"))


# ---------------------------------------------------------------------------
# fixtures

KEY_A = bytes(range(0x10, 0x30))
KEY_B = bytes(range(0xA0, 0xC0))
SIG = bytes(range(0x40, 0x80))
# cruise-full from tests/fixtures/v2/state/bodies.tsv with handle 0 (the sender's own aircraft)
PEER_STATE = bytes.fromhex("40420f00010001e80363f0d83a5d35ab85cb40be10c8af8e0713b0ea01bfb80200")
JWT = ("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJkdW1teSI6InRydWUifQ."
       "WC-jYTEoENgaWQ9WUj9A9_-olUELBHmNOwv7UrCVn9w")
PLAN_AAL152 = dict(rules="I", aircraft="H/B772/L", tas="487", dep="EIDW", dep_time="250", act_dep_time="250",
                   alt="35000", dest="KJFK", hrs_enroute="7", min_enroute="10", hrs_fuel="8", min_fuel="45",
                   alternate="KBOS",
                   remarks="PBN/A1B1D1S2T1 DOF/250111 REG/N755SB EET/EGGX0040 CZQX0215 KZNY0645 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/",
                   route="SUROX2C SUROX DCT 54N015W 54N020W 53N030W 51N040W 47N050W DCT ALLRY CAMRN4")
PLAN_FSD = ("I:H/B772/L:487:EIDW:250:250:35000:KJFK:7:10:8:45:KBOS:PBN/A1B1D1S2T1 DOF/250111 REG/N755SB "
            "EET/EGGX0040 CZQX0215 KZNY0645 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/:SUROX2C SUROX DCT 54N015W 54N020W 53N030W 51N040W 47N050W DCT ALLRY CAMRN4")
ACC_FULL = ('{"config":{"is_full_data":true,"lights":{"strobe_on":false,"landing_on":false,"taxi_on":false,'
            '"beacon_on":false,"nav_on":false,"logo_on":false},"engines":{"1":{"on":false,"is_reversing":false},'
            '"2":{"on":false,"is_reversing":false}},"gear_down":true,"flaps_pct":0,"spoilers_out":false,'
            '"on_ground":true,"static_cg_height":10.4399995803833}}')
METAR_EIDW = "EIDW 092330Z 28012KT 9999 FEW025 SCT040 12/07 Q1014 NOSIG"


def plan(**kw):
    d = dict(PLAN_AAL152)
    d.update(kw)
    return d


def build_fixtures():
    fx("SERVER_INFO", "server-ident", "`$DI` from the docs: the version string; the adapter renders its own challenge.",
       dict(version=1, edge=0, caps=0, software="VATSIM FSD V3.50", network=""),
       fsd="$DISERVER:CLIENT:VATSIM FSD V3.50:76617473696d", di="76617473696d")
    fx("SERVER_INFO", "server-info-native", "A level-3 edge (edge 2) supporting every optional capability.",
       dict(version=1, edge=2, caps=0xFF, software="openfsd 2.0.0", network="Example Network"))
    fx("CLIENT_INFO", "client-ident-vpilot", "vPilot's `$ID`: the 9th field (client challenge) is consumed by the adapter.",
       dict(version=1, client_id=0x88E4, name="vPilot", ver_major=3, ver_minor=8, cid=123456,
            machine_id="-582057156", sim="", caps=0),
       fsd="$IDN172SP:SERVER:88e4:vPilot:3:8:123456:-582057156:6d6973746176",
       fsd_out="$IDN172SP:SERVER:88e4:vPilot:3:8:123456:-582057156", self="N172SP")
    fx("CLIENT_INFO", "client-ident-native", "A native client announcing capabilities.",
       dict(version=1, client_id=0, name="xPilot", ver_major=3, ver_minor=1, cid=1000001,
            machine_id="", sim="X-Plane 12", caps=0x0B))
    fx("LOGIN", "add-pilot-token", "`#AP` from the docs, with a JWT: auth 2.",
       dict(role=1, cid=100000, auth=2, secret=JWT, label="N7938C", real_name="John Doe", rating=1, sim_type=2,
            fsd_rev=101),
       fsd="#APN7938C:SERVER:100000:%s:1:101:2:John Doe" % JWT)
    fx("LOGIN", "add-atc-token", "`#AA` from the docs.",
       dict(role=2, cid=100000, auth=2, secret=JWT, label="RN_OBS", real_name="John Doe", rating=2, sim_type=0,
            fsd_rev=100),
       fsd="#AARN_OBS:SERVER:John Doe:100000:%s:2:100" % JWT)
    fx("LOGIN", "add-pilot-password", "A password login (not a JWT): auth 1.",
       dict(role=1, cid=1000001, auth=1, secret="hunter2", label="N172SP", real_name="Jane Roe EIDW", rating=1,
            sim_type=6, fsd_rev=101),
       fsd="#APN172SP:SERVER:1000001:hunter2:1:101:6:Jane Roe EIDW")
    fx("LOGIN", "login-device", "Native device-key login: no password on the wire.",
       dict(role=1, cid=1000001, auth=3, secret=KEY_A + SIG, label="N172SP", real_name="", rating=1, sim_type=0,
            fsd_rev=0))
    fx("LOGIN_RESULT", "login-ok", "Successful login: session id assigned. No FSD form.",
       dict(result=0, session="N7938C", cid=100000, rating=1, role=1, message=""),
       direction="no-fsd", self="N7938C")
    fx("LOGIN_RESULT", "login-failed", "Failed login renders as `$ER` (the client has no callsign yet: `unknown`).",
       dict(result=6, session=0, cid=0, rating=0, role=0, message="Invalid CID/password"),
       fsd="$ERserver:unknown:006::Invalid CID/password", direction="to-fsd")
    fx("RESUME_TOKEN", "resume-token", "A 32-byte token valid for 120 s after a disconnect.",
       dict(token=bytes(range(0xC0, 0xE0)), lifetime_s=120))
    fx("LOGOFF", "delete-pilot", "`#DP` from the docs.",
       dict(**{"from": "AAL325"}, role=1, cid=1400000, reason=""), fsd="#DPAAL325:1400000", self="AAL325")
    fx("LOGOFF", "delete-atc", "`#DA` from the docs.",
       dict(**{"from": "EIDW_TWR"}, role=2, cid=1555555, reason=""), fsd="#DAEIDW_TWR:1555555", self="EIDW_TWR")
    fx("LOGOFF", "delete-pilot-vrc", "VRC sends `SERVER` where the CID belongs: normalized to CID 0.",
       dict(**{"from": "N7938C"}, role=1, cid=0, reason=""), fsd="#DPN7938C:SERVER", fsd_out="#DPN7938C:0",
       self="N7938C")
    fx("SERVER_NOTICE", "motd", "One MOTD line.",
       dict(kind=1, text="Welcome to openfsd"), fsd="#TMserver:N7938C:Welcome to openfsd", direction="to-fsd",
       self="N7938C")
    fx("ERROR", "error-no-flight-plan", "`$ER 008` with the callsign as subject.",
       dict(code=8, flags=0, ref_type=0, subject="JBU325", param="", message="No flightplan"),
       fsd="$ERserver:EIDW_GND:008:JBU325:No flightplan", self="EIDW_GND")
    fx("ERROR", "error-invalid-logon", "Fatal `$ER 006` before login.",
       dict(code=6, flags=1, ref_type=0, subject=0, param="", message="Invalid CID/password"),
       fsd="$ERserver:unknown:006::Invalid CID/password")
    fx("ERROR", "error-rate-limited", "A v2-only code (32 RATE_LIMITED) renders as FSD 012.",
       dict(code=32, flags=0, ref_type=0x18, subject=0, param="", message="Too many messages"),
       fsd="$ERserver:N7938C:012::Too many messages", direction="to-fsd", self="N7938C")
    fx("KILL", "kill", "`$!!` from the docs.",
       dict(**{"from": "ABC_SUP"}, target="N505GS", reason="Refusing to follow ATC instructions"),
       fsd="$!!ABC_SUP:N505GS:Refusing to follow ATC instructions", self="ABC_SUP")
    fx("EDGE_LIST", "edge-list", "Two edges, one a relay, signed.",
       dict(serial=7, edges=[dict(edge=1, flags=0, host="syd.example.net", port=6809, key=KEY_A),
                             dict(edge=2, flags=2, host="lon.example.net", port=6809, key=KEY_B)], sig=SIG))
    fx("EDGE_LIST", "edge-list-ipv6", "One server at two addresses, for clients with IPv4 and with IPv6; a third entry says that it leaves its old place.",
       dict(serial=8, edges=[dict(edge=1, flags=0, host="203.0.113.7", port=6810, key=KEY_A),
                             dict(edge=1, flags=0, host="[2001-db8--7]", port=6810, key=KEY_A),
                             dict(edge=1, flags=1, host="198.51.100.4", port=6810, key=KEY_A)], sig=b""))
    fx("LABEL_SET", "label-set", "Change label in flight.", dict(label="BAW123"))
    fx("LANGUAGE", "language-chosen", "The user chose Brazilian Portuguese in the program.", dict(tag="pt-BR", chosen=1))
    fx("LANGUAGE", "language-computer", "The user chose nothing; their computer speaks German.", dict(tag="de", chosen=0))
    fx("LANGUAGE", "language-none", "From the server: the account has no language.", dict(tag="", chosen=0))
    fx("SERVER_AWAY", "away-restart", "The server restarts. Clients are quiet about it for two minutes, and may resume for five.", dict(kind=1, quiet_s=120, keep_s=300))
    fx("SERVER_AWAY", "away-move", "Another server takes over; the client's answer is the same.", dict(kind=2, quiet_s=120, keep_s=300))
    fx("SERVER_AWAY", "away-stays", "The move did not come about: both go on as before.", dict(kind=0, quiet_s=0, keep_s=0))
    fx("HANDLE_BIND", "bind-pilot", "A pilot enters view; the adapter shows it as `#AP`.",
       dict(handle=5, session="N7938C", kind=1, flags=0, label="N7938C", cid=100000, rating=1, sim_type=2,
            aircraft="C172", real_name="John Doe"),
       fsd="#APN7938C:SERVER:100000::1:101:2:John Doe", direction="to-fsd")
    fx("HANDLE_BIND", "bind-atc", "A verified controller with a 2-byte handle.",
       dict(handle=300, session="EIDW_TWR", kind=2, flags=1, label="EIDW_TWR", cid=1555555, rating=3, sim_type=0,
            aircraft="", real_name="Jane Roe"),
       fsd="#AAEIDW_TWR:SERVER:Jane Roe:1555555::3:100", direction="to-fsd")
    fx("HANDLE_UNBIND", "unbind-pilot", "The pilot logged off.",
       dict(handle=5, session="N7938C", reason=2, kind=1, cid=100000), fsd="#DPN7938C:100000", direction="to-fsd")
    fx("LABEL_SEARCH", "label-search", "Who is BAW123?", dict(query_id=1, label="BAW123", max=8))
    fx("LABEL_RESULT", "label-result", "Two sessions share the label; the nearer one first.",
       dict(query_id=1, candidates=[dict(session=0x0001C0FFEE000001, kind=1, distance_dnm=12, label="BAW123"),
                                    dict(session=0x0003C0FFEE000002, kind=1, distance_dnm=4310, label="BAW123")]))
    fx("SESSION_NAME", "session-name", "A supervisor out of view is about to write.",
       dict(session="ABC_SUP", kind=3, label="ABC_SUP"))
    fx("PRESSURE_DELTA", "pressure-delta-own", "A pilot's own aircraft: QNH 1000 hPa, so pressure altitude reads 359 ft above true altitude.",
       dict(handle=0, delta_ft=359))
    fx("PRESSURE_DELTA", "pressure-delta-seen", "The aircraft with handle 300, on a day with high pressure.",
       dict(handle=300, delta_ft=-540))
    fx("GROUND", "ground-own", "A pilot's own aircraft on final at Dublin: the terrain below it is 202 ft above mean sea level.",
       dict(handle=0, known=1, ground_ft=202))
    fx("GROUND", "ground-below-sea", "The aircraft with handle 300 at Schiphol, where the ground is below sea level.",
       dict(handle=300, known=1, ground_ft=-11))
    fx("GROUND", "ground-none", "The aircraft with handle 300 climbed away: no terrain any more.",
       dict(handle=300, known=0, ground_ft=0))
    fx("TEXT", "text-private", "Private message (colons in the text survive).",
       dict(**{"from": "JBU325"}, to="N7938C", text="Hello: any colons survive?"),
       fsd="#TMJBU325:N7938C:Hello: any colons survive?", self="JBU325")
    fx("TEXT", "text-radio", "Radio message on 122.800 (docs example).",
       dict(**{"from": "N7938C"}, to=("freq", [122800]),
            text="Gillespie Traffic, N7989C, taking off runway 27R, right downwind departure."),
       fsd="#TMN7938C:@22800:Gillespie Traffic, N7989C, taking off runway 27R, right downwind departure.",
       self="N7938C")
    fx("TEXT", "text-radio-multi", "Radio message on two frequencies.",
       dict(**{"from": "N7938C"}, to=("freq", [121950, 119600]), text="Traffic"),
       fsd="#TMN7938C:@21950&@19600:Traffic", self="N7938C")
    fx("TEXT", "text-atc-chat", "ATC chat (`@49999`).",
       dict(**{"from": "EIDW_GND"}, to="@49999", text="Yo EIDW_TWR, you got any coffee up there?"),
       fsd="#TMEIDW_GND:@49999:Yo EIDW_TWR, you got any coffee up there?", self="EIDW_GND")
    fx("TEXT", "text-wallop", "Wallop to supervisors (`*S`).",
       dict(**{"from": "EIDW_TWR"}, to="*S", text="N7938C just crashed on the runway and he isn't disconnecting."),
       fsd="#TMEIDW_TWR:*S:N7938C just crashed on the runway and he isn't disconnecting.", self="EIDW_TWR")
    fx("TEXT", "text-broadcast", "Supervisor broadcast (`*`).",
       dict(**{"from": "ABC_SUP"}, to="*", text="Server restart in 10 minutes"),
       fsd="#TMABC_SUP:*:Server restart in 10 minutes", self="ABC_SUP")
    fx("TEXT", "text-server", "Text from the server (session 0).",
       dict(**{"from": 0}, to="N7938C", text="Welcome"), fsd="#TMserver:N7938C:Welcome", self="N7938C")
    fx("TEXT", "text-latin1", "Latin-1 in FSD becomes UTF-8 in v2 (0xE9 -> C3 A9) and back.",
       dict(**{"from": "N7938C"}, to="N172SP", text="Café"), fsd="#TMN7938C:N172SP:Caf\\xe9", self="N7938C")
    fx("QUERY", "cq-atc", "Is EIDW_GND a valid controller? (to SERVER; target taken out of the args).",
       dict(**{"from": "EIDW_GND"}, to="SERVER", kind=1, name="", target="EIDW_GND", args=[]),
       fsd="$CQEIDW_GND:SERVER:ATC:EIDW_GND", self="EIDW_GND")
    fx("QUERY", "cq-caps", "Capabilities query.",
       dict(**{"from": "JBU325"}, to="JBU1005", kind=2, name="", target=0, args=[]),
       fsd="$CQJBU325:JBU1005:CAPS", self="JBU325")
    fx("QUERY", "cq-com1", "COM1 frequency query.",
       dict(**{"from": "JBU617"}, to="JBU325", kind=3, name="", target=0, args=[]),
       fsd="$CQJBU617:JBU325:C?", self="JBU617")
    fx("QUERY", "cq-realname", "Real name query.",
       dict(**{"from": "JBU617"}, to="JBU325", kind=4, name="", target=0, args=[]),
       fsd="$CQJBU617:JBU325:RN", self="JBU617")
    fx("QUERY", "cq-server", "Server query (supervisor).",
       dict(**{"from": "ABC_SUP"}, to="JBU325", kind=5, name="", target=0, args=[]),
       fsd="$CQABC_SUP:JBU325:SV", self="ABC_SUP")
    fx("QUERY", "cq-atis", "ATIS request.",
       dict(**{"from": "JBU325"}, to="EIDW_ATIS", kind=6, name="", target=0, args=[]),
       fsd="$CQJBU325:EIDW_ATIS:ATIS", self="JBU325")
    fx("QUERY", "cq-ip", "Public IP query to the server.",
       dict(**{"from": "JBU325"}, to="SERVER", kind=7, name="", target=0, args=[]),
       fsd="$CQJBU325:SERVER:IP", self="JBU325")
    fx("QUERY", "cq-inf", "INF request from the server.",
       dict(**{"from": 0}, to="JBU325", kind=8, name="", target=0, args=[]),
       fsd="$CQSERVER:JBU325:INF", self="JBU325")
    fx("QUERY", "cq-ipc-not-octal", "The docs' IPC example has a non-octal code, so it stays a generic query.",
       dict(**{"from": "EISN_CTR"}, to="ACA365", kind=10, name="", target=0, args=["W", "852", "4378"]),
       fsd="$CQEISN_CTR:ACA365:IPC:W:852:4378", self="EISN_CTR")
    fx("QUERY", "cq-acc-request", "Aircraft configuration request (JSON keeps its colons).",
       dict(**{"from": "PRM4211"}, to="JBU325", kind=11, name="", target=0, args=['{"request":"full"}']),
       fsd='$CQPRM4211:JBU325:ACC:{"request":"full"}', self="PRM4211")
    fx("QUERY", "cq-acc-full", "Full aircraft configuration (docs example).",
       dict(**{"from": "JBU325"}, to="PRM4211", kind=11, name="", target=0, args=[ACC_FULL]),
       fsd="$CQJBU325:PRM4211:ACC:" + ACC_FULL, self="JBU325")
    fx("QUERY", "cq-acc-broadcast", "Configuration change to everyone in range (`@94836`).",
       dict(**{"from": "SKW3272"}, to="@94836", kind=11, name="", target=0, args=['{"config":{"flaps_pct":10}}']),
       fsd='$CQSKW3272:@94836:ACC:{"config":{"flaps_pct":10}}', self="SKW3272")
    fx("QUERY", "cq-newinfo", "New ATIS letter to nearby ATC.",
       dict(**{"from": "EIDW_ATIS"}, to="@94835", kind=12, name="", target=0, args=["B"]),
       fsd="$CQEIDW_ATIS:@94835:NEWINFO:B", self="EIDW_ATIS")
    fx("QUERY", "cq-newatis", "New ATIS with wind and pressure.",
       dict(**{"from": "EIDW_ATIS"}, to="@94835", kind=13, name="", target=0, args=["ATIS B", "280 at 12 - 1014"]),
       fsd="$CQEIDW_ATIS:@94835:NEWATIS:ATIS B:280 at 12 - 1014", self="EIDW_ATIS")
    fx("QUERY", "cq-other", "An unknown query type travels by name.",
       dict(**{"from": "JBU325"}, to="JBU1005", kind=0, name="XYZ", target=0, args=["a", "b"]),
       fsd="$CQJBU325:JBU1005:XYZ:a:b", self="JBU325")
    fx("REPLY", "cr-atc", "Server: EIDW_GND is a valid controller (target at arg 1).",
       dict(**{"from": 0}, to="EIDW_GND", kind=1, name="", target="EIDW_GND", args=["Y"]),
       fsd="$CRSERVER:EIDW_GND:ATC:Y:EIDW_GND", self="EIDW_GND")
    fx("REPLY", "cr-caps", "Capabilities reply (docs example).",
       dict(**{"from": "JBU1005"}, to="JBU325", kind=2, name="", target=0,
            args=["VERSION=1", "ATCINFO=1", "MODELDESC=1", "ACCONFIG=1", "VISUPDATE=1", "ATCMULTI=1"]),
       fsd="$CRJBU1005:JBU325:CAPS:VERSION=1:ATCINFO=1:MODELDESC=1:ACCONFIG=1:VISUPDATE=1:ATCMULTI=1",
       self="JBU1005")
    fx("REPLY", "cr-com1", "COM1 reply.",
       dict(**{"from": "JBU325"}, to="JBU617", kind=3, name="", target=0, args=["122.800"]),
       fsd="$CRJBU325:JBU617:C?:122.800", self="JBU325")
    fx("REPLY", "cr-realname", "Real name reply (empty sector file).",
       dict(**{"from": "JBU325"}, to="JBU617", kind=4, name="", target=0, args=["John Doe", "", "1"]),
       fsd="$CRJBU325:JBU617:RN:John Doe::1", self="JBU325")
    fx("REPLY", "cr-ip", "Server's answer to an IP query.",
       dict(**{"from": 0}, to="JBU325", kind=7, name="", target=0, args=["127.0.0.1"]),
       fsd="$CRSERVER:JBU325:IP:127.0.0.1", self="JBU325")
    fx("PLANE_INFO_REQUEST", "sb-pir", "Plane info request.",
       dict(**{"from": "N7938C"}, to="DAL625"), fsd="#SBN7938C:DAL625:PIR", self="N7938C")
    fx("PLANE_INFO", "sb-pi-gen", "Plane info (docs example).",
       dict(**{"from": "DAL625"}, to="N7938C",
            pairs=[dict(key="EQUIPMENT", value="B738"), dict(key="AIRLINE", value="DAL")]),
       fsd="#SBDAL625:N7938C:PI:GEN:EQUIPMENT=B738:AIRLINE=DAL", self="DAL625")
    fx("ATIS", "atis-letter", "ATIS letter D.",
       dict(**{"from": "EIDW_ATIS"}, to="JBU325", part=1, value="D"),
       fsd="$CREIDW_ATIS:JBU325:ATIS:A:D", self="EIDW_ATIS")
    fx("ATIS", "atis-text", "An ATIS text line (colons survive).",
       dict(**{"from": "EIDW_ATIS"}, to="JBU325", part=2, value="(THREE ZERO ZERO NINER). TIME: 1200Z"),
       fsd="$CREIDW_ATIS:JBU325:ATIS:T:(THREE ZERO ZERO NINER). TIME: 1200Z", self="EIDW_ATIS")
    fx("ATIS", "atis-logoff", "Planned logoff time.",
       dict(**{"from": "EIDW_ATIS"}, to="JBU325", part=3, value="0900z"),
       fsd="$CREIDW_ATIS:JBU325:ATIS:Z:0900z", self="EIDW_ATIS")
    fx("ATIS", "atis-voice", "Voice server.",
       dict(**{"from": "EIDW_ATIS"}, to="JBU325", part=4, value="123.123.123.123"),
       fsd="$CREIDW_ATIS:JBU325:ATIS:V:123.123.123.123", self="EIDW_ATIS")
    fx("ATIS", "atis-end", "End marker with the count.",
       dict(**{"from": "EIDW_ATIS"}, to="JBU325", part=5, value="5"),
       fsd="$CREIDW_ATIS:JBU325:ATIS:E:5", self="EIDW_ATIS")
    fx("ATC_CONFIG", "atc-config", "What `%EIDW_P_APP:28550:5:150:...` implies.",
       dict(**{"from": "EIDW_P_APP"}, facility=5, range_nm=150, freqs=[128550]))
    fx("VIS_CENTER", "vis-center", "Secondary visibility centre 1.",
       dict(**{"from": "EIDW_APP"}, index=1, lat_e7=534213900, lon_e7=-62700700),
       fsd="'EIDW_APP:1:53.4213900:-6.2700700", self="EIDW_APP")
    fx("SECTOR_CLAIM", "sector-claim", "Claim EIDW tower on 118.600.",
       dict(sector="EIDW_TWR", facility=4, freq_khz=118600))
    fx("SECTOR_RELEASE", "sector-release", "Release it.", dict(sector="EIDW_TWR"))
    fx("SECTOR_RESULT", "sector-granted", "Granted in term 42.",
       dict(sector="EIDW_TWR", result=1, term=42, owner=0, message=""))
    fx("SECTOR_RESULT", "sector-denied", "Denied: someone owns it.",
       dict(sector="EIDW_TWR", result=2, term=42, owner="EIDW_TWR", message="Sector already staffed"))
    fx("HANDOFF", "ho-request", "`$HO` from the docs.",
       dict(op=1, **{"from": "EIDW_APP"}, to="EISN_E_CTR", target="ROU1887"),
       fsd="$HOEIDW_APP:EISN_E_CTR:ROU1887", self="EIDW_APP")
    fx("HANDOFF", "ho-accept", "`$HA`.",
       dict(op=2, **{"from": "EISN_E_CTR"}, to="EIDW_APP", target="ROU1887"),
       fsd="$HAEISN_E_CTR:EIDW_APP:ROU1887", self="EISN_E_CTR")
    fx("HANDOFF", "ho-cancel", "`#PC CCP HC` (cancel).",
       dict(op=4, **{"from": "EIDW_APP"}, to="EISN_E_CTR", target="ROU1887"),
       fsd="#PCEIDW_APP:EISN_E_CTR:CCP:HC:ROU1887", self="EIDW_APP")
    fx("HANDOFF", "ho-refuse", "Refuse has no FSD form of its own: it renders as `HC` too.",
       dict(op=3, **{"from": "EISN_E_CTR"}, to="EIDW_APP", target="ROU1887"),
       fsd="#PCEISN_E_CTR:EIDW_APP:CCP:HC:ROU1887", direction="to-fsd", self="EISN_E_CTR")
    fx("POINTOUT", "pointout", "`#PC CCP PT`.",
       dict(**{"from": "EIDW_APP"}, to="EISN_E_CTR", target="ROU1887"),
       fsd="#PCEIDW_APP:EISN_E_CTR:CCP:PT:ROU1887", self="EIDW_APP")
    atc = [
        ("cq-wh", "$CQ", 1, "N7938C", [], "WH"), ("cq-it", "$CQ", 3, "ROU1887", [], "IT"),
        ("cq-dr", "$CQ", 4, "ROU1887", [], "DR"), ("cq-ht", "$CQ", 5, "ROU1887", [], "HT"),
        ("cq-ta", "$CQ", 6, "ROU1887", ["23000"], "TA"), ("cq-fa", "$CQ", 7, "ROU1887", ["35000"], "FA"),
        ("cq-bc", "$CQ", 8, "ROU1887", ["7032"], "BC"), ("cq-sc", "$CQ", 9, "N7938C", ["SFR"], "SC"),
        ("cq-vt", "$CQ", 10, "ROU1887", ["v"], "VT"), ("cq-gd", "$CQ", 11, "ROU1887", ["abcdefg"], "GD"),
        ("cq-est", "$CQ", 12, "ROU1887", ["ZZOOO", "0", "1", "2025-01-08T14:12:42"], "EST"),
        ("pc-ih", "#PC", 2, "ROU1887", [], "IH"), ("pc-sc", "#PC", 9, "ROU1887", ["/ASP=/"], "SC"),
        ("pc-gd", "#PC", 11, "ROU1887", ["XYZ"], "GD"), ("pc-ta", "#PC", 6, "ROU1887", ["23000"], "TA"),
        ("pc-fa", "#PC", 7, "ROU1887", ["35000"], "FA"), ("pc-vt", "#PC", 10, "ROU1887", ["v"], "VT"),
        ("pc-bc", "#PC", 8, "ROU1887", ["6342"], "BC"),
    ]
    for name, form, op, target, args, fsdname in atc:
        frm = "EIDW_S_APP" if form == "$CQ" else "EIDW_F_APP"
        tail = "".join(":" + a for a in args)
        line = ("%s%s:@94835:%s%s:%s%s" % (form, frm, "CCP:" if form == "#PC" else "", fsdname, target, tail))
        fx("ATC_DATA", name, "`%s` `%s`." % (form, fsdname),
           dict(**{"from": frm}, to="@94835", op=op, flags=1 if form == "#PC" else 0, target=target, args=args),
           fsd=line, self=frm)
    fx("ATC_DATA", "pc-dp", "Push to departure list (to one controller).",
       dict(**{"from": "EIDW_TWR"}, to="EIDW_APP", op=13, flags=1, target="ROU1887", args=[]),
       fsd="#PCEIDW_TWR:EIDW_APP:CCP:DP:ROU1887", self="EIDW_TWR")
    fx("ATC_DATA", "pc-st", "Flight strip push with a format and annotations.",
       dict(**{"from": "EIDW_TWR"}, to="EIDW_APP", op=14, flags=1, target="ROU1887", args=["1", "RWY 27", "HDG 270"]),
       fsd="#PCEIDW_TWR:EIDW_APP:CCP:ST:ROU1887:1:RWY 27:HDG 270", self="EIDW_TWR")
    for name, op, fsdname, args in (("cq-by", 15, "BY", []), ("cq-hi", 16, "HI", []),
                                    ("cq-hlp", 17, "HLP", ["Heeeelp meeee!!!"]),
                                    ("cq-nohlp", 18, "NOHLP", ["Never mind: I'm good."])):
        fx("ATC_DATA", name, "`$CQ %s` (no target)." % fsdname,
           dict(**{"from": "EISN_CTR"}, to="@94835", op=op, flags=0, target=0, args=args),
           fsd="$CQEISN_CTR:@94835:%s%s" % (fsdname, "".join(":" + a for a in args)), self="EISN_CTR")
    fx("SQUAWK_ASSIGN", "ipc", "Force squawk 4372.",
       dict(**{"from": "EISN_CTR"}, to="ACA365", code=0o4372, flags=1),
       fsd="$CQEISN_CTR:ACA365:IPC:W:852:4372", self="EISN_CTR")
    fx("FLIGHT_PLAN", "fp-file", "A pilot files (to SERVER): op 1.",
       dict(op=1, **{"from": "AAL152"}, to="SERVER", subject="AAL152", revision=0, **PLAN_AAL152),
       fsd="$FPAAL152:SERVER:" + PLAN_FSD, self="AAL152")
    fx("FLIGHT_PLAN", "fp-result", "Delivered to a controller (docs example): op 3.",
       dict(op=3, **{"from": "AAL152"}, to="EIDW_TWR", subject="AAL152", revision=0, **PLAN_AAL152),
       fsd="$FPAAL152:EIDW_TWR:" + PLAN_FSD, self="EIDW_TWR")
    fx("FLIGHT_PLAN", "fp-relay-atc", "Relayed to all ATC (`*A`), revision 3 (revisions have no FSD form).",
       dict(op=3, **{"from": "AAL152"}, to="*A", subject="AAL152", revision=3, **PLAN_AAL152),
       fsd="$FPAAL152:*A:" + PLAN_FSD, direction="to-fsd", self="EIDW_TWR")
    fx("FLIGHT_PLAN", "fp-amend", "A controller amends AAL123's plan.",
       dict(op=2, **{"from": "EIDW_TWR"}, to="SERVER", subject="AAL123", revision=0,
            **plan(aircraft="H/B737/L", tas="420", dep_time="230", act_dep_time="240", dest="EGLL",
                   hrs_enroute="1", min_enroute="05", hrs_fuel="3", min_fuel="30", alternate="EGKK",
                   remarks="RMK/TCAS SIMBRIEF /V/", route="LIFFY UL975 WAL UY53 NUGRA")),
       fsd="$AMEIDW_TWR:SERVER:AAL123:I:H/B737/L:420:EIDW:230:240:35000:EGLL:1:05:3:30:EGKK:"
           "RMK/TCAS SIMBRIEF /V/:LIFFY UL975 WAL UY53 NUGRA", self="EIDW_TWR")
    fx("FLIGHT_PLAN_QUERY", "fp-query", "`$CQ … FP` from the docs.",
       dict(**{"from": "EIDW_GND"}, subject="JBU325"), fsd="$CQEIDW_GND:SERVER:FP:JBU325", self="EIDW_GND")
    fx("METAR_REQUEST", "metar-request", "`$AX` from the docs.",
       dict(**{"from": "EIDW_GND"}, station="EIDW"), fsd="$AXEIDW_GND:SERVER:METAR:EIDW", self="EIDW_GND")
    fx("METAR", "metar", "A METAR (the station is not in the FSD form).",
       dict(station="", text=METAR_EIDW), fsd="$ARserver:EIDW_GND:METAR:" + METAR_EIDW, self="EIDW_GND")
    fx("DEVICE_KEY_REGISTER", "device-key", "Register a device key.", dict(key=KEY_A, name="Home PC", proof=SIG))
    fx("DEVICE_KEY_RESULT", "device-key-ok", "Registered.", dict(result=0, key=KEY_A))
    fx("P2P_PREFS", "p2p-nearby", "Nearby (vetted) peers, no group.", dict(mode=2, group=""))
    fx("P2P_PREFS", "p2p-group", "My group only: peers that share the code.", dict(mode=1, group="REDARROWS"))
    fx("P2P_PREFS", "p2p-off", "Off.", dict(mode=0, group=""))
    fx("PEER_TICKET_REQUEST", "ticket-request", "Ask to peer with N172SP.", dict(peer="N172SP"))
    fx("PEER_TICKET", "ticket", "A 5-minute ticket for STATE datagrams only.",
       dict(ticket_id=0x1122334455667788, not_before=1800000000, not_after=1800000300, session_a="N7938C", key_a=KEY_A,
            session_b="N172SP", key_b=KEY_B, allowed=0x02, sig=SIG))
    fx("PEER_TICKET_REVOKE", "ticket-revoke", "Revoked: out of range.", dict(ticket_id=0x1122334455667788, reason=2))
    fx("PEER_TICKET_REVOKE", "ticket-ended", "Ended, no reason given (what the peer saw when the other side blocked it or turned P2P off).",
       dict(ticket_id=0x1122334455667788, reason=0))
    fx("RENDEZVOUS", "rendezvous", "The peer's IPv6 and IPv4 candidates.",
       dict(ticket_id=0x1122334455667788,
            addrs=[dict(family=6, addr=bytes.fromhex("20010db8000000000000000000000007"), port=50123),
                   dict(family=4, addr=bytes([203, 0, 113, 7]), port=50123)]))
    fx("RENDEZVOUS", "rendezvous-local", "A client's own report: its LAN address (the server adds what it sees).",
       dict(ticket_id=0, addrs=[dict(family=4, addr=bytes([192, 168, 1, 20]), port=50123)]))
    fx("PEER_STATUS", "peer-direct", "Receiving the peer directly.", dict(ticket_id=0x1122334455667788, path=1))
    fx("PEER_SAMPLE", "peer-sample", "A state N172SP sent peer to peer, for the spot check.",
       dict(ticket_id=0x1122334455667788, state=PEER_STATE))
    fx("USER_BLOCK", "user-block", "Block the account flying N172SP.", dict(subject="N172SP", block=1))
    # voice
    fx("RADIO_SET", "radios-pilot", "A pilot: COM1 on 121.800 receives and transmits, COM2 on 118.600 receives.",
       dict(gen=1, radios=[dict(index=0, freq_khz=121800, flags=3, group=0, sites=b""),
                           dict(index=1, freq_khz=118600, flags=1, group=0, sites=b"")]))
    fx("RADIO_SET", "radios-atc", "A controller: 118.600 and 121.800 cross-coupled at sites 1 and 2, and 121.500 receive only at site 1.",
       dict(gen=2, radios=[dict(index=0, freq_khz=118600, flags=3, group=1, sites=bytes([1, 2])),
                           dict(index=1, freq_khz=121800, flags=3, group=1, sites=bytes([1, 2])),
                           dict(index=31, freq_khz=121500, flags=1, group=0, sites=bytes([1]))]))
    fx("RADIO_SET", "radios-hf", "An HF radio on 5.598 MHz.",
       dict(gen=255, radios=[dict(index=2, freq_khz=5598, flags=3, group=0, sites=b"")]))
    fx("RADIO_SET", "radios-none", "All radios off.", dict(gen=3, radios=[]))
    fx("SITE_SET", "sites", "A tower 100 ft above the ground at Dublin, and an antenna on a hill, 2500 ft above mean sea level.",
       dict(sites=[dict(id=1, lat_e7=534284000, lon_e7=-62622000, height_ft=100, ref=1),
                   dict(id=2, lat_e7=531050000, lon_e7=-63000000, height_ft=2500, ref=0)]))
    fx("SITE_SET", "sites-below-sea-level", "An antenna at the Dead Sea, 1200 ft below mean sea level.",
       dict(sites=[dict(id=0, lat_e7=313280000, lon_e7=353880000, height_ft=-1200, ref=0)]))
    fx("SITE_SET", "sites-none", "No sites: the radios are at the controller's position.", dict(sites=[]))
    fx("VOICE_STATE", "voice-ready", "Ready: 32 radios, 64 sites, 180 s at a time.",
       dict(state=2, max_radios=32, max_sites=64, seconds=180))
    fx("VOICE_STATE", "voice-muted", "Muted for 10 more minutes.",
       dict(state=3, max_radios=32, max_sites=64, seconds=600))
    fx("VOICE_STATE", "voice-off", "This server has no voice.", dict(state=0, max_radios=0, max_sites=0, seconds=0))
    fx("VOICE_TALK", "talk-begins", "EIDW_TWR begins to talk on 118.600: transmission 300.",
       dict(tx=300, session="EIDW_TWR", freq_khz=118600, on=1))
    fx("VOICE_TALK", "talk-ended", "Transmission 300 is over.",
       dict(tx=300, session="EIDW_TWR", freq_khz=118600, on=0))
    fx("VOICE_MUTE", "voice-mute", "N172SP may not transmit for 15 minutes.",
       dict(session="N172SP", minutes=15, reason="Music on the frequency"))
    fx("VOICE_MUTE", "voice-unmute", "The mute is lifted.", dict(session="N172SP", minutes=0, reason=""))
    fx("LOOP_PUT", "loop-whole", "A recording of two packets in one part, on 124.525 at site 1.",
       dict(loop=0, freq_khz=124525, sites=bytes([1]), total=11, offset=0, data=bytes.fromhex("0478112233057844556677")))
    fx("LOOP_PUT", "loop-part", "The last 5 of 5000 bytes.",
       dict(loop=3, freq_khz=124525, sites=b"", total=5000, offset=4995, data=bytes.fromhex("0478112233")))
    fx("LOOP_DROP", "loop-drop", "Recording 0 stops.", dict(loop=0))
    # tunnel
    fx("TUNNEL", "tunnel-wx", "`#WX` (not modelled): header mode.",
       dict(flags=3, **{"from": "AAL365"}, to="SERVER", tag="#WX", body="EIDW"),
       fsd="#WXAAL365:SERVER:EIDW", self="AAL365")
    fx("TUNNEL", "tunnel-ping", "A client-to-client `$PI`.",
       dict(flags=3, **{"from": "N172SP"}, to="N7938C", tag="$PI", body="1736029820"),
       fsd="$PIN172SP:N7938C:1736029820", self="N172SP")
    fx("TUNNEL", "tunnel-pong", "The `$PO` answer.",
       dict(flags=3, **{"from": "N7938C"}, to="N172SP", tag="$PO", body="1736029820"),
       fsd="$PON7938C:N172SP:1736029820", self="N7938C")
    fx("TUNNEL", "tunnel-pc-ver", "`#PC CCP VER` (version check).",
       dict(flags=3, **{"from": "EIDW_F_APP"}, to="EIDW_APP", tag="#PC", body="CCP:VER"),
       fsd="#PCEIDW_F_APP:EIDW_APP:CCP:VER", self="EIDW_F_APP")
    fx("TUNNEL", "tunnel-landline", "A landline approval (carries an address: never modelled).",
       dict(flags=3, **{"from": "EIDW_TWR"}, to="EIDW_APP", tag="#PC", body="CCP:IK:127.0.0.1:6789"),
       fsd="#PCEIDW_TWR:EIDW_APP:CCP:IK:127.0.0.1:6789", self="EIDW_TWR")
    fx("TUNNEL", "tunnel-pi-x", "Legacy plane info `PI:X`.",
       dict(flags=3, **{"from": "DAL625"}, to="N7938C", tag="#SB", body="PI:X:0:1:CSL=A320_DAL"),
       fsd="#SBDAL625:N7938C:PI:X:0:1:CSL=A320_DAL", self="DAL625")
    fx("TUNNEL", "tunnel-td", "Server weather `#TD` (header mode, from the server).",
       dict(flags=3, **{"from": 0}, to="EIDW_DEL", tag="#TD", body="100:0:10000:-9:18000:-28:35000:-61:2992"),
       fsd="#TDSERVER:EIDW_DEL:100:0:10000:-9:18000:-28:35000:-61:2992", self="EIDW_DEL")
    fx("TUNNEL", "tunnel-raw-fp", "`#TM` to the `FP` pseudo-address: raw mode, the whole line.",
       dict(flags=2, **{"from": "JBU325"}, to="SERVER", tag="", body="#TMJBU325:FP:JBU325 GET"),
       fsd="#TMJBU325:FP:JBU325 GET", self="JBU325")
    fx("TUNNEL", "tunnel-raw-unknown", "An unknown prefix (`#MU`): raw mode.",
       dict(flags=2, **{"from": "N7938C"}, to="SERVER", tag="", body="#MUSERVER:N7938C:1"),
       fsd="#MUSERVER:N7938C:1", self="N7938C")
    fx("TUNNEL", "tunnel-no-body", "A line with nothing after `to`.",
       dict(flags=1, **{"from": "N172SP"}, to="N7938C", tag="$PI", body=""),
       fsd="$PIN172SP:N7938C", self="N172SP")

    build_sweatbox_fixtures()


def build_sweatbox_fixtures():
    apt = b"[INFO]\r\nicao = EIDW\r\nmagnetic variation = 1.5\r\n"
    own = b'{\n  "format": "openfsd airport",\n  "version": 1,\n  "icao": "EIDW"\n}\n'
    fx("SWEATBOX_COMMAND", "sweatbox-taxi", "An operator sends a simulated aircraft to the runway.",
       dict(id=7, aircraft="AAL123", line="taxi a b 28l"))
    fx("SWEATBOX_COMMAND", "sweatbox-watch", "The first command of an operator's client: tell me everything from now on.",
       dict(id=1, aircraft=0, line="watch"))
    fx("SWEATBOX_COMMAND", "sweatbox-watch-airports", "The same from a client that shows several airports of a session.",
       dict(id=1, aircraft=0, line="watch navdata live airports world"))
    fx("SWEATBOX_REPLY", "sweatbox-done", "The command was obeyed.",
       dict(id=7, kind=2, aircraft="AAL123", text="Taxi to 28L via A B."))
    fx("SWEATBOX_REPLY", "sweatbox-refused", "Another was not.",
       dict(id=8, kind=3, aircraft="AAL123", text="A and C do not intersect."))
    fx("SWEATBOX_REPLY", "sweatbox-report", "What a pilot says without being asked: id 0.",
       dict(id=0, kind=4, aircraft="AAL123", text="Holding short of 28L."))
    fx("SWEATBOX_REPLY", "sweatbox-done-silent", "Done, with nothing to say.",
       dict(id=9, kind=2, aircraft=0, text=""))
    fx("SWEATBOX_FILE", "sweatbox-put", "The first piece of an airport on its way to the library, here in TWRTrainer's format.",
       dict(id=10, op=1, kind=1, name="EIDW", total=4096, offset=0, data=apt))
    fx("SWEATBOX_FILE", "sweatbox-get", "Asking for a scenario.",
       dict(id=11, op=2, kind=2, name="EIDW morning (2)", total=0, offset=0, data=b""))
    fx("SWEATBOX_FILE", "sweatbox-data", "Its last piece.",
       dict(id=11, op=3, kind=2, name="EIDW morning (2)", total=7178, offset=7168, data=b";@ delay=\n"))
    places = b"\x01" + b"".join(
        bytes([len(code) | size << 4]) + code.encode() + struct.pack(">ii", lat, lon)
        for code, size, lat, lon in [("XXDB", 3, 534200000, -62700000), ("XXDC", 1, 531000000, -58000000), ("X5", 0, -120000000, 1799999999)])
    fx("SWEATBOX_FILE", "sweatbox-get-places", "Asking for the list of the server's airports.",
       dict(id=12, op=2, kind=5, name="", total=0, offset=0, data=b""))
    fx("SWEATBOX_FILE", "sweatbox-places", "And all of it: three airports.",
       dict(id=12, op=3, kind=5, name="", total=len(places), offset=0, data=places))
    fx("SWEATBOX_FILE", "sweatbox-live", "The airport of the session the operator just joined.",
       dict(id=0, op=4, kind=1, name="EIDW", total=len(own), offset=0, data=own))
    fx("SWEATBOX_FILE", "sweatbox-live-navdata", "The first bytes of its navigation data.",
       dict(id=0, op=4, kind=4, name="EIDW 2601", total=312456, offset=0, data=bytes.fromhex("8f4f464e560d0a1a01000000")))
    fx("SWEATBOX_FILE", "sweatbox-live-none", "The session has no airport yet.",
       dict(id=0, op=4, kind=1, name="", total=0, offset=0, data=b""))
    second = own.replace(b"EIDW", b"XXDB")
    fx("SWEATBOX_FILE", "sweatbox-live-second", "Another airport of the session, to a client that sent `watch` with `airports`.",
       dict(id=0, op=4, kind=1, name="XXDB", total=len(second), offset=0, data=second))

    sbx_fx("server-on", "An instructor on a network where the sweatbox is on.", "SERVER", dict(
           enabled=1, forced=0, may_operate=1, may_admin=0, min_rating=8, max_sessions=16, max_aircraft=200,
           max_navdata=33554432))
    sbx_fx("server-off", "An administrator; the server's options keep it off.", "SERVER", dict(
           enabled=0, forced=1, may_operate=0, may_admin=1, min_rating=12, max_sessions=0, max_aircraft=0,
           max_navdata=33554432))
    sbx_fx("server-airports", "The first of these, to a client that sent `watch` with `airports`.", "SERVER", dict(
           enabled=1, forced=0, may_operate=1, may_admin=0, min_rating=8, max_sessions=16, max_aircraft=200,
           max_navdata=33554432, max_airports=16))
    dublin = dict(
           id=1, name="Evening class", icao="EIDW", airport="EIDW", owner="EIDW_I_TWR", owner_cid=1000001, paused=0,
           mine=1, delete_parked=1, spacing=1, reports=0, elapsed_s=754, arrivals=3, departures=5, aircraft=12,
           waiting=4, next_s=46, freq_khz=136975, rewind_s=750, operators="EIDW_I_TWR ABC_SUP",
           taxi_kt=15, navdata="EIDW 2601", nav_cycle="2601", nav_to="2026-02-18", nav_private=1, wind="270/15G25",
           wind_base=1, wind_from=2, wind_lack=0, forecast_min=430, report_min=17, winds=[
               dict(ft=3000, dir=280, kt=24, hand=0), dict(ft=30000, dir=290, kt=90, hand=1),
               dict(ft=39000, dir=0, kt=0, hand=0)])
    sbx_fx("session-dublin", "A session at Dublin with two operators.", "SESSION", dublin)
    sbx_fx("session-two", "The same when a second airport is worked.", "SESSION", dict(dublin, airports="EIDW XXDB"))
    sbx_fx("session-new", "Just opened, paused, no airport.", "SESSION", dict(
           id=300, name="x", icao="", airport="", owner="ABC_SUP", owner_cid=2147483647, paused=1, mine=0,
           delete_parked=1, spacing=1, reports=1, elapsed_s=0, arrivals=0, departures=0, aircraft=0, waiting=0,
           next_s=0, freq_khz=136975, rewind_s=0, operators="",
           taxi_kt=0, navdata="", nav_cycle="", nav_to="", nav_private=0, wind="",
           wind_base=1, wind_from=0, wind_lack=1, forecast_min=-1, report_min=-1, winds=[]))
    sbx_fx("current", "The operator is in session 1.", "CURRENT", dict(id=1))
    sbx_fx("current-elsewhere", "They work at another airport of it than the primary one.", "CURRENT", dict(id=1, at="XXDB"))
    sbx_fx("current-none", "In none.", "CURRENT", dict(id=0))
    sbx_fx("session-gone", "Session 300 was closed.", "SESSION_GONE", dict(id=300))
    no_fms = dict(fms=0, fms_leg=-1, lnav=0, vnav=0, next="", next_nm10=-1, next_s=-1, approach="", app_cleared=0, missed=0)
    no_motion = dict(motion=0, mflags=0, t0=0, alt_cm=0, hdg16=0, pitch16=0, bank16=0, vn=0, ve=0, vu=0, yaw_rate=0,
                     roll_rate=0, pitch_rate=0, acc_along=0, acc_vert=0)
    no_exit = dict(exit="", exit_side=0)
    no_wait = dict(waits=0, waits_s=-1, behind="")
    no_clr = dict(clearance=1, clr="", atc_squawk=0, atc_temp_ft=0, atc_cruise_ft=0)
    no_rest = dict(route_rest="", rerouted=0, sid_top=0, sid_top_by=0, ias_kt=0, **no_clr)
    no_note = dict(cleared_land=0, contact="", **no_rest)
    sbx_fx("aircraft-holding", "Holding short at Dublin.", "AIRCRAFT", dict(
           session="AAL123", callsign="AAL123", type="H/B772/L", engine=ord("J"), weight=ord("H"), rules=ord("I"),
           dep="EIDW", arr="KJFK", cruise_ft=35000, route="SUROX DCT 54N015W", remarks="/V/", squawk=2137, xpdr=1,
           lat_e7=534213000, lon_e7=-62701000, alt_ft=242, vs_fpm=0, gs_kt=0, hdg=103, track=101, on_ground=1, st=4,
           status="Holding short of 28L", todo="Taxi to 28L via A B", runway="28L", hold_short="28L", on="B",
           want_hdg=-1, want_alt=-1, want_kt=-1, landing=0, cleared_takeoff=0, traffic=0, helo=0,
           way=7, way_ft=2310, way_held=2, **no_fms, **{**no_motion, **dict(motion=1, mflags=1, t0=86400000, alt_cm=7376,
           hdg16=18386)}, **no_exit, waits=2, waits_s=714, behind="", **{**no_note, "clearance": 2}))
    sbx_fx("aircraft-pattern", "A trainer in the left pattern, descending; the remarks are not ASCII.", "AIRCRAFT", dict(
           session="GBOZI", callsign="GBOZI", type="C172/G", engine=ord("P"), weight=ord("S"), rules=ord("V"),
           dep="EIDW", arr="EIDW", cruise_ft=0, route="", remarks="Pilot Séan, 1º solo", squawk=1200, xpdr=2,
           lat_e7=-1, lon_e7=-1800000000, alt_ft=-11, vs_fpm=-700, gs_kt=65, hdg=360, track=278, on_ground=0, st=13,
           status="Left base for 28R", todo="", runway="28R", hold_short="", on="", want_hdg=250, want_alt=1000,
           want_kt=70, landing=1, cleared_takeoff=0, traffic=-1, helo=0, way=0, way_ft=0, way_held=0,
           **no_fms, motion=1, mflags=0, t0=4294967295, alt_cm=-335, hdg16=65535, pitch16=-364, bank16=-3641, vn=465, ve=-3311,
           vu=-356, yaw_rate=-7646, roll_rate=-10923, pitch_rate=1456, acc_along=-51, acc_vert=20,
           **no_exit, **no_wait, cleared_land=1, contact="", **no_rest))
    sbx_fx("aircraft-circuit", "Another one on downwind, one and a half miles beside the runway: it makes a short approach.", "AIRCRAFT", dict(
           session="GBOZI", callsign="GBOZI", type="C172/G", engine=ord("P"), weight=ord("S"), rules=ord("V"),
           dep="EIDW", arr="EIDW", cruise_ft=0, route="", remarks="", squawk=1200, xpdr=1,
           lat_e7=533900000, lon_e7=-62700000, alt_ft=1242, vs_fpm=0, gs_kt=88, hdg=103, track=101, on_ground=0, st=12,
           status="Left downwind for 28L, short approach", todo="Touch and go", runway="28L", hold_short="", on="", want_hdg=-1, want_alt=-1,
           want_kt=-1, landing=1, cleared_takeoff=0, traffic=-1, helo=0, way=0, way_ft=0, way_held=0,
           **no_fms, **no_motion, **no_exit, **no_wait, cleared_land=0, contact="", **no_rest, at="", tod_nm10=0, circuit=1, circuit_nm10=15))
    arrival = dict(
           session="AAL365", callsign="AAL365", type="B738/L", engine=ord("J"), weight=ord("L"), rules=ord("I"),
           dep="EGLL", arr="XXDB", cruise_ft=24000, route="DCT ALPHO ALPHO1X", remarks="", squawk=2141, xpdr=1,
           lat_e7=530000000, lon_e7=-55000000, alt_ft=9040, vs_fpm=-1500, gs_kt=290, hdg=305, track=302, on_ground=0, st=9,
           status="Arrival ALPHO1X", todo="", runway="28L", hold_short="", on="", want_hdg=-1, want_alt=-1,
           want_kt=-1, landing=0, cleared_takeoff=0, traffic=0, helo=0, way=0, way_ft=0, way_held=0,
           fms=12, fms_leg=1, lnav=1, vnav=1, next="BRAVI", next_nm10=74, next_s=92, approach="I28L", app_cleared=1, missed=0,
           **no_motion, exit="S6", exit_side=-1, **no_wait, cleared_land=0, contact="TOWER 118.6", route_rest="", rerouted=1, sid_top=0, sid_top_by=0, ias_kt=253, **no_clr)
    sbx_fx("aircraft-arrival", "On an arrival with made-up names, cleared for the approach.", "AIRCRAFT", arrival)
    sbx_fx("aircraft-elsewhere", "The same when that airport is not the primary one of the session.", "AIRCRAFT", dict(arrival, at="XXDB"))
    sbx_fx("aircraft-cruise", "It cruises, and is near its top of descent: it waits to be told to descend.", "AIRCRAFT", dict(
           arrival, alt_ft=24000, vs_fpm=0, status="Top of descent in 14 NM", todo="Maintain 24000 ft", want_alt=24000, vnav=0, app_cleared=0,
           exit="", exit_side=0, contact="", waits=2, waits_s=714, at="", tod_nm10=137))
    sbx_fx("aircraft-cruise-past", "The same past that point, at an airport that is not the primary one.", "AIRCRAFT", dict(
           arrival, alt_ft=24000, vs_fpm=0, status="Past its top of descent", todo="Maintain 24000 ft", want_alt=24000, vnav=0, app_cleared=0,
           exit="", exit_side=0, contact="", waits=2, waits_s=714, at="XXDB", tod_nm10=-22))
    sbx_fx("aircraft-departure", "It climbs on a departure with a made-up name, to the top altitude that was set for that.", "AIRCRAFT", dict(
           session="AAL365", callsign="AAL365", type="B738/L", engine=ord("J"), weight=ord("L"), rules=ord("I"),
           dep="XXDB", arr="EGLL", cruise_ft=24000, route="ALPHO1X ALPHO", remarks="", squawk=2141, xpdr=1,
           lat_e7=530000000, lon_e7=-55000000, alt_ft=3040, vs_fpm=2500, gs_kt=250, hdg=105, track=102, on_ground=0, st=9,
           status="Climbing via ALPHO1X to BRAVI, top 14000", todo="", runway="", hold_short="", on="", want_hdg=-1, want_alt=14000,
           want_kt=-1, landing=0, cleared_takeoff=0, traffic=0, helo=0, way=0, way_ft=0, way_held=0,
           fms=13, fms_leg=1, lnav=1, vnav=1, next="BRAVI", next_nm10=74, next_s=92, approach="", app_cleared=0, missed=0,
           **no_motion, **no_exit, **no_wait, cleared_land=0, contact="", route_rest="", rerouted=0, sid_top=14000, sid_top_by=2, ias_kt=0, **no_clr))
    LONG_ROUTE = " ".join(["DCT", "ALPHO"] + ["DCT", "BRAVI", "DCT", "ALPHO"] * 13)
    sbx_fx("aircraft-behind", "It stands behind another one. Its route goes on in `route_rest`. It has an IFR clearance.", "AIRCRAFT", dict(
           session="AAL365", callsign="AAL365", type="B738/L", engine=ord("J"), weight=ord("L"), rules=ord("I"),
           dep="XXDB", arr="EGLL", cruise_ft=24000, route=LONG_ROUTE[:255], remarks="", squawk=2141, xpdr=1,
           lat_e7=530000000, lon_e7=-55000000, alt_ft=242, vs_fpm=0, gs_kt=0, hdg=305, track=302, on_ground=1, st=5,
           status="Waiting behind AAL123", todo="Taxi to 28L via B", runway="28L", hold_short="", on="B", want_hdg=-1, want_alt=-1,
           want_kt=-1, landing=0, cleared_takeoff=0, traffic=0, helo=0, way=8, way_ft=310, way_held=1,
           **no_fms, **no_motion, **no_exit, waits=1, waits_s=0, behind="AAL123", **{**no_note, "route_rest": LONG_ROUTE[255:], "clearance": 3,
           "clr": "sid ALPHO1X cvia 10000 expect FL240 10 sq 2141", "atc_squawk": 2141, "atc_temp_ft": 10000, "atc_cruise_ft": 24000}))
    sbx_fx("gone", "The first of them left.", "GONE", dict(session="AAL123"))
    sbx_fx("file-scenario", "A scenario in the library.", "FILE", dict(
           kind=2, name="EIDW morning (2)", icao="EIDW", owner="Jane Roe", owner_cid=1000001, mine=1, size=7178,
           aircraft=23, changed=1798000000, cycle="", shared=0, closed=0, source="", **{"from": "", "to": ""}))
    sbx_fx("file-navdata", "Navigation data.", "FILE", dict(
           kind=4, name="EIDW 2601", icao="EIDW", owner="Jane Roe", owner_cid=1000001, mine=0, size=312456,
           aircraft=0, changed=1798000000, cycle="2601", shared=1, closed=0, source="ARINC 424",
           **{"from": "2026-01-22", "to": "2026-02-18"}))
    sbx_fx("file-closed", "Another account's, as an administrator is told of it.", "FILE", dict(
           kind=4, name="EIDW 2601", icao="", owner="John Doe", owner_cid=1000002, mine=1, size=298000,
           aircraft=0, changed=0, cycle="", shared=0, closed=1, source="", **{"from": "", "to": ""}))
    sbx_fx("file-gone", "It was deleted.", "FILE_GONE", dict(kind=2, name="EIDW morning (2)", owner_cid=1000001))
    sbx_fx("reset", "Another session: forget the aircraft.", "RESET", {})
    sbx_fx("route", "Pushed back to the second point, then to runway 28L, with a hold short of 34 on the way. From an older server: "
           "it ends with `holds`.", "ROUTE", dict(
           session="AAL123", way=7, length_ft=2580, back=1,
           points=[dict(lat_e7=534250000, lon_e7=-62600000), dict(lat_e7=534245000, lon_e7=-62612000),
                   dict(lat_e7=534230000, lon_e7=-62650000), dict(lat_e7=534213000, lon_e7=-62701000),
                   dict(lat_e7=534211000, lon_e7=-62709000)],
           holds=[dict(at=2, name="34"), dict(at=3, name="28L")]), last="holds")
    sbx_fx("route-push", "A pushback: tail first to the third point and pulled forward to the fourth. Then it is to taxi to runway 28L.",
           "ROUTE", dict(
           session="AAL123", way=8, length_ft=610, back=2,
           points=[dict(lat_e7=534250000, lon_e7=-62600000), dict(lat_e7=534245000, lon_e7=-62612000),
                   dict(lat_e7=534243000, lon_e7=-62620000), dict(lat_e7=534246000, lon_e7=-62609000)],
           holds=[], push=1, then_back=0,
           then_points=[dict(lat_e7=534246000, lon_e7=-62609000), dict(lat_e7=534230000, lon_e7=-62650000),
                        dict(lat_e7=534211000, lon_e7=-62709000)],
           then_holds=[dict(at=1, name="28L")]))
    sbx_fx("route-landing", "On final, with the route for after its landing alone.", "ROUTE", dict(
           session="AAL123", way=0, length_ft=0, back=0, points=[], holds=[], push=0, then_back=0,
           then_points=[dict(lat_e7=534230000, lon_e7=-62650000), dict(lat_e7=534250000, lon_e7=-62600000)], then_holds=[]))
    leg = dict(via="", sec=0, flags=0, alt=0, alt1=0, alt2=0, spd=0, kt=0, crs=-1, nm10=0, turn=0)
    sbx_fx("fms", "The plan of that arrival: made-up fixes, the second one is next, and it is to hold there with left turns.", "FMS", dict(
           session="AAL365", fms=12, dep="EGLL", arr="XXDB", rwy_dep="", rwy_arr="28L", sid="", sid_trans="",
           star="ALPHO1X", star_trans="", app="I28L", app_trans="BRAVI", legs=[
               dict(leg, name="ALPHO", via="ALPHO1X", sec=2, flags=1, lat_e5=5290000, lon_e5=-520000, alt=2, alt1=9000,
                    nm10=0),
               dict(leg, name="BRAVI", via="ALPHO1X", sec=2, flags=2 + 64, lat_e5=5305000, lon_e5=-565000, alt=4,
                    alt1=8000, alt2=6000, spd=2, kt=220, crs=302, nm10=187),
               dict(leg, name="BRAVI", flags=8 + 1024, lat_e5=5305000, lon_e5=-565000, crs=302, turn=ord("L")),
               dict(leg, name="28L", via="I28L", sec=3, flags=4 + 256, lat_e5=5342000, lon_e5=-624000, alt=1,
                    alt1=250, crs=280, nm10=301)]))
    sbx_fx("fms-line", "The line of that plan.", "FMS_LINE", dict(
           session="AAL365", fms=12, points=[
               dict(lat_e5=5300000, lon_e5=-550000), dict(lat_e5=5304100, lon_e5=-562300),
               dict(lat_e5=5305600, lon_e5=-565800), dict(lat_e5=5342000, lon_e5=-624000)]))
    sbx_fx("airport-primary", "The primary airport of a session, from the library.", "AIRPORT", dict(
           icao="EIDW", name="Dublin", lat_e7=534213000, lon_e7=-62701000, field_ft=242, var10=-15, state=2, primary=1, worked=1,
           source=1, file="EIDW", gen=1, aircraft=9, inbound=2, waiting=1, wind="270/15G25", wind_from=2, report_min=17,
           winds=[dict(ft=3000, dir=280, kt=25, hand=0), dict(ft=30000, dir=290, kt=90, hand=1)],
           runways="28L 28R 34", runway_from=2))
    sbx_fx("airport-second", "A made-up one below sea level that runs by itself, from the server's airport data.", "AIRPORT", dict(
           icao="XXDB", name="Bravo Field", lat_e7=530000000, lon_e7=-55000000, field_ft=-11, var10=125, state=2, primary=0, worked=0,
           source=2, file="", gen=300, aircraft=3, inbound=0, waiting=0, wind="", wind_from=0, report_min=-1,
           winds=[dict(ft=3000, dir=0, kt=0, hand=0)], runways="09", runway_from=4))
    sbx_fx("airport-coming", "Its layout is on its way.", "AIRPORT", dict(
           icao="XXDC", name="", lat_e7=0, lon_e7=0, field_ft=0, var10=0, state=1, primary=0, worked=1, source=0, file="", gen=0,
           aircraft=0, inbound=1, waiting=0, wind="", wind_from=0, report_min=-1, winds=[],
           runways="", runway_from=0))
    sbx_fx("airport-nobody", "Nobody has it.", "AIRPORT", dict(
           icao="XXDC", name="", lat_e7=0, lon_e7=0, field_ft=0, var10=0, state=3, primary=0, worked=0, source=0, file="", gen=0,
           aircraft=0, inbound=1, waiting=0, wind="", wind_from=0, report_min=-1, winds=[],
           runways="", runway_from=0))
    sbx_fx("airport-gone", "Nobody has needed it for a while.", "AIRPORT_GONE", dict(icao="XXDB"))
    sbx_fx("source-off", "A server that has only the airports of its library.", "SOURCE", dict(state=1, percent=0, places=0))
    sbx_fx("source-coming", "The others are on their way.", "SOURCE", dict(state=2, percent=42, places=0))
    sbx_fx("source-ready", "And there.", "SOURCE", dict(state=3, percent=0, places=1))
    sbx_fx("found", "Command 12 was `find bravo`: two made-up airports.", "FOUND", dict(id=12, coming=0, airports=[
           dict(icao="XXDB", name="Bravo Field", lat_e7=530000000, lon_e7=-55000000, library=1),
           dict(icao="XB12", name="Bravo Sand Strip", lat_e7=-1, lon_e7=1799999999, library=0)]))
    sbx_fx("found-none", "None so far.", "FOUND", dict(id=300, coming=1, airports=[]))
    by = {n: b for n, b, _ in SBX_FIXTURES}
    fx("SWEATBOX_STATE", "sweatbox-state-off", "One record: the sweatbox is off, and the server's options say so.",
       dict(body=by["server-off"]))
    fx("SWEATBOX_STATE", "sweatbox-state-joined", "Joined session 1: which one, forget the others, its aircraft.",
       dict(body=by["session-dublin"] + by["current"] + by["reset"] + by["aircraft-holding"] + by["aircraft-pattern"]))
    fx("SWEATBOX_STATE", "sweatbox-state-airports", "A session with two airports, to a client that sent `watch` with `airports`.",
       dict(body=by["session-two"] + by["current"] + by["airport-primary"] + by["airport-second"] + by["aircraft-elsewhere"]))


def sweatbox_text():
    out = ["# The records of SWEATBOX_STATE (docs/protocol-v2.md, \"Sweatbox records\"): name<TAB>hex<TAB>description.",
           "# Generated by tests/fixtures/v2/gen.py; do not edit."]
    out += ["%s\t%s\t%s" % (n, b.hex(), d) for n, b, d in SBX_FIXTURES]
    return "\n".join(out) + "\n"


def sweatbox_markdown():
    out = ["| Kind | Name | Purpose |", "|---|---|---|"]
    for r in SBX_RECORDS:
        out.append("| %d | [%s](#record-%d-%s) | %s |" % (r.num, r.name, r.num, r.name.lower(), md_escape(r.purpose)))
    out.append("")
    ex = {}
    for n, b, d in SBX_FIXTURES:
        ex.setdefault(b[0], (n, b, d))
    for r in SBX_RECORDS:
        out += ["#### Record %d %s" % (r.num, r.name), "", r.purpose, ""]
        if r.fields:
            out += ["| # | Field | Wire type | Meaning |", "|---|---|---|---|"]
            for i, f in enumerate(r.fields):
                out.append("| %d | `%s` | %s | %s |" % (i + 1, f.name, wire_type(f), md_escape(f.desc)))
                for g in f.sub or []:
                    out.append("| | `%s[].%s` | %s | %s |" % (f.name, g.name, wire_type(g), md_escape(g.desc)))
            out.append("")
        n, b, d = ex[r.num]
        out += ["Example (`sweatbox.tsv`, `%s`): %s" % (n, d), "", "```text"]
        out += ["hex " + h for h in hex_lines(b, 24)]
        out += ["```", ""]
    return "\n".join(out)


# ---------------------------------------------------------------------------
# output


def fsd_escape(s):
    out = []
    for ch in s:
        o = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif o < 0x20 or o >= 0x7F:
            out.append("\\x%02x" % o)
        else:
            out.append(ch)
    return "".join(out)


def fixture_bytes(m, f):
    return varint(m.num) + encode_fields(m.fields, f["values"])


def hex_lines(b, width=32):
    h = b.hex()
    return [" ".join(h[i:i + 2] for i in range(j, min(j + width * 2, len(h)), 2)) for j in range(0, len(h), width * 2)]


def fixture_text(m):
    lines = ["# %s (0x%02X), %s. Generated by tests/fixtures/v2/gen.py; do not edit." % (m.name, m.num, m.dir), ""]
    for f in m.fixtures:
        lines.append("name     " + f["name"])
        lines.append("desc     " + f["desc"])
        if f["self"]:
            lines.append("self     " + f["self"])
        if f["di"]:
            lines.append("di       " + f["di"])
        if f["dir"] != "none":
            lines.append("dir      " + f["dir"])
        if f["fsd"]:
            lines.append("fsd      " + f["fsd"])
        if f["fsd_out"]:
            lines.append("fsd-out  " + f["fsd_out"])
        for h in hex_lines(fixture_bytes(m, f)):
            lines.append("hex      " + h)
        lines.append("")
    return "\n".join(lines)


def md_escape(s):
    return s.replace("|", "\\|")


def annotate(m, f):
    """Field-by-field breakdown of one fixture: (hex, field, value) rows."""
    rows = [(varint(m.num).hex(" "), "type", "0x%02X %s" % (m.num, m.name))]
    for fd in m.fields:
        v = f["values"][fd.name]
        b = enc(fd.ftype, v, fd.sub)
        if fd.ftype.startswith("dest") and isinstance(v, tuple):
            shown = "FREQUENCY " + ", ".join("%d kHz" % k for k in v[1])
        elif fd.ftype.startswith("dest") and isinstance(v, str) and v in DEST_KINDS:
            shown = DEST_NAMES[DEST_KINDS[v]]
        elif fd.ftype.startswith("dest") or fd.ftype == "u64":
            shown = "session 0x%016x" % sid(v) + (" (%s)" % v if isinstance(v, str) else "")
            if fd.ftype.startswith("dest"):
                shown = "SESSION, " + shown
        elif isinstance(v, (str, bytes)):
            shown = "%d bytes: \"%s\"" % (len(as_bytes(v)), as_bytes(v).decode("utf-8"))
        else:
            shown = str(v)
        rows.append((b.hex(" "), fd.name, shown))
    return rows


def catalog_summary():
    out = ["| Type | Name | Direction | Purpose |", "|---|---|---|---|"]
    for m in CATALOG:
        out.append("| 0x%02X | [%s](#0x%02x-%s) | %s | %s |" % (
            m.num, m.name, m.num, m.name.lower(), m.dir, md_escape(m.purpose)))
    return "\n".join(out)


def catalog_markdown():
    out = []
    ex = BY_NAME["TEXT"].fixtures[2]
    assert ex["name"] == "text-radio-multi"
    out.append("### Worked example")
    out.append("")
    out.append("Fixture `%s` (`messages/18-text.txt`), `%s`, field by field:" % (ex["name"], ex["fsd"]))
    out.append("")
    out.append("| Bytes | Field | Value |")
    out.append("|---|---|---|")
    for h, name, shown in annotate(BY_NAME["TEXT"], ex):
        out.append("| `%s` | %s | %s |" % (h, name, md_escape(shown)))
    out.append("")
    out.append("### Summary")
    out.append("")
    out.append(catalog_summary())
    out.append("")
    for m in CATALOG:
        out.append("### 0x%02X %s" % (m.num, m.name))
        out.append("")
        out.append("%s Direction: %s." % (m.purpose, m.dir))
        out.append("")
        out.append("| # | Field | Wire type | Meaning |")
        out.append("|---|---|---|---|")
        for i, f in enumerate(m.fields):
            out.append("| %d | `%s` | %s | %s |" % (i + 1, f.name, wire_type(f), md_escape(f.desc)))
            for g in f.sub or []:
                out.append("| | `%s.%s` | %s | %s |" % (f.name, g.name, wire_type(g), md_escape(g.desc)))
        out.append("")
        if m.fsd:
            out.append("FSD: " + m.fsd)
            out.append("")
        if m.fixtures:
            ex = m.fixtures[0]
            out.append("Example (`%s`, fixture `%s`): %s" % (
                "messages/%02x-%s.txt" % (m.num, m.name.lower().replace("_", "-")), ex["name"], ex["desc"]))
            out.append("")
            out.append("```text")
            if ex["fsd"]:
                out.append("FSD " + ex["fsd"])
            if ex["fsd_out"]:
                out.append("out " + ex["fsd_out"])
            for h in hex_lines(fixture_bytes(m, ex), 24):
                out.append("hex " + h)
            out.append("```")
            out.append("")
        if m.notes:
            out.append(m.notes)
            out.append("")
    return "\n".join(out)


def main():
    check = "--check" in sys.argv
    build_fixtures()
    files = {}
    files[os.path.join(HERE, "sessions.txt")] = (
        "# callsign<TAB>session id (hex). Generated by gen.py; the test resolver uses it.\n" +
        "".join("%s\t%016x\n" % (cs, SESSIONS[cs]) for cs in CALLSIGNS))
    for m in CATALOG:
        assert m.fixtures, "no fixture for " + m.name
        fn = "%02x-%s.txt" % (m.num, m.name.lower().replace("_", "-"))
        files[os.path.join(HERE, "messages", fn)] = fixture_text(m)
    files[os.path.join(HERE, "sweatbox.tsv")] = sweatbox_text()
    if os.path.exists(DOC):
        doc = open(DOC, encoding="utf-8").read()
        for part, text in (("catalog", catalog_markdown()), ("sweatbox", sweatbox_markdown())):
            b, e = "<!-- %s:begin (generated by tests/fixtures/v2/gen.py) -->" % part, "<!-- %s:end -->" % part
            if b in doc and e in doc:
                pre, rest = doc.split(b, 1)
                _, post = rest.split(e, 1)
                doc = pre + b + "\n\n" + text + "\n" + e + post
        files[DOC] = doc
    changed = []
    for path, text in files.items():
        old = open(path, encoding="utf-8").read() if os.path.exists(path) else None
        if old != text:
            changed.append(path)
            if not check:
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as fp:
                    fp.write(text)
    for p in changed:
        print(("stale: " if check else "wrote: ") + os.path.relpath(p, ROOT))
    return 1 if (check and changed) else 0


if __name__ == "__main__":
    sys.exit(main())
