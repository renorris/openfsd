/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: the session.
 *
 * Everything here runs on EuroScope's own thread (the home thread), except
 * the hooks the program itself calls elsewhere. Connecting: the program's
 * "perform the connect" step is held back while we log in; when we are
 * online, it runs with the in-process flag set, so the program becomes
 * connected without a socket, before the next event is taken. Traffic then
 * goes into the functions its line handlers would call. RECONNECTING never
 * reaches the program: it stays connected. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "glue.h"
#include "radio.h"
#include "voice.h"
#include "names.h"

int(OAN_THISCALL *o_disconnect)(void *);
void(OAN_THISCALL *o_sink)(void *, const es_str *, int, void *, const es_str *);

typedef void *(OAN_CDECL *factory_fn)(void);
typedef void(OAN_THISCALL *notify_fn)(void *);
typedef void(OAN_THISCALL *message_fn)(void *, const char *, const char *, const char *, int, int, int, int, int, int,
                                       const char *);
typedef int(OAN_THISCALL *split_fn)(es_fields *, const char *, int, int);
typedef void(OAN_THISCALL *free_fn)(es_fields *);
typedef void(OAN_THISCALL *handler4_fn)(void *, const char *, const char *, int, char **);
typedef void(OAN_THISCALL *handler5_fn)(void *, const char *, const char *, int, int, char **);
typedef void(OAN_THISCALL *coord_fn)(void *, const char *, es_fields *, int, int, char **);
typedef void(OAN_THISCALL *name_fn)(void *, const char *);
typedef void *(OAN_THISCALL *assign_fn)(void *, const char *, uint32_t);

enum { S_OFF = 0, S_LOGIN, S_ON, S_ENDING };
static struct {
    int state;       /* S_* */
    int again;       /* the user connected again while the old session was ending */
    void *st;        /* the program's connection state object */
    char own[16];
    char *own_cs;    /* the same as one of its CStrings, made with its library */
    int lost;        /* RECONNECTING: the program is not told */
    int nowhere;     /* online, but the program has no place for us */
    int up;          /* on_start has run: the program and its objects are there */
    char why[400];   /* the last session ended because of this; "" when the user ended it */
} g;

int es_online(void) { return g.state == S_ON; }
const char *es_own(void) { return g.own; }

const char *es_state_text(void)
{
    static char t[440];
    switch (g.state) {
    case S_LOGIN: snprintf(t, sizeof t, "Connecting as %s ...", g.own); break;
    case S_ON:
        snprintf(t, sizeof t,
                 g.lost      ? "Reconnecting, your session is kept (%s)"
                 : g.nowhere ? "Online as %s, without a position: open a sector file"
                             : "Online as %s",
                 g.own);
        break;
    case S_ENDING: snprintf(t, sizeof t, "%s", g.again ? "Connecting again ..." : "Disconnecting ..."); break;
    default: snprintf(t, sizeof t, g.why[0] ? "Offline: %s" : "Offline", g.why); break;
    }
    return t;
}

/* The program has no sector file, so it does not know where the user sits (out.c).
 * In its message window alone this is easily missed, and nothing works without it. */
#define NOWHERE_TEXT "EuroScope does not know where you are, so you see no traffic and nobody sees you.\n\n" \
                     "Open a sector file: OPEN SCT, Load Sector File. Your position follows by itself."
static void nowhere_box(void *arg)
{
    (void)arg;
    if (g.nowhere)
        MessageBoxA(GetActiveWindow(), NOWHERE_TEXT, "EuroScope", MB_OK | MB_ICONINFORMATION);
}
void es_session_nowhere(int nowhere)
{
    if (g.nowhere == nowhere)
        return;
    g.nowhere = nowhere;
    if (nowhere) {
        es_say(NOWHERE_TEXT);
        oan_post(nowhere_box, NULL);
    }
    es_ui_state();
}

void *es_service_early(int offset)
{
    char *f = a_factory ? ((factory_fn)a_factory)() : NULL;
    return f ? *(void **)(f + offset) : NULL;
}
void *es_service(int offset)
{
    return g.up ? es_service_early(offset) : NULL;
}

const char *es_std(const void *str)
{
    const es_str *s = str;
    return s->cap > 15 ? s->u.ptr : s->u.buf;
}

void es_clean(char *out, size_t cap, const char *in, char colon)
{
    size_t n = 0;
    for (; in && *in && n + 1 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c < 32 || c == 127)
            c = ' ';
        else if (c == ':' && colon)
            c = (unsigned char)colon;
        out[n++] = (char)c;
    }
    out[n] = '\0';
}

/* A const& argument: short texts are inside, longer ones point at ours. */
static const es_str *str_of(es_str *s, const char *text)
{
    size_t n = strlen(text);
    memset(s, 0, sizeof *s);
    if (n < 16) {
        memcpy(s->u.buf, text, n + 1);
        s->cap = 15;
    } else {
        s->u.ptr = text;
        s->cap = (uint32_t)n;
    }
    s->size = (uint32_t)n;
    return s;
}

/* Slot n of an object's virtual table. */
static void *slot(void *obj, int offset) { return *(void **)(*(char **)obj + offset); }

void es_say(const char *text)
{
    void *chat = es_service(ES_CHAT);
    char line[512];
    es_clean(line, sizeof line, text, 0);
    if (chat && a_message)
        ((message_fn)a_message)(chat, "Message", "", line, 1, 1, 1, 1, 0, 0, NULL);
}

/* ---- its CString, made and freed by its own library ------------------------ */

typedef char **(OAN_THISCALL *cs_new_fn)(char **, const char *);
typedef void(OAN_THISCALL *cs_free_fn)(char **);
static void **cs_new_cell, **cs_free_cell;
static const oan_step st_cs_new[] = {{OAN_S_IMPORT, "mfc140.dll!#310", 0}, {OAN_S_END, NULL, 0}};
static const oan_step st_cs_free[] = {{OAN_S_IMPORT, "mfc140.dll!#1044", 0}, {OAN_S_END, NULL, 0}};
static const oan_target cs_targets[] = {
    {NAME(string_new), NULL, 0, st_cs_new, NULL, &cs_new_cell, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
    {NAME(string_free), NULL, 0, st_cs_free, NULL, &cs_free_cell, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
};

static void own_set(const char *callsign)
{
    if (g.own_cs) {
        ((cs_free_fn)*cs_free_cell)(&g.own_cs);
        g.own_cs = NULL;
    }
    snprintf(g.own, sizeof g.own, "%s", callsign);
    if (callsign[0])
        ((cs_new_fn)*cs_new_cell)(&g.own_cs, callsign);
}

/* What each controller last said of itself: an update takes all of it at once. */
static struct {
    uint64_t session;
    uint32_t khz, range;
    int facility;
} atc[512];

static int atc_slot(uint64_t session, int make)
{
    int i, empty = -1;
    for (i = 0; i < (int)(sizeof atc / sizeof *atc); i++) {
        if (atc[i].session == session)
            return i;
        if (!atc[i].session && empty < 0)
            empty = i;
    }
    if (make && empty >= 0) {
        memset(&atc[empty], 0, sizeof atc[empty]);
        atc[empty].session = session;
        return empty;
    }
    return -1;
}

/* ---- connecting ------------------------------------------------------------- */

static void auth_flag(int on)
{
    *((uint8_t *)g.st + ES_ST_AUTH) = (uint8_t)on;
    ((notify_fn)a_notify)(g.st);
}

/* Log in with what the dialog left in the connection description. */
static void login(void)
{
    char *conn = (char *)g.st + ES_ST_CONN;
    oa_login l;
    char callsign[16];
    int facility = *(int *)(conn + ES_C_FACILITY);
    es_clean(callsign, sizeof callsign, es_std(conn + ES_C_CALLSIGN), ' ');
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = facility > 0 ? OA_ATC : OA_OBSERVER;
    l.callsign = callsign;
    l.rating = *(int *)(conn + ES_C_RATING);
    own_set(callsign);
    g.lost = 0;
    g.nowhere = 0;
    g.why[0] = '\0';
    if (oan_connect(&l) != 0) {
        g.state = S_OFF;
        own_set("");
        snprintf(g.why, sizeof g.why, "the callsign is not valid (2 to 10 letters, digits, - or _).");
        es_say("Not connected: the callsign is not valid (2 to 10 letters, digits, - or _).");
        es_ui_state();
        return;
    }
    g.state = S_LOGIN;
    auth_flag(1);
    es_ui_state();
}

/* The program's "perform the connect" step, from its gate (gates.c). */
void es_session_connect(void *st)
{
    g.st = st;
    *((uint8_t *)st + ES_ST_CONN + ES_C_TOVATSIM) = 0;
    g.again = 0;
    if (g.state == S_ENDING)
        g.again = 1; /* OFFLINE of the last session starts it */
    else if (g.state == S_OFF)
        login();
    else
        es_say("Already connecting.");
}

/* The user wants a fresh session: the same position, with the info lines as they are now. */
void es_session_again(void *st, const void *conn)
{
    static const int lines[] = {ES_C_ATIS2, ES_C_ATIS3, ES_C_ATIS4};
    int i;
    if (g.state != S_ON)
        return;
    g.st = st;
    for (i = 0; i < 3; i++) {
        const es_str *from = (const es_str *)(const void *)((const char *)conn + lines[i]);
        ((assign_fn)a_string_assign)((char *)st + ES_ST_CONN + lines[i], es_std(from), from->size);
    }
    g.state = S_ENDING;
    g.again = 1;
    es_ui_state();
    oa_disconnect(oan_session());
    o_disconnect(st);
}

int OAN_THISCALL d_disconnect(void *st)
{
    OAN_TRY {
        g.again = 0;
        if (g.state == S_LOGIN || g.state == S_ON) {
            if (g.state == S_LOGIN && g.st)
                *((uint8_t *)g.st + ES_ST_AUTH) = 0;
            g.state = S_ENDING;
            es_ui_state();
            oa_disconnect(oan_session());
        }
    } OAN_END;
    return o_disconnect(st);
}

/* The program's in-process peer: with us it has nothing to answer. */
void OAN_THISCALL d_sink(void *self, const es_str *line, int kind, void *p, const es_str *who)
{
    volatile int ours = 0;
    OAN_TRY {
        ours = g.state != S_OFF;
    } OAN_END;
    if (!ours)
        o_sink(self, line, kind, p, who);
}

static void on_online(void)
{
    char *conn = (char *)g.st + ES_ST_CONN;
    if (g.state != S_LOGIN)
        return;
    *((uint8_t *)g.st + ES_ST_AUTH) = 0;
    *(uint8_t *)(conn + ES_C_TOVATSIM) = 0;
    *(uint8_t *)(conn + ES_C_INPROC) = 1;
    g.state = S_ON;
    g.lost = 0;
    es_ui_state();
    o_do_connect(g.st, conn);
    es_controller_changed(1);
}

static void on_offline(const oa_event *ev)
{
    int was = g.state;
    char text[400];
    g.state = S_OFF;
    if (was == S_LOGIN || was == S_ON) {
        if (was == S_LOGIN)
            auth_flag(0);
        else
            o_disconnect(g.st);
        es_clean(g.why, sizeof g.why, ev->text && ev->text[0] ? ev->text : "the session ended.", 0);
        snprintf(text, sizeof text, "%s%.360s", was == S_LOGIN ? "Not connected: " : "Disconnected: ", g.why);
        es_say(text);
    }
    own_set("");
    memset(atc, 0, sizeof atc);
    g.lost = 0;
    es_ui_state();
    if (g.again) {
        g.again = 0;
        login();
    }
}

/* ---- traffic ------------------------------------------------------------------ */

static void call_handler(void *fn, int five, const char *prefix, const char *body)
{
    void *comm = es_service(ES_COMM);
    static char line[8192];
    int n = snprintf(line, sizeof line, "%s%s", prefix, body);
    if (!comm || !fn || !g.own_cs || n < 0 || (size_t)n >= sizeof line)
        return;
    if (five)
        ((handler5_fn)fn)(comm, line, line + strlen(prefix), ES_KIND_DIRECT, 0, &g.own_cs);
    else
        ((handler4_fn)fn)(comm, line, line + strlen(prefix), ES_KIND_DIRECT, &g.own_cs);
}

static uint32_t pbh(const oa_pose *p)
{
    int pitch = (int)lround(-p->pitch / 360.0 * 1024.0), bank = (int)lround(-p->bank / 360.0 * 1024.0);
    int heading = (int)lround(p->heading / 360.0 * 1024.0);
    return ((uint32_t)pitch & 0x3ff) << 22 | ((uint32_t)bank & 0x3ff) << 12 | ((uint32_t)heading & 0x3ff) << 2 |
           (p->on_ground ? 2u : 0u);
}

static void ask_about(const oa_peer *p)
{
    oa_msg m;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_PLAN_REQUEST;
    m.target = p->session;
    oa_send(oan_session(), &m);
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_ATC_DATA;
    m.op = OA_ATC_WHO_HAS;
    m.dest = OA_TO_ATC_NEARBY;
    m.target = p->session;
    oa_send(oan_session(), &m);
}

/* Build a position object, let it load the fields, hand it to the target list. */
static void aircraft(const oa_peer *p, const oa_pose *q)
{
    void *factory = es_service(ES_POSITIONS), *targets = es_service(ES_TARGETS_LIST);
    es_shared pos = {NULL, NULL};
    es_fields f;
    char text[200];
    int loaded, known;
    if (!factory || !targets)
        return;
    snprintf(text, sizeof text, "%c:%s:%04d:%d:%.5f:%.5f:%.0f:%.0f:%u:%.0f",
             q->xpdr == OA_XPDR_IDENT ? 'Y' : q->xpdr == OA_XPDR_MODE_C ? 'N' : 'S', p->callsign, q->squawk % 10000,
             p->rating, q->lat, q->lon, q->alt_ft, q->gs_kt, (unsigned)pbh(q),
             q->pressure_alt_ft - q->alt_ft);
    memset(&f, 0, sizeof f);
    ((split_fn)a_fields_split)(&f, text, ':', 0);
    ((es_shared *(OAN_THISCALL *)(void *, es_shared *))slot(factory, 0x4))(factory, &pos);
    loaded = pos.obj && ((char(OAN_THISCALL *)(void *, es_fields *))slot(pos.obj, 0x60))(pos.obj, &f);
    ((free_fn)a_fields_free)(&f);
    if (!pos.obj)
        return;
    if (!loaded) { /* let go of the only reference: strong, then weak */
        ((void(OAN_THISCALL *)(void *))slot(pos.ctl, 0))(pos.ctl);
        ((void(OAN_THISCALL *)(void *))slot(pos.ctl, 4))(pos.ctl);
        oan_log("an aircraft position was not taken");
        return;
    }
    /* by value: the callee owns the reference now */
    known = (char)((int(OAN_THISCALL *)(void *, es_shared, int))a_target_position)(targets, pos, 0);
    if (!known) {
        void *plans = es_service(ES_PLANS);
        char name[128];
        ask_about(p);
        es_clean(name, sizeof name, p->real_name, ' ');
        if (plans && name[0])
            ((void(OAN_THISCALL *)(void *, const char *, const char *))a_plan_name)(plans, p->callsign, name);
    }
}

static void controller(const oa_peer *p)
{
    void *list = es_service(ES_CONTROLLERS);
    es_str callsign, name, none;
    char real[128];
    es_coord at = {0, 0, 0, {0}};
    oa_pose q;
    uint8_t is_new = 0, other = 0;
    int c = atc_slot(p->session, 0);
    double mhz = c >= 0 && atc[c].khz ? atc[c].khz / 1000.0 : 199.998;
    if (!list)
        return;
    memset(&q, 0, sizeof q);
    if (oa_pose_now(oan_session(), p->session, &q) == 0) {
        at.lat = q.lat;
        at.lon = q.lon;
        at.valid = 1;
    }
    str_of(&callsign, p->callsign);
    ((void(OAN_THISCALL *)(void *, const es_str *, double, int, es_coord, int, int, uint8_t *, uint8_t *))slot(
        list, 0x20))(list, &callsign, mhz, p->rating, at, c >= 0 ? (int)atc[c].range : 0,
             c >= 0 ? atc[c].facility : 0, &is_new, &other);
    if (is_new) {
        es_clean(real, sizeof real, p->real_name, ' ');
        ((void(OAN_THISCALL *)(void *, const es_str *, const es_str *, int, const es_str *))slot(list, 0x1c))(
            list, &callsign, str_of(&name, real), p->rating, str_of(&none, ""));
        if (p->kind == OA_ATC)
            ((void(OAN_THISCALL *)(void *, const es_str *))slot(list, 0x24))(list, &callsign);
    }
}

/* The program drops a controller it has not heard of for a while, as controllers
 * repeat themselves on the wire; the library reports one only when something
 * changes. So say them all again now and then, also while we reconnect. */
#define AGAIN_MS 10000
static void again_all(void)
{
    static oa_peer peers[1024];
    size_t i, n;
    if (g.state != S_ON)
        return;
    n = oa_peers(oan_session(), peers, sizeof peers / sizeof *peers);
    if (n > sizeof peers / sizeof *peers)
        n = sizeof peers / sizeof *peers;
    for (i = 0; i < n; i++)
        if (peers[i].kind != OA_PILOT)
            controller(&peers[i]);
}
static void CALLBACK again_later(HWND w, UINT m, UINT_PTR id, DWORD t)
{
    (void)w, (void)m, (void)id, (void)t;
    if (!oan_enabled())
        return;
    OAN_TRY {
        again_all();
    } OAN_END;
}

static void leave(const oa_peer *p)
{
    if (p->kind == OA_PILOT) {
        void *targets = es_service(ES_TARGETS_LIST), *plans = es_service(ES_PLANS);
        if (targets)
            ((name_fn)a_target_remove)(targets, p->callsign);
        if (plans)
            ((name_fn)a_plan_remove)(plans, p->callsign);
    } else {
        void *list = es_service(ES_CONTROLLERS);
        es_str s;
        int c = atc_slot(p->session, 0);
        if (c >= 0)
            atc[c].session = 0;
        if (list)
            ((void(OAN_THISCALL *)(void *, const es_str *))slot(list, 0x30))(list, str_of(&s, p->callsign));
    }
}

/* ---- messages ------------------------------------------------------------------- */

static const char *recipient(const oa_msg *m)
{
    switch (m->dest) {
    case OA_TO_ALL: return "*";
    case OA_TO_SUPERVISORS: return "*S";
    case OA_TO_ALL_ATC: return "*A";
    case OA_TO_ALL_PILOTS: return "*P";
    case OA_TO_ATC_CHAT: return "@49999";
    case OA_TO_ATC_NEARBY: return "@94835";
    case OA_TO_NEARBY: return "@94836";
    default: return g.own;
    }
}

static void text_in(const oa_msg *m)
{
    char body[4096], to[128] = "", text[2048];
    size_t n = 0;
    uint32_t i;
    es_clean(text, sizeof text, m->text, 0);
    if (m->dest == OA_TO_FREQUENCY)
        for (i = 0; i < m->nfreq && i < 8 && n + 10 < sizeof to; i++)
            n += (size_t)snprintf(to + n, sizeof to - n, "%s@%05u", i ? "&" : "", (unsigned)(m->freq_khz[i] % 100000));
    else
        snprintf(to, sizeof to, "%s", recipient(m));
    snprintf(body, sizeof body, "%s:%s:%s", m->from_name && m->from_name[0] ? m->from_name : "server", to, text);
    call_handler(a_on_text, 1, "#TM", body);
}

static size_t put(char *out, size_t cap, size_t n, const char *arg, char colon)
{
    char v[1024];
    int k;
    es_clean(v, sizeof v, arg ? arg : "", colon);
    k = snprintf(out + n, cap - n, ":%s", v);
    return k < 0 || (size_t)k >= cap - n ? cap - 1 : n + (size_t)k;
}

static const char *const QUERIES[] = {NULL, "ATC", "CAPS", "C?", "RN", "SV", "ATIS", "IP", "INF", "FP", "IPC", "ACC",
                                      "NEWINFO", "NEWATIS", "SIMDATA"};
static const char *const COORDS[] = {NULL, "WH", "IH", "IT", "DR", "HT", "TA", "FA", "BC", "SC", "VT"};

/* A query or a reply: FROM:TO:KIND[:args]. */
static void query_in(const oa_msg *m, int reply)
{
    char body[4096];
    const char *kind = m->op > 0 && m->op < (int)(sizeof QUERIES / sizeof *QUERIES) ? QUERIES[m->op] : m->name;
    uint32_t i, at = m->op == OA_Q_ATC && reply ? 1u : 0u;
    int target = m->target_name && m->target_name[0] && (m->op == OA_Q_ATC || (m->op == OA_Q_FP && !reply));
    size_t n;
    if (!kind || !kind[0])
        return;
    n = (size_t)snprintf(body, sizeof body, "%s:%s:%s", m->from_name, recipient(m), kind);
    for (i = 0; i <= m->argc && i < 32; i++) {
        if (target && i == at)
            n = put(body, sizeof body, n, m->target_name, ' ');
        if (i < m->argc)
            n = put(body, sizeof body, n, m->argv[i], (m->op == OA_Q_INFO || m->op == OA_Q_ACC) ? 0 : ' ');
    }
    if (reply)
        call_handler(a_on_reply, 0, "$CR", body);
    else
        call_handler(a_on_query, 1, "$CQ", body);
}

/* Shared state of an aircraft, as split fields. */
static void coord_in(const oa_msg *m)
{
    void *comm = es_service(ES_COMM);
    char text[1024];
    es_fields f;
    size_t n;
    uint32_t i;
    const char *op = m->op > 0 && m->op < (int)(sizeof COORDS / sizeof *COORDS) ? COORDS[m->op] : NULL;
    if (!comm || !op || !g.own_cs)
        return;
    n = (size_t)snprintf(text, sizeof text, "%s:%s:%s", m->from_name, recipient(m), op);
    if (m->target_name && m->target_name[0])
        n = put(text, sizeof text, n, m->target_name, ' ');
    for (i = 0; i < m->argc && i < 32; i++)
        n = put(text, sizeof text, n, m->argv[i], m->op == OA_ATC_SCRATCHPAD ? 0 : ' ');
    memset(&f, 0, sizeof f);
    ((split_fn)a_fields_split)(&f, text, ':', 0);
    ((coord_fn)a_on_coord)(comm, text, &f, ES_KIND_DIRECT, 0, &g.own_cs);
    ((free_fn)a_fields_free)(&f);
}

static void handoff_in(const oa_msg *m)
{
    char body[256];
    if (!m->target_name || !m->target_name[0])
        return;
    if (m->type == OA_MSG_POINTOUT || m->op == 4 || m->op == 3) {
        /* a refusal has no form of its own in EuroScope: it is the cancel, from the other side */
        snprintf(body, sizeof body, "%s:%s:CCP:%s:%s", m->from_name, g.own, m->type == OA_MSG_POINTOUT ? "PT" : "HC",
                 m->target_name);
        call_handler(a_on_pc, 1, "#PC", body);
        return;
    }
    snprintf(body, sizeof body, "%s:%s:%s", m->from_name, g.own, m->target_name);
    call_handler(m->op == 1 ? a_on_handoff_offer : a_on_handoff_accept, 0, m->op == 1 ? "$HO" : "$HA", body);
}

static void plan_in(const oa_msg *m)
{
    const oa_plan *p = m->plan;
    const char *v[15];
    char text[4096];
    char data[256] __attribute__((aligned(16))); /* the program's object, at most 0xb4 bytes */
    es_fields f;
    size_t n;
    int i, ok;
    void *plans = es_service(ES_PLANS), *chat = es_service(ES_CHAT);
    if (!p || !m->target_name || !m->target_name[0] || !plans)
        return;
    v[0] = p->rules, v[1] = p->aircraft, v[2] = p->tas, v[3] = p->dep, v[4] = p->dep_time, v[5] = p->act_dep_time;
    v[6] = p->alt, v[7] = p->dest, v[8] = p->hrs_enroute, v[9] = p->min_enroute, v[10] = p->hrs_fuel;
    v[11] = p->min_fuel, v[12] = p->alternate, v[13] = p->remarks, v[14] = p->route;
    n = (size_t)snprintf(text, sizeof text, "%s:*A", m->target_name);
    for (i = 0; i < 15; i++)
        n = put(text, sizeof text, n, v[i], ' ');
    memset(&f, 0, sizeof f);
    memset(data, 0, sizeof data);
    ((split_fn)a_fields_split)(&f, text, ':', 0);
    ((void(OAN_THISCALL *)(void *))a_plan_ctor)(data);
    ok = (char)((int(OAN_THISCALL *)(void *, es_fields *))a_plan_load)(data, &f);
    if (ok)
        ((void(OAN_THISCALL *)(void *, void *))a_plan_update)(plans, data);
    ((void(OAN_THISCALL *)(void *))a_plan_dtor)(data);
    ((free_fn)a_fields_free)(&f);
    if (ok && chat)
        ((name_fn)a_plan_changed)(chat, m->target_name);
}

static void squawk_in(const oa_msg *m)
{
    oa_msg c = *m;
    char code[8];
    snprintf(code, sizeof code, "%04d", m->code % 10000);
    c.op = OA_ATC_BEACON;
    c.dest = OA_TO_ATC_NEARBY;
    c.argc = 1;
    c.argv[0] = code;
    coord_in(&c);
}

static void message_in(const oa_event *ev)
{
    const oa_msg *m = &ev->msg;
    oa_peer p;
    char body[1200], text[600];
    switch (m->type) {
    case OA_MSG_TEXT: text_in(m); break;
    case OA_MSG_NOTICE:
    case OA_MSG_ERROR:
        es_clean(text, sizeof text, m->text, 0);
        snprintf(body, sizeof body, "server:%s:%s", g.own, text);
        call_handler(a_on_text, 1, "#TM", body);
        break;
    case OA_MSG_QUERY: query_in(m, 0); break;
    case OA_MSG_REPLY: query_in(m, 1); break;
    case OA_MSG_ATIS: {
        static const char part[] = "?ATZVE";
        if (m->op < 1 || m->op > 5)
            break;
        es_clean(text, sizeof text, m->text, 0);
        snprintf(body, sizeof body, "%s:%s:ATIS:%c:%s", m->from_name, g.own, part[m->op], text);
        call_handler(a_on_reply, 0, "$CR", body);
        break;
    }
    case OA_MSG_ATC_CONFIG:
        /* it may come before its sender appears: keep it for then */
        if (m->from) {
            int c = atc_slot(m->from, 1);
            if (c >= 0) {
                atc[c].khz = m->nfreq ? m->freq_khz[0] : 0;
                atc[c].range = m->range_nm;
                atc[c].facility = m->facility;
            }
        }
        if (m->from_name && oa_find(oan_session(), m->from_name, &p) == 0)
            controller(&p);
        break;
    case OA_MSG_HANDOFF:
    case OA_MSG_POINTOUT: handoff_in(m); break;
    case OA_MSG_ATC_DATA: coord_in(m); break;
    case OA_MSG_SQUAWK: squawk_in(m); break;
    case OA_MSG_FLIGHT_PLAN: plan_in(m); break;
    case OA_MSG_METAR: es_metar_in(m->name, m->text); break;
    default: break;
    }
}

/* ---- the glue ---------------------------------------------------------------------- */

void es_on_event(const oa_event *ev)
{
    oan_voice_event(ev);
    switch (ev->type) {
    case OA_EV_ONLINE:
        if (!(ev->flags & OA_ONLINE_AGAIN))
            on_online();
        else if (g.state == S_ON) {
            g.lost = 0;
            es_say("Online again. Your session was kept.");
            es_ui_state();
        }
        return;
    case OA_EV_RECONNECTING:
        if (g.state == S_ON) {
            g.lost = 1;
            es_say("Reconnecting. Your session is kept, and the traffic stays on the screen.");
            es_ui_state();
        }
        return;
    case OA_EV_OFFLINE:
        on_offline(ev);
        return;
    case OA_EV_SWEATBOX: {
        const char *news = oan_sweatbox_news();
        if (news != NULL)
            es_say(news);
        return;
    }
    default: break;
    }
    if (g.state != S_ON)
        return;
    switch (ev->type) {
    case OA_EV_PEER_APPEAR:
        if (ev->peer.kind == OA_PILOT)
            aircraft(&ev->peer, &ev->pose);
        else
            controller(&ev->peer);
        break;
    case OA_EV_POSITION:
        if (ev->peer.kind == OA_PILOT)
            aircraft(&ev->peer, &ev->pose);
        else
            controller(&ev->peer);
        break;
    case OA_EV_PEER_RENAMED: {
        oa_peer old = ev->peer;
        snprintf(old.callsign, sizeof old.callsign, "%s", ev->text ? ev->text : "");
        leave(&old);
        if (ev->peer.kind != OA_PILOT)
            controller(&ev->peer); /* an aircraft comes back with its next position */
        break;
    }
    case OA_EV_PEER_LEAVE: leave(&ev->peer); break;
    case OA_EV_MESSAGE: message_in(ev); break;
    default: break;
    }
}

int es_on_loaded(void)
{
    if (es_web_init() != 0 || oan_hooks_add(cs_targets, sizeof cs_targets / sizeof *cs_targets) != 0)
        return -1;
    es_ui_init();
    return es_store_load();
}

void es_on_start(void)
{
    g.up = 1;
    es_web_no_new_version();
    es_store_started();
    SetTimer(NULL, 0, AGAIN_MS, again_later);
    es_radio_start();
#ifdef ES_TEST_KNOCK
    es_knock();
#endif
}

/* Off for good: the program goes offline. Its connect window is a gate (ui.c). */
void es_on_disabled(const char *why)
{
    int was = g.state;
    (void)why;
    oan_voice_off();
    oan_refused(); /* at once, not only at the next press of Connect */
    g.state = S_OFF;
    if (was == S_ON && g.st)
        o_disconnect(g.st);
    else if (was == S_LOGIN && g.st)
        auth_flag(0);
    es_say(oan_refusal());
}
