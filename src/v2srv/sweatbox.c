/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: the sweatbox (docs/sweatbox.md, sweatbox.h). This file: on and
 * off, who may, training sessions and their time, and their aircraft on the
 * network. Each aircraft is a virtual session (internal.h) with a sender filter
 * like any pilot's client, so v2 and plaintext clients see it move like one. */
#include "v2srv/sweatbox.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "fsd/server.h"
#include "text/server.h"

#define PI 3.14159265358979323846
#define TWO32 4294967296.0
#define KT_CMS 51.4444            /* cm/s in a knot */
#define FPM_CMS 0.508             /* cm/s in a foot a minute */
#define STEP_S ((double)SBX_STEP_MS / 1000.0)
#define MAX_LATE_MS 1000          /* simulated time further behind than this is dropped */
#define DESK_AGAIN_MS 60000u      /* a desk that was kicked comes back */
#define DESK_CALLED_MS 600000u    /* and one an administrator called up stays this long */
#define MIN_RATING 8              /* I1 */
#define SAY_NEAR_NM 60.0          /* a controller this close may be the one a pilot talks to */
#define SPOKEN_WORDS 6u           /* of a text in which a callsign is looked for */

/* ---- a little text ------------------------------------------------------------ */

void sbt_init(sb_text *t)
{
    t->n = 0;
    t->s[0] = '\0';
}

void sbt_cat(sb_text *t, ...)
{
    va_list ap;
    const char *s;
    va_start(ap, t);
    while ((s = va_arg(ap, const char *)) != NULL) {
        size_t n = strlen(s), room = sizeof t->s - 1u - t->n;
        if (n > room)
            for (n = room; n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u; n--) { /* at a character */
            }
        memcpy(t->s + t->n, s, n);
        t->n += n;
        t->s[t->n] = '\0';
    }
    va_end(ap);
}

void sbt_put(sb_text *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sbt_vput(t, fmt, ap);
    va_end(ap);
}

void sbt_vput(sb_text *t, const char *fmt, va_list ap)
{
    char s[sizeof t->s];
    size_t n = sizeof s - 1u;
    int len = text_vsnprintf(s, sizeof s, fmt, ap);
    if (len < 0)
        return;
    if ((size_t)len > n) { /* cut: a character that is not all there goes, too */
        size_t at = n;
        unsigned char c;
        while (at > 0 && ((unsigned char)s[at - 1u] & 0xC0u) == 0x80u)
            at--;
        c = at > 0 ? (unsigned char)s[at - 1u] : 0;
        if (at > 0 && at - 1u + (c < 0xC0u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u) > n)
            s[at - 1u] = '\0';
    }
    sbt_cat(t, s, (const char *)NULL);
}

void sbt_num(sb_text *t, long long v)
{
    char b[24];
    size_t n = 0;
    if (v < 0)
        b[n++] = '-';
    n = v2s_putu(b, sizeof b, n, v < 0 ? (unsigned long long)-v : (unsigned long long)v, 10);
    b[n < sizeof b ? n : sizeof b - 1u] = '\0';
    sbt_cat(t, b, (const char *)NULL);
}

void sbt_khz(sb_text *t, uint32_t khz)
{
    char f[4];
    f[0] = (char)('0' + khz / 100u % 10u);
    f[1] = (char)('0' + khz / 10u % 10u);
    f[2] = (char)('0' + khz % 10u);
    f[3] = '\0';
    sbt_num(t, (long long)(khz / 1000u));
    sbt_cat(t, ".", f, (const char *)NULL);
}

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

int sb_same_n(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (b[i] == '\0' || low(a[i]) != low(b[i]))
            return 0;
    return b[n] == '\0';
}

int sb_same(const char *a, const char *b) { return sb_same_n(a, b, strlen(a)); }

void sb_cut(char *dst, size_t cap, slice s)
{
    size_t n = s.n;
    if (n >= cap)
        for (n = cap - 1u; n > 0 && ((unsigned char)s.p[n] & 0xC0u) == 0x80u; n--) {
        }
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

sb_blob *sb_blob_take(char *p, size_t n)
{
    sb_blob *b = p != NULL ? malloc(sizeof *b) : NULL;
    if (b == NULL) {
        free(p);
        return NULL;
    }
    b->refs = 1;
    b->p = b->own = p;
    b->of = NULL;
    b->n = n;
    return b;
}

void sb_blob_drop(sb_blob *b)
{
    if (b == NULL || --b->refs > 0)
        return;
    free(b->own);
    sbx_field_drop(b->of);
    free(b);
}

/* ---- who may ------------------------------------------------------------------- */

int sb_may_operate(const sbox *b, const sb_client *c)
{
    return b->on && c->cid > 0 && c->max_rating >= b->min_rating;
}

/* Its owner's account, or one that was let in. */
static int cid_in(const sb_sess *ss, int cid)
{
    unsigned i;
    if (ss->owner_cid == cid)
        return 1;
    for (i = 0; i < ss->nallowed; i++)
        if (ss->allowed[i] == cid)
            return 1;
    return 0;
}

int sb_may_steer(const sbox *b, const sb_client *c, const sb_sess *ss)
{
    if (!sb_may_operate(b, c))
        return 0;
    return c->max_rating >= SB_SUPERVISOR || cid_in(ss, c->cid);
}

int sb_may_close(const sb_client *c, const sb_sess *ss)
{
    return c->max_rating >= SB_SUPERVISOR || ss->owner_cid == c->cid;
}

/* ---- clients --------------------------------------------------------------------- */

sb_client *sb_client_find(sbox *b, uint64_t id)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->id == id)
            return b->cl[i];
    return NULL;
}

static void client_free(sbox *b, sb_client *c)
{
    sb_lines_free(c);
    sb_job_free(c->held);
    sb_upload_drop(b, c);
    sb_view_free(c);
    free(c);
}

static void client_remove(sbox *b, size_t i)
{
    sb_client *c = b->cl[i];
    sb_join(b, c, NULL);
    b->cl[i] = b->cl[--b->ncl];
    client_free(b, c);
}

/* Who is it? 1 if online: a real client of either protocol. */
static int identify(sbox *b, uint64_t id, sb_client *c)
{
    v2srv *v = b->v;
    v2s_sess *s = v2s_find(v, id);
    fsd_online o;
    if (s != NULL) {
        if (s->virt != NULL || s->state != VS_ONLINE)
            return 0;
        c->v2 = 1;
        c->cid = s->cid;
        c->max_rating = s->max_rating;
        c->lang = s->lang;
        v2s_strcpy(c->label, sizeof c->label, s->label);
        return 1;
    }
    if (!v2s_is_fsd(v, id) || fsd_find_id(v->fsd, id, &o) != 0)
        return 0;
    c->v2 = 0;
    c->cid = o.cid;
    c->max_rating = o.max_rating;
    c->lang = o.lang;
    v2s_strcpy(c->label, sizeof c->label, o.callsign);
    return 1;
}

static sb_account *account_of(sbox *b, int cid)
{
    sb_account *a;
    size_t i;
    for (i = 0; i < b->nacc; i++)
        if (b->acc[i]->cid == cid)
            return b->acc[i];
    if (b->nacc == b->capacc) {
        size_t cap = b->capacc ? b->capacc * 2u : 16u;
        sb_account **n = realloc(b->acc, cap * sizeof *n);
        if (n == NULL)
            return NULL;
        b->acc = n;
        b->capacc = cap;
    }
    if ((a = calloc(1, sizeof *a)) == NULL)
        return NULL;
    a->cid = cid;
    a->cmd_us = SB_CMD_US_BURST;
    a->cmd_n = SB_CMDS_BURST;
    a->store_bytes = SB_STORE_BURST;
    a->t = v2s_wall_ms(b->v);
    return b->acc[b->nacc++] = a;
}

static double refill(double have, double seconds, double per_s, double most)
{
    have += seconds * per_s;
    return have < most ? have : most;
}

void sb_accounts_refill(sbox *b)
{
    long long now = v2s_wall_ms(b->v);
    size_t i;
    for (i = 0; i < b->nacc; i++) {
        sb_account *a = b->acc[i];
        double s = (double)(now - a->t) / 1000.0;
        a->t = now;
        a->cmd_us = refill(a->cmd_us, s, SB_CMD_US_PER_S, SB_CMD_US_BURST);
        a->cmd_n = refill(a->cmd_n, s, SB_CMDS_PER_S, SB_CMDS_BURST);
        a->store_bytes = refill(a->store_bytes, s, SB_STORE_PER_S, SB_STORE_BURST);
    }
}

/* Accounts nobody is online from, with all they may have: as good as new ones. */
static void accounts_forget(sbox *b)
{
    size_t i, k;
    for (i = b->nacc; i > 0; i--) {
        sb_account *a = b->acc[i - 1u];
        if (a->cmd_us < SB_CMD_US_BURST || a->cmd_n < SB_CMDS_BURST || a->store_bytes < SB_STORE_BURST)
            continue;
        for (k = 0; k < b->ncl && b->cl[k]->acct != a; k++) {
        }
        if (k < b->ncl)
            continue;
        free(a);
        b->acc[i - 1u] = b->acc[--b->nacc];
    }
}

/* The server was started again, or moved: they are where they were. 1 if so. */
static int trainer_back(sbox *b, sb_client *c)
{
    sb_sess *ss;
    sb_trainer t;
    size_t i;
    for (i = 0; i < b->ntrainers && b->trainers[i].id != c->id; i++) {
    }
    if (i == b->ntrainers)
        return 0;
    t = b->trainers[i];
    b->trainers[i] = b->trainers[--b->ntrainers];
    if (t.cur == 0)
        return 1;
    if ((ss = sb_sess_find(b, t.cur)) == NULL || !sb_may_steer(b, c, ss))
        return 0;
    sb_join(b, c, ss);
    sb_works_at(c, ss, t.at);
    c->radio_khz = t.khz;
    return 1;
}

sb_client *sb_client_get(sbox *b, uint64_t id)
{
    sb_client *c = sb_client_find(b, id);
    sb_sess *ss;
    size_t i;
    if (c != NULL)
        return identify(b, id, c) ? c : NULL;
    if ((c = calloc(1, sizeof *c)) == NULL)
        return NULL;
    c->id = id;
    c->piece_tokens = SB_PIECES_PER_S;
    c->piece_t = v2s_wall_ms(b->v);
    c->full = 1;
    if (!identify(b, id, c) || (c->acct = account_of(b, c->cid)) == NULL) {
        free(c);
        return NULL;
    }
    if (b->ncl >= SB_MAX_CLIENTS) {
        /* An operator goes before someone who only looks. */
        for (i = 0; i < b->ncl && sb_may_operate(b, b->cl[i]); i++) {
        }
        if (i == b->ncl || !sb_may_operate(b, c)) {
            free(c);
            return NULL;
        }
        client_remove(b, i);
    }
    if (b->ncl == b->capcl) {
        size_t cap = b->capcl ? b->capcl * 2u : 16u;
        sb_client **n = realloc(b->cl, cap * sizeof *n);
        if (n == NULL) {
            free(c);
            return NULL;
        }
        b->cl = n;
        b->capcl = cap;
    }
    b->cl[b->ncl++] = c;
    if (trainer_back(b, c))
        return c;
    /* Back after a reconnect, or another client of the same person: into the
     * session they are in, or were in last. */
    if (sb_may_operate(b, c)) {
        for (i = 0; i < b->ncl; i++)
            if (b->cl[i] != c && b->cl[i]->cid == c->cid && (ss = sb_sess_find(b, b->cl[i]->cur)) != NULL) {
                sb_join(b, c, ss);
                return c;
            }
        for (ss = b->ss; ss; ss = ss->next)
            for (i = 0; i < sizeof ss->was / sizeof ss->was[0]; i++)
                if (ss->was[i].cid == c->cid && sb_may_steer(b, c, ss)) {
                    sb_join(b, c, ss);
                    return c;
                }
    }
    return c;
}

void v2s_sbx_left(v2srv *v, uint64_t id)
{
    sbox *b = v->sbx;
    size_t i;
    if (b == NULL)
        return;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->id == id) {
            client_remove(b, i);
            return;
        }
}

/* ---- training sessions -------------------------------------------------------------- */

sb_sess *sb_sess_find(sbox *b, uint32_t id)
{
    sb_sess *ss;
    for (ss = b->ss; ss && ss->id != id; ss = ss->next) {
    }
    return ss;
}

size_t sb_room(const sbox *b)
{
    const sb_sess *ss;
    size_t n = 0;
    for (ss = b->ss; ss; ss = ss->next)
        n += sbx_sim_count(ss->sim) + sbx_sim_waiting(ss->sim, NULL);
    return n < b->v->cfg.sweatbox_total ? b->v->cfg.sweatbox_total - n : 0;
}

/* The simulation asks: nobody on the network has this callsign, and there is
 * room for one more. */
static int callsign_free(void *ud, const char *callsign)
{
    const sb_sess *ss = ud;
    const sb_sess *x;
    size_t n = 0;
    if (ss->b == NULL)
        return 1; /* a worker reads it */
    if (sb_same(callsign, SB_DESK_LABEL))
        return 0;
    for (x = ss->b->ss; x; x = x->next)
        n += sbx_sim_count(x->sim);
    if (n >= ss->b->v->cfg.sweatbox_total)
        return 0;
    for (x = ss->b->ss; x; x = x->next)
        if (x != ss && sbx_sim_find(x->sim, callsign) != NULL)
            return 0;
    return !sb_callsign_taken(ss->b, callsign);
}

int sb_callsign_taken(const sbox *b, const char *callsign)
{
    const v2s_sess *s;
    uint64_t id;
    for (s = b->v->all; s; s = s->all_next)
        if (s->state == VS_ONLINE && s->virt == NULL && sb_same(callsign, s->label))
            return 1;
    if (b->v->fsd == NULL || fsd_id_of(b->v->fsd, slice_cstr(callsign), &id) != 0)
        return 0;
    s = v2s_find(b->v, id);
    return s == NULL || s->virt == NULL;
}

/* A frequency controllers work on: none that takes commands, and not 199.998,
 * where those are who have none. */
static int working_khz(const sbox *b, uint32_t khz)
{
    const sb_sess *x;
    if (khz < 118000u || khz / 1000u == 199u)
        return 0;
    for (x = b->ss; x; x = x->next)
        if (x->khz == sb_channel_khz(khz))
            return 0;
    return 1;
}

/* One more controller, here, with this frequency: *khz is the only one so far
 * (0 none), *many: there are several. */
static void one_more(const sbox *b, const sbx_ac *ac, uint32_t slot, const uint32_t *f, unsigned n, uint32_t *khz,
                     int *many)
{
    const v2_motion *m = world_latest(b->v->wd, slot);
    unsigned i;
    sbx_pt at;
    if (m == NULL)
        return;
    at.lat = (double)m->lat * (360.0 / TWO32) - 90.0;
    at.lon = (double)(m->lon >= 0x80000000u ? (double)m->lon - TWO32 : (double)m->lon) * (360.0 / TWO32);
    if (sbx_dist_nm(at, ac->pos) > SAY_NEAR_NM)
        return;
    for (i = 0; i < n && !working_khz(b, f[i]); i++) {
    }
    if (i == n)
        return;
    *many |= *khz != 0 && *khz != f[i];
    *khz = f[i];
}

uint32_t sb_say_khz(sb_sess *ss, const sb_plane *p)
{
    sbox *b = ss->b;
    v2srv *v = b->v;
    const sbx_ac *ac = sbx_sim_get(ss->sim, p->id);
    const v2s_sess *s;
    uint32_t khz = 0;
    int many = 0;
    size_t i;
    if (p->spoken_khz != 0 && working_khz(b, p->spoken_khz))
        return p->spoken_khz;
    if (ac == NULL)
        return 0;
    for (s = v->all; s; s = s->all_next)
        if (s->virt == NULL && s->state == VS_ONLINE && s->role == V2_ROLE_ATC && s->facility > 0 &&
            s->slot != WORLD_NONE)
            one_more(b, ac, s->slot, s->freq_khz, s->nfreq, &khz, &many);
    for (i = 0; i < v->fsdc.cap; i++) {
        const v2s_fsdc *f = v->fsdc.k[i] > 1u ? v->fsdc.v[i] : NULL;
        const world_ent *e = f != NULL ? world_get(v->wd, f->slot) : NULL;
        if (e != NULL && e->info.kind == V2_ROLE_ATC && e->scope.facility > 0)
            one_more(b, ac, f->slot, f->freq_khz, f->nfreq, &khz, &many);
    }
    return many ? 0 : khz;
}

/* A controller says something on a frequency. To an aircraft of the sweatbox,
 * by its callsign? Then its pilot talks there from now on. */
static void spoken_to(sbox *b, uint64_t from, const uint32_t *khz, size_t n, slice text)
{
    const v2s_sess *s = v2s_find(b->v, from);
    const v2s_fsdc *f = s == NULL ? v2s_idmap_get(&b->v->fsdc, from) : NULL;
    const world_ent *e = f != NULL ? world_get(b->v->wd, f->slot) : NULL;
    size_t i, at = 0;
    unsigned words;
    if (!(s != NULL ? s->role == V2_ROLE_ATC : e != NULL && e->info.kind == V2_ROLE_ATC))
        return;
    for (i = 0; i < n && !working_khz(b, khz[i]); i++) {
    }
    if (i == n)
        return;
    for (words = 0; words < SPOKEN_WORDS && at < text.n; words++) { /* "Good morning EIN123, ..." */
        char cs[V2_LABEL_MAX + 1];
        size_t k = 0;
        sb_sess *ss;
        while (at < text.n && strchr(" ,:;.!?", text.p[at]) != NULL && text.p[at] != '\0')
            at++;
        while (at < text.n && strchr(" ,:;.!?", text.p[at]) == NULL) {
            if (k < sizeof cs)
                cs[k++] = text.p[at];
            at++;
        }
        if (k < 2 || k >= sizeof cs)
            continue;
        cs[k] = '\0';
        for (ss = b->ss; ss; ss = ss->next) {
            const sbx_ac *ac = sbx_sim_find(ss->sim, cs);
            sb_plane *p = ac != NULL ? sb_plane_of(ss, ac->id) : NULL;
            if (p != NULL) {
                p->spoken_khz = khz[i];
                return;
            }
        }
    }
}

/* A pilot says something, on khz or (0) where it was spoken to. */
static void on_radio(sb_sess *ss, sb_plane *p, uint32_t khz, const char *text)
{
    v2_msg m;
    if (p == NULL || p->s == NULL)
        return;
    if (khz == 0 && (khz = sb_say_khz(ss, p)) == 0) { /* of `in SECONDS say`: a command alone is refused */
        sb_notice x;
        memset(&x, 0, sizeof x);
        x.what = SB_N_FREQUENCY;
        sb_tell(ss, V2_SBX_R_NOTICE, p, &x);
        return;
    }
    ss->b->said_khz = khz;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = p->s->id;
    m.u.text.to.kind = V2_DEST_FREQUENCY;
    m.u.text.to.nfreq = 1;
    m.u.text.to.freq_khz[0] = khz;
    m.u.text.text = slice_cstr(text);
    if (v2_text_valid(m.u.text.text))
        v2s_virtual_radio(p->s, &m);
}

/* Something nobody asked for, about the simulation's aircraft id (0: none). */
static void notice(sb_sess *ss, int kind, uint32_t id, const sb_notice *x)
{
    sb_plane *p = id != 0 ? sb_plane_of(ss, id) : NULL;
    long long now = v2s_wall_ms(ss->b->v);
    /* Many at once (skip, a large scenario) are not for reading. */
    ss->say_tokens += (double)(now - ss->say_t) * 10.0 / 1000.0;
    ss->say_t = now;
    if (ss->say_tokens > 60.0)
        ss->say_tokens = 60.0;
    if (ss->say_tokens < 1.0) {
        ss->unsaid++;
        return;
    }
    ss->say_tokens -= 1.0;
    sb_tell(ss, kind, p, x);
}

/* The others of a kind, in one line. */
static void kind_tell(sb_sess *ss, sb_kind *k)
{
    sb_text who;
    sb_notice x;
    unsigned i;
    if (k->more > 0) {
        sbt_init(&who);
        for (i = 0; i < SB_KIND_NAMES && k->who[i][0] != '\0'; i++)
            sbt_cat(&who, i == 0 ? "" : ", ", k->who[i], (const char *)NULL);
        memset(&x, 0, sizeof x);
        x.what = SB_N_ALIKE;
        x.n = k->more;
        x.who = who.s;
        x.some = k->more > i;
        x.text = k->text;
        notice(ss, V2_SBX_R_NOTICE, 0, &x);
    }
    memset(k, 0, sizeof *k);
}

/* Once a second: a kind of which no more comes, or for long enough. */
static void kinds_tell(sb_sess *ss, uint32_t now)
{
    size_t i;
    for (i = 0; i < SB_KINDS; i++) {
        sb_kind *k = &ss->like[i];
        if (k->text[0] != '\0' &&
            (v2_time_diff(now, k->last_ms) >= 1000 || v2_time_diff(now, k->since_ms) >= 5000 ||
             v2_time_diff(now, k->last_ms) < 0))
            kind_tell(ss, k);
    }
}

/* What the simulation says, about aircraft id (0: none). */
static void said(sb_sess *ss, int kind, uint32_t id, const char *text)
{
    const sbx_ac *ac = id != 0 && sb_plane_of(ss, id) == NULL ? sbx_sim_get(ss->sim, id) : NULL;
    sb_notice x;
    memset(&x, 0, sizeof x);
    x.text = text;
    if (ac != NULL) { /* not on the network yet, or any more */
        x.what = SB_N_SAID_OF;
        x.callsign = ac->callsign;
    }
    notice(ss, kind == SBX_SAY_REPORT ? V2_SBX_R_REPORT : V2_SBX_R_NOTICE, id, &x);
}

static void on_sim_say(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    sb_sess *ss = ud;
    const sbx_ac *ac;
    char common[sizeof ss->like[0].text];
    sb_kind *k, *old = NULL;
    uint32_t now;
    size_t i;
    if (ss->b == NULL)
        return;
    if (kind == SBX_SAY_RADIO) {
        on_radio(ss, id != 0 ? sb_plane_of(ss, id) : NULL, khz, text);
        return;
    }
    if (kind != SBX_SAY_NOTICE) {
        said(ss, kind, id, text);
        return;
    }
    now = ss->b->v->now_ms;
    sb_cut(common, sizeof common, slice_cstr(sbx_sim_alike(ss->sim, text)));
    for (i = 0; i < SB_KINDS; i++) {
        k = &ss->like[i];
        if (k->text[0] != '\0' && strcmp(k->text, common) == 0) {
            k->more++;
            k->last_ms = now;
            ac = id != 0 ? sbx_sim_get(ss->sim, id) : NULL;
            for (i = 0; ac != NULL && i < SB_KIND_NAMES && strcmp(k->who[i], ac->callsign) != 0; i++)
                if (k->who[i][0] == '\0') {
                    v2s_strcpy(k->who[i], sizeof k->who[i], ac->callsign);
                    break;
                }
            return;
        }
        if (k->text[0] == '\0' && old == NULL)
            old = k;
    }
    if (old == NULL) {
        ss->unsaid++;
        return;
    }
    v2s_strcpy(old->text, sizeof old->text, common);
    old->since_ms = old->last_ms = now;
    said(ss, kind, id, text);
}

sb_sess *sb_sess_make(uint64_t seed, unsigned max_aircraft, text_lang lang)
{
    sb_sess *ss = calloc(1, sizeof *ss);
    sbx_sim_config sc;
    if (ss == NULL)
        return NULL;
    memset(&sc, 0, sizeof sc);
    sc.seed = seed;
    sc.max_aircraft = max_aircraft;
    sc.lang = lang;
    sc.ud = ss;
    sc.callsign_free = callsign_free;
    sc.say = on_sim_say;
    sc.where = sb_apt_where;
    sc.real_wind = 1;
    ss->sim = sbx_sim_new(&sc);
    if (ss->sim == NULL) {
        free(ss);
        return NULL;
    }
    return ss;
}

void sb_sess_free(sb_sess *ss)
{
    if (ss == NULL)
        return;
    sbx_sim_free(ss->sim);
    sb_navset_drop(ss->nav);
    sb_apt_forget(ss);
    free(ss->pl);
    free(ss);
}

uint32_t sb_channel_khz(uint32_t khz)
{
    return khz % 100u == 20u || khz % 100u == 70u ? khz + 5u : khz;
}

/* Does another session take commands there? */
static int session_has(const sbox *b, const sb_sess *ss, uint32_t khz)
{
    const sb_sess *x;
    for (x = b->ss; x; x = x->next)
        if (x != ss && x->khz == khz)
            return 1;
    return 0;
}

/* Does somebody online work there who is not in this session? Its operators
 * may have it tuned already, from the last time. */
static int controller_has(sbox *b, const sb_sess *ss, uint32_t khz)
{
    v2srv *v = b->v;
    const v2s_sess *s;
    sb_client who;
    size_t i;
    for (s = v->all; s; s = s->all_next)
        if (s->virt == NULL && s->state == VS_ONLINE && s->nfreq > 0 && sb_channel_khz(s->freq_khz[0]) == khz &&
            !cid_in(ss, s->cid))
            return 1;
    for (i = 0; i < v->fsdc.cap; i++) {
        const v2s_fsdc *f = v->fsdc.k[i] > 1u ? v->fsdc.v[i] : NULL;
        if (f == NULL || f->nfreq == 0 || sb_channel_khz(f->freq_khz[0]) != khz)
            continue;
        memset(&who, 0, sizeof who);
        if (!identify(b, v->fsdc.k[i], &who) || !cid_in(ss, who.cid))
            return 1;
    }
    return 0;
}

static uint32_t free_khz(sbox *b, const sb_sess *ss)
{
    uint32_t k;
    for (k = SB_FREQ_KHZ; k >= SB_FREQ_LOW_KHZ; k -= SB_FREQ_STEP_KHZ)
        if (!session_has(b, ss, k) && !controller_has(b, ss, k))
            return k;
    for (k = SB_FREQ_KHZ; session_has(b, ss, k); k -= SB_FREQ_STEP_KHZ) { /* there are 64 sessions at most */
    }
    return k;
}

void sb_khz_check(sbox *b, sb_sess *ss)
{
    if (!session_has(b, ss, ss->khz) && !controller_has(b, ss, ss->khz))
        return;
    ss->khz = free_khz(b, ss);
    sb_sess_changed(ss);
}


/* Tell of a change of the session itself (its name, state, numbers). */
void sb_sess_changed(sb_sess *ss)
{
    v2_sbx_session r;
    sb_session_record(ss->b, ss, &r);
    if (ss->chg == 0 || memcmp(&r, &ss->rec, sizeof r) != 0) {
        ss->rec = r;
        ss->chg = ++ss->b->seq;
    }
}

sb_sess *sb_sess_open(sbox *b, sb_client *c, const char *name, sb_sess *made, char *err, size_t cap)
{
    sb_sess *ss = made, **at;
    size_t i;
    text_lang lang = c != NULL ? c->lang : TEXT_ENGLISH; /* one that was kept: until its owner is back; err is for the log */
    if (b->nss >= b->v->cfg.sweatbox_sessions) {
        text_snprintf(err, cap, TNL(lang, server_sweatbox_session_too_many, b->nss), (unsigned)b->nss);
        sb_sess_free(made);
        return NULL;
    }
    if (ss == NULL &&
        (ss = sb_sess_make((uint64_t)v2s_unix_ms(b->v) + b->next_id, b->v->cfg.sweatbox_aircraft, lang)) == NULL) {
        v2s_strcpy(err, cap, TL(lang, server_sweatbox_out_of_memory));
        return NULL;
    }
    sbx_sim_wind_source(ss->sim, b->v->cfg.winds != NULL);
    ss->b = b;
    ss->id = ss->want_id;
    if (ss->id != 0 && sb_sess_find(b, ss->id) == NULL)
        b->next_id = ss->id > b->next_id ? ss->id : b->next_id;
    else
        do {
            ss->id = ++b->next_id;
        } while (ss->id == 0 || sb_sess_find(b, ss->id) != NULL);
    if (c != NULL) {
        v2s_strcpy(ss->owner, sizeof ss->owner, c->label);
        ss->owner_cid = c->cid;
    }
    if (name != NULL && *name)
        v2s_strcpy(ss->name, sizeof ss->name, name);
    if (ss->name[0] == '\0')
        text_snprintf(ss->name, sizeof ss->name, TL(lang, server_sweatbox_session_name), (unsigned)ss->id);
    if (ss->khz == 0) /* kept ones have one */
        ss->khz = free_khz(b, ss);
    ss->due = b->v->now_ms + ss->id * 37u % SBX_STEP_MS; /* not all of them in the same tick */
    ss->used_ms = ss->alone_ms = b->v->now_ms;
    ss->apt_ms = ss->rec_ms = b->v->now_ms - 60000u; /* at once */
    for (i = 0; i < SB_PLACES; i++) { /* those that it was made with */
        ss->apt[i].used_ms = b->v->now_ms;
        ss->apt[i].gen = ++b->apt_gen;
    }
    ss->say_t = v2s_wall_ms(b->v);
    ss->say_tokens = 60.0;
    for (at = &b->ss; *at; at = &(*at)->next) {
    }
    *at = ss;
    b->nss++;
    sb_sess_changed(ss);
    log_info(TE(server_sweatbox_log_session_new), (unsigned)ss->id, ss->name, ss->owner);
    return ss;
}

static void plane_free(sb_plane *p)
{
    free(p->route);
    free(p->fms);
    free(p->line);
    free(p);
}

static void plane_remove(sb_sess *ss, size_t i, uint8_t reason)
{
    sb_plane *p = ss->pl[i];
    if (p->s != NULL)
        sb_gone(&ss->gone, ++ss->seq, V2_SBX_K_GONE, p->s->id, 0, "");
    if (p->s != NULL)
        v2s_virtual_close(p->s, reason, "sweatbox");
    memmove(ss->pl + i, ss->pl + i + 1u, (ss->npl - i - 1u) * sizeof *ss->pl);
    ss->npl--;
    ss->b->planes--;
    plane_free(p);
}

void sb_sess_close(sbox *b, sb_sess *ss, const sb_notice *why)
{
    sb_sess **at;
    size_t i;
    sb_skipped(b, ss);
    if (why != NULL)
        sb_tell(ss, V2_SBX_R_NOTICE, NULL, why);
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->cur == ss->id) {
            b->cl[i]->cur = 0;
            b->cl[i]->at_apt[0] = '\0';
        }
    while (ss->npl > 0)
        plane_remove(ss, ss->npl - 1u, V2_UNBIND_LOGOFF);
    for (at = &b->ss; *at && *at != ss; at = &(*at)->next) {
    }
    if (*at)
        *at = ss->next;
    b->nss--;
    sb_gone(&b->gone, ++b->seq, V2_SBX_K_SESSION_GONE, ss->id, 0, "");
    log_info(TE(server_sweatbox_log_session_closed), (unsigned)ss->id, ss->name);
    sb_sess_free(ss);
    if (b->ss == NULL)
        sb_apt_empty(b);
}

/* A simulation speaks its owner's language while they are there. */
static void sim_language(sb_sess *ss, const sb_client *c)
{
    if (c->cid == ss->owner_cid)
        sbx_sim_set_lang(ss->sim, c->lang);
}

void sb_works_at(sb_client *c, sb_sess *ss, const char *icao)
{
    const sbx_apt *first = sbx_sim_airport(ss->sim);
    size_t i;
    v2s_strcpy(c->at_apt, sizeof c->at_apt, first != NULL && sb_same(first->icao, icao) ? "" : icao);
    for (i = 0; i < sizeof ss->was / sizeof ss->was[0]; i++)
        if (ss->was[i].cid == c->cid)
            memcpy(ss->was[i].at, c->at_apt, sizeof ss->was[i].at);
}

void sb_join(sbox *b, sb_client *c, sb_sess *ss)
{
    sb_sess *old = sb_sess_find(b, c->cur);
    size_t i, n = sizeof ss->was / sizeof ss->was[0];
    char at[sizeof c->at_apt];
    if (old == ss)
        return;
    c->cur = ss != NULL ? ss->id : 0;
    c->at_apt[0] = '\0';
    c->radio_khz = 0;
    if (ss != NULL) {
        for (i = 0; i < n && ss->was[i].cid != c->cid; i++) {
        }
        memcpy(at, i < n ? ss->was[i].at : "\0\0\0\0\0\0\0", sizeof at);
        memmove(ss->was + 1, ss->was, (i < n ? i : n - 1u) * sizeof ss->was[0]);
        ss->was[0].cid = c->cid;
        sb_works_at(c, ss, sb_apt_at(ss, at) != NULL ? at : "");
        ss->used_ms = ss->alone_ms = b->v->now_ms;
        sim_language(ss, c);
        sb_sess_changed(ss);
    }
    if (old != NULL)
        sb_sess_changed(old);
}

void sb_sess_airport(sb_sess *ss, const char *name)
{
    v2s_strcpy(ss->airport, sizeof ss->airport, name);
    if (ss->b != NULL)
        sb_sess_changed(ss);
}

void sb_sess_nav(sb_sess *ss, sb_navset *nav, const sb_file *f)
{
    sb_navset *old = ss->nav;
    char ref[64] = "";
    if (nav != NULL)
        sb_nav_ref(f->name, f->cid, ref);
    ss->nav = nav; /* its aircraft keep the plans they have from the one before */
    v2s_strcpy(ss->navdata, sizeof ss->navdata, nav != NULL ? f->name : "");
    ss->nav_wait = ss->nav_gone = ss->nav_off = 0;
    sbx_sim_set_nav(ss->sim, nav != NULL ? nav->nav : NULL, ref);
    sb_navset_drop(old);
    ss->nav_gen++;
    sb_sess_changed(ss);
}

/* ---- aircraft on the network ------------------------------------------------------------ */

static void on_message(v2s_sess *s, const v2_msg *m);
static void on_closed(v2s_sess *s, const char *why);
static const v2s_virtual plane_ops = {on_message, on_closed};
static void desk_message(v2s_sess *s, const v2_msg *m);
static void desk_closed(v2s_sess *s, const char *why);
static const v2s_virtual desk_ops = {desk_message, desk_closed};

sb_plane *sb_plane_of(const sb_sess *ss, uint32_t id)
{
    size_t i;
    for (i = 0; i < ss->npl; i++)
        if (ss->pl[i]->id == id)
            return ss->pl[i];
    return NULL;
}

sb_plane *sb_plane_named(const sb_sess *ss, const char *callsign)
{
    const sbx_ac *ac = sbx_sim_find(ss->sim, callsign);
    return ac != NULL ? sb_plane_of(ss, ac->id) : NULL;
}

sb_plane *sb_plane_find(sbox *b, uint64_t session)
{
    v2s_sess *s = v2s_find(b->v, session);
    return s != NULL && s->virt == &plane_ops ? s->owner : NULL;
}

static uint32_t lat_bin(double deg)
{
    double x = (deg + 90.0) * (TWO32 / 360.0);
    return x < 0.0 ? 0u : x > (double)V2_LAT_MAX ? V2_LAT_MAX : (uint32_t)x;
}

static uint32_t lon_bin(double deg)
{
    double d = fmod(deg + 180.0, 360.0);
    if (d < 0.0)
        d += 360.0;
    return (uint32_t)((uint64_t)(int64_t)floor((d - 180.0) * (TWO32 / 360.0) + 0.5) & 0xffffffffu);
}

static uint16_t ang_bin(double deg)
{
    double d = fmod(deg, 360.0);
    if (d < 0.0)
        d += 360.0;
    return (uint16_t)((uint32_t)(d * 65536.0 / 360.0 + 0.5) & 0xffffu);
}

static int32_t clamp(double x, double max)
{
    if (!(x > -max)) /* not a number too */
        return x <= -max ? (int32_t)-max : 0;
    return (int32_t)(x > max ? max : x);
}

static uint16_t squawk_bin(int dec)
{
    unsigned d = dec < 0 || dec > 7777 ? 0u : (unsigned)dec;
    return (uint16_t)((d / 1000u % 10u & 7u) << 9 | (d / 100u % 10u & 7u) << 6 | (d / 10u % 10u & 7u) << 3 |
                      (d % 10u & 7u));
}

void sb_motion(const sbx_ac *ac, const sb_last *was, uint32_t t0, int paused, int jumped, v2_motion *m)
{
    /* The simulation's track is the way of the last step, from where it began to where it ended: half of its turn behind. */
    double trk = (ac->track + ac->track_dps * STEP_S / 2.0) * PI / 180.0;
    memset(m, 0, sizeof *m);
    m->t0 = t0;
    m->kind = V2_MODEL_FULL;
    m->lat = lat_bin(ac->pos.lat);
    m->lon = lon_bin(ac->pos.lon);
    m->alt = clamp(ac->alt_ft * 30.48, (double)V2_ALT_MAX);
    m->hdg = ang_bin(ac->hdg);
    m->pitch = (int16_t)ang_bin(ac->pitch);
    m->bank = (int16_t)ang_bin(ac->bank);
    if (ac->on_ground)
        m->flags |= V2_MF_ON_GROUND;
    if (jumped)
        m->flags |= V2_MF_TELEPORT;
    if (paused) {
        m->flags |= V2_MF_PAUSED;
    } else {
        m->vn = clamp(ac->gs_kt * KT_CMS * cos(trk), V2_VEL_H_MAX);
        m->ve = clamp(ac->gs_kt * KT_CMS * sin(trk), V2_VEL_H_MAX);
        m->vu = clamp(ac->vs_fpm * FPM_CMS, V2_VEL_V_MAX);
        m->yaw_rate = clamp(ac->turn_dps * 524288.0 / 360.0, V2_RATE_MAX);
        if (was != NULL && was->have && !jumped) {
            m->acc_along = clamp((ac->gs_kt - was->gs_kt) * KT_CMS / STEP_S, V2_ACC_MAX);
            m->acc_vert = clamp((ac->vs_fpm - was->vs_fpm) * FPM_CMS / STEP_S, V2_ACC_MAX);
            m->roll_rate = clamp((ac->bank - was->bank) / STEP_S * 524288.0 / 360.0, V2_RATE_MAX);
            m->pitch_rate = clamp((ac->pitch - was->pitch) / STEP_S * 524288.0 / 360.0, V2_RATE_MAX);
        }
    }
    if (ac->engines_on)
        m->disc.lights |= V2_LIGHT_NAV | V2_LIGHT_BEACON;
    if (ac->lights_strobe)
        m->disc.lights |= V2_LIGHT_STROBE;
    if (ac->lights_landing)
        m->disc.lights |= V2_LIGHT_LANDING;
    if (ac->on_ground && ac->engines_on && ac->gs_kt > 0.5)
        m->disc.lights |= V2_LIGHT_TAXI;
    m->disc.config = ac->gear_down ? V2_CFG_GEAR_DOWN : 0;
    m->disc.flaps = (uint8_t)(ac->flaps < 0 ? 0 : ac->flaps > V2_FLAPS_MAX ? V2_FLAPS_MAX : ac->flaps);
    m->disc.engines = !ac->engines_on ? 0 : ac->engine == 'J' || ac->engine == 'T' ? 3 : 1;
    m->disc.xpdr_code = squawk_bin(ac->squawk);
    m->disc.xpdr_mode = ac->xpdr == SBX_XPDR_IDENT    ? V2_XPDR_IDENT
                        : ac->xpdr == SBX_XPDR_NORMAL ? V2_XPDR_MODE_C
                                                      : V2_XPDR_STANDBY;
    v2_motion_canon(m);
}

static int jumped(const sb_plane *p, const sbx_ac *ac) { return p->jump || ac->jumps != p->jumps; }

/* The aircraft at network time t0, into the world if anyone should hear of
 * it: what a pilot's client does with each frame of its simulator. */
static void plane_motion(sb_plane *p, const sbx_ac *ac, uint32_t t0, int paused)
{
    v2srv *v = p->ss->b->v;
    const sb_place *at = sb_apt_at(p->ss, ac->at); /* the airport it belongs to */
    const sbx_apt *apt = sb_apt_of(at);
    world_ent *e = p->s != NULL ? world_get(v->wd, p->s->slot) : NULL;
    v2_motion out;
    int low;
    if (e == NULL)
        return;
    sb_motion(ac, &p->last, t0, paused, jumped(p, ac), &p->m);
    p->jump = 0;
    p->jumps = ac->jumps;
    p->last.gs_kt = ac->gs_kt;
    p->last.vs_fpm = ac->vs_fpm;
    p->last.bank = ac->bank;
    p->last.pitch = ac->pitch;
    p->last.have = 1;
    /* What is below it is known at the airport alone, which is flat. */
    low = apt != NULL && (ac->on_ground || (ac->alt_ft < apt->field_ft + 3000.0 &&
                                            sbx_dist_nm(ac->pos, at->centre) < 5.0));
    v2s_ground_set(v, p->s->slot, low, low ? clamp(apt->field_ft, V2_GROUND_MAX_FT) : 0);
    v2_filter_set_demand(&p->f, &e->demand);
    if (v2_filter_step(&p->f, &p->m, &out) != 0) {
        out.seq = ++p->seq;
        v2_filter_commit(&p->f, &out);
        world_update(v->wd, p->s->slot, &out);
    }
}

/* Its flight plan as $FP fields, to every controller. Text goes through FSD's
 * form of a plan: no ':' and no characters beyond ASCII. */
static void put_field(buf *f, const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x80)
            buf_putc(f, *s == ':' || (unsigned char)*s < 0x20 ? ' ' : *s);
}

static void plane_plan(sb_plane *p, const sbx_ac *ac)
{
    const sbx_type *t = sbx_type_find(ac->type);
    char r[2];
    buf f;
    p->plan_rev = ac->plan_rev;
    if (p->s == NULL || (ac->dep[0] == '\0' && ac->arr[0] == '\0' && ac->route[0] == '\0'))
        return; /* nothing filed */
    buf_init(&f, 2048);
    r[0] = ac->rules ? ac->rules : 'V';
    r[1] = '\0';
    buf_puts(&f, r);
    buf_putc(&f, ':');
    put_field(&f, ac->type);
    buf_putc(&f, ':');
    buf_put_i64(&f, t != NULL ? (int64_t)t->cruise_kt : 0);
    buf_putc(&f, ':');
    put_field(&f, ac->dep);
    buf_puts(&f, ":0:0:");
    buf_put_i64(&f, ac->cruise_ft);
    buf_putc(&f, ':');
    put_field(&f, ac->arr);
    buf_puts(&f, ":0:0:0:0::");
    put_field(&f, ac->remarks);
    buf_putc(&f, ':');
    put_field(&f, ac->route);
    if (!f.err && v2s_fp_set_fields(p->s, slice_make(f.p, f.len), ++p->s->fp_rev) == 0) {
        v2s_fp_changed(p->s);
        v2s_fp_announce(p->s);
    } else {
        log_debug(TE(server_sweatbox_log_plan), ac->callsign);
    }
    buf_free(&f);
}

static void plane_record(const sb_plane *p, const sbx_ac *ac, const sbx_apt *first, v2_sbx_aircraft *r)
{
    const sbx_apt *apt = sb_apt_of(sb_apt_at(p->ss, ac->at));
    double mag = sbx_norm360(ac->hdg + (apt != NULL ? apt->magvar : 0.0));
    memset(r, 0, sizeof *r); /* compared as bytes */
    r->session = p->s != NULL ? p->s->id : 0;
    v2s_strcpy(r->callsign, sizeof r->callsign, ac->callsign);
    if (first != NULL && !sb_same(first->icao, ac->at))
        v2s_strcpy(r->at, sizeof r->at, ac->at);
    v2s_strcpy(r->type, sizeof r->type, ac->type);
    r->engine = (uint8_t)ac->engine;
    r->weight = (uint8_t)ac->weight;
    r->rules = (uint8_t)ac->rules;
    v2s_strcpy(r->dep, sizeof r->dep, ac->dep);
    v2s_strcpy(r->arr, sizeof r->arr, ac->arr);
    r->cruise_ft = ac->cruise_ft > 0 ? (uint32_t)ac->cruise_ft : 0;
    v2s_strcpy(r->route, sizeof r->route, ac->route);
    v2s_strcpy(r->route_rest, sizeof r->route_rest, ac->route + strlen(r->route));
    v2s_strcpy(r->remarks, sizeof r->remarks, ac->remarks);
    r->rerouted = ac->rerouted != 0;
    r->squawk = ac->squawk > 0 ? (uint32_t)ac->squawk : 0;
    r->xpdr = (uint8_t)ac->xpdr;
    r->lat_e7 = clamp(ac->pos.lat * 1e7, 900000000.0);
    r->lon_e7 = clamp(ac->pos.lon * 1e7, 1800000000.0);
    r->alt_ft = clamp(ac->alt_ft, 200000.0);
    r->vs_fpm = clamp(ac->vs_fpm, 100000.0);
    r->gs_kt = (uint32_t)clamp(ac->gs_kt < 0 ? 0 : ac->gs_kt + 0.5, 5000.0);
    r->ias_kt = ac->on_ground ? 0 : (uint32_t)clamp(ac->ias_kt + 0.5, 5000.0);
    r->hdg = (uint32_t)(mag + 0.5) % 360u;
    r->track = (uint32_t)(sbx_norm360(ac->track) + 0.5) % 360u;
    r->on_ground = ac->on_ground != 0;
    r->st = (uint8_t)ac->st;
    v2s_strcpy(r->status, sizeof r->status, ac->status);
    v2s_strcpy(r->todo, sizeof r->todo, ac->todo);
    v2s_strcpy(r->runway, sizeof r->runway, ac->runway);
    v2s_strcpy(r->hold_short, sizeof r->hold_short, ac->hold_short);
    v2s_strcpy(r->on, sizeof r->on, ac->on);
    r->want_hdg = ac->want_hdg < 0 ? -1 : clamp(ac->want_hdg + 0.5, 360.0);
    r->want_alt = ac->want_alt < 0 ? -1 : clamp(ac->want_alt + 0.5, 200000.0);
    r->want_kt = ac->want_kt < 0 ? -1 : clamp(ac->want_kt + 0.5, 5000.0);
    r->landing = (uint8_t)ac->landing;
    r->cleared_takeoff = ac->cleared_takeoff != 0;
    r->traffic = ac->traffic;
    r->helo = ac->engine == 'H';
    v2s_strcpy(r->exit, sizeof r->exit, ac->exit);
    r->exit_side = ac->exit_side;
    r->waits = (uint8_t)ac->waits;
    r->waits_s = ac->waits == SBX_WAITS_NO ? -1 : (int32_t)ac->waits_s;
    v2s_strcpy(r->behind, sizeof r->behind, ac->behind);
    r->cleared_land = ac->cleared_land != 0;
    v2s_strcpy(r->contact, sizeof r->contact, ac->contact);
    r->way = p->route_chg != 0 ? ac->way : 0;
    r->way_ft = r->way != 0 ? (uint32_t)clamp(ac->way_ft + 0.5, 1e9) : 0;
    r->way_held = r->way != 0 ? ac->way_held : 0;
    r->clearance = ac->clearance == SBX_CLR_NEEDS_NONE ? V2_SBX_CLR_NONE : ac->clearance == SBX_CLR_WAITS ? V2_SBX_CLR_WAITS : V2_SBX_CLR_GIVEN;
    v2s_strcpy(r->clr, sizeof r->clr, ac->clr);
    r->atc_squawk = p->atc.squawk;
    r->atc_temp_ft = p->atc.temp_ft;
    r->atc_cruise_ft = p->atc.cruise_ft;
    if (p->last.have)
        v2_sbx_motion_put(r, &p->m);
    r->fms_leg = r->next_nm10 = r->next_s = -1;
    r->circuit = ac->circuit;
    r->circuit_nm10 = (uint32_t)clamp(ac->circuit_nm * 10.0 + 0.5, 1000.0);
    if (p->fms_chg == 0) /* no plan, or none that its operators could have been told */
        return;
    r->fms = ac->fms;
    r->fms_leg = ac->fms_leg >= 0 && (uint32_t)ac->fms_leg < p->fms->nleg ? ac->fms_leg : -1;
    r->lnav = (uint8_t)ac->lnav;
    r->vnav = (uint8_t)ac->vnav;
    v2s_strcpy(r->next, sizeof r->next, ac->next);
    r->next_nm10 = ac->next_nm < 0 ? -1 : clamp(ac->next_nm * 10.0 + 0.5, 1e6);
    r->next_s = ac->next_s < 0 ? -1 : clamp(ac->next_s + 0.5, 360000.0);
    v2s_strcpy(r->approach, sizeof r->approach, ac->approach);
    r->app_cleared = (uint8_t)ac->app_cleared;
    r->missed = ac->missed != 0;
    r->sid_top = (uint32_t)clamp(ac->sid_top + 0.5, 200000.0);
    r->sid_top_by = (uint8_t)ac->sid_top_by;
    if (ac->tod != SBX_TOD_NONE) { /* 0 says that there is none */
        r->tod_nm10 = clamp(ac->tod_nm * 10.0 + (ac->tod_nm < 0.0 ? -0.5 : 0.5), 1e6);
        r->tod_nm10 = r->tod_nm10 != 0 ? r->tod_nm10 : ac->tod_nm < 0.0 ? -1 : 1;
    }
}

static void put_point(v2_sbx_point *o, sbx_pt p)
{
    o->lat_e7 = clamp(p.lat * 1e7, 900000000.0);
    o->lon_e7 = clamp(p.lon * 1e7, 1800000000.0);
}

static uint32_t put_way(const sbx_way *w, v2_sbx_point *pt, v2_sbx_hold *hold, uint32_t *nhold)
{
    size_t i, n = w->npt < V2_SBX_ROUTE_POINTS ? w->npt : V2_SBX_ROUTE_POINTS;
    for (i = 0; i < n; i++)
        put_point(&pt[i], w->pt[i]);
    for (i = 0; i < w->nhold && i < V2_SBX_ROUTE_HOLDS; i++) {
        hold[i].at = (uint32_t)w->hold[i].at;
        v2s_strcpy(hold[i].name, sizeof hold[i].name, w->hold[i].name);
    }
    *nhold = (uint32_t)i;
    return (uint32_t)n;
}

/* The way it taxies and the one after that, when either is another one. */
static void plane_route(sb_plane *p, const sbx_ac *ac)
{
    v2_sbx_route *r = p->route;
    uint64_t id = p->s != NULL ? p->s->id : 0;
    uint32_t names = sbx_sim_names(p->ss->sim);
    sbx_way w;
    if (p->route_chg != 0 && r->way == ac->way && p->route_then == ac->then && r->session == id && p->route_names == names)
        return;
    if (ac->way == 0 && ac->then == 0 && (p->route_chg == 0 || r->way != 0)) { /* `way` of the aircraft says that it is over */
        p->route_chg = 0;
        return;
    }
    p->route_chg = 0;
    if (r == NULL && (r = p->route = malloc(sizeof *r)) == NULL)
        return;
    memset(r, 0, sizeof *r);
    r->session = id;
    if (ac->way != 0) {
        if (!sbx_sim_way(p->ss->sim, ac->id, &w))
            return;
        r->way = w.no;
        r->length_ft = (uint32_t)clamp(w.length_ft + 0.5, 1e9);
        r->back = (uint32_t)w.back;
        r->push = w.push != 0;
        r->npoint = put_way(&w, r->point, r->hold, &r->nhold);
    }
    if (ac->then != 0 && sbx_sim_then(p->ss->sim, ac->id, &w)) {
        r->then_back = (uint32_t)w.back;
        r->nthen = put_way(&w, r->then, r->then_hold, &r->nthen_hold);
    }
    p->route_then = ac->then;
    p->route_names = names;
    p->route_chg = ++p->ss->seq;
}

/* From p to the line from a to b, in feet: flat, as good as it has to be for that. */
static double off_line(v2_sbx_point p, v2_sbx_point a, v2_sbx_point b)
{
    const double ft = 6076.115 * 60.0 * 1e-7;
    double k = ft * cos((double)p.lat_e7 * 1e-7 * (PI / 180.0)), u;
    double ax = ((double)a.lon_e7 - p.lon_e7) * k, ay = ((double)a.lat_e7 - p.lat_e7) * ft;
    double bx = ((double)b.lon_e7 - a.lon_e7) * k, by = ((double)b.lat_e7 - a.lat_e7) * ft, n = bx * bx + by * by;
    u = n > 0.0 ? -(ax * bx + ay * by) / n : 0.0;
    u = u < 0.0 ? 0.0 : u > 1.0 ? 1.0 : u;
    return hypot(ax + u * bx, ay + u * by);
}

/* Do the points of a, from the one `from` on, lie on the line b, in its order? *first: the point of b before the first. */
static int lies_on(const v2_sbx_fms_line *a, uint32_t from, const v2_sbx_fms_line *b, uint32_t *first)
{
    enum { AHEAD = 12 }; /* so many parts of b may be between two points: it crosses itself, and has to be followed */
    uint32_t i, k = 0;
    for (i = from; i < a->npoint; i++) {
        uint32_t end = i == from ? b->npoint : k + AHEAD;
        for (; k + 1u < b->npoint && k < end; k++)
            if (off_line(a->point[i], b->point[k], b->point[k + 1u]) < SB_LINE_FT)
                break;
        if (k + 1u >= b->npoint || k >= end)
            return 0;
        if (i == from)
            *first = k;
    }
    return 1;
}

/* Is the line still the one they have? It begins where the aircraft is, so it is always shorter than it was. */
static int same_line(const v2_sbx_fms_line *now, const v2_sbx_fms_line *was)
{
    uint32_t at = 0, x;
    v2_sbx_point e;
    if (now->npoint < 2u || was->npoint < 2u)
        return now->npoint == was->npoint;
    e = now->point[now->npoint - 1u];
    return off_line(e, was->point[was->npoint - 1u], was->point[was->npoint - 1u]) < SB_LINE_FT &&
           lies_on(now, 0, was, &at) && lies_on(was, at + 1u, now, &x);
}

static void put_legs(v2_sbx_fms *r, const sbx_fms *f)
{
    size_t i;
    v2s_strcpy(r->dep, sizeof r->dep, f->dep);
    v2s_strcpy(r->arr, sizeof r->arr, f->arr);
    v2s_strcpy(r->rwy_dep, sizeof r->rwy_dep, f->rwy_dep);
    v2s_strcpy(r->rwy_arr, sizeof r->rwy_arr, f->rwy_arr);
    v2s_strcpy(r->sid, sizeof r->sid, f->sid);
    v2s_strcpy(r->sid_trans, sizeof r->sid_trans, f->sid_trans);
    v2s_strcpy(r->star, sizeof r->star, f->star);
    v2s_strcpy(r->star_trans, sizeof r->star_trans, f->star_trans);
    v2s_strcpy(r->app, sizeof r->app, f->app);
    v2s_strcpy(r->app_trans, sizeof r->app_trans, f->app_trans);
    for (i = 0; i < f->nleg && i < V2_SBX_FMS_LEGS; i++) {
        const sbx_fms_leg *l = &f->leg[i];
        v2_sbx_leg *o = &r->leg[i];
        v2s_strcpy(o->name, sizeof o->name, l->name);
        v2s_strcpy(o->via, sizeof o->via, l->via);
        o->sec = l->sec;
        o->flags = l->flags;
        put_point(&o->pos, l->pos);
        o->alt = l->alt;
        o->alt1 = clamp(l->alt1, 100000.0);
        o->alt2 = clamp(l->alt2, 100000.0);
        o->spd = l->spd;
        o->kt = l->kt > 0 ? (uint32_t)l->kt : 0;
        o->crs = l->crs < 0 ? -1 : clamp(l->crs + 0.5, 360.0);
        o->nm10 = l->nm > 0 ? (uint32_t)clamp(l->nm * 10.0 + 0.5, 1e6) : 0;
        o->turn = (uint8_t)l->turn;
    }
    r->nleg = (uint32_t)i;
}

/* The flight plan it flies by, and the line: what is another one than its operators have. Looked at when something about it
 * changed, and now and then, for wind and speed move the line. */
static void plane_fms(sb_plane *p, const sbx_ac *ac)
{
    sb_sess *ss = p->ss;
    const v2_sbx_aircraft *was = &p->rec;
    uint32_t now = ss->b->v->now_ms, age = ac->lnav != 0 ? SB_FMS_MS : 4u * SB_FMS_MS;
    int had = p->fms_chg != 0;
    v2_sbx_fms *r;
    v2_sbx_fms_line *l;
    sbx_fms *f = &ss->b->fms;
    size_t i;
    if (ac->fms == 0) {
        p->fms_chg = p->line_chg = 0;
        return;
    }
    if (had && was->fms == ac->fms && was->fms_leg == ac->fms_leg && was->lnav == ac->lnav && strcmp(was->next, ac->next) == 0 &&
        strcmp(was->approach, ac->approach) == 0 && was->app_cleared == ac->app_cleared && was->missed == (ac->missed != 0) &&
        v2_time_diff(now, p->fms_ms) < (int32_t)age)
        return;
    p->fms_ms = now;
    if ((p->fms == NULL && (p->fms = calloc(1, sizeof *p->fms)) == NULL) ||
        (p->line == NULL && (p->line = calloc(1, sizeof *p->line)) == NULL) || !sbx_sim_fms(ss->sim, ac->id, f)) {
        p->fms_chg = p->line_chg = 0;
        return;
    }
    r = &ss->b->fms_rec;
    memset(r, 0, sizeof *r); /* compared as bytes */
    r->session = p->s != NULL ? p->s->id : 0;
    r->fms = ac->fms;
    put_legs(r, f);
    if (!had || memcmp(r, p->fms, sizeof *r) != 0) {
        *p->fms = *r;
        p->fms_chg = ++ss->seq;
    }
    l = &ss->b->line_rec;
    memset(l, 0, sizeof *l);
    l->session = r->session;
    l->fms = r->fms;
    for (i = 0; i < f->npt && i < V2_SBX_FMS_POINTS; i++)
        put_point(&l->point[i], f->pt[i]);
    l->npoint = (uint32_t)i;
    if (!had || p->line_chg == 0 || p->line->fms != l->fms || p->line->session != l->session || !same_line(l, p->line)) {
        *p->line = *l;
        p->line_chg = ++ss->seq;
    }
}

/* What changed about it, for the operators: at once, but where it is and how
 * it moves once a second. */
static void plane_told(sb_plane *p, const sbx_ac *ac, const sbx_apt *apt)
{
    sb_sess *ss = p->ss;
    uint32_t now = ss->b->v->now_ms;
    v2_sbx_aircraft r, q;
    plane_record(p, ac, apt, &r);
    if (p->chg != 0) {
        q = r;
        q.t0 = p->rec.t0; /* one that stands still is where it was */
        q.mflags |= p->rec.mflags & V2_MF_TELEPORT;
        if (memcmp(&q, &p->rec, sizeof q) == 0)
            return;
        q.alt_cm = p->rec.alt_cm;
        q.hdg16 = p->rec.hdg16;
        q.pitch16 = p->rec.pitch16;
        q.bank16 = p->rec.bank16;
        q.vn = p->rec.vn;
        q.ve = p->rec.ve;
        q.vu = p->rec.vu;
        q.yaw_rate = p->rec.yaw_rate;
        q.roll_rate = p->rec.roll_rate;
        q.pitch_rate = p->rec.pitch_rate;
        q.acc_along = p->rec.acc_along;
        q.acc_vert = p->rec.acc_vert;
        q.lat_e7 = p->rec.lat_e7;
        q.lon_e7 = p->rec.lon_e7;
        q.alt_ft = p->rec.alt_ft;
        q.vs_fpm = p->rec.vs_fpm;
        q.gs_kt = p->rec.gs_kt;
        q.hdg = p->rec.hdg;
        q.track = p->rec.track;
        q.way_ft = p->rec.way_ft;
        q.next_nm10 = p->rec.next_nm10;
        q.next_s = p->rec.next_s;
        if (memcmp(&q, &p->rec, sizeof q) == 0 && v2_time_diff(now, p->told_ms) < 1000)
            return;
    }
    p->rec = r;
    p->told_ms = now;
    p->chg = ++ss->seq;
}

static sb_plane *plane_new(sb_sess *ss, const sbx_ac *ac)
{
    v2_filter_params fp;
    world_info in;
    sb_plane *p;
    if (ss->npl == ss->cappl) {
        size_t cap = ss->cappl ? ss->cappl * 2u : 32u;
        sb_plane **n = realloc(ss->pl, cap * sizeof *n);
        if (n == NULL)
            return NULL;
        ss->pl = n;
        ss->cappl = cap;
    }
    if ((p = calloc(1, sizeof *p)) == NULL)
        return NULL;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    in.rating = 1;
    v2s_strcpy(in.label, sizeof in.label, ac->callsign);
    v2s_strcpy(in.aircraft, sizeof in.aircraft, ac->type);
    v2s_strcpy(in.real_name, sizeof in.real_name, "Sweatbox");
    p->ss = ss;
    p->id = ac->id;
    p->jumps = ac->jumps;
    p->s = v2s_virtual_open(ss->b->v, &plane_ops, p, &in);
    if (p->s == NULL) {
        free(p);
        return NULL;
    }
    v2_filter_params_default(&fp);
    v2_filter_init(&p->f, &fp);
    ss->pl[ss->npl++] = p;
    ss->b->planes++;
    plane_motion(p, ac, ss->b->v->now_ms, 1);
    plane_plan(p, ac);
    return p;
}

/* What the simulation has, onto the network and to the operators. moves: after a step of it (at ss->due), 1; 2: which stood
 * still; 0: between two steps. */
static void sync(sb_sess *ss, int moves)
{
    const sbx_apt *apt = sbx_sim_airport(ss->sim);
    size_t n = sbx_sim_count(ss->sim), i;
    unsigned made = 0;
    uint32_t ended[16];
    size_t nended = 0;
    ss->mark ^= 1u;
    ss->more = 0;
    for (i = 0; i < n; i++) {
        const sbx_ac *ac = sbx_sim_at(ss->sim, i);
        sb_plane *p = i < ss->npl && ss->pl[i]->id == ac->id ? ss->pl[i] : sb_plane_of(ss, ac->id);
        if (p == NULL) {
            if (made == SB_CREATE_PER_TICK || (p = plane_new(ss, ac)) == NULL) {
                ss->more = 1;
                continue;
            }
            made++;
        }
        p->seen = ss->mark;
        if (p->s == NULL) { /* ended by someone: out of the simulation too */
            if (nended < sizeof ended / sizeof ended[0])
                ended[nended++] = p->id;
            continue;
        }
        if (strcmp(p->s->label, ac->callsign) != 0)
            v2s_virtual_relabel(p->s, ac->callsign);
        if (p->plan_rev != ac->plan_rev)
            plane_plan(p, ac);
        if (moves == 0 && jumped(p, ac))
            continue; /* told with the next step: all of it, with its motion there */
        plane_route(p, ac);
        plane_fms(p, ac);
        if (moves != 0)
            plane_motion(p, ac, ss->due, moves == 2);
        plane_told(p, ac, apt);
    }
    for (i = ss->npl; i > 0; i--)
        if (ss->pl[i - 1u]->seen != ss->mark)
            plane_remove(ss, i - 1u, V2_UNBIND_LOGOFF);
    for (i = 0; i < nended; i++)
        (void)sbx_sim_delete(ss->sim, ended[i]);
    if (nended > 0)
        ss->more = 1; /* swept the next time */
    sb_sess_changed(ss);
}

void sb_sync(sb_sess *ss) { sync(ss, 0); }

/* ---- what the network does to them --------------------------------------------------------- */

static void reply_query(v2s_sess *s, const v2_msg *q)
{
    v2_msg r;
    if (q->u.query.from == 0)
        return;
    v2_msg_init(&r, V2_MSG_REPLY);
    r.u.query.from = s->id;
    r.u.query.to.kind = V2_DEST_SESSION;
    r.u.query.to.session = q->u.query.from;
    r.u.query.kind = q->u.query.kind;
    switch (q->u.query.kind) {
    case V2_Q_CAPS:
        r.u.query.argc = 2;
        r.u.query.argv[0] = slice_cstr("VERSION=1");
        r.u.query.argv[1] = slice_cstr("ACCONFIG=1");
        break;
    case V2_Q_COM1:
        r.u.query.argc = 1;
        r.u.query.argv[0] = slice_cstr("122.800");
        break;
    case V2_Q_REALNAME:
        r.u.query.argc = 3;
        r.u.query.argv[0] = slice_cstr(s->real_name);
        r.u.query.argv[1] = slice_cstr("");
        r.u.query.argv[2] = slice_cstr("1");
        break;
    case V2_Q_SERVER:
        r.u.query.argc = 1;
        r.u.query.argv[0] = slice_cstr("openfsd");
        break;
    default: return;
    }
    if (v2s_find(s->srv, q->u.query.from) != NULL)
        (void)v2s_deliver(s->srv, q->u.query.from, &r);
    else
        v2s_bridge_send(s, &r);
}

/* What a controller did to an aircraft, for a notice: who is "" when nobody knows. */
static void done_to(sbox *b, sb_notice *x, int what, uint64_t id, const v2s_sess *s, sb_client *tmp)
{
    memset(tmp, 0, sizeof *tmp);
    memset(x, 0, sizeof *x);
    x->what = what;
    x->who = id != 0 && identify(b, id, tmp) ? tmp->label : "";
    x->callsign = s->label;
}

static const char *field(char *dst, size_t cap, slice s)
{
    sb_cut(dst, cap, s);
    return dst;
}

static void amended(sb_plane *p, const v2_flight_plan *fp)
{
    char type[SBX_TYPE_MAX + 1], dep[8], arr[8], route[SBX_ROUTE_MAX + 1], rem[SBX_REMARKS_MAX + 1], alt[16];
    const v2_plan *q = &fp->plan;
    const sbx_ac *ac;
    int ft = -1, fl = 0;
    const char *a = field(alt, sizeof alt, q->alt);
    char tmp_rules = q->rules.n > 0 ? q->rules.p[0] : 0;
    sb_client who;
    sb_notice x;
    if (strlen(a) > 2 && low(a[0]) == 'f' && low(a[1]) == 'l') {
        fl = 1;
        a += 2;
    }
    if (slice_to_int(slice_cstr(a), 0, 99999, &ft) != 0)
        ft = -1;
    else if (fl || ft < 1000)
        ft *= 100;
    if (ft == 0)
        ft = -1;
    if (tmp_rules != 'V' && tmp_rules != 'I' && tmp_rules != 'D' && tmp_rules != 'S')
        tmp_rules = 0;
    (void)sbx_sim_amend(p->ss->sim, p->id, field(type, sizeof type, q->aircraft), field(dep, sizeof dep, q->dep),
                        field(arr, sizeof arr, q->dest), ft, tmp_rules, field(route, sizeof route, q->route),
                        field(rem, sizeof rem, q->remarks));
    if ((ac = sbx_sim_get(p->ss->sim, p->id)) != NULL)
        p->plan_rev = ac->plan_rev; /* the network has it: from there it comes */
    done_to(p->ss->b, &x, SB_N_AMENDED, fp->from, p->s, &who);
    sb_tell(p->ss, V2_SBX_R_NOTICE, p, &x);
    sb_sync(p->ss);
}

/* What a controller enters about an aircraft in their own client is for the other controllers. Its operators see it as well: it
 * is what the student means to clear it for. */
static void entered(sb_plane *p, uint8_t op, slice value)
{
    char t[16];
    const char *z = field(t, sizeof t, value);
    int fl = low(z[0]) == 'f' && low(z[1]) == 'l', n = 0;
    if (slice_to_int(slice_cstr(fl ? z + 2 : z), 0, 99999, &n) != 0)
        n = 0;
    if (op == V2_ATC_BEACON)
        p->atc.squawk = !fl && n <= 7777 && strspn(z, "01234567") == strlen(z) ? (uint32_t)n : 0;
    else if (op == V2_ATC_TEMP_ALT)
        p->atc.temp_ft = (uint32_t)(fl || n < 1000 ? n * 100 : n);
    else if (op == V2_ATC_FINAL_ALT)
        p->atc.cruise_ft = (uint32_t)(fl || n < 1000 ? n * 100 : n);
}

void v2s_sbx_entered(v2srv *v, const v2_msg *m)
{
    const v2_atc_data *a = &m->u.atc_data;
    v2s_sess *t = v2s_find(v, a->target);
    if (t != NULL && t->virt == &plane_ops && a->argc > 0)
        entered(t->owner, a->op, a->argv[0]);
}

static void on_message(v2s_sess *s, const v2_msg *m)
{
    sb_plane *p = s->owner;
    sb_sess *ss = p->ss;
    sbox *b = ss->b;
    sb_client who;
    sb_notice x;
    switch (m->type) {
    case V2_MSG_TEXT: {
        sb_client *c = sb_client_find(b, m->u.text.from);
        if (c == NULL && identify(b, m->u.text.from, memset(&who, 0, sizeof who)) && sb_may_steer(b, &who, ss))
            c = sb_client_get(b, m->u.text.from);
        if (c != NULL && sb_may_steer(b, c, ss)) {
            sb_ask a;
            memset(&a, 0, sizeof a);
            a.way = SB_WAY_PLANE;
            a.plane = s->id;
            if (sb_submit(b, c, &a, m->u.text.text) != 0)
                sb_private(b, s, c->id, TL(c->lang, server_sweatbox_queue_full_chat));
            return;
        }
        if (m->u.text.from == 0)
            return; /* the server's own */
        /* A student's: no pilot reads it, but the instructor does. */
        {
            char text[V2_SBX_LINE_MAX + 1];
            done_to(b, &x, SB_N_MESSAGE, m->u.text.from, s, &who);
            x.text = field(text, sizeof text, m->u.text.text);
            notice(ss, V2_SBX_R_NOTICE, p->id, &x);
        }
        return;
    }
    case V2_MSG_QUERY: reply_query(s, m); return;
    case V2_MSG_PLANE_INFO_REQUEST: {
        v2_msg r;
        char type[8];
        size_t i, k = 0;
        const char *at = s->aircraft;
        if (m->u.pir.from == 0)
            return;
        if (at[0] != '\0' && at[1] == '/')
            at += 2; /* H/B763/L */
        for (i = 0; at[i] && at[i] != '/' && k < sizeof type - 1u; i++)
            type[k++] = at[i];
        type[k] = '\0';
        if (k == 0)
            return;
        v2_msg_init(&r, V2_MSG_PLANE_INFO);
        r.u.plane_info.from = s->id;
        r.u.plane_info.to = m->u.pir.from;
        r.u.plane_info.count = 1;
        r.u.plane_info.p[0].key = slice_cstr("EQUIPMENT");
        r.u.plane_info.p[0].value = slice_cstr(type);
        i = strspn(s->label, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        if (i == 3 && s->label[3] >= '0' && s->label[3] <= '9') { /* EIN123 flies for EIN */
            r.u.plane_info.count = 2;
            r.u.plane_info.p[1].key = slice_cstr("AIRLINE");
            r.u.plane_info.p[1].value = slice_make(s->label, 3);
        }
        if (v2s_find(s->srv, m->u.pir.from) != NULL)
            (void)v2s_deliver(s->srv, m->u.pir.from, &r);
        else
            v2s_bridge_send(s, &r);
        return;
    }
    case V2_MSG_FLIGHT_PLAN: amended(p, &m->u.fp); return;
    case V2_MSG_SQUAWK_ASSIGN: {
        char code[5];
        unsigned c = m->u.squawk.code;
        code[0] = (char)('0' + (c >> 9 & 7u));
        code[1] = (char)('0' + (c >> 6 & 7u));
        code[2] = (char)('0' + (c >> 3 & 7u));
        code[3] = (char)('0' + (c & 7u));
        code[4] = '\0';
        entered(p, V2_ATC_BEACON, slice_cstr(code));
        done_to(b, &x, SB_N_SQUAWK, m->u.squawk.from, s, &who);
        x.text = code;
        notice(ss, V2_SBX_R_NOTICE, p->id, &x);
        return;
    }
    default: return; /* handoffs and pointouts are between controllers */
    }
}

static void on_closed(v2s_sess *s, const char *why)
{
    sb_plane *p = s->owner;
    if (!s->srv->stopping) /* someone's doing, not the end of everything */
        log_info(TE(server_sweatbox_log_removed), s->label, why ? why : "");
    sb_gone(&p->ss->gone, ++p->ss->seq, V2_SBX_K_GONE, s->id, 0, "");
    p->s = NULL; /* the next sync takes it out of the simulation */
    p->ss->more = 1;
}

/* ---- the desk ------------------------------------------------------------------------------- */

static void desk_open(sbox *b)
{
    world_info in;
    if (b->desk != NULL)
        return;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_OBSERVER;
    in.rating = 1;
    v2s_strcpy(in.label, sizeof in.label, SB_DESK_LABEL);
    v2s_strcpy(in.real_name, sizeof in.real_name, "Sweatbox");
    b->desk = v2s_virtual_open(b->v, &desk_ops, b, &in);
}

static void desk_close(sbox *b)
{
    if (b->desk != NULL)
        v2s_virtual_close(b->desk, V2_UNBIND_LOGOFF, TE(server_sweatbox_log_desk_closed));
    b->desk = NULL;
}

static void desk_message(v2s_sess *s, const v2_msg *m)
{
    sbox *b = s->owner;
    sb_client *c;
    sb_ask a;
    if (m->type == V2_MSG_QUERY) {
        reply_query(s, m);
        return;
    }
    if (m->type != V2_MSG_TEXT || m->u.text.from == 0 || (c = sb_client_get(b, m->u.text.from)) == NULL)
        return;
    memset(&a, 0, sizeof a);
    a.way = SB_WAY_DESK;
    if (sb_submit(b, c, &a, m->u.text.text) != 0)
        sb_private(b, s, c->id, TL(c->lang, server_sweatbox_queue_full_chat));
}

static void desk_away(sbox *b)
{
    b->desk_away = 1;
    b->desk_again = b->v->now_ms + DESK_AGAIN_MS;
}

static void desk_closed(v2s_sess *s, const char *why)
{
    sbox *b = s->owner;
    if (!s->srv->stopping)
        log_info(TE(server_sweatbox_log_desk_removed), s->label, why ? why : "", DESK_AGAIN_MS / 1000u);
    b->desk = NULL;
    desk_away(b);
}

int v2s_sbx_call(v2srv *v, uint64_t from, slice label, slice text)
{
    sbox *b = v->sbx;
    sb_client who, *c;
    sb_ask a;
    if (b == NULL || b->stopping || b->desk != NULL || b->desk_away || !sb_same_n(label.p, SB_DESK_LABEL, label.n) ||
        v->cfg.sweatbox == V2SRV_SBX_OFF)
        return 0;
    memset(&who, 0, sizeof who);
    if (!identify(b, from, &who) || (who.max_rating < SB_ADMIN && !b->on))
        return 0;
    b->desk_called = 1;
    b->desk_until = v->now_ms + DESK_CALLED_MS;
    if (text.n == 0) { /* a v2 client looks for it: it has to be there now */
        desk_open(b);
        return 0;
    }
    if ((c = sb_client_get(b, from)) == NULL)
        return 0;
    memset(&a, 0, sizeof a);
    a.way = SB_WAY_DESK;
    (void)sb_submit(b, c, &a, text);
    return 1;
}

int v2s_sbx_radio(v2srv *v, uint64_t from, const uint32_t *khz, size_t n, slice text)
{
    sbox *b = v->sbx;
    sb_sess *ss = NULL, *x;
    sb_client who, *c;
    char line[V2_SBX_LINE_MAX + 1], cs[V2_LABEL_MAX + 1], first[V2_SBX_LINE_MAX + 1];
    const char *rest = line;
    uint32_t on = 0;
    size_t i;
    sb_ask a;
    int to_plane;
    if (b == NULL || !b->on || b->ss == NULL || text.n == 0 || text.n > V2_SBX_LINE_MAX)
        return 0;
    spoken_to(b, from, khz, n, text);
    for (i = 0; i < n && on == 0; i++)
        for (x = b->ss; x; x = x->next)
            if (x->khz == sb_channel_khz(khz[i]))
                on = x->khz;
    if (on == 0)
        return 0;
    memset(&who, 0, sizeof who);
    if (!identify(b, from, &who) || !sb_may_operate(b, &who))
        return 0;
    c = sb_client_find(b, from);
    field(line, sizeof line, text);
    to_plane = sbx_cmd_address(line, cs, sizeof cs, &rest);
    /* Which session: their own if it listens here, else the one with this
     * aircraft, else the first they may steer. */
    for (x = b->ss; x; x = x->next) {
        if (x->khz != on || !sb_may_steer(b, &who, x))
            continue;
        if ((c != NULL && c->cur == x->id) || (to_plane && sbx_sim_find(x->sim, cs) != NULL)) {
            ss = x;
            break;
        }
        if (ss == NULL)
            ss = x;
    }
    if (ss == NULL)
        return 0;
    (void)sbx_cmd_split(rest, first, sizeof first);
    /* Without a callsign: a command if it begins like one, else what
     * instructors say to each other. The same with one when it goes out on
     * other frequencies too. */
    if (!(to_plane && n == 1) && sbx_cmd_read(first, 1, NULL) == NULL)
        return 0;
    if (to_plane && sbx_sim_find(ss->sim, cs) == NULL && (n > 1 || sb_callsign_taken(b, cs))) /* a pilot or a controller, not of a session */
        return 0;
    if ((c = sb_client_get(b, from)) == NULL)
        return 0;
    if (c->cur != ss->id)
        sb_join(b, c, ss);
    memset(&a, 0, sizeof a);
    a.way = SB_WAY_RADIO;
    a.khz = on;
    c->radio_khz = on;
    (void)sb_submit(b, c, &a, text);
    return 1;
}

int v2s_sbx_message(v2s_sess *s, const v2_msg *m)
{
    sbox *b = s->srv->sbx;
    sb_client *c;
    if (b == NULL || (m->type != V2_MSG_SWEATBOX_COMMAND && m->type != V2_MSG_SWEATBOX_FILE))
        return 0;
    c = b->stopping ? NULL : sb_client_get(b, s->id);
    if (c == NULL) {
        v2s_error(s, V2_EC_UNAVAILABLE, m->type, 0, NULL, TL(s->lang, server_sweatbox_busy));
        return 1;
    }
    if (m->type == V2_MSG_SWEATBOX_COMMAND) {
        sb_ask a;
        memset(&a, 0, sizeof a);
        a.way = SB_WAY_V2;
        a.id = m->u.sbx_command.id;
        a.plane = m->u.sbx_command.aircraft;
        if (sb_submit(b, c, &a, m->u.sbx_command.line) != 0)
            sb_reply(b, c, &a, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_queue_full));
    } else {
        sb_on_file(b, c, &m->u.sbx_file);
    }
    return 1;
}

void v2s_sbx_language(v2s_sess *s)
{
    sbox *b = s->srv->sbx;
    sb_client *c = b != NULL ? sb_client_find(b, s->id) : NULL;
    sb_sess *ss;
    if (c == NULL)
        return;
    c->lang = s->lang;
    if ((ss = sb_sess_find(b, c->cur)) != NULL)
        sim_language(ss, c);
}

int v2s_sbx_piece(const v2s_sess *s, const v2_msg *m)
{
    sbox *b = s->srv->sbx;
    sb_client *c;
    if (b == NULL || b->stopping || m->type != V2_MSG_SWEATBOX_FILE || m->u.sbx_file.op != V2_SBX_OP_PUT)
        return 0;
    c = sb_client_find(b, s->id);
    return c != NULL && sb_may_operate(b, c) && sb_piece_take(b, c);
}

/* ---- on and off ------------------------------------------------------------------------------- */

static void everything_again(sbox *b)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        b->cl[i]->full = 1;
}

static void apply(sbox *b)
{
    int mode = b->v->cfg.sweatbox;
    int want = mode == V2SRV_SBX_ON || (mode == V2SRV_SBX_AUTO && b->stored_on);
    if (!b->ready || b->stopping || b->v->cfg.hold)
        return;
    if (!want)
        b->coming = 0;
    if (want == b->on)
        return;
    if (want) {
        b->on = 1;
        b->desk_away = 0;
        log_info(TE(server_sweatbox_log_on), b->min_rating, b->v->cfg.sweatbox_sessions, b->v->cfg.sweatbox_total);
        sb_lib_bring_back(b);
    } else {
        sb_notice x;
        memset(&x, 0, sizeof x);
        x.what = SB_N_OFF;
        sb_lib_put_away(b);
        while (b->ss)
            sb_sess_close(b, b->ss, &x);
        b->on = 0;
        b->desk_until = b->v->now_ms + DESK_CALLED_MS; /* whoever switched it off by text reads the answer */
        log_info(TE(server_sweatbox_log_off));
    }
    everything_again(b);
}

int sb_switch(sbox *b, int on)
{
    b->stored_on = on != 0;
    apply(b);
    return b->on == (on != 0);
}

void sb_set_rating(sbox *b, int rating)
{
    if (b->v->cfg.sweatbox_min_rating > 0)
        rating = b->v->cfg.sweatbox_min_rating; /* the option wins */
    if (rating < 1 || rating > SB_ADMIN)
        rating = MIN_RATING;
    if (rating == b->min_rating)
        return;
    b->min_rating = rating;
    everything_again(b);
}

void sb_started(sbox *b)
{
    b->ready = 1;
    apply(b);
}

int v2s_sbx_start(v2srv *v)
{
    sbox *b;
    if (v->cfg.sweatbox == V2SRV_SBX_NONE)
        return 0;
    if (v->cfg.sweatbox_sessions == 0 || v->cfg.sweatbox_sessions > V2SRV_SBX_MAX_SESSIONS ||
        v->cfg.sweatbox_aircraft == 0 || v->cfg.sweatbox_aircraft > V2SRV_SBX_MAX_AIRCRAFT ||
        v->cfg.sweatbox_total == 0 || v->cfg.sweatbox_total > V2SRV_SBX_MAX_TOTAL ||
        v->cfg.sweatbox_lib_mb > V2SRV_SBX_MAX_LIB_MB)
        return -1;
    b = calloc(1, sizeof *b);
    if (b == NULL || (b->files = calloc(SB_ALL_SLOTS, sizeof *b->files)) == NULL) {
        free(b);
        return -1;
    }
    b->v = v;
    buf_init(&b->body, V2_SBX_BODY_MAX);
    buf_init(&b->lines, 256u * 1024u);
    b->min_rating = v->cfg.sweatbox_min_rating > 0 ? v->cfg.sweatbox_min_rating : MIN_RATING;
    b->next_second = v->now_ms;
    b->field_max = SB_LAYOUT_BYTES;
    b->seq = 1;
    v->sbx = b;
    sb_lib_index(b); /* then it is ready, and on if it is to be */
    return 0;
}

void v2s_sbx_put_away(v2srv *v)
{
    if (v->sbx != NULL && v->sbx->on && !v->sbx->stopping)
        sb_lib_put_away(v->sbx);
}

int v2s_sbx_putting_away(const v2srv *v)
{
    return v->sbx != NULL && (v->sbx->writes.busy || v->sbx->writes.first != NULL);
}

void v2s_sbx_drain(v2srv *v)
{
    sbox *b = v->sbx;
    sb_sess *ss;
    if (b == NULL || b->stopping)
        return;
    a32_store(&b->quit, 1); /* a file that is being written could take longer than a stop may */
    if (b->on)
        sb_lib_put_away(b);
    b->stopping = 1; /* nothing moves or obeys from here on */
    for (ss = b->ss; ss; ss = ss->next) {
        sbx_sim_state st;
        sbx_sim_get_state(ss->sim, &st);
        ss->ran = !st.paused;
        sbx_sim_set_paused(ss->sim, 1);
    }
}

void v2s_sbx_opened(v2srv *v)
{
    v->sbx_due = 0;
    if (v->sbx != NULL)
        apply(v->sbx);
}

void v2s_sbx_listen(v2srv *v)
{
    if (v->sbx != NULL && !v->sbx->stopping)
        sb_commands(v->sbx);
}

#define COMING_MS 4000 /* no longer than that is the door shut for them */

int v2s_sbx_coming(v2srv *v)
{
    sbox *b = v->sbx;
    const sb_sess *ss;
    if (b == NULL || b->coming == 0)
        return 0;
    for (ss = b->ss; ss != NULL && !ss->more; ss = ss->next) {
    }
    if ((b->coming == 2 && ss == NULL) || b->stopping || v2_time_diff(v2s_now_ms(v), b->coming_ms) >= COMING_MS) {
        b->coming = 0;
        v2s_plane_ids_forget(v);
    }
    return b->coming != 0;
}

void v2s_sbx_free(v2srv *v)
{
    sbox *b = v->sbx;
    sb_sess *ss;
    if (b == NULL)
        return;
    while (b->ncl > 0) {
        sb_client *c = b->cl[--b->ncl];
        client_free(b, c);
    }
    while ((ss = b->ss) != NULL) {
        while (ss->npl > 0)
            plane_free(ss->pl[--ss->npl]); /* their virtual sessions are closed */
        b->ss = ss->next;
        sb_sess_free(ss);
    }
    while (b->writes.first != NULL || b->reads.first != NULL) { /* never begun */
        sb_lane *l = b->writes.first != NULL ? &b->writes : &b->reads;
        sb_job *j = l->first;
        l->first = j->next;
        sb_job_free(j);
    }
    sb_moved_free(b->moved, b->nmoved);
    free(b->trainers);
    sb_apt_stop(b);
    while (b->nacc > 0)
        free(b->acc[--b->nacc]);
    free(b->acc);
    free(b->cl);
    free(b->files);
    buf_free(&b->body);
    buf_free(&b->lines);
    free(b);
    v->sbx = NULL;
}

/* ---- time ------------------------------------------------------------------------------------ */

/* For sbx_sim_step_some: u is the time (us) to stop at. */
static int time_left(void *u)
{
    return loop_now_us() < *(const long long *)u;
}

/* Nobody is on the server: the time of its sessions stands still, though none
 * of them is paused, and goes on by itself when somebody comes
 * (docs/sweatbox.md). What is there is told as standing still; new aircraft
 * still get their place on the network. */
static void sess_stands(sb_sess *ss, uint32_t now)
{
    if (v2_time_diff(now, ss->due) >= 0) {
        ss->due = now;
        sync(ss, 2);
        ss->due = now + SBX_STEP_MS;
    } else if (ss->more) {
        sb_sync(ss);
    }
}

/* That time does not count for SB_IDLE_PAUSE_MS: "away while others are here". */
static void not_alone(sbox *b)
{
    uint32_t now = b->v->now_ms;
    sb_sess *ss;
    for (ss = b->ss; ss; ss = ss->next) {
        uint32_t from = v2_time_diff(ss->alone_ms, b->empty_ms) > 0 ? ss->alone_ms : b->empty_ms;
        ss->alone_ms += now - from;
    }
    b->empty_ms = now;
}

void v2s_sbx_empty(v2srv *v)
{
    sbox *b = v->sbx;
    sb_sess *ss;
    if (b == NULL)
        return;
    if (v->empty) {
        b->empty_ms = v->now_ms;
        sb_apt_empty(b);
        return;
    }
    not_alone(b);
    for (ss = b->ss; ss; ss = ss->next)
        ss->due = v->now_ms + ss->id * 37u % SBX_STEP_MS;
}

int v2s_sbx_busy(const v2srv *v)
{
    const sbox *b = v->sbx;
    const sb_sess *ss;
    if (b == NULL || b->stopping)
        return 0;
    if (b->index_job || b->ncl > 0 || b->writes.busy || b->writes.first != NULL || b->reads.busy ||
        b->reads.first != NULL || (b->desk == NULL && (b->on || b->desk_called) && !b->desk_away))
        return 1;
    for (ss = b->ss; ss; ss = ss->next)
        if (ss->more || ss->saving)
            return 1;
    return 0;
}

static uint64_t sooner(uint64_t most_ms, int32_t left)
{
    return left <= 0 ? 0 : (uint64_t)left < most_ms ? (uint64_t)left : most_ms;
}

uint64_t v2s_sbx_due_in(const v2srv *v, uint64_t most_ms)
{
    const sbox *b = v->sbx;
    const sb_sess *ss;
    uint64_t now;
    int32_t apts;
    if (b == NULL || b->stopping)
        return most_ms;
    for (ss = b->ss; ss; ss = ss->next) {
        int32_t left = SB_IDLE_CLOSE_MS - v2_time_diff(v->now_ms, ss->used_ms);
        if (ss->save_tries > 0 && sbx_sim_count(ss->sim) > 0 && v2_time_diff(ss->save_at, v->now_ms) > left)
            left = v2_time_diff(ss->save_at, v->now_ms);
        most_ms = sooner(most_ms, left);
    }
    if ((apts = sb_apt_due_in(b, v->now_ms)) >= 0)
        most_ms = sooner(most_ms, apts);
    if (b->index_again && (now = v2s_clock_us(v)) + most_ms * 1000u > b->next_index_us)
        most_ms = b->next_index_us > now ? (b->next_index_us - now + 999u) / 1000u : 0;
    if (!b->on && b->desk != NULL)
        most_ms = sooner(most_ms, v2_time_diff(b->desk_until, v->now_ms));
    if (b->desk_away)
        most_ms = sooner(most_ms, v2_time_diff(b->desk_again, v->now_ms));
    return most_ms;
}

/* One session's steps that are due; until (us) is the end of this tick's
 * time for all of them. Commands that are due come before a step: each session
 * has a share of the time for them, so that one with many of them (a scenario
 * that just came) does not hold up the others. While there are more its time
 * stands still. A session with such commands whose turn comes when there is no
 * time left waits for the next tick: there may be many, and none is short. */
static void sess_run(sbox *b, sb_sess *ss, long long until)
{
    v2srv *v = b->v;
    uint32_t now = v->now_ms;
    sbx_sim_state st;
    long long own = loop_now_us() + SB_STEP_BUDGET_US / (long long)(b->nss > 0 ? b->nss : 1);
    int32_t late;
    size_t i;
    unsigned n = 0;
    int stands = 0;
    if (loop_now_us() >= until && sbx_sim_due(ss->sim) > 0)
        return;
    if (own > until)
        own = until;
    sbx_sim_set_utc(ss->sim, (int)(v2s_wall_ms(v) / 1000 % 86400)); /* for commands that are due */
    sbx_sim_get_state(ss->sim, &st);
    if (ss->skip_steps > 0) {
        /* Forward in time, as fast as there is time for it. */
        while (ss->skip_steps > 0 && (n == 0 || loop_now_us() < until)) {
            if (!sbx_sim_step_some(ss->sim, time_left, &own))
                break;
            ss->skip_steps--;
            b->st.steps++;
            n++;
        }
        ss->due = now;
        if (ss->skip_steps == 0) {
            if (ss->skip_unpaused)
                sbx_sim_set_paused(ss->sim, 1);
            ss->skip_unpaused = 0;
            sb_skipped(b, ss);
        }
        for (i = 0; i < ss->npl; i++)
            ss->pl[i]->jump = 1;
    }
    late = v2_time_diff(now, ss->due);
    if (late < 0) {
        if (ss->more)
            sb_sync(ss);
        return;
    }
    if (late > MAX_LATE_MS) {
        if (!st.paused)
            b->st.late_ms += (unsigned)late;
        ss->due = now;
        stands = 1;
    }
    for (n = 0; n < 3u && v2_time_diff(now, ss->due) >= 0; n++) {
        int done;
        if (n > 0 && loop_now_us() >= until)
            break; /* the next tick catches up */
        done = sbx_sim_step_some(ss->sim, time_left, &own);
        if (done && !st.paused)
            b->st.steps++;
        sbx_sim_get_state(ss->sim, &st);
        sync(ss, !done && !stands ? 0 : st.paused || !done ? 2 : 1);
        if (!done)
            break;
        ss->due += SBX_STEP_MS;
    }
}

/* Is there an operator who hears what it says? One who just came back may
 * not have been told yet which session this is. */
static int listening(const sbox *b, const sb_sess *ss)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->cur == ss->id && b->cl[i]->q == NULL)
            return 1;
    return 0;
}

static void idle_close(sbox *b, sb_sess *ss)
{
    sb_notice x;
    memset(&x, 0, sizeof x);
    x.what = SB_N_ALONE;
    sb_lib_forget(b, ss);
    sb_sess_close(b, ss, &x);
}

static void not_saved(sbox *b, sb_sess *ss, const char *err)
{
    if (ss->save_tries == 0) /* said once: it is tried again and again */
        log_warn(TE(server_sweatbox_log_session_stays), (unsigned)ss->id, ss->name, ss->owner, err);
    ss->save_at = b->v->now_ms + (SB_SAVE_AGAIN_MS << ss->save_tries);
    ss->save_tries = (uint8_t)(ss->save_tries + (ss->save_tries < SB_SAVE_DOUBLED));
    ss->save_tell = 1;
}

/* Nobody was there for an hour. It is not lost: it closes when it is in its
 * owner's library, and stays as long as it is not. 1: it is closed. */
static int idle_over(sbox *b, sb_sess *ss)
{
    char err[SB_WHY_MAX];
    if (sbx_sim_count(ss->sim) == 0) {
        idle_close(b, ss);
        return 1;
    }
    if (ss->saving || (ss->save_tries > 0 && v2_time_diff(b->v->now_ms, ss->save_at) < 0))
        return 0;
    if (sb_lib_autosave(b, ss, err, sizeof err) == 0)
        ss->saving = 1;
    else
        not_saved(b, ss, err);
    return 0;
}

void sb_autosaved(sbox *b, uint32_t id, int ok, const char *err)
{
    sb_sess *ss = sb_sess_find(b, id);
    if (ss == NULL || b->stopping)
        return;
    ss->saving = 0;
    if (!ok)
        not_saved(b, ss, err);
    else if (v2_time_diff(b->v->now_ms, ss->used_ms) >= SB_IDLE_CLOSE_MS) /* nobody came in the meantime */
        idle_close(b, ss);
}

/* ---- real weather ------------------------------------------------------------------------------ */

#define WX_AGAIN_MS (10 * 60000) /* most stations report every half hour or hour, and at once when it changes much */

typedef struct {
    sbox *b;
    uint32_t id, n;          /* the session's, and which of its requests */
    char icao[16];
} wx_req;

static void wx_answer(void *ud, const char *text)
{
    wx_req *q = ud;
    sb_sess *ss = q->b->stopping ? NULL : sb_sess_find(q->b, q->id);
    if (ss != NULL && ss->wx_wait == q->n) {
        ss->wx_wait = 0;
        if (text != NULL)
            sbx_sim_wind_report(ss->sim, q->icao, slice_cstr(text), v2s_unix_ms(q->b->v) / 1000);
    }
    free(q);
}

/* Asks for one report, if one is due. */
static void wx_ask(sbox *b, sb_sess *ss, const sbx_wind_need *need)
{
    struct sb_wx *old = NULL;
    uint32_t now = b->v->now_ms;
    size_t i, k;
    wx_req *q;
    for (i = 0; i < need->nstation; i++) {
        old = &ss->wx[0];
        for (k = 0; k < sizeof ss->wx / sizeof ss->wx[0]; k++) {
            struct sb_wx *x = &ss->wx[k];
            if (strcmp(x->icao, need->station[i]) == 0) {
                old = x;
                break;
            }
            if (old->icao[0] != '\0' && (x->icao[0] == '\0' || v2_time_diff(x->at_ms, old->at_ms) < 0))
                old = x;
        }
        if (k == sizeof ss->wx / sizeof ss->wx[0] || v2_time_diff(now, old->at_ms) >= WX_AGAIN_MS)
            break;
    }
    if (i == need->nstation || (q = calloc(1, sizeof *q)) == NULL)
        return;
    v2s_strcpy(old->icao, sizeof old->icao, need->station[i]);
    old->at_ms = now;
    q->b = b;
    q->id = ss->id;
    q->n = ss->wx_wait = ++b->wx_n != 0 ? b->wx_n : ++b->wx_n;
    v2s_strcpy(q->icao, sizeof q->icao, need->station[i]);
    b->v->cfg.metar(b->v->cfg.metar_ctx, q->icao, wx_answer, q); /* it may answer at once */
}

/* Gives a session the weather it wants. */
static void weather(sbox *b, sb_sess *ss)
{
    const v2srv_config *c = &b->v->cfg;
    sbx_wind_need need;
    int k;
    if (c->winds == NULL || !sbx_sim_wind_need(ss->sim, v2s_unix_ms(b->v) / 1000, &need))
        return;
    for (k = 0; k < 2 && need.at[k] != 0; k++) {
        const sbx_windgrid *g = NULL;
        int rc = c->winds(c->winds_ctx, need.at[k], &g);
        if (rc > 0)
            sbx_sim_wind_grid(ss->sim, g);
        else if (rc < 0)
            sbx_sim_wind_missing(ss->sim);
        sbx_windgrid_drop(g);
    }
    if (c->metar != NULL && ss->wx_wait == 0)
        wx_ask(b, ss, &need);
}

static void each_second(sbox *b)
{
    v2srv *v = b->v;
    uint32_t now = v->now_ms;
    sb_sess *ss, *next;
    size_t i;
    for (i = b->ncl; i > 0; i--) {
        sb_client *c = b->cl[i - 1u];
        int may;
        if (!identify(b, c->id, c)) {
            client_remove(b, i - 1u);
            continue;
        }
        may = sb_may_operate(b, c);
        if (may != c->was_may) {
            c->was_may = (uint8_t)may;
            c->full = 1;
        }
        if (!c->watch && c->q == NULL && c->cur == 0 && !c->storing && c->up.p == NULL && c->gets == 0 &&
            c->out == NULL) {
            client_remove(b, i - 1u); /* asked something once */
            continue;
        }
        if ((ss = sb_sess_find(b, c->cur)) != NULL) {
            if (sb_may_steer(b, c, ss))
                ss->used_ms = ss->alone_ms = now;
            else
                sb_join(b, c, NULL); /* no longer allowed */
        }
    }
    accounts_forget(b);
    sb_uploads_expire(b);
    if (v->empty)
        not_alone(b);
    for (ss = b->ss; ss; ss = next) {
        int32_t idle = v2_time_diff(now, ss->used_ms), alone = v2_time_diff(now, ss->alone_ms);
        sbx_sim_state st;
        sb_notice x;
        next = ss->next;
        sbx_sim_get_state(ss->sim, &st);
        kinds_tell(ss, now);
        memset(&x, 0, sizeof x);
        if (ss->unsaid > 0) {
            x.what = SB_N_LEFT_OUT;
            x.n = ss->unsaid;
            ss->unsaid = 0;
            sb_tell(ss, V2_SBX_R_NOTICE, NULL, &x);
        }
        if (idle >= SB_IDLE_CLOSE_MS && idle_over(b, ss))
            continue;
        if (idle >= 2 * SB_IDLE_CLOSE_MS) /* the clock of milliseconds goes round after weeks */
            ss->used_ms = now - (uint32_t)SB_IDLE_CLOSE_MS;
        if (idle < SB_IDLE_PAUSE_MS) {
            ss->save_tries = 0;
            weather(b, ss);
        }
        if (idle < SB_IDLE_PAUSE_MS && ss->idle_paused && listening(b, ss)) {
            ss->idle_paused = 0;
            x.what = SB_N_PAUSED;
            if (st.paused)
                sb_tell(ss, V2_SBX_R_NOTICE, NULL, &x);
        }
        if (idle < SB_IDLE_PAUSE_MS && ss->save_tell && listening(b, ss)) {
            ss->save_tell = 0;
            x.what = SB_N_UNSAVED;
            sb_tell(ss, V2_SBX_R_NOTICE, NULL, &x);
        }
        if (alone >= 2 * SB_IDLE_CLOSE_MS)
            ss->alone_ms = now - (uint32_t)SB_IDLE_CLOSE_MS;
        if (alone >= SB_IDLE_PAUSE_MS && !st.paused) {
            sbx_sim_set_paused(ss->sim, 1);
            ss->idle_paused = 1;
            log_info(TE(server_sweatbox_log_session_paused), (unsigned)ss->id);
        }
        sb_sess_changed(ss);
    }
    if (b->index_again && !b->index_job && v2s_clock_us(v) >= b->next_index_us)
        sb_lib_index(b);
    if (!b->on && b->desk != NULL && v2_time_diff(now, b->desk_until) >= 0)
        desk_close(b);
}

void v2s_sbx_step(v2srv *v)
{
    sbox *b = v->sbx;
    long long t0, until;
    sb_sess *ss;
    size_t i;
    if (b == NULL || b->stopping)
        return;
    if (v->sbx_due)
        v2s_sbx_opened(v);
    if (b->desk_away && v2_time_diff(v->now_ms, b->desk_again) >= 0)
        b->desk_away = 0;
    if (b->desk == NULL && (b->on || b->desk_called) && !b->desk_away) {
        desk_open(b);
        if (b->desk == NULL)
            desk_away(b);
    }
    b->desk_called = 0;
    until = b->ss != NULL ? loop_now_us() + SB_TICK_BUDGET_US : 0;
    sb_apt_step(b);
    sb_commands(b);
    if (b->ss != NULL && v->empty) {
        for (ss = b->ss; ss; ss = ss->next)
            sess_stands(ss, v->now_ms);
    } else if (b->ss != NULL) {
        t0 = loop_now_us();
        if (until > t0 + SB_STEP_BUDGET_US)
            until = t0 + SB_STEP_BUDGET_US;
        if (until < t0 + SB_STEP_LEAST_US)
            until = t0 + SB_STEP_LEAST_US;
        b->step_turn = (b->step_turn + 1u) % (uint32_t)b->nss;
        for (ss = b->ss, i = 0; ss; ss = ss->next, i++)
            if (i >= b->step_turn)
                sess_run(b, ss, until);
        for (ss = b->ss, i = 0; i < b->step_turn && ss != NULL; ss = ss->next, i++)
            sess_run(b, ss, until);
        b->st.step_ms = (double)(loop_now_us() - t0) / 1000.0;
        b->st.busy_ms += b->st.step_ms;
        if (b->st.step_ms > b->st.step_ms_max)
            b->st.step_ms_max = b->st.step_ms;
    }
    if (v2_time_diff(v->now_ms, b->next_second) >= 0) {
        b->next_second = v->now_ms + 1000u;
        each_second(b);
    }
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->watch || b->cl[i]->out != NULL)
            sb_view(b, b->cl[i]);
}

/* ---- for the rest of the server ------------------------------------------------------------- */

void v2srv_get_sweatbox(v2srv *v, int scrape, v2srv_sweatbox_stats *out)
{
    sbox *b = v != NULL ? v->sbx : NULL;
    sb_sess *ss;
    memset(out, 0, sizeof *out);
    if (b == NULL)
        return;
    *out = b->st;
    if (scrape)
        b->st.step_ms_max = 0.0;
    out->have = 1;
    out->on = b->on;
    out->forced = v->cfg.sweatbox != V2SRV_SBX_AUTO;
    out->min_rating = b->min_rating;
    out->sessions = b->nss;
    for (ss = b->ss; ss; ss = ss->next) {
        sbx_sim_state st;
        sbx_sim_get_state(ss->sim, &st);
        out->running += !st.paused && !v->empty;
        out->due += sbx_sim_due(ss->sim);
    }
    out->aircraft = b->planes;
    out->clients = b->ncl;
    out->files = sb_lib_count(b, &out->file_bytes);
}

void v2srv_config_changed(v2srv *v, const char *key)
{
    sbox *b = v != NULL ? v->sbx : NULL;
    if (v != NULL && (key == NULL || strcmp(key, V2SRV_KILLED_ROWS) == 0))
        v2s_killed_again(v);
    if (b == NULL || (key != NULL && strncmp(key, "sweatbox.", 9) != 0))
        return;
    b->index_again = 1; /* within a few seconds: a file is many rows */
}
