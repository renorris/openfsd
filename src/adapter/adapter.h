/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library: an openfsd v2 session for a program that is not
 * openfsd's own, in typed calls and events. No FSD text on either side.
 *
 * A client adapter (docs/adapters.md) lives inside a pilot or controller
 * client and joins that client's own logic to the network: what the client
 * would have learned from its network layer arrives as an event, and what it
 * would have sent becomes a call.
 *
 * Lifecycle, which the library owns so that no adapter has to:
 *
 *   oa_connect ─▶ CONNECTING ─▶ ONLINE ─▶ (RECONNECTING ─▶ ONLINE)* ─▶ OFFLINE
 *                      └─▶ OFFLINE (login refused, or the user gave up)
 *
 *   - Exactly one OFFLINE ends every oa_connect, with the reason. A client is
 *     "connected" from the first ONLINE to OFFLINE. RECONNECTING is for a
 *     status line only: a server restart or failover must not disconnect the
 *     client or clear its traffic.
 *   - PEER_APPEAR comes before anything else about a peer (only messages can
 *     come earlier, see below), and PEER_LEAVE after everything about it.
 *     Every peer that appeared leaves: OFFLINE is preceded by PEER_LEAVE for
 *     each one still there. Peers that are still there after a reconnect
 *     neither leave nor appear again.
 *   - An aircraft appears once its first position is known, so its pose is
 *     valid from PEER_APPEAR on. A controller appears at once; its
 *     frequencies follow in an ATC_CONFIG message and its place in a
 *     POSITION event, when they are known and whenever they change.
 *   - Traffic goes on while RECONNECTING: POSITION events keep coming and
 *     oa_pose_now keeps answering. An aircraft moves on by its model until 15 s
 *     after the last datagram from the server, then stands still: the same
 *     place and attitude, velocities and rates zero, age_ms growing. Back
 *     online, a small difference is blended in, a large one is reported once
 *     as teleported. Never time peers out yourself.
 *   - A message can come from someone who is not in view: a controller far
 *     away, a supervisor, a pilot whose aircraft is just about to appear.
 *     from_name is the callsign they keep: if they come into view later,
 *     PEER_APPEAR has the same session and callsign. (Someone else can get
 *     it once nothing was heard of them for a minute.) No message of a peer
 *     comes after its PEER_LEAVE, unless it only left the view. A server of
 *     an earlier build does not say who someone out of view is: then the
 *     message waits two seconds for the callsign, and after that from_name
 *     is UNKNOWN (UNKNOWN_2, ...). An answer to that name reaches them.
 *   - Callsigns are unique among the peers of one session: a second BAW123
 *     is BAW123_2 (label keeps what its user chose). PEER_RENAMED says when
 *     one changes. The own callsign never changes and is never a peer's.
 *
 * Threads: the library runs the session on a thread of its own. Every
 * function may be called from any thread, except that oa_next has one
 * consumer. cfg.wake is called on the library's thread when events are
 * waiting: post to the client's own thread there and drain oa_next on it.
 * wake must not block or call back into the library.
 *
 * ABI: an adapter and the library it was packed with belong together. Both
 * have OA_ABI compiled in, and oa_new refuses an adapter whose OA_ABI is not
 * the library's. It stays the same as long as structs change only like this:
 *   - oa_config, oa_login, oa_own, oa_controller, oa_msg and oa_status begin
 *     with their size and grow at the end. The library reads and writes no
 *     more of a struct than its size says; 0 stands for the size it had when
 *     this OA_ABI began.
 *   - oa_event grows only as oa_msg does, which is its last field.
 *   - oa_pose and oa_peer have no size and lie inside oa_event: they never
 *     grow. A new field takes the place of reserved ones, which are 0 until
 *     then, so 0 has to mean "not known" in it.
 *   - oa_plan never changes.
 *   - The oa_sbx_* structs of a list have no size of their own: the caller
 *     says how large one of its own is, and they grow at the end.
 *   - An event of a type the adapter does not know is to be ignored. A new
 *     type comes only to an adapter that asked for what it is about.
 * Strings are UTF-8. Only the oa_* functions are exported.
 */
#ifndef OPENFSD_ADAPTER_ADAPTER_H
#define OPENFSD_ADAPTER_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(OA_BUILD_DLL)
#define OA_API __declspec(dllexport)
#elif defined(_WIN32) && defined(OA_USE_DLL)
#define OA_API __declspec(dllimport)
#elif defined(__GNUC__) && defined(OA_BUILD_DLL)
#define OA_API __attribute__((visibility("default")))
#else
#define OA_API
#endif

#define OA_ABI 2

typedef struct oa oa;

/* ---- numbers shared with the network (docs/protocol-v2.md) --------------- */

enum { OA_PILOT = 1, OA_ATC = 2, OA_OBSERVER = 3 }; /* role, oa_peer.kind */
enum { OA_P2P_UNSET = -1, OA_P2P_OFF = 0, OA_P2P_GROUP = 1, OA_P2P_NEARBY = 2 };
enum { OA_LOG_DEBUG = 0, OA_LOG_INFO = 1, OA_LOG_WARN = 2, OA_LOG_ERROR = 3 };
enum { OA_XPDR_STANDBY = 0, OA_XPDR_MODE_C = 1, OA_XPDR_IDENT = 2 };
enum { /* oa_own.lights, oa_pose.lights */
    OA_LIGHT_NAV = 0x01, OA_LIGHT_BEACON = 0x02, OA_LIGHT_STROBE = 0x04, OA_LIGHT_LANDING = 0x08,
    OA_LIGHT_TAXI = 0x10, OA_LIGHT_LOGO = 0x20, OA_LIGHT_WING = 0x40, OA_LIGHT_OTHER = 0x80
};
enum { OA_CFG_GEAR_DOWN = 0x01, OA_CFG_SPOILERS = 0x02, OA_CFG_REVERSERS = 0x04 };

/* Where a message goes, or how it came. */
enum {
    OA_TO_SERVER = 0, OA_TO_PEER = 1, OA_TO_ALL = 2, OA_TO_SUPERVISORS = 3, OA_TO_ALL_ATC = 4,
    OA_TO_ALL_PILOTS = 5, OA_TO_FREQUENCY = 6, OA_TO_ATC_CHAT = 7, OA_TO_ATC_NEARBY = 8, OA_TO_NEARBY = 9
};

/* ---- configuration ------------------------------------------------------- */

typedef struct {
    uint32_t size;             /* sizeof(oa_config); oa_config_init sets it */
    uint32_t abi;              /* the adapter's OA_ABI; oa_config_init sets it */
    const char *join_link;     /* "openfsd://host:port#key" */
    const char *state_dir;     /* private directory: device key, resume token, P2P choice; NULL: none */
    const char *client_name;   /* "vPilot 3.12.1": shown to staff and on the account's device list */
    const char *p2p_group;     /* group code for OA_P2P_GROUP; NULL: what state_dir says */
    int32_t p2p;               /* OA_P2P_*; UNSET: what state_dir says, else off */
    int32_t hold_s;            /* oa_abandon keeps the session this long (60) */
    /* Send each aircraft's OA_EV_POSITION this often, for clients that show
     * discrete updates (radar: 5000). 0: none; the client asks oa_pose_now for
     * what it draws, as often as it draws. */
    uint32_t position_ms;
    int32_t log_level;         /* OA_LOG_* (INFO) */
    void (*wake)(void *ud);    /* events are waiting (see Threads) */
    /* The library's log, from any thread, also inside your own calls; one line
     * at a time. Call nothing of the library from it. NULL: stderr. */
    void (*log)(void *ud, int32_t level, const char *line);
    void *ud;
} oa_config;

typedef struct {
    uint32_t size;             /* sizeof(oa_login) */
    int32_t role;              /* OA_PILOT, OA_ATC, OA_OBSERVER */
    const char *callsign;      /* 2..10 of A-Z 0-9 - _ */
    const char *password;      /* password or token; "": the device key alone. Copied, wiped after use */
    const char *real_name;
    uint32_t cid;
    int32_t rating;            /* requested network rating (pilots: 1) */
    uint32_t sim_type;         /* FSD simulator type (docs/enumerations.md), 0 unknown */
    uint32_t reserved;
} oa_login;

/* ---- traffic ------------------------------------------------------------- */

typedef struct {
    uint64_t session;          /* the peer's id: stable while it is there, never reused */
    uint32_t cid;
    uint32_t sim_type;
    int32_t kind;              /* OA_PILOT, OA_ATC, OA_OBSERVER */
    int32_t rating;
    int32_t verified;          /* a controller that holds the position its label names */
    int32_t reserved;
    char callsign[16];         /* unique in this session: what the client shows and addresses */
    char label[16];            /* what the peer's user chose */
    char aircraft[24];         /* ICAO type, if known */
    char real_name[128];
    int32_t reserved2[8];      /* 0 */
} oa_peer;

/* Where an aircraft is now, evaluated from its motion model, with every
 * correction blended in: it moves smoothly at any rate. A client that draws
 * aircraft asks right before each write to its simulator and writes this
 * pose as it is; its own extrapolation and smoothing stay out of the way.
 * For a controller only lat and lon are set, everything else is zero. */
typedef struct {
    double lat, lon;           /* degrees, WGS84 */
    double alt_ft;             /* true altitude (above mean sea level) */
    double pressure_alt_ft;    /* what a radar shows as the flight level; alt_ft when unknown */
    double pitch, bank, heading; /* degrees: nose up, right wing down, true */
    /* m/s north, east and up, on the motion model's earth, a sphere of 6371 km:
     * lat changes by vn / 111194.93 degrees a second. A simulator's own m/s
     * for the same movement are up to 0.7 % more. */
    double vn, ve, vu;
    double pitch_rate, bank_rate, yaw_rate; /* degrees/s about the aircraft's own axes (see oa_own) */
    double gs_kt, track;       /* ground speed; true track in degrees */
    int32_t on_ground;
    int32_t paused;
    int32_t teleported;        /* jumped since the last oa_pose_now or POSITION: snap, do not glide */
    int32_t squawk;            /* the four digits as a decimal number: 7000 */
    int32_t xpdr;              /* OA_XPDR_* */
    int32_t lights, config;    /* OA_LIGHT_*, OA_CFG_* bits */
    int32_t flaps;             /* 0..100 percent */
    int32_t engines;           /* bit i: engine i + 1 is running */
    uint32_t age_ms;           /* since the newest update arrived */
    /* The terrain below the aircraft, as its own simulator has it and in the
     * same frame as alt_ft: only while it is less than 500 ft above it, and only
     * if its client says (have_ground 0: not known).
     *
     * A pilot client uses it to have others touch down on the runway of its
     * own scenery: while an aircraft is low, put it as high above the ground
     * here as it is above its own (alt_ft - ground_alt_ft), fade that out
     * towards 500 ft, and never show it below the ground. The value may be 3 s
     * old, so the height is a few feet off on a slope, even below zero:
     * on_ground says whether it stands on its wheels. */
    double ground_alt_ft;
    int32_t have_ground;
    int32_t reserved[5];       /* 0 */
} oa_pose;

/* The own aircraft, one simulator frame. Poll the simulator at up to 30 Hz
 * and hand over every sample, soon after it was taken: the library decides
 * what is worth sending, so a high rate costs no bandwidth.
 *
 * Rotation rates are body rates, as simulators measure and take them: about
 * the aircraft's own lateral axis (nose up), longitudinal axis (rolling
 * right) and vertical axis (nose right). They are not the change of pitch,
 * bank and heading: in a level turn all three angles but the heading stand
 * still, yet the pitch axis turns. The library converts to and from its
 * motion model; the caller only fixes signs and units.
 *
 * Speeds too are given as the simulator has them, neither scaled nor turned.
 * The positions decide: the library adds to the speeds what the positions of
 * the last seconds showed them to be off by, whatever the reason (the
 * simulator's earth, axes that are not quite the aircraft's north and up, a
 * rate other than the clock's). So the position and the speeds of one call
 * must be of the same simulator frame, and every new one is worth a call. */
typedef struct {
    uint32_t size;             /* sizeof(oa_own) */
    int32_t have_velocity;     /* vn..yaw_rate are measured; 0: derived from successive frames */
    double lat, lon, alt_ft;
    double pitch, bank, heading;
    double vn, ve, vu;
    double pitch_rate, bank_rate, yaw_rate;
    int32_t on_ground, paused, teleported;
    int32_t squawk, xpdr;
    int32_t lights, config, flaps, engines;
    int32_t have_pressure_alt; /* pressure_alt_ft is the simulator's */
    double pressure_alt_ft;    /* at standard pressure, 29.92 inHg, in the same frame as alt_ft */
    /* The terrain below the aircraft, above mean sea level, in the same frame
     * as alt_ft: what counts is the difference, the height above the ground.
     * Where alt_ft carries an error of the altimetry, as in X-Plane 12 on a
     * cold day, the bare elevation of the terrain would put a parked aircraft
     * below its own ground: give alt_ft less the simulator's height above
     * ground. */
    double ground_alt_ft;
    int32_t have_ground;       /* ground_alt_ft is the simulator's. Give it at any height and on the ground
                                * too: the library sends it only while others need it */
    int32_t reserved;          /* 0 */
} oa_own;

/* The own controller position: call it when anything in it changes. */
typedef struct {
    uint32_t size;             /* sizeof(oa_controller) */
    int32_t facility;          /* FSD facility number: 0 OBS .. 6 CTR */
    uint32_t range_nm;
    uint32_t nfreq;            /* 0: no frequency yet; freq_khz[0] is the primary */
    uint32_t freq_khz[8];
    uint32_t ncentres;         /* visibility centres; the first is the position itself */
    uint32_t reserved;
    double lat[4], lon[4];
} oa_controller;

/* ---- messages ------------------------------------------------------------ */

/* One struct for both directions: oa_send takes it, OA_EV_MESSAGE carries it.
 * Unused fields are zero or NULL (received strings are never NULL).
 *
 * Addressing: receiving, from/to/target are session ids and *_name the
 * callsigns this client knows them by. Sending, `from` is ignored, and a
 * peer is named by its id or, with id 0, by callsign: the library resolves
 * it, also for someone who is not in view. */
typedef enum {
    OA_MSG_TEXT = 1,       /* dest, to | freq_khz; text */
    OA_MSG_NOTICE,         /* in: the server's text (MOTD, maintenance); op: 1 motd 2 info 3 warning 4 maintenance */
    OA_MSG_ERROR,          /* in: code (V2_EC_*, 1..17 are FSD's), text; target_name or name: what it is about */
    OA_MSG_QUERY,          /* op: OA_Q_*; name when OTHER; dest/to, target, argv */
    OA_MSG_REPLY,          /* the same */
    OA_MSG_PLANE_REQUEST,  /* to */
    OA_MSG_PLANE_INFO,     /* to; argv: KEY, VALUE, KEY, VALUE (EQUIPMENT, AIRLINE, LIVERY, CSL) */
    OA_MSG_ATIS,           /* to; op: 1 letter 2 text line 3 logoff time 4 voice server 5 end; text */
    OA_MSG_ATC_CONFIG,     /* in: from; facility, range_nm, freq_khz (out: oa_set_controller) */
    OA_MSG_HANDOFF,        /* op: 1 request 2 accept 3 refuse 4 cancel; to, target */
    OA_MSG_POINTOUT,       /* to, target */
    OA_MSG_ATC_DATA,       /* op: OA_ATC_*; dest/to, target, argv */
    OA_MSG_SQUAWK,         /* to; code (decimal digits); flags 1: ask the client to set it */
    OA_MSG_FLIGHT_PLAN,    /* op: 1 file 2 amend 3 answer to a query or a push; target: whose; plan, revision */
    OA_MSG_PLAN_REQUEST,   /* out: target */
    OA_MSG_METAR_REQUEST,  /* out: name = station */
    OA_MSG_METAR,          /* in: name = station, text */
    OA_MSG_KILL            /* out (supervisors): target, text = reason */
} oa_msg_type;

/* QUERY and REPLY kinds, and ATC_DATA operations: the same numbers as
 * V2_Q_* and V2_ATC_* in src/v2/msg.h. */
enum {
    OA_Q_OTHER = 0, OA_Q_ATC = 1, OA_Q_CAPS = 2, OA_Q_COM1 = 3, OA_Q_REALNAME = 4, OA_Q_SERVER = 5, OA_Q_ATIS = 6,
    OA_Q_IP = 7, OA_Q_INFO = 8, OA_Q_FP = 9, OA_Q_IPC = 10, OA_Q_ACC = 11, OA_Q_NEWINFO = 12, OA_Q_NEWATIS = 13,
    OA_Q_SIMDATA = 14
};
enum {
    OA_ATC_WHO_HAS = 1, OA_ATC_I_HAVE = 2, OA_ATC_INIT_TRACK = 3, OA_ATC_DROP_TRACK = 4, OA_ATC_TRACK_ACCEPTED = 5,
    OA_ATC_TEMP_ALT = 6, OA_ATC_FINAL_ALT = 7, OA_ATC_BEACON = 8, OA_ATC_SCRATCHPAD = 9, OA_ATC_VOICE_TYPE = 10,
    OA_ATC_GLOBAL_DATA = 11, OA_ATC_ESTIMATE = 12, OA_ATC_PUSH_DEP = 13, OA_ATC_STRIP = 14, OA_ATC_RELIEF = 15,
    OA_ATC_RELIEF_CANCEL = 16, OA_ATC_HELP = 17, OA_ATC_HELP_CANCEL = 18
};

typedef struct {
    const char *rules, *aircraft, *tas, *dep, *dep_time, *act_dep_time, *alt, *dest;
    const char *hrs_enroute, *min_enroute, *hrs_fuel, *min_fuel, *alternate, *remarks, *route;
} oa_plan;

typedef struct {
    uint32_t size;             /* sizeof(oa_msg) */
    int32_t type;              /* oa_msg_type */
    uint64_t from, to, target;
    int32_t op;
    int32_t dest;              /* OA_TO_* */
    int32_t code;
    int32_t flags;
    int32_t facility;
    uint32_t range_nm;
    uint32_t revision;
    uint32_t nfreq;
    uint32_t freq_khz[8];
    const char *from_name, *to_name, *target_name;
    const char *name;
    const char *text;
    const oa_plan *plan;
    uint32_t argc;
    uint32_t reserved;
    const char *argv[32];
} oa_msg;

/* ---- events -------------------------------------------------------------- */

typedef enum {
    OA_EV_CONNECTING = 1,
    OA_EV_ONLINE,          /* session: the own id; flags: OA_ONLINE_* */
    OA_EV_RECONNECTING,    /* text: why */
    OA_EV_OFFLINE,         /* code: OA_OFF_*; error: V2_EC_* of a refused login; text for the user */
    OA_EV_PEER_APPEAR,     /* peer; pose for aircraft */
    OA_EV_PEER_RENAMED,    /* peer (the new callsign); text: the old one */
    OA_EV_PEER_CHANGED,    /* peer: its type, name, rating or verified flag */
    OA_EV_PEER_LEAVE,      /* peer; code: 1 out of view 2 logged off 3 killed 4 timed out */
    OA_EV_POSITION,        /* peer, pose: aircraft every cfg.position_ms, controllers on a change */
    OA_EV_MESSAGE,         /* msg */
    OA_EV_SWEATBOX         /* only after oa_sweatbox_enable: oa_sbx_status.state (code) or what this account may do
                            * (flags: OA_SBX_MAY_*) is not what it was. Not for what goes on in it: poll that */
} oa_event_type;

enum { OA_ONLINE_AGAIN = 1 };  /* back after RECONNECTING: the client was connected all along */
enum {
    OA_OFF_REQUESTED = 0,      /* oa_disconnect */
    OA_OFF_REFUSED = 1,        /* the login: error says why */
    OA_OFF_KILLED = 2,         /* by a supervisor or the server: text is the reason */
    OA_OFF_UNREACHABLE = 3,    /* never got an answer */
    OA_OFF_ERROR = 4
};

typedef struct {
    uint32_t size;             /* sizeof(oa_event), set by the caller */
    int32_t type;              /* oa_event_type */
    int32_t code, error, flags;
    int32_t reserved;
    uint64_t session;
    oa_peer peer;
    oa_pose pose;
    const char *text;
    oa_msg msg;
} oa_event;

typedef struct {
    uint32_t size;             /* sizeof(oa_status) */
    int32_t state;             /* 0 offline 1 connecting 2 online 3 reconnecting */
    int32_t holding;           /* oa_abandon's hold is running */
    int32_t device_login;      /* this login used the device key */
    uint32_t peers, peers_direct;
    uint32_t rtt_ms;
    float demand_hz;           /* how often someone wants the own aircraft's motion at most */
    uint64_t events, messages_in, messages_out, states_in, states_out, reconnects, resumes;
    char callsign[16];
} oa_status;

/* ---- the sweatbox -------------------------------------------------------- */

/* Training aircraft that the server flies (docs/sweatbox.md), steered from
 * the client: everything a window for their operator shows and does.
 *
 * It is polled, so that it fits the thread of a window. Ask
 * oa_sweatbox_status a few times a second; when gen (or the one of a list)
 * is another number than last time, copy the lists again; and take the lines
 * after the last one seen. Everything is copied into the caller's memory.
 *
 * Nothing about it is asked of a server or kept before oa_sweatbox_enable. */

enum { /* oa_sbx_status.state */
    OA_SBX_UNKNOWN = 0,        /* not online, or the server has not said yet */
    OA_SBX_UNSUPPORTED = 1,    /* this server has none: offer nothing */
    OA_SBX_OFF = 2,            /* it is switched off (may_admin: this account can switch it on) */
    OA_SBX_FORBIDDEN = 3,      /* it is on, but not for this account */
    OA_SBX_READY = 4
};
enum { OA_SBX_MAY_OPERATE = 1, OA_SBX_MAY_ADMIN = 2 }; /* OA_EV_SWEATBOX.flags */
enum { OA_SBX_AIRPORT = 1, OA_SBX_SCENARIO = 2, OA_SBX_SAVED = 3 }; /* kinds of files */
#define OA_SBX_LINE_MAX 1024u  /* bytes of a command line */
#define OA_SBX_NAME_MAX 48u    /* of a file's name: letters, digits, blanks and . _ - ( ) */
#define OA_SBX_FILE_MAX (1024u * 1024u)

typedef struct {
    uint32_t size;             /* sizeof(oa_sbx_status) */
    int32_t state;             /* OA_SBX_* */
    int32_t enabled, forced;   /* on there; forced: by the server's own settings, nobody can switch it */
    int32_t may_operate, may_admin;
    int32_t min_rating;        /* to operate */
    uint32_t max_sessions, max_aircraft;
    uint32_t session;          /* the one joined, 0: none */
    uint32_t sessions, aircraft, files; /* how many there are */
    /* Another number whenever something changed: anywhere, or in one list. */
    uint32_t gen, gen_sessions, gen_aircraft, gen_files;
    uint32_t reserved;
    uint64_t last_line;        /* the newest line's seq, 0: none yet */
} oa_sbx_status;

typedef struct {
    uint32_t id;               /* 1.. */
    uint32_t owner_cid;
    int32_t mine;              /* this account may steer it */
    int32_t paused;
    int32_t delete_parked, spacing, reports; /* its switches: autodel, spacing, reports */
    uint32_t elapsed_s;
    uint32_t rewind_s;         /* how far `back` can go */
    uint32_t arrivals, departures;
    uint32_t aircraft, waiting; /* waiting: aircraft of the scenario still to come, the next in next_s */
    uint32_t next_s;
    uint32_t freq_khz;         /* commands are heard on it */
    uint32_t reserved;
    char name[40];
    char icao[8];              /* "" before it has an airport */
    char airport[56];          /* the file */
    char owner[16];
    char operators[160];       /* callsigns, a blank between them */
} oa_sbx_session;

enum { /* oa_sbx_aircraft.st */
    OA_SBX_ST_PARKED = 1, OA_SBX_ST_TAXI, OA_SBX_ST_HOLD, OA_SBX_ST_HOLD_SHORT, OA_SBX_ST_FOLLOW, OA_SBX_ST_POSITION,
    OA_SBX_ST_TAKEOFF, OA_SBX_ST_DEPARTING, OA_SBX_ST_FLYING, OA_SBX_ST_UPWIND, OA_SBX_ST_CROSSWIND, OA_SBX_ST_DOWNWIND,
    OA_SBX_ST_BASE, OA_SBX_ST_FINAL, OA_SBX_ST_LANDING, OA_SBX_ST_STOPPED, OA_SBX_ST_CLEARING, OA_SBX_ST_CLEAR
};

typedef struct {               /* an aircraft of the session joined */
    uint64_t session;          /* its id on the network, the same as in oa_peer */
    double lat, lon;
    int32_t alt_ft, vs_fpm, gs_kt;
    int32_t hdg, track;        /* whole degrees; hdg magnetic, track true */
    int32_t on_ground;
    int32_t squawk, xpdr;      /* as in oa_pose */
    int32_t st;                /* OA_SBX_ST_*; a newer server may have more */
    int32_t want_hdg, want_alt, want_kt; /* what it was told; -1: nothing */
    int32_t landing;           /* 0 full stop 1 touch and go 2 stop and go 3 low approach */
    int32_t cleared_takeoff;
    int32_t traffic;           /* pattern: -1 left 1 right 0 none */
    int32_t helo;
    int32_t cruise_ft;
    int32_t reserved;
    char engine[4], weight[4], rules[4]; /* one letter: P T J H, S M L H, V I */
    char callsign[16];
    char type[20];
    char dep[8], arr[8];
    char status[64];           /* "Holding short of 28", for people */
    char todo[96];             /* what it was told: "Taxi to 28 via B H" */
    char runway[16];           /* it departs from or lands on */
    char hold_short[16];       /* it waits there now */
    char on[16];               /* the parking space, taxiway or runway it is on */
    char route[256];
    char remarks[128];
} oa_sbx_aircraft;

typedef struct {               /* a file of the server's library */
    int32_t kind;              /* OA_SBX_AIRPORT, _SCENARIO, _SAVED */
    int32_t mine;              /* this account may replace and delete it */
    uint32_t bytes;
    uint32_t aircraft;         /* scenarios: how many */
    uint32_t owner_cid;
    uint32_t reserved;
    int64_t changed;           /* Unix time */
    char name[56];
    char icao[8];
    char owner[40];
} oa_sbx_file;

enum { /* oa_sbx_line.kind */
    OA_SBX_L_SENT = 0,         /* a command of this session's, as it went out */
    OA_SBX_L_TEXT = 1,         /* an answer; more follows */
    OA_SBX_L_OK = 2,           /* done: the last line of an answer, may be empty */
    OA_SBX_L_ERROR = 3,        /* refused, and why: the last line too */
    OA_SBX_L_REPORT = 4,       /* a pilot's report */
    OA_SBX_L_NOTICE = 5,       /* from the training session */
    OA_SBX_L_OTHER = 6         /* what another operator did */
};
typedef struct {
    uint64_t seq;              /* 1.., rising as long as the oa lives */
    uint64_t aircraft;         /* the session id of the aircraft it is about, 0 */
    int64_t at;                /* Unix time */
    uint32_t cmd;              /* the number of the command it answers, 0 */
    int32_t kind;              /* OA_SBX_L_* */
    char callsign[16];         /* of that aircraft, then */
    char text[1032];
} oa_sbx_line;

enum { OA_SBX_P_UNKNOWN = 0, OA_SBX_P_RUNNING = 1, OA_SBX_P_DONE = 2, OA_SBX_P_REFUSED = 3 };
typedef struct {
    uint32_t size;             /* sizeof(oa_sbx_progress) */
    int32_t state;             /* OA_SBX_P_*; UNKNOWN: no such number, or long ago */
    uint32_t done, all;        /* bytes of a file; 0 of a command */
} oa_sbx_progress;

/* The command language (docs/sweatbox.md) as data, for help and menus. The
 * strings stay as they are as long as the library is loaded. */
enum {
    OA_SBX_C_AIRCRAFT = 1,     /* it is for an aircraft */
    OA_SBX_C_DESK = 2,         /* about sessions, files and who may what; the others are about the simulation */
    OA_SBX_C_EXT = 4,          /* TWRTrainer has no such command */
    OA_SBX_C_ADMIN = 8         /* administrators only */
};
typedef struct {
    const char *name, *aliases, *params, *help, *example;
    const char *group_name;
    int32_t group;
    int32_t flags;             /* OA_SBX_C_* */
} oa_sbx_command;

/* A button for an aircraft. */
typedef struct {
    int32_t more;              /* 1: the line is only the beginning; put it where the user writes commands */
    int32_t danger;            /* 1: ask before sending it */
    char label[24];
    char line[72];             /* the command it sends */
    char tip[128];
} oa_sbx_action;

/* What a line could go on with. */
typedef struct {
    uint32_t at;               /* text goes in place of the bytes of the line from here to the cursor */
    int32_t kind;              /* 0 a command, 1 an aircraft, 2 a file, 3 a training session, 4 another word,
                                * 5 nothing to put in: hint says what is expected here */
    char text[64];
    char hint[200];
} oa_sbx_completion;

/* ---- functions ----------------------------------------------------------- */

/* Defaults for every field; do this first. The size and OA_ABI have to be
 * those the adapter was built with, whatever library it finds, so they are
 * filled in here and not by the library: use the name as it is, a macro. A
 * program that calls the exported function itself (another language) zeroes
 * the struct before, and sets size and abi from its own declarations after. */
OA_API void oa_config_init(oa_config *cfg);
static inline void oa_config_defaults(oa_config *cfg)
{
    unsigned char *p = (unsigned char *)cfg;
    size_t i;
    for (i = 0; i < sizeof *cfg; i++)
        p[i] = 0;
    oa_config_init(cfg);
    cfg->size = (uint32_t)sizeof *cfg;
    cfg->abi = OA_ABI;
}
#define oa_config_init(cfg) oa_config_defaults(cfg)
/* Start the library's thread. NULL on error; err (may be NULL) says why. */
OA_API oa *oa_new(const oa_config *cfg, char *err, size_t err_cap);
/* Log off if online, stop the thread and free. No events or wakes after it. */
OA_API void oa_free(oa *k);

/* Log in. 0, or -1 (a session is up already, or a field is not valid): then
 * no events come. The same account, callsign, role and password within a
 * hold take the held session back. */
OA_API int oa_connect(oa *k, const oa_login *l);
/* The user disconnected: log off. OFFLINE follows. */
OA_API void oa_disconnect(oa *k);
/* The client is going away without the user asking (a crash, the simulator
 * quit): keep the session for cfg.hold_s, the aircraft standing where it is. */
OA_API void oa_abandon(oa *k);

/* The next event: 1, or 0 when there is none. out's pointers are valid
 * until the next call. */
OA_API int oa_next(oa *k, oa_event *out);

/* The newest frame of the own aircraft, and the own position. 0, or -1: not
 * valid. Both belong to one login: the next one may be someone else, or
 * somewhere else, so it starts without them, and nobody sees an aircraft or
 * the frequencies of a position before they were said again. That can be
 * done before oa_connect, from oa_disconnect, oa_abandon or the taking of
 * OFFLINE on; of the aircraft only a frame of the last 2 s before oa_connect
 * counts. A reconnect keeps both, and so does a session taken back from a
 * hold: until the first new frame the aircraft stands where it was. */
OA_API int oa_set_own(oa *k, const oa_own *own);
OA_API int oa_set_controller(oa *k, const oa_controller *c);
/* Queue a message. 0, or -1: not connected, or not a valid message. While
 * reconnecting, messages wait and go out afterwards. */
OA_API int oa_send(oa *k, const oa_msg *m);

/* Where a peer is now. 0, or -1: not there, or a controller whose place is
 * not known yet. */
OA_API int oa_pose_now(oa *k, uint64_t session, oa_pose *out);
/* Everyone there: fills up to cap and returns how many there are. */
OA_API size_t oa_peers(oa *k, oa_peer *out, size_t cap);
/* By callsign: 0, or -1. */
OA_API int oa_find(oa *k, const char *callsign, oa_peer *out);

OA_API void oa_get_status(oa *k, oa_status *out);
OA_API const char *oa_version(void); /* "openfsd-adapter <version>" */

/* The sweatbox. Say once that the adapter has a window for it, before
 * oa_connect: it counts from the next login on. Only then does the server
 * learn that this client can show it, and OA_EV_SWEATBOX comes. */
OA_API void oa_sweatbox_enable(oa *k, int32_t on);
OA_API void oa_sweatbox_status(oa *k, oa_sbx_status *out);
/* Copies of the lists: fill up to cap items and return how many there are.
 * item: sizeof of the caller's struct. Sessions by id, aircraft by callsign,
 * files by kind and name. */
OA_API size_t oa_sweatbox_sessions(oa *k, oa_sbx_session *out, size_t item, size_t cap);
OA_API size_t oa_sweatbox_aircraft(oa *k, oa_sbx_aircraft *out, size_t item, size_t cap);
OA_API size_t oa_sweatbox_files(oa *k, oa_sbx_file *out, size_t item, size_t cap);
/* The oldest lines after that seq: fills up to cap and returns how many it
 * filled. The newest 1000 are kept, over a reconnect too; oa_connect forgets
 * them. */
OA_API size_t oa_sweatbox_lines(oa *k, uint64_t after, oa_sbx_line *out, size_t item, size_t cap);

/* Send a command line, for an aircraft (its session id) or for none (0).
 * Returns its number, which is that of the lines about it: one as it was sent
 * and then the answer, whose last line is OK or ERROR, whatever happens. 0:
 * not sent (not online, no sweatbox there, too long or empty, too many wait).
 * Nothing waits for a lost connection to come back: it is refused. */
OA_API uint32_t oa_sweatbox_command(oa *k, uint64_t aircraft, const char *line);
/* Store a file in the server's library (data is copied, and goes as it is:
 * the server knows the formats apart), or fetch one, which comes in openfsd's
 * own format. The numbers are like a command's; the answer to a file the
 * server does not take says what is wrong with it, a line for each problem.
 * The name is without an extension. */
OA_API uint32_t oa_sweatbox_upload(oa *k, int32_t kind, const char *name, const void *data, size_t n);
OA_API uint32_t oa_sweatbox_download(oa *k, int32_t kind, const char *name);
/* Give up a file on its way: its last line says so. Nothing happens when it
 * is not on its way (any more). */
OA_API void oa_sweatbox_cancel(oa *k, uint32_t cmd);
/* How far one of these numbers is. Of the newest 64. */
OA_API void oa_sweatbox_progress(oa *k, uint32_t cmd, oa_sbx_progress *out);
/* A file that was fetched, once its progress is DONE: 1, copied to out and
 * forgotten here; 0, not there; -1, cap is too small. *n is its size. The
 * newest four wait. */
OA_API int oa_sweatbox_take(oa *k, uint32_t cmd, void *out, size_t cap, size_t *n);

/* The commands: 0 and *out, or -1 when i is past the last one. */
OA_API int oa_sweatbox_help(size_t i, oa_sbx_command *out, size_t item);
/* What an instructor is likely to tell this aircraft now, the likeliest
 * first: fills up to cap and returns how many there are. */
OA_API size_t oa_sweatbox_actions(const oa_sbx_aircraft *ac, size_t ac_size, oa_sbx_action *out, size_t item,
                                  size_t cap);
/* Ways to go on with a line at the byte `cursor`, the likeliest first: fills
 * up to cap and returns how many it filled. aircraft: the one the line would
 * be sent for, 0. */
OA_API size_t oa_sweatbox_complete(oa *k, uint64_t aircraft, const char *line, size_t cursor,
                                   oa_sbx_completion *out, size_t item, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
