/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS automation as every display shows it. The server works it out
 * for the whole facility (src/v2srv/atcauto.c) and publishes facility
 * records with writer 0, which this file shows:
 *   - conflict alerts: STARS_CA per pair;
 *   - ATPA: STARS_ATPA per trailing track (the track ahead of it in its
 *     approach volume, the in-trail minimum, the cone);
 *   - line numbers: STARS_LINE per flight;
 *   - coasting tracks: STARS_COAST per track whose target left the network,
 *     shown dead-reckoned, then suspended, from network time.
 * A tracked target that leaves stays a moment for its coast record. The
 * system altimeter comes from the primary airport's METAR.
 */
#include "nas/starsint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "atc/starsgeo.h"

#define PASS_US 1000000ull
#define LOST_GRACE_US 3000000ull    /* a lost target's track waits this long for its coast record */
#define METAR_EVERY_US 300000000ull /* the system altimeter is asked for again */

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

/* A coasting track's phases, as the server that wrote it times them. */
static uint32_t list_ms(const nas_coastrec *c) { return c->list_ms ? c->list_ms : NAS_COAST_LIST_MS; }
static uint32_t keep_ms(const nas_coastrec *c) { return c->keep_ms ? c->keep_ms : NAS_COAST_KEEP_MS; }

static int has_sub(const nas_conn *c, const char *category)
{
    size_t i;
    for (i = 0; c != NULL && i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, category) == 0)
            return 1;
    return 0;
}

/* The STARS facility the client displays (-1 none). */
static int shown_sf(nas *e)
{
    const nas_artcc *a = art(e);
    return a != NULL && e->pos != NULL ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
}

/* ---- line numbers -------------------------------------------------------------------------------- */

int ns_line_aid(nas *e, int number, char aid[16])
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    size_t i;
    aid[0] = '\0';
    if (sf < 0 || number < 1 || number > NAS_LINE_MAX)
        return 0;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_linerec l;
        if (r->kind == NAS_FK_STARS_LINE && strcmp(r->fac, a->fac[sf].id) == 0 &&
            nas_read_linerec(slice_make((const char *)r->val, r->len), &l) == 0 && l.number == number) {
            copy_str(aid, 16, r->key);
            return 1;
        }
    }
    return 0;
}

/* ---- coasting tracks ------------------------------------------------------------------------------ */

static int coast_of(const nas_frec *r, nas_coastrec *c)
{
    return r->kind == NAS_FK_STARS_COAST && nas_read_coastrec(slice_make((const char *)r->val, r->len), c) == 0;
}

/* A target in view with this callsign that someone tracks, other than the
 * coasting track's own (id: the one that left, still in view a moment
 * where the news of its leaving is late). */
static int tracked_live(nas *e, const char *aid, const char *id)
{
    v2c_aircraft *a = nas_find_name(e, aid);
    return is_pilot(a) && strcmp(acx(a)->id, id) != 0 && acx(a)->have_track && acx(a)->trk.owner != 0;
}

/* ---- showing coasting tracks ---------------------------------------------------------------------- */

typedef struct {
    nas_stars_track t;
    nas_owner_buf owner;
    nas_coastrec c;
} coast_trk;

/* Is a coast record shown to the client (its facility's, in a phase, no
 * live target in its place)? */
static int coast_shown(nas *e, const nas_frec *r, nas_coastrec *c, int *phase)
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    v2c_aircraft *same;
    if (sf < 0 || strcmp(r->fac, a->fac[sf].id) != 0 || !coast_of(r, c))
        return 0;
    *phase = nas_coast_phase(c->start_ms, nas_net_ms(e), list_ms(c), keep_ms(c));
    if (*phase == 0)
        return 0;
    same = nas_find_id(e, r->key);
    if (is_pilot(same) && same->have_state)
        return 0; /* the target is back under its own track */
    return !tracked_live(e, c->aid, r->key); /* never two tracked tracks for one callsign */
}

static void coast_fill(nas *e, const nas_frec *r, int phase, coast_trk *s)
{
    nas_stars_track *t = &s->t;
    nas_auto_trk at;
    double age, lat, lon;
    int alt;
    uint32_t el = nas_net_ms(e) - s->c.start_ms;
    memset(t, 0, sizeof *t);
    t->id = r->key;
    t->aircraft_id = s->c.aid;
    t->coast = phase == 2 ? NAS_COAST_2 : NAS_COAST_1;
    /* on along the last ground track and speed while it coasts; suspended,
     * it stays where it was then */
    if ((int32_t)el < 0)
        el = 0;
    if (el > list_ms(&s->c))
        el = list_ms(&s->c);
    age = (double)el / 1000.0;
    memset(&at, 0, sizeof at);
    at.lat = s->c.lat;
    at.lon = s->c.lon;
    at.alt_ft = s->c.alt_ft;
    at.gs_kt = (double)s->c.gs_kt;
    at.trk_deg = s->c.trk_deg;
    nas_auto_ahead(&at, age, &lat, &lon, &alt);
    t->lat = lat;
    t->lon = lon;
    if (s->c.has_alt) {
        t->has_alt = 1;
        t->alt = nas_display_alt(s->c.alt_ft, e->stars.altim);
    }
    t->has_gs = 1;
    t->gs = s->c.gs_kt;
    t->has_trk = 1;
    t->trk = s->c.trk_deg;
    t->voice = s->c.voice[0] == 'v' || s->c.voice[0] == 'V'   ? NAS_VOICE_FULL
               : s->c.voice[0] == 'r' || s->c.voice[0] == 'R' ? NAS_VOICE_RECEIVE
               : s->c.voice[0] == 't' || s->c.voice[0] == 'T' ? NAS_VOICE_TEXT
                                                              : NAS_VOICE_UNKNOWN;
    if (s->c.temp_alt > 0) {
        t->has_temp = 1;
        t->temp = s->c.temp_alt;
    }
    t->sp1 = s->c.sp1[0] ? s->c.sp1 : NULL;
    t->sp2 = s->c.sp2[0] ? s->c.sp2 : NULL;
    if (s->c.owner != 0) {
        nas_owner_of(e, s->c.owner, s->c.owner_label, &s->owner);
        t->owner = &s->owner.o;
    }
}

size_t ns_coast_count(nas *e)
{
    size_t i, n = 0;
    for (i = 0; i < nas_frec_count(e); i++) {
        nas_coastrec c;
        int ph;
        n += (size_t)coast_shown(e, nas_frec_at(e, i), &c, &ph);
    }
    return n;
}

void ns_coast_put_tracks(nas *e, buf *b)
{
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        coast_trk s;
        int ph;
        if (!coast_shown(e, r, &s.c, &ph))
            continue;
        coast_fill(e, r, ph, &s);
        nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
    }
}

/* Every coasting track to every StarsTracks subscription (a scan). */
static void coast_push_all(nas *e)
{
    nas_conn *c = e->owner;
    size_t n, i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || !has_sub(c, "StarsTracks") || (n = ns_coast_count(e)) == 0)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "ReceiveStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, (uint32_t)n);
        ns_coast_put_tracks(e, b);
        nas_call_send(c);
    }
}

static void delete_track(nas *e, const char *id)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "DeleteStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        mp_str(b, id);
        nas_call_send(c);
    }
}

static void lost_drop(nas *e, const char *id)
{
    size_t i;
    for (i = 0; i < e->stars.nlost; i++)
        if (strcmp(e->stars.lost[i].id, id) == 0) {
            e->stars.lost[i] = e->stars.lost[--e->stars.nlost];
            return;
        }
}

/* A coasting track changed: shown, or gone (unless its target is back). */
static void coast_push(nas *e, const nas_frec *r, int del)
{
    nas_coastrec c;
    int ph;
    v2c_aircraft *same;
    if (!del && coast_shown(e, r, &c, &ph)) {
        nas_conn *k = e->owner;
        size_t i;
        lost_drop(e, r->key);
        if (!nas_can_call(k) || e->state != NAS_S_ONLINE)
            return;
        for (i = 0; i < k->nsubs; i++) {
            coast_trk s;
            buf *b;
            if (strcmp(k->subs[i].category, "StarsTracks") != 0)
                continue;
            s.c = c;
            coast_fill(e, r, ph, &s);
            b = nas_call(k, "ReceiveStarsTracks", 2);
            nas_topic_put(b, &k->subs[i]);
            mp_array(b, 1);
            nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
            nas_call_send(k);
        }
        return;
    }
    if (shown_sf(e) < 0 || strcmp(r->fac, art(e)->fac[shown_sf(e)].id) != 0)
        return;
    same = nas_find_id(e, r->key);
    if (is_pilot(same) && same->have_state)
        ns_push_one(e, same);
    else
        delete_track(e, r->key);
}

int ns_coast_get(nas *e, const char *id, nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1])
{
    size_t i;
    for (i = 0; id != NULL && id[0] && i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (r->kind == NAS_FK_STARS_COAST && strcmp(r->key, id) == 0 && coast_of(r, c)) {
            copy_str(fac, NAS_FREC_FAC_MAX + 1, r->fac);
            return 1;
        }
    }
    return 0;
}

int ns_coast_by_aid(nas *e, const char *aid, char id[17], nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1])
{
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (coast_of(r, c) && strcmp(c->aid, aid) == 0) {
            copy_str(id, 17, r->key);
            copy_str(fac, NAS_FREC_FAC_MAX + 1, r->fac);
            return 1;
        }
    }
    return 0;
}

/* ---- the display's lost targets ------------------------------------------------------------------- */

int ns_auto_unbind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_coastrec c;
    char fac[NAS_FREC_FAC_MAX + 1];
    int why = e->unbind_why;
    if (!is_pilot(a))
        return 0;
    if (ns_coast_get(e, x->id, &c, fac))
        return 1; /* shown as coasting already (its record says how) */
    /* A tracked target that left: its track stays a moment for the coast
     * record its owner's engine writes. */
    if (x->have_track && x->trk.owner != 0 && x->stars.gen != 0 && x->stars.gen == e->stars.gen &&
        (why == V2_UNBIND_LOGOFF || why == V2_UNBIND_KILLED || why == V2_UNBIND_TIMEOUT) &&
        e->stars.nlost < NAS_STARS_LOST_MAX) {
        nas_stars_lost *l = &e->stars.lost[e->stars.nlost++];
        copy_str(l->id, sizeof l->id, x->id);
        l->until = nas_now(e) + LOST_GRACE_US;
        return 1;
    }
    return 0;
}

static void lost_expire(nas *e, uint64_t now)
{
    size_t i;
    for (i = 0; i < e->stars.nlost;) {
        nas_stars_lost *l = &e->stars.lost[i];
        nas_coastrec c;
        char fac[NAS_FREC_FAC_MAX + 1];
        v2c_aircraft *same;
        if (now < l->until) {
            i++;
            continue;
        }
        same = nas_find_id(e, l->id);
        if (!(is_pilot(same) && same->have_state) && !ns_coast_get(e, l->id, &c, fac))
            delete_track(e, l->id);
        *l = e->stars.lost[--e->stars.nlost];
    }
}

/* ---- what a track shows ------------------------------------------------------------------------- */

static uint16_t code_spcs(uint16_t code)
{
    switch (code) {
    case 07500: return NAS_SPC_HJ;
    case 07600: return NAS_SPC_RF;
    case 07700: return NAS_SPC_EM;
    case 07777: return NAS_SPC_MI;
    case 07400: return NAS_SPC_LL;
    default: return 0;
    }
}

void ns_auto_fill(nas *e, v2c_aircraft *a, nas_stars_track *t, ns_auto_buf *ab)
{
    const nas_artcc *ar = art(e);
    nas_ac *x = acx(a);
    int sf = shown_sf(e), modec = a->m.disc.xpdr_mode != V2_XPDR_STANDBY;
    const nas_frec *r;
    nas_atparec ap;
    size_t k;
    if (modec) {
        t->adsb = 1; /* every aircraft of the network reports its id */
        t->spcs |= code_spcs(a->m.disc.xpdr_code);
    }
    if (t->has_alt && e->c != NULL) {
        v2_pose p;
        if (v2c_pose(e->c, a, nas_now(e), &p) == 0)
            t->alt = nas_display_alt((int)lround((double)p.alt / 30.48), e->stars.altim);
    }
    if (sf < 0 || (r = nas_frec_get(e, ar->fac[sf].id, NAS_FK_STARS_ATPA, x->id)) == NULL ||
        nas_read_atparec(slice_make((const char *)r->val, r->len), &ap) != 0)
        return;
    memset(ab, 0, sizeof *ab);
    copy_str(ab->target, sizeof ab->target, ap.lead);
    t->atpa = ap.status;
    t->atpa_target = ab->target;
    t->atpa_sep = (double)ap.sep10 / 10.0;
    for (k = 0; k < ar->natpa; k++) {
        const nas_atpa_vol *v = &ar->atpa[k];
        size_t j;
        if (v->fac != sf || strcmp(v->id, ap.volume) != 0)
            continue;
        for (j = 0; j < v->ntd; j++) {
            const nas_atpa_tcp *d = &ar->atpatcp[v->td0 + j];
            const nas_tcp *tc = nas_artcc_tcp(ar, d->tcp);
            if (tc == NULL)
                continue;
            if (ab->nalert < NAS_AUTO_TCPS) {
                nas_tcp_text(tc, ab->text[ab->nalert]);
                ab->alert[ab->nalert] = ab->text[ab->nalert];
                ab->nalert++;
            }
            if (d->monitor && ab->nmonitor < NAS_AUTO_TCPS) {
                nas_tcp_text(tc, ab->text[NAS_AUTO_TCPS + ab->nmonitor]);
                ab->monitor[ab->nmonitor] = ab->text[NAS_AUTO_TCPS + ab->nmonitor];
                ab->nmonitor++;
            }
        }
        break;
    }
    t->atpa_alert = ab->alert;
    t->natpa_alert = ab->nalert;
    t->atpa_monitor = ab->monitor;
    t->natpa_monitor = ab->nmonitor;
}

/* ---- topics: line numbers and conflict alerts ------------------------------------------------- */

static void push_lines(nas *e, nas_conn *c, const nas_topic *t)
{
    size_t i, n = 0;
    buf *b;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        n += r->kind == NAS_FK_STARS_LINE && strcmp(r->fac, t->facility) == 0;
    }
    b = nas_call(c, "ReceiveStarsLineNumbers", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_linerec l;
        if (r->kind != NAS_FK_STARS_LINE || strcmp(r->fac, t->facility) != 0)
            continue;
        if (nas_read_linerec(slice_make((const char *)r->val, r->len), &l) != 0)
            l.number = 0; /* unreadable: the count stays right */
        nas_put_stars_line(b, r->key, l.number);
    }
    nas_call_send(c);
}

void nas_stars_push_lines(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    push_lines(e, c, t);
}

static void push_conflicts(nas *e, nas_conn *c, const nas_topic *t)
{
    size_t i, n = 0;
    buf *b;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        n += r->kind == NAS_FK_STARS_CA && strcmp(r->fac, t->facility) == 0;
    }
    b = nas_call(c, "ReceiveStarsShortTermConflicts", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_carec ca;
        if (r->kind != NAS_FK_STARS_CA || strcmp(r->fac, t->facility) != 0)
            continue;
        if (nas_read_carec(slice_make((const char *)r->val, r->len), &ca) != 0)
            memset(&ca, 0, sizeof ca);
        /* acknowledging is the display's own in this client version */
        nas_put_stars_conflict(b, r->key, ca.a, ca.b, 0);
    }
    nas_call_send(c);
}

void nas_stars_push_conflicts(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    push_conflicts(e, c, t);
}

/* One record to the subscriptions of its topic, or its removal. */
static void topic_change(nas *e, const nas_frec *r, int del, const char *category, const char *recv,
                         const char *delete_m)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, category) != 0 || strcmp(c->subs[i].facility, r->fac) != 0)
            continue;
        if (del) {
            b = nas_call(c, delete_m, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            mp_str(b, r->key);
        } else if (r->kind == NAS_FK_STARS_LINE) {
            nas_linerec l;
            if (nas_read_linerec(slice_make((const char *)r->val, r->len), &l) != 0)
                continue;
            b = nas_call(c, recv, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            nas_put_stars_line(b, r->key, l.number);
        } else {
            nas_carec ca;
            if (nas_read_carec(slice_make((const char *)r->val, r->len), &ca) != 0)
                continue;
            b = nas_call(c, recv, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            nas_put_stars_conflict(b, r->key, ca.a, ca.b, 0);
        }
        nas_call_send(c);
    }
}

void ns_auto_frec(nas *e, const nas_frec *r, int del)
{
    switch (r->kind) {
    case NAS_FK_STARS_LINE:
        topic_change(e, r, del, "StarsLineNumbers", "ReceiveStarsLineNumbers", "DeleteStarsLineNumbers");
        break;
    case NAS_FK_STARS_CA:
        topic_change(e, r, del, "StarsShortTermConflicts", "ReceiveStarsShortTermConflicts",
                     "DeleteStarsShortTermConflicts");
        break;
    case NAS_FK_STARS_COAST: coast_push(e, r, del); break;
    case NAS_FK_STARS_ATPA: {
        v2c_aircraft *a = nas_find_id(e, r->key);
        if (is_pilot(a))
            ns_push_one(e, a);
        break;
    }
    default: break;
    }
}

/* ---- the system altimeter --------------------------------------------------------------------- */

static void metar_ask(nas *e, uint64_t now)
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    const char *apt;
    const nas_airport *ap;
    char station[8];
    v2_msg m;
    if (e->stars.next_metar != 0 && now < e->stars.next_metar)
        return;
    e->stars.next_metar = now + METAR_EVERY_US;
    if (sf < 0)
        return;
    apt = nas_artcc_primary_airport(a, sf, NULL);
    ap = apt[0] ? nas_navdata_airport(&e->nav, apt) : NULL;
    copy_str(station, sizeof station, ap != NULL && ap->icao[0] ? ap->icao : apt);
    if (station[0] == '\0')
        return;
    copy_str(e->stars.metar_station, sizeof e->stars.metar_station, station);
    v2_msg_init(&m, V2_MSG_METAR_REQUEST);
    m.u.metar_request.station = slice_cstr(e->stars.metar_station);
    (void)nas_send(e, &m);
}

void ns_auto_metar(nas *e, slice station, const char *text)
{
    int v;
    if (text == NULL || e->stars.metar_station[0] == '\0' || !slice_eq_cstr(station, e->stars.metar_station))
        return;
    if ((v = nas_metar_altimeter(text)) > 0)
        e->stars.altim = v;
}

/* ---- the pass ----------------------------------------------------------------------------------- */

static uint64_t next_due(nas *e)
{
    uint64_t t = e->stars.next_auto;
    size_t i;
    for (i = 0; i < e->stars.nlost; i++)
        if (e->stars.lost[i].until < t)
            t = e->stars.lost[i].until;
    return t;
}

uint64_t ns_auto_poll(nas *e, uint64_t now)
{
    if (e->stars.nlost > 0)
        lost_expire(e, now);
    if (e->stars.next_auto != 0 && now < e->stars.next_auto)
        return next_due(e);
    e->stars.next_auto = now + PASS_US;
    if (e->state != NAS_S_ONLINE || e->c == NULL || e->self == 0 || art(e) == NULL)
        return e->stars.next_auto;
    metar_ask(e, now);
    coast_push_all(e);
    return next_due(e);
}

void ns_auto_reset(nas *e)
{
    e->stars.next_auto = 0;
    e->stars.next_metar = 0;
    e->stars.metar_station[0] = '\0';
    e->stars.altim = -1;
    e->stars.nlost = 0;
}
