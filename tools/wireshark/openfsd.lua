-- SPDX-FileCopyrightText: 2026 Reese Norris
-- SPDX-License-Identifier: MIT

-- Wireshark dissector for the openfsd v2 protocol (encrypted UDP, port 6810).
--
-- Decodes, per docs/protocol-v2-transport.md, docs/protocol-v2.md and
-- docs/protocol-v2-motion.md:
--   * long-header packets (INITIAL, RETRY, HANDSHAKE, VERSION) and the
--     visible parts of the Noise IK messages;
--   * short-header packets: with a key log, decrypts them (ChaCha20-Poly1305,
--     tag checked), then the frames (ACK, STREAM, DATAGRAM, TIME_*, CLOSE, ...),
--     reassembles the reliable stream into application messages (every
--     catalog message, field by field) and decodes STATE / DEMAND datagrams
--     (positions in degrees, altitude, speeds, transponder; handles named by
--     their HANDLE_BIND label) and VOICE (docs/protocol-v2-voice.md: radios,
--     signal, sequence, the Opus frames as bytes).
--
-- Keys: run the client (openfsd-client, or an adapter)
-- with OPENFSD_KEYLOG=/path/to/file, and point this dissector at that file
-- (Preferences > Protocols > OPENFSD > Key log file, or start Wireshark with
-- the same OPENFSD_KEYLOG in its environment). The file is re-read when a
-- packet names a connection it does not know yet, so live captures decrypt as
-- they go. Anyone with that file can read and forge those sessions: keep it
-- private and delete it when you are done.
--
-- Install: copy (or symlink) this file into Wireshark's personal Lua plugins
-- folder (Help > About Wireshark > Folders > Personal Lua Plugins), then
-- Analyze > Reload Lua Plugins. Needs Wireshark 4.6 or later (Gcrypt in Lua).
--
-- Display filter examples: openfsd, openfsd.msg.name == "LOGIN",
-- openfsd.text.text contains "hello", openfsd.state.label == "N123AB",
-- openfsd.frame.type == 7, openfsd.voice.tx == 300, openfsd.decrypted == 0.

local openfsd = Proto("openfsd", "openfsd v2")

-- ---------------------------------------------------------------------------
-- preferences

local DEFAULT_PORT = 6810
openfsd.prefs.port = Pref.uint("UDP port", DEFAULT_PORT, "Server UDP port (also decoded on other ports by heuristics)")
openfsd.prefs.keylog = Pref.string("Key log file", os.getenv("OPENFSD_KEYLOG") or "",
    "File the client wrote with OPENFSD_KEYLOG=<file> (lines: OPENFSD_V2 <cid> <key>)")
openfsd.prefs.show_secrets = Pref.bool("Show login secrets", false,
    "Show the password, token or resume token in LOGIN and RESUME_TOKEN instead of only their length")
openfsd.prefs.heuristic = Pref.bool("Heuristic detection on other ports", true,
    "Also claim UDP packets on other ports that look like v2 (peer-to-peer links, test servers)")

-- ---------------------------------------------------------------------------
-- names

local ROLE = { [1] = "pilot", [2] = "ATC", [3] = "observer" }
local AUTH = { [1] = "password", [2] = "token (JWT)", [3] = "device key", [4] = "resume token" }
local NOTICE = { [1] = "MOTD", [2] = "information", [3] = "warning", [4] = "maintenance" }
local ERRORS = {
    [0] = "OK", [1] = "CALLSIGN_IN_USE", [2] = "LABEL_INVALID", [3] = "ALREADY_LOGGED_IN", [4] = "SYNTAX",
    [5] = "SOURCE_INVALID", [6] = "AUTH_FAILED", [7] = "NO_SUCH_SESSION", [8] = "NO_FLIGHT_PLAN",
    [9] = "NO_WEATHER", [10] = "VERSION", [11] = "RATING_TOO_HIGH", [12] = "SERVER_FULL", [13] = "SUSPENDED",
    [14] = "NOT_AUTHORIZED", [15] = "RATING_TOO_LOW", [16] = "SOFTWARE", [17] = "AUTH_TIMEOUT",
    [32] = "RATE_LIMITED", [33] = "UNKNOWN_MESSAGE", [34] = "TOO_LARGE", [35] = "AMBIGUOUS_LABEL",
    [36] = "SECTOR_TAKEN", [37] = "UNAVAILABLE", [38] = "RESUME_EXPIRED", [39] = "TICKET_INVALID",
    [40] = "P2P_REFUSED", [41] = "INTERNAL",
}
local LONG_TYPES = { [0] = "INITIAL", [1] = "RETRY", [2] = "HANDSHAKE", [3] = "VERSION" }
local FRAMES = {
    [0x00] = "PADDING", [0x01] = "PING", [0x02] = "ACK", [0x03] = "STREAM", [0x04] = "DATAGRAM",
    [0x05] = "TIME_REQUEST", [0x06] = "TIME_RESPONSE", [0x07] = "CLOSE", [0x08] = "RESUME_TOKEN",
    [0x09] = "PATH_CHALLENGE", [0x0a] = "PATH_RESPONSE", [0x0b] = "ACK_FREQUENCY",
    [0x0c] = "VOICE",
}
local CLOSE_CODES = {
    [0] = "NORMAL", [1] = "INTERNAL", [2] = "PROTOCOL", [3] = "IDLE", [4] = "STREAM_LIMIT", [5] = "BUSY",
    [6] = "VERSION", [7] = "HANDSHAKE_TIMEOUT",
}
local DGRAM_TYPES = { [0x01] = "STATE", [0x02] = "DEMAND", [0x03] = "VOICE" }
local KINDS = { [0] = "STATIC", [1] = "LINEAR", [2] = "TURN", [3] = "FULL" }
local TIERS = { [0] = "A", [1] = "B", [2] = "C", [3] = "D", [4] = "E", [5] = "nobody", [6] = "ATC", [7] = "custom" }
local VOICE_STATES = { [0] = "off", [1] = "receive only", [2] = "ready", [3] = "muted", [4] = "cut" }
local DEST_KINDS = {
    [0] = "SERVER", [1] = "SESSION", [2] = "ALL", [3] = "SUPERVISORS", [4] = "ALL_ATC", [5] = "ALL_PILOTS",
    [6] = "FREQUENCY", [7] = "ATC_CHAT", [8] = "ATC_NEARBY", [9] = "NEARBY",
}
local DELTA_BITS = { "lat", "lon", "alt", "hdg", "pitch", "bank", "vn", "ve", "vu", "yaw_rate",
    "acc_along", "acc_vert", "roll_rate", "pitch_rate" }

-- Enumerations for catalog fields, by "MESSAGE.field".
local FIELD_VALUES = {
    ["LOGIN.role"] = ROLE, ["LOGIN_RESULT.role"] = ROLE, ["LOGOFF.role"] = ROLE, ["HANDLE_BIND.kind"] = ROLE,
    ["LOGIN.auth"] = AUTH, ["LOGIN_RESULT.result"] = ERRORS, ["ERROR.code"] = ERRORS,
    ["SERVER_NOTICE.kind"] = NOTICE, ["VOICE_STATE.state"] = VOICE_STATES,
}
-- Bearer secrets, hidden unless the preference says otherwise.
local SECRET_FIELDS = { ["LOGIN.secret"] = true, ["RESUME_TOKEN.token"] = true }

-- catalog:begin (generated by tools/wireshark/gen_catalog.py from tests/fixtures/v2/gen.py)
local CATALOG = {
    [0x01] = {name="SERVER_INFO", dir="S→C", fields={
        {n="version", t="vu"},
        {n="edge", t="u16"},
        {n="caps", t="vu64"},
        {n="software", t="str", c="TEXT", lo=0, hi=64},
        {n="network", t="str", c="TEXT", lo=0, hi=64},
    }},
    [0x02] = {name="CLIENT_INFO", dir="C→S", fields={
        {n="version", t="vu"},
        {n="client_id", t="u16"},
        {n="name", t="str", c="TEXT", lo=0, hi=32},
        {n="ver_major", t="vu"},
        {n="ver_minor", t="vu"},
        {n="cid", t="vu"},
        {n="machine_id", t="str", c="TEXT", lo=0, hi=64},
        {n="sim", t="str", c="TEXT", lo=0, hi=32},
        {n="caps", t="vu64"},
    }},
    [0x03] = {name="LOGIN", dir="C→S", fields={
        {n="role", t="u8"},
        {n="cid", t="vu"},
        {n="auth", t="u8"},
        {n="secret", t="bytes", lo=0, hi=2048},
        {n="label", t="str", c="LABEL", lo=2, hi=10},
        {n="real_name", t="str", c="TEXT", lo=0, hi=64},
        {n="rating", t="u8"},
        {n="sim_type", t="vu"},
        {n="fsd_rev", t="vu"},
    }},
    [0x04] = {name="LOGIN_RESULT", dir="S→C", fields={
        {n="result", t="u8"},
        {n="session", t="u64"},
        {n="cid", t="vu"},
        {n="rating", t="u8"},
        {n="role", t="u8"},
        {n="message", t="str", c="TEXT", lo=0, hi=256},
    }},
    [0x05] = {name="RESUME_TOKEN", dir="S→C", fields={
        {n="token", t="bytes", lo=16, hi=128},
        {n="lifetime_s", t="vu"},
    }},
    [0x06] = {name="LOGOFF", dir="C→S", fields={
        {n="from", t="u64"},
        {n="role", t="u8"},
        {n="cid", t="vu"},
        {n="reason", t="str", c="TEXT", lo=0, hi=128},
    }},
    [0x07] = {name="SERVER_NOTICE", dir="S→C", fields={
        {n="kind", t="u8"},
        {n="text", t="str", c="TEXT", lo=0, hi=1024},
    }},
    [0x08] = {name="ERROR", dir="S→C", fields={
        {n="code", t="u8"},
        {n="flags", t="flags8"},
        {n="ref_type", t="vu"},
        {n="subject", t="u64"},
        {n="param", t="str", c="TEXT", lo=0, hi=64},
        {n="message", t="str", c="TEXT", lo=0, hi=256},
    }},
    [0x09] = {name="KILL", dir="both", fields={
        {n="from", t="u64"},
        {n="target", t="u64"},
        {n="reason", t="str", c="TEXT", lo=0, hi=256},
    }},
    [0x0a] = {name="EDGE_LIST", dir="S→C", fields={
        {n="serial", t="u32"},
        {n="edges", t="list", lo=0, hi=16, sub={
            {n="edge", t="u16"},
            {n="flags", t="flags8"},
            {n="host", t="str", c="TOKEN", lo=1, hi=255},
            {n="port", t="u16"},
            {n="key", t="fix", len=32},
        }},
        {n="sig", t="bytes", lo=0, hi=64},
    }},
    [0x0b] = {name="LABEL_SET", dir="both", fields={
        {n="label", t="str", c="LABEL", lo=2, hi=10},
    }},
    [0x0c] = {name="LANGUAGE", dir="both", fields={
        {n="tag", t="str", c="TOKEN", lo=0, hi=35},
        {n="chosen", t="u8"},
    }},
    [0x0d] = {name="SERVER_AWAY", dir="both", fields={
        {n="kind", t="u8"},
        {n="quiet_s", t="u16"},
        {n="keep_s", t="u16"},
    }},
    [0x10] = {name="HANDLE_BIND", dir="S→C", fields={
        {n="handle", t="vu"},
        {n="session", t="u64"},
        {n="kind", t="u8"},
        {n="flags", t="flags8"},
        {n="label", t="str", c="LABEL", lo=2, hi=10},
        {n="cid", t="vu"},
        {n="rating", t="u8"},
        {n="sim_type", t="vu"},
        {n="aircraft", t="str", c="TOKEN", lo=0, hi=16},
        {n="real_name", t="str", c="TEXT", lo=0, hi=64},
    }},
    [0x11] = {name="HANDLE_UNBIND", dir="S→C", fields={
        {n="handle", t="vu"},
        {n="session", t="u64"},
        {n="reason", t="u8"},
        {n="kind", t="u8"},
        {n="cid", t="vu"},
    }},
    [0x12] = {name="LABEL_SEARCH", dir="C→S", fields={
        {n="query_id", t="vu"},
        {n="label", t="str", c="LABEL", lo=2, hi=10},
        {n="max", t="u8"},
    }},
    [0x13] = {name="LABEL_RESULT", dir="S→C", fields={
        {n="query_id", t="vu"},
        {n="candidates", t="list", lo=0, hi=16, sub={
            {n="session", t="u64"},
            {n="kind", t="u8"},
            {n="distance_dnm", t="vu"},
            {n="label", t="str", c="LABEL", lo=2, hi=10},
        }},
    }},
    [0x14] = {name="SESSION_NAME", dir="S→C", fields={
        {n="session", t="u64"},
        {n="kind", t="u8"},
        {n="label", t="str", c="LABEL", lo=2, hi=10},
    }},
    [0x15] = {name="PRESSURE_DELTA", dir="both", fields={
        {n="handle", t="vu"},
        {n="delta_ft", t="i32"},
    }},
    [0x16] = {name="GROUND", dir="both", fields={
        {n="handle", t="vu"},
        {n="known", t="u8"},
        {n="ground_ft", t="i32"},
    }},
    [0x18] = {name="TEXT", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="text", t="str", c="TEXT", lo=0, hi=4096},
    }},
    [0x20] = {name="QUERY", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="kind", t="u8"},
        {n="name", t="str", c="TOKEN", lo=0, hi=16},
        {n="target", t="u64"},
        {n="args", t="list", lo=0, hi=32, sub={
            {n="arg", t="str", c="TEXT", lo=0, hi=4096},
        }},
    }},
    [0x21] = {name="REPLY", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="kind", t="u8"},
        {n="name", t="str", c="TOKEN", lo=0, hi=16},
        {n="target", t="u64"},
        {n="args", t="list", lo=0, hi=32, sub={
            {n="arg", t="str", c="TEXT", lo=0, hi=4096},
        }},
    }},
    [0x22] = {name="PLANE_INFO_REQUEST", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="u64"},
    }},
    [0x23] = {name="PLANE_INFO", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="u64"},
        {n="pairs", t="list", lo=0, hi=16, sub={
            {n="key", t="str", c="KEY", lo=1, hi=16},
            {n="value", t="str", c="TEXT", lo=0, hi=128},
        }},
    }},
    [0x24] = {name="ATIS", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="u64"},
        {n="part", t="u8"},
        {n="value", t="str", c="TEXT", lo=0, hi=1024},
    }},
    [0x30] = {name="ATC_CONFIG", dir="both", fields={
        {n="from", t="u64"},
        {n="facility", t="u8"},
        {n="range_nm", t="vu"},
        {n="freqs", t="list", lo=0, hi=8, sub={
            {n="freq_khz", t="vu"},
        }},
    }},
    [0x31] = {name="VIS_CENTER", dir="C→S", fields={
        {n="from", t="u64"},
        {n="index", t="u8"},
        {n="lat_e7", t="i32"},
        {n="lon_e7", t="i32"},
    }},
    [0x32] = {name="SECTOR_CLAIM", dir="C→S", fields={
        {n="sector", t="str", c="TOKEN", lo=1, hi=32},
        {n="facility", t="u8"},
        {n="freq_khz", t="vu"},
    }},
    [0x33] = {name="SECTOR_RELEASE", dir="C→S", fields={
        {n="sector", t="str", c="TOKEN", lo=1, hi=32},
    }},
    [0x34] = {name="SECTOR_RESULT", dir="S→C", fields={
        {n="sector", t="str", c="TOKEN", lo=1, hi=32},
        {n="result", t="u8"},
        {n="term", t="u64"},
        {n="owner", t="u64"},
        {n="message", t="str", c="TEXT", lo=0, hi=256},
    }},
    [0x35] = {name="HANDOFF", dir="both", fields={
        {n="op", t="u8"},
        {n="from", t="u64"},
        {n="to", t="u64"},
        {n="target", t="u64"},
    }},
    [0x36] = {name="POINTOUT", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="u64"},
        {n="target", t="u64"},
    }},
    [0x37] = {name="ATC_DATA", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="op", t="u8"},
        {n="flags", t="flags8"},
        {n="target", t="u64"},
        {n="args", t="list", lo=0, hi=16, sub={
            {n="arg", t="str", c="TEXT", lo=0, hi=1024},
        }},
    }},
    [0x38] = {name="SQUAWK_ASSIGN", dir="both", fields={
        {n="from", t="u64"},
        {n="to", t="u64"},
        {n="code", t="u16"},
        {n="flags", t="flags8"},
    }},
    [0x40] = {name="FLIGHT_PLAN", dir="both", fields={
        {n="op", t="u8"},
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="subject", t="u64"},
        {n="revision", t="vu"},
        {n="rules", t="str", c="TEXT", lo=0, hi=4},
        {n="aircraft", t="str", c="TEXT", lo=0, hi=64},
        {n="tas", t="str", c="TEXT", lo=0, hi=8},
        {n="dep", t="str", c="TEXT", lo=0, hi=8},
        {n="dep_time", t="str", c="TEXT", lo=0, hi=8},
        {n="act_dep_time", t="str", c="TEXT", lo=0, hi=8},
        {n="alt", t="str", c="TEXT", lo=0, hi=16},
        {n="dest", t="str", c="TEXT", lo=0, hi=8},
        {n="hrs_enroute", t="str", c="TEXT", lo=0, hi=4},
        {n="min_enroute", t="str", c="TEXT", lo=0, hi=4},
        {n="hrs_fuel", t="str", c="TEXT", lo=0, hi=4},
        {n="min_fuel", t="str", c="TEXT", lo=0, hi=4},
        {n="alternate", t="str", c="TEXT", lo=0, hi=8},
        {n="remarks", t="str", c="TEXT", lo=0, hi=1024},
        {n="route", t="str", c="TEXT", lo=0, hi=2048},
    }},
    [0x41] = {name="FLIGHT_PLAN_QUERY", dir="C→S", fields={
        {n="from", t="u64"},
        {n="subject", t="u64"},
    }},
    [0x48] = {name="METAR_REQUEST", dir="C→S", fields={
        {n="from", t="u64"},
        {n="station", t="str", c="TOKEN", lo=1, hi=8},
    }},
    [0x49] = {name="METAR", dir="S→C", fields={
        {n="station", t="str", c="TOKEN", lo=0, hi=8},
        {n="text", t="str", c="TEXT", lo=0, hi=1024},
    }},
    [0x50] = {name="DEVICE_KEY_REGISTER", dir="C→S", fields={
        {n="key", t="fix", len=32},
        {n="name", t="str", c="TEXT", lo=0, hi=32},
        {n="proof", t="fix", len=64},
    }},
    [0x51] = {name="DEVICE_KEY_RESULT", dir="S→C", fields={
        {n="result", t="u8"},
        {n="key", t="fix", len=32},
    }},
    [0x52] = {name="P2P_PREFS", dir="C→S", fields={
        {n="mode", t="u8"},
        {n="group", t="str", c="TOKEN", lo=0, hi=32},
    }},
    [0x53] = {name="PEER_TICKET_REQUEST", dir="C→S", fields={
        {n="peer", t="u64"},
    }},
    [0x54] = {name="PEER_TICKET", dir="S→C", fields={
        {n="ticket_id", t="u64"},
        {n="not_before", t="u32"},
        {n="not_after", t="u32"},
        {n="session_a", t="u64"},
        {n="key_a", t="fix", len=32},
        {n="session_b", t="u64"},
        {n="key_b", t="fix", len=32},
        {n="allowed", t="vu64"},
        {n="sig", t="fix", len=64},
    }},
    [0x55] = {name="PEER_TICKET_REVOKE", dir="S→C", fields={
        {n="ticket_id", t="u64"},
        {n="reason", t="u8"},
    }},
    [0x56] = {name="RENDEZVOUS", dir="both", fields={
        {n="ticket_id", t="u64"},
        {n="addrs", t="list", lo=0, hi=4, sub={
            {n="family", t="u8"},
            {n="addr", t="bytes", lo=4, hi=16},
            {n="port", t="u16"},
        }},
    }},
    [0x57] = {name="PEER_STATUS", dir="C→S", fields={
        {n="ticket_id", t="u64"},
        {n="path", t="u8"},
    }},
    [0x58] = {name="PEER_SAMPLE", dir="C→S", fields={
        {n="ticket_id", t="u64"},
        {n="state", t="bytes", lo=6, hi=101},
    }},
    [0x59] = {name="USER_BLOCK", dir="C→S", fields={
        {n="subject", t="u64"},
        {n="block", t="u8"},
    }},
    [0x60] = {name="RADIO_SET", dir="C→S", fields={
        {n="gen", t="u8"},
        {n="radios", t="list", lo=0, hi=32, sub={
            {n="index", t="u8"},
            {n="freq_khz", t="vu"},
            {n="flags", t="flags8"},
            {n="group", t="u8"},
            {n="sites", t="bytes", lo=0, hi=64},
        }},
    }},
    [0x61] = {name="SITE_SET", dir="C→S", fields={
        {n="sites", t="list", lo=0, hi=64, sub={
            {n="id", t="u8"},
            {n="lat_e7", t="i32"},
            {n="lon_e7", t="i32"},
            {n="height_ft", t="i32"},
            {n="ref", t="u8"},
        }},
    }},
    [0x62] = {name="VOICE_STATE", dir="S→C", fields={
        {n="state", t="u8"},
        {n="max_radios", t="u8"},
        {n="max_sites", t="u8"},
        {n="seconds", t="vu"},
    }},
    [0x63] = {name="VOICE_TALK", dir="S→C", fields={
        {n="tx", t="u16"},
        {n="session", t="u64"},
        {n="freq_khz", t="vu"},
        {n="on", t="u8"},
    }},
    [0x64] = {name="VOICE_MUTE", dir="C→S", fields={
        {n="session", t="u64"},
        {n="minutes", t="vu"},
        {n="reason", t="str", c="TEXT", lo=0, hi=256},
    }},
    [0x65] = {name="LOOP_PUT", dir="C→S", fields={
        {n="loop", t="u8"},
        {n="freq_khz", t="vu"},
        {n="sites", t="bytes", lo=0, hi=64},
        {n="total", t="vu"},
        {n="offset", t="vu"},
        {n="data", t="bytes", lo=1, hi=4096},
    }},
    [0x66] = {name="LOOP_DROP", dir="C→S", fields={
        {n="loop", t="u8"},
    }},
    [0x70] = {name="SWEATBOX_COMMAND", dir="C→S", fields={
        {n="id", t="vu"},
        {n="aircraft", t="u64"},
        {n="line", t="str", c="TEXT", lo=1, hi=1024},
    }},
    [0x71] = {name="SWEATBOX_REPLY", dir="S→C", fields={
        {n="id", t="vu"},
        {n="kind", t="u8"},
        {n="aircraft", t="u64"},
        {n="text", t="str", c="TEXT", lo=0, hi=1024},
    }},
    [0x72] = {name="SWEATBOX_FILE", dir="both", fields={
        {n="id", t="vu"},
        {n="op", t="u8"},
        {n="kind", t="u8"},
        {n="name", t="str", c="TEXT", lo=0, hi=48},
        {n="total", t="vu"},
        {n="offset", t="vu"},
        {n="data", t="bytes", lo=0, hi=7168},
    }},
    [0x73] = {name="SWEATBOX_STATE", dir="S→C", fields={
        {n="body", t="bytes", lo=1, hi=7168},
    }},
    [0x7f] = {name="TUNNEL", dir="both", fields={
        {n="flags", t="flags8"},
        {n="from", t="u64"},
        {n="to", t="dest"},
        {n="tag", t="str", c="TOKEN", lo=0, hi=3},
        {n="body", t="str", c="LINE", lo=0, hi=4096},
    }},
}
-- catalog:end

-- ---------------------------------------------------------------------------
-- fields

local F = {
    form = ProtoField.string("openfsd.form", "Header form"),
    long_type = ProtoField.uint8("openfsd.long.type", "Packet type", base.DEC, LONG_TYPES, 0x03),
    version = ProtoField.uint32("openfsd.version", "Version", base.HEX),
    dcid = ProtoField.bytes("openfsd.dcid", "Destination CID"),
    scid = ProtoField.bytes("openfsd.scid", "Source CID"),
    cid = ProtoField.bytes("openfsd.cid", "CID"),
    token_len = ProtoField.uint8("openfsd.token_len", "Token length"),
    token = ProtoField.bytes("openfsd.token", "Token"),
    cookie_key = ProtoField.uint8("openfsd.cookie.key_id", "Cookie key id"),
    cookie_ts = ProtoField.uint32("openfsd.cookie.seconds", "Cookie timestamp (s since server start)"),
    cookie_mac = ProtoField.bytes("openfsd.cookie.mac", "Cookie MAC"),
    noise_len = ProtoField.uint16("openfsd.noise.len", "Noise message length"),
    noise_e = ProtoField.bytes("openfsd.noise.e", "Ephemeral public key"),
    noise_s = ProtoField.bytes("openfsd.noise.s", "Encrypted static public key"),
    noise_payload = ProtoField.bytes("openfsd.noise.payload", "Encrypted payload"),
    padding = ProtoField.uint32("openfsd.padding", "Padding bytes"),
    versions = ProtoField.uint32("openfsd.versions", "Supported version", base.HEX),
    pn_len = ProtoField.uint8("openfsd.pn_len", "Packet number length - 1", base.DEC, nil, 0x03),
    pn_trunc = ProtoField.uint32("openfsd.pn_truncated", "Packet number (truncated)"),
    pn = ProtoField.uint64("openfsd.pn", "Packet number"),
    ciphertext = ProtoField.bytes("openfsd.ciphertext", "Ciphertext"),
    tag = ProtoField.bytes("openfsd.tag", "AEAD tag"),
    decrypted = ProtoField.uint8("openfsd.decrypted", "Decrypted", base.DEC, { [0] = "no", [1] = "yes" }),
    conn = ProtoField.string("openfsd.direction", "Direction"),

    frame = ProtoField.bytes("openfsd.frame", "Frame"),
    frame_type = ProtoField.uint8("openfsd.frame.type", "Frame type", base.HEX, FRAMES),
    pad_count = ProtoField.uint32("openfsd.frame.padding", "Padding bytes"),
    ack_largest = ProtoField.uint64("openfsd.ack.largest", "Largest acknowledged"),
    ack_delay = ProtoField.uint64("openfsd.ack.delay_us", "ACK delay (µs)"),
    ack_ranges = ProtoField.string("openfsd.ack.ranges", "Acknowledged"),
    stream_off = ProtoField.uint64("openfsd.stream.offset", "Offset"),
    stream_len = ProtoField.uint64("openfsd.stream.length", "Length"),
    stream_data = ProtoField.bytes("openfsd.stream.data", "Data"),
    stream_note = ProtoField.string("openfsd.stream.note", "Reassembly"),
    dgram_type = ProtoField.uint8("openfsd.datagram.type", "Datagram type", base.HEX, DGRAM_TYPES),
    dgram_len = ProtoField.uint64("openfsd.datagram.length", "Length"),
    dgram_body = ProtoField.bytes("openfsd.datagram.body", "Body"),
    t1 = ProtoField.string("openfsd.time.t1", "t1 (client send)"),
    t2 = ProtoField.string("openfsd.time.t2", "t2 (server receive)"),
    t3 = ProtoField.string("openfsd.time.t3", "t3 (server send)"),
    close_code = ProtoField.uint64("openfsd.close.code", "Close code"),
    close_reason = ProtoField.string("openfsd.close.reason", "Reason"),
    resume = ProtoField.bytes("openfsd.resume_token", "Resume token"),
    path = ProtoField.bytes("openfsd.path.data", "Path data"),
    af_seq = ProtoField.uint64("openfsd.ack_frequency.seq", "Sequence"),
    af_thr = ProtoField.uint64("openfsd.ack_frequency.threshold", "Threshold"),

    msg = ProtoField.bytes("openfsd.msg", "Message"),
    msg_type = ProtoField.uint32("openfsd.msg.type", "Message type", base.HEX),
    msg_name = ProtoField.string("openfsd.msg.name", "Message"),
    msg_ext = ProtoField.bytes("openfsd.msg.extension", "Extension bytes"),

    st_tref = ProtoField.uint32("openfsd.state.tref", "tref (ms network time)"),
    st_count = ProtoField.uint8("openfsd.state.count", "Records"),
    st_rec = ProtoField.bytes("openfsd.state.record", "Record"),
    st_handle = ProtoField.uint32("openfsd.state.handle", "Handle"),
    st_label = ProtoField.string("openfsd.state.label", "Label"),
    st_hdr = ProtoField.uint8("openfsd.state.hdr", "Header", base.HEX),
    st_kind = ProtoField.uint8("openfsd.state.kind", "Kind", base.DEC, KINDS, 0x03),
    st_fdelta = ProtoField.bool("openfsd.state.delta", "Delta", 8, nil, 0x04),
    st_fdisc = ProtoField.bool("openfsd.state.discrete", "Discrete block", 8, nil, 0x08),
    st_fground = ProtoField.bool("openfsd.state.on_ground", "On ground", 8, nil, 0x10),
    st_fpaused = ProtoField.bool("openfsd.state.paused", "Paused", 8, nil, 0x20),
    st_fteleport = ProtoField.bool("openfsd.state.teleport", "Teleport", 8, nil, 0x40),
    st_seq = ProtoField.uint16("openfsd.state.seq", "Sequence"),
    st_back = ProtoField.uint8("openfsd.state.back", "Baseline back"),
    st_t0 = ProtoField.uint32("openfsd.state.t0", "t0 (ms network time)"),
    st_lat = ProtoField.double("openfsd.state.lat", "Latitude (°)"),
    st_lon = ProtoField.double("openfsd.state.lon", "Longitude (°)"),
    st_alt = ProtoField.int32("openfsd.state.alt_cm", "Altitude (cm MSL)"),
    st_hdg = ProtoField.double("openfsd.state.hdg", "Heading (° true)"),
    st_pitch = ProtoField.double("openfsd.state.pitch", "Pitch (°)"),
    st_bank = ProtoField.double("openfsd.state.bank", "Bank (°)"),
    st_vn = ProtoField.int32("openfsd.state.vn", "Velocity north (cm/s)"),
    st_ve = ProtoField.int32("openfsd.state.ve", "Velocity east (cm/s)"),
    st_vu = ProtoField.int32("openfsd.state.vu", "Velocity up (cm/s)"),
    st_yaw = ProtoField.double("openfsd.state.yaw_rate", "Yaw rate (°/s)"),
    st_acc_along = ProtoField.int32("openfsd.state.acc_along", "Acceleration along track (cm/s²)"),
    st_acc_vert = ProtoField.int32("openfsd.state.acc_vert", "Acceleration vertical (cm/s²)"),
    st_roll = ProtoField.double("openfsd.state.roll_rate", "Roll rate (°/s)"),
    st_pitchr = ProtoField.double("openfsd.state.pitch_rate", "Pitch rate (°/s)"),
    st_mask = ProtoField.uint32("openfsd.state.mask", "Residual mask", base.HEX),
    st_resid = ProtoField.string("openfsd.state.residual", "Residual"),
    st_lights = ProtoField.uint8("openfsd.state.lights", "Lights", base.HEX),
    st_config = ProtoField.uint8("openfsd.state.config", "Config", base.HEX),
    st_flaps = ProtoField.uint8("openfsd.state.flaps", "Flaps (%)"),
    st_engines = ProtoField.uint8("openfsd.state.engines", "Engines", base.HEX),
    st_squawk = ProtoField.string("openfsd.state.squawk", "Transponder code"),
    st_xmode = ProtoField.uint8("openfsd.state.xpdr_mode", "Transponder mode"),

    dm_count = ProtoField.uint8("openfsd.demand.count", "Entries"),
    dm_entry = ProtoField.bytes("openfsd.demand.entry", "Entry"),
    dm_handle = ProtoField.uint32("openfsd.demand.handle", "Handle"),
    dm_seq = ProtoField.uint16("openfsd.demand.seq", "Sequence"),
    dm_tier = ProtoField.uint8("openfsd.demand.tier", "Tier", base.DEC, TIERS),
    dm_flags = ProtoField.uint8("openfsd.demand.flags", "Flags", base.HEX),
    dm_ceiling = ProtoField.uint32("openfsd.demand.ceiling_mhz", "Rate ceiling (mHz)"),
    dm_pos = ProtoField.uint32("openfsd.demand.pos_cm", "Position budget (cm)"),
    dm_att = ProtoField.uint32("openfsd.demand.att", "Attitude budget"),
    dm_onset_rate = ProtoField.uint32("openfsd.demand.onset_rate", "Onset rate"),
    dm_onset_acc = ProtoField.uint32("openfsd.demand.onset_acc", "Onset acceleration (cm/s²)"),
    dm_refresh = ProtoField.uint32("openfsd.demand.refresh_ms", "Refresh (ms)"),

    vo_flags = ProtoField.uint8("openfsd.voice.flags", "Flags", base.HEX),
    vo_fend = ProtoField.bool("openfsd.voice.end", "End", 8, nil, 0x01),
    vo_ftwo = ProtoField.bool("openfsd.voice.two", "Two frames", 8, nil, 0x02),
    vo_fpairs = ProtoField.uint8("openfsd.voice.pairs", "Radios heard on - 1", base.DEC, nil, 0x1c),
    vo_fcoupled = ProtoField.bool("openfsd.voice.coupled", "Through cross-coupling", 8, nil, 0x20),
    vo_gen = ProtoField.uint8("openfsd.voice.gen", "RADIO_SET generation"),
    vo_mask = ProtoField.uint32("openfsd.voice.radios", "Radios (mask)", base.HEX),
    vo_radio = ProtoField.uint8("openfsd.voice.radio", "Radio"),
    vo_snr = ProtoField.uint8("openfsd.voice.quality", "Signal"),
    vo_tx = ProtoField.uint16("openfsd.voice.tx", "Transmission"),
    vo_seq = ProtoField.uint16("openfsd.voice.seq", "Sequence"),
    vo_frame = ProtoField.bytes("openfsd.voice.frame", "Opus frame"),
}

-- One field per catalog field: openfsd.<message>.<field> (lists:
-- openfsd.<message>.<list>.<field>), so every value can be filtered on.
local MF = {}

local function catalog_field(abbr, label, f, vs)
    local t = f.t
    if t == "u8" or t == "u16" or t == "u32" or t == "vu" then
        return ProtoField.uint32(abbr, label, base.DEC, vs)
    elseif t == "flags8" then
        return ProtoField.uint8(abbr, label, base.HEX)
    elseif t == "u64" then
        return ProtoField.uint64(abbr, label, base.HEX)
    elseif t == "vu64" then
        return ProtoField.uint64(abbr, label, f.n == "caps" and base.HEX or base.DEC)
    elseif t == "i32" then
        return ProtoField.int32(abbr, label)
    elseif t == "str" or t == "dest" then
        return ProtoField.string(abbr, label)
    elseif t == "bytes" or t == "fix" then
        return ProtoField.bytes(abbr, label)
    elseif t == "list" then
        return ProtoField.uint32(abbr, label .. " (count)")
    end
end

local field_list = {}
for _, f in pairs(F) do field_list[#field_list + 1] = f end
for num, m in pairs(CATALOG) do
    local lname = m.name:lower()
    MF[num] = {}
    for _, f in ipairs(m.fields) do
        local key = m.name .. "." .. f.n
        local pf = catalog_field("openfsd." .. lname .. "." .. f.n, f.n, f, FIELD_VALUES[key])
        MF[num][f.n] = pf
        field_list[#field_list + 1] = pf
        if f.sub then
            for _, s in ipairs(f.sub) do
                local spf = catalog_field("openfsd." .. lname .. "." .. f.n .. "." .. s.n, s.n, s, nil)
                MF[num][f.n .. "." .. s.n] = spf
                field_list[#field_list + 1] = spf
            end
        end
    end
end
openfsd.fields = field_list

local E = {
    nokey = ProtoExpert.new("openfsd.nokey", "No key for this connection (set the key log file)",
        expert.group.DECRYPTION, expert.severity.NOTE),
    badtag = ProtoExpert.new("openfsd.badtag", "Authentication failed (wrong key or packet number, or forged)",
        expert.group.DECRYPTION, expert.severity.WARN),
    malformed = ProtoExpert.new("openfsd.malformed", "Malformed", expert.group.MALFORMED, expert.severity.ERROR),
    retrans = ProtoExpert.new("openfsd.retransmission", "Stream data already received (retransmission)",
        expert.group.SEQUENCE, expert.severity.NOTE),
    close = ProtoExpert.new("openfsd.close", "Connection closed", expert.group.SEQUENCE, expert.severity.CHAT),
    error = ProtoExpert.new("openfsd.error", "Server error", expert.group.RESPONSE_CODE, expert.severity.WARN),
}
openfsd.experts = { E.nokey, E.badtag, E.malformed, E.retrans, E.close, E.error }

-- ---------------------------------------------------------------------------
-- helpers (positions are 1-based string indexes; tvb offsets are pos - 1)

local function u64(v)
    return UInt64.fromhex(string.format("%016x", v))
end

local function tohex(s)
    return (s:gsub(".", function(c) return string.format("%02x", c:byte()) end))
end

-- QUIC varint (transport): value, next position; nil if truncated.
local function qv(s, pos, limit)
    limit = limit or #s
    local b = s:byte(pos)
    if b == nil or pos > limit then return nil end
    local n = 1 << (b >> 6)
    if pos + n - 1 > limit then return nil end
    local v = b & 0x3f
    for i = 1, n - 1 do v = (v << 8) | s:byte(pos + i) end
    return v, pos + n
end

-- Unsigned LEB128 (application messages and motion bodies), minimal only.
local function leb(s, pos, limit, maxbytes)
    limit = limit or #s
    local v, shift = 0, 0
    for i = 0, (maxbytes or 10) - 1 do
        local p = pos + i
        if p > limit then return nil end
        local b = s:byte(p)
        v = v | ((b & 0x7f) << shift)
        if b < 0x80 then
            if i > 0 and b == 0 then return nil end
            return v, p + 1
        end
        shift = shift + 7
    end
    return nil
end

local function unzig(v)
    return (v >> 1) ~ -(v & 1)
end

local function s32(v)
    v = v & 0xffffffff
    if v >= 0x80000000 then v = v - 0x100000000 end
    return v
end

local function fmt_us(v)
    if v > 946684800 * 1000000 and v < 4102444800 * 1000000 then
        return string.format("%d µs (%s.%06d UTC)", v, os.date("!%Y-%m-%d %H:%M:%S", v // 1000000), v % 1000000)
    end
    return string.format("%d µs", v)
end

-- ---------------------------------------------------------------------------
-- state (reset on every (re)load of the capture)

local keys = {}         -- dcid hex -> ByteArray key
local keylog_size = -1  -- size of the key log when last read
local largest = {}      -- dcid hex -> largest packet number received
local cache = {}        -- frame number -> { pn, plain, msgs = {[frame idx] = {...}}, ... }
local streams = {}      -- dcid hex -> reassembly state
local handles = {}      -- dcid hex -> { [handle] = label }
local conns = {}        -- client CID hex -> { server CID hex, n }
local nconns = 0
local cid_side = {}     -- CID hex -> "client" or "server" (learned from the handshake)

local function keylog_path()
    local p = openfsd.prefs.keylog or ""
    if p:sub(1, 1) == "~" then p = (os.getenv("HOME") or "") .. p:sub(2) end
    return p
end

local function load_keys(force)
    local path = keylog_path()
    if path == "" then return end
    local f = io.open(path, "rb")
    if f == nil then return end
    local size = f:seek("end")
    if not force and size == keylog_size then
        f:close()
        return
    end
    f:seek("set", 0)
    for line in f:lines() do
        local cid, key = line:match("^OPENFSD_V2%s+(%x+)%s+(%x+)")
        if cid and #cid == 16 and #key == 64 then
            keys[cid:lower()] = ByteArray.new(key)
        end
    end
    keylog_size = size
    f:close()
end

local function key_for(cid)
    local k = keys[cid]
    if k == nil then
        load_keys(false)
        k = keys[cid]
    end
    return k
end

function openfsd.init()
    keys, keylog_size = {}, -1
    largest, cache, streams, handles, conns, nconns, cid_side = {}, {}, {}, {}, {}, 0, {}
    load_keys(true)
end

-- RFC 9000 appendix A.3
local function pn_decode(lg, truncated, pn_len)
    local expected = lg + 1
    local win = 1 << (pn_len * 8)
    local hwin = win // 2
    local cand = (expected & ~(win - 1)) | truncated
    if cand <= expected - hwin and cand < (1 << 62) - win then
        return cand + win
    elseif cand > expected + hwin and cand >= win then
        return cand - win
    end
    return cand
end

local function decrypt(key, pn, header, ct, tag)
    local nonce = ByteArray.new(string.format("00000000%s", tohex(string.pack("<I8", pn))))
    local c = GcryptCipher.open(GCRY_CIPHER_CHACHA20, GCRY_CIPHER_MODE_POLY1305, 0)
    c:setkey(key)
    c:setiv(nonce)
    c:authenticate(ByteArray.new(header, true))
    local plain = c:decrypt(nil, ByteArray.new(ct, true))
    if c:checktag(ByteArray.new(tag, true)) ~= 0 then return nil end
    return plain:raw()
end

-- ---------------------------------------------------------------------------
-- frames: parse into tables (no tree), so the first pass can track streams

local function parse_frames(p)
    local out, pos, n = {}, 1, #p
    while pos <= n do
        local t = p:byte(pos)
        local f = { t = t, s = pos, items = {} }
        local function item(field, a, b, value) f.items[#f.items + 1] = { field, a, b - a, value } end
        local q = pos + 1
        local function var(field, conv)
            local v, nx = qv(p, q)
            if v == nil then error("truncated frame") end
            item(field, q, nx, conv and conv(v) or u64(v))
            q = nx
            return v
        end
        if t == 0x00 then
            while q <= n and p:byte(q) == 0 do q = q + 1 end
            item(F.pad_count, pos, q, q - pos)
        elseif t == 0x01 then
            -- PING: nothing
        elseif t == 0x02 then
            local largest_v = var(F.ack_largest)
            local delay = var(F.ack_delay, function(v) return u64(v << 3) end)
            local cs = q
            local count = qv(p, q)
            if count == nil then error("truncated frame") end
            local _, nx = qv(p, q); q = nx
            local hi = largest_v
            local first, nx2 = qv(p, q)
            if first == nil then error("truncated frame") end
            q = nx2
            local ranges = { string.format("%d–%d", hi - first, hi) }
            local lo = hi - first
            for _ = 1, count do
                local gap, nx3 = qv(p, q)
                if gap == nil then error("truncated frame") end
                local r, nx4 = qv(p, nx3)
                if r == nil then error("truncated frame") end
                q = nx4
                hi = lo - gap - 2
                lo = hi - r
                ranges[#ranges + 1] = lo == hi and tostring(hi) or string.format("%d–%d", lo, hi)
            end
            item(F.ack_ranges, cs, q, table.concat(ranges, ", "))
            f.summary = string.format("ACK %d", largest_v)
            f.delay = delay
        elseif t == 0x03 then
            local off = var(F.stream_off)
            local len = var(F.stream_len)
            if q + len - 1 > n then error("truncated STREAM") end
            item(F.stream_data, q, q + len, nil)
            f.off, f.len, f.data = off, len, p:sub(q, q + len - 1)
            q = q + len
        elseif t == 0x04 or t == 0x0c then -- VOICE has DATAGRAM's layout
            local dt = p:byte(q)
            if dt == nil then error("truncated DATAGRAM") end
            item(F.dgram_type, q, q + 1, dt)
            q = q + 1
            local len = var(F.dgram_len)
            if q + len - 1 > n then error("truncated DATAGRAM") end
            f.dtype, f.bs, f.be = dt, q, q + len
            q = q + len
        elseif t == 0x05 then
            var(F.t1, fmt_us)
        elseif t == 0x06 then
            var(F.t1, fmt_us); var(F.t2, fmt_us); var(F.t3, fmt_us)
        elseif t == 0x07 then
            local code = var(F.close_code)
            local len = var(F.stream_len)
            if q + len - 1 > n then error("truncated CLOSE") end
            item(F.close_reason, q, q + len, p:sub(q, q + len - 1))
            f.code, f.reason = code, p:sub(q, q + len - 1)
            q = q + len
        elseif t == 0x08 then
            local len = var(F.stream_len)
            if q + len - 1 > n then error("truncated RESUME_TOKEN") end
            item(F.resume, q, q + len, nil)
            q = q + len
        elseif t == 0x09 or t == 0x0a then
            if q + 7 > n then error("truncated PATH frame") end
            item(F.path, q, q + 8, nil)
            q = q + 8
        elseif t == 0x0b then
            var(F.af_seq); var(F.af_thr)
        else
            error(string.format("unknown frame type 0x%02x", t))
        end
        f.e = q
        out[#out + 1] = f
        pos = q
    end
    return out
end

-- Reliable stream: add a STREAM frame's bytes, return the messages it
-- completes ({ s = bytes, off = stream offset }) and what is left pending.
local function stream_add(st, off, data)
    local result = { msgs = {} }
    local stop = off + #data
    if stop <= st.next then
        result.dup = true
        return result
    end
    if off < st.next then
        data = data:sub(st.next - off + 1)
        off = st.next
    end
    st.chunks[off] = (st.chunks[off] and #st.chunks[off] >= #data) and st.chunks[off] or data
    local progressed = true
    while progressed do
        progressed = false
        for o, d in pairs(st.chunks) do
            if o <= st.next then
                if o + #d > st.next then
                    st.buf = st.buf .. d:sub(st.next - o + 1)
                    st.next = o + #d
                end
                st.chunks[o] = nil
                progressed = true
            end
        end
    end
    while true do
        local len, nx = qv(st.buf, 1)
        if len == nil or nx - 1 + len > #st.buf then break end
        result.msgs[#result.msgs + 1] = { s = st.buf:sub(nx, nx + len - 1), off = st.base + nx - 1 }
        st.base = st.base + nx - 1 + len
        st.buf = st.buf:sub(nx + len)
    end
    result.pending = #st.buf
    return result
end

-- ---------------------------------------------------------------------------
-- application messages

local function render_dest(s, pos, limit)
    local kind = s:byte(pos)
    if kind == nil then error("truncated dest") end
    pos = pos + 1
    local name = DEST_KINDS[kind] or string.format("kind %d", kind)
    if kind == 1 then
        if pos + 7 > limit then error("truncated dest") end
        return string.format("SESSION 0x%s", tohex(s:sub(pos, pos + 7))), pos + 8
    elseif kind == 6 then
        local count, nx = leb(s, pos, limit)
        if count == nil then error("truncated dest") end
        pos = nx
        local fr = {}
        for _ = 1, count do
            local k, nx2 = leb(s, pos, limit)
            if k == nil then error("truncated dest") end
            fr[#fr + 1] = string.format("%d.%03d", k // 1000, k % 1000)
            pos = nx2
        end
        return "FREQUENCY " .. table.concat(fr, " & "), pos
    end
    return name, pos
end

-- Decode `fields` of message `mname` (catalog number `num`) from s[pos..limit].
-- Returns the next position and a table of decoded values.
local function dissect_fields(num, mname, fields, prefix, s, pos, limit, tvb, tree)
    local vals = {}
    for _, f in ipairs(fields) do
        local key = prefix .. f.n
        local pf = MF[num][key]
        local start = pos
        local t = f.t
        local v, disp
        local function need(k) if pos + k - 1 > limit then error("truncated " .. key) end end
        if t == "u8" or t == "flags8" then
            need(1); v = s:byte(pos); pos = pos + 1
        elseif t == "u16" then
            need(2); v = string.unpack(">I2", s, pos); pos = pos + 2
        elseif t == "u32" then
            need(4); v = string.unpack(">I4", s, pos); pos = pos + 4
        elseif t == "i32" then
            need(4); v = string.unpack(">i4", s, pos); pos = pos + 4
        elseif t == "u64" then
            need(8); v = string.unpack(">I8", s, pos); pos = pos + 8
        elseif t == "vu" or t == "vu64" then
            local nx
            v, nx = leb(s, pos, limit)
            if v == nil then error("bad varint in " .. key) end
            pos = nx
        elseif t == "str" or t == "bytes" then
            local len, nx = leb(s, pos, limit)
            if len == nil then error("bad length in " .. key) end
            if len < f.lo or len > f.hi then error(string.format("%s: length %d outside %d..%d", key, len, f.lo, f.hi)) end
            pos = nx
            need(len)
            v = s:sub(pos, pos + len - 1)
            pos = pos + len
        elseif t == "fix" then
            need(f.len); v = s:sub(pos, pos + f.len - 1); pos = pos + f.len
        elseif t == "dest" then
            v, pos = render_dest(s, pos, limit)
        elseif t == "list" then
            local count, nx = leb(s, pos, limit)
            if count == nil then error("bad count in " .. key) end
            if count < f.lo or count > f.hi then error(string.format("%s: count %d outside %d..%d", key, count, f.lo, f.hi)) end
            pos = nx
            local lt = tree:add(pf, tvb:range(start - 1, pos - start), count)
            local items = {}
            for i = 1, count do
                local is = pos
                local it = lt:add(openfsd, tvb:range(pos - 1, 0), string.format("%s[%d]", f.n, i - 1))
                local sub
                pos, sub = dissect_fields(num, mname, f.sub, f.n .. ".", s, pos, limit, tvb, it)
                it:set_len(pos - is)
                local parts = {}
                for _, sf in ipairs(f.sub) do
                    local sv = sub[sf.n]
                    if type(sv) == "string" and sf.t ~= "str" then sv = tohex(sv) end
                    parts[#parts + 1] = sf.n .. "=" .. tostring(sv)
                end
                it:append_text(": " .. table.concat(parts, " "))
                items[i] = sub
            end
            vals[f.n] = items
            goto continue
        end
        vals[f.n] = v
        do
            local range = tvb:range(start - 1, pos - start)
            local full = mname .. "." .. key
            if SECRET_FIELDS[full] and not openfsd.prefs.show_secrets then
                tree:add(openfsd, range, string.format("%s: <%d bytes hidden: see Preferences > Show login secrets>", f.n, #v))
            elseif t == "u64" or t == "vu64" then
                local item = tree:add(pf, range, u64(v))
                if t == "u64" and v == 0 then item:append_text(" (none / server)") end
            elseif t == "str" or t == "dest" then
                tree:add(pf, range, v)
            elseif t == "bytes" or t == "fix" then
                tree:add(pf, range)
            elseif v > 0xffffffff then
                tree:add_proto_expert_info(E.malformed, key .. " exceeds 32 bits")
            else
                tree:add(pf, range, v)
            end
        end
        ::continue::
    end
    return pos, vals
end

-- A short description for the Info column.
local function msg_summary(name, v)
    local function q(s) return s and ('"' .. (#s > 40 and s:sub(1, 40) .. "…" or s) .. '"') or "" end
    if name == "LOGIN" and v.label then
        return string.format("LOGIN %s cid %s (%s, %s)", v.label, v.cid or "?", ROLE[v.role] or "?", AUTH[v.auth] or "?")
    elseif name == "LOGIN_RESULT" and v.result then
        if v.result == 0 then return string.format("LOGIN_RESULT ok session %016x", v.session or 0) end
        return "LOGIN_RESULT " .. (ERRORS[v.result] or tostring(v.result)) .. " " .. q(v.message)
    elseif name == "ERROR" and v.code then
        return "ERROR " .. (ERRORS[v.code] or tostring(v.code)) .. (v.param and v.param ~= "" and (" " .. v.param) or "")
    elseif name == "TEXT" and v.text then
        return "TEXT " .. (v.to or "") .. " " .. q(v.text)
    elseif name == "HANDLE_BIND" and v.label then
        return string.format("HANDLE_BIND #%d=%s", v.handle or 0, v.label)
    elseif name == "SESSION_NAME" and v.label then
        return "SESSION_NAME " .. v.label
    elseif name == "PRESSURE_DELTA" and v.delta_ft then
        return string.format("PRESSURE_DELTA %+d ft", tonumber(v.delta_ft) or 0)
    elseif name == "GROUND" and v.ground_ft then
        return tonumber(v.known) == 1 and string.format("GROUND %d ft", tonumber(v.ground_ft) or 0) or "GROUND none"
    elseif name == "VOICE_TALK" and v.tx then
        return string.format("VOICE_TALK tx %d %s", v.tx, v.on == 1 and "begins" or "ended")
    elseif name == "VOICE_STATE" and v.state then
        return "VOICE_STATE " .. (VOICE_STATES[v.state] or tostring(v.state))
    elseif name == "HANDLE_UNBIND" and v.handle then
        return string.format("HANDLE_UNBIND #%d", v.handle)
    elseif name == "SERVER_INFO" and v.software then
        return "SERVER_INFO " .. q(v.software)
    elseif name == "SERVER_NOTICE" and v.text then
        return "SERVER_NOTICE " .. q(v.text)
    elseif name == "TUNNEL" then
        for _, x in pairs(v) do
            if type(x) == "string" and #x > 2 then return "TUNNEL " .. q(x) end
        end
    end
    return name
end

-- Dissect one reassembled message (its own tvb). `dcid` names the stream it
-- arrived on, so HANDLE_BIND labels can name the handles of later STATEs.
local function dissect_message(m, tree, dcid, first_pass)
    local tvb = ByteArray.new(m.s, true):tvb("openfsd message @" .. m.off)
    local s, limit = m.s, #m.s
    local mt = tree:add(F.msg, tvb:range(0, limit))
    local typ, pos = leb(s, 1, limit)
    if typ == nil then
        mt:add_proto_expert_info(E.malformed, "bad message type")
        return "?"
    end
    local def = CATALOG[typ]
    mt:add(F.msg_type, tvb:range(0, pos - 1), typ)
    if def == nil then
        mt:set_text(string.format("Message type 0x%02x (unknown), %d bytes", typ, limit))
        return string.format("MSG_0x%02x", typ)
    end
    mt:add(F.msg_name, tvb:range(0, pos - 1), def.name)
    local ok, nx, vals = pcall(dissect_fields, typ, def.name, def.fields, "", s, pos, limit, tvb, mt)
    local summary = def.name
    if not ok then
        mt:add_proto_expert_info(E.malformed, tostring(nx))
    else
        if nx <= limit then mt:add(F.msg_ext, tvb:range(nx - 1, limit - nx + 1)) end
        summary = msg_summary(def.name, vals)
        if first_pass and def.name == "HANDLE_BIND" and vals.handle and vals.label then
            handles[dcid] = handles[dcid] or {}
            handles[dcid][vals.handle] = vals.label
        end
        if def.name == "ERROR" or (def.name == "LOGIN_RESULT" and vals.result ~= 0) then
            mt:add_proto_expert_info(E.error, summary)
        end
    end
    mt:set_text(string.format("%s (%s, %d bytes, stream offset %d)", summary, def.dir, limit, m.off))
    return summary
end

-- ---------------------------------------------------------------------------
-- motion datagrams (docs/protocol-v2-motion.md: little-endian, LEB128, zigzag)

local function deg_lat(v) return v * 360.0 / 4294967296.0 - 90.0 end
local function deg_lon(v)
    local d = v * 360.0 / 4294967296.0
    if d >= 180.0 then d = d - 360.0 end
    return d
end
local function deg16(v) return v * 360.0 / 65536.0 end
local function deg_rate(v) return v * 360.0 / 524288.0 end

local function dissect_state(p, pos, limit, tvb, tree, dcid)
    local tree_cur
    local function need(k) if pos + k - 1 > limit then error("truncated STATE") end end
    local function lv(maxb)
        local v, nx = leb(p, pos, limit, maxb or 5)
        if v == nil then error("bad varint in STATE") end
        local s = pos
        pos = nx
        return v, s
    end
    local function zzf(field, conv)
        local v, s = lv()
        v = unzig(v)
        tree_cur:add(field, tvb:range(s - 1, pos - s), conv and conv(v) or v)
        return v
    end
    need(5)
    local tref = string.unpack("<I4", p, pos)
    tree:add(F.st_tref, tvb:range(pos - 1, 4), tref)
    local count = p:byte(pos + 4)
    tree:add(F.st_count, tvb:range(pos + 3, 1), count)
    pos = pos + 5
    local labels = {}
    for _ = 1, count do
        local rs = pos
        local rt = tree:add(F.st_rec, tvb:range(pos - 1, 0))
        tree_cur = rt
        local handle, hs = lv(3)
        rt:add(F.st_handle, tvb:range(hs - 1, pos - hs), handle)
        local label = handle == 0 and "own aircraft" or (handles[dcid] and handles[dcid][handle])
        if label then rt:add(F.st_label, tvb:range(hs - 1, pos - hs), label) end
        need(3)
        local hdr = p:byte(pos)
        local ht = rt:add(F.st_hdr, tvb:range(pos - 1, 1), hdr)
        for _, fl in ipairs({ F.st_kind, F.st_fdelta, F.st_fdisc, F.st_fground, F.st_fpaused, F.st_fteleport }) do
            ht:add(fl, tvb:range(pos - 1, 1))
        end
        local kind, delta, disc, ground = hdr & 3, hdr & 4 ~= 0, hdr & 8 ~= 0, hdr & 16 ~= 0
        pos = pos + 1
        local seq = string.unpack("<I2", p, pos)
        rt:add(F.st_seq, tvb:range(pos - 1, 2), seq)
        pos = pos + 2
        if delta then
            need(1)
            rt:add(F.st_back, tvb:range(pos - 1, 1), p:byte(pos))
            pos = pos + 1
        end
        local off, os_ = lv()
        rt:add(F.st_t0, tvb:range(os_ - 1, pos - os_), (tref + unzig(off)) & 0xffffffff)
        local text
        if not delta then
            need(13)
            local lat, lon = string.unpack("<I4", p, pos), string.unpack("<I4", p, pos + 4)
            rt:add(F.st_lat, tvb:range(pos - 1, 4), deg_lat(lat))
            rt:add(F.st_lon, tvb:range(pos + 3, 4), deg_lon(lon))
            local alt = string.unpack("<i3", p, pos + 8)
            rt:add(F.st_alt, tvb:range(pos + 7, 3), alt):append_text(string.format(" (%.0f ft)", alt / 30.48))
            local hdg = string.unpack("<I2", p, pos + 11)
            rt:add(F.st_hdg, tvb:range(pos + 10, 2), deg16(hdg))
            pos = pos + 13
            zzf(F.st_pitch, deg16)
            zzf(F.st_bank, deg16)
            local gs
            if kind >= 1 then
                local vn = zzf(F.st_vn)
                local ve = zzf(F.st_ve)
                gs = math.sqrt(vn * vn + ve * ve) / 51.4444
                if not ground then zzf(F.st_vu) end
            end
            if kind >= 2 then zzf(F.st_yaw, deg_rate) end
            if kind == 3 then
                zzf(F.st_acc_along)
                if not ground then zzf(F.st_acc_vert) end
                zzf(F.st_roll, deg_rate)
                zzf(F.st_pitchr, deg_rate)
            end
            text = string.format("%.5f %.5f %.0f ft hdg %03.0f%s", deg_lat(lat), deg_lon(lon), alt / 30.48,
                deg16(hdg), gs and string.format(" %.0f kt", gs) or "")
        else
            local mask, ms = lv()
            rt:add(F.st_mask, tvb:range(ms - 1, pos - ms), mask)
            local parts = {}
            for bit = 0, 13 do
                if mask & (1 << bit) ~= 0 then
                    local v, s = lv()
                    v = unzig(v)
                    rt:add(F.st_resid, tvb:range(s - 1, pos - s), string.format("%s %+d", DELTA_BITS[bit + 1], v))
                    parts[#parts + 1] = DELTA_BITS[bit + 1]
                end
            end
            text = "delta" .. (#parts > 0 and (" " .. table.concat(parts, ",")) or "")
        end
        if disc then
            need(6)
            rt:add(F.st_lights, tvb:range(pos - 1, 1), p:byte(pos))
            rt:add(F.st_config, tvb:range(pos, 1), p:byte(pos + 1))
            rt:add(F.st_flaps, tvb:range(pos + 1, 1), p:byte(pos + 2))
            rt:add(F.st_engines, tvb:range(pos + 2, 1), p:byte(pos + 3))
            local x = string.unpack("<I2", p, pos + 4)
            local sq = string.format("%04o", x & 0xfff)
            rt:add(F.st_squawk, tvb:range(pos + 3, 2), sq)
            rt:add(F.st_xmode, tvb:range(pos + 3, 2), (x >> 12) & 3)
            text = text .. " sq " .. sq
            pos = pos + 6
        end
        rt:set_len(pos - rs)
        local who = label or string.format("#%d", handle)
        rt:set_text(string.format("%s %s seq %d: %s%s", who, KINDS[kind], seq, text, ground and " (ground)" or ""))
        labels[#labels + 1] = who
    end
    if pos <= limit then error("trailing bytes in STATE") end
    return labels
end

local function dissect_demand(p, pos, limit, tvb, tree)
    local count = p:byte(pos)
    if count == nil then error("truncated DEMAND") end
    tree:add(F.dm_count, tvb:range(pos - 1, 1), count)
    pos = pos + 1
    for _ = 1, count do
        local es = pos
        local et = tree:add(F.dm_entry, tvb:range(pos - 1, 0))
        local function lvf(field)
            local v, nx = leb(p, pos, limit, 5)
            if v == nil then error("bad varint in DEMAND") end
            et:add(field, tvb:range(pos - 1, nx - pos), v)
            pos = nx
            return v
        end
        local handle = lvf(F.dm_handle)
        if pos + 3 > limit then error("truncated DEMAND") end
        local seq = string.unpack("<I2", p, pos)
        et:add(F.dm_seq, tvb:range(pos - 1, 2), seq)
        local tier = p:byte(pos + 2)
        et:add(F.dm_tier, tvb:range(pos + 1, 1), tier)
        et:add(F.dm_flags, tvb:range(pos + 2, 1), p:byte(pos + 3))
        pos = pos + 4
        local ceil = lvf(F.dm_ceiling)
        local posb = lvf(F.dm_pos)
        lvf(F.dm_att); lvf(F.dm_onset_rate); lvf(F.dm_onset_acc)
        local refresh = lvf(F.dm_refresh)
        et:set_len(pos - es)
        et:set_text(string.format("Demand handle %d seq %d: tier %s, ≤ %.2f Hz, ±%d cm, refresh %d ms",
            handle, seq, TIERS[tier] or tostring(tier), ceil / 1000.0, posb, refresh))
    end
end

-- ---------------------------------------------------------------------------
-- voice (docs/protocol-v2-voice.md: little-endian). A client's body and a
-- server's differ in what comes before seq, so the direction must be known.

local function voice_snr(q) return 6.0 + (q - 26) * 34.0 / 229.0 end

local function dissect_voice(p, pos, limit, tvb, tree, from_server)
    local function need(k) if pos + k - 1 > limit then error("truncated VOICE") end end
    need(1)
    local flags = p:byte(pos)
    local ft = tree:add(F.vo_flags, tvb:range(pos - 1, 1), flags)
    for _, fl in ipairs({ F.vo_fend, F.vo_ftwo, F.vo_fpairs, F.vo_fcoupled }) do ft:add(fl, tvb:range(pos - 1, 1)) end
    if flags & (from_server and 0xc0 or 0xfc) ~= 0 then error("reserved VOICE flags set") end
    if flags & 3 == 3 then error("VOICE END with frames") end
    pos = pos + 1
    local text
    if from_server then
        local count = ((flags >> 2) & 7) + 1
        local on, seen = {}, {}
        need(2 * count + 2)
        for _ = 1, count do
            local r, q = p:byte(pos), p:byte(pos + 1)
            if r > 31 or q < 26 or seen[r] then error("bad radio or signal in VOICE") end
            seen[r] = true
            tree:add(F.vo_radio, tvb:range(pos - 1, 1), r)
            tree:add(F.vo_snr, tvb:range(pos, 1), q):append_text(string.format(" (%.1f dB)", voice_snr(q)))
            on[#on + 1] = string.format("%d at %.0f dB", r, voice_snr(q))
            pos = pos + 2
        end
        local tx = string.unpack("<I2", p, pos)
        if tx == 0 then error("VOICE transmission 0") end
        tree:add(F.vo_tx, tvb:range(pos - 1, 2), tx)
        pos = pos + 2
        text = string.format("tx %d on radio %s%s", tx, table.concat(on, ", "), flags & 0x20 ~= 0 and " (coupled)" or "")
    else
        need(1)
        tree:add(F.vo_gen, tvb:range(pos - 1, 1), p:byte(pos))
        local mask, nx = leb(p, pos + 1, limit, 5)
        if mask == nil or mask == 0 or mask > 0xffffffff then error("bad radio mask in VOICE") end
        tree:add(F.vo_mask, tvb:range(pos, nx - pos - 1), mask)
        pos = nx
        local on = {}
        for r = 0, 31 do if mask & (1 << r) ~= 0 then on[#on + 1] = tostring(r) end end
        text = "on radio " .. table.concat(on, ", ")
    end
    need(2)
    local seq = string.unpack("<I2", p, pos)
    tree:add(F.vo_seq, tvb:range(pos - 1, 2), seq)
    pos = pos + 2
    local function frame(n)
        if n < 1 or n > 160 then error("bad frame length in VOICE") end
        need(n)
        tree:add(F.vo_frame, tvb:range(pos - 1, n))
        pos = pos + n
    end
    if flags & 1 ~= 0 then
        if pos <= limit then error("trailing bytes in VOICE") end
        return string.format("%s seq %d END", text, seq)
    end
    if flags & 2 ~= 0 then
        local n, nx = leb(p, pos, limit, 2)
        if n == nil then error("bad frame length in VOICE") end
        pos = nx
        frame(n)
    end
    frame(limit - pos + 1)
    return string.format("%s seq %s", text, flags & 2 ~= 0 and string.format("%d+%d", seq, (seq + 1) & 0xffff) or seq)
end

-- ---------------------------------------------------------------------------
-- packets

local function dissect_long(tvb, pinfo, tree)
    local s = tvb:raw()
    local n = #s
    local b0 = s:byte(1)
    local typ = b0 & 3
    tree:add(F.form, tvb:range(0, 1), "long")
    tree:add(F.long_type, tvb:range(0, 1))
    tree:add(F.version, tvb:range(1, 4))
    tree:add(F.dcid, tvb:range(5, 8))
    tree:add(F.scid, tvb:range(13, 8))
    local dcid, scid = tohex(s:sub(6, 13)), tohex(s:sub(14, 21))
    local info = LONG_TYPES[typ]
    if typ == 0 then
        local tl = s:byte(22)
        tree:add(F.token_len, tvb:range(21, 1))
        if tl > 0 then tree:add(F.token, tvb:range(22, tl)) end
        local mpos = 23 + tl
        local ml = string.unpack(">I2", s, mpos)
        tree:add(F.noise_len, tvb:range(mpos - 1, 2))
        if ml > 0 then
            local nt = tree:add(openfsd, tvb:range(mpos + 1, ml), "Noise IK message 1 (-> e, es, s, ss)")
            nt:add(F.noise_e, tvb:range(mpos + 1, 32))
            if ml >= 80 then
                nt:add(F.noise_s, tvb:range(mpos + 33, 48))
                if ml > 80 then nt:add(F.noise_payload, tvb:range(mpos + 81, ml - 80)) end
            end
        end
        local pad = n - (mpos + 1 + ml)
        if pad > 0 then tree:add(F.padding, tvb:range(mpos + 1 + ml, pad), pad) end
        cid_side[scid] = "client"
        info = tl == 0 and "INITIAL (no token)" or ml == 0 and "INITIAL (knock)" or "INITIAL (token, Noise message 1)"
        info = info .. " client CID " .. scid
    elseif typ == 1 then
        local tl = s:byte(22)
        tree:add(F.token_len, tvb:range(21, 1))
        if tl > 0 then
            local tt = tree:add(F.token, tvb:range(22, tl))
            if tl == 21 or tl == 29 then -- 29: with the server's mark behind the MAC
                tt:add(F.cookie_key, tvb:range(22, 1))
                tt:add(F.cookie_ts, tvb:range(23, 4))
                tt:add(F.cookie_mac, tvb:range(27, 16))
            end
        end
        info = "RETRY (cookie) to " .. dcid
    elseif typ == 2 then
        local ml = string.unpack(">I2", s, 22)
        tree:add(F.noise_len, tvb:range(21, 2))
        local nt = tree:add(openfsd, tvb:range(23, ml), "Noise IK message 2 (<- e, ee, se)")
        nt:add(F.noise_e, tvb:range(23, 32))
        if ml > 32 then nt:add(F.noise_payload, tvb:range(55, ml - 32)) end
        cid_side[dcid], cid_side[scid] = "client", "server"
        info = string.format("HANDSHAKE client %s server %s", dcid, scid)
        if not pinfo.visited and conns[dcid] == nil then
            nconns = nconns + 1
            conns[dcid] = { server = scid, n = nconns }
        end
        if conns[dcid] then info = string.format("HANDSHAKE #%d client %s server %s", conns[dcid].n, dcid, scid) end
    else
        local count = s:byte(22)
        for i = 0, count - 1 do tree:add(F.versions, tvb:range(22 + 4 * i, 4)) end
        info = "VERSION"
    end
    return info
end

-- The server has no connection with this ID (its own: the one that the
-- client's packet named).
local function dissect_unknown(tvb, _, tree)
    if tvb:len() ~= 9 or tvb:range(0, 1):uint() ~= 0xc0 then error("not an UNKNOWN packet") end
    tree:add(F.form, tvb:range(0, 1), "unknown connection")
    tree:add(F.dcid, tvb:range(1, 8))
    return "UNKNOWN connection " .. tohex(tvb:range(1, 8):raw())
end

local function dissect_short(tvb, pinfo, tree, dir)
    local s = tvb:raw()
    local n = #s
    local pnl = (s:byte(1) & 3) + 1
    tree:add(F.form, tvb:range(0, 1), "short")
    tree:add(F.pn_len, tvb:range(0, 1))
    tree:add(F.dcid, tvb:range(1, 8))
    local hl = 9 + pnl
    if n < hl + 17 then
        tree:add_proto_expert_info(E.malformed, "short packet too small")
        return "short (malformed)"
    end
    local dcid = tohex(s:sub(2, 9))
    local trunc = 0
    for i = 10, 9 + pnl do trunc = (trunc << 8) | s:byte(i) end
    tree:add(F.pn_trunc, tvb:range(9, pnl), trunc)
    local ent = cache[pinfo.number]
    if ent == nil and not pinfo.visited then
        local key = key_for(dcid)
        if key then
            local pn = pn_decode(largest[dcid] or -1, trunc, pnl)
            local plain = decrypt(key, pn, s:sub(1, hl), s:sub(hl + 1, n - 16), s:sub(n - 15))
            if plain then
                if pn > (largest[dcid] or -1) then largest[dcid] = pn end
                ent = { pn = pn, plain = plain, msgs = {}, dup = {}, pending = {}, err = nil }
                local ok, frames = pcall(parse_frames, plain)
                if ok then
                    for i, f in ipairs(frames) do
                        if f.t == 0x03 then
                            streams[dcid] = streams[dcid] or { next = 0, base = 0, buf = "", chunks = {} }
                            local r = stream_add(streams[dcid], f.off, f.data)
                            ent.msgs[i], ent.dup[i], ent.pending[i] = r.msgs, r.dup, r.pending
                            for _, m in ipairs(r.msgs) do
                                -- record HANDLE_BIND labels now, in capture order
                                local typ, mp = leb(m.s, 1)
                                if typ == 0x10 then
                                    local h = leb(m.s, mp)
                                    local lpos = select(2, leb(m.s, mp)) + 8 + 1 + 1
                                    local ll, lp2 = leb(m.s, lpos)
                                    if h and ll then
                                        handles[dcid] = handles[dcid] or {}
                                        handles[dcid][h] = m.s:sub(lp2, lp2 + ll - 1)
                                    end
                                end
                            end
                        end
                    end
                end
            else
                ent = { fail = true, pn = pn }
            end
        else
            ent = { nokey = true }
        end
        cache[pinfo.number] = ent
    end
    if ent == nil or ent.nokey then
        tree:add(F.decrypted, tvb:range(0, 0), 0)
        tree:add(F.ciphertext, tvb:range(hl, n - hl - 16))
        tree:add(F.tag, tvb:range(n - 16, 16))
        tree:add_proto_expert_info(E.nokey)
        return string.format("short dcid %s (encrypted, no key)", dcid)
    end
    tree:add(F.pn, tvb:range(9, pnl), u64(ent.pn))
    if ent.fail then
        tree:add(F.decrypted, tvb:range(0, 0), 0)
        tree:add(F.ciphertext, tvb:range(hl, n - hl - 16))
        tree:add(F.tag, tvb:range(n - 16, 16))
        tree:add_proto_expert_info(E.badtag)
        return string.format("pn %d (authentication failed)", ent.pn)
    end
    tree:add(F.decrypted, tvb:range(0, 0), 1)
    tree:add(F.tag, tvb:range(n - 16, 16))
    local ptvb = ByteArray.new(ent.plain, true):tvb("Decrypted openfsd packet")
    local ok, frames = pcall(parse_frames, ent.plain)
    if not ok then
        tree:add_proto_expert_info(E.malformed, tostring(frames))
        return string.format("pn %d (malformed frames)", ent.pn)
    end
    local tokens = {}
    local function tok(t)
        if tokens[#tokens] ~= t then tokens[#tokens + 1] = t end
    end
    for i, f in ipairs(frames) do
        local name = FRAMES[f.t] or string.format("0x%02x", f.t)
        local ft = tree:add(F.frame, ptvb:range(f.s - 1, f.e - f.s))
        ft:add(F.frame_type, ptvb:range(f.s - 1, 1))
        for _, it in ipairs(f.items) do
            if it[4] ~= nil then
                ft:add(it[1], ptvb:range(it[2] - 1, it[3]), it[4])
            else
                ft:add(it[1], ptvb:range(it[2] - 1, it[3]))
            end
        end
        local label = name
        if f.t == 0x02 then
            label = f.summary
        elseif f.t == 0x03 then
            label = string.format("STREAM offset %d, %d bytes", f.off, f.len)
            if ent.dup[i] then
                ft:add_proto_expert_info(E.retrans)
                label = label .. " (retransmission)"
                tok("STREAM(retx)")
            end
            for _, m in ipairs(ent.msgs[i] or {}) do
                tok(dissect_message(m, ft, dcid, false))
            end
            if ent.pending[i] and ent.pending[i] > 0 then
                ft:add(F.stream_note, ptvb:range(f.s - 1, 0),
                    string.format("%d bytes of the next message pending", ent.pending[i]))
            end
        elseif f.t == 0x04 or f.t == 0x0c then
            local dn = DGRAM_TYPES[f.dtype] or string.format("type 0x%02x", f.dtype)
            label = string.format("%s %s, %d bytes", name, dn, f.be - f.bs)
            local bt = ft:add(F.dgram_body, ptvb:range(f.bs - 1, f.be - f.bs))
            if f.dtype == 0x01 then
                local ok2, labels = pcall(dissect_state, ent.plain, f.bs, f.be - 1, ptvb, bt, dcid)
                if ok2 then
                    tok("STATE " .. table.concat(labels, ","))
                else
                    bt:add_proto_expert_info(E.malformed, tostring(labels))
                    tok("STATE")
                end
            elseif f.dtype == 0x02 then
                local ok2, err = pcall(dissect_demand, ent.plain, f.bs, f.be - 1, ptvb, bt)
                if not ok2 then bt:add_proto_expert_info(E.malformed, tostring(err)) end
                tok("DEMAND")
            elseif f.dtype == 0x03 then
                local ok2, text = pcall(dissect_voice, ent.plain, f.bs, f.be - 1, ptvb, bt, dir == "S→C")
                if ok2 then
                    bt:set_text("Voice " .. text)
                    tok("VOICE " .. text)
                else
                    bt:add_proto_expert_info(E.malformed, tostring(text))
                    tok("VOICE")
                end
            else
                tok(dn)
            end
        elseif f.t == 0x07 then
            label = string.format("CLOSE %s \"%s\"", CLOSE_CODES[f.code] or string.format("0x%x", f.code), f.reason)
            ft:add_proto_expert_info(E.close, label)
            tok(label)
        elseif f.t == 0x00 then
            label = string.format("PADDING ×%d", f.e - f.s)
        end
        ft:set_text(label)
        if f.t ~= 0x00 and f.t ~= 0x02 and f.t ~= 0x03 and f.t ~= 0x04 and f.t ~= 0x07 and f.t ~= 0x0c then tok(name) end
        if f.t == 0x02 then tok("ACK") end
    end
    return string.format("pn %d: %s", ent.pn, table.concat(tokens, ", "))
end

function openfsd.dissector(tvb, pinfo, tree)
    local n = tvb:len()
    if n < 1 then return 0 end
    local b0 = tvb:range(0, 1):uint()
    local form = b0 >> 6
    if form == 0 then return 0 end
    pinfo.cols.protocol = "openfsd"
    local t = tree:add(openfsd, tvb:range(0, n))
    local dir
    local side = form == 1 and n >= 9 and cid_side[tohex(tvb:range(1, 8):raw())]
    if form == 2 then
        dir = (b0 & 3) == 0 and "C→S" or ((b0 & 3) == 3 and "VERSION" or "S→C")
        if dir == "VERSION" then dir = pinfo.dst_port == openfsd.prefs.port and "C→S" or "S→C" end
    elseif form == 3 then
        dir = "S→C"
    elseif side == "server" then
        dir = "C→S"
    elseif side == "client" then
        dir = "S→C"
    elseif pinfo.dst_port == openfsd.prefs.port then
        dir = "C→S"
    elseif pinfo.src_port == openfsd.prefs.port then
        dir = "S→C"
    else
        dir = "peer"
    end
    t:add(F.conn, tvb:range(0, 0), dir)
    local how = form == 2 and dissect_long or form == 3 and dissect_unknown or dissect_short
    local ok, info = pcall(how, tvb, pinfo, t, dir)
    if not ok then
        t:add_proto_expert_info(E.malformed, tostring(info))
        info = "malformed: " .. tostring(info)
    end
    pinfo.cols.info = dir .. " " .. info
    t:append_text(", " .. info)
    return n
end

-- Heuristic: long headers with the exact sizes the spec gives, short
-- headers whose destination CID is in the key log or was seen in a handshake,
-- and UNKNOWN about a CID that was.
local function heuristic(tvb, pinfo, tree)
    if not openfsd.prefs.heuristic then return false end
    local n = tvb:len()
    if n < 26 and n ~= 9 then return false end
    local b0 = tvb:range(0, 1):uint()
    if n == 9 then
        if b0 ~= 0xc0 or cid_side[tohex(tvb:range(1, 8):raw())] == nil then return false end
        openfsd.dissector(tvb, pinfo, tree)
        return true
    end
    local form = b0 >> 6
    if form == 2 then
        if b0 & 0x3c ~= 0 then return false end
        local typ, ver = b0 & 3, tvb:range(1, 4):uint()
        local ok = false
        if typ == 0 then
            ok = ver == 1 and n == 1200
        elseif typ == 1 then
            ok = ver == 1 and n == 22 + tvb:range(21, 1):uint()
        elseif typ == 2 then
            ok = ver == 1 and n == 23 + tvb:range(21, 2):uint()
        else
            ok = ver == 0 and n == 22 + 4 * tvb:range(21, 1):uint()
        end
        if not ok then return false end
    elseif form == 1 then
        if b0 & 0x3c ~= 0 then return false end
        local cid = tohex(tvb:range(1, 8):raw())
        if cid_side[cid] == nil and key_for(cid) == nil then return false end
    else
        return false
    end
    openfsd.dissector(tvb, pinfo, tree)
    return true
end

local registered_port = nil
local function register_port()
    local udp = DissectorTable.get("udp.port")
    if registered_port then udp:remove(registered_port, openfsd) end
    registered_port = openfsd.prefs.port
    udp:add(registered_port, openfsd)
end

function openfsd.prefs_changed()
    register_port()
end

register_port()
openfsd:register_heuristic("udp", heuristic)
