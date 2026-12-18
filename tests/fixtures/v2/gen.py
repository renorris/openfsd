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

CALLSIGNS = """N7938C N172SP SAN_GND JBU325 JBU1005 JBU617 ABC_SUP KSAN_ATIS TOR_CTR ACA365
SCT_S_APP ROU1887 PRM4211 SKW3272 SAN_APP LAX_35_CTR AAL152 SAN_TWR AAL123 SCT_APP DAL625
N505GS GTI8197 DAL1151 DLH478 GBOZI EWR_P_APP DAL2119 AAL365 DFW_GND AAL325 RN_OBS BAW123""".split()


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


DEST_KINDS = {"SERVER": 0, "*": 2, "*S": 3, "*A": 4, "*P": 5, "@49999": 7, "@94835": 8, "@94836": 9, "NAS": 10}
DEST_NAMES = ["SERVER", "SESSION", "ALL", "SUPERVISORS", "ALL_ATC", "ALL_PILOTS", "FREQUENCY",
              "ATC_CHAT", "ATC_NEARBY", "NEARBY", "NAS"]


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
        for item in v:
            if len(sub) == 1 and not isinstance(item, dict):
                item = {sub[0].name: item}
            out += encode_fields(sub, item)
        return out
    raise ValueError(ftype)


class Field:
    def __init__(self, name, ftype, desc, sub=None, appended=False):
        self.name, self.ftype, self.desc, self.sub = name, ftype, desc, sub
        self.appended = appended  # added after the message's first definition: optional on the wire


def default_of(f):
    return "" if f.ftype.split(":")[0] in ("str", "bytes") else 0


def encode_fields(fields, values):
    """Fields in order; appended fields only up to the last one not at its
    default (a value left out of `values` is the default)."""
    unknown = set(values) - {f.name for f in fields}
    assert not unknown, unknown
    last = 0
    for i, f in enumerate(fields):
        if not f.appended:
            assert f.name in values, f.name
            last = i + 1
        elif values.get(f.name, default_of(f)) != default_of(f):
            last = i + 1
    out = b""
    for f in fields[:last]:
        out += enc(f.ftype, values.get(f.name, default_of(f)), f.sub)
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


def A(name, ftype, desc):
    """A field appended to a message after its first definition."""
    return Field(name, ftype, desc, appended=True)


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
            S("host", K(1, 255), "Host name or address literal."),
            S("port", "u16", "UDP port, 1..65535."),
            S("key", "fix:32", "Static public key of the edge (pinned by the client)."),
        ]),
        S("sig", "bytes:0:64", "Empty, or an Ed25519 signature by the network key over the message bytes before this field."),
    ]),
    Msg(0x0B, "LABEL_SET", "both", "Change this session's label (C→S); the server echoes the accepted label (S→C).", [
        S("label", L, "New label."),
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
    Msg(0x18, "TEXT", "both", "Text: private, radio (frequencies), broadcast, ATC chat, wallop.", [
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient (any dest kind; NAS only here)."),
        S("text", T(0, 4096), "The message."),
    ], "`#TM`; dest NAS has no FSD form."),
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
    Msg(0x31, "VIS_CENTER", "C→S", "An additional visibility centre for multi-sector controllers.", [
        S("from", "u64", SID_FROM),
        S("index", "u8", "Centre index, 0..15."),
        S("lat_e7", "i32", "Latitude, degrees × 10^7 (±900000000)."),
        S("lon_e7", "i32", "Longitude, degrees × 10^7 (±1800000000)."),
    ], "`'`."),
    Msg(0x32, "SECTOR_CLAIM", "C→S", "Claim ATC authority for a sector.", [
        S("sector", K(1, 32), "Sector id (for example `EGLL_TWR`). Ids starting with `~` are the server's own (its facility automation's leases): a claim of one is denied."),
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
        S("op", "u8", "Operation (see ATC operations), 1..22; 19..22 only to sessions with capability `ATC_TRACKS`."),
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
    Msg(0x39, "TRACK", "S→C", "The shared ATC state of a target, as the server keeps it: owner, pending handoff, point-outs and the data controllers set. Sent to controllers with capability `ATC_TRACKS` when the target enters their view and after every change.", [
        S("target", "u64", "Aircraft."),
        S("revision", "vu", "Increases with every change (a receiver ignores a lower one than it has)."),
        S("writer", "u64", "Session whose change made this revision; 0 = the server."),
        S("flags", "flags8", "Bit 0 `GONE`: the target left (between servers only; clients see `HANDLE_UNBIND`). Bit 1 `SNAPSHOT`: sent because the target entered the receiver's view, not for a change (an adapter replays it; changes it renders from the `ATC_DATA` that made them)."),
        S("owner", "u64", "Controller tracking it; 0 = untracked."),
        S("owner_label", K(0, 16), "The owner's callsign, empty when untracked (for receivers that do not see the owner)."),
        S("handoff_to", "u64", "Controller a handoff is offered to; 0 = none."),
        S("temp_alt", "vu", "Temporary (cleared) altitude in feet, 0 = none."),
        S("final_alt", "vu", "Final (requested or assigned) altitude in feet, 0 = none."),
        S("beacon", "u16", "Assigned code as an octal value 0..4095 (07777), 65535 = none."),
        S("voice", K(0, 8), "Voice type (`v`, `r`, `t`), empty = unknown."),
        S("scratchpad", T(0, 64), "Scratchpad."),
        S("scratchpad2", T(0, 64), "Second scratchpad."),
        S("global_data", T(0, 256), "Global data (`GD`)."),
        S("pointouts", "list:0:8", "Point-outs:", [
            S("from", "u64", "Controller that pointed it out."),
            S("to", "u64", "Controller it was pointed out to."),
            S("status", "u8", "1 pending, 2 accepted, 3 rejected."),
        ]),
        A("beacon_by", "u64", "Session that set the assigned code (its `BEACON`, or the requester of a `CODE_REQUEST`); 0 = none or unknown."),
    ], "", "The server builds a track from every controller's `HANDOFF`, `POINTOUT`, `ATC_DATA` and "
       "`CODE_REQUEST`, v2 and plaintext FSD alike; see [Shared tracks](#shared-tracks)."),
    Msg(0x3A, "CODE_REQUEST", "C→S", "Ask the server for a free transponder code for a target, from the controller's code banks.", [
        S("req_id", "vu", "Chosen by the client, echoed in the result."),
        S("target", "u64", "Aircraft the code is for."),
        S("ranges", "list:1:8", "Code banks to choose from, in order of preference:", [
            S("first", "u16", "First code, octal value 0..4095."),
            S("last", "u16", "Last code (inclusive), not below `first`."),
        ]),
    ], "", "The server picks the first code, in the order given, that no target's track and no aircraft's "
       "transponder uses, records it as the target's assigned code (as an `ATC_DATA` `BEACON` from the "
       "requester, which controllers in view and plaintext clients see) and answers `CODE_RESULT`."),
    Msg(0x3B, "CODE_RESULT", "S→C", "Answer to CODE_REQUEST.", [
        S("req_id", "vu", "The request's."),
        S("target", "u64", "The request's."),
        S("code", "u16", "The code assigned, octal value 0..4095, or 65535 when none was free."),
    ]),
    Msg(0x3C, "FACILITY_DATA", "both", "A shared facility record: state the controllers of one facility share (surface track annotations, temporary data, strip bays, clearances) that the server keeps and relays without reading it. Clients write it; the server sends it to every session subscribed to the facility.", [
        S("facility", K(1, 32), "Facility id (an airport, a terminal facility, a centre)."),
        S("kind", "u8", "Record kind, 1..255, chosen by the clients that use it (opaque to the server, but for the kinds its facility automation writes: see [Shared facility data](#shared-facility-data))."),
        S("key", K(0, 64), "Record key within the facility and kind."),
        S("revision", "vu", "The server's: increases with every change. Clients send 0."),
        S("writer", "u64", "Session whose change made this revision; 0 = the server. Clients send 0."),
        S("subject", "u64", "A session the record is about; the record ends when that session leaves for good. 0 = none."),
        S("flags", "flags8", "Bit 0 `DELETE`: the record is gone (value empty). Bit 1 `SNAPSHOT`: sent because the receiver subscribed, not for a change."),
        S("value", "bytes:0:6144", "The record, opaque to the server."),
    ], "", "Needs capability `FACILITY_DATA`. The server takes a record from a controller (at most 10 a second, "
       "bursts of 100), gives it the next revision and the writer's session, keeps it (last writer wins) "
       "and sends it to every session subscribed to its facility, the writer included. A `DELETE` removes "
       "it. See [Shared facility data](#shared-facility-data)."),
    Msg(0x3D, "FACILITY_SUBSCRIBE", "C→S", "Choose the facilities whose records this session receives.", [
        S("facilities", "list:0:16", "Facility ids (the whole set; an empty list ends every subscription):", [
            S("facility", K(1, 32), "Facility id."),
        ]),
    ], "", "The server answers with every record of each facility newly in the set (flag `SNAPSHOT`), then "
       "sends their changes as they happen."),
    Msg(0x3E, "FILE_REQUEST", "C→S", "Ask for part of one of the server's facility data files, by its content hash.", [
        S("req_id", "vu", "Chosen by the client, echoed in every `FILE_DATA` of the answer."),
        S("hash", "fix:32", "SHA-256 of the file; all zero: the manifest (every file's hash, size and path)."),
        S("offset", "vu64", "First byte wanted."),
        S("length", "vu", "Bytes wanted from `offset`, 1..262144 (fewer come at the end of the file)."),
    ], "", "Needs capability `FACILITY_FILES`, and is accepted before `LOGIN` too (a client fetches the "
       "data it needs to start). The server answers with `FILE_DATA` chunks covering the range in order. "
       "See [Facility data files](#facility-data-files)."),
    Msg(0x3F, "FILE_DATA", "S→C", "Part of a facility data file.", [
        S("req_id", "vu", "The request's."),
        S("hash", "fix:32", "The file's SHA-256 (for a manifest request, the manifest's own)."),
        S("size", "vu64", "Size of the whole file."),
        S("offset", "vu64", "Where `data` starts."),
        S("flags", "flags8", "Bit 0 `NOT_FOUND`: no file has that hash now (the data changed; fetch the manifest again); `data` empty."),
        S("data", "bytes:0:6144", "The bytes."),
    ]),
    Msg(0x40, "FLIGHT_PLAN", "both", "File, amend, or deliver a flight plan. The server stores it against the subject's account and label, and attaches it again (filed anew to controllers) when that account comes online with that label within the relink window.", [
        S("op", "u8", "1 file, 2 amend, 3 result (the server delivering a plan: query answer or relay), 4 withdrawn (the plan ended; to sessions with capability `NAS` only)."),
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
        A("label", K(0, 10), "The subject's callsign, empty if not given. The server fills it in every delivery; a controller amending by callsign sends subject 0 and the callsign here."),
    ], "`$FP` (file / result) and `$AM` (amend). Plan fields stay text so every FSD value survives; op 4 has no FSD form.",
       """Server behavior: an amendment (op 2) with subject 0 names its aircraft by `label`. A pilot online
with that callsign gets the amendment; otherwise the server keeps the plan for the callsign under a
subject id of its own and delivers it to every controller as op 3 to ALL_ATC (with the label), the
sender included, so it learns the id. Controllers amend it by that id or the callsign. When a pilot
connects with the callsign the plan becomes the pilot's (filed anew, op 1) and the kept plan ends with
op 4 for its id; one nobody claims ends the same way after the relink window. Sessions with capability
`NAS` also get op 4 when a pilot has left for good (its plan is no longer anyone's). Plaintext
controllers see kept plans as `$AM` to the callsign, and their own `$AM` to a callsign nobody online
uses makes or changes a kept plan."""),
    Msg(0x41, "FLIGHT_PLAN_QUERY", "C→S", "Ask the server for a session's flight plan.", [
        S("from", "u64", SID_FROM),
        S("subject", "u64", "Aircraft; 0 (from a controller or observer with capability `NAS`): every plan on the network."),
    ], "`$CQ … SERVER:FP:<callsign>`. Answer: FLIGHT_PLAN op 3, or ERROR 8 with the subject. Subject 0: one op 3 per plan the servers keep (their pilots', and plans kept for aircraft not connected); no FSD form."),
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
    Msg(0x56, "RENDEZVOUS", "both", "Candidate addresses: a client reports its local ones (ticket 0), the server sends each peer the other's.", [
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
    Msg(0x7F, "TUNNEL", "both", "Legacy tunnel: an FSD line the catalog does not model, carried verbatim.", [
        S("flags", "flags8", "Bit 0 header mode (from/to taken out of the line), bit 1 the line had fields after `to`."),
        S("from", "u64", SID_FROM),
        S("to", "dest", "Recipient; SERVER in raw mode."),
        S("tag", K(0, 3), "FSD prefix (`#PC`, `$PI`, ...); empty in raw mode."),
        S("body", "str:LINE:0:4096", "Header mode: the line after `<to>:`; raw mode: the whole line. Opaque bytes, no CR, LF or NUL."),
    ], "Any line not modelled, or modelled but not reproduced byte for byte."),
]
BY_NAME = {m.name: m for m in CATALOG}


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
PLAN_AAL152 = dict(rules="I", aircraft="H/B772/L", tas="487", dep="KLAX", dep_time="250", act_dep_time="250",
                   alt="35000", dest="KDFW", hrs_enroute="2", min_enroute="40", hrs_fuel="4", min_fuel="5",
                   alternate="KOKC",
                   remarks="PBN/A1B1D1S2T1 DOF/250111 REG/N755SB EET/KZAB0032 KZFW0138 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/",
                   route="DOTSS2 CNERY BLH J169 TFD J50 SSO J4 INK GEEKY BOOVE7")
PLAN_FSD = ("I:H/B772/L:487:KLAX:250:250:35000:KDFW:2:40:4:5:KOKC:PBN/A1B1D1S2T1 DOF/250111 REG/N755SB "
            "EET/KZAB0032 KZFW0138 OPR/AAL PER/D RMK/TCAS SIMBRIEF /V/:DOTSS2 CNERY BLH J169 TFD J50 SSO J4 INK GEEKY BOOVE7")
ACC_FULL = ('{"config":{"is_full_data":true,"lights":{"strobe_on":false,"landing_on":false,"taxi_on":false,'
            '"beacon_on":false,"nav_on":false,"logo_on":false},"engines":{"1":{"on":false,"is_reversing":false},'
            '"2":{"on":false,"is_reversing":false}},"gear_down":true,"flaps_pct":0,"spoilers_out":false,'
            '"on_ground":true,"static_cg_height":10.4399995803833}}')
METAR_KSAN = "KSAN 092351Z 30003KT 10SM CLR 18/05 A3008 RMK AO2 SLP185 T01830050 10211 20172 55001 $"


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
    fx("CLIENT_INFO", "client-ident-position", "A controller whose active position is shared with the server.",
       dict(version=1, client_id=0, name="openfsd", ver_major=2, ver_minor=1, cid=1000001,
            machine_id="", sim="", caps=0x1700))
    fx("LOGIN", "add-pilot-token", "`#AP` from the docs, with a JWT: auth 2.",
       dict(role=1, cid=100000, auth=2, secret=JWT, label="N7938C", real_name="John Doe", rating=1, sim_type=2,
            fsd_rev=101),
       fsd="#APN7938C:SERVER:100000:%s:1:101:2:John Doe" % JWT)
    fx("LOGIN", "add-atc-token", "`#AA` from the docs.",
       dict(role=2, cid=100000, auth=2, secret=JWT, label="RN_OBS", real_name="John Doe", rating=2, sim_type=0,
            fsd_rev=100),
       fsd="#AARN_OBS:SERVER:John Doe:100000:%s:2:100" % JWT)
    fx("LOGIN", "add-pilot-password", "A password login (not a JWT): auth 1.",
       dict(role=1, cid=1000001, auth=1, secret="hunter2", label="N172SP", real_name="Jane Roe KSFO", rating=1,
            sim_type=6, fsd_rev=101),
       fsd="#APN172SP:SERVER:1000001:hunter2:1:101:6:Jane Roe KSFO")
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
       dict(**{"from": "SAN_TWR"}, role=2, cid=1555555, reason=""), fsd="#DASAN_TWR:1555555", self="SAN_TWR")
    fx("LOGOFF", "delete-pilot-vrc", "VRC sends `SERVER` where the CID belongs: normalized to CID 0.",
       dict(**{"from": "N7938C"}, role=1, cid=0, reason=""), fsd="#DPN7938C:SERVER", fsd_out="#DPN7938C:0",
       self="N7938C")
    fx("SERVER_NOTICE", "motd", "One MOTD line.",
       dict(kind=1, text="Welcome to openfsd"), fsd="#TMserver:N7938C:Welcome to openfsd", direction="to-fsd",
       self="N7938C")
    fx("ERROR", "error-no-flight-plan", "`$ER 008` with the callsign as subject.",
       dict(code=8, flags=0, ref_type=0, subject="JBU325", param="", message="No flightplan"),
       fsd="$ERserver:SAN_GND:008:JBU325:No flightplan", self="SAN_GND")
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
    fx("LABEL_SET", "label-set", "Change label in flight.", dict(label="BAW123"))
    fx("HANDLE_BIND", "bind-pilot", "A pilot enters view; the adapter shows it as `#AP`.",
       dict(handle=5, session="N7938C", kind=1, flags=0, label="N7938C", cid=100000, rating=1, sim_type=2,
            aircraft="C172", real_name="John Doe"),
       fsd="#APN7938C:SERVER:100000::1:101:2:John Doe", direction="to-fsd")
    fx("HANDLE_BIND", "bind-atc", "A verified controller with a 2-byte handle.",
       dict(handle=300, session="SAN_TWR", kind=2, flags=1, label="SAN_TWR", cid=1555555, rating=3, sim_type=0,
            aircraft="", real_name="Jane Roe"),
       fsd="#AASAN_TWR:SERVER:Jane Roe:1555555::3:100", direction="to-fsd")
    fx("HANDLE_UNBIND", "unbind-pilot", "The pilot logged off.",
       dict(handle=5, session="N7938C", reason=2, kind=1, cid=100000), fsd="#DPN7938C:100000", direction="to-fsd")
    fx("LABEL_SEARCH", "label-search", "Who is BAW123?", dict(query_id=1, label="BAW123", max=8))
    fx("LABEL_RESULT", "label-result", "Two sessions share the label; the nearer one first.",
       dict(query_id=1, candidates=[dict(session=0x0001C0FFEE000001, kind=1, distance_dnm=12, label="BAW123"),
                                    dict(session=0x0003C0FFEE000002, kind=1, distance_dnm=4310, label="BAW123")]))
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
       dict(**{"from": "SAN_GND"}, to="@49999", text="Yo SAN_TWR, you got any coffee up there?"),
       fsd="#TMSAN_GND:@49999:Yo SAN_TWR, you got any coffee up there?", self="SAN_GND")
    fx("TEXT", "text-wallop", "Wallop to supervisors (`*S`).",
       dict(**{"from": "SAN_TWR"}, to="*S", text="N7938C just crashed on the runway and he isn't disconnecting."),
       fsd="#TMSAN_TWR:*S:N7938C just crashed on the runway and he isn't disconnecting.", self="SAN_TWR")
    fx("TEXT", "text-nas", "A supervisor's broadcast to every NAS-family client (dest NAS, native only).",
       dict(**{"from": "ABC_SUP"}, to="NAS", text="Event staffing starts at 1900Z"), direction="no-fsd", self="ABC_SUP")
    fx("TEXT", "text-broadcast", "Supervisor broadcast (`*`).",
       dict(**{"from": "ABC_SUP"}, to="*", text="Server restart in 10 minutes"),
       fsd="#TMABC_SUP:*:Server restart in 10 minutes", self="ABC_SUP")
    fx("TEXT", "text-server", "Text from the server (session 0).",
       dict(**{"from": 0}, to="N7938C", text="Welcome"), fsd="#TMserver:N7938C:Welcome", self="N7938C")
    fx("TEXT", "text-latin1", "Latin-1 in FSD becomes UTF-8 in v2 (0xE9 -> C3 A9) and back.",
       dict(**{"from": "N7938C"}, to="N172SP", text="Café"), fsd="#TMN7938C:N172SP:Caf\\xe9", self="N7938C")
    fx("QUERY", "cq-atc", "Is SAN_GND a valid controller? (to SERVER; target taken out of the args).",
       dict(**{"from": "SAN_GND"}, to="SERVER", kind=1, name="", target="SAN_GND", args=[]),
       fsd="$CQSAN_GND:SERVER:ATC:SAN_GND", self="SAN_GND")
    fx("QUERY", "cq-version", "Which client does SAN_TWR use? Asked of the server (native only).",
       dict(**{"from": "SAN_APP"}, to="SERVER", kind=15, name="", target="SAN_TWR", args=[]),
       direction="no-fsd", self="SAN_APP")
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
       dict(**{"from": "JBU325"}, to="KSAN_ATIS", kind=6, name="", target=0, args=[]),
       fsd="$CQJBU325:KSAN_ATIS:ATIS", self="JBU325")
    fx("QUERY", "cq-ip", "Public IP query to the server.",
       dict(**{"from": "JBU325"}, to="SERVER", kind=7, name="", target=0, args=[]),
       fsd="$CQJBU325:SERVER:IP", self="JBU325")
    fx("QUERY", "cq-inf", "INF request from the server.",
       dict(**{"from": 0}, to="JBU325", kind=8, name="", target=0, args=[]),
       fsd="$CQSERVER:JBU325:INF", self="JBU325")
    fx("QUERY", "cq-ipc-not-octal", "The docs' IPC example has a non-octal code, so it stays a generic query.",
       dict(**{"from": "TOR_CTR"}, to="ACA365", kind=10, name="", target=0, args=["W", "852", "4378"]),
       fsd="$CQTOR_CTR:ACA365:IPC:W:852:4378", self="TOR_CTR")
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
       dict(**{"from": "KSAN_ATIS"}, to="@94835", kind=12, name="", target=0, args=["B"]),
       fsd="$CQKSAN_ATIS:@94835:NEWINFO:B", self="KSAN_ATIS")
    fx("QUERY", "cq-newatis", "New ATIS with wind and pressure.",
       dict(**{"from": "KSAN_ATIS"}, to="@94835", kind=13, name="", target=0, args=["ATIS B", "220 at 12 - 29.92"]),
       fsd="$CQKSAN_ATIS:@94835:NEWATIS:ATIS B:220 at 12 - 29.92", self="KSAN_ATIS")
    fx("QUERY", "cq-other", "An unknown query type travels by name.",
       dict(**{"from": "JBU325"}, to="JBU1005", kind=0, name="XYZ", target=0, args=["a", "b"]),
       fsd="$CQJBU325:JBU1005:XYZ:a:b", self="JBU325")
    fx("REPLY", "cr-atc", "Server: SAN_GND is a valid controller (target at arg 1).",
       dict(**{"from": 0}, to="SAN_GND", kind=1, name="", target="SAN_GND", args=["Y"]),
       fsd="$CRSERVER:SAN_GND:ATC:Y:SAN_GND", self="SAN_GND")
    fx("REPLY", "cr-version", "The server's answer: SAN_TWR uses openfsd-client 1.4 (native only).",
       dict(**{"from": 0}, to="SAN_APP", kind=15, name="", target="SAN_TWR", args=["openfsd-client", "1.4"]),
       direction="no-fsd", self="SAN_APP")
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
       dict(**{"from": "KSAN_ATIS"}, to="JBU325", part=1, value="D"),
       fsd="$CRKSAN_ATIS:JBU325:ATIS:A:D", self="KSAN_ATIS")
    fx("ATIS", "atis-text", "An ATIS text line (colons survive).",
       dict(**{"from": "KSAN_ATIS"}, to="JBU325", part=2, value="(THREE ZERO ZERO NINER). TIME: 1200Z"),
       fsd="$CRKSAN_ATIS:JBU325:ATIS:T:(THREE ZERO ZERO NINER). TIME: 1200Z", self="KSAN_ATIS")
    fx("ATIS", "atis-logoff", "Planned logoff time.",
       dict(**{"from": "KSAN_ATIS"}, to="JBU325", part=3, value="0900z"),
       fsd="$CRKSAN_ATIS:JBU325:ATIS:Z:0900z", self="KSAN_ATIS")
    fx("ATIS", "atis-voice", "Voice server.",
       dict(**{"from": "KSAN_ATIS"}, to="JBU325", part=4, value="123.123.123.123"),
       fsd="$CRKSAN_ATIS:JBU325:ATIS:V:123.123.123.123", self="KSAN_ATIS")
    fx("ATIS", "atis-end", "End marker with the count.",
       dict(**{"from": "KSAN_ATIS"}, to="JBU325", part=5, value="5"),
       fsd="$CRKSAN_ATIS:JBU325:ATIS:E:5", self="KSAN_ATIS")
    fx("ATC_CONFIG", "atc-config", "What `%EWR_P_APP:28550:5:150:...` implies.",
       dict(**{"from": "EWR_P_APP"}, facility=5, range_nm=150, freqs=[128550]))
    fx("VIS_CENTER", "vis-center", "Secondary visibility centre 1.",
       dict(**{"from": "SAN_APP"}, index=1, lat_e7=327335700, lon_e7=-1171896600),
       fsd="'SAN_APP:1:32.7335700:-117.1896600", self="SAN_APP")
    fx("SECTOR_CLAIM", "sector-claim", "Claim EGLL tower on 118.505.",
       dict(sector="EGLL_TWR", facility=4, freq_khz=118505))
    fx("SECTOR_RELEASE", "sector-release", "Release it.", dict(sector="EGLL_TWR"))
    fx("SECTOR_RESULT", "sector-granted", "Granted in term 42.",
       dict(sector="EGLL_TWR", result=1, term=42, owner=0, message=""))
    fx("SECTOR_RESULT", "sector-denied", "Denied: someone owns it.",
       dict(sector="EGLL_TWR", result=2, term=42, owner="SAN_TWR", message="Sector already staffed"))
    fx("HANDOFF", "ho-request", "`$HO` from the docs.",
       dict(op=1, **{"from": "SAN_APP"}, to="LAX_35_CTR", target="ROU1887"),
       fsd="$HOSAN_APP:LAX_35_CTR:ROU1887", self="SAN_APP")
    fx("HANDOFF", "ho-accept", "`$HA`.",
       dict(op=2, **{"from": "LAX_35_CTR"}, to="SAN_APP", target="ROU1887"),
       fsd="$HALAX_35_CTR:SAN_APP:ROU1887", self="LAX_35_CTR")
    fx("HANDOFF", "ho-cancel", "`#PC CCP HC` (cancel).",
       dict(op=4, **{"from": "SAN_APP"}, to="LAX_35_CTR", target="ROU1887"),
       fsd="#PCSAN_APP:LAX_35_CTR:CCP:HC:ROU1887", self="SAN_APP")
    fx("HANDOFF", "ho-refuse", "Refuse has no FSD form of its own: it renders as `HC` too.",
       dict(op=3, **{"from": "LAX_35_CTR"}, to="SAN_APP", target="ROU1887"),
       fsd="#PCLAX_35_CTR:SAN_APP:CCP:HC:ROU1887", direction="to-fsd", self="LAX_35_CTR")
    fx("POINTOUT", "pointout", "`#PC CCP PT`.",
       dict(**{"from": "SAN_APP"}, to="LAX_35_CTR", target="ROU1887"),
       fsd="#PCSAN_APP:LAX_35_CTR:CCP:PT:ROU1887", self="SAN_APP")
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
        frm = "SCT_S_APP" if form == "$CQ" else "SCT_APP"
        tail = "".join(":" + a for a in args)
        line = ("%s%s:@94835:%s%s:%s%s" % (form, frm, "CCP:" if form == "#PC" else "", fsdname, target, tail))
        fx("ATC_DATA", name, "`%s` `%s`." % (form, fsdname),
           dict(**{"from": frm}, to="@94835", op=op, flags=1 if form == "#PC" else 0, target=target, args=args),
           fsd=line, self=frm)
    fx("ATC_DATA", "pc-dp", "Push to departure list (to one controller).",
       dict(**{"from": "SAN_TWR"}, to="SAN_APP", op=13, flags=1, target="ROU1887", args=[]),
       fsd="#PCSAN_TWR:SAN_APP:CCP:DP:ROU1887", self="SAN_TWR")
    fx("ATC_DATA", "pc-st", "Flight strip push with a format and annotations.",
       dict(**{"from": "SAN_TWR"}, to="SAN_APP", op=14, flags=1, target="ROU1887", args=["1", "RWY 27", "HDG 270"]),
       fsd="#PCSAN_TWR:SAN_APP:CCP:ST:ROU1887:1:RWY 27:HDG 270", self="SAN_TWR")
    for name, op, fsdname, args in (("cq-by", 15, "BY", []), ("cq-hi", 16, "HI", []),
                                    ("cq-hlp", 17, "HLP", ["Heeeelp meeee!!!"]),
                                    ("cq-nohlp", 18, "NOHLP", ["Never mind: I'm good."])):
        fx("ATC_DATA", name, "`$CQ %s` (no target)." % fsdname,
           dict(**{"from": "TOR_CTR"}, to="@94835", op=op, flags=0, target=0, args=args),
           fsd="$CQTOR_CTR:@94835:%s%s" % (fsdname, "".join(":" + a for a in args)), self="TOR_CTR")
    fx("SQUAWK_ASSIGN", "ipc", "Force squawk 4372.",
       dict(**{"from": "TOR_CTR"}, to="ACA365", code=0o4372, flags=1),
       fsd="$CQTOR_CTR:ACA365:IPC:W:852:4372", self="TOR_CTR")
    fx("ATC_DATA", "scratchpad2", "Second scratchpad (native only).",
       dict(**{"from": "SAN_APP"}, to="@94835", op=19, flags=0, target="ROU1887", args=["RNV"]),
       direction="no-fsd", self="SAN_APP")
    fx("ATC_DATA", "po-accept", "Accept a point-out, to the controller that made it (native only).",
       dict(**{"from": "LAX_35_CTR"}, to="SAN_APP", op=20, flags=0, target="ROU1887", args=[]),
       direction="no-fsd", self="LAX_35_CTR")
    fx("TRACK", "track", "SAN_APP tracks ROU1887, offers it to LAX_35_CTR and has pointed it out to SAN_TWR.",
       dict(target="ROU1887", revision=7, writer="SAN_APP", flags=0, owner="SAN_APP", owner_label="SAN_APP",
            handoff_to="LAX_35_CTR", temp_alt=11000, final_alt=35000, beacon=0o4601, voice="v",
            scratchpad="SFR", scratchpad2="", global_data="",
            pointouts=[{"from": "SAN_APP", "to": "SAN_TWR", "status": 1}]))
    fx("TRACK", "track-snapshot", "The same track, sent as ROU1887 enters a controller's view.",
       dict(target="ROU1887", revision=7, writer="SAN_APP", flags=2, owner="SAN_APP", owner_label="SAN_APP",
            handoff_to="LAX_35_CTR", temp_alt=11000, final_alt=35000, beacon=0o4601, voice="v",
            scratchpad="SFR", scratchpad2="", global_data="",
            pointouts=[{"from": "SAN_APP", "to": "SAN_TWR", "status": 1}]))
    fx("TRACK", "track-gone", "The target left (between servers).",
       dict(target="ROU1887", revision=8, writer=0, flags=1, owner=0, owner_label="", handoff_to=0, temp_alt=0,
            final_alt=0, beacon=0xFFFF, voice="", scratchpad="", scratchpad2="", global_data="", pointouts=[]))
    fx("TRACK", "track-beacon-by", "SAN_APP assigned ROU1887 its code (appended field `beacon_by`).",
       dict(target="ROU1887", revision=9, writer="SAN_APP", flags=0, owner="SAN_APP", owner_label="SAN_APP",
            handoff_to=0, temp_alt=0, final_alt=35000, beacon=0o4602, voice="v", scratchpad="", scratchpad2="",
            global_data="", pointouts=[], beacon_by="SAN_APP"))
    fx("CODE_REQUEST", "code-request", "A code for ROU1887 from 4601-4677, else 0301-0377.",
       dict(req_id=1, target="ROU1887", ranges=[{"first": 0o4601, "last": 0o4677},
                                                 {"first": 0o0301, "last": 0o0377}]))
    fx("CODE_RESULT", "code-result", "4602 (4601 was taken).", dict(req_id=1, target="ROU1887", code=0o4602))
    fx("FACILITY_DATA", "facdata-write", "SAN_TWR writes a record about ROU1887 for KSAN (the client's form).",
       dict(facility="KSAN", kind=1, key="0x1887", revision=0, writer=0, subject="ROU1887", flags=0,
            value=bytes.fromhex("9301a3534652c2")))
    fx("FACILITY_DATA", "facdata", "The same record as the server sends it to subscribers.",
       dict(facility="KSAN", kind=1, key="0x1887", revision=3, writer="SAN_TWR", subject="ROU1887", flags=0,
            value=bytes.fromhex("9301a3534652c2")))
    fx("FACILITY_DATA", "facdata-snapshot", "The record, sent as SAN_APP subscribes to KSAN.",
       dict(facility="KSAN", kind=1, key="0x1887", revision=3, writer="SAN_TWR", subject="ROU1887", flags=2,
            value=bytes.fromhex("9301a3534652c2")))
    fx("FACILITY_DATA", "facdata-delete", "The record is deleted.",
       dict(facility="KSAN", kind=1, key="0x1887", revision=4, writer="SAN_TWR", subject="ROU1887", flags=1,
            value=b""))
    fx("FACILITY_DATA", "facdata-transfer", "SAN_TWR adds ROU1887 to the receiving centre's flight plans.",
       dict(facility="ZAB", kind=21, key="ROU1887", revision=1, writer="SAN_TWR", subject="ROU1887", flags=0,
            value=("%016x" % SESSIONS["ROU1887"]).encode("ascii")))
    fx("FACILITY_DATA", "facdata-level", "ROU1887 reached its assignment of 35000 feet.",
       dict(facility="ZLA", kind=19, key="%016x" % SESSIONS["ROU1887"], revision=1, writer=0,
            subject="ROU1887", flags=0, value=b"\xcd" + struct.pack(">H", 35000)))
    fx("FACILITY_DATA", "facdata-departures", "SAN_TWR selects WEST at SAN with a temporary frequency.",
       dict(facility="ZLA", kind=18, key="SAN", revision=1, writer="SAN_TWR", subject=0, flags=0,
            value=b"\x92\xa4WEST\xa6125.50"))
    fx("FACILITY_SUBSCRIBE", "facsub", "Records of KSAN and ZLA.", dict(facilities=["KSAN", "ZLA"]))
    fx("FILE_REQUEST", "file-request-manifest", "The manifest, first 64 KiB.",
       dict(req_id=1, hash=bytes(32), offset=0, length=65536))
    fx("FILE_REQUEST", "file-request", "Bytes 6144.. of a file (content hash of the text `ZLA`).",
       dict(req_id=2, hash=hashlib.sha256(b"ZLA").digest(), offset=6144, length=12288))
    fx("FILE_DATA", "file-data", "The last 3 bytes of a 6147-byte file.",
       dict(req_id=2, hash=hashlib.sha256(b"ZLA").digest(), size=6147, offset=6144, flags=0, data=b"ZLA"))
    fx("FILE_DATA", "file-data-not-found", "No file has that hash any more.",
       dict(req_id=2, hash=hashlib.sha256(b"ZLA").digest(), size=0, offset=0, flags=1, data=b""))
    fx("FLIGHT_PLAN", "fp-file", "A pilot files (to SERVER): op 1.",
       dict(op=1, **{"from": "AAL152"}, to="SERVER", subject="AAL152", revision=0, **PLAN_AAL152),
       fsd="$FPAAL152:SERVER:" + PLAN_FSD, self="AAL152")
    fx("FLIGHT_PLAN", "fp-result", "Delivered to a controller (docs example): op 3.",
       dict(op=3, **{"from": "AAL152"}, to="SAN_TWR", subject="AAL152", revision=0, **PLAN_AAL152),
       fsd="$FPAAL152:SAN_TWR:" + PLAN_FSD, self="SAN_TWR")
    fx("FLIGHT_PLAN", "fp-relay-atc", "Relayed to all ATC (`*A`), revision 3 (revisions have no FSD form).",
       dict(op=3, **{"from": "AAL152"}, to="*A", subject="AAL152", revision=3, **PLAN_AAL152),
       fsd="$FPAAL152:*A:" + PLAN_FSD, direction="to-fsd", self="SAN_TWR")
    fx("FLIGHT_PLAN", "fp-amend", "A controller amends AAL123's plan.",
       dict(op=2, **{"from": "SAN_TWR"}, to="SERVER", subject="AAL123", revision=0,
            **plan(aircraft="H/B737/L", tas="420", dep_time="230", act_dep_time="240", dest="KORD",
                   hrs_enroute="3", min_enroute="15", hrs_fuel="3", min_fuel="30", alternate="KDEN",
                   remarks="RMK/TCAS SIMBRIEF /V/", route="DOTSS2 CNERY J169 TFD J50 SSO INK GEEKY BOOVE7")),
       fsd="$AMSAN_TWR:SERVER:AAL123:I:H/B737/L:420:KLAX:230:240:35000:KORD:3:15:3:30:KDEN:"
           "RMK/TCAS SIMBRIEF /V/:DOTSS2 CNERY J169 TFD J50 SSO INK GEEKY BOOVE7", self="SAN_TWR")
    fx("FLIGHT_PLAN", "fp-amend-callsign", "A controller files a plan for DAL2119, not connected: subject 0, the callsign in `label`.",
       dict(op=2, **{"from": "SAN_TWR"}, to="SERVER", subject=0, revision=0, label="DAL2119",
            **plan(aircraft="H/B752/L", tas="450", dep="KSAN", dest="KATL", alternate="",
                   remarks="/V/", route="ZZOOO3 HOMRR J128 HEC")),
       fsd="$AMSAN_TWR:SERVER:DAL2119:I:H/B752/L:450:KSAN:250:250:35000:KATL:2:40:4:5::/V/:ZZOOO3 HOMRR J128 HEC",
       direction="to-fsd", self="SAN_TWR")
    fx("FLIGHT_PLAN", "fp-kept", "The plan the server keeps for DAL2119 (its own subject id), delivered to every controller.",
       dict(op=3, **{"from": "SAN_TWR"}, to="*A", subject="DAL2119", revision=1, label="DAL2119",
            **plan(aircraft="H/B752/L", tas="450", dep="KSAN", dest="KATL", alternate="",
                   remarks="/V/", route="ZZOOO3 HOMRR J128 HEC")),
       fsd="$FPDAL2119:*A:I:H/B752/L:450:KSAN:250:250:35000:KATL:2:40:4:5::/V/:ZZOOO3 HOMRR J128 HEC",
       direction="to-fsd", self="SAN_APP")
    fx("FLIGHT_PLAN", "fp-withdrawn", "The kept plan ended: DAL2119 connected and took it (op 4, native only).",
       dict(op=4, **{"from": 0}, to="*A", subject="DAL2119", revision=0, label="DAL2119",
            rules="", aircraft="", tas="", dep="", dep_time="", act_dep_time="", alt="", dest="", hrs_enroute="",
            min_enroute="", hrs_fuel="", min_fuel="", alternate="", remarks="", route=""),
       direction="no-fsd", self="SAN_APP")
    fx("FLIGHT_PLAN_QUERY", "fp-query", "`$CQ … FP` from the docs.",
       dict(**{"from": "SAN_GND"}, subject="JBU325"), fsd="$CQSAN_GND:SERVER:FP:JBU325", self="SAN_GND")
    fx("FLIGHT_PLAN_QUERY", "fp-query-all", "Every plan on the network (subject 0; capability `NAS`, native only).",
       dict(**{"from": "SAN_APP"}, subject=0), direction="no-fsd", self="SAN_APP")
    fx("METAR_REQUEST", "metar-request", "`$AX` from the docs.",
       dict(**{"from": "SAN_GND"}, station="KSAN"), fsd="$AXSAN_GND:SERVER:METAR:KSAN", self="SAN_GND")
    fx("METAR", "metar", "A METAR (the station is not in the FSD form).",
       dict(station="", text=METAR_KSAN), fsd="$ARserver:SAN_GND:METAR:" + METAR_KSAN, self="SAN_GND")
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
    # tunnel
    fx("TUNNEL", "tunnel-wx", "`#WX` (not modelled): header mode.",
       dict(flags=3, **{"from": "AAL365"}, to="SERVER", tag="#WX", body="KDFW"),
       fsd="#WXAAL365:SERVER:KDFW", self="AAL365")
    fx("TUNNEL", "tunnel-ping", "A client-to-client `$PI`.",
       dict(flags=3, **{"from": "N172SP"}, to="N7938C", tag="$PI", body="1736029820"),
       fsd="$PIN172SP:N7938C:1736029820", self="N172SP")
    fx("TUNNEL", "tunnel-pong", "The `$PO` answer.",
       dict(flags=3, **{"from": "N7938C"}, to="N172SP", tag="$PO", body="1736029820"),
       fsd="$PON7938C:N172SP:1736029820", self="N7938C")
    fx("TUNNEL", "tunnel-pc-ver", "`#PC CCP VER` (version check).",
       dict(flags=3, **{"from": "SCT_APP"}, to="SAN_APP", tag="#PC", body="CCP:VER"),
       fsd="#PCSCT_APP:SAN_APP:CCP:VER", self="SCT_APP")
    fx("TUNNEL", "tunnel-landline", "A landline approval (carries an address: never modelled).",
       dict(flags=3, **{"from": "SAN_TWR"}, to="SAN_APP", tag="#PC", body="CCP:IK:127.0.0.1:6789"),
       fsd="#PCSAN_TWR:SAN_APP:CCP:IK:127.0.0.1:6789", self="SAN_TWR")
    fx("TUNNEL", "tunnel-pi-x", "Legacy plane info `PI:X`.",
       dict(flags=3, **{"from": "DAL625"}, to="N7938C", tag="#SB", body="PI:X:0:1:CSL=A320_DAL"),
       fsd="#SBDAL625:N7938C:PI:X:0:1:CSL=A320_DAL", self="DAL625")
    fx("TUNNEL", "tunnel-td", "Server weather `#TD` (header mode, from the server).",
       dict(flags=3, **{"from": 0}, to="DFW_GND", tag="#TD", body="100:0:10000:-9:18000:-28:35000:-61:2992"),
       fsd="#TDSERVER:DFW_GND:100:0:10000:-9:18000:-28:35000:-61:2992", self="DFW_GND")
    fx("TUNNEL", "tunnel-raw-fp", "`#TM` to the `FP` pseudo-address: raw mode, the whole line.",
       dict(flags=2, **{"from": "JBU325"}, to="SERVER", tag="", body="#TMJBU325:FP:JBU325 GET"),
       fsd="#TMJBU325:FP:JBU325 GET", self="JBU325")
    fx("TUNNEL", "tunnel-raw-unknown", "An unknown prefix (`#MU`): raw mode.",
       dict(flags=2, **{"from": "N7938C"}, to="SERVER", tag="", body="#MUSERVER:N7938C:1"),
       fsd="#MUSERVER:N7938C:1", self="N7938C")
    fx("TUNNEL", "tunnel-no-body", "A line with nothing after `to`.",
       dict(flags=1, **{"from": "N172SP"}, to="N7938C", tag="$PI", body=""),
       fsd="$PIN172SP:N7938C", self="N172SP")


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
        if fd.name not in f["values"]:
            continue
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
            out.append("| %d | `%s` | %s | %s%s |" % (i + 1, f.name, wire_type(f),
                                                  "Appended (optional): " if f.appended else "", md_escape(f.desc)))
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
    if os.path.exists(DOC):
        doc = open(DOC, encoding="utf-8").read()
        b, e = "<!-- catalog:begin (generated by tests/fixtures/v2/gen.py) -->", "<!-- catalog:end -->"
        if b in doc and e in doc:
            pre, rest = doc.split(b, 1)
            _, post = rest.split(e, 1)
            files[DOC] = pre + b + "\n\n" + catalog_markdown() + "\n" + e + post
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
