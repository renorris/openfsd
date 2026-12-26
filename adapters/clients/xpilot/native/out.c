/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the client sends: caught as its message structs, before they become text. */
#include "xp.h"
#include "text/xpilot.h"

#include <string.h>

/* Every hook here is a gate without a way back to the client's own function. With the adapter off, what the client
 * still wants to send is dropped (r_drop2, h_tok_none). */

static void msg(oa_msg *m, int type)
{
    memset(m, 0, sizeof *m);
    m->size = sizeof *m;
    m->type = type;
}
/* To somebody by the name the client uses. Names it does not know go out as they are: the network finds them. */
static void to_peer(oa_msg *m, const char *name)
{
    const peer *p = peer_name(name);
    m->dest = OA_TO_PEER;
    if (p != NULL)
        m->to = p->id;
    else
        m->to_name = name;
}
static void send(const oa_msg *m, const char *lost) /* lost: for the log, when it is not sent */
{
    if (oa_send(oan_session(), m) != 0)
        oan_log("%s", lost);
}

static void query(const pdu_query *q)
{
    char to[32], arg[4096];
    oa_msg m;
    CharUpperA(qs_get(&q->b.to, to, sizeof to));
    qs_get(ql_at(&q->payload, 0), arg, sizeof arg);
    switch (q->type) {
    case CQ_VALID_ATC: answer(ANS_VALID, arg); return;   /* the library knows who is a controller */
    case CQ_CAPS: answer(ANS_CAPS, to); return;
    case CQ_IP: return;                                  /* nobody needs the address */
    case CQ_NAME: {
        const peer *p = peer_name(to);
        if (p != NULL && p->real_name[0]) {
            answer(ANS_NAME, to);
            return;
        }
        msg(&m, OA_MSG_QUERY);
        m.op = OA_Q_REALNAME;
        to_peer(&m, to);
        send(&m, TE(xpilot_log_name_query_not_sent));
        return;
    }
    case CQ_ATIS:
        msg(&m, OA_MSG_QUERY);
        m.op = OA_Q_ATIS;
        to_peer(&m, to);
        send(&m, TE(xpilot_log_atis_query_not_sent));
        in_atis_asked(to);
        return;
    case CQ_CONFIG:
        msg(&m, OA_MSG_QUERY);
        m.op = OA_Q_ACC;
        m.argc = 1;
        m.argv[0] = arg;
        if (to[0] == '@')
            m.dest = OA_TO_NEARBY;
        else {
            if (strstr(arg, "\"request\"") != NULL)
                answer(ANS_CONFIG, to);
            to_peer(&m, to);
        }
        send(&m, TE(xpilot_log_configuration_not_sent));
        return;
    default: oan_log(TE(xpilot_log_query), (int)q->type);
    }
}
void h_send_query(void *fsd, const pdu_query *q)
{
    (void)fsd;
    OAN_TRY {
        query(q);
    } OAN_END;
}

static void reply(const pdu_query *q)
{
    char to[32], a[3][512];
    oa_msg m;
    int64_t i;
    if (q->type != CQ_COM1 && q->type != CQ_NAME)
        return; /* capabilities: the library tells the network */
    qs_get(&q->b.to, to, sizeof to);
    msg(&m, OA_MSG_REPLY);
    m.op = q->type == CQ_COM1 ? OA_Q_COM1 : OA_Q_REALNAME;
    to_peer(&m, to);
    for (i = 0; i < q->payload.n && i < 3; i++)
        m.argv[m.argc++] = qs_get(ql_at(&q->payload, i), a[i], sizeof a[i]);
    send(&m, TE(xpilot_log_reply_not_sent));
}
void h_send_reply(void *fsd, const pdu_query *q)
{
    (void)fsd;
    OAN_TRY {
        reply(q);
    } OAN_END;
}
void h_send_leave(void *fsd, const void *pdu) /* h_fsd_disconnect logs off */
{
    (void)fsd;
    (void)pdu;
}
void h_send_metar(void *fsd, const pdu_text *q)
{
    (void)fsd;
    OAN_TRY {
        char station[32];
        oa_msg m;
        msg(&m, OA_MSG_METAR_REQUEST);
        m.name = qs_get(&q->text, station, sizeof station);
        CharUpperA(station);
        send(&m, TE(xpilot_log_metar_not_sent));
    } OAN_END;
}
void h_send_text(void *fsd, const pdu_text *q)
{
    (void)fsd;
    OAN_TRY {
        char to[32], text[3072];
        oa_msg m;
        msg(&m, OA_MSG_TEXT);
        to_peer(&m, qs_get(&q->b.to, to, sizeof to));
        m.text = qs_get(&q->text, text, sizeof text);
        send(&m, TE(xpilot_log_private_not_sent));
    } OAN_END;
}

/* Whatever became text anyway ends here: nothing is serialised to a connection. */
void h_fsd_send(void *fsd, qstr *line)
{
    (void)fsd;
    OAN_TRY {
        qs_free(line);
    } OAN_END;
}
void r_fsd_send(void *fsd, qstr *line)
{
    (void)fsd;
    OAN_TRY_ALWAYS {
        qs_free(line);
    } OAN_END;
}
qstr *h_ser_fast(qstr *ret, const void *pdu)
{
    (void)pdu;
    memset(ret, 0, sizeof *ret);
    return ret;
}

/* The token lists: the last typed form of the messages that have no function of their own. */
static qlist *empty(qlist *ret)
{
    memset(ret, 0, sizeof *ret);
    return ret;
}
qlist *h_tok_none(const void *pdu, qlist *ret) /* the login, with the account and password: life.c logs in */
{
    (void)pdu;
    return empty(ret);
}
qlist *h_tok_none2(const void *pdu, qlist *ret)
{
    (void)pdu;
    return empty(ret);
}
qlist *h_tok_pos(const void *pdu, qlist *ret) /* every 5 s; own.c has sent the samples in between */
{
    (void)pdu;
    OAN_TRY { own_push(); } OAN_END;
    return empty(ret);
}
qlist *h_tok_atcpos(const pdu_atc_pos *pdu, qlist *ret)
{
    OAN_TRY {
        oa_controller c;
        memset(&c, 0, sizeof c);
        c.size = sizeof c;
        c.range_nm = pdu->range > 0 ? (uint32_t)pdu->range : 40;
        c.ncentres = 1;
        c.lat[0] = pdu->lat;
        c.lon[0] = pdu->lon;
        (void)oa_set_controller(oan_session(), &c);
    } OAN_END;
    return empty(ret);
}
qlist *h_tok_radio(const pdu_radio *pdu, qlist *ret)
{
    OAN_TRY {
        char text[3072];
        oa_msg m;
        int64_t i;
        msg(&m, OA_MSG_TEXT);
        m.dest = OA_TO_FREQUENCY;
        for (i = 0; i < pdu->freqs.n && m.nfreq < 8; i++)
            m.freq_khz[m.nfreq++] = 100000 + ((const uint32_t *)pdu->freqs.p)[i];
        m.text = qs_get(&pdu->text, text, sizeof text);
        send(&m, TE(xpilot_log_radio_not_sent));
    } OAN_END;
    return empty(ret);
}
qlist *h_tok_wallop(const pdu_text *pdu, qlist *ret)
{
    OAN_TRY {
        char text[3072];
        oa_msg m;
        msg(&m, OA_MSG_TEXT);
        m.dest = OA_TO_SUPERVISORS;
        m.text = qs_get(&pdu->text, text, sizeof text);
        send(&m, TE(xpilot_log_supervisors_not_sent));
    } OAN_END;
    return empty(ret);
}
qlist *h_tok_pireq(const pdu_base *pdu, qlist *ret)
{
    OAN_TRY {
        char to[32];
        answer(ANS_TYPE, qs_get(&pdu->to, to, sizeof to));
    } OAN_END;
    return empty(ret);
}
qlist *h_tok_piresp(const pdu_plane *pdu, qlist *ret)
{
    OAN_TRY {
        char to[32], type[32], airline[32];
        oa_msg m;
        msg(&m, OA_MSG_PLANE_INFO);
        to_peer(&m, qs_get(&pdu->b.to, to, sizeof to));
        m.argv[m.argc++] = "EQUIPMENT";
        m.argv[m.argc++] = qs_get(&pdu->equipment, type, sizeof type);
        if (qs_get(&pdu->airline, airline, sizeof airline)[0]) {
            m.argv[m.argc++] = "AIRLINE";
            m.argv[m.argc++] = airline;
        }
        send(&m, TE(xpilot_log_type_not_sent));
    } OAN_END;
    return empty(ret);
}
