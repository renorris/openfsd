/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: what the user and the program send.
 *
 * Each typed sender of the program is hooked: we send the typed message, then
 * let the original run, because the program shows and records its own items on
 * that path. It ends in send_line, which with us leads only to the program's
 * in-process peer. A few answers have no typed sender (the program formats
 * them on the spot): those are taken in send_line, from their fields. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glue.h"

#define O(ret, name, args) ret(OAN_THISCALL *o_##name) args;
O(void, send_line, (void *, char **, int, int, char **, int))
O(void, send_track, (void *, const char *, int, int, const char *))
O(void, send_drop, (void *, const char *))
O(void, send_ho_cancel, (void *, const char *, const char *, const char *))
O(void, send_handoff, (void *, const char *, const char *))
O(void, send_ho_accept, (void *, const char *, const char *, const char *, int))
O(void, send_pointout, (void *, const char *, const char *))
O(void, send_final_alt, (void *, const char *, int))
O(void, send_temp_alt, (void *, const char *, int))
O(void, send_scratch, (void *, const char *, const char *, const char *))
O(void, send_squawk, (void *, const char *, const char *))
O(void, send_voice_type, (void *, const char *, int))
O(void, send_text, (void *, const char *, const char *, int, int, const char *, int))
O(void, send_freq_text, (void *, const char *, const char *))
O(void, send_atc_chat, (void *, const char *))
O(void, send_plan, (void *, void *, int, const char *))
O(void, send_amend, (void *, void *))
O(void, send_position, (void *, int))
O(void, send_login, (void *, int, int, const char *))
O(void, send_logoff, (void *, int, int, const char *))
O(void, send_plan_request, (void *, const char *))
O(void, send_who_has, (void *, const char *))
O(void, send_name_query, (void *, const char *))
O(void, send_plane_request, (void *, const char *))
O(void, send_atis_reply, (void *, const char *, int, const char *, int, int))

static int typed; /* inside a typed sender: its line is already sent */

static void init(oa_msg *m, int type)
{
    memset(m, 0, sizeof *m);
    m->size = sizeof *m;
    m->type = type;
}

/* A failure is not shown: it means offline, or a name nobody has. */
static void out(const oa_msg *m)
{
    if (oa_send(oan_session(), m) != 0)
        oan_log("message type %d was not sent", (int)m->type);
}

/* FSD's recipient notation, as the program keeps it. */
static void address(oa_msg *m, const char *to)
{
    if (strcmp(to, "*") == 0) m->dest = OA_TO_ALL;
    else if (strcmp(to, "*S") == 0) m->dest = OA_TO_SUPERVISORS;
    else if (strcmp(to, "*A") == 0) m->dest = OA_TO_ALL_ATC;
    else if (strcmp(to, "*P") == 0) m->dest = OA_TO_ALL_PILOTS;
    else if (strcmp(to, "@49999") == 0) m->dest = OA_TO_ATC_CHAT;
    else if (strcmp(to, "@94835") == 0) m->dest = OA_TO_ATC_NEARBY;
    else if (strcmp(to, "@94836") == 0) m->dest = OA_TO_NEARBY;
    else if (strcmp(to, "SERVER") == 0) m->dest = OA_TO_SERVER;
    else if (to[0] == '@') {
        m->dest = OA_TO_FREQUENCY;
        while (to && *to == '@' && m->nfreq < 8) {
            m->freq_khz[m->nfreq++] = 100000u + (uint32_t)strtoul(to + 1, NULL, 10) % 100000u;
            to = strchr(to, '&');
            if (to)
                to++;
        }
    } else {
        m->dest = OA_TO_PEER;
        m->to_name = to;
    }
}

static void coord(int op, const char *ac, const char *arg)
{
    oa_msg m;
    init(&m, OA_MSG_ATC_DATA);
    m.op = op;
    m.dest = OA_TO_ATC_NEARBY;
    m.target_name = ac;
    if (arg) {
        m.argc = 1;
        m.argv[0] = arg;
    }
    out(&m);
}

static void aimed(int type, int op, const char *ac, const char *to)
{
    oa_msg m;
    init(&m, type);
    m.op = op;
    m.dest = OA_TO_PEER;
    m.to_name = to;
    m.target_name = ac;
    out(&m);
}

/* The body of a typed detour: `send` is ours, `orig` the program's. */
#define SENDER(send, orig)            \
    do {                              \
        OAN_TRY {                     \
            if (es_online()) {        \
                send;                 \
            }                         \
        } OAN_END;                    \
        typed++;                      \
        orig;                         \
        typed--;                      \
    } while (0)

void OAN_THISCALL d_send_track(void *c, const char *ac, int kind, int sock, const char *from)
{
    SENDER(coord(OA_ATC_INIT_TRACK, ac, NULL), o_send_track(c, ac, kind, sock, from));
}

void OAN_THISCALL d_send_drop(void *c, const char *ac)
{
    SENDER(coord(OA_ATC_DROP_TRACK, ac, NULL), o_send_drop(c, ac));
}

void OAN_THISCALL d_send_ho_cancel(void *c, const char *ac, const char *to, const char *from)
{
    SENDER(aimed(OA_MSG_HANDOFF, 4, ac, to), o_send_ho_cancel(c, ac, to, from));
}

void OAN_THISCALL d_send_handoff(void *c, const char *ac, const char *to)
{
    SENDER(aimed(OA_MSG_HANDOFF, 1, ac, to), o_send_handoff(c, ac, to));
}

void OAN_THISCALL d_send_ho_accept(void *c, const char *from, const char *ac, const char *to, int flag)
{
    SENDER({
        aimed(OA_MSG_HANDOFF, 2, ac, to);
        coord(OA_ATC_TRACK_ACCEPTED, ac, to);
    }, o_send_ho_accept(c, from, ac, to, flag));
}

void OAN_THISCALL d_send_pointout(void *c, const char *ac, const char *to)
{
    SENDER(aimed(OA_MSG_POINTOUT, 0, ac, to), o_send_pointout(c, ac, to));
}

static void coord_int(int op, const char *ac, int v)
{
    char t[16];
    snprintf(t, sizeof t, "%d", v);
    coord(op, ac, t);
}

void OAN_THISCALL d_send_final_alt(void *c, const char *ac, int alt)
{
    SENDER(coord_int(OA_ATC_FINAL_ALT, ac, alt), o_send_final_alt(c, ac, alt));
}

void OAN_THISCALL d_send_temp_alt(void *c, const char *ac, int alt)
{
    SENDER(coord_int(OA_ATC_TEMP_ALT, ac, alt), o_send_temp_alt(c, ac, alt));
}

static void scratch(const char *ac, const char *text)
{
    char t[64];
    es_clean(t, sizeof t > 61 ? 61 : sizeof t, text, 0);
    coord(OA_ATC_SCRATCHPAD, ac, t);
}

void OAN_THISCALL d_send_scratch(void *c, const char *ac, const char *text, const char *from)
{
    SENDER(scratch(ac, text), o_send_scratch(c, ac, text, from));
}

void OAN_THISCALL d_send_squawk(void *c, const char *ac, const char *code)
{
    SENDER(coord(OA_ATC_BEACON, ac, code), o_send_squawk(c, ac, code));
}

static void voice(const char *ac, int type)
{
    char t[2] = {(char)type, '\0'};
    coord(OA_ATC_VOICE_TYPE, ac, t);
}

void OAN_THISCALL d_send_voice_type(void *c, const char *ac, int type)
{
    SENDER(voice(ac, type), o_send_voice_type(c, ac, type));
}

static void text_to(const char *to, const char *text)
{
    oa_msg m;
    char t[1024];
    init(&m, OA_MSG_TEXT);
    es_clean(t, sizeof t, text, 0);
    address(&m, to);
    m.text = t;
    out(&m);
}

void OAN_THISCALL d_send_text(void *c, const char *to, const char *text, int kind, int sock, const char *from, int log)
{
    /* "FP": the program's own notes to other EuroScopes, not text for people */
    SENDER({
        if (kind == ES_KIND_SERVER && strcmp(to, "FP") != 0)
            text_to(to, text);
    }, o_send_text(c, to, text, kind, sock, from, log));
}

static void freq_text(const char *ac, const char *text)
{
    char *active = es_service(ES_ACTIVE);
    const char *freqs = active ? *(const char **)(active + 0xf0) : NULL;
    char t[1024];
    if (!freqs || freqs[0] != '@')
        return;
    snprintf(t, sizeof t, "%s%s%s", ac ? ac : "", ac && ac[0] ? ", " : "", text);
    text_to(freqs, t);
}

void OAN_THISCALL d_send_freq_text(void *c, const char *ac, const char *text)
{
    SENDER(freq_text(ac, text), o_send_freq_text(c, ac, text));
}

void OAN_THISCALL d_send_atc_chat(void *c, const char *text)
{
    SENDER(text_to("@49999", text), o_send_atc_chat(c, text));
}

/* plan data: CString[17] at +4: callsign, recipient, rules .. route */
static void plan_out(void *plan, int amend)
{
    char **v = (char **)((char *)plan + 4);
    oa_plan p;
    oa_msg m;
    if (!v[0] || !v[0][0])
        return;
    p.rules = v[2], p.aircraft = v[3], p.tas = v[4], p.dep = v[5], p.dep_time = v[6], p.act_dep_time = v[7];
    p.alt = v[8], p.dest = v[9], p.hrs_enroute = v[10], p.min_enroute = v[11], p.hrs_fuel = v[12];
    p.min_fuel = v[13], p.alternate = v[14], p.remarks = v[15], p.route = v[16];
    init(&m, OA_MSG_FLIGHT_PLAN);
    m.op = amend ? 2 : 1;
    m.target_name = v[0];
    m.plan = &p;
    out(&m);
}

void OAN_THISCALL d_send_plan(void *c, void *plan, int kind, const char *from)
{
    SENDER(plan_out(plan, 0), o_send_plan(c, plan, kind, from));
}

void OAN_THISCALL d_send_amend(void *c, void *plan)
{
    SENDER(plan_out(plan, 1), o_send_amend(c, plan));
}

static void ask(int type, int op, const char *ac)
{
    oa_msg m;
    init(&m, type);
    m.op = op;
    if (type == OA_MSG_PLAN_REQUEST) {
        m.target_name = ac;
    } else {
        m.dest = OA_TO_PEER;
        m.to_name = ac;
    }
    out(&m);
}

void OAN_THISCALL d_send_plan_request(void *c, const char *ac)
{
    SENDER(ask(OA_MSG_PLAN_REQUEST, 0, ac), o_send_plan_request(c, ac));
}

void OAN_THISCALL d_send_who_has(void *c, const char *ac)
{
    SENDER(coord(OA_ATC_WHO_HAS, ac, NULL), o_send_who_has(c, ac));
}

void OAN_THISCALL d_send_name_query(void *c, const char *who)
{
    SENDER(ask(OA_MSG_QUERY, OA_Q_REALNAME, who), o_send_name_query(c, who));
}

void OAN_THISCALL d_send_plane_request(void *c, const char *ac)
{
    SENDER(ask(OA_MSG_PLANE_REQUEST, 0, ac), o_send_plane_request(c, ac));
}

static void atis(const char *to, int part, const char *text)
{
    static const int8_t op[5] = {4, 2, 3, 1, 5}; /* the program's order: voice, text, time, letter, end */
    oa_msg m;
    char t[1024];
    if (part < 0 || part > 4 || (part == 0 && strcmp(text, "UseAFV") == 0)) /* it names VATSIM's voice service */
        return;
    init(&m, OA_MSG_ATIS);
    es_clean(t, sizeof t, text, 0);
    m.op = op[part];
    m.dest = OA_TO_PEER;
    m.to_name = to;
    m.text = t;
    out(&m);
}

void OAN_THISCALL d_send_atis_reply(void *c, const char *to, int part, const char *text, int kind, int sock)
{
    SENDER({
        if (kind == ES_KIND_SERVER)
            atis(to, part, text);
    }, o_send_atis_reply(c, to, part, text, kind, sock));
}

/* The library logs in and off itself; the program's own lines go nowhere. */
void OAN_THISCALL d_send_login(void *c, int kind, int sock, const char *from)
{
    typed++;
    o_send_login(c, kind, sock, from);
    typed--;
}

void OAN_THISCALL r_send_login(void *c, int kind, int sock, const char *from) { (void)c, (void)kind, (void)sock, (void)from; }

void OAN_THISCALL d_send_logoff(void *c, int kind, int sock, const char *from)
{
    typed++;
    o_send_logoff(c, kind, sock, from);
    typed--;
}

/* ---- the own position ------------------------------------------------------- */

/* Without a sector file the program sits at 0 N 0 E, and says the user has put it there. Never send that. */
static int placeless(void *state)
{
    es_coord at;
    void *get = *(void **)(*(char **)state + 0x2c);
    memset(&at, 0, sizeof at);
    ((int(OAN_THISCALL *)(void *, int, es_coord *))get)(state, 0, &at);
    return at.lat == 0 && at.lon == 0;
}

void es_controller_changed(int force)
{
    static oa_controller last;
    char *state = es_service(ES_STATE), *active = es_service(ES_ACTIVE), *conn;
    oa_controller c;
    int i;
    if (!state)
        return;
    conn = state + ES_ST_CONN;
    if (placeless(state))
        d_save_last_session(state, conn); /* sets the own position from the sector file; writes nothing (store.c) */
    es_session_nowhere(es_online() && placeless(state));
    if (placeless(state)) {
        memset(&last, 0, sizeof last);
        return;
    }
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.facility = *(int *)(conn + ES_C_FACILITY);
    c.range_nm = *(uint32_t *)(conn + ES_C_RANGE);
    if (active) {
        double mhz = *(double *)(active + 0xe0);
        if (mhz > 100.0 && mhz < 199.99) {
            c.nfreq = 1;
            c.freq_khz[0] = (uint32_t)(mhz * 1000.0 + 0.5);
        }
    }
    for (i = 0; i < 4; i++) {
        es_coord at;
        void *get = *(void **)(*(char **)state + 0x2c);
        memset(&at, 0, sizeof at);
        /* the answer says if the user has set this centre; the first one is there anyway */
        if ((char)((int(OAN_THISCALL *)(void *, int, es_coord *))get)(state, i, &at) || (i == 0 && (at.lat != 0 || at.lon != 0))) {
            c.lat[c.ncentres] = at.lat;
            c.lon[c.ncentres++] = at.lon;
        } else if (i == 0) {
            return; /* no position yet: the next call has it */
        }
    }
    if (!force && memcmp(&c, &last, sizeof c) == 0)
        return;
    last = c;
    if (oa_set_controller(oan_session(), &c) != 0)
        oan_log("the own position was not taken: facility %d, %u frequencies, %.4f %.4f", (int)c.facility, (unsigned)c.nfreq,
                c.lat[0], c.lon[0]);
}

void OAN_THISCALL d_send_position(void *comm, int kind)
{
    SENDER(es_controller_changed(0), o_send_position(comm, kind));
}

/* ---- answers without a typed sender ------------------------------------------- */

static int find_name(const char *const *names, int n, const char *v)
{
    int i;
    for (i = 1; i < n; i++)
        if (names[i] && strcmp(names[i], v) == 0)
            return i;
    return 0;
}

/* $CQ and $CR as the program formats them on the spot: FROM:TO:KIND[:args]. */
static void answer(const char *line)
{
    static const char *const Q[] = {NULL, "ATC", "CAPS", "C?", "RN", "SV", "ATIS", "IP", "INF", "FP", "IPC", "ACC",
                                    "NEWINFO", "NEWATIS", "SIMDATA"};
    static const char *const A[] = {NULL, "WH", "IH", "IT", "DR", "HT", "TA", "FA", "BC", "SC", "VT", "GD", "EST",
                                    "DP", "ST", "BY", "HI", "HLP", "NOHLP"};
    char t[1400], *f[24];
    int n = 1, i, reply = line[2] == 'R', op;
    oa_msg m;
    es_clean(t, sizeof t, line + 3, 0);
    for (i = (int)strlen(t); i > 0 && t[i - 1] == ' '; i--)
        t[i - 1] = '\0'; /* the line end became spaces */
    f[0] = t;
    for (i = 0; t[i] && n < 24; i++)
        if (t[i] == ':') {
            t[i] = '\0';
            f[n++] = t + i + 1;
        }
    if (n < 3)
        return;
    if (!reply && (op = find_name(A, (int)(sizeof A / sizeof *A), f[2])) != 0) {
        init(&m, OA_MSG_ATC_DATA);
        address(&m, f[1]);
        m.op = op;
        if (n > 3)
            m.target_name = f[3];
        for (i = 4; i < n; i++)
            m.argv[m.argc++] = f[i];
        out(&m);
        return;
    }
    init(&m, reply ? OA_MSG_REPLY : OA_MSG_QUERY);
    address(&m, f[1]);
    m.op = find_name(Q, (int)(sizeof Q / sizeof *Q), f[2]);
    if (m.op == 0)
        m.name = f[2];
    for (i = 3; i < n; i++) {
        if ((m.op == OA_Q_ATC && i == (reply ? 4 : 3)) || (m.op == OA_Q_FP && !reply && i == 3))
            m.target_name = f[i];
        else
            m.argv[m.argc++] = f[i];
    }
    out(&m);
}

void OAN_THISCALL d_send_line(void *comm, char **line, int kind, int sock, char **from, int log)
{
    OAN_TRY {
        if (typed == 0 && es_online() && kind == ES_KIND_SERVER && line && *line) {
            const char *s = *line;
            if (strncmp(s, "$CQ", 3) == 0 || strncmp(s, "$CR", 3) == 0)
                answer(s);
            else
                oan_log("not passed on: a message of kind %.3s", s);
        }
    } OAN_END;
    o_send_line(comm, line, kind, sock, from, log);
}
