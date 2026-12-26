/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* VRC's session object keeps its typed methods (what the program wants sent)
 * and its registered callbacks (what the network has said). Both stay: the
 * methods are hooked and become oa_* calls, and oa_* events call the
 * callbacks, on the client's own thread. Its socket is never created, so
 * nothing can reach a wire, and nothing here ever falls back to the client's
 * own network code, also not when the adapter is off. */
#include "vrc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

vrc_state G;
char **p_manager;
void **p_main;
void (OAN_THISCALL *f_assign)(vstr *, const char *, size_t);
void (OAN_CDECL *f_delete)(void *, size_t);
struct hostent *(WSAAPI *o_gethostbyname)(const char *);
int (WSAAPI *o_ws_connect)(SOCKET, const struct sockaddr *, int);
int (WSAAPI *o_ws_sendto)(SOCKET, const char *, int, int, const struct sockaddr *, int);

/* ---- strings ------------------------------------------------------------- */

const char *vs(const vstr *s) { return s->cap > 15u ? s->u.ptr : s->u.buf; }

static char *pool(size_t n)
{
    static char ring[65536];
    static size_t at;
    char *p;
    if (n > sizeof ring - at)
        at = 0;
    p = ring + at;
    at += n;
    return p;
}
static const char *convert(const char *in, UINT from, UINT to)
{
    WCHAR w[4096];
    char *out;
    int n;
    if (in == NULL)
        return "";
    n = MultiByteToWideChar(from, 0, in, -1, w, 4096);
    if (n <= 0) { /* longer than any field may be */
        n = MultiByteToWideChar(from, 0, in, 4000, w, 4095);
        w[n > 0 ? n : 0] = 0;
    }
    n = WideCharToMultiByte(to, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0)
        return "";
    out = pool((size_t)n);
    WideCharToMultiByte(to, 0, w, -1, out, n, NULL, NULL);
    return out;
}
/* What comes from the network, for the client: no control characters. */
const char *vrc_ansi(const char *utf8)
{
    char *out = (char *)(uintptr_t)convert(utf8, CP_UTF8, CP_ACP), *c;
    if (out[0] == '\0')
        return "";
    for (c = out; *c != '\0'; c++)
        if ((unsigned char)*c < 0x20u || *c == 0x7f)
            *c = ' ';
    return out;
}
const char *vrc_utf8(const char *ansi) { return convert(ansi, CP_ACP, CP_UTF8); }
#define A vrc_ansi
#define U vrc_utf8

static int number(const char *s) { return s != NULL ? (int)strtol(s, NULL, 10) : 0; }

/* ---- the client's session object ------------------------------------------ */

static char *sess(void)
{
    return p_manager != NULL && *p_manager != NULL ? *(char **)(*p_manager + NM_SESSION) : NULL;
}
static const char *own(void)
{
    char *s = sess();
    return s != NULL ? vs((vstr *)(void *)(s + S_CALLSIGN)) : "";
}
#define FIELD(s, off, type) (*(type *)(void *)((s) + (off)))
/* call a callback: CALL(s, CB_TEXT, (char *, const char *, ...), (args)) */
#ifdef VRC_HOST_TEST /* ../tools/host_test.c: pointers are 8 bytes there */
void *test_callback(int cb);
#define FN(s, cb) test_callback(cb)
#define UD(s, cb) ((void *)(s))
#else
#define FN(s, cb) FIELD(s, cb, void *)
#define UD(s, cb) FIELD(s, (cb) + 4, void *)
#endif
#define CALL(s, cb, types, args)                      \
    do {                                              \
        void *fn_ = FN(s, cb);                        \
        if (fn_ != NULL)                              \
            ((void(OAN_CDECL *) types)fn_) args;      \
    } while (0)

static void set_state(char *s, int st)
{
    int old = FIELD(s, S_STATE, int);
    if (old == st)
        return;
    FIELD(s, S_STATE, int) = st;
    CALL(s, CB_STATE, (char *, int, int, void *), (s, old, st, UD(s, CB_STATE)));
}

/* A line for the user in the client's own message area. 5: a number for
 * which the client only shows the text and never disconnects. */
static void say(char *s, const char *utf8)
{
    CALL(s, CB_ERROR, (char *, int, const char *, const char *, void *), (s, 5, A(utf8), "", UD(s, CB_ERROR)));
}
/* The same for good news: a line from the server, without the word "Error". */
static void tell(char *s, const char *utf8)
{
    CALL(s, CB_TEXT, (char *, const char *, const char *, const char *, void *),
         (s, "SERVER", own(), A(utf8), UD(s, CB_TEXT)));
}
/* The client shows such a text as if it had gone out. */
static void no_frequency(char *s)
{
    say(s, "Not sent: you have no primary frequency. Tick PRIM in the Communications panel first.");
}

/* ---- sending ------------------------------------------------------------- */

static int put(oa_msg *m)
{
    int rc;
    m->size = sizeof *m;
    if (!oan_enabled())
        return -1;
    rc = oa_send(oan_session(), m);
    if (rc != 0)
        oan_log("send: type %d op %d not accepted", (int)m->type, (int)m->op);
    return rc;
}
static void begin(oa_msg *m, int type, int op)
{
    memset(m, 0, sizeof *m);
    m->type = type;
    m->op = op;
}
static void target(oa_msg *m, const char *who)
{
    if (strcmp(who, own()) == 0)
        m->target = G.id; /* the own callsign is never a peer's */
    else
        m->target_name = U(who);
}
/* The client's way to say where something goes. */
static void to(oa_msg *m, const char *who)
{
    const char *p = who;
    if (who == NULL || strcmp(who, "@94835") == 0) {
        m->dest = OA_TO_ATC_NEARBY;
    } else if (strcmp(who, "SERVER") == 0) {
        m->dest = OA_TO_SERVER;
    } else if (strcmp(who, "*") == 0) {
        m->dest = OA_TO_ALL;
    } else if (strcmp(who, "*S") == 0) {
        m->dest = OA_TO_SUPERVISORS;
    } else if (strcmp(who, "*A") == 0) {
        m->dest = OA_TO_ALL_ATC;
    } else if (strcmp(who, "*P") == 0) {
        m->dest = OA_TO_ALL_PILOTS;
    } else if (strcmp(who, "@49999") == 0) {
        m->dest = OA_TO_ATC_CHAT;
    } else if (who[0] == '@') {
        m->dest = OA_TO_FREQUENCY;
        while (p != NULL && *p == '@' && m->nfreq < 8u) {
            int khz = 100000 + number(p + 1);
            if (khz != VRC_NO_FREQ)
                m->freq_khz[m->nfreq++] = (uint32_t)khz;
            p = strchr(p, '&');
            if (p != NULL)
                p++;
        }
    } else {
        m->dest = OA_TO_PEER;
        if (strcmp(who, own()) == 0)
            m->to = G.id;
        else
            m->to_name = U(who);
    }
}

void OAN_CDECL d_text(char *s, const char *who, const char *text)
{
    OAN_TRY {
        oa_msg m;
        begin(&m, OA_MSG_TEXT, 0);
        to(&m, who);
        m.text = U(text);
        if (m.dest == OA_TO_FREQUENCY && m.nfreq == 0)
            no_frequency(s);
        else
            put(&m);
    } OAN_END;
}
/* What the user types for the radio. With no transmit frequency ticked the
 * client shows the line and sends nothing, on any network, without a word. */
static int radio_sent;
void (OAN_THISCALL *o_radio_text)(void *, vstr);
void OAN_THISCALL d_radio_text(void *nm, vstr text)
{
    int any = text.len != 0; /* the text is the callee's, gone after the call */
    radio_sent = 0;
    o_radio_text(nm, text);
    OAN_TRY {
        char *s = sess();
        if (any && !radio_sent && s != NULL && FIELD(s, S_STATE, int) == VST_CONNECTED)
            no_frequency(s);
    } OAN_END;
}
void OAN_CDECL d_freq_text(char *s, int n, const int *freqs, const char *text)
{
    radio_sent = 1;
    OAN_TRY {
        oa_msg m;
        int i, chat = 0;
        begin(&m, OA_MSG_TEXT, 0);
        for (i = 0; i < n && m.nfreq < 8u; i++) {
            if (freqs[i] == VRC_ATC_CHAT)
                chat = 1;
            else if (freqs[i] != VRC_NO_FREQ)
                m.freq_khz[m.nfreq++] = (uint32_t)freqs[i];
        }
        m.text = U(text);
        if (chat) {
            oa_msg c = m;
            c.nfreq = 0;
            memset(c.freq_khz, 0, sizeof c.freq_khz);
            c.dest = OA_TO_ATC_CHAT;
            put(&c);
        }
        m.dest = OA_TO_FREQUENCY;
        if (m.nfreq > 0)
            put(&m);
        else if (!chat)
            no_frequency(s);
    } OAN_END;
}

void OAN_CDECL d_query(char *s, int op, const char *who)
{
    static const signed char KIND[] = {-1, OA_Q_COM1, OA_Q_INFO, OA_Q_ATIS, OA_Q_SERVER, OA_Q_REALNAME, OA_Q_ATC, OA_Q_CAPS, OA_Q_IP};
    OAN_TRY {
        oa_msg m;
        if (op == VQ_PLAN) {
            begin(&m, OA_MSG_PLAN_REQUEST, 0);
            target(&m, who);
            put(&m);
        } else if (op > 0 && op <= VQ_IP) {
            begin(&m, OA_MSG_QUERY, KIND[op]);
            if (op == VQ_ATC) {
                m.dest = OA_TO_SERVER;
                target(&m, who != NULL ? who : vs((vstr *)(void *)(s + S_CALLSIGN)));
            } else {
                to(&m, op == VQ_IP ? "SERVER" : who);
            }
            put(&m);
        }
    } OAN_END;
}
static void reply(const char *who, int kind, const char *a, const char *b, const char *c)
{
    oa_msg m;
    begin(&m, OA_MSG_REPLY, kind);
    to(&m, who);
    if (a != NULL)
        m.argv[m.argc++] = a;
    if (b != NULL)
        m.argv[m.argc++] = b;
    if (c != NULL)
        m.argv[m.argc++] = c;
    put(&m);
}
void OAN_CDECL d_reply(char *s, int op, const char *who, const char *value)
{
    OAN_TRY {
        char rating[12];
        if (op == VQ_COM1) {
            reply(who, OA_Q_COM1, U(value), NULL, NULL);
        } else if (op == VQ_ATIS) { /* its text form of an ATIS answer */
            d_text(s, who, value);
        } else if (op == VQ_REALNAME) {
            (void)snprintf(rating, sizeof rating, "%d", FIELD(s, S_RATING, int));
            reply(who, OA_Q_REALNAME, U(vs((vstr *)(void *)(s + S_REALNAME))), U(value), rating);
        }
    } OAN_END;
}
void OAN_CDECL d_atis(char *s, const char *who, int letter, const char *text)
{
    static const char PARTS[] = "?ATZVE"; /* index: oa op */
    (void)s;
    OAN_TRY {
        const char *p = (letter & 0xff) != 0 ? strchr(PARTS, letter & 0xff) : NULL;
        oa_msg m;
        if (p != NULL && p != PARTS) {
            begin(&m, OA_MSG_ATIS, (int)(p - PARTS));
            to(&m, who);
            m.text = U(text);
            put(&m);
        }
    } OAN_END;
}
void OAN_CDECL d_newinfo(char *s)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        begin(&m, OA_MSG_QUERY, OA_Q_NEWINFO);
        m.dest = OA_TO_ALL;
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_metar(char *s, const char *station)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        begin(&m, OA_MSG_METAR_REQUEST, 0);
        m.name = U(station);
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_plane_request(char *s, const char *who)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        begin(&m, OA_MSG_PLANE_REQUEST, 0);
        to(&m, who);
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_kill(char *s, const char *who, const char *why)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        begin(&m, OA_MSG_KILL, 0);
        target(&m, who);
        m.text = U(why);
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_amend(char *s, const char *who, const vplan *p)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        oa_plan pl;
        char n[7][12], rules[2];
        const int32_t v[7] = {p->tas, p->dep_time, p->act_dep_time, p->hrs, p->min, p->fuel_hrs, p->fuel_min};
        int i;
        for (i = 0; i < 7; i++)
            (void)snprintf(n[i], sizeof n[i], "%ld", (long)v[i]);
        rules[0] = (char)p->type;
        rules[1] = '\0';
        memset(&pl, 0, sizeof pl);
        pl.rules = rules;
        pl.aircraft = U(p->aircraft);
        pl.tas = n[0];
        pl.dep = U(p->dep);
        pl.dep_time = n[1];
        pl.act_dep_time = n[2];
        pl.alt = U(p->alt);
        pl.dest = U(p->dest);
        pl.hrs_enroute = n[3];
        pl.min_enroute = n[4];
        pl.hrs_fuel = n[5];
        pl.min_fuel = n[6];
        pl.alternate = U(p->alternate);
        pl.remarks = U(p->remarks);
        pl.route = U(p->route);
        begin(&m, OA_MSG_FLIGHT_PLAN, 2);
        target(&m, who);
        m.plan = &pl;
        put(&m);
    } OAN_END;
}

/* Handoffs offered to us: the client has one call for "refuse" (theirs) and
 * "cancel" (ours). */
static struct { char target[16], from[16]; } offered[64];
static unsigned offered_at;
static int offer_take(const char *who, const char *tgt)
{
    size_t i;
    for (i = 0; i < 64; i++)
        if (offered[i].target[0] != '\0' && strcmp(offered[i].target, tgt) == 0 && strcmp(offered[i].from, who) == 0) {
            offered[i].target[0] = '\0';
            return 1;
        }
    return 0;
}
static void handoff(int op, const char *who, const char *tgt)
{
    oa_msg m;
    begin(&m, OA_MSG_HANDOFF, op);
    to(&m, who);
    target(&m, tgt);
    put(&m);
}
void OAN_CDECL d_ho_request(char *s, const char *who, const char *tgt)
{
    (void)s;
    OAN_TRY {
        handoff(1, who, tgt);
    } OAN_END;
}
void OAN_CDECL d_ho_accept(char *s, const char *who, const char *tgt)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        (void)offer_take(who, tgt);
        handoff(2, who, tgt);
        begin(&m, OA_MSG_ATC_DATA, OA_ATC_TRACK_ACCEPTED); /* the others around see who has it */
        m.dest = OA_TO_ATC_NEARBY;
        target(&m, tgt);
        m.argv[m.argc++] = U(who);
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_ho_cancel(char *s, const char *who, const char *tgt)
{
    (void)s;
    OAN_TRY {
        handoff(offer_take(who, tgt) ? 3 : 4, who, tgt);
    } OAN_END;
}

static void atc_data(const char *who, const char *tgt, int op, const char *arg)
{
    oa_msg m;
    begin(&m, OA_MSG_ATC_DATA, op);
    to(&m, who);
    if (tgt != NULL)
        target(&m, tgt);
    if (arg != NULL)
        m.argv[m.argc++] = arg;
    put(&m);
}
void OAN_CDECL d_shared(char *s, const char *who, const char *tgt, int idx, const char *value)
{
    static const int OP[] = {OA_ATC_SCRATCHPAD, OA_ATC_VOICE_TYPE, OA_ATC_BEACON, OA_ATC_FINAL_ALT, OA_ATC_TEMP_ALT};
    (void)s;
    OAN_TRY {
        if (idx >= 0 && idx < 5)
            atc_data(who, tgt, OP[idx], U(value));
    } OAN_END;
}
void OAN_CDECL d_track(char *s, const char *who, const char *tgt, int op)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        switch (op) {
        case 0: atc_data(NULL, tgt, OA_ATC_INIT_TRACK, NULL); break;
        case 1: atc_data(NULL, tgt, OA_ATC_DROP_TRACK, NULL); break;
        case 2: atc_data(who, tgt, OA_ATC_I_HAVE, NULL); break;
        case 3: atc_data(NULL, tgt, OA_ATC_WHO_HAS, NULL); break;
        case 4:
            begin(&m, OA_MSG_POINTOUT, 0);
            to(&m, who);
            target(&m, tgt);
            put(&m);
            break;
        case 5: atc_data(who, tgt, OA_ATC_PUSH_DEP, NULL); break;
        default: break;
        }
    } OAN_END;
}
void OAN_CDECL d_strip(char *s, const char *who, const char *tgt, int type, const char *const *notes)
{
    (void)s;
    OAN_TRY {
        oa_msg m;
        char t[12];
        uint32_t i;
        begin(&m, OA_MSG_ATC_DATA, OA_ATC_STRIP);
        to(&m, who);
        target(&m, tgt);
        (void)snprintf(t, sizeof t, "%d", type);
        m.argv[m.argc++] = t;
        for (i = 0; notes != NULL && notes[i] != NULL && m.argc < 16u; i++)
            m.argv[m.argc++] = U(notes[i]);
        put(&m);
    } OAN_END;
}
void OAN_CDECL d_relief(char *s, int on)
{
    (void)s;
    OAN_TRY {
        atc_data(NULL, NULL, (on & 0xff) ? OA_ATC_RELIEF : OA_ATC_RELIEF_CANCEL, NULL);
    } OAN_END;
}
void OAN_CDECL d_help(char *s, int on, const char *text)
{
    (void)s;
    OAN_TRY {
        atc_data(NULL, NULL, (on & 0xff) ? OA_ATC_HELP : OA_ATC_HELP_CANCEL, U(text));
    } OAN_END;
}

/* The client does this by itself for every new controller, to be told its
 * relief and help state: PEER_APPEAR below has that effect without it. */
void OAN_CDECL d_identify(char *s, const char *who) { (void)s; (void)who; }
/* What the user asks for and this network has not: a sentence, no silence. */
void OAN_CDECL d_ver(char *s, const char *who)
{
    (void)who;
    OAN_TRY {
        say(s, "This network does not tell which version another controller uses.");
    } OAN_END;
}
void OAN_CDECL d_ob(char *s, const char *text)
{
    (void)text;
    OAN_TRY {
        say(s, "This command is not available on openfsd.");
    } OAN_END;
}
void OAN_CDECL d_ping(char *s, const char *who)
{
    OAN_TRY {
        oa_status st;
        char t[80];
        memset(&st, 0, sizeof st);
        st.size = sizeof st;
        oa_get_status(oan_session(), &st);
        (void)snprintf(t, sizeof t, "Your own connection to the network server: %lu ms.", (unsigned long)st.rtt_ms);
        say(s, who != NULL && strcmp(who, "SERVER") == 0 ? t
               : "This network cannot measure the connection of another user. Use .ping SERVER for your own.");
    } OAN_END;
}

/* ---- the own position ---------------------------------------------------- */

static struct { vatc p; int have; struct { double lat, lon; ULONGLONG at; } centre[3]; oa_controller sent; int told; } O;

/* The client takes its place from the sector file on the screen. Without one
 * it uses its built-in 70 S 83 E (seen in a test; constants at 0x7c6968 and
 * 0x7c6958), and then nobody is in range: say so. */
static int nowhere(double lat, double lon)
{
    return !(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) ||
           (lat > -0.01 && lat < 0.01 && lon > -0.01 && lon < 0.01) ||
           (lat > -70.01 && lat < -69.99 && lon > 82.99 && lon < 83.01);
}
static void tell_nowhere(void *arg)
{
    char *s = sess();
    (void)arg;
    if (s != NULL && G.phase != PH_OFFLINE)
        say(s, "No traffic is shown yet: VRC does not know where you are. Open the sector file of your area (File > Open Sector).");
}
uint32_t own_primary(void) { return O.have && O.p.freq != VRC_NO_FREQ && O.p.freq > 0 ? (uint32_t)O.p.freq : 0; }
int own_rating(void)
{
    char *s = sess();
    return s != NULL ? FIELD(s, S_RATING, int) : 0;
}

void push_position(void)
{
    oa_controller c;
    ULONGLONG now = GetTickCount64();
    int i;
    if (!O.have || !oan_enabled())
        return;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.facility = O.p.facility;
    c.range_nm = O.p.range > 0 ? (uint32_t)O.p.range : 0;
    c.nfreq = oan_voice_freqs(own_primary(), c.freq_khz); /* the primary one first, then others that voice transmits on */
    c.ncentres = 1;
    if (!nowhere(O.p.lat, O.p.lon)) {
        c.lat[0] = O.p.lat;
        c.lon[0] = O.p.lon;
    } else if (!O.told) { /* once per connection; not from inside the client's own call */
        O.told = 1;
        oan_log("no position: no sector file is open");
        (void)oan_post(tell_nowhere, NULL);
    }
    for (i = 0; i < 3; i++) /* the client repeats each one every 60 s */
        if (O.centre[i].at != 0 && now - O.centre[i].at < 150000u) {
            c.lat[c.ncentres] = O.centre[i].lat;
            c.lon[c.ncentres++] = O.centre[i].lon;
        }
    if (memcmp(&c, &O.sent, sizeof c) != 0 && oa_set_controller(oan_session(), &c) == 0) {
        if (c.lat[0] != O.sent.lat[0] || c.lon[0] != O.sent.lon[0])
            oan_log("own place: %.4f %.4f, range %u nm", c.lat[0], c.lon[0], (unsigned)c.range_nm);
        O.sent = c;
    }
}
void OAN_CDECL d_own_position(char *s, const vatc *p)
{
    OAN_TRY {
        FIELD(s, S_LAT, double) = p->lat; /* as the original keeps it */
        FIELD(s, S_LON, double) = p->lon;
        FIELD(s, S_ALT, int) = p->alt;
        O.p = *p;
        O.have = 1;
        push_position();
    } OAN_END;
}
void OAN_CDECL d_centre(char *s, int idx, double lat, double lon)
{
    (void)s;
    OAN_TRY {
        int i = idx >= 1 && idx <= 3 ? idx - 1 : 0;
        if (idx >= 0 && idx <= 3) {
            O.centre[i].lat = lat;
            O.centre[i].lon = lon;
            O.centre[i].at = GetTickCount64();
            push_position();
        }
    } OAN_END;
}

/* ---- connection ---------------------------------------------------------- */

/* The client's own login never happens: no token, no server list, no socket.
 * None of these has an original to fall back to. */
void *OAN_THISCALL d_token(void *nm, vstr *ret)
{
    (void)nm;
    memset(ret, 0, sizeof *ret);
    memcpy(ret->u.buf, "openfsd", 8); /* not empty: "got one" */
    ret->len = 7;
    ret->cap = 15u;
    return ret;
}
void OAN_THISCALL d_server_list(void *nm) { *((unsigned char *)nm + NM_SERVERS_READY) = 1; }
void OAN_CDECL d_version_check(void) {}
void OAN_CDECL d_wire(char *s, const char *fmt, ...)
{
    static int told;
    (void)s;
    if (told++ < 20)
        oan_log("not sent: a packet of kind %.3s has no counterpart here", fmt);
}
/* The library removes who is gone; silence during a server restart is not
 * a reason to. */
void OAN_THISCALL d_purge(void *self) { (void)self; }

int OAN_CDECL d_connect(char *s)
{
    volatile int ok = 0;
    int st = FIELD(s, S_STATE, int);
    if (st == VST_CONNECTING || st == VST_CONNECTED)
        return 0;
    G.was_online = 0;
    G.phase = PH_CONNECTING;
    set_state(s, VST_CONNECTING);
    OAN_TRY {
        oa_login l;
        memset(&l, 0, sizeof l);
        l.size = sizeof l;
        l.role = OA_ATC;
        l.callsign = U(own());
        l.rating = FIELD(s, S_RATING, int);
        memset(&O, 0, sizeof O);
        TEST_FAULT("connect");
        ok = oan_connect(&l) == 0;
        if (!ok && oan_enabled() && oan_session() != NULL)
            say(s, "openfsd: this callsign cannot be used. It has 2 to 10 letters, digits, - or _.");
    } OAN_END;
    if (!ok) { /* closed in every other state too: there is no original to go back to */
        G.phase = PH_OFFLINE;
        if (!oan_enabled() || oan_session() == NULL)
            oan_refused();
        set_state(s, VST_FAILED);
    }
    return ok;
}
void OAN_CDECL d_disconnect(char *s, int delay)
{
    int st = FIELD(s, S_STATE, int);
    (void)delay;
    if (st != VST_CONNECTING && st != VST_CONNECTED)
        return;
    if (oan_enabled())
        oa_disconnect(oan_session()); /* OFFLINE follows */
    else
        set_state(s, VST_DISCONNECTED);
}

/* The gates once the adapter is off. Whoever still calls one gets "failed" or
 * silence; only connecting is something the user does, and is answered. */
int OAN_CDECL r_connect(char *s) { (void)s; oan_refused(); return 0; }
void *OAN_THISCALL r_token(void *nm, vstr *ret) /* none */
{
    (void)nm;
    memset(ret, 0, sizeof *ret);
    ret->cap = 15u;
    return ret;
}
void OAN_THISCALL r_server_list(void *nm) { (void)nm; } /* never ready */
void OAN_CDECL r_version_check(void) {}
int WSAAPI r_getaddrinfo(const char *node, const char *svc, const struct addrinfo *hints, struct addrinfo **res)
{
    (void)node; (void)svc; (void)hints;
    if (res != NULL)
        *res = NULL;
    return WSAHOST_NOT_FOUND;
}
struct hostent *WSAAPI r_gethostbyname(const char *name)
{
    (void)name;
    WSASetLastError(WSAHOST_NOT_FOUND);
    return NULL;
}
int WSAAPI r_ws_connect(SOCKET s, const struct sockaddr *a, int len)
{
    (void)s; (void)a; (void)len;
    WSASetLastError(WSAECONNREFUSED);
    return SOCKET_ERROR;
}
int WSAAPI r_ws_sendto(SOCKET s, const char *p, int n, int flags, const struct sockaddr *a, int len)
{
    (void)s; (void)p; (void)n; (void)flags; (void)a; (void)len;
    WSASetLastError(WSAEACCES);
    return SOCKET_ERROR;
}
void OAN_CDECL r_s(char *s) { (void)s; }
void OAN_CDECL r_si(char *s, int a) { (void)s; (void)a; }
void OAN_CDECL r_ss(char *s, const char *a) { (void)s; (void)a; }
void OAN_CDECL r_sss(char *s, const char *a, const char *b) { (void)s; (void)a; (void)b; }
void OAN_CDECL r_sis(char *s, int a, const char *b) { (void)s; (void)a; (void)b; }
void OAN_CDECL r_siss(char *s, int a, const char *b, const char *c) { (void)s; (void)a; (void)b; (void)c; }
void OAN_CDECL r_wire(char *s, const char *fmt, ...) { (void)s; (void)fmt; }
void OAN_CDECL r_amend(char *s, const char *who, const vplan *p) { (void)s; (void)who; (void)p; }
void OAN_CDECL r_strip(char *s, const char *to, const char *target, int type, const char *const *notes)
{
    (void)s; (void)to; (void)target; (void)type; (void)notes;
}
void OAN_CDECL r_own(char *s, const vatc *p) { (void)s; (void)p; }
void OAN_CDECL r_atis(char *s, const char *to, int letter, const char *text) { (void)s; (void)to; (void)letter; (void)text; }
void OAN_CDECL r_freq_text(char *s, int n, const int *freqs, const char *text) { (void)s; (void)n; (void)freqs; (void)text; }
void OAN_CDECL r_centre(char *s, int idx, double lat, double lon) { (void)s; (void)idx; (void)lat; (void)lon; }
void OAN_CDECL r_shared(char *s, const char *to, const char *target, int idx, const char *value)
{
    (void)s; (void)to; (void)target; (void)idx; (void)value;
}
void OAN_CDECL r_track(char *s, const char *to, const char *target, int op) { (void)s; (void)to; (void)target; (void)op; }

/* Second line of defence while the adapter runs (the o_ here are the real
 * functions, for this computer only): this program resolves no name but its own and
 * connects to nobody but this computer, whatever code asks. */
int WSAAPI d_getaddrinfo(const char *node, const char *svc, const struct addrinfo *hints, struct addrinfo **res)
{
    (void)svc;
    (void)hints;
    if (res != NULL)
        *res = NULL;
    oan_log("blocked: looking up %.80s", node != NULL ? node : "(null)");
    return WSAHOST_NOT_FOUND;
}
struct hostent *WSAAPI d_gethostbyname(const char *name)
{
    char me[256];
    if (name == NULL || name[0] == '\0' || lstrcmpiA(name, "localhost") == 0 ||
        (gethostname(me, sizeof me) == 0 && lstrcmpiA(name, me) == 0))
        return o_gethostbyname(name);
    oan_log("blocked: looking up %.80s", name);
    WSASetLastError(WSAHOST_NOT_FOUND);
    return NULL;
}
static int loopback(const struct sockaddr *a, int len)
{
    const struct sockaddr_in *in = (const struct sockaddr_in *)(const void *)a;
    return a != NULL && len >= (int)sizeof *in && a->sa_family == AF_INET && (ntohl(in->sin_addr.s_addr) >> 24) == 127u;
}
int WSAAPI d_ws_sendto(SOCKET s, const char *p, int n, int flags, const struct sockaddr *a, int len)
{
    if (a == NULL || loopback(a, len))
        return o_ws_sendto(s, p, n, flags, a, len);
    oan_log("blocked: an outside datagram");
    WSASetLastError(WSAEACCES);
    return SOCKET_ERROR;
}
int WSAAPI d_ws_connect(SOCKET s, const struct sockaddr *a, int len)
{
    if (loopback(a, len))
        return o_ws_connect(s, a, len);
    oan_log("blocked: an outside connection");
    WSASetLastError(WSAECONNREFUSED);
    return SOCKET_ERROR;
}

/* ---- events -------------------------------------------------------------- */

/* Controllers, to show one again when its name or rating changes. */
typedef struct { uint64_t id; vatc a; int known; /* its frequency and facility */ } controller;
static controller ctl[512];
static controller *ctl_of(uint64_t id, int add)
{
    size_t i, spare = 512;
    for (i = 0; i < 512; i++) {
        if (ctl[i].id == id)
            return &ctl[i];
        if (ctl[i].id == 0 && spare == 512)
            spare = i;
    }
    if (!add || spare == 512)
        return NULL;
    memset(&ctl[spare], 0, sizeof ctl[spare]);
    ctl[spare].id = id;
    return &ctl[spare];
}
static void ctl_forget(uint64_t id)
{
    size_t i;
    for (i = 0; i < 512; i++)
        if (id == 0 || ctl[i].id == id)
            ctl[i].id = 0;
}

static int32_t feet(double v) { return (int32_t)(v + (v < 0 ? -0.5 : 0.5)); }
static void show_aircraft(char *s, const oa_peer *p, const oa_pose *o)
{
    vpos v;
    memset(&v, 0, sizeof v);
    v.lat = o->lat;
    v.lon = o->lon;
    v.alt = feet(o->alt_ft); /* above its transition level the client adds the difference */
    v.pdelta = feet(o->pressure_alt_ft - o->alt_ft);
    v.gs = (int32_t)(o->gs_kt + 0.5);
    v.heading = o->heading;
    v.bank = o->bank;
    v.pitch = o->pitch;
    v.squawk = (int16_t)o->squawk;
    v.mode = o->xpdr == OA_XPDR_IDENT ? 'Y' : o->xpdr == OA_XPDR_MODE_C ? 'N' : 'S';
    v.rating = p->rating;
    CALL(s, CB_POSITION, (char *, const char *, const vpos *, void *), (s, p->callsign, &v, UD(s, CB_POSITION)));
}
static void show_controller(char *s, const char *callsign, const vatc *a)
{
    CALL(s, CB_ATC, (char *, const char *, const vatc *, void *), (s, callsign, a, UD(s, CB_ATC)));
}
/* Where it sits; the own position until the network has told. */
static void place_controller(char *s, controller *c, const oa_pose *o)
{
    c->a.lat = o != NULL ? o->lat : FIELD(s, S_LAT, double);
    c->a.lon = o != NULL ? o->lon : FIELD(s, S_LON, double);
}
static void leave(char *s, int kind, const char *callsign)
{
    int cb = kind == OA_PILOT ? CB_PILOT_LEFT : CB_ATC_LEFT;
    CALL(s, cb, (char *, const char *, void *), (s, callsign, UD(s, cb)));
}

/* KEY, VALUE, ... or "KEY=VALUE", ... to what the client expects */
static void pairs(char *s, int cb, const char *from, const oa_msg *m, int split)
{
    const char *kv[66];
    size_t n = 0;
    uint32_t i;
    for (i = 0; i < m->argc && n + 2u < 66u; i++) {
        const char *a = A(m->argv[i]);
        if (split) {
            char *c = pool(strlen(a) + 1u), *eq;
            strcpy(c, a); /* it fits: just measured */
            if ((eq = strchr(c, '=')) == NULL)
                continue;
            *eq = '\0';
            kv[n++] = c;
            kv[n++] = eq + 1;
        } else {
            kv[n++] = a;
        }
    }
    if (n % 2u != 0)
        n--;
    kv[n] = NULL;
    CALL(s, cb, (char *, const char *, const char **, void *), (s, from, kv, UD(s, cb)));
}

static void on_query(char *s, const oa_msg *m, const char *from)
{
    int op = m->op == OA_Q_ATIS ? VQ_ATIS : m->op == OA_Q_REALNAME ? VQ_REALNAME : m->op == OA_Q_INFO ? VQ_INFO : -1;
    if (m->op == OA_Q_CAPS) { /* the client's network layer answers this one itself */
        oa_msg r;
        const char *c = U(vs((vstr *)(void *)(s + S_CAPS)));
        begin(&r, OA_MSG_REPLY, OA_Q_CAPS);
        to(&r, from);
        while (*c != '\0' && r.argc < 32u) {
            size_t n = strcspn(c, ":");
            char *one = pool(n + 1u);
            memcpy(one, c, n);
            one[n] = '\0';
            r.argv[r.argc++] = one;
            c += n + (c[n] == ':');
        }
        if (r.argc > 0)
            put(&r);
    } else if (op >= 0) {
        CALL(s, CB_QUERY, (char *, const char *, int, const char *, void *), (s, from, op, "", UD(s, CB_QUERY)));
    }
}
static void on_reply(char *s, const oa_msg *m, const char *from)
{
    const char *a = m->argc > 0 ? A(m->argv[0]) : "", *b = m->argc > 1 ? A(m->argv[1]) : "";
    int op = m->op == OA_Q_COM1 ? VQ_COM1 : m->op == OA_Q_REALNAME ? VQ_REALNAME : m->op == OA_Q_ATC ? VQ_ATC
             : m->op == OA_Q_IP ? VQ_IP : -1;
    if (m->op == OA_Q_CAPS) {
        pairs(s, CB_CAPS, from, m, 1);
        return;
    }
    if (op == VQ_ATC)
        b = m->target == G.id ? own() : m->target_name;
    if (op >= 0)
        CALL(s, CB_REPLY, (char *, const char *, int, const char *, const char *, void *),
             (s, from, op, a, b, UD(s, CB_REPLY)));
}
static void on_plan(char *s, const oa_msg *m, const char *who)
{
    const oa_plan *p = m->plan;
    vplan v;
    if (p == NULL)
        return;
    memset(&v, 0, sizeof v);
    v.type = p->rules != NULL && p->rules[0] != '\0' ? p->rules[0] : 'I';
    v.aircraft = A(p->aircraft);
    v.tas = number(p->tas);
    v.dep = A(p->dep);
    v.dep_time = number(p->dep_time);
    v.act_dep_time = number(p->act_dep_time);
    v.alt = A(p->alt);
    v.dest = A(p->dest);
    v.hrs = number(p->hrs_enroute);
    v.min = number(p->min_enroute);
    v.fuel_hrs = number(p->hrs_fuel);
    v.fuel_min = number(p->min_fuel);
    v.alternate = A(p->alternate);
    v.remarks = A(p->remarks);
    v.route = A(p->route);
    CALL(s, CB_PLAN, (char *, const char *, const vplan *, void *), (s, who, &v, UD(s, CB_PLAN)));
}
static void on_atc_data(char *s, const oa_msg *m, const char *from, const char *tgt)
{
    const char *a = m->argc > 0 ? A(m->argv[0]) : "";
    int shared = -1, track = -1;
    switch (m->op) {
    case OA_ATC_SCRATCHPAD: shared = 0; break;
    case OA_ATC_VOICE_TYPE: shared = 1; break;
    case OA_ATC_BEACON: shared = 2; break;
    case OA_ATC_FINAL_ALT: shared = 3; break;
    case OA_ATC_TEMP_ALT: shared = 4; break;
    case OA_ATC_INIT_TRACK: track = 0; break;
    case OA_ATC_DROP_TRACK: track = 1; break;
    case OA_ATC_I_HAVE: track = 2; break;
    case OA_ATC_WHO_HAS: track = 3; break;
    case OA_ATC_PUSH_DEP: track = 5; break;
    case OA_ATC_RELIEF:
    case OA_ATC_RELIEF_CANCEL:
        CALL(s, CB_RELIEF, (char *, const char *, int, void *), (s, from, m->op == OA_ATC_RELIEF, UD(s, CB_RELIEF)));
        return;
    case OA_ATC_HELP:
    case OA_ATC_HELP_CANCEL:
        CALL(s, CB_HELP, (char *, const char *, int, const char *, void *),
             (s, from, m->op == OA_ATC_HELP, a, UD(s, CB_HELP)));
        return;
    case OA_ATC_STRIP: {
        const char *notes[17];
        uint32_t i, n = 0;
        for (i = 1; i < m->argc && n < 16u; i++)
            notes[n++] = A(m->argv[i]);
        notes[n] = NULL;
        CALL(s, CB_STRIP, (char *, const char *, const char *, int, const char **, void *),
             (s, from, tgt, number(a), notes, UD(s, CB_STRIP)));
        return;
    }
    default: return;
    }
    if (shared >= 0)
        CALL(s, CB_SHARED, (char *, const char *, const char *, int, const char *, void *),
             (s, from, tgt, shared, a, UD(s, CB_SHARED)));
    else
        CALL(s, CB_TRACK, (char *, const char *, const char *, int, void *), (s, from, tgt, track, UD(s, CB_TRACK)));
}

static void on_text(char *s, const oa_msg *m, const char *from)
{
    const char *t = A(m->text), *dst = own();
    if (m->dest == OA_TO_FREQUENCY || m->dest == OA_TO_ATC_CHAT || m->dest == OA_TO_ATC_NEARBY) {
        int f[8], n = 0;
        uint32_t i;
        if (m->dest == OA_TO_FREQUENCY)
            for (i = 0; i < m->nfreq && n < 8; i++)
                f[n++] = (int)m->freq_khz[i];
        else
            f[n++] = VRC_ATC_CHAT;
        CALL(s, CB_FREQ_TEXT, (char *, const char *, int, const int *, const char *, void *),
             (s, from, n, f, t, UD(s, CB_FREQ_TEXT)));
        return;
    }
    if (m->dest == OA_TO_SUPERVISORS)
        dst = "*S";
    else if (m->dest != OA_TO_PEER && m->dest != OA_TO_SERVER)
        dst = "*";
    CALL(s, CB_TEXT, (char *, const char *, const char *, const char *, void *), (s, from, dst, t, UD(s, CB_TEXT)));
}

static void on_message(char *s, const oa_msg *m)
{
    const char *from = m->from == 0 || m->from_name[0] == '\0' ? "SERVER" : m->from == G.id ? own() : m->from_name;
    const char *tgt = m->target != 0 && m->target == G.id ? own() : m->target_name;
    switch (m->type) {
    case OA_MSG_TEXT: on_text(s, m, from); break;
    case OA_MSG_NOTICE:
        CALL(s, CB_TEXT, (char *, const char *, const char *, const char *, void *),
             (s, "SERVER", own(), A(m->text), UD(s, CB_TEXT)));
        break;
    case OA_MSG_ERROR: {
        /* 7 (no such callsign), 8 (no plan) and 9 mean something to the
         * client; for others it might disconnect, which is the library's to say. */
        int code = m->code >= 7 && m->code <= 9 ? m->code : 5;
        const char *what = tgt[0] != '\0' ? tgt : A(m->name);
        CALL(s, CB_ERROR, (char *, int, const char *, const char *, void *), (s, code, A(m->text), what, UD(s, CB_ERROR)));
        break;
    }
    case OA_MSG_QUERY: on_query(s, m, from); break;
    case OA_MSG_REPLY: on_reply(s, m, from); break;
    case OA_MSG_PLANE_INFO: pairs(s, CB_PLANE_INFO, from, m, 0); break;
    case OA_MSG_ATIS:
        if (m->op >= 1 && m->op <= 5)
            CALL(s, CB_ATIS, (char *, const char *, int, const char *, void *),
                 (s, from, "?ATZVE"[m->op], A(m->text), UD(s, CB_ATIS)));
        break;
    case OA_MSG_ATC_CONFIG: {
        controller *c = ctl_of(m->from, 1);
        oa_peer p;
        oa_pose o;
        if (c == NULL)
            break;
        c->a.freq = m->nfreq > 0 ? (int32_t)m->freq_khz[0] : VRC_NO_FREQ;
        c->a.facility = m->facility;
        c->a.range = (int32_t)m->range_nm;
        if (oa_find(oan_session(), m->from_name, &p) == 0)
            c->a.rating = p.rating;
        c->known = 1;
        place_controller(s, c, oa_pose_now(oan_session(), m->from, &o) == 0 ? &o : NULL);
        show_controller(s, from, &c->a);
        break;
    }
    case OA_MSG_HANDOFF:
        if (m->op == 1) {
            unsigned i = offered_at++ % 64u;
            (void)snprintf(offered[i].target, sizeof offered[i].target, "%s", tgt);
            (void)snprintf(offered[i].from, sizeof offered[i].from, "%s", from);
            CALL(s, CB_HO_REQUEST, (char *, const char *, const char *, void *), (s, from, tgt, UD(s, CB_HO_REQUEST)));
        } else if (m->op == 2) {
            CALL(s, CB_HO_ACCEPT, (char *, const char *, const char *, const char *, void *),
                 (s, own(), from, tgt, UD(s, CB_HO_ACCEPT)));
        } else {
            (void)offer_take(from, tgt);
            CALL(s, CB_HO_CANCEL, (char *, const char *, const char *, void *), (s, from, tgt, UD(s, CB_HO_CANCEL)));
        }
        break;
    case OA_MSG_POINTOUT:
        CALL(s, CB_TRACK, (char *, const char *, const char *, int, void *), (s, from, tgt, 4, UD(s, CB_TRACK)));
        break;
    case OA_MSG_ATC_DATA: on_atc_data(s, m, from, tgt); break;
    case OA_MSG_FLIGHT_PLAN: on_plan(s, m, tgt); break;
    case OA_MSG_METAR: CALL(s, CB_METAR, (char *, const char *, void *), (s, A(m->text), UD(s, CB_METAR))); break;
    default: break;
    }
}

/* Why a login failed, and what to do about it. */
static const char *refused(const oa_event *ev)
{
    switch (ev->error) {
    case 1: return "This callsign is in use. Connect again with another one.";
    case 2: return "The network does not accept this callsign. Connect again with another one.";
    case 6: return "The network did not accept your account. Check CID and password in the openfsd app.";
    case 11: return "Your account does not have this rating. Connect again with a lower one.";
    case 12: return "The network is full. Try again in a few minutes.";
    case 13: return "Your account is suspended on this network.";
    case 15: return "Your rating does not allow this position. Connect again with another facility.";
    default: return ev->text != NULL && ev->text[0] != '\0' ? ev->text : "The network refused the login.";
    }
}

static void on_event(const oa_event *ev)
{
    char *s = sess();
    oan_voice_event(ev);
    if (s == NULL)
        return;
    switch (ev->type) {
    case OA_EV_CONNECTING: G.phase = PH_CONNECTING; ui_titles(); break;
    case OA_EV_ONLINE:
        G.id = ev->session;
        G.phase = PH_ONLINE;
        G.was_online = 1;
        if (!(ev->flags & OA_ONLINE_AGAIN))
            set_state(s, VST_CONNECTED);
        else
            tell(s, "Online again.");
        ui_titles();
        break;
    case OA_EV_RECONNECTING:
        G.phase = PH_RECONNECTING;
        say(s, "The connection was lost. Reconnecting; your session is kept.");
        ui_titles();
        break;
    case OA_EV_OFFLINE:
        G.phase = PH_OFFLINE;
        ctl_forget(0);
        memset(offered, 0, sizeof offered);
        if (ev->code == OA_OFF_KILLED)
            CALL(s, CB_KILLED, (char *, const char *, void *), (s, A(ev->text), UD(s, CB_KILLED)));
        else if (ev->code == OA_OFF_REFUSED)
            say(s, refused(ev));
        else if (ev->code == OA_OFF_UNREACHABLE)
            say(s, "The network does not answer. Check your internet connection and try again.");
        else if (ev->code != OA_OFF_REQUESTED)
            say(s, ev->text != NULL && ev->text[0] != '\0' ? ev->text : "The connection ended.");
        set_state(s, G.was_online || ev->code == OA_OFF_REQUESTED ? VST_DISCONNECTED : VST_FAILED);
        ui_titles();
        break;
    case OA_EV_PEER_APPEAR:
        if (ev->peer.kind == OA_PILOT)
            show_aircraft(s, &ev->peer, &ev->pose);
        else /* it should know our relief and help state */
            CALL(s, CB_IDENTIFY, (char *, const char *, void *), (s, ev->peer.callsign, UD(s, CB_IDENTIFY)));
        break;
    case OA_EV_PEER_RENAMED: {
        controller *c = ev->peer.kind == OA_PILOT ? NULL : ctl_of(ev->peer.session, 0);
        oa_pose o;
        leave(s, ev->peer.kind, ev->text);
        if (c != NULL)
            show_controller(s, ev->peer.callsign, &c->a);
        else if (ev->peer.kind == OA_PILOT && oa_pose_now(oan_session(), ev->peer.session, &o) == 0)
            show_aircraft(s, &ev->peer, &o);
        break;
    }
    case OA_EV_PEER_CHANGED: {
        controller *c = ev->peer.kind == OA_PILOT ? NULL : ctl_of(ev->peer.session, 0);
        if (c != NULL) {
            c->a.rating = ev->peer.rating;
            show_controller(s, ev->peer.callsign, &c->a);
        }
        break;
    }
    case OA_EV_PEER_LEAVE:
        ctl_forget(ev->peer.session);
        leave(s, ev->peer.kind, ev->peer.callsign);
        break;
    case OA_EV_POSITION:
        if (ev->peer.kind == OA_PILOT) {
            show_aircraft(s, &ev->peer, &ev->pose);
        } else {
            controller *c = ctl_of(ev->peer.session, 0);
            if (c != NULL && c->known) { /* before that, ATC_CONFIG asks for the place itself */
                place_controller(s, c, &ev->pose);
                show_controller(s, ev->peer.callsign, &c->a);
            }
        }
        break;
    case OA_EV_MESSAGE: on_message(s, &ev->msg); break;
    case OA_EV_SWEATBOX: {
        const char *news = oan_sweatbox_news();
        if (news != NULL)
            tell(s, news);
        break;
    }
    default: break;
    }
}

static int on_loaded(void)
{
    profile_init();
    oan_sweatbox_use();
    return 0;
}
static void on_start(void)
{
    ui_titles();
    radio_start();
}
static void on_disabled(const char *why)
{
    char *s = sess();
    (void)why;
    G.phase = PH_OFFLINE;
    radio_off();
    /* Only when it was connected: before its first window the client's own
     * handler of this faults, and "disconnected" starts its reconnect. */
    if (s != NULL && (FIELD(s, S_STATE, int) == VST_CONNECTING || FIELD(s, S_STATE, int) == VST_CONNECTED))
        set_state(s, VST_DISCONNECTED);
}

extern const oan_target vrc_targets[];
#include "ntargets.h"
const oan_client oan_client_glue = {OAN_ABI, vrc_targets, VRC_NTARGETS, on_loaded, on_start, on_event, oan_voice_end, on_disabled};
