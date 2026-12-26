/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* adapter-probe: another pilot or controller, from the command line
 * (docs/adapters.md). It drives the adapter library (src/adapter/adapter.h):
 * commands on standard input, one JSON object per line on standard output
 * for every event. The client tests use it as "the other users".
 *
 *   build/adapter-probe --join LINK [--state DIR] [--hold S] [--position-ms N]
 *                       [--p2p off|group|nearby] [--p2p-group CODE]
 *                       [--name CLIENT] [--hz N] [--log debug|info|warn|error]
 *                       [--real-devices]
 *
 * Commands (one per line; # starts a comment; CS is a callsign):
 *
 *   connect pilot|atc|observer CS CID PASSWORD [REAL NAME]   PASSWORD "-": the device key alone;
 *                       atc:N asks for rating N (2, S1)
 *   disconnect | abandon | quit
 *   pos LAT LON ALT_FT HEADING GS_KT [VS_FPM]   put the aircraft there and fly on (--hz frames a second)
 *   turn DEG_PER_S | climb FPM | speed KT | ground 0|1 | pause 0|1 | freeze (no more frames)
 *   pressure FT|-       pressure altitude minus altitude; -: the simulator gives none (the default)
 *   terrain FT|-        the ground below the aircraft, above mean sea level; the same
 *   xpdr standby|c|ident [CODE] | lights BITS | config BITS | flaps PERCENT | engines BITS
 *   controller FACILITY RANGE_NM KHZ[,KHZ...]|- LAT LON [LAT LON ...]   for one login: say it again for the
 *                       next one, before or after its connect
 *   text TO TEXT        TO: CS, @KHZ[,KHZ...], server, all, supervisors, atc, pilots, atc-chat,
 *                       atc-nearby or nearby. TEXT: the rest of the line as it is, without quotes
 *   query KIND TO [ARG ...] | reply KIND TO [ARG ...]   KIND: OA_Q_* number, or a name (sent as OTHER)
 *   query-about KIND TO TARGET_CS [ARG ...]
 *   plane-request CS | plane-info CS KEY VALUE ... | atis CS OP TEXT
 *   handoff request|accept|refuse|cancel TO_CS TARGET_CS | pointout TO_CS TARGET_CS
 *   atc-data OP TO TARGET_CS|- [ARG ...] | squawk CS CODE [force]
 *   plan file KEY=VALUE ... | plan amend CS KEY=VALUE ...   keys as in oa_plan; route= takes the rest of the line
 *   plan-request CS | metar STATION | kill CS REASON
 *   pose CS | peers | find CS | status
 *   voice on [pcm|rendered|raw|devices] [SETTINGS]   pcm (the default) and rendered: the probe is the sound
 *                       card, with the commands below; raw only counts the frames. devices: those that the
 *                       file SETTINGS (voice.conf) names, "null" and "file:PATH.wav" for the time being:
 *                       the computer's own only with --real-devices, for machines without a person nearby
 *   voice off | voice devices | voice learn 0|1
 *   voice status [HZ]   how it stands, and of the last second heard: rms, and the share of the tone HZ (1000)
 *   radio INDEX KHZ|off [rx|tx|rxtx] [volume=N] [mute=0|1] [speaker=0|1] [group=N] [sites=ID,ID,...]
 *   site ID LAT LON HEIGHT_FT [msl|ground] | site clear
 *   ptt 0|1 [RADIOS]    RADIOS: bits, 1 is index 0; without: all that transmit
 *   tone HZ | file-in PATH.wav   what the microphone hears; 0: nothing. Files: 48 kHz, 16 bits, mono
 *   file-out PATH.wav|- what is heard goes there, from now on
 *   recording NTH KHZ PATH.wav|- [PAUSE_MS]   an ATIS, on the radio's own sites
 *   voice-mute CS MINUTES [REASON]
 *   sbx enable 0|1      the sweatbox (before connect). Its lines are then printed as they come ("sweatbox-line"),
 *                       and "wait sweatbox STATE" waits for off, forbidden, ready or unsupported
 *   sbx status | sbx sessions | sbx aircraft | sbx files
 *   sbx do LINE | sbx for CS LINE               a command of the sweatbox's, the rest of the line
 *   sbx upload KIND NAME PATH | sbx download KIND NAME PATH    KIND: airport, scenario or saved
 *   sbx end [SECONDS]   until the newest of these is done (10 s): "sweatbox-done", and the file is written
 *   sbx cancel          the newest upload or download
 *   sbx actions CS | sbx complete LINE          what a window would offer
 *   sleep MS
 *   wait EVENT [CS] [SECONDS]   until such an event came since the last wait (10 s); EVENT: the "ev" of
 *                       the output, or "text", "query", ... for a message. Not seen: "wait-timeout", exit 1.
 *                       For "voice" CS is the state ("ready"), for "talk", "talk-name" and "talk-end" who.
 *                       It skips what came before the event it finds: a later wait does not see that any more
 *   seen EVENT [CS] [SECONDS]   the same, but events from before the last wait count too (the newest 256)
 *
 * An argument with spaces is written in double quotes. At the end of the
 * input the probe logs off and exits. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/adapter.h"
#include "core/buf.h"
#include "core/json.h"
#include "audio/audio.h"
#include "audio/wavout.h"
#include "core/slice.h"
#include "net/loop.h"
#include "voice/codec.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define MAX_ARGS 40
#define RING 256u
#define DEG (3.14159265358979323846 / 180.0)

static const char *const ev_names[] = {"",       "connecting", "online",  "reconnecting", "offline", "appear",
                                       "renamed", "changed",   "leave",   "position",     "message", "sweatbox"};
static const char *const sbx_states[] = {"unknown", "unsupported", "off", "forbidden", "ready"};
static const char *const sbx_kinds[] = {"", "airport", "scenario", "saved"};
static const char *const sbx_lines[] = {"sent", "text", "ok", "error", "report", "notice", "other"};
static const char *const voice_states[] = {"stopped",     "offline", "none",  "elsewhere",
                                           "listen-only", "ready",   "muted", "cut"};
static const char *const msg_names[] = {"",         "text",    "notice",     "error",        "query",
                                        "reply",    "plane-request", "plane-info", "atis",   "atc-config",
                                        "handoff",  "pointout", "atc-data",  "squawk",       "plan",
                                        "plan-request", "metar-request", "metar", "kill",
                                        "voice-mute"};
static const char *const plan_keys[] = {"rules",        "aircraft",    "tas",       "dep",      "dep_time",
                                        "act_dep_time", "alt",         "dest",      "hrs_enroute", "min_enroute",
                                        "hrs_fuel",     "min_fuel",    "alternate", "remarks",  "route"};
#define PLAN_KEYS (sizeof plan_keys / sizeof plan_keys[0])

static oa *K;
static mutex_t mu;              /* everything below */
static struct {
    char ev[16], cs[16];
} ring[RING];
static unsigned long ring_n, ring_seen;
static oa_own own;
static double turn_dps, gs_ms, pressure_ft;
static int flying, done;
static unsigned hz = 20;
static int failed;
static uint64_t sbx_line;       /* the newest line printed */
static uint32_t sbx_cmd;        /* the newest number */
static char sbx_path[1024];     /* where the file of it goes, "" */

/* ---- output ------------------------------------------------------------------ */

static void key(buf *b, const char *k)
{
    if (b->len > 0 && b->p[b->len - 1u] != '{')
        buf_putc(b, ',');
    json_put_string(b, k);
    buf_putc(b, ':');
}

static void put_s(buf *b, const char *k, const char *v)
{
    key(b, k);
    json_put_string(b, v ? v : "");
}

static void put_i(buf *b, const char *k, long long v)
{
    key(b, k);
    buf_put_i64(b, v);
}

static void put_id(buf *b, const char *k, uint64_t v)
{
    char t[24];
    (void)snprintf(t, sizeof t, "%016llx", (unsigned long long)v);
    put_s(b, k, t);
}

static void put_d(buf *b, const char *k, double v, int decimals)
{
    key(b, k);
    buf_put_fixed(b, v, decimals);
}

static void begin(buf *b, const char *ev)
{
    buf_init(b, 1u << 20);
    buf_putc(b, '{');
    put_s(b, "ev", ev);
}

static void end(buf *b)
{
    buf_puts(b, "}\n");
    if (!b->err) {
        (void)fwrite(b->p, 1, b->len, stdout);
        (void)fflush(stdout);
    }
    buf_free(b);
}

static void complain(const char *what, const char *detail)
{
    buf b;
    begin(&b, "bad-command");
    put_s(&b, "command", what);
    put_s(&b, "text", detail);
    end(&b);
    failed = 1;
}

static void put_peer(buf *b, const oa_peer *p)
{
    static const char *const kinds[] = {"", "pilot", "atc", "observer"};
    put_s(b, "callsign", p->callsign);
    put_s(b, "label", p->label);
    put_id(b, "id", p->session);
    put_s(b, "kind", p->kind >= 1 && p->kind <= 3 ? kinds[p->kind] : "");
    put_i(b, "cid", p->cid);
    put_i(b, "rating", p->rating);
    put_i(b, "sim_type", p->sim_type);
    put_i(b, "verified", p->verified);
    put_s(b, "aircraft", p->aircraft);
    put_s(b, "real_name", p->real_name);
}

static void put_pose(buf *b, const oa_pose *p)
{
    put_d(b, "lat", p->lat, 7);
    put_d(b, "lon", p->lon, 7);
    put_d(b, "alt_ft", p->alt_ft, 1);
    put_d(b, "pressure_alt_ft", p->pressure_alt_ft, 1);
    put_d(b, "pitch", p->pitch, 2);
    put_d(b, "bank", p->bank, 2);
    put_d(b, "heading", p->heading, 2);
    put_d(b, "gs_kt", p->gs_kt, 1);
    put_d(b, "track", p->track, 1);
    put_d(b, "vs_fpm", p->vu / 0.3048 * 60.0, 0);
    put_i(b, "on_ground", p->on_ground);
    put_i(b, "have_ground", p->have_ground);
    put_d(b, "ground_alt_ft", p->ground_alt_ft, 1);
    put_i(b, "paused", p->paused);
    put_i(b, "teleported", p->teleported);
    put_i(b, "squawk", p->squawk);
    put_i(b, "xpdr", p->xpdr);
    put_i(b, "lights", p->lights);
    put_i(b, "config", p->config);
    put_i(b, "flaps", p->flaps);
    put_i(b, "engines", p->engines);
    put_i(b, "age_ms", p->age_ms);
}

static void put_msg(buf *b, const oa_msg *m)
{
    uint32_t i;
    put_s(b, "type", m->type > 0 && m->type <= OA_MSG_VOICE_MUTE ? msg_names[m->type] : "?");
    put_s(b, "from", m->from_name);
    put_id(b, "from_id", m->from);
    put_i(b, "dest", m->dest);
    if (m->to_name[0])
        put_s(b, "to", m->to_name);
    if (m->target_name[0])
        put_s(b, "target", m->target_name);
    put_i(b, "op", m->op);
    if (m->code)
        put_i(b, "code", m->code);
    if (m->flags)
        put_i(b, "flags", m->flags);
    if (m->name[0])
        put_s(b, "name", m->name);
    if (m->type == OA_MSG_ATC_CONFIG) {
        put_i(b, "facility", m->facility);
        put_i(b, "range_nm", m->range_nm);
    }
    if (m->nfreq > 0) {
        key(b, "khz");
        buf_putc(b, '[');
        for (i = 0; i < m->nfreq && i < 8u; i++) {
            if (i)
                buf_putc(b, ',');
            buf_put_u64(b, m->freq_khz[i]);
        }
        buf_putc(b, ']');
    }
    if (m->argc > 0) {
        key(b, "args");
        buf_putc(b, '[');
        for (i = 0; i < m->argc && i < 32u; i++) {
            if (i)
                buf_putc(b, ',');
            json_put_string(b, m->argv[i]);
        }
        buf_putc(b, ']');
    }
    if (m->plan != NULL) {
        const char *f[PLAN_KEYS];
        memcpy(f, m->plan, sizeof f);
        put_i(b, "revision", m->revision);
        key(b, "plan");
        buf_putc(b, '{');
        for (i = 0; i < PLAN_KEYS; i++)
            put_s(b, plan_keys[i], f[i]);
        buf_putc(b, '}');
    }
    put_s(b, "text", m->text);
}

static void remember(const char *ev, const char *cs)
{
    size_t n = strlen(cs);
    unsigned at = (unsigned)(ring_n % RING);
    if (n > 15u)
        n = 15u;
    memset(&ring[at], 0, sizeof ring[at]);
    memcpy(ring[at].ev, ev, strlen(ev) < 15u ? strlen(ev) : 15u);
    memcpy(ring[at].cs, cs, n);
    ring_n++;
}

/* A name for each thing one may wait for. */
static const char *name_of(const oa_event *e)
{
    switch (e->type) {
    case OA_EV_VOICE: return "voice";
    case OA_EV_TALK: return e->code == 0 ? "talk-end" : e->code == 2 ? "talk-name" : "talk";
    case OA_EV_TRANSMIT: return e->code == 0 ? "transmit-end" : "transmit";
    case OA_EV_VOICE_KEY: return "voice-key";
    case OA_EV_VOICE_DEVICES: return "voice-devices";
    case OA_EV_LANGUAGE: return "language";
    default: return e->type > 0 && (size_t)e->type < sizeof ev_names / sizeof ev_names[0] ? ev_names[e->type] : "?";
    }
}

static const char *voice_state(int state) { return state >= 0 && state <= OA_VOICE_CUT ? voice_states[state] : "?"; }

static const char *sbx_name(const char *const *names, int n, int i) { return i >= 0 && i < n ? names[i] : "?"; }

static void print_event(const oa_event *e)
{
    buf b;
    begin(&b, name_of(e));
    switch (e->type) {
    case OA_EV_ONLINE:
        put_id(&b, "id", e->session);
        put_i(&b, "again", (e->flags & OA_ONLINE_AGAIN) != 0);
        break;
    case OA_EV_RECONNECTING: put_s(&b, "text", e->text); break;
    case OA_EV_OFFLINE:
        put_i(&b, "code", e->code);
        put_i(&b, "error", e->error);
        put_s(&b, "text", e->text);
        break;
    case OA_EV_PEER_RENAMED:
        put_s(&b, "was", e->text);
        put_peer(&b, &e->peer);
        break;
    case OA_EV_PEER_CHANGED: put_peer(&b, &e->peer); break;
    case OA_EV_PEER_LEAVE:
        put_s(&b, "callsign", e->peer.callsign);
        put_id(&b, "id", e->session);
        put_i(&b, "code", e->code);
        break;
    case OA_EV_PEER_APPEAR:
        put_peer(&b, &e->peer);
        if (e->peer.kind == OA_PILOT)
            put_pose(&b, &e->pose);
        break;
    case OA_EV_POSITION:
        put_s(&b, "callsign", e->peer.callsign);
        put_pose(&b, &e->pose);
        break;
    case OA_EV_MESSAGE: put_msg(&b, &e->msg); break;
    case OA_EV_VOICE:
        put_s(&b, "state", voice_state(e->code));
        put_i(&b, "problems", e->flags);
        put_i(&b, "seconds", e->msg.code);
        put_s(&b, "text", e->text);
        break;
    case OA_EV_TALK:
        put_s(&b, "callsign", e->peer.callsign);
        put_s(&b, "label", e->peer.label);
        put_id(&b, "id", e->session);
        put_i(&b, "radio", e->flags);
        put_i(&b, "khz", e->msg.freq_khz[0]);
        put_i(&b, "transmission", e->msg.op);
        put_i(&b, "quality", e->msg.code);
        break;
    case OA_EV_TRANSMIT:
        put_i(&b, "radios", (uint32_t)e->flags);
        put_i(&b, "cut", e->msg.code);
        break;
    case OA_EV_VOICE_KEY:
        put_i(&b, "bound", e->code);
        put_s(&b, "key", e->text);
        put_s(&b, "label", e->msg.name);
        break;
    case OA_EV_LANGUAGE: put_s(&b, "text", e->text); break;
    case OA_EV_SWEATBOX:
        put_s(&b, "state", sbx_name(sbx_states, 5, e->code));
        put_i(&b, "may_operate", (e->flags & OA_SBX_MAY_OPERATE) != 0);
        put_i(&b, "may_admin", (e->flags & OA_SBX_MAY_ADMIN) != 0);
        break;
    default: break;
    }
    mutex_lock(&mu);
    end(&b);
    if (e->type == OA_EV_MESSAGE)
        remember(e->msg.type > 0 && e->msg.type <= OA_MSG_VOICE_MUTE ? msg_names[e->msg.type] : "?", e->msg.from_name);
    else if (e->type == OA_EV_SWEATBOX)
        remember("sweatbox", sbx_name(sbx_states, 5, e->code));
    else
        remember(name_of(e), e->type == OA_EV_VOICE ? voice_state(e->code) : e->peer.callsign);
    mutex_unlock(&mu);
}

/* ---- the sweatbox ---------------------------------------------------------------- */

/* The lines since last time; under mu. */
static void sbx_print_lines(void)
{
    static oa_sbx_line l[16];
    size_t i, n;
    while ((n = oa_sweatbox_lines(K, sbx_line, l, sizeof l[0], 16)) > 0)
        for (i = 0; i < n; i++) {
            buf b;
            sbx_line = l[i].seq;
            begin(&b, "sweatbox-line");
            put_i(&b, "cmd", l[i].cmd);
            put_s(&b, "kind", sbx_name(sbx_lines, 7, l[i].kind));
            if (l[i].callsign[0])
                put_s(&b, "callsign", l[i].callsign);
            put_s(&b, "text", l[i].text);
            end(&b);
        }
}

static void sbx_show_status(void)
{
    oa_sbx_status s;
    buf b;
    s.size = sizeof s;
    oa_sweatbox_status(K, &s);
    begin(&b, "sweatbox-status");
    put_s(&b, "state", sbx_name(sbx_states, 5, s.state));
    put_i(&b, "enabled", s.enabled);
    put_i(&b, "forced", s.forced);
    put_i(&b, "may_operate", s.may_operate);
    put_i(&b, "may_admin", s.may_admin);
    put_i(&b, "min_rating", s.min_rating);
    put_i(&b, "max_sessions", s.max_sessions);
    put_i(&b, "max_aircraft", s.max_aircraft);
    put_i(&b, "session", s.session);
    put_i(&b, "sessions", s.sessions);
    put_i(&b, "aircraft", s.aircraft);
    put_i(&b, "files", s.files);
    end(&b);
}

static void sbx_show_sessions(void)
{
    static oa_sbx_session s[64];
    size_t i, n = oa_sweatbox_sessions(K, s, sizeof s[0], 64);
    for (i = 0; i < n && i < 64u; i++) {
        buf b;
        begin(&b, "sweatbox-session");
        put_i(&b, "id", s[i].id);
        put_s(&b, "name", s[i].name);
        put_s(&b, "icao", s[i].icao);
        put_s(&b, "airport", s[i].airport);
        put_s(&b, "owner", s[i].owner);
        put_s(&b, "operators", s[i].operators);
        put_i(&b, "mine", s[i].mine);
        put_i(&b, "paused", s[i].paused);
        put_i(&b, "elapsed_s", s[i].elapsed_s);
        put_i(&b, "rewind_s", s[i].rewind_s);
        put_i(&b, "khz", s[i].freq_khz);
        put_i(&b, "aircraft", s[i].aircraft);
        put_i(&b, "waiting", s[i].waiting);
        put_i(&b, "spacing", s[i].spacing);
        put_i(&b, "delete_parked", s[i].delete_parked);
        put_i(&b, "reports", s[i].reports);
        end(&b);
    }
}

static void sbx_show_aircraft(void)
{
    static oa_sbx_aircraft a[512];
    size_t i, n = oa_sweatbox_aircraft(K, a, sizeof a[0], 512);
    for (i = 0; i < n && i < 512u; i++) {
        buf b;
        begin(&b, "sweatbox-aircraft");
        put_s(&b, "callsign", a[i].callsign);
        put_id(&b, "id", a[i].session);
        put_s(&b, "type", a[i].type);
        put_i(&b, "st", a[i].st);
        put_s(&b, "status", a[i].status);
        put_s(&b, "todo", a[i].todo);
        put_s(&b, "on", a[i].on);
        put_s(&b, "runway", a[i].runway);
        put_s(&b, "hold_short", a[i].hold_short);
        put_d(&b, "lat", a[i].lat, 7);
        put_d(&b, "lon", a[i].lon, 7);
        put_i(&b, "alt_ft", a[i].alt_ft);
        put_i(&b, "gs_kt", a[i].gs_kt);
        put_i(&b, "hdg", a[i].hdg);
        put_i(&b, "on_ground", a[i].on_ground);
        put_i(&b, "squawk", a[i].squawk);
        put_s(&b, "dep", a[i].dep);
        put_s(&b, "arr", a[i].arr);
        end(&b);
    }
}

static void sbx_show_files(void)
{
    static oa_sbx_file f[256];
    size_t i, n = oa_sweatbox_files(K, f, sizeof f[0], 256);
    for (i = 0; i < n && i < 256u; i++) {
        buf b;
        begin(&b, "sweatbox-file");
        put_s(&b, "kind", sbx_name(sbx_kinds, 4, f[i].kind));
        put_s(&b, "name", f[i].name);
        put_s(&b, "icao", f[i].icao);
        put_s(&b, "owner", f[i].owner);
        put_i(&b, "mine", f[i].mine);
        put_i(&b, "bytes", f[i].bytes);
        put_i(&b, "aircraft", f[i].aircraft);
        end(&b);
    }
}

static void sbx_upload(int kind, const char *name, const char *path)
{
    static char data[OA_SBX_FILE_MAX + 1u];
    FILE *f = fopen(path, "rb");
    size_t n = f != NULL ? fread(data, 1, sizeof data, f) : 0u;
    if (f != NULL)
        (void)fclose(f);
    sbx_path[0] = '\0';
    sbx_cmd = n > 0 && n <= OA_SBX_FILE_MAX ? oa_sweatbox_upload(K, kind, name, data, n) : 0;
}

/* The help with commands: for the aircraft called cs, or with a line. */
static void sbx_show_actions(const char *cs)
{
    static oa_sbx_aircraft a[512];
    oa_sbx_action q[32];
    size_t i, k, n = oa_sweatbox_aircraft(K, a, sizeof a[0], 512);
    for (i = 0; i < n && i < 512u && strcmp(a[i].callsign, cs) != 0; i++) {
    }
    if (i == n || i == 512u) {
        complain("sbx actions", cs);
        return;
    }
    n = oa_sweatbox_actions(&a[i], sizeof a[i], q, sizeof q[0], 32);
    for (k = 0; k < n && k < 32u; k++) {
        buf b;
        begin(&b, "sweatbox-action");
        put_s(&b, "label", q[k].label);
        put_s(&b, "line", q[k].line);
        put_i(&b, "more", q[k].more);
        put_i(&b, "danger", q[k].danger);
        end(&b);
    }
}

static void sbx_show_completions(const char *line)
{
    oa_sbx_completion c[16];
    size_t i, n = oa_sweatbox_complete(K, 0, line, strlen(line), c, sizeof c[0], 16);
    for (i = 0; i < n; i++) {
        buf b;
        begin(&b, "sweatbox-completion");
        put_i(&b, "at", c[i].at);
        put_i(&b, "kind", c[i].kind);
        put_s(&b, "text", c[i].text);
        put_s(&b, "hint", c[i].hint);
        end(&b);
    }
}

/* Wait for the end of the newest command and the lines before it. */
static void sbx_end(double secs)
{
    static char data[OA_SBX_FILE_MAX];
    static const char *const ends[] = {"unknown", "timeout", "done", "refused"};
    oa_sbx_progress p;
    oa_sbx_status s;
    double waited = 0.0;
    size_t n = 0;
    int written = 0;
    buf b;
    p.size = sizeof p;
    s.size = sizeof s;
    for (;; waited += 0.01) {
        int behind;
        oa_sweatbox_progress(K, sbx_cmd, &p);
        oa_sweatbox_status(K, &s);
        mutex_lock(&mu);
        behind = sbx_line < s.last_line;
        mutex_unlock(&mu);
        if ((p.state != OA_SBX_P_RUNNING && !behind) || waited > secs)
            break;
        thread_sleep_ms(10);
    }
    if (p.state == OA_SBX_P_DONE && sbx_path[0] != '\0' && oa_sweatbox_take(K, sbx_cmd, data, sizeof data, &n) == 1) {
        FILE *f = fopen(sbx_path, "wb");
        written = f != NULL && fwrite(data, 1, n, f) == n;
        if (f != NULL && fclose(f) != 0)
            written = 0;
    }
    mutex_lock(&mu);
    begin(&b, "sweatbox-done");
    put_i(&b, "cmd", sbx_cmd);
    put_s(&b, "state", sbx_name(ends, 4, p.state));
    put_i(&b, "bytes", p.done);
    put_i(&b, "written", written);
    end(&b);
    if (p.state == OA_SBX_P_RUNNING || (p.state == OA_SBX_P_DONE && sbx_path[0] != '\0' && !written))
        failed = 1;
    mutex_unlock(&mu);
}

/* ---- the aircraft and the events (a thread of its own) ------------------------ */

static void frame(double dt)
{
    double brg = own.heading * DEG;
    own.heading = fmod(own.heading + turn_dps * dt + 360.0, 360.0);
    own.bank = turn_dps == 0.0 || own.on_ground ? 0.0 : atan(gs_ms * turn_dps * DEG / 9.81) / DEG;
    own.pitch_rate = turn_dps * sin(own.bank * DEG); /* about the aircraft's axes */
    own.yaw_rate = turn_dps * cos(own.bank * DEG);
    if (!own.paused) {
        own.lat += gs_ms * dt * cos(brg) / 111194.93;
        own.lon += gs_ms * dt * sin(brg) / (111194.93 * cos(own.lat * DEG));
        own.alt_ft += own.vu * dt / 0.3048;
    }
    own.vn = gs_ms * cos(own.heading * DEG);
    own.ve = gs_ms * sin(own.heading * DEG);
    own.pressure_alt_ft = own.alt_ft + pressure_ft;
    own.size = sizeof own;
    own.have_velocity = 1;
    (void)oa_set_own(K, &own);
    own.teleported = 0;
}

static void pump(void *arg)
{
    oa_event e;
    unsigned step = 1000u / hz;
    long long last = loop_now_us(), now;
    int stop;
    (void)arg;
    do {
        e.size = sizeof e;
        while (oa_next(K, &e))
            print_event(&e);
        mutex_lock(&mu);
        sbx_print_lines();
        now = loop_now_us(); /* a pass takes longer than its sleep: fly as far as the speed says */
        if (flying)
            frame((double)(now - last) / 1e6);
        last = now;
        stop = done;
        mutex_unlock(&mu);
        thread_sleep_ms(step);
    } while (!stop);
}

/* ---- commands ------------------------------------------------------------------- */

static double num(const char *s)
{
    double v = 0;
    if (s == NULL || slice_to_double(slice_cstr(s), &v) != 0)
        complain("number", s ? s : "missing");
    return v;
}

static int32_t whole(const char *s)
{
    int v = 0;
    if (s == NULL || slice_to_int(slice_cstr(s), -2147483647, 2147483647, &v) != 0)
        complain("whole number", s ? s : "missing");
    return v;
}

static uint32_t natural(const char *s)
{
    int32_t v = whole(s);
    return v < 0 ? 0u : (uint32_t)v;
}

/* Which of names is s, or -1. */
static int index_of(const char *s, const char *const *names, int n)
{
    int i;
    for (i = 0; s != NULL && i < n; i++)
        if (strcmp(names[i], s) == 0)
            return i;
    return -1;
}

static uint32_t khz_list(const char *s, uint32_t out[8])
{
    uint32_t n = 0;
    while (*s && n < 8u) {
        const char *e = strchr(s, ',');
        size_t k = e ? (size_t)(e - s) : strlen(s);
        uint64_t v;
        if (slice_to_u64(slice_make(s, k), 10, &v) != 0 || v > 999999u) {
            complain("frequency in kHz", s);
            break;
        }
        out[n++] = (uint32_t)v;
        s += k + (e != NULL);
    }
    return n;
}

static void dest(oa_msg *m, const char *to)
{
    static const char *const names[] = {"server",    "",         "all",        "supervisors", "atc", "pilots", "",
                                        "atc-chat", "atc-nearby", "nearby"};
    int i = index_of(to, names, 10);
    if (to[0] == '@') {
        m->dest = OA_TO_FREQUENCY;
        m->nfreq = khz_list(to + 1, m->freq_khz);
    } else if (i >= 0) {
        m->dest = i;
    } else {
        m->dest = OA_TO_PEER;
        m->to_name = to;
    }
}

static void args_from(oa_msg *m, char **a, int n, int from)
{
    int i;
    for (i = from; i < n && m->argc < 32u; i++)
        m->argv[m->argc++] = a[i];
}

static void send_msg(const char *cmd, oa_msg *m)
{
    m->size = sizeof *m;
    if (oa_send(K, m) != 0)
        complain(cmd, "refused: not online, or not a valid message");
}

static void plan_from(oa_plan *p, char **a, int n, int from)
{
    const char *f[PLAN_KEYS];
    int i;
    memset(f, 0, sizeof f);
    for (i = from; i < n; i++) {
        char *eq = strchr(a[i], '=');
        int k;
        if (eq == NULL) {
            complain("plan", a[i]);
            continue;
        }
        *eq = '\0';
        k = index_of(a[i], plan_keys, (int)PLAN_KEYS);
        if (k < 0)
            complain("plan", a[i]);
        else
            f[k] = eq + 1;
    }
    memcpy(p, f, sizeof f);
}

static void do_connect(char **a, int n, const char *rest)
{
    static const char *const roles[] = {"", "pilot", "atc", "observer"};
    oa_login l;
    char *rating = n > 1 ? strchr(a[1], ':') : NULL;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    if (n < 5) {
        complain("connect", "connect ROLE CS CID PASSWORD [NAME]");
        return;
    }
    if (rating != NULL)
        *rating++ = '\0';
    l.role = index_of(a[1], roles, 4);
    l.callsign = a[2];
    l.cid = natural(a[3]);
    l.password = strcmp(a[4], "-") == 0 ? "" : a[4];
    l.real_name = n > 5 ? rest : a[2];
    l.rating = rating != NULL ? whole(rating) : l.role == OA_ATC ? 2 : 1;
    if (oa_connect(K, &l) != 0)
        complain("connect", "refused: a session is up, or a field is not valid");
}

static void do_wait(char **a, int n)
{
    const char *cs = NULL;
    double secs = 10.0, waited = 0.0;
    unsigned long at = strcmp(a[0], "seen") == 0 ? 0 : ring_seen;
    if (n > 2 && slice_to_double(slice_cstr(a[n - 1]), &secs) != 0)
        cs = a[n - 1];
    if (n > 3)
        cs = a[2];
    while (waited <= secs) {
        int hit = 0;
        mutex_lock(&mu);
        if (ring_n > RING && at < ring_n - RING)
            at = ring_n - RING;
        while (!hit && at < ring_n) {
            hit = strcmp(ring[at % RING].ev, a[1]) == 0 && (cs == NULL || strcmp(ring[at % RING].cs, cs) == 0);
            at++;
        }
        if (at > ring_seen)
            ring_seen = at;
        mutex_unlock(&mu);
        if (hit)
            return;
        thread_sleep_ms(10);
        waited += 0.01;
    }
    {
        buf b;
        mutex_lock(&mu);
        begin(&b, "wait-timeout");
        put_s(&b, "event", a[1]);
        put_s(&b, "callsign", cs ? cs : "");
        end(&b);
        failed = 1;
        mutex_unlock(&mu);
    }
}

static void show_peers(void)
{
    static oa_peer p[1024];
    size_t i, n = oa_peers(K, p, 1024);
    for (i = 0; i < n && i < 1024u; i++) {
        buf b;
        begin(&b, "peer");
        put_peer(&b, &p[i]);
        end(&b);
    }
    {
        buf b;
        begin(&b, "peers");
        put_i(&b, "count", (long long)n);
        end(&b);
    }
}

static void show_status(void)
{
    static const char *const states[] = {"offline", "connecting", "online", "reconnecting"};
    oa_status s;
    buf b;
    s.size = sizeof s;
    oa_get_status(K, &s);
    begin(&b, "status");
    put_s(&b, "state", s.state >= 0 && s.state <= 3 ? states[s.state] : "?");
    put_s(&b, "callsign", s.callsign);
    put_i(&b, "holding", s.holding);
    put_i(&b, "device_login", s.device_login);
    put_i(&b, "peers", s.peers);
    put_i(&b, "peers_direct", s.peers_direct);
    put_i(&b, "rtt_ms", s.rtt_ms);
    put_d(&b, "demand_hz", (double)s.demand_hz, 1);
    put_i(&b, "messages_in", (long long)s.messages_in);
    put_i(&b, "messages_out", (long long)s.messages_out);
    put_i(&b, "states_in", (long long)s.states_in);
    put_i(&b, "states_out", (long long)s.states_out);
    put_i(&b, "reconnects", (long long)s.reconnects);
    put_i(&b, "resumes", (long long)s.resumes);
    end(&b);
}

static void show_pose(const char *cs)
{
    oa_peer p;
    oa_pose q;
    buf b;
    if (oa_find(K, cs, &p) != 0 || oa_pose_now(K, p.session, &q) != 0) {
        complain("pose", cs);
        return;
    }
    begin(&b, "pose");
    put_s(&b, "callsign", cs);
    put_pose(&b, &q);
    end(&b);
}

/* What changes the aircraft; 0 if it is no such command. */
static int fly_command(char **a, int n)
{
    static const char *const modes[] = {"standby", "c", "ident"};
    const char *c = a[0], *v = n > 1 ? a[1] : NULL;
    if (strcmp(c, "pos") == 0) {
        if (n < 6) {
            complain("pos", "pos LAT LON ALT_FT HEADING GS_KT [VS_FPM]");
            return 1;
        }
        own.teleported = flying;
        own.lat = num(a[1]);
        own.lon = num(a[2]);
        own.alt_ft = num(a[3]);
        own.heading = num(a[4]);
        gs_ms = num(a[5]) / 1.9438444924406048;
        own.vu = n > 6 ? num(a[6]) * 0.3048 / 60.0 : 0.0;
        flying = 1;
    } else if (strcmp(c, "turn") == 0) {
        turn_dps = num(v);
    } else if (strcmp(c, "climb") == 0) {
        own.vu = num(v) * 0.3048 / 60.0;
    } else if (strcmp(c, "pressure") == 0) {
        own.have_pressure_alt = v != NULL && strcmp(v, "-") != 0;
        pressure_ft = own.have_pressure_alt ? num(v) : 0.0;
    } else if (strcmp(c, "terrain") == 0) {
        own.have_ground = v != NULL && strcmp(v, "-") != 0;
        own.ground_alt_ft = own.have_ground ? num(v) : 0.0;
    } else if (strcmp(c, "speed") == 0) {
        gs_ms = num(v) / 1.9438444924406048;
    } else if (strcmp(c, "ground") == 0) {
        own.on_ground = whole(v);
    } else if (strcmp(c, "pause") == 0) {
        own.paused = whole(v);
    } else if (strcmp(c, "freeze") == 0) {
        flying = 0;
    } else if (strcmp(c, "xpdr") == 0) {
        int m = index_of(v, modes, 3);
        if (m < 0)
            complain("xpdr", v ? v : "missing");
        else
            own.xpdr = m;
        if (n > 2)
            own.squawk = whole(a[2]);
    } else if (strcmp(c, "lights") == 0) {
        own.lights = whole(v);
    } else if (strcmp(c, "config") == 0) {
        own.config = whole(v);
    } else if (strcmp(c, "flaps") == 0) {
        own.flaps = whole(v);
    } else if (strcmp(c, "engines") == 0) {
        own.engines = whole(v);
    } else {
        return 0;
    }
    return 1;
}

/* What sends a message; 0 if it is no such command. */
static int message_command(char **a, int n, const char *rest)
{
    static const char *const ops[] = {"", "request", "accept", "refuse", "cancel"};
    static oa_plan plan;
    const char *c = a[0];
    int about = strcmp(c, "query-about") == 0;
    oa_msg m;
    memset(&m, 0, sizeof m);
    if (strcmp(c, "text") == 0 && n >= 3) {
        m.type = OA_MSG_TEXT;
        dest(&m, a[1]);
        m.text = rest;
    } else if ((about && n >= 4) || ((strcmp(c, "query") == 0 || strcmp(c, "reply") == 0) && n >= 3)) {
        int k = 0;
        m.type = c[0] == 'q' ? OA_MSG_QUERY : OA_MSG_REPLY;
        if (slice_to_int(slice_cstr(a[1]), 0, 255, &k) != 0)
            m.name = a[1];
        m.op = k;
        dest(&m, a[2]);
        if (about)
            m.target_name = a[3];
        args_from(&m, a, n, about ? 4 : 3);
    } else if (strcmp(c, "plane-request") == 0 && n == 2) {
        m.type = OA_MSG_PLANE_REQUEST;
        dest(&m, a[1]);
    } else if (strcmp(c, "plane-info") == 0 && n >= 2) {
        m.type = OA_MSG_PLANE_INFO;
        dest(&m, a[1]);
        args_from(&m, a, n, 2);
    } else if (strcmp(c, "atis") == 0 && n >= 3) {
        m.type = OA_MSG_ATIS;
        dest(&m, a[1]);
        m.op = whole(a[2]);
        m.text = n > 3 ? a[3] : "";
    } else if (strcmp(c, "handoff") == 0 && n == 4) {
        m.type = OA_MSG_HANDOFF;
        m.op = index_of(a[1], ops, 5);
        dest(&m, a[2]);
        m.target_name = a[3];
    } else if (strcmp(c, "pointout") == 0 && n == 3) {
        m.type = OA_MSG_POINTOUT;
        dest(&m, a[1]);
        m.target_name = a[2];
    } else if (strcmp(c, "atc-data") == 0 && n >= 4) {
        m.type = OA_MSG_ATC_DATA;
        m.op = whole(a[1]);
        dest(&m, a[2]);
        m.target_name = strcmp(a[3], "-") == 0 ? NULL : a[3];
        args_from(&m, a, n, 4);
    } else if (strcmp(c, "squawk") == 0 && n >= 3) {
        m.type = OA_MSG_SQUAWK;
        dest(&m, a[1]);
        m.code = whole(a[2]);
        m.flags = n > 3;
    } else if (strcmp(c, "plan") == 0 && n >= 2) {
        int amend = strcmp(a[1], "amend") == 0;
        m.type = OA_MSG_FLIGHT_PLAN;
        m.op = amend ? 2 : 1;
        m.target_name = amend && n > 2 ? a[2] : NULL;
        plan_from(&plan, a, n, amend ? 3 : 2);
        m.plan = &plan;
    } else if (strcmp(c, "plan-request") == 0 && n == 2) {
        m.type = OA_MSG_PLAN_REQUEST;
        m.target_name = a[1];
    } else if (strcmp(c, "metar") == 0 && n == 2) {
        m.type = OA_MSG_METAR_REQUEST;
        m.name = a[1];
    } else if (strcmp(c, "kill") == 0 && n >= 3) {
        m.type = OA_MSG_KILL;
        m.target_name = a[1];
        m.text = rest;
    } else if (strcmp(c, "voice-mute") == 0 && n >= 3) {
        m.type = OA_MSG_VOICE_MUTE;
        m.target_name = a[1];
        m.code = whole(a[2]);
        m.text = n > 3 ? a[3] : "";
    } else {
        return 0;
    }
    send_msg(c, &m);
    return 1;
}

/* ---- voice: the probe is the microphone and the headset ---------------------------- */

#define SECOND 48000u

static mutex_t vm;              /* everything below, but not the calls that wait */
static struct {
    int mode, stop, running, raw, consumer;
    thread_t clock, taker;
    double tone, phase;
    float *in;                  /* file-in */
    size_t nin, at;
    wavout *out;                /* file-out */
    float last[SECOND];         /* the last second heard */
    size_t nlast;
    int keyed;                  /* mode OPUS: the probe encodes */
    uint32_t radios;
    voice_encoder *enc;
    unsigned long frames, lost, begins, ends, stand_ins, refused;
} vo;
static oa_radios radios;
static oa_sites sites;

/* 48 kHz, 16 bits, mono; the caller frees *out. */
static int read_wav(const char *path, float **out, size_t *n)
{
    uint8_t h[12], c[8], fmt[16] = {0};
    float *x = NULL;
    size_t i, size = 0;
    int ok = 0;
    FILE *f = fopen(path, "rb");
    *out = NULL;
    *n = 0;
    if (f == NULL)
        return -1;
    if (fread(h, 1, 12, f) == 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVE", 4) == 0) {
        while (!ok && fread(c, 1, 8, f) == 8) {
            size = c[4] | (size_t)c[5] << 8 | (size_t)c[6] << 16 | (size_t)c[7] << 24;
            if (memcmp(c, "data", 4) == 0)
                ok = 1;
            else if (memcmp(c, "fmt ", 4) == 0 && size >= 16 && fread(fmt, 1, 16, f) == 16)
                (void)fseek(f, (long)(size - 16u + size % 2u), SEEK_CUR);
            else if (fseek(f, (long)(size + size % 2u), SEEK_CUR) != 0)
                break;
        }
    }
    ok = ok && fmt[0] == 1 && fmt[2] == 1 && fmt[4] == 0x80 && fmt[5] == 0xbb && fmt[6] == 0 && fmt[14] == 16 &&
         size > 1 && size <= 64u << 20;
    if (ok)
        x = malloc(size / 2u * sizeof *x);
    for (i = 0; x != NULL && i < size / 2u && fread(c, 1, 2, f) == 2; i++)
        x[i] = (float)(int16_t)(uint16_t)(c[0] | c[1] << 8) / 32768.0f;
    (void)fclose(f);
    if (x == NULL)
        return -1;
    *out = x;
    *n = i;
    return i > 0 ? 0 : -1;
}

/* vm is held. */
static void microphone(float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (vo.nin > 0) {
            x[i] = vo.in[vo.at];
            vo.at = (vo.at + 1u) % vo.nin;
        } else {
            x[i] = vo.tone > 0.0 ? (float)(0.3 * sin(vo.phase)) : 0.0f;
            vo.phase = fmod(vo.phase + 2.0 * 180.0 * DEG * vo.tone / 48000.0, 360.0 * DEG);
        }
    }
}
static void hear(const float *x, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        vo.last[vo.nlast++ % SECOND] = x[i];
    if (vo.out != NULL)
        wavout_put(vo.out, x, n);
}

/* Samples at the pace of a sound card. */
static void card(void *arg)
{
    long long next = loop_now_us();
    int stop = 0;
    (void)arg;
    while (!stop) {
        float x[960];
        uint8_t opus[VOICE_OPUS_MAX];
        long long now = loop_now_us();
        size_t n = vo.mode == OA_VOICE_PCM ? 480 : 960;
        if (now < next) {
            thread_sleep_ms((unsigned)((next - now) / 1000 + 1));
            continue;
        }
        next = now - next > 200000 ? now : next + (long long)n * 1000 / 48;
        mutex_lock(&vm);
        stop = vo.stop;
        microphone(x, n);
        if (vo.mode == OA_VOICE_OPUS && vo.keyed) {
            int k = voice_encode(vo.enc, x, opus);
            if (k <= 0 || oa_voice_send(K, vo.radios, opus, (size_t)k, 0) != 0)
                vo.refused++;
        }
        mutex_unlock(&vm);
        if (vo.mode == OA_VOICE_PCM) {
            oa_voice_put_pcm(K, x, n);
            oa_voice_get_pcm(K, x, NULL, n);
            mutex_lock(&vm);
            hear(x, n);
            mutex_unlock(&vm);
        }
    }
}

/* Mode OPUS: what is received. */
static void take(void *arg)
{
    static oa_voice_frame f;
    float x[960];
    int r;
    (void)arg;
    f.size = sizeof f;
    while ((r = oa_voice_next(K, &f, 100)) >= 0) {
        if (r == 0)
            continue;
        mutex_lock(&vm);
        vo.frames++;
        vo.lost += f.lost;
        vo.begins += (f.flags & OA_FRAME_BEGIN) != 0;
        vo.ends += (f.flags & OA_FRAME_END) != 0;
        vo.stand_ins += (f.flags & OA_FRAME_STAND_IN) != 0;
        if (f.format == OA_SOUND_F32 && f.len == sizeof x) {
            memcpy(x, f.data, sizeof x);
            hear(x, 960);
        }
        mutex_unlock(&vm);
    }
}

static void voice_off(void)
{
    if (!vo.running)
        return;
    mutex_lock(&vm);
    vo.stop = 1;
    mutex_unlock(&vm);
    if (vo.mode != OA_VOICE_DEVICES)
        thread_join(vo.clock);
    oa_voice_stop(K);
    if (vo.consumer)
        thread_join(vo.taker);
    voice_encoder_free(vo.enc);
    vo.enc = NULL;
    vo.running = vo.consumer = vo.keyed = 0;
}

static void voice_on(const char *how, const char *settings)
{
    static const char *const modes[] = {"pcm", "rendered", "raw", "devices"};
    oa_voice_config c;
    char err[200];
    int m = how != NULL ? index_of(how, modes, 4) : 0;
    if (m < 0) {
        complain("voice on", "pcm, rendered, raw or devices");
        return;
    }
    voice_off();
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.mode = m == 0 ? OA_VOICE_PCM : m == 3 ? OA_VOICE_DEVICES : OA_VOICE_OPUS;
    c.receive = m == 2 ? OA_RECEIVE_RAW : OA_RECEIVE_RENDERED;
    c.format = m == 1 ? OA_SOUND_F32 : OA_SOUND_OPUS;
    c.settings_file = settings;
    if (oa_voice_start(K, &c, err, sizeof err) != 0) {
        complain("voice on", err);
        return;
    }
    mutex_lock(&vm);
    vo.mode = c.mode;
    vo.stop = 0;
    vo.nlast = 0;
    vo.frames = vo.lost = vo.begins = vo.ends = vo.stand_ins = vo.refused = 0;
    vo.running = 1;
    mutex_unlock(&vm);
    if (c.mode == OA_VOICE_OPUS) {
        vo.enc = voice_encoder_new(16000, 5);
        vo.consumer = vo.enc != NULL && thread_start(&vo.taker, take, NULL) == 0;
    }
    if (c.mode != OA_VOICE_DEVICES && ((c.mode == OA_VOICE_OPUS && !vo.consumer) || thread_start(&vo.clock, card, NULL) != 0)) {
        (void)fputs("adapter-probe: out of memory or threads\n", stderr);
        exit(2);
    }
}

static void show_voice(double pitch)
{
    static oa_voice_status s;
    double all = 0.0, tone = 0.0, s1 = 0.0, s2 = 0.0, k = 2.0 * cos(360.0 * DEG * pitch / 48000.0);
    size_t i, n;
    buf b;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    oa_get_voice_status(K, &s);
    mutex_lock(&vm);
    n = vo.nlast < SECOND ? vo.nlast : SECOND;
    for (i = 0; i < n; i++) {
        double x = (double)vo.last[(vo.nlast - n + i) % SECOND], s0 = x + k * s1 - s2;
        s2 = s1;
        s1 = s0;
        all += x * x;
        if ((i + 1u) % 960u == 0) {
            tone += (s1 * s1 + s2 * s2 - k * s1 * s2) * 2.0 / 960.0;
            s1 = s2 = 0.0;
        }
    }
    begin(&b, "voice-status");
    put_s(&b, "state", voice_state(s.state));
    put_i(&b, "offered", s.offered);
    put_i(&b, "problems", s.problems);
    put_i(&b, "seconds", s.seconds);
    put_i(&b, "receiving", s.receiving);
    put_i(&b, "transmitting", s.transmitting);
    put_i(&b, "keyed", s.keyed);
    put_d(&b, "mic_level", (double)s.mic_level, 3);
    put_d(&b, "headset_level", (double)s.headset_level, 3);
    put_d(&b, "speaker_level", (double)s.speaker_level, 3);
    put_i(&b, "delay_ms", s.delay_ms);
    put_i(&b, "jitter_ms", s.jitter_ms);
    put_i(&b, "loss_in", s.loss_in);
    put_i(&b, "loss_out", s.loss_out);
    put_i(&b, "copies", s.copies);
    put_i(&b, "frames_in", s.frames_in);
    put_i(&b, "copies_in", s.copies_in);
    put_i(&b, "lost", s.lost);
    put_i(&b, "late", s.late);
    put_i(&b, "duplicate", s.duplicate);
    put_i(&b, "dropped_in", s.dropped_in);
    put_i(&b, "concealed_ms", s.concealed_ms);
    put_i(&b, "frames_out", s.frames_out);
    put_i(&b, "dropped_out", s.dropped_out);
    put_s(&b, "input", s.input);
    put_s(&b, "headset", s.headset);
    put_s(&b, "speaker", s.speaker);
    put_s(&b, "text", s.text);
    put_d(&b, "rms", n > 0 ? sqrt(all / (double)n) : 0.0, 4);
    put_d(&b, "tone", all > 0.0 ? tone / all : 0.0, 3);
    if (vo.mode == OA_VOICE_OPUS) {
        put_i(&b, "taken", (long long)vo.frames);
        put_i(&b, "taken_lost", (long long)vo.lost);
        put_i(&b, "begins", (long long)vo.begins);
        put_i(&b, "ends", (long long)vo.ends);
        put_i(&b, "stand_ins", (long long)vo.stand_ins);
        put_i(&b, "refused", (long long)vo.refused);
    }
    mutex_unlock(&vm);
    key(&b, "radios");
    buf_putc(&b, '[');
    for (i = 0, n = 0; i < OA_RADIOS; i++) {
        if (s.radio[i].freq_khz == 0)
            continue;
        if (n++ > 0)
            buf_putc(&b, ',');
        buf_putc(&b, '{');
        put_i(&b, "index", (long long)i);
        put_i(&b, "khz", s.radio[i].freq_khz);
        put_i(&b, "receiving", s.radio[i].receiving);
        put_i(&b, "transmitting", s.radio[i].transmitting);
        put_s(&b, "callsign", s.radio[i].callsign);
        put_i(&b, "quality", s.radio[i].quality);
        buf_putc(&b, '}');
    }
    buf_putc(&b, ']');
    end(&b);
}

static void show_devices(void)
{
    static oa_audio_device d[64];
    size_t i, n = oa_voice_devices(K, d, 64);
    for (i = 0; i < n && i < 64u; i++) {
        buf b;
        begin(&b, "device");
        put_s(&b, "id", d[i].id);
        put_s(&b, "name", d[i].name);
        put_i(&b, "input", d[i].input);
        put_i(&b, "default", d[i].is_default);
        end(&b);
    }
}

/* ID,ID,... */
static uint32_t site_list(const char *s, uint8_t out[OA_SITES])
{
    uint32_t n = 0;
    while (*s && n < OA_SITES) {
        const char *e = strchr(s, ',');
        size_t k = e ? (size_t)(e - s) : strlen(s);
        uint64_t v;
        if (slice_to_u64(slice_make(s, k), 10, &v) != 0 || v > 255u) {
            complain("site", s);
            break;
        }
        out[n++] = (uint8_t)v;
        s += k + (e != NULL);
    }
    return n;
}

static void set_radio(char **a, int n)
{
    static const char *const how[] = {"", "rx", "tx", "rxtx"};
    oa_radio r;
    uint32_t i, khz[8];
    int k;
    memset(&r, 0, sizeof r);
    r.index = whole(a[1]);
    r.volume = 1.0f;
    r.rx = r.tx = 1;
    for (i = 0; i < radios.n && radios.radio[i].index != r.index; i++) {
    }
    if (strcmp(a[2], "off") == 0) {
        if (i < radios.n)
            radios.radio[i] = radios.radio[--radios.n];
    } else {
        r.freq_khz = khz_list(a[2], khz) == 1 ? khz[0] : 0;
        for (k = 3; k < n; k++) {
            int m = index_of(a[k], how, 4);
            if (m > 0) {
                r.rx = m & 1;
                r.tx = m >> 1;
            } else if (strncmp(a[k], "volume=", 7) == 0) {
                r.volume = (float)num(a[k] + 7);
            } else if (strncmp(a[k], "mute=", 5) == 0) {
                r.mute = whole(a[k] + 5);
            } else if (strncmp(a[k], "speaker=", 8) == 0) {
                r.speaker = whole(a[k] + 8);
            } else if (strncmp(a[k], "group=", 6) == 0) {
                r.group = whole(a[k] + 6);
            } else if (strncmp(a[k], "sites=", 6) == 0) {
                r.nsites = site_list(a[k] + 6, r.site);
            } else {
                complain("radio", a[k]);
            }
        }
        if (i == OA_RADIOS) {
            complain("radio", "32 at most");
            return;
        }
        radios.radio[i] = r;
        radios.n += i == radios.n;
    }
    radios.size = sizeof radios;
    if (oa_set_radios(K, &radios) != 0)
        complain("radio", "refused: not valid");
}

static void set_site(char **a, int n)
{
    if (n == 2 && strcmp(a[1], "clear") == 0) {
        sites.n = 0;
    } else if (n >= 5 && sites.n < OA_SITES) {
        oa_site *s;
        uint32_t i, id = natural(a[1]);
        for (i = 0; i < sites.n && sites.site[i].id != id; i++) {
        }
        s = &sites.site[i];
        memset(s, 0, sizeof *s);
        s->id = id;
        s->lat = num(a[2]);
        s->lon = num(a[3]);
        s->height_ft = num(a[4]);
        s->above_ground = n > 5 && strcmp(a[5], "ground") == 0;
        sites.n += i == sites.n;
    } else {
        complain("site", "site ID LAT LON HEIGHT_FT [msl|ground]");
        return;
    }
    sites.size = sizeof sites;
    if (oa_set_sites(K, &sites) != 0)
        complain("site", "refused: not valid");
}

static void record(char **a, int n)
{
    static uint16_t len[13000];
    float *x, y[960];
    size_t nx, i, k, at = 0;
    voice_encoder *enc;
    uint8_t *data;
    oa_recording r;
    if (strcmp(a[3], "-") == 0) {
        if (oa_voice_loop(K, whole(a[1]), NULL) != 0)
            complain("recording", "refused");
        return;
    }
    if (read_wav(a[3], &x, &nx) != 0) {
        complain("recording", "not a WAV file of 48 kHz, 16 bits, mono");
        return;
    }
    memset(&r, 0, sizeof r);
    enc = voice_encoder_new(16000, 5);
    data = malloc(262144u + VOICE_OPUS_MAX);
    for (i = 0; enc != NULL && data != NULL && i < nx && r.npackets < 13000u && at < 262144u; i += 960) {
        int m;
        for (k = 0; k < 960; k++)
            y[k] = i + k < nx ? x[i + k] : 0.0f;
        m = voice_encode(enc, y, data + at);
        if (m <= 0)
            break;
        len[r.npackets++] = (uint16_t)m;
        at += (size_t)m;
    }
    r.size = sizeof r;
    r.freq_khz = natural(a[2]);
    r.data = data;
    r.len = len;
    r.pause_ms = n > 4 ? natural(a[4]) : 2000u;
    if (oa_voice_loop(K, whole(a[1]), &r) != 0)
        complain("recording", "refused: not valid, or too long");
    voice_encoder_free(enc);
    free(data);
    free(x);
}

static void file_in(const char *path)
{
    float *x = NULL;
    size_t n = 0;
    if (strcmp(path, "-") != 0 && read_wav(path, &x, &n) != 0)
        complain("file-in", "not a WAV file of 48 kHz, 16 bits, mono");
    mutex_lock(&vm);
    free(vo.in);
    vo.in = x;
    vo.nin = n;
    vo.at = 0;
    mutex_unlock(&vm);
}

static void file_out(const char *path)
{
    wavout *was, *now = NULL;
    mutex_lock(&vm);
    was = vo.out;
    vo.out = NULL;
    mutex_unlock(&vm);
    wavout_close(was); /* may take a moment: not while the sound waits. First, for it may be the same file. */
    if (strcmp(path, "-") != 0 && (now = wavout_open(path)) == NULL)
        complain("file-out", path);
    mutex_lock(&vm);
    vo.out = now;
    mutex_unlock(&vm);
}

static void press(int on, uint32_t which)
{
    uint32_t i;
    if (vo.mode != OA_VOICE_OPUS) {
        oa_ptt(K, which, on);
        return;
    }
    mutex_lock(&vm);
    for (i = 0; which == 0 && i < radios.n; i++)
        vo.radios |= radios.radio[i].tx ? 1u << radios.radio[i].index : 0u;
    if (which != 0)
        vo.radios = which;
    if (vo.keyed && !on)
        (void)oa_voice_send(K, vo.radios, NULL, 0, 1);
    vo.keyed = on;
    if (!on)
        vo.radios = 0;
    mutex_unlock(&vm);
}

/* 0 if it is no such command. */
static int voice_command(char **a, int n)
{
    const char *c = a[0], *v = n > 1 ? a[1] : "";
    if (strcmp(c, "voice") == 0 && strcmp(v, "on") == 0) {
        voice_on(n > 2 ? a[2] : NULL, n > 3 ? a[3] : NULL);
    } else if (strcmp(c, "voice") == 0 && strcmp(v, "off") == 0) {
        voice_off();
    } else if (strcmp(c, "voice") == 0 && strcmp(v, "status") == 0) {
        show_voice(n > 2 ? num(a[2]) : 1000.0);
    } else if (strcmp(c, "voice") == 0 && strcmp(v, "devices") == 0) {
        show_devices();
    } else if (strcmp(c, "voice") == 0 && strcmp(v, "learn") == 0 && n == 3) {
        oa_voice_learn(K, whole(a[2]));
    } else if (strcmp(c, "radio") == 0 && n >= 3) {
        set_radio(a, n);
    } else if (strcmp(c, "site") == 0 && n >= 2) {
        set_site(a, n);
    } else if (strcmp(c, "ptt") == 0 && n >= 2) {
        press(whole(v), n > 2 ? natural(a[2]) : 0u);
    } else if (strcmp(c, "tone") == 0 && n == 2) {
        file_in("-");
        mutex_lock(&vm);
        vo.tone = num(v);
        mutex_unlock(&vm);
    } else if (strcmp(c, "file-in") == 0 && n == 2) {
        file_in(v);
    } else if (strcmp(c, "file-out") == 0 && n == 2) {
        file_out(v);
    } else if (strcmp(c, "recording") == 0 && n >= 4) {
        record(a, n);
    } else {
        return 0;
    }
    return 1;
}

/* The computer's devices are out of reach, for this program and the library:
 * nobody who runs a test is listened to by mistake. */
static void no_devices(void)
{
    audio_no_devices();
#ifdef _WIN32
    (void)_putenv("OPENFSD_VOICE_TEST=1");
#else
    (void)setenv("OPENFSD_VOICE_TEST", "1", 1);
#endif
}

/* "sbx ...", but `end`; 0 if there is no such command. rest: from the third word on. */
static int sbx_command(char **a, int n, const char *rest)
{
    const char *c = n > 1 ? a[1] : "";
    int kind = n > 2 ? index_of(a[2], sbx_kinds, 4) : -1;
    if (strcmp(c, "enable") == 0 && n == 3) {
        oa_sweatbox_enable(K, whole(a[2]));
        return 1;
    }
    if (strcmp(c, "status") == 0) {
        sbx_show_status();
    } else if (strcmp(c, "sessions") == 0) {
        sbx_show_sessions();
    } else if (strcmp(c, "aircraft") == 0) {
        sbx_show_aircraft();
    } else if (strcmp(c, "files") == 0) {
        sbx_show_files();
    } else if (strcmp(c, "actions") == 0 && n == 3) {
        sbx_show_actions(a[2]);
    } else if (strcmp(c, "complete") == 0) {
        sbx_show_completions(rest);
    } else if (strcmp(c, "cancel") == 0) {
        oa_sweatbox_cancel(K, sbx_cmd);
    } else {
        sbx_path[0] = '\0';
        if (strcmp(c, "do") == 0 && n > 2) {
            sbx_cmd = oa_sweatbox_command(K, 0, rest);
        } else if (strcmp(c, "for") == 0 && n > 3) {
            oa_peer p;
            const char *line = strchr(rest, ' ');
            if (oa_find(K, a[2], &p) != 0 || line == NULL) {
                complain("sbx for", a[2]);
                return 1;
            }
            sbx_cmd = oa_sweatbox_command(K, p.session, line + 1);
        } else if (strcmp(c, "upload") == 0 && n == 5 && kind > 0) {
            sbx_upload(kind, a[3], a[4]);
        } else if (strcmp(c, "download") == 0 && n == 5 && kind > 0 && strlen(a[4]) < sizeof sbx_path) {
            memcpy(sbx_path, a[4], strlen(a[4]) + 1u);
            sbx_cmd = oa_sweatbox_download(K, kind, a[3]);
        } else {
            return 0;
        }
        if (sbx_cmd == 0)
            complain("sbx", "refused: no sweatbox there, or nothing it could be");
    }
    return 1;
}

/* Split a line in place; rest: from the third word on as it was written
 * (the fifth for connect), for texts. */
static int split(char *line, char **a, const char **rest, char *copy, size_t cap)
{
    int n = 0, want;
    char *p = line;
    size_t len = strlen(line);
    memcpy(copy, line, len < cap ? len + 1u : cap);
    copy[cap - 1u] = '\0';
    *rest = "";
    want = strncmp(line, "connect", 7) == 0 ? 5 : 2;
    while (n < MAX_ARGS) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '\0')
            break;
        if (n == want)
            *rest = copy + (p - line);
        if (strncmp(p, "route=", 6) == 0) { /* the rest of the line */
            a[n++] = p;
            break;
        }
        if (*p == '"') {
            a[n++] = ++p;
            while (*p && *p != '"')
                p++;
        } else {
            a[n++] = p;
            while (*p && *p != ' ' && *p != '\t')
                p++;
        }
        if (*p == '\0')
            break;
        *p++ = '\0';
    }
    return n;
}

/* 0 to stop. */
static int command(char *line)
{
    static char copy[8192];
    char *a[MAX_ARGS];
    const char *rest, *c;
    int n = split(line, a, &rest, copy, sizeof copy), known;
    if (n == 0 || a[0][0] == '#')
        return 1;
    c = a[0];
    if (strcmp(c, "quit") == 0)
        return 0;
    if (strcmp(c, "sleep") == 0) {
        thread_sleep_ms(natural(n > 1 ? a[1] : "0"));
        return 1;
    }
    if ((strcmp(c, "wait") == 0 || strcmp(c, "seen") == 0) && n > 1) {
        do_wait(a, n);
        return 1;
    }
    if (strcmp(c, "sbx") == 0 && n > 1 && strcmp(a[1], "end") == 0) {
        sbx_end(n > 2 ? num(a[2]) : 10.0);
        return 1;
    }
    mutex_lock(&mu);
    known = 1;
    if (strcmp(c, "connect") == 0) {
        do_connect(a, n, rest);
    } else if (strcmp(c, "disconnect") == 0) {
        oa_disconnect(K);
    } else if (strcmp(c, "abandon") == 0) {
        oa_abandon(K);
    } else if (strcmp(c, "controller") == 0 && n >= 6) {
        oa_controller t;
        int i;
        memset(&t, 0, sizeof t);
        t.size = sizeof t;
        t.facility = whole(a[1]);
        t.range_nm = natural(a[2]);
        if (strcmp(a[3], "-") != 0)
            t.nfreq = khz_list(a[3], t.freq_khz);
        for (i = 4; i + 1 < n && t.ncentres < 4u; i += 2, t.ncentres++) {
            t.lat[t.ncentres] = num(a[i]);
            t.lon[t.ncentres] = num(a[i + 1]);
        }
        if (oa_set_controller(K, &t) != 0)
            complain("controller", "refused");
    } else if (strcmp(c, "sbx") == 0) {
        known = sbx_command(a, n, rest);
    } else if (strcmp(c, "status") == 0) {
        show_status();
    } else if (strcmp(c, "peers") == 0) {
        show_peers();
    } else if (strcmp(c, "pose") == 0 && n == 2) {
        show_pose(a[1]);
    } else if (strcmp(c, "find") == 0 && n == 2) {
        oa_peer p;
        buf b;
        begin(&b, "find");
        put_i(&b, "found", oa_find(K, a[1], &p) == 0);
        end(&b);
    } else {
        known = fly_command(a, n) || message_command(a, n, rest) || voice_command(a, n);
    }
    if (!known)
        complain(c, "unknown, or arguments missing");
    mutex_unlock(&mu);
    return 1;
}

/* Set although standard error is the library's default: clients set it. */
static void on_log(void *ud, int32_t level, const char *line)
{
    (void)ud, (void)level;
    (void)fprintf(stderr, "%s\n", line);
}

int main(int argc, char **argv)
{
    static const char *const p2p[] = {"off", "group", "nearby"}, *const levels[] = {"debug", "info", "warn", "error"};
    static char line[8192];
    oa_config cfg;
    thread_t thr;
    char err[200];
    int i, real_devices = argc > 1 && strcmp(argv[argc - 1], "--real-devices") == 0;
    if (real_devices)
        argc--;
    else
        no_devices(); /* before all else */
    oa_config_init(&cfg);
    cfg.client_name = "adapter-probe";
    cfg.log_level = OA_LOG_WARN;
    cfg.log = on_log;
    for (i = 1; i + 1 < argc; i += 2) {
        const char *o = argv[i], *v = argv[i + 1];
        if (strcmp(o, "--join") == 0)
            cfg.join_link = v;
        else if (strcmp(o, "--state") == 0)
            cfg.state_dir = v;
        else if (strcmp(o, "--hold") == 0)
            cfg.hold_s = whole(v);
        else if (strcmp(o, "--position-ms") == 0)
            cfg.position_ms = natural(v);
        else if (strcmp(o, "--p2p") == 0)
            cfg.p2p = index_of(v, p2p, 3);
        else if (strcmp(o, "--p2p-group") == 0)
            cfg.p2p_group = v;
        else if (strcmp(o, "--name") == 0)
            cfg.client_name = v;
        else if (strcmp(o, "--log") == 0)
            cfg.log_level = index_of(v, levels, 4);
        else if (strcmp(o, "--hz") == 0)
            hz = natural(v);
        else
            break;
    }
    if (i < argc || cfg.join_link == NULL || hz < 1 || hz > 100 || failed) {
        (void)fputs("usage: adapter-probe --join LINK [--state DIR] [--hold S] [--position-ms N] [--p2p MODE]\n"
                    "                     [--p2p-group CODE] [--name CLIENT] [--hz N] [--log LEVEL]\n"
                    "                     [--real-devices]   (the last)\n"
                    "commands on standard input: see tests/adapter/probe.c\n",
                    stderr);
        return 2;
    }
    own.engines = 3;
    own.squawk = 2000;
    own.xpdr = OA_XPDR_MODE_C;
    own.lights = OA_LIGHT_NAV | OA_LIGHT_BEACON | OA_LIGHT_STROBE;
    K = oa_new(&cfg, err, sizeof err);
    if (K == NULL) {
        (void)fprintf(stderr, "adapter-probe: %s\n", err);
        return 2;
    }
    mutex_init(&mu);
    mutex_init(&vm);
    if (thread_start(&thr, pump, NULL) != 0) {
        oa_free(K);
        return 2;
    }
    while (fgets(line, sizeof line, stdin) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1u] == '\n' || line[n - 1u] == '\r'))
            line[--n] = '\0';
        if (!command(line))
            break;
    }
    voice_off();
    oa_disconnect(K);
    thread_sleep_ms(200); /* its last events */
    file_out("-");
    mutex_lock(&mu);
    done = 1;
    mutex_unlock(&mu);
    thread_join(thr);
    oa_free(K);
    mutex_destroy(&mu);
    return failed;
}
