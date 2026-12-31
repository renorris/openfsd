/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 application messages: the catalog, and encode/decode for every message.
 *
 * PURE module, like src/proto/: no I/O, no mutable globals, no allocation.
 * Decoded strings and byte fields borrow from the input; encoders append to
 * a caller-owned buf. The normative description is docs/protocol-v2.md.
 *
 * A reliable-channel message is   type (varint) || body.
 * The body is the message's fields in catalog order. Bytes after the last
 * field a receiver knows are extension bytes: they are kept in `ext`, and an
 * encoder appends them unchanged, so a relay never drops fields added by a
 * newer peer.
 *
 * Wire primitives (all multi-byte integers big-endian):
 *   u8 u16 u32 u64 i32   fixed width
 *   vu                    unsigned LEB128 varint, minimal encoding only, at most 10 bytes
 *   str / bytes           vu length, then that many bytes
 *   fix[N]                exactly N bytes, no length prefix
 *   dest                  u8 kind, then a u64 session or a frequency list
 *   list                  vu count, then the elements
 */
#ifndef OPENFSD_V2_MSG_H
#define OPENFSD_V2_MSG_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

/* Application protocol version carried in SERVER_INFO and CLIENT_INFO. */
#define V2_APP_VERSION 1u
/* Largest encoded message (type and extension bytes included). */
#define V2_MSG_MAX 8192u

/* ---- limits ---------------------------------------------------------------- */

#define V2_LABEL_MIN 2u
#define V2_LABEL_MAX 10u
#define V2_LANGUAGE_MAX 35u /* bytes of a language tag */
#define V2_NETWORK_MAX 64u /* SERVER_INFO.network, bytes */
#define V2_MAX_FREQS 8u        /* frequencies in one dest or ATC_CONFIG */
#define V2_MAX_ARGS 32u        /* QUERY / REPLY arguments */
#define V2_MAX_ATC_ARGS 16u    /* ATC_DATA arguments */
#define V2_MAX_PAIRS 16u       /* PLANE_INFO key/value pairs */
#define V2_MAX_CANDIDATES 16u  /* LABEL_RESULT entries */
#define V2_MAX_EDGES 16u       /* EDGE_LIST entries */
#define V2_MAX_NET_ADDRS 4u    /* RENDEZVOUS candidates */
#define V2_MAX_HANDLE 0x1FFFFFu /* handles fit a 3-byte varint */
#define V2_MAX_FREQ_KHZ 999999u
#define V2_MAX_RADIOS 32u      /* RADIO_SET entries; an index is below it */
#define V2_MAX_SITES 64u       /* SITE_SET entries, and sites of one radio or loop */
#define V2_MAX_LOOPS 4u        /* recordings of one session; a loop number is below it */
#define V2_LOOP_MAX 262144u    /* bytes of one recording */
#define V2_LOOP_CHUNK_MAX 4096u /* bytes of it in one LOOP_PUT */

#define V2_KEY_LEN 32u /* Ed25519 / X25519 public key */
#define V2_SIG_LEN 64u /* Ed25519 signature */

/* Session id 0 is never assigned: in a `from` field it means the network
 * (the server); in a target/subject field it means "none". */
#define V2_SESSION_NONE 0u
/* The edge number is the top 16 bits of a session id (a routing hint). */
#define V2_SESSION_EDGE(id) ((uint16_t)((uint64_t)(id) >> 48))

/* ---- datagram type registry (bodies: protocol-v2-motion.md, protocol-v2-voice.md) */

#define V2_DGRAM_STATE 0x01u  /* motion state, sender -> edge -> receivers, peer -> peer */
#define V2_DGRAM_DEMAND 0x02u /* precision demand, edge -> sender */
#define V2_DGRAM_VOICE 0x03u  /* audio of a transmission, sender -> edge -> listeners (v2/voice.h) */

/* ---- message types ----------------------------------------------------------- */

typedef enum {
    /* session 0x01-0x0F */
    V2_MSG_SERVER_INFO = 0x01,
    V2_MSG_CLIENT_INFO = 0x02,
    V2_MSG_LOGIN = 0x03,
    V2_MSG_LOGIN_RESULT = 0x04,
    V2_MSG_RESUME_TOKEN = 0x05,
    V2_MSG_LOGOFF = 0x06,
    V2_MSG_SERVER_NOTICE = 0x07,
    V2_MSG_ERROR = 0x08,
    V2_MSG_KILL = 0x09,
    V2_MSG_EDGE_LIST = 0x0A,
    V2_MSG_LABEL_SET = 0x0B,
    V2_MSG_LANGUAGE = 0x0C,
    V2_MSG_SERVER_AWAY = 0x0D,
    /* identity 0x10-0x17 */
    V2_MSG_HANDLE_BIND = 0x10,
    V2_MSG_HANDLE_UNBIND = 0x11,
    V2_MSG_LABEL_SEARCH = 0x12,
    V2_MSG_LABEL_RESULT = 0x13,
    V2_MSG_SESSION_NAME = 0x14,
    V2_MSG_PRESSURE_DELTA = 0x15,
    V2_MSG_GROUND = 0x16,
    /* text 0x18-0x1F */
    V2_MSG_TEXT = 0x18,
    /* queries and peer information 0x20-0x2F */
    V2_MSG_QUERY = 0x20,
    V2_MSG_REPLY = 0x21,
    V2_MSG_PLANE_INFO_REQUEST = 0x22,
    V2_MSG_PLANE_INFO = 0x23,
    V2_MSG_ATIS = 0x24,
    /* ATC 0x30-0x3F */
    V2_MSG_ATC_CONFIG = 0x30,
    V2_MSG_VIS_CENTER = 0x31,
    V2_MSG_SECTOR_CLAIM = 0x32,
    V2_MSG_SECTOR_RELEASE = 0x33,
    V2_MSG_SECTOR_RESULT = 0x34,
    V2_MSG_HANDOFF = 0x35,
    V2_MSG_POINTOUT = 0x36,
    V2_MSG_ATC_DATA = 0x37,
    V2_MSG_SQUAWK_ASSIGN = 0x38,
    /* flight plans 0x40-0x47 */
    V2_MSG_FLIGHT_PLAN = 0x40,
    V2_MSG_FLIGHT_PLAN_QUERY = 0x41,
    /* weather 0x48-0x4F */
    V2_MSG_METAR_REQUEST = 0x48,
    V2_MSG_METAR = 0x49,
    /* peer to peer 0x50-0x5F */
    V2_MSG_DEVICE_KEY_REGISTER = 0x50,
    V2_MSG_DEVICE_KEY_RESULT = 0x51,
    V2_MSG_P2P_PREFS = 0x52,
    V2_MSG_PEER_TICKET_REQUEST = 0x53,
    V2_MSG_PEER_TICKET = 0x54,
    V2_MSG_PEER_TICKET_REVOKE = 0x55,
    V2_MSG_RENDEZVOUS = 0x56,
    V2_MSG_PEER_STATUS = 0x57,
    V2_MSG_PEER_SAMPLE = 0x58,
    V2_MSG_USER_BLOCK = 0x59,
    /* voice 0x60-0x6F */
    V2_MSG_RADIO_SET = 0x60,
    V2_MSG_SITE_SET = 0x61,
    V2_MSG_VOICE_STATE = 0x62,
    V2_MSG_VOICE_TALK = 0x63,
    V2_MSG_VOICE_MUTE = 0x64,
    V2_MSG_LOOP_PUT = 0x65,
    V2_MSG_LOOP_DROP = 0x66,
    /* sweatbox 0x70-0x73 (records and values: v2/sweatbox.h) */
    V2_MSG_SWEATBOX_COMMAND = 0x70,
    V2_MSG_SWEATBOX_REPLY = 0x71,
    V2_MSG_SWEATBOX_FILE = 0x72,
    V2_MSG_SWEATBOX_STATE = 0x73,
    /* legacy tunnel */
    V2_MSG_TUNNEL = 0x7F
} v2_msg_type;

/* ---- enumerations ---------------------------------------------------------- */

/* dest kinds (FSD spelling in comments) */
enum {
    V2_DEST_SERVER = 0,      /* SERVER */
    V2_DEST_SESSION = 1,     /* a callsign */
    V2_DEST_ALL = 2,         /* *      broadcast (supervisors only) */
    V2_DEST_SUPERVISORS = 3, /* *S     wallop */
    V2_DEST_ALL_ATC = 4,     /* *A */
    V2_DEST_ALL_PILOTS = 5,  /* *P */
    V2_DEST_FREQUENCY = 6,   /* @22800&@21950 */
    V2_DEST_ATC_CHAT = 7,    /* @49999 */
    V2_DEST_ATC_NEARBY = 8,  /* @94835 */
    V2_DEST_NEARBY = 9,      /* @94836 */
    V2_DEST_KIND_COUNT = 10
};
#define V2_DEST_BIT(k) (1u << (k))

enum { V2_ROLE_PILOT = 1, V2_ROLE_ATC = 2, V2_ROLE_OBSERVER = 3 };
enum { V2_AUTH_PASSWORD = 1, V2_AUTH_TOKEN = 2, V2_AUTH_DEVICE = 3, V2_AUTH_RESUME = 4 };
enum { V2_NOTICE_MOTD = 1, V2_NOTICE_INFO = 2, V2_NOTICE_WARNING = 3, V2_NOTICE_MAINTENANCE = 4 };
enum { V2_AWAY_STAYS = 0, V2_AWAY_RESTART = 1, V2_AWAY_MOVE = 2 }; /* SERVER_AWAY */
enum { V2_UNBIND_OUT_OF_VIEW = 1, V2_UNBIND_LOGOFF = 2, V2_UNBIND_KILLED = 3, V2_UNBIND_TIMEOUT = 4 };
enum { V2_HANDOFF_REQUEST = 1, V2_HANDOFF_ACCEPT = 2, V2_HANDOFF_REFUSE = 3, V2_HANDOFF_CANCEL = 4 };
enum { V2_FP_FILE = 1, V2_FP_AMEND = 2, V2_FP_RESULT = 3 };
enum {
    V2_SECTOR_GRANTED = 1, V2_SECTOR_DENIED = 2, V2_SECTOR_RELEASED = 3,
    V2_SECTOR_REVOKED = 4, V2_SECTOR_HELD = 5
};
enum { V2_ATIS_LETTER = 1, V2_ATIS_TEXT = 2, V2_ATIS_LOGOFF = 3, V2_ATIS_VOICE = 4, V2_ATIS_END = 5 };
enum { V2_P2P_OFF = 0, V2_P2P_GROUP = 1, V2_P2P_NEARBY = 2 };
/* PEER_TICKET_REVOKE reasons. ENDED discloses nothing: the peer that did not
 * cause the end (the other side blocked it, turned P2P off, was banned or
 * left) always gets it. */
enum {
    V2_REVOKE_ENDED = 0, V2_REVOKE_EXPIRED = 1, V2_REVOKE_RANGE = 2, V2_REVOKE_BLOCKED = 3, V2_REVOKE_BANNED = 4,
    V2_REVOKE_SETTING = 5
};
/* PEER_STATUS paths */
enum { V2_PATH_CONNECTING = 0, V2_PATH_DIRECT = 1, V2_PATH_RELAYED = 2, V2_PATH_CLOSED = 3 };
#define V2_P2P_GROUP_MAX 32u /* P2P_PREFS group code */
/* SITE_SET: what a height is measured from */
enum { V2_SITE_MSL = 0, V2_SITE_AGL = 1 };
/* VOICE_STATE states */
enum {
    V2_VOICE_OFF = 0,          /* this server has no voice */
    V2_VOICE_RECEIVE_ONLY = 1, /* the server knows no place for the session's radios yet */
    V2_VOICE_READY = 2,
    V2_VOICE_MUTED = 3,        /* by a supervisor, for `seconds` more */
    V2_VOICE_CUT = 4           /* the transmission took too long: silent until released */
};

/* HANDLE_BIND flags */
#define V2_BIND_VERIFIED_ATC 0x01u /* the session owns the sector its label names */
#define V2_BIND_P2P 0x02u          /* reserved: never set (P2P participation is not disclosed) */
/* ERROR flags */
#define V2_ERROR_FATAL 0x01u /* the server closes the session after this error */
/* ATC_DATA flags */
#define V2_ATC_FSD_PC 0x01u /* legacy hint: the FSD form was #PC CCP rather than $CQ */
/* SQUAWK_ASSIGN flags */
#define V2_SQUAWK_FORCE 0x01u /* ask the pilot client to set its transponder */
/* EDGE_LIST entry flags */
#define V2_EDGE_DRAINING 0x01u
#define V2_EDGE_RELAY 0x02u
/* TUNNEL flags */
#define V2_TUNNEL_HEADER 0x01u   /* from/to were taken out of the line */
#define V2_TUNNEL_HAS_BODY 0x02u /* the line had fields after `to` */
/* RADIO_SET radio flags; neither: listed, but off */
#define V2_RADIO_RX 0x01u
#define V2_RADIO_TX 0x02u

/* Capability bits (SERVER_INFO.caps, CLIENT_INFO.caps). */
#define V2_CAP_TUNNEL (1u << 0)       /* accepts TUNNEL */
#define V2_CAP_LABEL_SEARCH (1u << 1) /* LABEL_SEARCH / LABEL_RESULT */
#define V2_CAP_SECTORS (1u << 2)      /* SECTOR_* */
#define V2_CAP_RESUME (1u << 3)       /* RESUME_TOKEN, LOGIN auth=resume */
#define V2_CAP_P2P (1u << 4)          /* DEVICE_KEY_*, P2P_PREFS, PEER_*, RENDEZVOUS, USER_BLOCK */
#define V2_CAP_EDGE_LIST (1u << 5)    /* EDGE_LIST */
#define V2_CAP_DEVICE_LOGIN (1u << 6) /* LOGIN auth=device */
#define V2_CAP_VIS_CENTERS (1u << 7)  /* VIS_CENTER */
#define V2_CAP_SESSION_NAMES (1u << 8) /* SESSION_NAME */
#define V2_CAP_PRESSURE_DELTA (1u << 9) /* PRESSURE_DELTA */
#define V2_CAP_AIRCRAFT_CONFIG (1u << 10) /* lights, gear... of plaintext pilots are in STATE, both ways */
#define V2_CAP_GROUND (1u << 11) /* GROUND */
#define V2_CAP_VOICE (1u << 12) /* messages 0x60-0x66 and the transport's VOICE frame (tp_conn_set_caps) */
#define V2_CAP_LANGUAGE (1u << 13) /* LANGUAGE */
#define V2_CAP_AWAY (1u << 14) /* SERVER_AWAY */
#define V2_CAP_SWEATBOX (1u << 16) /* SWEATBOX_*: a server that has a sweatbox (also switched off); an operator's client */
/* A server repeats a SESSION_NAME only once it has told a client this many
 * others since; a client remembers at least as many. */
#define V2_SESSION_NAMES 64u

/* QUERY / REPLY kinds: the FSD $CQ/$CR type. 0 = other (name carries it). */
enum {
    V2_Q_OTHER = 0,
    V2_Q_ATC = 1,      /* ATC: is a session an active controller */
    V2_Q_CAPS = 2,     /* CAPS */
    V2_Q_COM1 = 3,     /* C? */
    V2_Q_REALNAME = 4, /* RN */
    V2_Q_SERVER = 5,   /* SV */
    V2_Q_ATIS = 6,     /* ATIS (replies have their own message, ATIS) */
    V2_Q_IP = 7,       /* IP */
    V2_Q_INFO = 8,     /* INF */
    V2_Q_FP = 9,       /* FP (FLIGHT_PLAN_QUERY is the native form) */
    V2_Q_IPC = 10,     /* IPC (SQUAWK_ASSIGN is the native form) */
    V2_Q_ACC = 11,     /* ACC aircraft configuration JSON */
    V2_Q_NEWINFO = 12, /* NEWINFO */
    V2_Q_NEWATIS = 13, /* NEWATIS */
    V2_Q_SIMDATA = 14, /* SIMDATA */
    V2_Q_KIND_COUNT = 15
};

/* ATC_DATA operations (FSD $CQ to @94835 and #PC CCP shared state). */
enum {
    V2_ATC_WHO_HAS = 1,        /* $CQ WH */
    V2_ATC_I_HAVE = 2,         /* #PC IH */
    V2_ATC_INIT_TRACK = 3,     /* $CQ IT */
    V2_ATC_DROP_TRACK = 4,     /* $CQ DR */
    V2_ATC_TRACK_ACCEPTED = 5, /* $CQ HT */
    V2_ATC_TEMP_ALT = 6,       /* TA */
    V2_ATC_FINAL_ALT = 7,      /* FA */
    V2_ATC_BEACON = 8,         /* BC */
    V2_ATC_SCRATCHPAD = 9,     /* SC */
    V2_ATC_VOICE_TYPE = 10,    /* VT */
    V2_ATC_GLOBAL_DATA = 11,   /* GD */
    V2_ATC_ESTIMATE = 12,      /* $CQ EST */
    V2_ATC_PUSH_DEP = 13,      /* #PC DP */
    V2_ATC_STRIP = 14,         /* #PC ST */
    V2_ATC_RELIEF = 15,        /* $CQ BY */
    V2_ATC_RELIEF_CANCEL = 16, /* $CQ HI */
    V2_ATC_HELP = 17,          /* $CQ HLP */
    V2_ATC_HELP_CANCEL = 18,   /* $CQ NOHLP */
    V2_ATC_OP_COUNT = 19
};

/* Application error codes (ERROR.code, LOGIN_RESULT.result). 1-17 are the
 * FSD $ER codes with the same numbers; 32 and up are v2 only. */
enum {
    V2_EC_OK = 0,
    V2_EC_CALLSIGN_IN_USE = 1, /* never sent by v2 servers (labels are not unique) */
    V2_EC_LABEL_INVALID = 2,
    V2_EC_ALREADY_LOGGED_IN = 3,
    V2_EC_SYNTAX = 4,
    V2_EC_SOURCE_INVALID = 5,
    V2_EC_AUTH_FAILED = 6,
    V2_EC_NO_SUCH_SESSION = 7,
    V2_EC_NO_FLIGHT_PLAN = 8,
    V2_EC_NO_WEATHER = 9,
    V2_EC_VERSION = 10,
    V2_EC_RATING_TOO_HIGH = 11,
    V2_EC_SERVER_FULL = 12,
    V2_EC_SUSPENDED = 13,
    V2_EC_NOT_AUTHORIZED = 14,
    V2_EC_POSITION_NOT_ALLOWED = 15,
    V2_EC_SOFTWARE = 16,
    V2_EC_AUTH_TIMEOUT = 17,
    V2_EC_RATE_LIMITED = 32,
    V2_EC_UNKNOWN_MESSAGE = 33,
    V2_EC_TOO_LARGE = 34,
    V2_EC_AMBIGUOUS_LABEL = 35,
    V2_EC_SECTOR_TAKEN = 36,
    V2_EC_UNAVAILABLE = 37,
    V2_EC_RESUME_EXPIRED = 38,
    V2_EC_TICKET_INVALID = 39,
    V2_EC_P2P_REFUSED = 40,
    V2_EC_INTERNAL = 41,
    V2_EC_MAX = 41
};

/* ---- message structs ----------------------------------------------------------- */

typedef struct {
    uint8_t kind;  /* V2_DEST_* */
    uint8_t nfreq; /* V2_DEST_FREQUENCY: 1..V2_MAX_FREQS */
    uint64_t session;
    uint32_t freq_khz[V2_MAX_FREQS];
} v2_dest;

typedef struct {
    uint32_t version;
    uint16_t edge;
    uint64_t caps;
    slice software;
    slice network;
} v2_server_info;

typedef struct {
    uint16_t client_id;
    slice name;
    uint32_t ver_major, ver_minor;
    uint32_t cid;
    slice machine_id;
    slice sim;
    uint32_t version;
    uint64_t caps;
} v2_client_info;

typedef struct {
    uint8_t role;
    uint32_t cid;
    uint8_t auth;
    slice secret;
    slice label;
    slice real_name;
    uint8_t rating;
    uint32_t sim_type;
    uint32_t fsd_rev;
} v2_login;

typedef struct {
    uint8_t result;
    uint64_t session;
    uint32_t cid;
    uint8_t rating;
    uint8_t role;
    slice message;
} v2_login_result;

typedef struct {
    slice token;
    uint32_t lifetime_s;
} v2_resume_token;

typedef struct {
    uint64_t from;
    uint8_t role;
    uint32_t cid;
    slice reason;
} v2_logoff;

typedef struct {
    uint8_t kind;
    slice text;
} v2_notice;

typedef struct {
    uint8_t code;
    uint8_t flags;
    uint32_t ref_type;
    uint64_t subject;
    slice param;
    slice message;
} v2_error;

typedef struct {
    uint64_t from;
    uint64_t target;
    slice reason;
} v2_kill;

typedef struct {
    uint16_t edge;
    uint8_t flags;
    slice host;
    uint16_t port;
    slice key;
} v2_edge;

typedef struct {
    uint32_t serial;
    uint8_t count;
    v2_edge e[V2_MAX_EDGES];
    slice sig;
} v2_edge_list;

typedef struct {
    slice label;
} v2_label_set;

typedef struct {
    slice tag; /* BCP 47, "" none: at most 35 bytes */
    uint8_t chosen; /* to the server: 1 chosen in the program, 0 the computer's. From it: 1 the account has one */
} v2_language;

typedef struct {
    uint8_t kind;     /* V2_AWAY_* */
    uint16_t quiet_s; /* clients say nothing of it for this long */
    uint16_t keep_s;  /* and their sessions are kept this long */
} v2_server_away;

typedef struct {
    uint32_t handle;
    uint64_t session;
    uint8_t kind; /* V2_ROLE_* */
    uint8_t flags;
    slice label;
    uint32_t cid;
    uint8_t rating;
    uint32_t sim_type;
    slice aircraft;
    slice real_name;
} v2_handle_bind;

typedef struct {
    uint32_t handle;
    uint64_t session;
    uint8_t reason;
    uint8_t kind;
    uint32_t cid;
} v2_handle_unbind;

typedef struct {
    uint64_t session;
    uint8_t kind; /* V2_ROLE_* */
    slice label;
} v2_session_name;

/* Pressure altitude minus the altitude in STATE. 0: no difference known. A
 * sender says so once it changed by V2_PDELTA_STEP_FT, at most every
 * V2_PDELTA_MIN_MS; receivers ease the change in. */
#define V2_PDELTA_MAX_FT 10000
#define V2_PDELTA_STEP_FT 20
#define V2_PDELTA_MIN_MS 3000u
typedef struct {
    uint32_t handle;  /* the receiver's; 0 from a client: its own aircraft */
    int32_t delta_ft; /* +-V2_PDELTA_MAX_FT */
} v2_pressure_delta;

/* The terrain below an aircraft, above mean sea level, as its own simulator
 * has it: known only while the aircraft is less than V2_GROUND_LOW_FT above
 * it. A sender says so once it changed by V2_GROUND_STEP_FT, at most every
 * V2_GROUND_MIN_MS; receivers ease the change in. */
#define V2_GROUND_MAX_FT 30000
#define V2_GROUND_LOW_FT 500
#define V2_GROUND_STEP_FT 2
#define V2_GROUND_MIN_MS 1000u
typedef struct {
    uint32_t handle;   /* the receiver's; 0 from a client: its own aircraft */
    uint8_t known;     /* 0: not known, or not low; 0 ft is a valid terrain */
    int32_t ground_ft; /* +-V2_GROUND_MAX_FT; 0 unless known */
} v2_ground;

typedef struct {
    uint32_t query_id;
    slice label;
    uint8_t max;
} v2_label_search;

typedef struct {
    uint64_t session;
    uint8_t kind;
    uint32_t distance_dnm; /* tenths of a nautical mile; 0xFFFFFFFF = unknown */
    slice label;
} v2_candidate;

typedef struct {
    uint32_t query_id;
    uint8_t count;
    v2_candidate c[V2_MAX_CANDIDATES];
} v2_label_result;

typedef struct {
    uint64_t from;
    v2_dest to;
    slice text;
} v2_text;

typedef struct {
    uint64_t from;
    v2_dest to;
    uint8_t kind; /* V2_Q_* */
    slice name;   /* FSD type name when kind is V2_Q_OTHER, else empty */
    uint64_t target;
    uint8_t argc;
    slice argv[V2_MAX_ARGS];
} v2_query; /* QUERY and REPLY */

typedef struct {
    uint64_t from;
    uint64_t to;
} v2_plane_info_request;

typedef struct {
    slice key;
    slice value;
} v2_pair;

typedef struct {
    uint64_t from;
    uint64_t to;
    uint8_t count;
    v2_pair p[V2_MAX_PAIRS];
} v2_plane_info;

typedef struct {
    uint64_t from;
    uint64_t to;
    uint8_t part; /* V2_ATIS_* */
    slice value;
} v2_atis;

typedef struct {
    uint64_t from;
    uint8_t facility;
    uint32_t range_nm;
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
} v2_atc_config;

typedef struct {
    uint64_t from;
    uint8_t index;
    int32_t lat_e7, lon_e7;
} v2_vis_center;

typedef struct {
    slice sector;
    uint8_t facility;
    uint32_t freq_khz;
} v2_sector_claim;

typedef struct {
    slice sector;
} v2_sector_release;

typedef struct {
    slice sector;
    uint8_t result;
    uint64_t term;
    uint64_t owner;
    slice message;
} v2_sector_result;

typedef struct {
    uint8_t op;
    uint64_t from, to, target;
} v2_handoff;

typedef struct {
    uint64_t from, to, target;
} v2_pointout;

typedef struct {
    uint64_t from;
    v2_dest to;
    uint8_t op;
    uint8_t flags;
    uint64_t target;
    uint8_t argc;
    slice argv[V2_MAX_ATC_ARGS];
} v2_atc_data;

typedef struct {
    uint64_t from;
    uint64_t to;
    uint16_t code; /* 0..07777 */
    uint8_t flags;
} v2_squawk_assign;

typedef struct {
    slice rules, aircraft, tas, dep, dep_time, act_dep_time, alt, dest;
    slice hrs_enroute, min_enroute, hrs_fuel, min_fuel, alternate, remarks, route;
} v2_plan;

typedef struct {
    uint8_t op;
    uint64_t from;
    v2_dest to;
    uint64_t subject;
    uint32_t revision;
    v2_plan plan;
} v2_flight_plan;

typedef struct {
    uint64_t from;
    uint64_t subject;
} v2_fp_query;

typedef struct {
    uint64_t from;
    slice station;
} v2_metar_request;

typedef struct {
    slice station;
    slice text;
} v2_metar;

typedef struct {
    slice key;
    slice name;
    slice proof;
} v2_device_key;

typedef struct {
    uint8_t result;
    slice key;
} v2_device_key_result;

typedef struct {
    uint8_t mode;  /* V2_P2P_* */
    slice group;   /* TOKEN, 0..32; required for V2_P2P_GROUP */
} v2_p2p_prefs;

typedef struct {
    uint64_t peer;
} v2_ticket_request;

typedef struct {
    uint64_t ticket_id;
    uint32_t not_before, not_after; /* Unix time, seconds */
    uint64_t session_a;             /* the Noise IK initiator */
    slice key_a;                    /* transport static keys (X25519) */
    uint64_t session_b;
    slice key_b;
    uint64_t allowed; /* bit n set: datagram type n may flow between the peers */
    slice sig;
} v2_ticket;

typedef struct {
    uint64_t ticket_id;
    uint8_t reason;
} v2_ticket_revoke;

typedef struct {
    uint8_t family; /* 4 or 6 */
    slice addr;     /* 4 or 16 bytes */
    uint16_t port;
} v2_net_addr;

typedef struct {
    uint64_t ticket_id;
    uint8_t count;
    v2_net_addr a[V2_MAX_NET_ADDRS];
} v2_rendezvous;

typedef struct {
    uint64_t ticket_id;
    uint8_t path; /* V2_PATH_* */
} v2_peer_status;

typedef struct {
    uint64_t ticket_id;
    slice state; /* a STATE body: one full record, handle 0 */
} v2_peer_sample;

typedef struct {
    uint64_t subject;
    uint8_t block;
} v2_user_block;

/* Voice (docs/protocol-v2-voice.md). */
typedef struct {
    uint8_t index;     /* 0..V2_MAX_RADIOS-1 */
    uint32_t freq_khz;
    uint8_t flags;     /* V2_RADIO_* */
    uint8_t group;     /* 0 none, else 1..V2_MAX_RADIOS: radios of the same group are cross-coupled */
    slice sites;       /* SITE_SET ids, a byte each, no two the same; empty: at the sender's position */
} v2_radio;

typedef struct {
    uint8_t gen; /* the VOICE datagrams that use this set carry it */
    uint8_t count;
    v2_radio r[V2_MAX_RADIOS]; /* no two with the same index */
} v2_radio_set;

typedef struct {
    uint8_t id;
    uint8_t ref;       /* V2_SITE_*; last on the wire, here to keep the set small */
    int32_t lat_e7, lon_e7;
    int32_t height_ft; /* of the antenna, +-V2_SITE_HEIGHT_MAX_FT; not negative above ground */
} v2_site;
#define V2_SITE_HEIGHT_MAX_FT 60000

typedef struct {
    uint8_t count;
    v2_site s[V2_MAX_SITES]; /* no two with the same id */
} v2_site_set;

typedef struct {
    uint8_t state; /* V2_VOICE_* */
    uint8_t max_radios, max_sites;
    uint32_t seconds; /* MUTED: left of the mute; else the longest transmission; 0: not said */
} v2_voice_state;

typedef struct {
    uint16_t tx;       /* the server's number for the transmission, as in its VOICE datagrams */
    uint64_t session;  /* who talks: often nobody the receiver sees or has a handle for */
    uint32_t freq_khz; /* where the receiver hears it */
    uint8_t on;        /* 1 begins, 0 ended */
} v2_voice_talk;

typedef struct {
    uint64_t session;
    uint32_t minutes; /* 0 lifts the mute */
    slice reason;
} v2_voice_mute;

/* A part of a recording that the server repeats on a frequency: Opus packets,
 * each with its length in front (v2_voice_rec_next). */
typedef struct {
    uint8_t loop; /* 0..V2_MAX_LOOPS-1 */
    uint32_t freq_khz;
    slice sites; /* as v2_radio.sites */
    uint32_t total, offset; /* offset + data.n <= total */
    slice data;
} v2_loop_put;

typedef struct {
    uint8_t loop;
} v2_loop_drop;

/* The sweatbox: training aircraft the server flies (docs/sweatbox.md). */
typedef struct {
    uint32_t id;       /* 1..: the answer carries it */
    uint64_t aircraft; /* the aircraft it is for (its session), 0 none */
    slice line;
} v2_sweatbox_command;

typedef struct {
    uint32_t id;       /* the command answered, 0: not an answer */
    uint8_t kind;      /* V2_SBX_R_* */
    uint64_t aircraft; /* the aircraft it is about, 0 none */
    slice text;
} v2_sweatbox_reply;

typedef struct {
    uint32_t id;       /* the transfer's, numbered with the commands; 0: LIVE; OFFER: that of the WANT */
    uint8_t op;        /* V2_SBX_OP_* */
    uint8_t kind;      /* V2_SBX_F_* */
    slice name;
    uint32_t total, offset; /* bytes of the whole file, and where data goes; both 0 in a GET */
    slice data;
} v2_sweatbox_file;

typedef struct {
    slice body;        /* records: v2_sbx_next */
} v2_sweatbox_state;

typedef struct {
    uint8_t flags;
    uint64_t from;
    v2_dest to;
    slice tag;  /* FSD prefix ("#PC", "$PI", ...); empty in raw mode */
    slice body; /* header mode: the line after "<to>:"; raw mode: the whole line */
} v2_tunnel;

typedef struct {
    uint32_t type; /* v2_msg_type */
    slice ext;     /* extension bytes after the known fields (kept, never interpreted) */
    union {
        v2_server_info server_info;
        v2_client_info client_info;
        v2_login login;
        v2_login_result login_result;
        v2_resume_token resume_token;
        v2_logoff logoff;
        v2_notice notice;
        v2_error error;
        v2_kill kill;
        v2_edge_list edge_list;
        v2_label_set label_set;
        v2_language language;
        v2_server_away away;
        v2_handle_bind bind;
        v2_handle_unbind unbind;
        v2_session_name name;
        v2_pressure_delta pdelta;
        v2_ground ground;
        v2_label_search search;
        v2_label_result result;
        v2_text text;
        v2_query query; /* QUERY and REPLY */
        v2_plane_info_request pir;
        v2_plane_info plane_info;
        v2_atis atis;
        v2_atc_config atc_config;
        v2_vis_center vis_center;
        v2_sector_claim sector_claim;
        v2_sector_release sector_release;
        v2_sector_result sector_result;
        v2_handoff handoff;
        v2_pointout pointout;
        v2_atc_data atc_data;
        v2_squawk_assign squawk;
        v2_flight_plan fp;
        v2_fp_query fp_query;
        v2_metar_request metar_request;
        v2_metar metar;
        v2_device_key device_key;
        v2_device_key_result device_key_result;
        v2_p2p_prefs p2p_prefs;
        v2_ticket_request ticket_request;
        v2_ticket ticket;
        v2_ticket_revoke ticket_revoke;
        v2_rendezvous rendezvous;
        v2_peer_status peer_status;
        v2_peer_sample peer_sample;
        v2_user_block user_block;
        v2_radio_set radio_set;
        v2_site_set site_set;
        v2_voice_state voice_state;
        v2_voice_talk voice_talk;
        v2_voice_mute voice_mute;
        v2_loop_put loop_put;
        v2_loop_drop loop_drop;
        v2_sweatbox_command sbx_command;
        v2_sweatbox_reply sbx_reply;
        v2_sweatbox_file sbx_file;
        v2_sweatbox_state sbx_state;
        v2_tunnel tunnel;
    } u;
} v2_msg;

/* ---- encode / decode ------------------------------------------------------- */

/* Status codes of v2_msg_encode / v2_msg_decode. */
enum {
    V2_MSG_OK = 0,
    V2_MSG_TRUNCATED = -1, /* input ends inside a field */
    V2_MSG_LENGTH = -2,    /* string, byte field or list longer or shorter than its limits */
    V2_MSG_CHARSET = -3,   /* string bytes outside its character class */
    V2_MSG_VARINT = -4,    /* over-long or overflowing varint */
    V2_MSG_RANGE = -5,     /* integer or enumeration out of range, or a field rule broken */
    V2_MSG_UNKNOWN = -6,   /* unknown message type (decode: type and ext are set) */
    V2_MSG_TOO_BIG = -7,   /* message larger than V2_MSG_MAX */
    V2_MSG_NOSPACE = -8    /* the output buf hit its limit */
};

/* Zero *m and set its type. */
void v2_msg_init(v2_msg *m, uint32_t type);

/* Decode one whole message (type and body). On success every slice in *out
 * borrows from `in`. On V2_MSG_UNKNOWN, out->type is the type read and
 * out->ext the body, so a caller can skip or forward it. */
int v2_msg_decode(slice in, v2_msg *out);

/* Validate *m and append its encoding to b. Nothing is appended on error. */
int v2_msg_encode(buf *b, const v2_msg *m);

/* Validate *m without writing it. On success *len (if not NULL) is the
 * encoded size. Same status codes as v2_msg_encode. */
int v2_msg_check(const v2_msg *m, size_t *len);

/* ---- catalog introspection ----------------------------------------------------- */

/* Direction a message may travel. */
enum { V2_DIR_C2S = 1, V2_DIR_S2C = 2, V2_DIR_BOTH = 3 };

const char *v2_msg_name(uint32_t type);      /* "TEXT", ... or NULL if unknown */
int v2_msg_known(uint32_t type);
int v2_msg_direction(uint32_t type);         /* V2_DIR_*, 0 if unknown */
uint32_t v2_msg_type_at(size_t i);           /* i-th catalog type, 0 past the end */
const char *v2_status_name(int status);      /* "TRUNCATED", ... */
const char *v2_error_name(int code);         /* V2_EC_* name or NULL */

/* Labels: 2..10 of A-Z 0-9 '-' '_', and not SERVER, CLIENT or FP (the FSD
 * callsign rule, so every label is also a valid FSD callsign). */
int v2_label_valid(slice s);
/* TEXT: strict UTF-8 (no overlongs, surrogates or code points past U+10FFFF)
 * without C0 controls or DEL. */
int v2_text_valid(slice s);

/* The host of an EDGE_LIST entry is a TOKEN, which has no colons. An IPv6
 * address has a '-' for each and stands in brackets: "[2001-db8--1]". A client
 * from before that takes it for a name, and leaves the entry out. put: host
 * without brackets, as people write it, to the wire; get: back. 0, or -1:
 * empty, too long, or brackets around something else. */
int v2_edge_host_put(char *out, size_t cap, const char *host);
int v2_edge_host_get(char *out, size_t cap, slice host);

/* Varint primitives, exposed for tests and for other v2 modules. */
size_t v2_msg_varint_len(uint64_t v);
void v2_msg_put_varint(buf *b, uint64_t v);
/* Read a minimal varint from p[*i..n). 0 on success (advances *i), else a
 * V2_MSG_* status. */
int v2_msg_get_varint(const unsigned char *p, size_t n, size_t *i, uint64_t *out);

#endif
