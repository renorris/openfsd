/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* oa_msg <-> v2 messages (see convert.h). */
#include "adapter/convert.h"

#include <stdlib.h>
#include <string.h>

#include "adapter/track.h"

/* oa_plan is v2_plan with C strings, field for field in the same order. */
#define PLAN_FIELDS 15u
typedef char plan_fields_match[sizeof(oa_plan) == PLAN_FIELDS * sizeof(const char *) &&
                                       sizeof(v2_plan) == PLAN_FIELDS * sizeof(slice)
                                   ? 1
                                   : -1];
/* The OA_* numbers are the network's. */
typedef char numbers_match[(int)OA_TO_NEARBY == (int)V2_DEST_NEARBY && (int)OA_TO_FREQUENCY == (int)V2_DEST_FREQUENCY &&
                                   (int)OA_Q_SIMDATA == (int)V2_Q_SIMDATA && (int)OA_Q_ACC == (int)V2_Q_ACC &&
                                   (int)OA_ATC_HELP_CANCEL == (int)V2_ATC_HELP_CANCEL &&
                                   (int)OA_ATC_STRIP == (int)V2_ATC_STRIP && (int)OA_OBSERVER == (int)V2_ROLE_OBSERVER &&
                                   (int)OA_P2P_NEARBY == (int)V2_P2P_NEARBY
                               ? 1
                               : -1];

static slice text_of(const char *s) { return slice_cstr(s != NULL ? s : ""); }

/* ---- client -> network ------------------------------------------------------------- */

static int ref_of(conv_ref *r, uint64_t id, const char *name, int needed)
{
    memset(r, 0, sizeof *r);
    if (id != 0) {
        r->used = 1;
        r->id = id;
        return 0;
    }
    if (name == NULL || name[0] == '\0')
        return needed ? -1 : 0;
    if (!v2_label_valid(slice_cstr(name)))
        return -1;
    r->used = 1;
    memcpy(r->name, name, strlen(name) + 1u);
    return 0;
}

static int dest_of(const oa_msg *m, v2_dest *d, conv_ref *to)
{
    size_t i;
    memset(d, 0, sizeof *d);
    if (m->dest < 0 || m->dest >= V2_DEST_KIND_COUNT)
        return -1;
    d->kind = (uint8_t)m->dest;
    if (m->dest == OA_TO_PEER) {
        d->session = 1; /* conv_set_refs */
        return ref_of(to, m->to, m->to_name, 1);
    }
    if (m->dest == OA_TO_FREQUENCY) {
        if (m->nfreq < 1 || m->nfreq > V2_MAX_FREQS)
            return -1;
        d->nfreq = (uint8_t)m->nfreq;
        for (i = 0; i < m->nfreq; i++)
            d->freq_khz[i] = m->freq_khz[i];
    }
    return 0;
}

static int args_of(const oa_msg *m, slice *argv, uint8_t *argc, size_t max)
{
    size_t i;
    if (m->argc > max)
        return -1;
    for (i = 0; i < m->argc; i++)
        argv[i] = text_of(m->argv[i]);
    *argc = (uint8_t)m->argc;
    return 0;
}

static void plan_out(const oa_plan *p, v2_plan *out)
{
    const char *from[PLAN_FIELDS];
    slice to[PLAN_FIELDS];
    size_t i;
    memcpy(from, p, sizeof from);
    for (i = 0; i < PLAN_FIELDS; i++)
        to[i] = text_of(from[i]);
    memcpy(out, to, sizeof to);
}

static int small(int32_t v, int32_t max) { return v >= 0 && v <= max; }

int conv_out(const oa_msg *in, v2_msg *o, conv_ref *to, conv_ref *target)
{
    oa_msg copy;
    const oa_msg *m = &copy;
    size_t i;
    /* A caller built with an older header: what it does not have is zero. */
    memset(&copy, 0, sizeof copy);
    memcpy(&copy, in, in->size > 0 && in->size < sizeof copy ? in->size : sizeof copy);
    memset(to, 0, sizeof *to);
    memset(target, 0, sizeof *target);
    switch (m->type) {
    case OA_MSG_TEXT:
        v2_msg_init(o, V2_MSG_TEXT);
        if (dest_of(m, &o->u.text.to, to) != 0)
            return -1;
        o->u.text.text = text_of(m->text);
        break;
    case OA_MSG_QUERY:
    case OA_MSG_REPLY:
        v2_msg_init(o, m->type == OA_MSG_QUERY ? V2_MSG_QUERY : V2_MSG_REPLY);
        if (!small(m->op, V2_Q_KIND_COUNT - 1) || dest_of(m, &o->u.query.to, to) != 0 ||
            ref_of(target, m->target, m->target_name, 0) != 0 ||
            args_of(m, o->u.query.argv, &o->u.query.argc, V2_MAX_ARGS) != 0)
            return -1;
        o->u.query.kind = (uint8_t)m->op;
        if (m->op == OA_Q_OTHER)
            o->u.query.name = text_of(m->name);
        break;
    case OA_MSG_PLANE_REQUEST:
        v2_msg_init(o, V2_MSG_PLANE_INFO_REQUEST);
        if (ref_of(to, m->to, m->to_name, 1) != 0)
            return -1;
        break;
    case OA_MSG_PLANE_INFO:
        v2_msg_init(o, V2_MSG_PLANE_INFO);
        if (ref_of(to, m->to, m->to_name, 1) != 0 || m->argc % 2u != 0 || m->argc > 2u * V2_MAX_PAIRS)
            return -1;
        for (i = 0; i + 1u < m->argc; i += 2) {
            o->u.plane_info.p[i / 2u].key = text_of(m->argv[i]);
            o->u.plane_info.p[i / 2u].value = text_of(m->argv[i + 1u]);
        }
        o->u.plane_info.count = (uint8_t)(m->argc / 2u);
        break;
    case OA_MSG_ATIS:
        v2_msg_init(o, V2_MSG_ATIS);
        if (ref_of(to, m->to, m->to_name, 1) != 0 || !small(m->op, 255))
            return -1;
        o->u.atis.part = (uint8_t)m->op;
        o->u.atis.value = text_of(m->text);
        break;
    case OA_MSG_HANDOFF:
        v2_msg_init(o, V2_MSG_HANDOFF);
        if (ref_of(to, m->to, m->to_name, 1) != 0 || ref_of(target, m->target, m->target_name, 1) != 0 ||
            !small(m->op, 255))
            return -1;
        o->u.handoff.op = (uint8_t)m->op;
        break;
    case OA_MSG_POINTOUT:
        v2_msg_init(o, V2_MSG_POINTOUT);
        if (ref_of(to, m->to, m->to_name, 1) != 0 || ref_of(target, m->target, m->target_name, 1) != 0)
            return -1;
        break;
    case OA_MSG_ATC_DATA:
        v2_msg_init(o, V2_MSG_ATC_DATA);
        if (!small(m->op, 255) || dest_of(m, &o->u.atc_data.to, to) != 0 ||
            ref_of(target, m->target, m->target_name, 0) != 0 ||
            args_of(m, o->u.atc_data.argv, &o->u.atc_data.argc, V2_MAX_ATC_ARGS) != 0)
            return -1;
        o->u.atc_data.op = (uint8_t)m->op;
        o->u.atc_data.flags = (uint8_t)((unsigned)m->flags & V2_ATC_FSD_PC);
        break;
    case OA_MSG_SQUAWK:
        v2_msg_init(o, V2_MSG_SQUAWK_ASSIGN);
        if (ref_of(to, m->to, m->to_name, 1) != 0 || track_squawk_in(m->code, &o->u.squawk.code) != 0)
            return -1;
        o->u.squawk.flags = (uint8_t)((unsigned)m->flags & V2_SQUAWK_FORCE);
        break;
    case OA_MSG_FLIGHT_PLAN:
        v2_msg_init(o, V2_MSG_FLIGHT_PLAN);
        if (m->plan == NULL || (m->op != V2_FP_FILE && m->op != V2_FP_AMEND))
            return -1;
        if (m->op == V2_FP_AMEND && ref_of(target, m->target, m->target_name, 1) != 0)
            return -1;
        o->u.fp.op = (uint8_t)m->op;
        o->u.fp.to.kind = V2_DEST_SERVER;
        plan_out(m->plan, &o->u.fp.plan);
        break;
    case OA_MSG_PLAN_REQUEST:
        v2_msg_init(o, V2_MSG_FLIGHT_PLAN_QUERY);
        if (ref_of(target, m->target, m->target_name, 1) != 0)
            return -1;
        break;
    case OA_MSG_METAR_REQUEST:
        v2_msg_init(o, V2_MSG_METAR_REQUEST);
        o->u.metar_request.station = text_of(m->name);
        break;
    case OA_MSG_KILL:
        v2_msg_init(o, V2_MSG_KILL);
        if (ref_of(target, m->target, m->target_name, 1) != 0)
            return -1;
        o->u.kill.reason = text_of(m->text);
        break;
    case OA_MSG_VOICE_MUTE:
        v2_msg_init(o, V2_MSG_VOICE_MUTE);
        if (ref_of(target, m->target, m->target_name, 1) != 0 || !small(m->code, 65535))
            return -1;
        o->u.voice_mute.minutes = (uint32_t)m->code;
        o->u.voice_mute.reason = text_of(m->text);
        break;
    default: return -1;
    }
    conv_set_refs(o, 1, 1);
    if (!target->used)
        conv_set_refs(o, 1, 0);
    return v2_msg_check(o, NULL) == V2_MSG_OK ? 0 : -1;
}

void conv_set_refs(v2_msg *m, uint64_t to, uint64_t target)
{
    switch (m->type) {
    case V2_MSG_TEXT:
        if (m->u.text.to.kind == V2_DEST_SESSION)
            m->u.text.to.session = to;
        break;
    case V2_MSG_QUERY:
    case V2_MSG_REPLY:
        if (m->u.query.to.kind == V2_DEST_SESSION)
            m->u.query.to.session = to;
        m->u.query.target = target;
        break;
    case V2_MSG_ATC_DATA:
        if (m->u.atc_data.to.kind == V2_DEST_SESSION)
            m->u.atc_data.to.session = to;
        m->u.atc_data.target = target;
        break;
    case V2_MSG_PLANE_INFO_REQUEST: m->u.pir.to = to; break;
    case V2_MSG_PLANE_INFO: m->u.plane_info.to = to; break;
    case V2_MSG_ATIS: m->u.atis.to = to; break;
    case V2_MSG_HANDOFF:
        m->u.handoff.to = to;
        m->u.handoff.target = target;
        break;
    case V2_MSG_POINTOUT:
        m->u.pointout.to = to;
        m->u.pointout.target = target;
        break;
    case V2_MSG_SQUAWK_ASSIGN: m->u.squawk.to = to; break;
    case V2_MSG_FLIGHT_PLAN: m->u.fp.subject = target; break;
    case V2_MSG_FLIGHT_PLAN_QUERY: m->u.fp_query.subject = target; break;
    case V2_MSG_KILL: m->u.kill.target = target; break;
    case V2_MSG_VOICE_MUTE: m->u.voice_mute.session = target; break;
    default: break;
    }
}

/* ---- network -> client ------------------------------------------------------------- */

static const char *keep(conv_in_t *c, const char *p, size_t n)
{
    char *at = c->arena + c->used;
    size_t room = sizeof c->arena - c->used;
    if (room == 0)
        return "";
    if (n >= room) /* cannot happen: a message and its names fit twice over */
        n = room - 1u;
    if (n > 0)
        memcpy(at, p, n);
    at[n] = '\0';
    c->used += n + 1u;
    return at;
}

static const char *keep_s(conv_in_t *c, slice s) { return keep(c, s.p, s.n); }

static void who(conv_in_t *c, const conv_names *n, uint64_t session, uint64_t *id, const char **name)
{
    const char *cs = n->name(n->ud, session); /* may move with the next one */
    *id = n->id(n->ud, session);
    *name = keep(c, cs, strlen(cs));
}

static void dest_in(conv_in_t *c, const conv_names *n, const v2_dest *d)
{
    size_t i;
    c->m.dest = d->kind;
    if (d->kind == V2_DEST_SESSION)
        who(c, n, d->session, &c->m.to, &c->m.to_name);
    if (d->kind == V2_DEST_FREQUENCY) {
        c->m.nfreq = d->nfreq;
        for (i = 0; i < d->nfreq && i < V2_MAX_FREQS; i++)
            c->m.freq_khz[i] = d->freq_khz[i];
    }
}

static void args_in(conv_in_t *c, const slice *argv, size_t argc)
{
    size_t i;
    for (i = 0; i < argc && i < sizeof c->m.argv / sizeof c->m.argv[0]; i++)
        c->m.argv[i] = keep_s(c, argv[i]);
    c->m.argc = (uint32_t)i;
}

/* ERROR.ref_type as the oa_msg_type that was refused, 0 if it is none. */
static int32_t type_of(uint32_t v2_type)
{
    switch (v2_type) {
    case V2_MSG_TEXT: return OA_MSG_TEXT;
    case V2_MSG_QUERY: return OA_MSG_QUERY;
    case V2_MSG_REPLY: return OA_MSG_REPLY;
    case V2_MSG_PLANE_INFO_REQUEST: return OA_MSG_PLANE_REQUEST;
    case V2_MSG_PLANE_INFO: return OA_MSG_PLANE_INFO;
    case V2_MSG_ATIS: return OA_MSG_ATIS;
    case V2_MSG_ATC_CONFIG: return OA_MSG_ATC_CONFIG;
    case V2_MSG_HANDOFF: return OA_MSG_HANDOFF;
    case V2_MSG_POINTOUT: return OA_MSG_POINTOUT;
    case V2_MSG_ATC_DATA: return OA_MSG_ATC_DATA;
    case V2_MSG_SQUAWK_ASSIGN: return OA_MSG_SQUAWK;
    case V2_MSG_FLIGHT_PLAN: return OA_MSG_FLIGHT_PLAN;
    case V2_MSG_FLIGHT_PLAN_QUERY: return OA_MSG_PLAN_REQUEST;
    case V2_MSG_METAR_REQUEST: return OA_MSG_METAR_REQUEST;
    case V2_MSG_KILL: return OA_MSG_KILL;
    case V2_MSG_VOICE_MUTE: return OA_MSG_VOICE_MUTE;
    default: return 0;
    }
}

uint64_t conv_sender(const v2_msg *m)
{
    switch (m->type) {
    case V2_MSG_TEXT: return m->u.text.from;
    case V2_MSG_QUERY:
    case V2_MSG_REPLY: return m->u.query.from;
    case V2_MSG_PLANE_INFO_REQUEST: return m->u.pir.from;
    case V2_MSG_PLANE_INFO: return m->u.plane_info.from;
    case V2_MSG_ATIS: return m->u.atis.from;
    case V2_MSG_ATC_CONFIG: return m->u.atc_config.from;
    case V2_MSG_HANDOFF: return m->u.handoff.from;
    case V2_MSG_POINTOUT: return m->u.pointout.from;
    case V2_MSG_ATC_DATA: return m->u.atc_data.from;
    case V2_MSG_SQUAWK_ASSIGN: return m->u.squawk.from;
    case V2_MSG_FLIGHT_PLAN: return m->u.fp.from;
    default: return 0;
    }
}

int conv_in(conv_in_t *c, const v2_msg *v, const conv_names *n)
{
    oa_msg *m = &c->m;
    size_t i;
    memset(m, 0, sizeof *m);
    c->used = 0;
    m->size = sizeof *m;
    m->from_name = m->to_name = m->target_name = m->name = m->text = "";
    who(c, n, conv_sender(v), &m->from, &m->from_name);
    m->dest = OA_TO_PEER;
    switch (v->type) {
    case V2_MSG_TEXT:
        m->type = OA_MSG_TEXT;
        dest_in(c, n, &v->u.text.to);
        m->text = keep_s(c, v->u.text.text);
        return 1;
    case V2_MSG_SERVER_NOTICE:
        m->type = OA_MSG_NOTICE;
        m->op = v->u.notice.kind;
        m->text = keep_s(c, v->u.notice.text);
        return 1;
    case V2_MSG_ERROR:
        m->type = OA_MSG_ERROR;
        m->code = v->u.error.code;
        m->op = type_of(v->u.error.ref_type);
        m->name = keep_s(c, v->u.error.param);
        m->text = keep_s(c, v->u.error.message);
        if (v->u.error.subject != 0)
            who(c, n, v->u.error.subject, &m->target, &m->target_name);
        return 1;
    case V2_MSG_QUERY:
    case V2_MSG_REPLY:
        m->type = v->type == V2_MSG_QUERY ? OA_MSG_QUERY : OA_MSG_REPLY;
        m->op = v->u.query.kind;
        m->name = keep_s(c, v->u.query.name);
        dest_in(c, n, &v->u.query.to);
        if (v->u.query.target != 0)
            who(c, n, v->u.query.target, &m->target, &m->target_name);
        args_in(c, v->u.query.argv, v->u.query.argc);
        return 1;
    case V2_MSG_PLANE_INFO_REQUEST:
        m->type = OA_MSG_PLANE_REQUEST;
        who(c, n, v->u.pir.to, &m->to, &m->to_name);
        return 1;
    case V2_MSG_PLANE_INFO:
        m->type = OA_MSG_PLANE_INFO;
        who(c, n, v->u.plane_info.to, &m->to, &m->to_name);
        for (i = 0; i < v->u.plane_info.count && i < V2_MAX_PAIRS; i++) {
            m->argv[2u * i] = keep_s(c, v->u.plane_info.p[i].key);
            m->argv[2u * i + 1u] = keep_s(c, v->u.plane_info.p[i].value);
        }
        m->argc = (uint32_t)(2u * i);
        return 1;
    case V2_MSG_ATIS:
        m->type = OA_MSG_ATIS;
        who(c, n, v->u.atis.to, &m->to, &m->to_name);
        m->op = v->u.atis.part;
        m->text = keep_s(c, v->u.atis.value);
        return 1;
    case V2_MSG_ATC_CONFIG:
        m->type = OA_MSG_ATC_CONFIG;
        m->dest = OA_TO_NEARBY;
        m->facility = v->u.atc_config.facility;
        m->range_nm = v->u.atc_config.range_nm;
        m->nfreq = v->u.atc_config.nfreq;
        for (i = 0; i < m->nfreq && i < V2_MAX_FREQS; i++)
            m->freq_khz[i] = v->u.atc_config.freq_khz[i];
        return 1;
    case V2_MSG_HANDOFF:
        m->type = OA_MSG_HANDOFF;
        m->op = v->u.handoff.op;
        who(c, n, v->u.handoff.to, &m->to, &m->to_name);
        who(c, n, v->u.handoff.target, &m->target, &m->target_name);
        return 1;
    case V2_MSG_POINTOUT:
        m->type = OA_MSG_POINTOUT;
        who(c, n, v->u.pointout.to, &m->to, &m->to_name);
        who(c, n, v->u.pointout.target, &m->target, &m->target_name);
        return 1;
    case V2_MSG_ATC_DATA:
        m->type = OA_MSG_ATC_DATA;
        m->op = v->u.atc_data.op;
        m->flags = v->u.atc_data.flags;
        dest_in(c, n, &v->u.atc_data.to);
        if (v->u.atc_data.target != 0)
            who(c, n, v->u.atc_data.target, &m->target, &m->target_name);
        args_in(c, v->u.atc_data.argv, v->u.atc_data.argc);
        return 1;
    case V2_MSG_SQUAWK_ASSIGN:
        m->type = OA_MSG_SQUAWK;
        who(c, n, v->u.squawk.to, &m->to, &m->to_name);
        m->code = track_squawk_out(v->u.squawk.code);
        m->flags = v->u.squawk.flags;
        return 1;
    case V2_MSG_FLIGHT_PLAN: {
        slice from[PLAN_FIELDS];
        const char *to[PLAN_FIELDS];
        m->type = OA_MSG_FLIGHT_PLAN;
        m->op = v->u.fp.op;
        m->revision = v->u.fp.revision;
        dest_in(c, n, &v->u.fp.to);
        who(c, n, v->u.fp.subject, &m->target, &m->target_name);
        memcpy(from, &v->u.fp.plan, sizeof from);
        for (i = 0; i < PLAN_FIELDS; i++)
            to[i] = keep_s(c, from[i]);
        memcpy(&c->plan, to, sizeof to);
        m->plan = &c->plan;
        return 1;
    }
    case V2_MSG_METAR:
        m->type = OA_MSG_METAR;
        m->name = keep_s(c, v->u.metar.station);
        m->text = keep_s(c, v->u.metar.text);
        return 1;
    default: return 0;
    }
}

/* ---- text and copies ----------------------------------------------------------------- */

void conv_clean(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src), i = 0, o = 0;
    while (i < n) {
        unsigned char ch = (unsigned char)src[i];
        size_t k = ch < 0x80u ? 1u : ch < 0xe0u ? 2u : ch < 0xf0u ? 3u : 4u;
        if (ch < 0x20u || ch == 0x7fu) {
            i++;
            continue;
        }
        if (i + k > n || !v2_text_valid(slice_make(src + i, k))) {
            if (o + 1u >= cap)
                break;
            dst[o++] = '?';
            i++;
            continue;
        }
        if (o + k >= cap)
            break;
        memcpy(dst + o, src + i, k);
        o += k;
        i += k;
    }
    dst[o] = '\0';
}

typedef struct {
    oa_msg m;
    oa_plan plan;
} msg_block;

static const char *put_str(char **at, const char *s)
{
    size_t n = strlen(s) + 1u;
    char *p = *at;
    memcpy(p, s, n);
    *at += n;
    return p;
}

oa_msg *conv_dup(const oa_msg *m, size_t *bytes)
{
    const char *s[5], *pf[PLAN_FIELDS];
    size_t i, n = sizeof(msg_block), argc = m->argc;
    msg_block *b;
    char *at;
    s[0] = m->from_name;
    s[1] = m->to_name;
    s[2] = m->target_name;
    s[3] = m->name;
    s[4] = m->text;
    if (argc > sizeof m->argv / sizeof m->argv[0])
        argc = sizeof m->argv / sizeof m->argv[0];
    for (i = 0; i < 5; i++)
        n += (s[i] ? strlen(s[i]) : 0u) + 1u;
    for (i = 0; i < argc; i++)
        n += (m->argv[i] ? strlen(m->argv[i]) : 0u) + 1u;
    if (m->plan != NULL) {
        memcpy(pf, m->plan, sizeof pf);
        for (i = 0; i < PLAN_FIELDS; i++)
            n += (pf[i] ? strlen(pf[i]) : 0u) + 1u;
    }
    b = malloc(n);
    if (b == NULL)
        return NULL;
    *bytes = n;
    b->m = *m;
    b->m.size = sizeof b->m;
    memset(&b->plan, 0, sizeof b->plan);
    at = (char *)b + sizeof *b;
    for (i = 0; i < 5; i++)
        s[i] = put_str(&at, s[i] ? s[i] : "");
    b->m.from_name = s[0];
    b->m.to_name = s[1];
    b->m.target_name = s[2];
    b->m.name = s[3];
    b->m.text = s[4];
    b->m.argc = (uint32_t)argc;
    for (i = 0; i < argc; i++)
        b->m.argv[i] = put_str(&at, m->argv[i] ? m->argv[i] : "");
    if (m->plan != NULL) {
        for (i = 0; i < PLAN_FIELDS; i++)
            pf[i] = put_str(&at, pf[i] ? pf[i] : "");
        memcpy(&b->plan, pf, sizeof pf);
        b->m.plan = &b->plan;
    }
    return &b->m;
}
