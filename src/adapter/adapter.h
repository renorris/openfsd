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
 *   - oa_config, oa_login, oa_own, oa_controller, oa_msg, oa_status and the
 *     structs of voice that have a size begin with it and grow at the end.
 *     The library reads and writes no more of a struct than its size says; 0
 *     stands for the size it had when this OA_ABI began (voice: when voice
 *     did).
 *   - oa_event grows only as oa_msg does, which is its last field.
 *   - oa_pose and oa_peer have no size and lie inside oa_event: they never
 *     grow. A new field takes the place of reserved ones, which are 0 until
 *     then, so 0 has to mean "not known" in it.
 *   - oa_plan never changes, nor do the structs of voice without a size.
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
     * at a time. Call nothing of the library from it, and wait for nothing in
     * it, a disk least of all: the thread may be the one with the socket, and
     * a session whose thread stands still for seconds is lost. NULL: stderr. */
    void (*log)(void *ud, int32_t level, const char *line);
    void *ud;
    /* The language the user reads, a BCP 47 tag ("de", "pt-BR"): the library's
     * texts are in it, and the network writes to the user in it. NULL: not
     * known, so all is English until the account's language is.
     * language_chosen: the user chose it in openfsd's client, so it stays. 0:
     * it is their computer's. Then the language of their account counts before
     * it as soon as the network says it, and OA_EV_LANGUAGE comes. */
    const char *language;
    int32_t language_chosen;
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
    OA_MSG_KILL,           /* out (supervisors): target, text = reason */
    OA_MSG_VOICE_MUTE      /* out (supervisors): target's account may not transmit for `code` minutes, 0: may
                            * again; text = reason. -1 from oa_send also when the network has no voice */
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
    OA_EV_SWEATBOX,        /* only after oa_sweatbox_enable: oa_sbx_status.state (code) or what this account may do
                            * (flags: OA_SBX_MAY_*) is not what it was. Not for what goes on in it: poll that */
    /* Only after oa_voice_start (see "voice" below). */
    OA_EV_VOICE,           /* code: OA_VOICE_* state; flags: OA_VOICE_NO_*; msg.code: seconds (oa_voice_status);
                            * text: a sentence for the user, "" when all is well */
    OA_EV_TALK,            /* someone is heard on a radio. code: 1 begins, 0 ended, 2 who it is came only now;
                            * flags: the radio's index; session: who, 0 not known (yet); peer: session,
                            * callsign, label and kind, the rest only for someone in view;
                            * msg.freq_khz[0]: the radio's; msg.op: transmission; msg.code: quality 26..255 */
    OA_EV_TRANSMIT,        /* the own voice goes out. code: 1 begins, or is on other radios now, 0 ended;
                            * flags: the radios, bit n for index n; msg.code: 1 cut, it took too long */
    OA_EV_VOICE_KEY,       /* oa_voice_learn: code 1 text: the key, as oa_voice_settings.ptt takes it,
                            * msg.name: for the user; code 0: none was pressed */
    OA_EV_VOICE_DEVICES,   /* sound devices came or went: oa_voice_devices */
    OA_EV_LANGUAGE         /* only with oa_config.language: text: the language of everything from now on, a tag
                            * of those that openfsd has. The adapter's own texts should follow */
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

/* ---- voice --------------------------------------------------------------- *
 *
 * The network carries voice on the session's own connection. The client says
 * what its radios are tuned to (oa_set_radios); the server decides who hears
 * whom. Radios are named by an index from 0 to 31 that the client chooses.
 * All sound is mono at 48 kHz in frames of 20 ms.
 *
 * Three modes (oa_voice_config.mode):
 *
 *   OA_VOICE_OPUS     The client has an audio engine of its own: devices,
 *                     push-to-talk, codec, buffer. The library gives it what
 *                     is received (oa_voice_next) and takes the frames of its
 *                     microphone (oa_voice_send). No device is opened here.
 *   OA_VOICE_DEVICES  The client has none: the library has the microphone,
 *                     headset and speaker, the sound of radio and the
 *                     push-to-talk keys. The client gives radios, and oa_ptt
 *                     if it has a key of its own. When the microphone is open:
 *                     see "The microphone" below.
 *   OA_VOICE_PCM      As DEVICES, but the caller moves the samples
 *                     (oa_voice_put_pcm, oa_voice_get_pcm). For tests and
 *                     programs without a sound card.
 *
 * In mode OPUS there are two ways to receive (oa_voice_config.receive):
 *
 *   OA_RECEIVE_RENDERED  The default. The library orders, decodes, conceals
 *                     and mixes, makes the sound of a radio out of it (noise
 *                     by the strength of the signal, several stations over
 *                     each other, squelch) and gives one finished stream for
 *                     each radio. The client plays it as it is, with effects
 *                     of its own switched off. Each frame says who is heard.
 *                     As Opus, encoded here at a high rate, or as samples,
 *                     where the client can take them: that saves a codec.
 *   OA_RECEIVE_RAW    The talkers' frames as they came, one stream for each
 *                     transmission, in order and without duplicates, with the
 *                     strength of the signal for the client's own effect.
 *
 * Lifecycle. oa_voice_start and oa_voice_stop say whether the client wants
 * voice; they are independent of oa_connect. The library waits for a session,
 * for a network that has voice, and until no other program on this computer
 * has voice for the same account, and says how it stands with OA_EV_VOICE.
 * Radios, sites and recordings are kept until they are set again, over
 * reconnects and logins, and the library tells every server anew. Against a
 * network without voice all calls are allowed and do nothing.
 *
 * The microphone (mode DEVICES) is open only while the session is connected
 * and has voice and at least one radio of oa_set_radios has tx, or while the
 * user tests it (oa_voice_settings.listen). It is closed 3 seconds after the
 * last radio lost tx, so that another frequency or the other radio does not
 * close and open it, 10 seconds after the connection was lost, and at once
 * when voice is gone: logged off, stopped, a network without voice, another
 * program has it. It is opened again with the reason, not with the key. A
 * microphone needs a moment to open (some, over Bluetooth, a second or two):
 * a key pressed before it gives sound transmits nothing, what is said until
 * then is lost and is not sent later, and OA_EV_TRANSMIT comes with the first
 * sound. oa_voice_status.keyed says meanwhile that the key is down. Headset
 * and speaker are open while the session is connected and has voice, or for the
 * test, and are closed 10 seconds after the connection was lost too. So give tx
 * to no radio that the user cannot transmit on: the system shows that the
 * microphone is in use.
 *
 * Whoever is heard may be far out of view: then there is no peer, no
 * position and no PEER_APPEAR for them, only session and callsign. The
 * callsign is the one messages from them have (unique in this session). It
 * comes over the network a moment after the first sound at the latest; the
 * library waits for it for up to 60 ms with the first frame and with
 * OA_EV_TALK. After that they come with session 0 and callsign "", and the
 * name follows as soon as it is there.
 *
 * Threads. oa_voice_next has a consumer of its own: one thread that does
 * nothing else, never the client's UI thread. oa_voice_send, oa_ptt,
 * oa_get_voice_status and the two calls for samples may come from any thread
 * at any rate, sound callbacks too (each of the two from one thread at a
 * time): they never wait for the network, for other calls or for whoever
 * drains oa_next. The other calls of voice are like oa_set_controller, but
 * oa_voice_stop, oa_free and oa_voice_devices can take as long as a sound
 * driver does (up to a few seconds). None may be made from cfg.wake, from
 * cfg.log or from DllMain. */

#define OA_RADIOS 32
#define OA_SITES 64
#define OA_LOOPS 4
#define OA_SOUND_SAMPLES 960   /* 20 ms */
#define OA_HEARD_MAX 8

enum { OA_VOICE_OPUS = 1, OA_VOICE_DEVICES = 2, OA_VOICE_PCM = 3 }; /* oa_voice_config.mode */
enum { OA_RECEIVE_RENDERED = 0, OA_RECEIVE_RAW = 1 };
enum { OA_SOUND_OPUS = 0, OA_SOUND_F32 = 1, OA_SOUND_S16 = 2 }; /* what a frame has; samples: -1..1, or 16 bits */
enum { OA_LATENCY_NORMAL = 0, OA_LATENCY_LOW = 1, OA_LATENCY_SAFE = 2 };

typedef struct {
    uint32_t size;             /* sizeof(oa_voice_config) */
    int32_t mode;              /* OA_VOICE_* */
    int32_t receive;           /* mode OPUS: OA_RECEIVE_* */
    int32_t format;            /* RENDERED: OA_SOUND_* */
    int32_t bitrate;           /* RENDERED as Opus: 64000..256000 bit/s; 0: 160000. It stays on this computer */
    /* RAW: give up to three frames for a gap that a decoder takes for "lost"
     * (OA_FRAME_STAND_IN), for clients that do not conceal gaps themselves. */
    int32_t stand_ins;
    int32_t client_ptt;        /* DEVICES, PCM: 1: only oa_ptt transmits, the keys in the settings do not count */
    int32_t reserved;          /* 0 */
    /* The user's settings, as the openfsd client writes them (voice.conf); the
     * library reads the file again whenever it changes. One that is not there
     * yet, in a folder that is, means the defaults. When it cannot be read,
     * voice goes on with the defaults too, but says so: OA_VOICE_NO_SETTINGS.
     * NULL: those of oa_voice_set. */
    const char *settings_file;
} oa_voice_config;

/* What the user can set. Devices, volumes and keys are for the modes DEVICES
 * and PCM; mode OPUS uses `effects` alone. */
typedef struct {
    uint32_t size;             /* sizeof(oa_voice_settings), before oa_voice_settings_init */
    int32_t latency;           /* OA_LATENCY_* (NORMAL) */
    /* oa_audio_device.id; NULL or "": the system's default, also when it
     * changes. One that is unplugged is waited for. */
    const char *input, *headset, *speaker;
    float mic_volume;          /* 0..16 (1): of the samples, before the automatic gain */
    float headset_volume, speaker_volume; /* 0..4 (1) */
    float sidetone;            /* 0..1 (0): the own voice while transmitting */
    int32_t auto_gain;         /* (1) */
    int32_t effects;           /* (1) voices sound as over a radio, 0: clear */
    int32_t hf_squelch;        /* (1) no noise on HF between transmissions; mode OPUS: always so */
    int32_t listen;            /* (0) microphone test: the own voice is heard all the time */
    /* Push-to-talk: up to 16 of "tx key LeftCtrl", "tx mouse 4" or "radio2 joy
     * 044f:b10a 5 NAME", joined by "; ". tx: all radios that transmit;
     * radio2: the one with index 1. From oa_voice_learn or voice.conf. */
    const char *ptt;
} oa_voice_settings;

typedef struct {
    char id[256];              /* stable: fit for a settings file */
    char name[128];            /* for the user */
    int32_t input;             /* 1 a microphone, 0 headset or speaker */
    int32_t is_default;
    int32_t reserved[2];       /* 0 */
} oa_audio_device;

/* One radio. All fields count: a volume of 0 is silence, not a default. */
typedef struct {
    int32_t index;             /* 0..31, no two alike */
    uint32_t freq_khz;         /* the name as tuned: 118025. 118020 and 118025 are the same channel */
    int32_t rx, tx;            /* receives; transmits when the key is down. Both 0: off */
    int32_t group;             /* 1..32: cross-coupled with the radios of the same number, by the server; 0 none */
    /* The modes DEVICES and PCM; in mode OPUS the client does these itself. */
    int32_t mute;              /* receives, unheard */
    int32_t speaker;           /* 1: on the speaker, 0: the headset */
    float volume;              /* 0..4, 1: as received */
    int32_t reserved[3];       /* 0 */
    uint32_t nsites;           /* its antennas: the ids of oa_site; 0: at the aircraft or position itself */
    uint8_t site[OA_SITES];
} oa_radio;

typedef struct {
    uint32_t size;             /* sizeof(oa_radios) */
    uint32_t n;
    oa_radio radio[OA_RADIOS];
} oa_radios;

/* An antenna of a controller or observer. */
typedef struct {
    double lat, lon;
    double height_ft;
    int32_t above_ground;      /* height_ft is above the 1: ground, 0: mean sea level */
    uint32_t id;               /* 0..255, no two alike */
} oa_site;

typedef struct {
    uint32_t size;             /* sizeof(oa_sites) */
    uint32_t n;
    oa_site site[OA_SITES];
} oa_sites;

/* An ATIS: Opus packets of one 20 ms frame each, mono, which the server
 * repeats on a frequency for as long as the session is there. */
typedef struct {
    uint32_t size;             /* sizeof(oa_recording) */
    uint32_t freq_khz;
    const uint8_t *data;       /* the packets, one right behind the other */
    const uint16_t *len;       /* the length of each, 1..160 */
    uint32_t npackets;         /* with the pause at most 262144 bytes: about two minutes at 16 kbit/s */
    uint32_t pause_ms;         /* silence before it begins again, at most 10000 */
    uint32_t nsites;           /* as in oa_radio */
    uint8_t site[OA_SITES];
} oa_recording;

enum { /* oa_voice_frame.flags */
    OA_FRAME_BEGIN = 1,        /* the first of a stream */
    OA_FRAME_END = 2,          /* the last. RAW: it has a stand-in for data */
    OA_FRAME_STAND_IN = 4,     /* RAW: in place of a lost frame; a decoder conceals 20 ms */
    OA_FRAME_COUPLED = 8       /* RAW: heard only by way of a cross-coupled station */
};
enum { OA_TALKER_BEGIN = 1, OA_TALKER_END = 2 }; /* oa_talker.flags: heard from this frame on; no longer */

/* Someone who is heard. */
typedef struct {
    uint64_t session;          /* 0: not known yet */
    char callsign[16];         /* "" with session 0; fixed once it is there, until the transmission ends */
    uint32_t transmission;     /* 1..65535: tells several at once apart, also of the same talker */
    int32_t flags;             /* OA_TALKER_* */
    float ratio;               /* 0.1..1, see oa_heard */
    uint32_t quality;          /* 26..255 */
} oa_talker;

/* A radio of the own on which something is heard. */
typedef struct {
    int32_t index;
    uint32_t freq_khz;         /* as oa_set_radios has it at this moment */
    /* For a radio effect of the client's own that is driven by a ratio, or by
     * a distance: from 0.1, the edge of reception, to 1, no noise. */
    float ratio;
    uint32_t quality;          /* signal to noise: 26 (6 dB, the edge) .. 255 (40 dB or better) */
} oa_heard;

/* 20 ms of a stream.
 *
 * RENDERED: a stream is a radio (nheard is 1). While it is open there is a
 * frame every 20 ms, also when nothing arrives; it ends after the squelch
 * tail, some frames after the last talker did. talker[] has who is heard in
 * this frame, the one that began first in front; each is listed once more
 * with OA_TALKER_END. In the tail the last one stays there with that flag, so
 * talker[0] is always someone. quality is the best of them. seq is the
 * radio's own: 1, 2, 3 ... from oa_voice_start on, over all its streams.
 *
 * RAW: a stream is a transmission (ntalkers is 1). Its frames come as they
 * arrive: 20 ms apart, several at once after the network stood still. A
 * client without a buffer of its own is not for it. heard[] has all radios
 * it is heard on, best first; it may change from frame to frame. seq rises by
 * one with each frame and by one for each that is missing, and it always
 * rises: the first frame of a stream has a higher number than any frame
 * before it, of whomever. */
typedef struct {
    uint32_t size;             /* sizeof(oa_voice_frame), set by the caller */
    int32_t flags;             /* OA_FRAME_* */
    uint32_t seq;
    uint32_t lost;             /* RAW: frames missing right before this one */
    int32_t format;            /* OA_SOUND_*, of data */
    uint32_t len;              /* bytes: an Opus packet (up to 1275), or 960 samples */
    const void *data;          /* valid until the next call */
    uint32_t nheard;
    uint32_t ntalkers;
    oa_heard heard[OA_HEARD_MAX];
    oa_talker talker[OA_HEARD_MAX];
} oa_voice_frame;

/* oa_voice_status.state, and the code of OA_EV_VOICE */
enum {
    OA_VOICE_STOPPED = 0,      /* oa_voice_start was not called */
    OA_VOICE_OFFLINE = 1,      /* waits for a session */
    OA_VOICE_NONE = 2,         /* this network has no voice */
    OA_VOICE_ELSEWHERE = 3,    /* another program on this computer has it for this account */
    OA_VOICE_LISTEN_ONLY = 4,  /* the server knows no place for the radios yet (oa_set_own, oa_set_controller) */
    OA_VOICE_READY = 5,
    OA_VOICE_MUTED = 6,        /* by a supervisor: hears, does not transmit */
    OA_VOICE_CUT = 7           /* transmitted too long: silent until the key is released */
};
enum { /* what else is wrong, in the mode DEVICES (NO_SETTINGS: in all); the rest goes on working */
    OA_VOICE_NO_MIC = 1,       /* not there, or it cannot be opened */
    OA_VOICE_NO_HEADSET = 2,
    OA_VOICE_NO_SPEAKER = 4,
    OA_VOICE_NO_SOUND_IN = 8,  /* the microphone gives digital silence: switched off, or kept from us */
    OA_VOICE_NO_SETTINGS = 16  /* oa_voice_config.settings_file cannot be read: the defaults, not the user's choice */
};

typedef struct {
    uint64_t session;          /* who is heard, the last to begin; 0: nobody, or not known yet */
    char callsign[16];
    uint32_t freq_khz;         /* 0: no such radio */
    int32_t receiving;         /* someone is heard on it now */
    int32_t transmitting;
    uint32_t quality;          /* 26..255; 0: nobody */
} oa_radio_state;

typedef struct {
    uint32_t size;             /* sizeof(oa_voice_status), set by the caller */
    int32_t state;             /* OA_VOICE_STOPPED .. */
    int32_t offered;           /* the network has voice: 1, 0, or -1 not known, never connected. Without start too */
    int32_t problems;          /* OA_VOICE_NO_* bits */
    uint32_t seconds;          /* MUTED: still to go; else the longest transmission allowed, 0 not known */
    uint32_t receiving, transmitting, keyed; /* radios, bit n for index n; keyed: the key is down */
    float mic_level, headset_level, speaker_level; /* peaks, 0..1, falling slowly */
    uint32_t delay_ms;         /* what the buffer adds now (not in RAW) */
    uint32_t jitter_ms;
    uint32_t loss_in, loss_out; /* per mille of the frames, or datagrams, of the last seconds */
    int32_t copies;            /* each frame is sent twice, because of loss_out */
    /* frames, since oa_voice_start */
    uint32_t frames_in;        /* that came in time */
    uint32_t copies_in;        /* of those: only thanks to a copy */
    uint32_t lost, late, duplicate, dropped_in, concealed_ms;
    uint32_t frames_out, dropped_out;
    char input[128], headset[128], speaker[128]; /* devices in use, "" none */
    char text[256];            /* what is wrong, a sentence for the user, or "" */
    oa_radio_state radio[OA_RADIOS]; /* by index */
} oa_voice_status;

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

/* ---- functions for voice ("voice" above says from which threads) ---------- */

/* From now on the client wants voice. 0, or -1 with the reason in err (may be
 * NULL): it has started already, a field is not valid, out of memory. No
 * device that is missing makes it fail. */
OA_API int oa_voice_start(oa *k, const oa_voice_config *cfg, char *err, size_t err_cap);
/* No longer. Ends a transmission, closes the devices, and lets oa_voice_next
 * return -1; it waits until that call has returned. oa_free does it too: the
 * consumer must be out of the library before that. */
OA_API void oa_voice_stop(oa *k);

/* The whole set each time, when anything in it changes. 0, or -1: not valid,
 * nothing changes. What is said on a radio that is retuned meanwhile does not
 * go out on the new frequency; the other radios go on. New sites first, then
 * the radios on them. Pilots' radios are at the aircraft: they need no sites,
 * and theirs do not count. */
OA_API int oa_set_radios(oa *k, const oa_radios *r);
OA_API int oa_set_sites(oa *k, const oa_sites *s);

/* The key, in the modes DEVICES and PCM: down (1) or up (0) for these radios,
 * bit n for index n; 0: all radios with tx, the usual case. Every call
 * replaces the last. It counts beside the keys of the settings. When the
 * session is lost, or the server mutes one or switches voice off, it is up,
 * until it is pressed anew after that: pressing it meanwhile does not count. */
OA_API void oa_ptt(oa *k, uint32_t radios, int on);

/* Mode OPUS: 20 ms of the client's microphone, one Opus packet of one frame,
 * mono, at most 160 bytes (a client's encoder is best set to 16 kbit/s, voice,
 * variable rate; padding is taken off). Only while the user transmits; the
 * first call begins a transmission. radios: bit n for index n, of those with
 * tx. last: it ends with this frame, or with len 0 before it; without, it
 * ends when nothing came for 200 ms. Faster than real time is allowed for up
 * to 5 seconds (tones made at once): the library sends them at the right pace.
 * 0, or -1: not sent, as oa_voice_status says why. */
OA_API int oa_voice_send(oa *k, uint32_t radios, const void *opus, size_t len, int last);
/* Mode OPUS: the next received frame. Waits for up to timeout_ms (100 is
 * good). 1, or 0: nothing yet; -1: voice is not started in mode OPUS, or has
 * been stopped: leave the loop. */
OA_API int oa_voice_next(oa *k, oa_voice_frame *out, int timeout_ms);

/* Mode PCM: n samples of the microphone, and the next n of each output, in
 * real time and in pieces of up to 960. speaker NULL: headset has both. */
OA_API void oa_voice_put_pcm(oa *k, const float *pcm, size_t n);
OA_API void oa_voice_get_pcm(oa *k, float *headset, float *speaker, size_t n);

/* Defaults for every field up to s->size; set that first. */
OA_API void oa_voice_settings_init(oa_voice_settings *s);
/* The user's settings, also before oa_voice_start and while it runs. With a
 * settings file they count until it changes the next time. 0, or -1: a key or
 * a device id is not valid, nothing changes. */
OA_API int oa_voice_set(oa *k, const oa_voice_settings *s);
/* The client's window is in front (1, as at the start) or not (0): then
 * nothing is heard if the user chose that in the settings file. */
OA_API void oa_voice_focus(oa *k, int in_front);
/* The sound devices there are: fills up to cap and returns how many. Opens
 * none. k may be NULL. */
OA_API size_t oa_voice_devices(oa *k, oa_audio_device *out, size_t cap);
/* "Press a key or button to bind", in mode DEVICES on Windows: 1 waits for
 * one, for 15 s, and nothing transmits meanwhile; OA_EV_VOICE_KEY says which.
 * 0: no longer. Only when the user asks for it. */
OA_API void oa_voice_learn(oa *k, int on);

/* A recording for the server to repeat: nth 0..3; NULL: stop it. It needs no
 * oa_voice_start, only a session that may transmit on the frequency (an ATIS
 * has one of its own). 0, or -1: not valid. */
OA_API int oa_voice_loop(oa *k, int nth, const oa_recording *r);

/* Cheap enough for every picture of a level meter. */
OA_API void oa_get_voice_status(oa *k, oa_voice_status *out);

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
