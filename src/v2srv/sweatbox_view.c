/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox (sweatbox.h): what people get from it. Operators' clients are
 * told what changed (records of v2/sweatbox.h) and get files, only as fast as
 * their connection takes them: each thing has the number of its last change,
 * a client the number it was told up to, so a slow one skips what is out of date.
 * Everyone else is spoken to in text, on a frequency or in private. */
#include "v2srv/sweatbox.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "proto/fsd.h"
#include "text/server.h"

/* ---- text to people --------------------------------------------------------------- */

/* A text as a plaintext client's line, to one of them. */
static void tell_fsd(sbox *b, uint64_t to, const v2_msg *m)
{
    v2srv *v = b->v;
    v2_fsdmap map;
    v2_resolver r;
    size_t n;
    if (v->fsd == NULL || v->all == NULL)
        return;
    v2s_resolver(v->all, &r); /* any session will do: names come from FSD */
    v2_fsdmap_init(&map, &r, &v->vb);
    buf_reset(&v->lb);
    if (v2_fsd_from_v2(&map, m, &v->lb) != 1 || v->lb.err)
        return;
    for (n = v->lb.len; n > 0 && (v->lb.p[n - 1u] == '\n' || v->lb.p[n - 1u] == '\r'); n--) {
    }
    if (n > 0 && memchr(v->lb.p, '\n', n) == NULL)
        (void)fsd_tell(v->fsd, to, slice_make(v->lb.p, n));
}

static void text_msg(v2_msg *m, uint64_t from, uint64_t to, uint32_t khz, slice text)
{
    v2_msg_init(m, V2_MSG_TEXT);
    m->u.text.from = from;
    if (khz != 0) {
        m->u.text.to.kind = V2_DEST_FREQUENCY;
        m->u.text.to.nfreq = 1;
        m->u.text.to.freq_khz[0] = khz;
    } else {
        m->u.text.to.kind = V2_DEST_SESSION;
        m->u.text.to.session = to;
    }
    m->u.text.text = text;
}

/* One line to one client: on a frequency (khz) or in private (0). */
static void line_to(sbox *b, v2s_sess *from, uint64_t to, uint32_t khz, slice text)
{
    v2s_sess *t = v2s_find(b->v, to);
    v2_msg m;
    if (from == NULL || text.n == 0 || !v2_text_valid(text))
        return;
    text_msg(&m, from->id, to, khz, text);
    if (t != NULL)
        (void)v2s_deliver(b->v, to, &m);
    else
        tell_fsd(b, to, &m);
}

/* How much of s goes into one line of a chat window: broken at a blank. */
static size_t chat_cut(const char *s, size_t n)
{
    size_t k;
    if (n <= SB_CHAT_WIDTH)
        return n;
    for (k = SB_CHAT_WIDTH; k > SB_CHAT_WIDTH / 2u && s[k] != ' '; k--) {
    }
    if (s[k] == ' ')
        return k;
    for (k = SB_CHAT_WIDTH; k > 0 && ((unsigned char)s[k] & 0xC0u) == 0x80u; k--) {
    }
    return k;
}

static void lines_to(sbox *b, v2s_sess *from, uint64_t to, uint32_t khz, const char *text)
{
    size_t n = strlen(text);
    while (n > 0) {
        size_t k = chat_cut(text, n);
        line_to(b, from, to, khz, slice_make(text, k));
        text += k;
        n -= k;
        while (n > 0 && *text == ' ') {
            text++;
            n--;
        }
    }
}

void sb_private(sbox *b, v2s_sess *from, uint64_t to, const char *text) { lines_to(b, from, to, 0, text); }

static int tuned(const uint32_t *f, unsigned n, uint32_t khz)
{
    unsigned i;
    for (i = 0; i < n; i++)
        if (sb_channel_khz(f[i]) == khz)
            return 1;
    return 0;
}

/* Languages, a bit for each. */
typedef uint64_t langs;
#define LANG_BIT(l) ((langs)1 << (l))
#define EVERY_LANG (~(langs)0)
typedef char langs_fit[TEXT_LANGS <= 64 ? 1 : -1];

static text_lang fsd_lang(const sbox *b, uint64_t id)
{
    fsd_online o;
    return fsd_find_id(b->v->fsd, id, &o) == 0 ? o.lang : TEXT_ENGLISH;
}

/* Text on a frequency to those of its listeners who read one of `to`; no text: to nobody.
 * Returns what all of them read. */
static langs radio(sbox *b, uint64_t from, uint32_t khz, slice text, uint64_t except, langs to)
{
    v2srv *v = b->v;
    langs all = 0;
    v2s_sess *t;
    v2_msg m;
    size_t i;
    if (from == 0 || (text.n > 0 && !v2_text_valid(text)))
        return 0;
    if (text.n == 0)
        to = 0;
    text_msg(&m, from, 0, khz, text);
    for (t = v->all; t; t = t->all_next)
        if (t->nfreq > 0 && v2s_online(t) && t->id != except && t->id != from && tuned(t->freq_khz, t->nfreq, khz)) {
            all |= LANG_BIT(t->lang);
            if (to & LANG_BIT(t->lang))
                (void)v2s_send(t, &m);
        }
    for (i = 0; i < v->fsdc.cap; i++) {
        const v2s_fsdc *f = v->fsdc.k[i] > 1u ? v->fsdc.v[i] : NULL;
        if (f != NULL && f->id != except && tuned(f->freq_khz, f->nfreq, khz)) {
            text_lang l = fsd_lang(b, f->id);
            all |= LANG_BIT(l);
            if (to & LANG_BIT(l))
                tell_fsd(b, f->id, &m);
        }
    }
    /* A client's position names its frequencies, but not every one names all:
     * who gave a command here listens here. */
    for (i = 0; i < b->ncl; i++) {
        const sb_client *c = b->cl[i];
        const v2s_fsdc *f;
        if (c->radio_khz != khz || c->id == except)
            continue;
        if (c->v2) {
            t = v2s_find(v, c->id);
            if (t == NULL || !v2s_online(t) || tuned(t->freq_khz, t->nfreq, khz))
                continue;
            if (to & LANG_BIT(c->lang))
                (void)v2s_send(t, &m);
        } else {
            if ((f = v2s_idmap_get(&v->fsdc, c->id)) == NULL || tuned(f->freq_khz, f->nfreq, khz))
                continue;
            if (to & LANG_BIT(c->lang))
                tell_fsd(b, c->id, &m);
        }
        all |= LANG_BIT(c->lang);
    }
    return all;
}

void sb_radio(sbox *b, uint64_t from, uint32_t khz, slice text, uint64_t except)
{
    if (text.n > 0)
        (void)radio(b, from, khz, text, except, EVERY_LANG);
}

/* ---- answers and news ---------------------------------------------------------------- */

static void v2_reply(sbox *b, const sb_client *c, uint32_t id, int kind, uint64_t plane, const char *text)
{
    v2s_sess *s = v2s_find(b->v, c->id);
    char line[V2_SBX_LINE_MAX + 1], *q;
    v2_msg m;
    if (s == NULL || !v2s_online(s))
        return;
    v2_msg_init(&m, V2_MSG_SWEATBOX_REPLY);
    m.u.sbx_reply.id = id;
    m.u.sbx_reply.kind = (uint8_t)kind;
    m.u.sbx_reply.aircraft = plane;
    sb_cut(line, sizeof line, slice_cstr(text));
    if (!v2_text_valid(slice_cstr(line))) /* from a file: nothing else has such */
        for (q = line; *q; q++)
            if ((unsigned char)*q < 0x20 || (unsigned char)*q >= 0x7F)
                *q = '?';
    m.u.sbx_reply.text = slice_cstr(line);
    (void)v2s_send(s, &m);
}

void sb_reply(sbox *b, sb_client *c, const sb_ask *a, int kind, uint64_t plane, const char *text)
{
    v2s_sess *from = b->desk;
    sb_plane *p;
    if (a->way == SB_WAY_V2) {
        v2_reply(b, c, a->id, kind, plane, text);
        return;
    }
    if (*text == '\0')
        return; /* done without a word */
    if (c->q != NULL && a == &c->q->ask)
        c->q->said = 1;
    /* The aircraft itself answers, as long as it is there. */
    if ((p = a->own ? NULL : sb_plane_find(b, plane != 0 ? plane : a->plane)) != NULL)
        from = p->s;
    if (a->way == SB_WAY_RADIO && p != NULL && !a->own) { /* on the air */
        size_t n = strlen(text);
        while (n > 0) {
            size_t k = chat_cut(text, n);
            sb_radio(b, from->id, a->khz, slice_make(text, k), 0);
            text += k;
            n -= k;
            while (n > 0 && *text == ' ') {
                text++;
                n--;
            }
        }
        return;
    }
    lines_to(b, from, c->id, a->way == SB_WAY_RADIO ? a->khz : 0, text);
}

void sb_notice_text(const sb_notice *x, text_lang lang, sb_text *t)
{
    const char *who = x->who != NULL ? x->who : "";
    sbt_init(t);
    switch (x->what) {
    case SB_N_SAID_OF: sbt_cat(t, x->callsign, ": ", x->text, (const char *)NULL); break;
    case SB_N_FREQUENCY: sbt_put(t, "%s", TL(lang, server_sweatbox_notice_which_frequency)); break;
    case SB_N_ALIKE:
        if (*who == '\0')
            sbt_put(t, TNL(lang, server_sweatbox_notice_alike, x->n), x->n, x->text);
        else
            sbt_put(t, x->some ? TNL(lang, server_sweatbox_notice_alike_some, x->n)
                               : TNL(lang, server_sweatbox_notice_alike_all, x->n), x->n, who, x->text);
        break;
    case SB_N_LEFT_OUT: sbt_put(t, TNL(lang, server_sweatbox_notice_left_out, x->n), x->n); break;
    case SB_N_PAUSED: sbt_put(t, "%s", TL(lang, server_sweatbox_notice_paused_alone)); break;
    case SB_N_UNSAVED: sbt_put(t, "%s", TL(lang, server_sweatbox_notice_unsaved_alone)); break;
    case SB_N_ALONE: sbt_put(t, "%s", TL(lang, server_sweatbox_notice_closed_alone)); break;
    case SB_N_CLOSED: sbt_put(t, TL(lang, server_sweatbox_notice_closed_by), who); break;
    case SB_N_OFF: sbt_put(t, "%s", TL(lang, server_sweatbox_notice_switched_off)); break;
    case SB_N_AMENDED:
        if (*who != '\0')
            sbt_put(t, TL(lang, server_sweatbox_notice_amended), who, x->callsign);
        else
            sbt_put(t, TL(lang, server_sweatbox_notice_amended_unknown), x->callsign);
        break;
    case SB_N_SQUAWK:
        if (*who != '\0')
            sbt_put(t, TL(lang, server_sweatbox_notice_squawk), who, x->callsign, x->text);
        else
            sbt_put(t, TL(lang, server_sweatbox_notice_squawk_unknown), x->callsign, x->text);
        break;
    case SB_N_NO_LAYOUT: sbt_put(t, TL(lang, server_sweatbox_notice_no_layout), x->text); break;
    case SB_N_MESSAGE:
        if (*who != '\0')
            sbt_put(t, TL(lang, server_sweatbox_notice_message), who, x->callsign, x->text);
        else
            sbt_put(t, TL(lang, server_sweatbox_notice_message_unknown), x->callsign, x->text);
        break;
    default: sbt_cat(t, x->text, (const char *)NULL); break;
    }
}

/* To those in the session who read one of `to`. */
static void tell(sb_sess *ss, int kind, const sb_plane *p, const char *text, langs to)
{
    sbox *b = ss->b;
    const v2s_sess *from = p != NULL && p->s != NULL ? p->s : b->desk;
    size_t i, n = strlen(text);
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->watch && b->cl[i]->cur == ss->id && b->cl[i]->id != b->hush && to & LANG_BIT(b->cl[i]->lang))
            v2_reply(b, b->cl[i], 0, kind, p != NULL && p->s != NULL ? p->s->id : 0, text);
    while (n > 0) {
        size_t k = chat_cut(text, n);
        (void)radio(b, from != NULL ? from->id : 0, ss->khz, slice_make(text, k), b->hush, to);
        text += k;
        n -= k;
        while (n > 0 && *text == ' ') {
            text++;
            n--;
        }
    }
}

void sb_tell(sb_sess *ss, int kind, sb_plane *p, const sb_notice *x)
{
    sbox *b = ss->b;
    const v2s_sess *from = p != NULL && p->s != NULL ? p->s : b->desk;
    sb_text t;
    langs to;
    size_t i;
    text_lang l;
    if (x->what == SB_N_SAID || x->what == SB_N_SAID_OF) { /* the same for everyone */
        sb_notice_text(x, TEXT_ENGLISH, &t);
        tell(ss, kind, p, t.s, EVERY_LANG);
        return;
    }
    to = radio(b, from != NULL ? from->id : 0, ss->khz, slice_make("", 0), b->hush, 0);
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->watch && b->cl[i]->cur == ss->id && b->cl[i]->id != b->hush)
            to |= LANG_BIT(b->cl[i]->lang);
    for (l = 0; l < TEXT_LANGS; l++)
        if (to & LANG_BIT(l)) {
            sb_notice_text(x, l, &t);
            tell(ss, kind, p, t.s, LANG_BIT(l));
        }
}

void sb_echo(sb_sess *ss, const sb_client *by, const char *line)
{
    sbox *b = ss->b;
    sb_text t;
    size_t i;
    sbt_init(&t);
    sbt_cat(&t, by->label, ": ", line, (const char *)NULL);
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i] != by && b->cl[i]->watch && b->cl[i]->cur == ss->id)
            v2_reply(b, b->cl[i], 0, V2_SBX_R_COMMAND, 0, t.s);
}

/* ---- records -------------------------------------------------------------------------- */

sb_tomb *sb_gone(sb_tombs *g, uint64_t seq, uint8_t kind, uint64_t id, uint8_t fkind, const char *name)
{
    sb_tomb *t = &g->t[g->n++ % SB_TOMBS];
    memset(t, 0, sizeof *t);
    t->seq = seq;
    t->kind = kind;
    t->id = id;
    t->fkind = fkind;
    v2s_strcpy(t->name, sizeof t->name, name);
    return t;
}

/* Some that a client told up to seen should hear of are not there any more. */
static int tombs_lost(const sb_tombs *g, uint64_t seen)
{
    return g->n > SB_TOMBS && g->t[g->n % SB_TOMBS].seq > seen;
}

static int32_t minutes_since(int64_t at, int64_t now) { return at == 0 ? -1 : now < at ? 0 : (int32_t)((now - at) / 60); }

int sb_wind_at(const sbx_sim *sim, const char *icao, int64_t now, sbx_wind_view *v, char wind[24], uint8_t *from, int32_t *report_min,
               v2_sbx_wind aloft[V2_SBX_WINDS])
{
    size_t i;
    sbx_sim_wind_text(sim, icao, wind, 24);
    sbx_sim_wind_view(sim, icao, v);
    *from = v->ground == SBX_BLOW_HAND ? V2_SBX_WIND_BY_HAND : v->ground == SBX_BLOW_REPORT ? V2_SBX_WIND_REPORT : v->ground ? V2_SBX_WIND_ESTIMATE : 0;
    *report_min = minutes_since(v->report, now);
    for (i = 0; i < v->nrow && i < V2_SBX_WINDS; i++) {
        aloft[i].ft = (uint32_t)v->row[i].ft;
        aloft[i].dir = (uint32_t)v->row[i].dir;
        aloft[i].kt = (uint32_t)v->row[i].kt;
        aloft[i].hand = v->row[i].hand != 0;
    }
    return (int)i;
}

static void put_wind(const sbx_sim *sim, int64_t now, v2_sbx_session *r)
{
    sbx_wind_view v;
    r->nwind = (uint32_t)sb_wind_at(sim, "", now, &v, r->wind, &r->wind_from, &r->report_min, r->aloft);
    r->wind_base = v.real ? V2_SBX_WIND_REAL : V2_SBX_WIND_NONE;
    r->wind_lack = (uint8_t)v.lack;
    r->forecast_min = minutes_since(v.made, now);
}

/* The airports that somebody works, the first one first; nothing when that is all. */
static void put_worked(const sbx_sim *sim, char out[V2_SBX_AIRPORTS_MAX])
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    size_t n = sbx_sim_places(sim, at), i, others = 0;
    sb_text t;
    int first;
    sbt_init(&t);
    for (first = 1; first >= 0; first--)
        for (i = 0; i < n; i++)
            if (at[i].worked && at[i].primary == first && at[i].icao[0] != '\0') {
                sbt_cat(&t, t.n > 0 ? " " : "", at[i].icao, (const char *)NULL);
                others += !first;
            }
    if (others > 0)
        v2s_strcpy(out, V2_SBX_AIRPORTS_MAX, t.s);
}

void sb_session_record(const sbox *b, const sb_sess *ss, v2_sbx_session *r)
{
    const sbx_apt *apt = sbx_sim_airport(ss->sim);
    sbx_sim_state st;
    int next = 0;
    size_t i, k = 0;
    memset(r, 0, sizeof *r); /* compared as bytes */
    sbx_sim_get_state(ss->sim, &st);
    r->id = ss->id;
    v2s_strcpy(r->name, sizeof r->name, ss->name);
    if (apt != NULL)
        v2s_strcpy(r->icao, sizeof r->icao, apt->icao);
    v2s_strcpy(r->airport, sizeof r->airport, ss->airport);
    put_worked(ss->sim, r->airports);
    v2s_strcpy(r->owner, sizeof r->owner, ss->owner);
    r->owner_cid = ss->owner_cid > 0 ? (uint32_t)ss->owner_cid : 0;
    r->paused = st.paused != 0 && ss->skip_steps == 0;
    r->delete_parked = st.delete_parked != 0;
    r->spacing = st.spacing != 0;
    r->reports = st.reports != 0;
    r->taxi_kt = (uint32_t)st.taxi_kt;
    r->elapsed_s = st.elapsed_ms / 1000u;
    r->arrivals = st.arrivals;
    r->departures = st.departures;
    r->aircraft = (uint32_t)sbx_sim_count(ss->sim);
    r->waiting = (uint32_t)sbx_sim_waiting(ss->sim, &next);
    r->next_s = next > 0 ? (uint32_t)next : 0;
    r->freq_khz = ss->khz;
    put_wind(ss->sim, v2s_unix_ms(b->v) / 1000, r);
    r->rewind_s = r->elapsed_s < SBX_REWIND_S ? r->elapsed_s : SBX_REWIND_S;
    if (ss->nav != NULL) {
        v2s_strcpy(r->navdata, sizeof r->navdata, ss->navdata);
        v2s_strcpy(r->nav_cycle, sizeof r->nav_cycle, ss->nav->about.cycle);
        v2s_strcpy(r->nav_to, sizeof r->nav_to, ss->nav->about.to);
        r->nav_private = !ss->nav_shared; /* for all but its owner */
    }
    for (i = 0; i < b->ncl; i++) {
        size_t n = strlen(b->cl[i]->label);
        if (b->cl[i]->cur != ss->id || k + n + 2u > sizeof r->operators)
            continue;
        if (k > 0)
            r->operators[k++] = ' ';
        memcpy(r->operators + k, b->cl[i]->label, n);
        k += n;
    }
}

typedef struct {
    sbox *b;
    v2s_sess *s;
    size_t room;             /* bytes of the stream still to fill */
    int full;                /* no more this time */
} writer;

static void flush_body(writer *w)
{
    v2_msg m;
    if (w->b->body.len == 0)
        return;
    v2_msg_init(&m, V2_MSG_SWEATBOX_STATE);
    m.u.sbx_state.body = slice_make(w->b->body.p, w->b->body.len);
    if (v2s_send(w->s, &m) != 0)
        w->full = 1;
    w->room = w->b->body.len < w->room ? w->room - w->b->body.len : 0;
    if (w->room == 0)
        w->full = 1;
    buf_reset(&w->b->body);
}

/* 1 if it went into a body. */
static int put(writer *w, const v2_sbx_record *r)
{
    if (w->full)
        return 0;
    if (v2_sbx_put(&w->b->body, r) == 0)
        return 1;
    flush_body(w);
    return !w->full && v2_sbx_put(&w->b->body, r) == 0;
}

typedef struct {
    uint64_t seq;
    uint8_t what;            /* 1 session, 2 file, 3 aircraft, 4 gone, 5 an aircraft's route, 6 its flight plan, 7 the line of that */
    const void *p;
} item;

static int by_seq(const void *a, const void *b)
{
    const item *x = a, *y = b;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* What may a client know of a file? Navigation data is its owner's alone, unless they share it: administrators hear only
 * that it is there. And a client that did not ask for such files would take one for a saved session. */
enum { SEES_NOTHING, SEES_CLOSED, SEES_ALL };
static int sees(const sb_client *c, int kind, int cid, int closed)
{
    if (kind != V2_SBX_F_NAVDATA)
        return SEES_ALL;
    if (!c->nav_files)
        return SEES_NOTHING;
    return !closed || (cid > 0 && cid == c->cid) ? SEES_ALL : c->max_rating >= SB_ADMIN ? SEES_CLOSED : SEES_NOTHING;
}

static size_t add_tombs(item *it, size_t n, const sb_tombs *g, uint64_t seen, const sb_client *c)
{
    size_t i;
    for (i = 0; i < SB_TOMBS && i < g->n; i++)
        if (g->t[i].seq > seen && sees(c, g->t[i].fkind, g->t[i].cid, g->t[i].closed) != SEES_NOTHING) {
            it[n].seq = g->t[i].seq;
            it[n].what = 4;
            it[n++].p = &g->t[i];
        }
    return n;
}

static void to_record(sbox *b, const sb_client *c, const item *it, v2_sbx_record *r)
{
    memset(r, 0, sizeof *r);
    switch (it->what) {
    case 1: {
        const sb_sess *ss = it->p;
        r->kind = V2_SBX_K_SESSION;
        r->u.session = ss->rec;
        r->u.session.mine = (uint8_t)sb_may_steer(b, c, ss);
        if (!c->airports)
            memset(r->u.session.airports, 0, sizeof r->u.session.airports);
        if (sb_nav_open(ss, c->cid)) {
            r->u.session.nav_private = 0;
        } else if (ss->nav != NULL) { /* another account's: what it is called is for that one only, and the rest for who is in the session */
            memset(r->u.session.navdata, 0, sizeof r->u.session.navdata);
            if (c->cur != ss->id) {
                memset(r->u.session.nav_cycle, 0, sizeof r->u.session.nav_cycle);
                memset(r->u.session.nav_to, 0, sizeof r->u.session.nav_to);
                r->u.session.nav_private = 0;
            }
        }
        break;
    }
    case 2: {
        const sb_file *f = it->p;
        r->kind = V2_SBX_K_FILE;
        r->u.file.kind = f->kind;
        v2s_strcpy(r->u.file.name, sizeof r->u.file.name, f->name);
        v2s_strcpy(r->u.file.owner, sizeof r->u.file.owner, f->owner);
        r->u.file.owner_cid = f->cid > 0 ? (uint32_t)f->cid : 0;
        r->u.file.mine = (uint8_t)sb_lib_mine(c, f);
        r->u.file.size = f->size;
        if (sees(c, f->kind, f->cid, !f->shared) == SEES_CLOSED) {
            r->u.file.closed = 1;
            break;
        }
        v2s_strcpy(r->u.file.icao, sizeof r->u.file.icao, f->icao);
        r->u.file.aircraft = f->aircraft;
        r->u.file.changed = f->changed > 0 ? (uint64_t)f->changed : 0;
        v2s_strcpy(r->u.file.cycle, sizeof r->u.file.cycle, f->cycle);
        v2s_strcpy(r->u.file.from, sizeof r->u.file.from, f->from);
        v2s_strcpy(r->u.file.to, sizeof r->u.file.to, f->to);
        r->u.file.shared = f->shared;
        v2s_strcpy(r->u.file.source, sizeof r->u.file.source, f->source);
        break;
    }
    case 3:
        r->kind = V2_SBX_K_AIRCRAFT;
        r->u.ac = ((const sb_plane *)it->p)->rec;
        if (!c->airports) /* it knows one airport, and shows the others' aircraft where they are */
            memset(r->u.ac.at, 0, sizeof r->u.ac.at);
        break;
    case 5:
        r->kind = V2_SBX_K_ROUTE;
        r->u.route = *((const sb_plane *)it->p)->route;
        break;
    case 6:
        r->kind = V2_SBX_K_FMS;
        r->u.fms = *((const sb_plane *)it->p)->fms;
        break;
    case 7:
        r->kind = V2_SBX_K_FMS_LINE;
        r->u.line = *((const sb_plane *)it->p)->line;
        break;
    default: {
        const sb_tomb *t = it->p;
        r->kind = t->kind;
        if (t->kind == V2_SBX_K_SESSION_GONE) {
            r->u.id = (uint32_t)t->id;
        } else if (t->kind == V2_SBX_K_GONE) {
            r->u.gone = t->id;
        } else {
            r->u.file.kind = t->fkind;
            v2s_strcpy(r->u.file.name, sizeof r->u.file.name, t->name);
            r->u.file.owner_cid = t->cid > 0 ? (uint32_t)t->cid : 0;
        }
        break;
    }
    }
}

/* In the order of their changes; *seen follows. 1 if all went out. */
static int put_items(writer *w, const sb_client *c, item *it, size_t n, uint64_t *seen, uint64_t upto)
{
    v2_sbx_record r;
    size_t i;
    qsort(it, n, sizeof *it, by_seq);
    for (i = 0; i < n; i++) {
        to_record(w->b, c, &it[i], &r);
        if (!put(w, &r))
            return 0;
        *seen = it[i].seq;
    }
    *seen = upto;
    return 1;
}

static int put_global(writer *w, sb_client *c)
{
    sbox *b = w->b;
    sb_sess *ss;
    size_t i, n = 0;
    item *it;
    int all;
    if (c->seen == b->seq)
        return 1;
    it = malloc((b->nss + SB_ALL_SLOTS + SB_TOMBS) * sizeof *it);
    if (it == NULL)
        return 0;
    n = add_tombs(it, n, &b->gone, c->seen, c);
    for (ss = b->ss; ss; ss = ss->next)
        if (ss->chg > c->seen) {
            it[n].seq = ss->chg;
            it[n].what = 1;
            it[n++].p = ss;
        }
    for (i = 0; i < SB_ALL_SLOTS; i++)
        if (b->files[i].used == 1 && b->files[i].chg > c->seen &&
            sees(c, b->files[i].kind, b->files[i].cid, !b->files[i].shared) != SEES_NOTHING) {
            it[n].seq = b->files[i].chg;
            it[n].what = 2;
            it[n++].p = &b->files[i];
        }
    all = put_items(w, c, it, n, &c->seen, b->seq);
    free(it);
    return all;
}

static int put_planes(writer *w, sb_client *c, sb_sess *ss)
{
    size_t i, n = 0;
    item *it;
    int all;
    if (c->ac_seen == ss->seq)
        return 1;
    it = malloc((4u * ss->npl + SB_TOMBS) * sizeof *it);
    if (it == NULL)
        return 0;
    if (c->ac_seen > 0)
        n = add_tombs(it, n, &ss->gone, c->ac_seen, c);
    for (i = 0; i < ss->npl; i++) {
        if (ss->pl[i]->s == NULL)
            continue;
        if (ss->pl[i]->chg > c->ac_seen) {
            it[n].seq = ss->pl[i]->chg;
            it[n].what = 3;
            it[n++].p = ss->pl[i];
        }
        if (ss->pl[i]->route_chg > c->ac_seen) {
            it[n].seq = ss->pl[i]->route_chg;
            it[n].what = 5;
            it[n++].p = ss->pl[i];
        }
        if (ss->pl[i]->fms_chg > c->ac_seen) {
            it[n].seq = ss->pl[i]->fms_chg;
            it[n].what = 6;
            it[n++].p = ss->pl[i];
        }
        if (ss->pl[i]->line_chg > c->ac_seen) {
            it[n].seq = ss->pl[i]->line_chg;
            it[n].what = 7;
            it[n++].p = ss->pl[i];
        }
    }
    all = put_items(w, c, it, n, &c->ac_seen, ss->seq);
    free(it);
    return all;
}

/* The airports of its session, and which are not there any more: before aircraft that are at them. 1 if all went out. */
static int put_airports(writer *w, sb_client *c, sb_sess *ss)
{
    v2_sbx_record r;
    size_t i, k;
    int first;
    for (i = 0; i < c->napt;) {
        for (k = 0; k < SB_PLACES && !(ss->apt[k].used && strcmp(ss->apt[k].icao, c->apt[i].icao) == 0); k++) {
        }
        if (k < SB_PLACES) {
            i++;
            continue;
        }
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_AIRPORT_GONE;
        v2s_strcpy(r.u.airport.icao, sizeof r.u.airport.icao, c->apt[i].icao);
        if (!put(w, &r))
            return 0;
        c->apt[i] = c->apt[--c->napt];
    }
    for (first = 1; first >= 0; first--)
        for (k = 0; k < SB_PLACES; k++) {
            const sb_place *p = &ss->apt[k];
            if (!p->used || p->chg == 0 || p->rec.primary != first)
                continue;
            for (i = 0; i < c->napt && strcmp(c->apt[i].icao, p->icao) != 0; i++) {
            }
            if (i < c->napt && c->apt[i].chg == p->chg)
                continue;
            memset(&r, 0, sizeof r);
            r.kind = V2_SBX_K_AIRPORT;
            r.u.airport = p->rec;
            if (!put(w, &r))
                return 0;
            if (i == c->napt) {
                memset(&c->apt[i], 0, sizeof c->apt[i]);
                memcpy(c->apt[i].icao, p->icao, sizeof c->apt[i].icao);
                c->napt++;
            }
            c->apt[i].chg = p->chg;
        }
    return 1;
}

/* ---- files to a client ----------------------------------------------------------------- */

static void out_free(sb_out *o)
{
    sb_blob_drop(o->blob);
    free(o);
}

void sb_view_free(sb_client *c)
{
    while (c->out != NULL) {
        sb_out *o = c->out;
        c->out = o->next;
        out_free(o);
    }
    c->nout = 0;
}

static sb_out *out_add(sb_client *c, uint32_t id, uint8_t op, uint8_t kind, const char *name, sb_blob *blob)
{
    sb_out *o = calloc(1, sizeof *o), **at;
    if (o == NULL) {
        sb_blob_drop(blob);
        return NULL;
    }
    o->id = id;
    o->op = op;
    o->kind = kind;
    v2s_strcpy(o->name, sizeof o->name, name);
    o->blob = blob;
    for (at = &c->out; *at; at = &(*at)->next) {
    }
    *at = o;
    c->nout++;
    return o;
}

void sb_send_file(sbox *b, sb_client *c, uint32_t id, const sb_file *f, sb_blob *blob)
{
    sb_out *o = out_add(c, id, V2_SBX_OP_DATA, f->kind, f->name, blob);
    (void)b;
    if (o != NULL && f->kind == V2_SBX_F_NAVDATA) {
        o->cid = f->cid;
        memcpy(o->digest, f->digest, sizeof o->digest);
    }
}

void sb_send_check(sbox *b, sb_client *c)
{
    sb_out **at = &c->out;
    while (*at != NULL) {
        sb_out *o = *at;
        sb_file f;
        memset(&f, 0, sizeof f);
        v2s_strcpy(f.name, sizeof f.name, o->name);
        memcpy(f.digest, o->digest, sizeof f.digest);
        f.cid = o->cid;
        if (o->op != V2_SBX_OP_DATA || o->kind != V2_SBX_F_NAVDATA || o->cid == c->cid || sb_lib_nav_ok(b, &f, c->cid)) {
            at = &o->next;
            continue;
        }
        v2_reply(b, c, o->id, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_download_unknown));
        *at = o->next;
        c->nout--;
        out_free(o);
    }
}

/* The airport of the session it is in, and its navigation data, each once:
 * LIVE with no bytes says there is none. One still on its way when there is
 * another one ends where it is. */
static void put_live(sb_client *c, uint8_t kind, const char *name, sb_blob *blob, uint32_t gen, uint32_t *told)
{
    sb_out **at = &c->out;
    if (*told == gen)
        return;
    while (*at != NULL) {
        sb_out *o = *at;
        if (o->op == V2_SBX_OP_LIVE && o->kind == kind) {
            *at = o->next;
            c->nout--;
            out_free(o);
        } else {
            at = &o->next;
        }
    }
    *told = gen;
    if (blob != NULL)
        blob->refs++;
    (void)out_add(c, 0, V2_SBX_OP_LIVE, kind, name, blob);
}

/* What it does not know of this airport's layout: the order in which they go. */
static int live_rank(const sb_client *c, const sb_place *p)
{
    return sb_same(p->icao, c->at_apt) || (c->at_apt[0] == '\0' && p->rec.primary) ? 4 : p->rec.primary ? 3 : p->rec.worked ? 2 : 1;
}

/* The layouts of its session, one after the other: that of the airport where it looks first. */
static void put_layouts(sb_client *c, sb_sess *ss)
{
    sb_out **at = &c->out, *o;
    const sb_place *best = NULL;
    size_t i, k, told = 0;
    while (*at != NULL) { /* one on its way of an airport that went, or has another layout by now */
        o = *at;
        for (k = 0; k < SB_PLACES && !(ss->apt[k].used && ss->apt[k].gen == o->gen && strcmp(ss->apt[k].icao, o->name) == 0); k++) {
        }
        if (o->op != V2_SBX_OP_LIVE || o->kind != V2_SBX_F_AIRPORT || k < SB_PLACES) {
            if (o->op == V2_SBX_OP_LIVE && o->kind == V2_SBX_F_AIRPORT)
                return;
            at = &o->next;
            continue;
        }
        *at = o->next;
        c->nout--;
        out_free(o);
    }
    for (i = 0; i < c->napt; i++)
        for (k = 0; k < SB_PLACES; k++) {
            const sb_place *p = &ss->apt[k];
            if (p->used && p->f != NULL && p->rec.gen == p->gen && c->apt[i].gen != p->gen && strcmp(p->icao, c->apt[i].icao) == 0 &&
                (best == NULL || live_rank(c, p) > live_rank(c, best))) {
                best = p;
                told = i;
            }
        }
    if (best == NULL)
        return;
    best->f->file->refs++;
    if ((o = out_add(c, 0, V2_SBX_OP_LIVE, V2_SBX_F_AIRPORT, best->icao, best->f->file)) == NULL)
        return;
    o->gen = best->gen;
    c->apt[told].gen = best->gen;
}

static void put_files(writer *w, sb_client *c)
{
    while (c->out != NULL && !w->full && w->room > 0) {
        sb_out *o = c->out;
        size_t all = o->blob != NULL ? o->blob->n : 0, k = all - o->off;
        v2_msg m;
        if (k > V2_SBX_BODY_MAX)
            k = V2_SBX_BODY_MAX;
        v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
        m.u.sbx_file.id = o->id;
        m.u.sbx_file.op = o->op;
        m.u.sbx_file.kind = o->kind;
        m.u.sbx_file.name = slice_cstr(o->name);
        m.u.sbx_file.total = (uint32_t)all;
        m.u.sbx_file.offset = (uint32_t)o->off;
        m.u.sbx_file.data = slice_make(o->blob != NULL ? o->blob->p + o->off : "", k);
        if (v2s_send(w->s, &m) != 0) {
            w->full = 1;
            return;
        }
        w->room = k + 64u < w->room ? w->room - k - 64u : 0;
        o->off += k;
        if (o->off < all)
            continue;
        if (o->op == V2_SBX_OP_DATA)
            v2_reply(w->b, c, o->id, V2_SBX_R_OK, 0, "");
        c->out = o->next;
        c->nout--;
        out_free(o);
    }
}

void sb_find_reply(sbox *b, sb_client *c, uint32_t id, sb_job *j)
{
    v2s_sess *s = c->v2 ? v2s_find(b->v, c->id) : NULL;
    v2_sbx_record r;
    writer w;
    if (s == NULL || !v2s_online(s))
        return;
    memset(&w, 0, sizeof w);
    w.b = b;
    w.s = s;
    w.room = SB_STREAM_FILL;
    buf_reset(&b->body);
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_FOUND;
    r.u.found.id = id;
    r.u.found.coming = b->source.state == V2_SBX_SOURCE_COMING || (b->source.state == V2_SBX_SOURCE_READY && b->index == NULL);
    r.u.found.nhit = (uint32_t)j->nhit;
    memcpy(r.u.found.hit, j->hit, j->nhit * sizeof j->hit[0]);
    (void)put(&w, &r);
    flush_body(&w);
    v2_reply(b, c, id, V2_SBX_R_OK, 0, "");
}

/* The session they are in, and where in it they work. */
static int put_current(writer *w, sb_client *c)
{
    v2_sbx_record r;
    memset(&r, 0, sizeof r);
    r.kind = V2_SBX_K_CURRENT;
    r.u.current.id = c->cur;
    if (c->airports)
        v2s_strcpy(r.u.current.at, sizeof r.u.current.at, c->at_apt);
    if (!put(w, &r))
        return 0;
    v2s_strcpy(c->at_told, sizeof c->at_told, r.u.current.at);
    return 1;
}

void sb_view(sbox *b, sb_client *c)
{
    v2s_sess *s = c->v2 ? v2s_find(b->v, c->id) : NULL;
    sb_sess *ss;
    v2_sbx_record r;
    size_t pending;
    writer w;
    if (s == NULL || !v2s_online(s))
        return;
    pending = tp_conn_stream_pending(s->conn);
    if (pending >= SB_STREAM_FILL)
        return;
    memset(&w, 0, sizeof w);
    w.b = b;
    w.s = s;
    w.room = SB_STREAM_FILL - pending;
    buf_reset(&b->body);
    if (!c->watch)
        goto files;
    if (tombs_lost(&b->gone, c->seen) && c->seen > 0)
        c->full = 1;
    if (c->full) { /* from the beginning: SERVER makes the client forget what it had */
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_SERVER;
        r.u.server.enabled = b->on;
        r.u.server.forced = b->v->cfg.sweatbox != V2SRV_SBX_AUTO;
        r.u.server.may_operate = (uint8_t)sb_may_operate(b, c);
        r.u.server.may_admin = c->max_rating >= SB_ADMIN;
        r.u.server.min_rating = (uint8_t)b->min_rating;
        r.u.server.max_sessions = b->v->cfg.sweatbox_sessions;
        r.u.server.max_aircraft = b->v->cfg.sweatbox_aircraft;
        r.u.server.max_navdata = V2_SBX_NAVDATA_MAX;
        r.u.server.max_airports = c->airports ? SBX_SIM_FIELDS : 0;
        if (!put(&w, &r))
            return;
        c->full = 0;
        c->seen = c->ac_seen = 0;
        c->cur_told = 0;
        c->at_told[0] = '\0';
        c->live_told = c->nav_told = 0;
        c->napt = 0;
        c->source_told = 0;
    }
    if (!sb_may_operate(b, c)) {
        flush_body(&w);
        return;
    }
    if (c->airports && c->source_told != b->source_n) {
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_SOURCE;
        r.u.source = b->source;
        if (!put(&w, &r))
            return;
        c->source_told = b->source_n;
    }
    if (!put_global(&w, c)) {
        flush_body(&w);
        return;
    }
    ss = sb_sess_find(b, c->cur);
    if (c->airports && c->cur_told == c->cur && strcmp(c->at_told, c->at_apt) != 0) {
        if (!put_current(&w, c))
            return;
    }
    if (c->cur_told != c->cur) {
        if (!put_current(&w, c))
            return;
        c->cur_told = c->cur;
        c->ac_seen = 0;
        c->live_told = c->nav_told = 0;
        c->napt = 0;
    }
    if (ss != NULL) {
        if (c->ac_seen > 0 && tombs_lost(&ss->gone, c->ac_seen)) {
            memset(&r, 0, sizeof r);
            r.kind = V2_SBX_K_RESET;
            if (!put(&w, &r))
                return;
            c->ac_seen = 0;
        }
        if (c->airports && !put_airports(&w, c, ss)) {
            flush_body(&w);
            return;
        }
        (void)put_planes(&w, c, ss);
        if (c->airports) {
            put_layouts(c, ss);
        } else {
            const sb_place *p = sb_apt_at(ss, "");
            put_live(c, V2_SBX_F_AIRPORT, ss->airport, p != NULL && p->f != NULL ? p->f->file : NULL, p != NULL ? p->gen + 1u : 1u, &c->live_told);
        }
        if (c->nav_live) { /* the same to its owner whether it is shared or not, to others nothing any more when it is not */
            int open = sb_nav_open(ss, c->cid);
            put_live(c, V2_SBX_F_NAVDATA, open ? ss->navdata : "", open ? ss->nav->file : NULL, 2u * ss->nav_gen + 1u + (unsigned)open,
                     &c->nav_told);
        }
    }
    flush_body(&w);
files:
    put_files(&w, c);
}

/* ---- files from a client ---------------------------------------------------------------- */

void sb_upload_drop(sbox *b, sb_client *c)
{
    if (c->up.p == NULL)
        return;
    b->up_bytes -= c->up.total;
    free(c->up.p);
    memset(&c->up, 0, sizeof c->up);
}

void sb_uploads_expire(sbox *b)
{
    size_t i;
    for (i = 0; i < b->ncl; i++) {
        sb_client *c = b->cl[i];
        if (c->up.p != NULL && v2_time_diff(b->v->now_ms, c->up.t) >= SB_UPLOAD_MS) {
            uint32_t id = c->up.id;
            sb_upload_drop(b, c);
            c->up_dead = id;
            v2_reply(b, c, id, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_upload_incomplete));
        }
    }
}

static void refuse_upload(sbox *b, sb_client *c, uint32_t id, const char *why)
{
    if (c->up.p != NULL && c->up.id == id)
        sb_upload_drop(b, c);
    if (id != 0)
        c->up_dead = id;
    b->st.uploads_refused++;
    v2_reply(b, c, id, V2_SBX_R_ERROR, 0, why);
}

int sb_piece_take(sbox *b, sb_client *c)
{
    long long now = v2s_wall_ms(b->v);
    c->piece_tokens += (double)(now - c->piece_t) * SB_PIECES_PER_S / 1000.0;
    c->piece_t = now;
    if (c->piece_tokens > SB_PIECES_PER_S)
        c->piece_tokens = SB_PIECES_PER_S;
    if (c->piece_tokens < 1.0)
        return 0;
    c->piece_tokens -= 1.0;
    c->piece_paid = 1;
    return 1;
}

static void on_put(sbox *b, sb_client *c, const v2_sweatbox_file *f)
{
    char name[V2_SBX_FILENAME_MAX + 1];
    text_lang lang = c->lang;
    int paid = c->piece_paid || sb_piece_take(b, c);
    c->piece_paid = 0;
    if (f->id == 0) { /* lines that answer nothing have this number: nobody could be told what came of it */
        if (paid && f->offset == 0)
            refuse_upload(b, c, 0, TL(lang, server_sweatbox_upload_number));
        return;
    }
    if (!paid) {
        if (f->id != c->up_dead)
            refuse_upload(b, c, f->id, TL(lang, server_sweatbox_upload_pieces));
        return;
    }
    if (f->offset != 0) {
        /* The next piece of the one that is coming; anything else is late,
         * doubled or of one that is over, and changes nothing. */
        if (c->up.p == NULL || f->id != c->up.id || f->offset != c->up.n || f->total != c->up.total)
            return;
    } else {
        if (f->id == c->up_dead || (c->up.p != NULL && f->id == c->up.id && c->up.n > 0))
            return;
        sb_upload_drop(b, c); /* a new one takes the place of one that is not finished */
        if (!sb_may_operate(b, c)) {
            refuse_upload(b, c, f->id, b->on ? TL(lang, server_sweatbox_upload_account) : TL(lang, server_sweatbox_off));
            return;
        }
        if (f->kind != V2_SBX_F_AIRPORT && f->kind != V2_SBX_F_SCENARIO && f->kind != V2_SBX_F_NAVDATA) {
            refuse_upload(b, c, f->id, TL(lang, server_sweatbox_upload_only_these));
            return;
        }
        if (f->total == 0 || f->total > v2_sbx_file_max(f->kind)) {
            refuse_upload(b, c, f->id, f->kind == V2_SBX_F_NAVDATA ? TL(lang, server_sweatbox_upload_size_navdata)
                                                                  : TL(lang, server_sweatbox_upload_size));
            return;
        }
        if (sb_lib_name(f->name, name) != 0) {
            char why[SB_WHY_MAX];
            text_snprintf(why, sizeof why, TL(lang, server_sweatbox_upload_name_bad), V2_SBX_FILENAME_MAX);
            refuse_upload(b, c, f->id, why);
            return;
        }
        if (c->storing) {
            refuse_upload(b, c, f->id, TL(lang, server_sweatbox_upload_one_at_a_time));
            return;
        }
        if (b->up_bytes + f->total > SB_UPLOADS_BYTES || (c->up.p = malloc(f->total)) == NULL) {
            refuse_upload(b, c, f->id, TL(lang, server_sweatbox_upload_server_busy));
            return;
        }
        b->up_bytes += f->total;
        c->up.id = f->id;
        c->up.kind = f->kind;
        c->up.total = f->total;
        c->up.n = 0;
        c->up.t = b->v->now_ms;
        v2s_strcpy(c->up.name, sizeof c->up.name, name);
    }
    if (f->data.n == 0 || f->data.n > c->up.total - c->up.n)
        return;
    memcpy(c->up.p + c->up.n, f->data.p, f->data.n);
    c->up.n += f->data.n;
    c->up.t = b->v->now_ms;
    if (c->up.n == c->up.total) {
        char *p = c->up.p;
        size_t n = c->up.n;
        uint32_t id = c->up.id;
        uint8_t kind = c->up.kind;
        v2s_strcpy(name, sizeof name, c->up.name);
        b->up_bytes -= c->up.total; /* sb_lib_upload counts it until it is stored */
        memset(&c->up, 0, sizeof c->up);
        c->up_dead = id;
        c->storing = 1;
        sb_lib_upload(b, c, id, kind, name, p, n);
    }
}

void sb_on_file(sbox *b, sb_client *c, const v2_sweatbox_file *f)
{
    char name[V2_SBX_FILENAME_MAX + 1], err[SB_WHY_MAX];
    if (f->op == V2_SBX_OP_PUT) {
        on_put(b, c, f);
        return;
    }
    if (f->op != V2_SBX_OP_GET)
        return;
    if (f->id == 0)
        v2_reply(b, c, 0, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_download_number));
    else if (!sb_may_operate(b, c))
        v2_reply(b, c, f->id, V2_SBX_R_ERROR, 0,
                 b->on ? TL(c->lang, server_sweatbox_download_account) : TL(c->lang, server_sweatbox_off));
    else if (sb_lib_name(f->name, name) != 0)
        v2_reply(b, c, f->id, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_download_unknown));
    else if (c->nout + c->gets >= SB_MAX_OUT)
        v2_reply(b, c, f->id, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_download_too_many));
    else if (sb_lib_read(b, c, SB_FOR_GET, f->id, f->kind, name, err, sizeof err) != 0)
        v2_reply(b, c, f->id, V2_SBX_R_ERROR, 0, err);
    else
        c->gets++;
}
