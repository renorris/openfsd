/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Messages from the network, given to the client's own handlers. */
#include "xp.h"
#include "ui.h"
#include "text/xpilot.h"

#include <stdio.h>
#include <string.h>

/* Whatever another user or the server wrote, fit to show: no control characters, no endless lines. */
static qstr shown(const char *text)
{
    char t[4 * 1000 + 4];
    oan_clean_text(text, t, sizeof t, 1000);
    return qs(t);
}
/* The handlers take their message by value: they destroy its strings. */
static void text_to(void (*f)(void *, pdu_text *), const char *from, const char *text)
{
    pdu_text t;
    memset(&t, 0, sizeof t);
    t.b.from = qs(from);
    t.b.to = qs(g_callsign);
    t.text = shown(text);
    f(g_nm, &t);
}
void to_client_reply(const char *from, int type, const char *a, const char *b)
{
    pdu_query q;
    qstr part[2];
    int n = 0, i;
    memset(&q, 0, sizeof q);
    q.b.from = qs(from);
    q.b.to = qs(g_callsign);
    q.type = type;
    if (a != NULL)
        part[n++] = shown(a);
    if (b != NULL)
        part[n++] = shown(b);
    ql_init(&q.payload, part, n);
    f_nm_reply(g_nm, &q);
    for (i = 0; i < n; i++)
        qs_free(&part[i]);
}
static void to_client_query(const char *from, int type, const char *a)
{
    pdu_query q;
    qstr part;
    memset(&q, 0, sizeof q);
    q.b.from = qs(from);
    q.b.to = qs(g_callsign);
    q.type = type;
    if (a != NULL) {
        part = qs(a);
        ql_init(&q.payload, &part, 1);
    }
    f_nm_query(g_nm, &q);
    if (a != NULL)
        qs_free(&part);
}
void to_client_config(const char *from, const char *json) { to_client_query(from, CQ_CONFIG, json); }

/* ---- ATIS: the client asks once and waits for an end that may never come -- */

static struct { char name[24]; double due; } atis[16];
void in_atis_asked(const char *name)
{
    size_t i, k = 0;
    for (i = 0; i < 16; i++) {
        if (atis[i].name[0] == 0 || strcmp(atis[i].name, name) == 0) {
            k = i;
            break;
        }
        if (atis[i].due < atis[k].due)
            k = i;
    }
    (void)snprintf(atis[k].name, sizeof atis[k].name, "%s", name);
    atis[k].due = clock_s() + 10;
}
static void atis_done(const char *name)
{
    size_t i;
    for (i = 0; i < 16; i++)
        if (strcmp(atis[i].name, name) == 0)
            atis[i].name[0] = 0;
}
static void atis_none(const char *name)
{
    char who[24];
    (void)snprintf(who, sizeof who, "%s", name);
    atis_done(who);
    to_client_reply(who, CQ_ATIS, "T", T(xpilot_message_no_atis));
    to_client_reply(who, CQ_ATIS, "E", "1");
}
void in_tick(double now)
{
    size_t i;
    for (i = 0; i < 16; i++)
        if (atis[i].name[0] && now >= atis[i].due)
            atis_none(atis[i].name);
}

/* ---- messages ------------------------------------------------------------ */

static void lines(const char *text) /* one message of the server for each line */
{
    char line[1024];
    while (*text) {
        size_t n = strcspn(text, "\r\n"), k = n < sizeof line - 1 ? n : sizeof line - 1;
        memcpy(line, text, k);
        line[k] = 0;
        if (k > 0)
            text_to(f_nm_text, "SERVER", line);
        text += n;
        text += strspn(text, "\r\n");
    }
}
static void text(const oa_msg *m, const char *from)
{
    switch (m->dest) {
    case OA_TO_PEER:
    case OA_TO_SERVER:
        if (strcmp(from, "SERVER") == 0)
            lines(m->text);
        else
            text_to(f_nm_text, from, m->text);
        return;
    case OA_TO_FREQUENCY: {
        pdu_radio r;
        uint32_t f[8], i, n = 0;
        memset(&r, 0, sizeof r);
        for (i = 0; i < m->nfreq && i < 8; i++)
            if (m->freq_khz[i] > 100000)
                f[n++] = m->freq_khz[i] - 100000;
        if (n == 0)
            return;
        r.b.from = qs(from);
        r.b.to = qs(g_callsign);
        ql_init(&r.freqs, f, n);
        r.text = shown(m->text);
        f_nm_radio(g_nm, &r);
        return;
    }
    case OA_TO_ALL:
    case OA_TO_ALL_PILOTS:
    case OA_TO_SUPERVISORS:
        text_to(f_nm_broadcast, from, m->text);
        return;
    default:
        return; /* between controllers */
    }
}
static void query(const oa_msg *m, const char *from)
{
    switch (m->op) {
    case OA_Q_COM1: to_client_query(from, CQ_COM1, NULL); return;
    case OA_Q_REALNAME: to_client_query(from, CQ_NAME, NULL); return;
    case OA_Q_ACC:
        if (m->argc > 0)
            to_client_config(from, m->argv[0]);
        return;
    case OA_Q_INFO: { /* the client would answer with the machine's id and address: we do not */
        char t[320];
        oa_msg r;
        const oan_settings *s = oan_get_settings();
        text_snprintf(t, sizeof t, TE(xpilot_log_identity), s->version, s->real_name, (unsigned)s->cid);
        memset(&r, 0, sizeof r);
        r.size = sizeof r;
        r.type = OA_MSG_TEXT;
        r.dest = OA_TO_PEER;
        r.to = m->from;
        r.text = t;
        (void)oa_send(oan_session(), &r);
        return;
    }
    default: return; /* the library answers the rest */
    }
}
static void atis_part(const oa_msg *m, const char *from)
{
    if (m->op == 2)
        to_client_reply(from, CQ_ATIS, "T", m->text);
    else if (m->op == 3)
        to_client_reply(from, CQ_ATIS, "Z", m->text);
    else if (m->op == 5) {
        atis_done(from);
        to_client_reply(from, CQ_ATIS, "E", "1");
    }
}
static void error(const oa_msg *m)
{
    const char *who = m->target_name[0] ? m->target_name : m->name;
    char t[1000];
    oan_log(TE(xpilot_log_refused), (int)m->code, (int)m->op, who, m->text);
    switch (m->op) {
    case OA_MSG_TEXT:
        if (m->code == 7 && who[0]) /* no such session */
            text_snprintf(t, sizeof t, T(xpilot_message_not_online), who);
        else
            text_snprintf(t, sizeof t, T(xpilot_message_not_delivered), m->text);
        break;
    case OA_MSG_METAR_REQUEST:
        if (who[0])
            text_snprintf(t, sizeof t, T(xpilot_message_no_metar), who);
        else
            text_snprintf(t, sizeof t, T(xpilot_message_no_metar_unnamed));
        break;
    case OA_MSG_QUERY: { /* the only one the user makes */
        size_t i;
        for (i = 0; i < 16; i++)
            if (atis[i].name[0] && _stricmp(atis[i].name, who) == 0)
                atis_none(atis[i].name);
        return;
    }
    default:
        return; /* the adapter's or the client's own requests */
    }
    note(MSG_ERROR, t);
}

void in_message(const oa_msg *m)
{
    const peer *p = m->from != 0 ? peer_id(m->from) : NULL;
    const char *from = p != NULL ? p->name : m->from_name != NULL && m->from_name[0] ? m->from_name : "SERVER";
    if (g_nm == NULL || (g_state != ST_ONLINE && g_state != ST_RECONNECTING))
        return;
    switch (m->type) {
    case OA_MSG_TEXT: text(m, from); return;
    case OA_MSG_NOTICE: lines(m->text); return;
    case OA_MSG_ERROR: error(m); return;
    case OA_MSG_QUERY: query(m, from); return;
    case OA_MSG_REPLY:
        if (m->op == OA_Q_REALNAME && m->argc > 0)
            to_client_reply(from, CQ_NAME, m->argv[0], NULL);
        else if (m->op == OA_Q_ACC && m->argc > 0)
            to_client_config(from, m->argv[0]);
        return;
    case OA_MSG_PLANE_REQUEST: {
        pdu_base b;
        b.from = qs(from);
        b.to = qs(g_callsign);
        f_nm_pi_req(g_nm, &b);
        return;
    }
    case OA_MSG_PLANE_INFO: {
        const char *type = "", *airline = "";
        uint32_t i;
        for (i = 0; i + 1 < m->argc; i += 2) {
            if (strcmp(m->argv[i], "EQUIPMENT") == 0)
                type = m->argv[i + 1];
            if (strcmp(m->argv[i], "AIRLINE") == 0)
                airline = m->argv[i + 1];
        }
        peers_plane_info(m->from, type, airline);
        return;
    }
    case OA_MSG_ATIS: atis_part(m, from); return;
    case OA_MSG_ATC_CONFIG: peers_atc_config(m); return;
    case OA_MSG_METAR: {
        char t[1100];
        size_t n = strlen(m->name);
        (void)snprintf(t, sizeof t, "%s%s%s", strncmp(m->text, m->name, n) == 0 ? "" : m->name,
                       strncmp(m->text, m->name, n) == 0 ? "" : " ", m->text);
        text_to(f_nm_metar, "SERVER", t);
        return;
    }
    case OA_MSG_SQUAWK: {
        char t[240];
        text_snprintf(t, sizeof t, T(xpilot_message_squawk), from, (int)m->code);
        note(MSG_INFO, t);
        return;
    }
    default: return;
    }
}
