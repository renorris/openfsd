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
 * newer peer. Fields appended to a message after its first definition are
 * optional: a body that ends before one decodes it as zero (empty), and an
 * encoder writes appended fields only up to the last one not at that default
 * (all of them when extension bytes follow).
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
#define V2_MAX_FREQS 8u        /* frequencies in one dest or ATC_CONFIG */
#define V2_MAX_ARGS 32u        /* QUERY / REPLY arguments */
#define V2_MAX_ATC_ARGS 16u    /* ATC_DATA arguments */
#define V2_MAX_PAIRS 16u       /* PLANE_INFO key/value pairs */
#define V2_MAX_CANDIDATES 16u  /* LABEL_RESULT entries */
#define V2_MAX_EDGES 16u       /* EDGE_LIST entries */
#define V2_MAX_NET_ADDRS 4u    /* RENDEZVOUS candidates */
#define V2_MAX_POINTOUTS 8u    /* TRACK point-outs */
#define V2_MAX_FACILITIES 16u  /* FACILITY_SUBSCRIBE facilities */
#define V2_FACDATA_VALUE_MAX 6144u /* FACILITY_DATA value bytes */
#define V2_FILE_CHUNK 6144u        /* FILE_DATA data bytes */
#define V2_FILE_REQUEST_MAX 262144u /* FILE_REQUEST length */
#define V2_MAX_CODE_RANGES 8u  /* CODE_REQUEST ranges */
#define V2_MAX_HANDLE 0x1FFFFFu /* handles fit a 3-byte varint */
#define V2_MAX_FREQ_KHZ 999999u

#define V2_KEY_LEN 32u /* Ed25519 / X25519 public key */
#define V2_SIG_LEN 64u /* Ed25519 signature */

/* Session id 0 is never assigned: in a `from` field it means the network
 * (the server); in a target/subject field it means "none". */
#define V2_SESSION_NONE 0u
/* The edge number is the top 16 bits of a session id (a routing hint). */
#define V2_SESSION_EDGE(id) ((uint16_t)((uint64_t)(id) >> 48))

/* ---- datagram type registry (bodies are defined in protocol-v2-motion.md) - */

#define V2_DGRAM_STATE 0x01u  /* motion state, sender -> edge -> receivers, peer -> peer */
#define V2_DGRAM_DEMAND 0x02u /* precision demand, edge -> sender */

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
    /* identity 0x10-0x17 */
    V2_MSG_HANDLE_BIND = 0x10,
    V2_MSG_HANDLE_UNBIND = 0x11,
    V2_MSG_LABEL_SEARCH = 0x12,
    V2_MSG_LABEL_RESULT = 0x13,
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
    V2_MSG_TRACK = 0x39,
    V2_MSG_CODE_REQUEST = 0x3A,
    V2_MSG_CODE_RESULT = 0x3B,
    V2_MSG_FACILITY_DATA = 0x3C,
    V2_MSG_FACILITY_SUBSCRIBE = 0x3D,
    V2_MSG_FILE_REQUEST = 0x3E,
    V2_MSG_FILE_DATA = 0x3F,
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
    V2_DEST_NAS = 10,        /* every NAS-family client (capability NAS); TEXT only, no FSD form */
    V2_DEST_KIND_COUNT = 11
};
#define V2_DEST_BIT(k) (1u << (k))

enum { V2_ROLE_PILOT = 1, V2_ROLE_ATC = 2, V2_ROLE_OBSERVER = 3 };
enum { V2_AUTH_PASSWORD = 1, V2_AUTH_TOKEN = 2, V2_AUTH_DEVICE = 3, V2_AUTH_RESUME = 4 };
enum { V2_NOTICE_MOTD = 1, V2_NOTICE_INFO = 2, V2_NOTICE_WARNING = 3, V2_NOTICE_MAINTENANCE = 4 };
enum { V2_UNBIND_OUT_OF_VIEW = 1, V2_UNBIND_LOGOFF = 2, V2_UNBIND_KILLED = 3, V2_UNBIND_TIMEOUT = 4 };
enum { V2_HANDOFF_REQUEST = 1, V2_HANDOFF_ACCEPT = 2, V2_HANDOFF_REFUSE = 3, V2_HANDOFF_CANCEL = 4 };
/* WITHDRAWN: the plan ended (its aircraft left for good, or a plan for an
 * aircraft not connected was attached or expired); to sessions with
 * capability NAS and between servers only. */
enum { V2_FP_FILE = 1, V2_FP_AMEND = 2, V2_FP_RESULT = 3, V2_FP_WITHDRAWN = 4 };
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

/* HANDLE_BIND flags */
#define V2_BIND_VERIFIED_ATC 0x01u /* the session owns the sector its label names */
#define V2_BIND_P2P 0x02u          /* reserved: never set (P2P participation is not disclosed) */
/* ERROR flags */
#define V2_ERROR_FATAL 0x01u /* the server closes the session after this error */
/* ATC_DATA flags */
#define V2_ATC_FSD_PC 0x01u /* legacy hint: the FSD form was #PC CCP rather than $CQ */
/* TRACK flags */
#define V2_TRACK_GONE 0x01u     /* the target left the network: forget its track (between servers only) */
#define V2_TRACK_SNAPSHOT 0x02u /* sent because the target entered the receiver's view: the state so far */
/* FACILITY_DATA flags */
#define V2_FACDATA_DELETE 0x01u   /* the record is gone (value empty) */
#define V2_FACDATA_SNAPSHOT 0x02u /* sent because the receiver subscribed: the state so far */
/* FILE_DATA flags */
#define V2_FILE_NOT_FOUND 0x01u   /* no file with that hash (the manifest changed meanwhile) */
/* TRACK.beacon, CODE_RESULT.code: no code */
#define V2_CODE_NONE 0xFFFFu
/* TRACK point-out status */
enum { V2_PO_PENDING = 1, V2_PO_ACCEPTED = 2, V2_PO_REJECTED = 3 };
/* SQUAWK_ASSIGN flags */
#define V2_SQUAWK_FORCE 0x01u /* ask the pilot client to set its transponder */
/* EDGE_LIST entry flags */
#define V2_EDGE_DRAINING 0x01u
#define V2_EDGE_RELAY 0x02u
/* TUNNEL flags */
#define V2_TUNNEL_HEADER 0x01u   /* from/to were taken out of the line */
#define V2_TUNNEL_HAS_BODY 0x02u /* the line had fields after `to` */

/* Capability bits (SERVER_INFO.caps, CLIENT_INFO.caps). */
#define V2_CAP_TUNNEL (1u << 0)       /* accepts TUNNEL */
#define V2_CAP_LABEL_SEARCH (1u << 1) /* LABEL_SEARCH / LABEL_RESULT */
#define V2_CAP_SECTORS (1u << 2)      /* SECTOR_* */
#define V2_CAP_RESUME (1u << 3)       /* RESUME_TOKEN, LOGIN auth=resume */
#define V2_CAP_P2P (1u << 4)          /* DEVICE_KEY_*, P2P_PREFS, PEER_*, RENDEZVOUS, USER_BLOCK */
#define V2_CAP_EDGE_LIST (1u << 5)    /* EDGE_LIST */
#define V2_CAP_DEVICE_LOGIN (1u << 6) /* LOGIN auth=device */
#define V2_CAP_VIS_CENTERS (1u << 7)  /* VIS_CENTER */
#define V2_CAP_ATC_TRACKS (1u << 8)   /* TRACK, CODE_REQUEST / CODE_RESULT, ATC_DATA ops 19..22 */
#define V2_CAP_FACILITY_DATA (1u << 9) /* FACILITY_DATA, FACILITY_SUBSCRIBE */
#define V2_CAP_NAS (1u << 10)          /* a NAS-family client: every plan network-wide (FLIGHT_PLAN_QUERY of
                                        * subject 0, WITHDRAWN), TEXT dest NAS, QUERY VERSION */
#define V2_CAP_FACILITY_FILES (1u << 11) /* FILE_REQUEST / FILE_DATA: the server's facility data files */

#define V2_CAP_POSITION (1u << 12)       /* controller activity follows own POSITION and ATC_CONFIG */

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
    V2_Q_VERSION = 15, /* a session's client software and version, answered by the server (no FSD form) */
    V2_Q_KIND_COUNT = 16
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
    /* native only (no FSD form), sent to sessions with V2_CAP_ATC_TRACKS */
    V2_ATC_SCRATCHPAD2 = 19,      /* the second scratchpad */
    V2_ATC_POINTOUT_ACCEPT = 20,  /* to the controller that pointed the target out */
    V2_ATC_POINTOUT_REJECT = 21,
    V2_ATC_POINTOUT_RECALL = 22,  /* the originator withdraws it (to the controller it went to) */
    V2_ATC_OP_COUNT = 23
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
    uint64_t from, to; /* the controller that pointed it out, the one it went to */
    uint8_t status;    /* V2_PO_* */
} v2_track_po;

typedef struct {
    uint64_t target;
    uint32_t revision;
    uint64_t writer;      /* the session whose change made this revision (0: the server) */
    uint8_t flags;        /* V2_TRACK_* */
    uint64_t owner;       /* 0: untracked */
    slice owner_label;
    uint64_t handoff_to;  /* pending handoff, 0 none */
    uint32_t temp_alt;    /* feet, 0 none */
    uint32_t final_alt;   /* feet, 0 none */
    uint16_t beacon;      /* assigned code 0..07777, V2_CODE_NONE */
    slice voice;
    slice scratchpad;
    slice scratchpad2;
    slice global_data;
    uint8_t npo;
    v2_track_po po[V2_MAX_POINTOUTS];
    uint64_t beacon_by;   /* appended: the session that set the assigned code (0: none, or the server) */
} v2_track;

typedef struct {
    uint16_t first, last; /* inclusive, 0..07777 */
} v2_code_range;

typedef struct {
    uint32_t req_id;
    uint64_t target;
    uint8_t nranges;
    v2_code_range r[V2_MAX_CODE_RANGES];
} v2_code_request;

typedef struct {
    uint32_t req_id;
    uint64_t target;
    uint16_t code; /* V2_CODE_NONE: none free */
} v2_code_result;

/* A shared facility record: state controllers of a facility share that
 * the server keeps without reading it (the client's kinds and values). */
typedef struct {
    slice facility;       /* TOKEN 1..32 */
    uint8_t kind;         /* 1..255, the client's */
    slice key;            /* TOKEN 0..64 */
    uint32_t revision;    /* the server's (clients send 0) */
    uint64_t writer;      /* the session whose change made this revision (clients send 0) */
    uint64_t subject;     /* the record ends when this session leaves for good; 0 none */
    uint8_t flags;        /* V2_FACDATA_* */
    slice value;          /* 0..V2_FACDATA_VALUE_MAX bytes, empty with DELETE */
} v2_facility_data;

typedef struct {
    uint8_t n;
    slice facility[V2_MAX_FACILITIES];
} v2_facility_subscribe;

/* Facility data files, content-addressed: a file by its SHA-256, the
 * manifest (every file's path, size and hash) by the hash of zeros. */
typedef struct {
    uint32_t req_id;
    slice hash;           /* fix[32]; all zero: the manifest */
    uint64_t offset;
    uint32_t length;      /* 1..V2_FILE_REQUEST_MAX bytes from offset (fewer at the end) */
} v2_file_request;

typedef struct {
    uint32_t req_id;
    slice hash;           /* fix[32]: the file's (the manifest's own for a manifest request) */
    uint64_t size;        /* the whole file */
    uint64_t offset;
    uint8_t flags;        /* V2_FILE_* */
    slice data;           /* 0..V2_FILE_CHUNK bytes at offset */
} v2_file_data;

typedef struct {
    uint8_t op;
    uint64_t from;
    v2_dest to;
    uint64_t subject;
    uint32_t revision;
    v2_plan plan;
    slice label;          /* appended: the subject's callsign (0..10; empty: not given) */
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
        v2_handle_bind bind;
        v2_handle_unbind unbind;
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
        v2_track track;
        v2_code_request code_request;
        v2_code_result code_result;
        v2_facility_data facdata;
        v2_facility_subscribe facsub;
        v2_file_request file_request;
        v2_file_data file_data;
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

/* Varint primitives, exposed for tests and for other v2 modules. */
size_t v2_msg_varint_len(uint64_t v);
void v2_msg_put_varint(buf *b, uint64_t v);
/* Read a minimal varint from p[*i..n). 0 on success (advances *i), else a
 * V2_MSG_* status. */
int v2_msg_get_varint(const unsigned char *p, size_t n, size_t *i, uint64_t *out);

#endif
