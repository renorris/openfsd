/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Shared display records and flight plan rules (nasrec.h). */
#include "atc/nasrec.h"

#include <string.h>

#include "core/msgpack.h"

#define VERSION 1

/* ---- helpers --------------------------------------------------------------------------- */

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void put_opt_int(buf *b, int v)
{
    if (v < 0)
        mp_nil(b);
    else
        mp_int(b, v);
}

static int rd_opt_int(mp_reader *m, int64_t max, int16_t *out)
{
    int64_t v;
    int k = mp_read_nil_opt(m);
    if (k < 0)
        return -1;
    if (k == 1) {
        *out = -1;
        return 0;
    }
    if (mp_read_int(m, 0, max, &v) != 0)
        return -1;
    *out = (int16_t)v;
    return 0;
}

static int rd_u8(mp_reader *m, uint8_t *out)
{
    int64_t v;
    int b;
    if (mp_peek(m) == MP_T_BOOL) {
        if (mp_read_bool(m, &b) != 0)
            return -1;
        *out = (uint8_t)(b != 0);
        return 0;
    }
    if (mp_read_int(m, 0, 255, &v) != 0)
        return -1;
    *out = (uint8_t)v;
    return 0;
}

static int rd_u32(mp_reader *m, uint32_t *out)
{
    uint64_t u;
    if (mp_read_u64(m, &u) != 0 || u > 0xffffffffu)
        return -1;
    *out = (uint32_t)u;
    return 0;
}

/* The version, and the element count (at least min). */
static int rd_head(mp_reader *m, slice v, uint32_t min, uint32_t *n)
{
    int64_t ver;
    mp_reader_init(m, v.p, v.n);
    if (mp_read_array(m, n) != 0 || *n < min || mp_read_int(m, 0, 255, &ver) != 0 || ver != VERSION)
        return -1;
    return 0;
}

/* Elements past the known ones: kept as they came (dropped if too big). */
static int rd_tail(mp_reader *m, uint32_t n, uint32_t known, nas_rec_tail *t)
{
    size_t start = m->off;
    uint32_t i;
    memset(t, 0, sizeof *t);
    for (i = known; i < n; i++)
        if (mp_skip(m) != 0)
            return -1;
    if (n > known && m->off - start <= sizeof t->p) {
        t->n = n - known;
        t->len = m->off - start;
        memcpy(t->p, m->p + start, t->len);
    }
    return 0;
}

static void put_head(buf *b, uint32_t known, const nas_rec_tail *t)
{
    mp_array(b, known + (t ? t->n : 0u));
    mp_int(b, VERSION);
}

static void put_tail(buf *b, const nas_rec_tail *t)
{
    if (t != NULL && t->n > 0)
        buf_put(b, t->p, t->len);
}

int nas_ms_after(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

/* ---- NAS_TRACK ---------------------------------------------------------------------- */

#define TRACK_FIELDS 15u              /* what every version writes */
#define TRACK_FIELDS_6D 31u           /* and the STARS fields 6d appended */
#define TRACK_FIELDS_6E 32u           /* and the automation's */
#define TRACK_FIELDS_6F 34u           /* and ERAM's */

void nas_trackrec_init(nas_trackrec *r)
{
    memset(r, 0, sizeof *r);
    r->cera = r->local = r->proc = -1;
    r->rep_alt = -1;
    r->dup_ok = -1;
}

void nas_sp_undo(nas_trackrec *r, int which, const char *cur, const char *entry, char *out, size_t cap)
{
    int w = which ? 1 : 0;
    if (r->sp_has[w] && strcmp(r->sp_last[w], entry) == 0) {
        /* the same entry again: what was there before it */
        copy_str(out, cap, r->sp_before[w]);
        r->sp_has[w] = 0;
        r->sp_last[w][0] = r->sp_before[w][0] = '\0';
        return;
    }
    r->sp_has[w] = 1;
    copy_str(r->sp_last[w], sizeof r->sp_last[w], entry);
    copy_str(r->sp_before[w], sizeof r->sp_before[w], cur);
    copy_str(out, cap, entry);
}

void nas_put_trackrec(buf *b, const nas_trackrec *r)
{
    put_head(b, TRACK_FIELDS_6F, &r->tail);
    mp_uint(b, r->at_ms);
    put_opt_int(b, r->cera);
    put_opt_int(b, r->local);
    put_opt_int(b, r->proc);
    mp_str(b, r->heading);
    mp_str(b, r->speed);
    mp_str(b, r->text);
    mp_bool(b, r->sp1_cleared);
    mp_uint(b, r->ho_from);
    mp_uint(b, r->ho_to);
    mp_uint(b, r->ho_at_ms);
    mp_str(b, r->act_dep);
    mp_str(b, r->pad);
    mp_str(b, r->pad_under);
    put_opt_int(b, r->rep_alt);
    mp_bool(b, r->modec_off);
    mp_bool(b, r->ca_off);
    mp_int(b, r->dup_ok);
    mp_uint(b, r->spcs);
    mp_uint(b, r->gleader);
    {
        uint8_t i;
        mp_array(b, r->nfql);
        for (i = 0; i < r->nfql; i++)
            mp_str(b, r->fql[i]);
    }
    mp_uint(b, r->rd_by);
    mp_uint(b, r->rd_to);
    mp_bool(b, r->sp_has[0]);
    mp_str(b, r->sp_last[0]);
    mp_str(b, r->sp_before[0]);
    mp_bool(b, r->sp_has[1]);
    mp_str(b, r->sp_last[1]);
    mp_str(b, r->sp_before[1]);
    mp_bool(b, r->req_shown);
    mp_uint(b, r->sprules);
    mp_bool(b, r->ho_forced);
    mp_uint(b, r->hsf_ms);
    put_tail(b, &r->tail);
}

/* The fields 6d appended. */
static int rd_track_6d(mp_reader *m, nas_trackrec *r)
{
    int64_t v;
    uint32_t k, i;
    if (rd_opt_int(m, 1000, &r->rep_alt) != 0 || rd_u8(m, &r->modec_off) != 0 || rd_u8(m, &r->ca_off) != 0 ||
        mp_read_int(m, -1, 07777, &v) != 0)
        return -1;
    r->dup_ok = (int32_t)v;
    if (mp_read_int(m, 0, 0xffff, &v) != 0)
        return -1;
    r->spcs = (uint16_t)v;
    if (mp_read_int(m, 0, 9, &v) != 0 || mp_read_array(m, &k) != 0)
        return -1;
    r->gleader = (uint8_t)v;
    for (i = 0; i < k; i++) {
        char id[NAS_FQL_ID];
        if (mp_read_cstr(m, id, sizeof id) != 0)
            return -1;
        if (r->nfql < NAS_FQL_MAX && id[0])
            copy_str(r->fql[r->nfql++], sizeof r->fql[0], id);
    }
    if (mp_read_u64(m, &r->rd_by) != 0 || mp_read_u64(m, &r->rd_to) != 0)
        return -1;
    for (i = 0; i < 2; i++)
        if (rd_u8(m, &r->sp_has[i]) != 0 || mp_read_cstr(m, r->sp_last[i], sizeof r->sp_last[i]) != 0 ||
            mp_read_cstr(m, r->sp_before[i], sizeof r->sp_before[i]) != 0)
            return -1;
    return rd_u8(m, &r->req_shown);
}

int nas_read_trackrec(slice v, nas_trackrec *r)
{
    mp_reader m;
    uint32_t n;
    nas_trackrec_init(r);
    if (rd_head(&m, v, TRACK_FIELDS, &n) != 0)
        return -1;
    if (rd_u32(&m, &r->at_ms) != 0 || rd_opt_int(&m, 1000, &r->cera) != 0 || rd_opt_int(&m, 1000, &r->local) != 0 ||
        rd_opt_int(&m, 1000, &r->proc) != 0 || mp_read_cstr(&m, r->heading, sizeof r->heading) != 0 ||
        mp_read_cstr(&m, r->speed, sizeof r->speed) != 0 || mp_read_cstr(&m, r->text, sizeof r->text) != 0 ||
        rd_u8(&m, &r->sp1_cleared) != 0 || mp_read_u64(&m, &r->ho_from) != 0 || mp_read_u64(&m, &r->ho_to) != 0 ||
        rd_u32(&m, &r->ho_at_ms) != 0 || mp_read_cstr(&m, r->act_dep, sizeof r->act_dep) != 0 ||
        mp_read_cstr(&m, r->pad, sizeof r->pad) != 0 || mp_read_cstr(&m, r->pad_under, sizeof r->pad_under) != 0)
        return -1;
    r->hsf_ms = r->at_ms; /* an older writer's copy: its fourth line is as new as the copy */
    if (n < TRACK_FIELDS_6D)
        return rd_tail(&m, n, TRACK_FIELDS, &r->tail); /* an older writer's */
    if (rd_track_6d(&m, r) != 0)
        return -1;
    if (n < TRACK_FIELDS_6E)
        return rd_tail(&m, n, TRACK_FIELDS_6D, &r->tail);
    if (rd_u8(&m, &r->sprules) != 0)
        return -1;
    if (n < TRACK_FIELDS_6F)
        return rd_tail(&m, n, TRACK_FIELDS_6E, &r->tail);
    if (rd_u8(&m, &r->ho_forced) != 0 || rd_u32(&m, &r->hsf_ms) != 0)
        return -1;
    return rd_tail(&m, n, TRACK_FIELDS_6F, &r->tail);
}

const char *nas_sp1_visible(const char *wire, const nas_trackrec *r)
{
    return r->pad[0] && strcmp(wire, r->pad) == 0 ? r->pad_under : wire;
}

static int track_6d_same(const nas_trackrec *a, const nas_trackrec *b)
{
    uint8_t i;
    if (a->rep_alt != b->rep_alt || a->modec_off != b->modec_off || a->ca_off != b->ca_off || a->dup_ok != b->dup_ok ||
        a->spcs != b->spcs || a->gleader != b->gleader || a->nfql != b->nfql || a->rd_by != b->rd_by ||
        a->rd_to != b->rd_to || a->req_shown != b->req_shown || a->sprules != b->sprules ||
        a->ho_forced != b->ho_forced)
        return 0;
    for (i = 0; i < a->nfql; i++)
        if (strcmp(a->fql[i], b->fql[i]) != 0)
            return 0;
    for (i = 0; i < 2; i++)
        if (a->sp_has[i] != b->sp_has[i] || strcmp(a->sp_last[i], b->sp_last[i]) != 0 ||
            strcmp(a->sp_before[i], b->sp_before[i]) != 0)
            return 0;
    return 1;
}

int nas_trackrec_same(const nas_trackrec *a, const nas_trackrec *b)
{
    return a->cera == b->cera && a->local == b->local && a->proc == b->proc && strcmp(a->heading, b->heading) == 0 &&
           strcmp(a->speed, b->speed) == 0 && strcmp(a->text, b->text) == 0 && a->sp1_cleared == b->sp1_cleared &&
           a->ho_from == b->ho_from && a->ho_to == b->ho_to && a->ho_at_ms == b->ho_at_ms &&
           strcmp(a->act_dep, b->act_dep) == 0 && strcmp(a->pad, b->pad) == 0 &&
           strcmp(a->pad_under, b->pad_under) == 0 && a->tail.len == b->tail.len &&
           memcmp(a->tail.p, b->tail.p, a->tail.len) == 0 && track_6d_same(a, b);
}

static void fold_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int hsf_same(const nas_trackrec *a, const nas_trackrec *b)
{
    return strcmp(a->heading, b->heading) == 0 && strcmp(a->speed, b->speed) == 0 && strcmp(a->text, b->text) == 0 &&
           strcmp(a->pad, b->pad) == 0 && strcmp(a->pad_under, b->pad_under) == 0;
}

static void hsf_copy(nas_trackrec *to, const nas_trackrec *from)
{
    fold_str(to->heading, sizeof to->heading, from->heading);
    fold_str(to->speed, sizeof to->speed, from->speed);
    fold_str(to->text, sizeof to->text, from->text);
    fold_str(to->pad, sizeof to->pad, from->pad);
    fold_str(to->pad_under, sizeof to->pad_under, from->pad_under);
    to->hsf_ms = from->hsf_ms;
}

void nas_trk_fold_init(nas_trk_fold *f)
{
    memset(f, 0, sizeof *f);
    nas_trackrec_init(&f->out);
    nas_trackrec_init(&f->hsf);
    f->local = -1;
}

void nas_trk_fold_add(nas_trk_fold *f, const nas_trackrec *t, uint64_t writer, int own_artcc)
{
    if (own_artcc) {
        f->local = t->local;
        f->local_found = 1;
    }
    /* 0: this copy never set the fourth line */
    if (!f->found || (t->hsf_ms != 0 && (f->hsf.hsf_ms == 0 || nas_ms_after(t->hsf_ms, f->hsf.hsf_ms) ||
                                         (t->hsf_ms == f->hsf.hsf_ms && writer > f->hsf_writer)))) {
        hsf_copy(&f->hsf, t);
        f->hsf_writer = writer;
    }
    if (!f->found || nas_ms_after(t->at_ms, f->out.at_ms) || (t->at_ms == f->out.at_ms && writer > f->best_writer)) {
        f->out = *t;
        f->best_writer = writer;
    }
    f->found = 1;
}

int nas_trk_fold_end(nas_trk_fold *f, nas_trackrec *out)
{
    *out = f->out;
    if (!f->found)
        return 0;
    hsf_copy(out, &f->hsf);
    out->local = f->local_found ? f->local : -1;
    return 1;
}

void nas_trk_stamp_hsf(const nas_trackrec *cur, nas_trackrec *r, uint32_t now_ms)
{
    nas_trackrec none;
    nas_trackrec_init(&none);
    if (!hsf_same(cur != NULL ? cur : &none, r))
        r->hsf_ms = now_ms != 0 ? now_ms : 1; /* the fourth line changes */
    else
        r->hsf_ms = cur != NULL ? cur->hsf_ms : 0;
}

/* ---- STARS_TCP ----------------------------------------------------------------------- */

#define TCP_FIELDS 12u

void nas_put_tcprec(buf *b, const nas_stars_shared *s, const nas_rec_tail *tail)
{
    put_head(b, TCP_FIELDS, tail);
    mp_str(b, s->tcp_id);
    mp_bool(b, s->force_fdb);
    mp_bool(b, s->highlighted);
    mp_int(b, s->leader);
    mp_bool(b, s->has_query);
    mp_int(b, s->query_s);
    mp_uint(b, s->query_ns);
    mp_bool(b, s->prev_owned);
    mp_int(b, s->tpa_type);
    mp_f64(b, s->tpa_size);
    mp_bool(b, s->recent_po);
    put_tail(b, tail);
}

int nas_read_tcprec(slice v, nas_stars_shared *s, nas_rec_tail *tail)
{
    mp_reader m;
    uint32_t n;
    int64_t x;
    uint8_t q;
    memset(s, 0, sizeof *s);
    if (rd_head(&m, v, TCP_FIELDS, &n) != 0)
        return -1;
    if (mp_read_cstr(&m, s->tcp_id, sizeof s->tcp_id) != 0 || rd_u8(&m, &s->force_fdb) != 0 ||
        rd_u8(&m, &s->highlighted) != 0 || mp_read_int(&m, 1, 9, &x) != 0)
        return -1;
    s->leader = (uint8_t)x;
    if (rd_u8(&m, &q) != 0 || mp_read_i64(&m, &s->query_s) != 0 || rd_u32(&m, &s->query_ns) != 0 ||
        rd_u8(&m, &s->prev_owned) != 0 || mp_read_int(&m, 0, 5, &x) != 0)
        return -1;
    s->has_query = q;
    s->tpa_type = (uint8_t)x;
    if (mp_read_f64(&m, &s->tpa_size) != 0 || rd_u8(&m, &s->recent_po) != 0)
        return -1;
    return rd_tail(&m, n, TCP_FIELDS, tail);
}

int nas_tcprec_same(const nas_stars_shared *a, const nas_stars_shared *b)
{
    return strcmp(a->tcp_id, b->tcp_id) == 0 && a->force_fdb == b->force_fdb && a->highlighted == b->highlighted &&
           a->leader == b->leader && a->has_query == b->has_query && (!a->has_query ||
           (a->query_s == b->query_s && a->query_ns == b->query_ns)) && a->prev_owned == b->prev_owned &&
           a->tpa_type == b->tpa_type && a->tpa_size == b->tpa_size && a->recent_po == b->recent_po;
}

/* ---- STARS_CONSOL ---------------------------------------------------------------------- */

#define CONSOL_FIELDS 3u

void nas_put_consolrec(buf *b, const nas_consolrec *r)
{
    put_head(b, CONSOL_FIELDS, &r->tail);
    mp_str(b, r->to);
    mp_bool(b, r->basic);
    put_tail(b, &r->tail);
}

int nas_read_consolrec(slice v, nas_consolrec *r)
{
    mp_reader m;
    uint32_t n;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, CONSOL_FIELDS, &n) != 0 || mp_read_cstr(&m, r->to, sizeof r->to) != 0 ||
        rd_u8(&m, &r->basic) != 0)
        return -1;
    return rd_tail(&m, n, CONSOL_FIELDS, &r->tail);
}

/* ---- STARS_UNSUP ----------------------------------------------------------------------- */

#define UNSUP_FIELDS 11u

void nas_put_unsuprec(buf *b, const nas_unsuprec *r)
{
    put_head(b, UNSUP_FIELDS, &r->tail);
    mp_str(b, r->aid);
    mp_f64(b, r->lat);
    mp_f64(b, r->lon);
    mp_uint(b, r->owner);
    mp_str(b, r->owner_label);
    mp_uint(b, r->handoff_to);
    mp_str(b, r->sp1);
    mp_str(b, r->sp2);
    put_opt_int(b, r->temp_alt);
    mp_uint(b, r->at_ms);
    put_tail(b, &r->tail);
}

int nas_read_unsuprec(slice v, nas_unsuprec *r)
{
    mp_reader m;
    uint32_t n;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, UNSUP_FIELDS, &n) != 0 || mp_read_cstr(&m, r->aid, sizeof r->aid) != 0 ||
        mp_read_f64(&m, &r->lat) != 0 || mp_read_f64(&m, &r->lon) != 0 || mp_read_u64(&m, &r->owner) != 0 ||
        mp_read_cstr(&m, r->owner_label, sizeof r->owner_label) != 0 || mp_read_u64(&m, &r->handoff_to) != 0 ||
        mp_read_cstr(&m, r->sp1, sizeof r->sp1) != 0 || mp_read_cstr(&m, r->sp2, sizeof r->sp2) != 0 ||
        rd_opt_int(&m, 1000, &r->temp_alt) != 0 || rd_u32(&m, &r->at_ms) != 0)
        return -1;
    if (!(r->lat >= -90.0 && r->lat <= 90.0 && r->lon >= -180.0 && r->lon <= 180.0) || r->aid[0] == '\0')
        return -1;
    return rd_tail(&m, n, UNSUP_FIELDS, &r->tail);
}

/* ---- STARS_LINE -------------------------------------------------------------------------- */

#define LINE_FIELDS 4u

void nas_put_linerec(buf *b, const nas_linerec *r)
{
    put_head(b, LINE_FIELDS, &r->tail);
    mp_uint(b, r->number);
    mp_uint(b, r->at_ms);
    mp_uint(b, r->free_ms);
    put_tail(b, &r->tail);
}

int nas_read_linerec(slice v, nas_linerec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t num;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, LINE_FIELDS, &n) != 0 || mp_read_int(&m, 1, 99, &num) != 0 || rd_u32(&m, &r->at_ms) != 0 ||
        rd_u32(&m, &r->free_ms) != 0)
        return -1;
    r->number = (uint8_t)num;
    return rd_tail(&m, n, LINE_FIELDS, &r->tail);
}

/* ---- STARS_COAST ------------------------------------------------------------------------- */

#define COAST_FIELDS 15u
#define COAST_FIELDS_6H 17u        /* and the writer's timing */

void nas_put_coastrec(buf *b, const nas_coastrec *r)
{
    put_head(b, COAST_FIELDS_6H, &r->tail);
    mp_str(b, r->aid);
    mp_f64(b, r->lat);
    mp_f64(b, r->lon);
    if (r->has_alt)
        mp_int(b, r->alt_ft);
    else
        mp_nil(b);
    mp_uint(b, r->gs_kt);
    mp_f64(b, r->trk_deg);
    mp_uint(b, r->start_ms);
    mp_uint(b, r->owner);
    mp_str(b, r->owner_label);
    mp_uint(b, r->code);
    mp_str(b, r->sp1);
    mp_str(b, r->sp2);
    put_opt_int(b, r->temp_alt);
    mp_str(b, r->voice);
    mp_uint(b, r->list_ms);
    mp_uint(b, r->keep_ms);
    put_tail(b, &r->tail);
}

int nas_read_coastrec(slice v, nas_coastrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t x;
    int k;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, COAST_FIELDS, &n) != 0 || mp_read_cstr(&m, r->aid, sizeof r->aid) != 0 ||
        mp_read_f64(&m, &r->lat) != 0 || mp_read_f64(&m, &r->lon) != 0 || (k = mp_read_nil_opt(&m)) < 0)
        return -1;
    if (k == 0) {
        if (mp_read_int(&m, -2000, 200000, &x) != 0)
            return -1;
        r->has_alt = 1;
        r->alt_ft = (int32_t)x;
    }
    if (mp_read_int(&m, 0, 5000, &x) != 0)
        return -1;
    r->gs_kt = (uint16_t)x;
    if (mp_read_f64(&m, &r->trk_deg) != 0 || rd_u32(&m, &r->start_ms) != 0 || mp_read_u64(&m, &r->owner) != 0 ||
        mp_read_cstr(&m, r->owner_label, sizeof r->owner_label) != 0 || mp_read_int(&m, 0, 0xffff, &x) != 0)
        return -1;
    r->code = (uint16_t)x;
    if (mp_read_cstr(&m, r->sp1, sizeof r->sp1) != 0 || mp_read_cstr(&m, r->sp2, sizeof r->sp2) != 0 ||
        rd_opt_int(&m, 1000, &r->temp_alt) != 0 || mp_read_cstr(&m, r->voice, sizeof r->voice) != 0)
        return -1;
    if (!(r->lat >= -90.0 && r->lat <= 90.0 && r->lon >= -180.0 && r->lon <= 180.0) || r->aid[0] == '\0' ||
        !(r->trk_deg >= 0.0 && r->trk_deg <= 360.0))
        return -1;
    if (n < COAST_FIELDS_6H)
        return rd_tail(&m, n, COAST_FIELDS, &r->tail); /* an older writer's */
    if (rd_u32(&m, &r->list_ms) != 0 || rd_u32(&m, &r->keep_ms) != 0)
        return -1;
    return rd_tail(&m, n, COAST_FIELDS_6H, &r->tail);
}

/* ---- STARS_CA ---------------------------------------------------------------------------- */

#define CA_FIELDS 4u

void nas_put_carec(buf *b, const nas_carec *r)
{
    put_head(b, CA_FIELDS, &r->tail);
    mp_str(b, r->a);
    mp_str(b, r->b);
    mp_uint(b, r->since_ms);
    put_tail(b, &r->tail);
}

int nas_read_carec(slice v, nas_carec *r)
{
    mp_reader m;
    uint32_t n;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, CA_FIELDS, &n) != 0 || mp_read_cstr(&m, r->a, sizeof r->a) != 0 ||
        mp_read_cstr(&m, r->b, sizeof r->b) != 0 || rd_u32(&m, &r->since_ms) != 0 || r->a[0] == '\0' ||
        r->b[0] == '\0')
        return -1;
    return rd_tail(&m, n, CA_FIELDS, &r->tail);
}

/* ---- STARS_ATPA -------------------------------------------------------------------------- */

#define ATPA_FIELDS 5u

void nas_put_atparec(buf *b, const nas_atparec *r)
{
    put_head(b, ATPA_FIELDS, &r->tail);
    mp_str(b, r->lead);
    mp_uint(b, r->sep10);
    mp_uint(b, r->status);
    mp_str(b, r->volume);
    put_tail(b, &r->tail);
}

int nas_read_atparec(slice v, nas_atparec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t x;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, ATPA_FIELDS, &n) != 0 || mp_read_cstr(&m, r->lead, sizeof r->lead) != 0 ||
        mp_read_int(&m, 0, 999, &x) != 0)
        return -1;
    r->sep10 = (uint16_t)x;
    if (mp_read_int(&m, 3, 5, &x) != 0)
        return -1;
    r->status = (uint8_t)x;
    if (mp_read_cstr(&m, r->volume, sizeof r->volume) != 0 || r->lead[0] == '\0')
        return -1;
    return rd_tail(&m, n, ATPA_FIELDS, &r->tail);
}

/* ---- STARS_COORD ----------------------------------------------------------------------- */

#define COORD_FIELDS 9u

void nas_put_coordrec(buf *b, const nas_coordrec *r)
{
    put_head(b, COORD_FIELDS, &r->tail);
    mp_uint(b, r->status);
    mp_str(b, r->text);
    mp_str(b, r->origin);
    mp_str(b, r->exit_fix);
    mp_int(b, r->seq);
    mp_uint(b, r->ack_ms);
    mp_uint(b, r->recall_ms);
    mp_bool(b, r->auto_ack);
    put_tail(b, &r->tail);
}

int nas_read_coordrec(slice v, nas_coordrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t st;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, COORD_FIELDS, &n) != 0 || mp_read_int(&m, 0, NAS_CO_RECALLED, &st) != 0 ||
        mp_read_cstr(&m, r->text, sizeof r->text) != 0 || mp_read_cstr(&m, r->origin, sizeof r->origin) != 0 ||
        mp_read_cstr(&m, r->exit_fix, sizeof r->exit_fix) != 0 || mp_read_i64(&m, &r->seq) != 0 ||
        rd_u32(&m, &r->ack_ms) != 0 || rd_u32(&m, &r->recall_ms) != 0 || rd_u8(&m, &r->auto_ack) != 0)
        return -1;
    r->status = (uint8_t)st;
    return rd_tail(&m, n, COORD_FIELDS, &r->tail);
}

int nas_coord_status(const nas_coordrec *r, uint32_t now, int departed, uint32_t ack_life_ms, uint32_t warn_ms,
                     uint32_t recall_ms, uint32_t *expire_ms)
{
    *expire_ms = 0;
    switch (r->status) {
    case NAS_CO_ACK: {
        uint32_t exp = r->ack_ms + ack_life_ms;
        *expire_ms = exp ? exp : 1u;
        if (!nas_ms_after(exp, now))
            return NAS_CO_VOID;
        if (!departed && !nas_ms_after(exp - warn_ms, now))
            return NAS_CO_WARNING;
        return NAS_CO_ACK;
    }
    case NAS_CO_RECALLED:
        return nas_ms_after(r->recall_ms + recall_ms, now) ? NAS_CO_RECALLED : NAS_CO_UNSENT;
    default: return r->status;
    }
}

/* ---- AUTOTRACK ------------------------------------------------------------------------- */

#define AUTO_FIELDS 2u

void nas_put_autorec(buf *b, const nas_autorec *r)
{
    uint8_t i;
    put_head(b, AUTO_FIELDS, &r->tail);
    mp_array(b, r->n);
    for (i = 0; i < r->n; i++)
        mp_str(b, r->apt[i]);
    put_tail(b, &r->tail);
}

int nas_read_autorec(slice v, nas_autorec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, AUTO_FIELDS, &n) != 0 || mp_read_array(&m, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char id[sizeof r->apt[0]];
        if (mp_read_cstr(&m, id, sizeof id) != 0)
            return -1;
        if (r->n < NAS_AUTOTRACK_MAX && id[0])
            copy_str(r->apt[r->n++], sizeof r->apt[0], id);
    }
    return rd_tail(&m, n, AUTO_FIELDS, &r->tail);
}

static int id_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (n == 0 || n > 7)
        return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9')))
            return 0;
    return 1;
}

int nas_autorec_apply(nas_autorec *r, const char *const *ids, size_t n,
                      int (*same)(void *ctx, const char *a, const char *b), void *ctx)
{
    nas_autorec o = *r;
    size_t i;
    uint8_t k;
    for (i = 0; i < n; i++) {
        const char *id = ids[i];
        int del = id[0] == '-';
        if (strcmp(id, "NONE") == 0) {
            o.n = 0;
            continue;
        }
        if (del)
            id++;
        if (!id_ok(id))
            return -1;
        for (k = 0; k < o.n; k++)
            if (same ? same(ctx, o.apt[k], id) : strcmp(o.apt[k], id) == 0)
                break;
        if (del && k < o.n) {
            memmove(&o.apt[k], &o.apt[k + 1u], sizeof o.apt[0] * (size_t)(o.n - k - 1u));
            o.n--;
        } else if (!del && k == o.n && o.n < NAS_AUTOTRACK_MAX) {
            copy_str(o.apt[o.n++], sizeof o.apt[0], id);
        }
    }
    *r = o;
    return 0;
}

/* ---- ERAM_SECTOR ----------------------------------------------------------------------- */

#define SECTOR_FIELDS 3u

void nas_put_sectorrec(buf *b, const nas_sectorrec *r)
{
    put_head(b, SECTOR_FIELDS, &r->tail);
    mp_int(b, r->vector_minutes);
    mp_int(b, r->crr_color);
    put_tail(b, &r->tail);
}

int nas_read_sectorrec(slice v, nas_sectorrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t a, c;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, SECTOR_FIELDS, &n) != 0 || mp_read_int(&m, 0, 60, &a) != 0 || mp_read_int(&m, 0, 15, &c) != 0)
        return -1;
    r->vector_minutes = (int)a;
    r->crr_color = (int)c;
    return rd_tail(&m, n, SECTOR_FIELDS, &r->tail);
}

/* ---- ERAM_BLOCK ------------------------------------------------------------------------- */

#define BLOCK_FIELDS 8u
#define BLOCK_FIELDS_6F 10u           /* and the halo and point-out hold */

void nas_blockrec_init(nas_blockrec *r)
{
    memset(r, 0, sizeof *r);
    r->leader = r->length = -1;
}

void nas_put_blockrec(buf *b, const nas_blockrec *r)
{
    uint8_t i;
    put_head(b, BLOCK_FIELDS_6F, &r->tail);
    mp_bool(b, r->dwell);
    mp_uint(b, r->fdb_owner);
    mp_bool(b, r->hsf_off);
    mp_bool(b, r->on_freq);
    put_opt_int(b, r->leader);
    put_opt_int(b, r->length);
    mp_array(b, (uint32_t)r->ncleared * 2u);
    for (i = 0; i < r->ncleared; i++) {
        mp_uint(b, r->cleared[i][0]);
        mp_uint(b, r->cleared[i][1]);
    }
    mp_uint(b, r->halo);
    mp_bool(b, r->po_held);
    put_tail(b, &r->tail);
}

int nas_read_blockrec(slice v, nas_blockrec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    int16_t x;
    nas_blockrec_init(r);
    if (rd_head(&m, v, BLOCK_FIELDS, &n) != 0 || rd_u8(&m, &r->dwell) != 0 || mp_read_u64(&m, &r->fdb_owner) != 0 ||
        rd_u8(&m, &r->hsf_off) != 0 || rd_u8(&m, &r->on_freq) != 0 || rd_opt_int(&m, 9, &x) != 0)
        return -1;
    r->leader = (int8_t)x;
    if (rd_opt_int(&m, 9, &x) != 0)
        return -1;
    r->length = (int8_t)x;
    if (mp_read_array(&m, &k) != 0 || k % 2u != 0)
        return -1;
    for (i = 0; i < k / 2u; i++) {
        uint64_t f, t;
        if (mp_read_u64(&m, &f) != 0 || mp_read_u64(&m, &t) != 0)
            return -1;
        if (r->ncleared < NAS_BLOCK_CLEARED) {
            r->cleared[r->ncleared][0] = f;
            r->cleared[r->ncleared][1] = t;
            r->ncleared++;
        }
    }
    if (n < BLOCK_FIELDS_6F)
        return rd_tail(&m, n, BLOCK_FIELDS, &r->tail);
    if (rd_u8(&m, &r->halo) != 0 || r->halo > 2 || rd_u8(&m, &r->po_held) != 0)
        return -1;
    return rd_tail(&m, n, BLOCK_FIELDS_6F, &r->tail);
}

int nas_blockrec_same(const nas_blockrec *a, const nas_blockrec *b)
{
    return a->dwell == b->dwell && a->fdb_owner == b->fdb_owner && a->hsf_off == b->hsf_off &&
           a->on_freq == b->on_freq && a->leader == b->leader && a->length == b->length &&
           a->ncleared == b->ncleared && memcmp(a->cleared, b->cleared, sizeof a->cleared[0] * a->ncleared) == 0 &&
           a->halo == b->halo && a->po_held == b->po_held &&
           a->tail.len == b->tail.len && memcmp(a->tail.p, b->tail.p, a->tail.len) == 0;
}

/* ---- ERAM_ROUTE ---------------------------------------------------------------------------- */

#define EROUTE_FIELDS 5u

static int geo_ok(double lat, double lon) { return lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0; }

void nas_put_erouterec(buf *b, const nas_erouterec *r)
{
    uint16_t i;
    put_head(b, EROUTE_FIELDS, &r->tail);
    mp_str(b, r->aid);
    mp_uint(b, r->added_ms);
    mp_bool(b, r->to_term);
    mp_array(b, (uint32_t)r->n * 2u);
    for (i = 0; i < r->n; i++) {
        mp_f64(b, r->pt[i][0]);
        mp_f64(b, r->pt[i][1]);
    }
    put_tail(b, &r->tail);
}

int nas_read_erouterec(slice v, nas_erouterec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, EROUTE_FIELDS, &n) != 0 || mp_read_cstr(&m, r->aid, sizeof r->aid) != 0 ||
        rd_u32(&m, &r->added_ms) != 0 || rd_u8(&m, &r->to_term) != 0 || mp_read_array(&m, &k) != 0 || k % 2u != 0 ||
        k / 2u > NAS_EROUTE_PTS || r->aid[0] == '\0')
        return -1;
    for (i = 0; i < k / 2u; i++) {
        if (mp_read_f64(&m, &r->pt[i][0]) != 0 || mp_read_f64(&m, &r->pt[i][1]) != 0 || !geo_ok(r->pt[i][0], r->pt[i][1]))
            return -1;
    }
    r->n = (uint16_t)(k / 2u);
    return rd_tail(&m, n, EROUTE_FIELDS, &r->tail);
}

/* ---- ERAM_QL ------------------------------------------------------------------------------- */

#define EQL_FIELDS 2u

void nas_put_eqlrec(buf *b, const nas_eqlrec *r)
{
    uint8_t i;
    put_head(b, EQL_FIELDS, &r->tail);
    mp_array(b, r->n);
    for (i = 0; i < r->n; i++)
        mp_str(b, r->sector[i]);
    put_tail(b, &r->tail);
}

int nas_read_eqlrec(slice v, nas_eqlrec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, EQL_FIELDS, &n) != 0 || mp_read_array(&m, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char s[16];
        if (mp_read_cstr(&m, s, sizeof s) != 0)
            return -1;
        if (r->n < NAS_EQL_MAX && s[0])
            copy_str(r->sector[r->n++], sizeof r->sector[0], s);
    }
    return rd_tail(&m, n, EQL_FIELDS, &r->tail);
}

/* ---- ERAM_CRR ------------------------------------------------------------------------------ */

#define ECRR_FIELDS 5u

void nas_put_ecrrrec(buf *b, const nas_ecrrrec *r)
{
    uint8_t i;
    put_head(b, ECRR_FIELDS, &r->tail);
    mp_uint(b, r->color);
    mp_f64(b, r->lat);
    mp_f64(b, r->lon);
    mp_array(b, r->n);
    for (i = 0; i < r->n; i++)
        mp_str(b, r->member[i]);
    put_tail(b, &r->tail);
}

int nas_read_ecrrrec(slice v, nas_ecrrrec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, ECRR_FIELDS, &n) != 0 || rd_u8(&m, &r->color) != 0 || r->color > 3 ||
        mp_read_f64(&m, &r->lat) != 0 || mp_read_f64(&m, &r->lon) != 0 || !geo_ok(r->lat, r->lon) ||
        mp_read_array(&m, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        char s[16];
        if (mp_read_cstr(&m, s, sizeof s) != 0)
            return -1;
        if (r->n < NAS_ECRR_MEMBERS && s[0])
            copy_str(r->member[r->n++], sizeof r->member[0], s);
    }
    return rd_tail(&m, n, ECRR_FIELDS, &r->tail);
}

/* ---- ERAM_TRK ------------------------------------------------------------------------------ */

#define ETRK_FIELDS 15u

void nas_put_etrkrec(buf *b, const nas_etrkrec *r)
{
    put_head(b, ETRK_FIELDS, &r->tail);
    mp_uint(b, r->mode);
    mp_str(b, r->aid);
    mp_f64(b, r->lat);
    mp_f64(b, r->lon);
    if (r->has_alt)
        mp_int(b, r->alt_ft);
    else
        mp_nil(b);
    mp_uint(b, r->gs_kt);
    mp_f64(b, r->trk_deg);
    mp_uint(b, r->start_ms);
    mp_uint(b, r->owner);
    mp_str(b, r->owner_label);
    mp_uint(b, r->code);
    mp_uint(b, r->ho_to);
    put_opt_int(b, r->temp_alt);
    mp_str(b, r->voice);
    put_tail(b, &r->tail);
}

int nas_read_etrkrec(slice v, nas_etrkrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t x;
    int k;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, ETRK_FIELDS, &n) != 0 || rd_u8(&m, &r->mode) != 0 || r->mode > NAS_ETRK_UNASSOC ||
        mp_read_cstr(&m, r->aid, sizeof r->aid) != 0 || mp_read_f64(&m, &r->lat) != 0 ||
        mp_read_f64(&m, &r->lon) != 0 || (k = mp_read_nil_opt(&m)) < 0)
        return -1;
    if (k == 0) {
        if (mp_read_int(&m, -2000, 200000, &x) != 0)
            return -1;
        r->has_alt = 1;
        r->alt_ft = (int32_t)x;
    }
    if (mp_read_int(&m, 0, 5000, &x) != 0)
        return -1;
    r->gs_kt = (uint16_t)x;
    if (mp_read_f64(&m, &r->trk_deg) != 0 || rd_u32(&m, &r->start_ms) != 0 || mp_read_u64(&m, &r->owner) != 0 ||
        mp_read_cstr(&m, r->owner_label, sizeof r->owner_label) != 0 || mp_read_int(&m, 0, 0xffff, &x) != 0)
        return -1;
    r->code = (uint16_t)x;
    if (mp_read_u64(&m, &r->ho_to) != 0 || rd_opt_int(&m, 1000, &r->temp_alt) != 0 ||
        mp_read_cstr(&m, r->voice, sizeof r->voice) != 0)
        return -1;
    if (!geo_ok(r->lat, r->lon) || r->aid[0] == '\0' || !(r->trk_deg >= 0.0 && r->trk_deg <= 360.0))
        return -1;
    return rd_tail(&m, n, ETRK_FIELDS, &r->tail);
}

/* ---- NEXRAD -------------------------------------------------------------------------------- */

#define NEXRAD_HEAD_FIELDS 8u
#define NEXRAD_CHUNK_FIELDS 3u

int nas_read_nexrad_head(slice v, nas_nexrad_head *h)
{
    mp_reader m;
    uint32_t n;
    nas_rec_tail tail;
    memset(h, 0, sizeof *h);
    if (rd_head(&m, v, NEXRAD_HEAD_FIELDS, &n) != 0 || mp_read_f64(&m, &h->top) != 0 ||
        mp_read_f64(&m, &h->left) != 0 || rd_u32(&m, &h->width) != 0 || rd_u32(&m, &h->height) != 0 ||
        rd_u32(&m, &h->len) != 0 || rd_u32(&m, &h->sig) != 0 || rd_u32(&m, &h->nchunks) != 0 ||
        !geo_ok(h->top, h->left) || h->width == 0 || h->height == 0 || h->width > 4096 || h->height > 4096 ||
        h->len > (1u << 22) || h->nchunks > 1024)
        return -1;
    return rd_tail(&m, n, NEXRAD_HEAD_FIELDS, &tail);
}

int nas_read_nexrad_chunk(slice v, uint32_t *sig, slice *data)
{
    mp_reader m;
    uint32_t n;
    nas_rec_tail tail;
    if (rd_head(&m, v, NEXRAD_CHUNK_FIELDS, &n) != 0 || rd_u32(&m, sig) != 0 || mp_read_bin(&m, data) != 0)
        return -1;
    return rd_tail(&m, n, NEXRAD_CHUNK_FIELDS, &tail);
}

uint32_t nas_nexrad_sig(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* ---- CID ------------------------------------------------------------------------------- */

#define CID_FIELDS 2u

void nas_put_cidrec(buf *b, const nas_cidrec *r)
{
    size_t i;
    put_head(b, CID_FIELDS, &r->tail);
    mp_array(b, (uint32_t)r->n * 2u);
    for (i = 0; i < r->n; i++) {
        mp_str(b, r->e[i].cid);
        mp_str(b, r->e[i].callsign);
    }
    put_tail(b, &r->tail);
}

int nas_read_cidrec(slice v, nas_cidrec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, CID_FIELDS, &n) != 0 || mp_read_array(&m, &k) != 0 || k % 2u != 0)
        return -1;
    for (i = 0; i < k / 2u; i++) {
        nas_cid_ent x;
        if (mp_read_cstr(&m, x.cid, sizeof x.cid) != 0 || mp_read_cstr(&m, x.callsign, sizeof x.callsign) != 0)
            return -1;
        if (r->n < NAS_CID_DECADE && strlen(x.cid) == 3 && x.callsign[0])
            r->e[r->n++] = x;
    }
    return rd_tail(&m, n, CID_FIELDS, &r->tail);
}

void nas_cid_text(unsigned k, char out[4])
{
    static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    k %= 3600u;
    out[0] = (char)('0' + k / 360u);
    out[1] = (char)('0' + k / 36u % 10u);
    out[2] = ALNUM[k % 36u];
    out[3] = '\0';
}

unsigned nas_cid_start(const char *callsign)
{
    uint32_t h = 2166136261u;
    for (; *callsign; callsign++)
        h = (h ^ (unsigned char)*callsign) * 16777619u;
    return (unsigned)(h % 3600u);
}

int nas_cid_index(const char *cid)
{
    static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *p;
    if (strlen(cid) != 3 || cid[0] < '0' || cid[0] > '9' || cid[1] < '0' || cid[1] > '9' || cid[2] == '\0' ||
        (p = strchr(ALNUM, cid[2])) == NULL)
        return -1;
    return (cid[0] - '0') * 360 + (cid[1] - '0') * 36 + (int)(p - ALNUM);
}

void nas_cid_key(int d, char key[5])
{
    key[0] = 'C';
    key[1] = 'I';
    key[2] = 'D';
    key[3] = (char)('0' + d);
    key[4] = '\0';
}

void nas_cid_table_load(nas_cid_table *t, int d, const slice *val)
{
    size_t i;
    if (val == NULL || nas_read_cidrec(*val, &t->d[d]) != 0) {
        memset(&t->d[d], 0, sizeof t->d[d]);
        return;
    }
    for (i = 0; i < t->d[d].n; i++) {
        int k = nas_cid_index(t->d[d].e[i].cid);
        if (k >= 0 && k / 360 == d)
            t->used[k] = 1;
    }
}

const char *nas_cid_table_find(const nas_cid_table *t, const char *callsign)
{
    const char *best = "";
    int d;
    size_t i;
    for (d = 0; d < 10; d++)
        for (i = 0; i < t->d[d].n; i++)
            if (strcmp(t->d[d].e[i].callsign, callsign) == 0 &&
                (best[0] == '\0' || strcmp(t->d[d].e[i].cid, best) < 0))
                best = t->d[d].e[i].cid;
    return best;
}

void nas_cid_table_drop(nas_cid_table *t, int d, size_t i)
{
    int k = nas_cid_index(t->d[d].e[i].cid);
    if (k >= 0)
        t->used[k] = 0;
    t->d[d].e[i] = t->d[d].e[--t->d[d].n];
    t->dirty[d] = 1;
}

/* Bytes a record takes (about: its entries as MessagePack). */
static size_t cid_bytes(const nas_cidrec *r)
{
    size_t i, n = 16;
    for (i = 0; i < r->n; i++)
        n += 1u + 4u + 1u + strlen(r->e[i].callsign);
    return n + r->tail.len;
}

int nas_cid_table_take(nas_cid_table *t, const char *callsign)
{
    unsigned s = nas_cid_start(callsign), i;
    size_t n = strlen(callsign);
    if (n == 0 || n >= sizeof t->d[0].e[0].callsign)
        return -1;
    for (i = 0; i < 3600u; i++) {
        unsigned k = (s + i) % 3600u;
        int d = (int)(k / 360u);
        nas_cid_ent *x;
        if (t->used[k] || t->d[d].n >= NAS_CID_DECADE || cid_bytes(&t->d[d]) + 6u + n > NAS_REC_VALUE_MAX)
            continue;
        x = &t->d[d].e[t->d[d].n++];
        nas_cid_text(k, x->cid);
        memcpy(x->callsign, callsign, n + 1u);
        t->used[k] = 1;
        t->dirty[d] = 1;
        return 0;
    }
    return -1;
}

/* ---- TDLS -------------------------------------------------------------------------- */

#define TDLS_FIELDS 10u

void nas_put_tdlsrec(buf *b, const nas_tdlsrec *r)
{
    put_head(b, TDLS_FIELDS, &r->tail);
    mp_uint(b, r->state);
    mp_uint(b, r->since_ms);
    mp_uint(b, r->subject);
    mp_uint(b, r->sent_by);
    mp_str(b, r->sent_by_label);
    mp_bool(b, r->dumped);
    mp_bin(b, r->clr, r->nclr);
    mp_str(b, r->text);
    if (r->npick == 0) {
        mp_nil(b); /* none (as before the picks were kept) */
    } else {
        uint8_t i, n = r->npick < NAS_TDLS_PICKS ? r->npick : (uint8_t)NAS_TDLS_PICKS;
        mp_array(b, n);
        for (i = 0; i < n; i++) {
            mp_array(b, 3);
            mp_str(b, r->pick[i].opc_id);
            mp_str(b, r->pick[i].sid);
            mp_str(b, r->pick[i].trans);
        }
    }
    put_tail(b, &r->tail);
}

/* The route's SID and transition in each list: nil (none), or an array of
 * [list, SID, transition] (each may grow). */
static int read_picks(mp_reader *m, nas_tdlsrec *r)
{
    uint32_t k, np, w, j;
    int nil = mp_read_nil_opt(m);
    if (nil != 0)
        return nil < 0 ? -1 : 0;
    if (mp_read_array(m, &np) != 0 || np > NAS_TDLS_PICKS)
        return -1;
    for (k = 0; k < np; k++) {
        if (mp_read_array(m, &w) != 0 || w < 3 ||
            mp_read_cstr(m, r->pick[k].opc_id, sizeof r->pick[k].opc_id) != 0 ||
            mp_read_cstr(m, r->pick[k].sid, sizeof r->pick[k].sid) != 0 ||
            mp_read_cstr(m, r->pick[k].trans, sizeof r->pick[k].trans) != 0)
            return -1;
        for (j = 3; j < w; j++)
            if (mp_skip(m) != 0)
                return -1;
    }
    r->npick = (uint8_t)np;
    return 0;
}

int nas_read_tdlsrec(slice v, nas_tdlsrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t st;
    int dumped;
    slice clr;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, TDLS_FIELDS, &n) != 0 || mp_read_int(&m, 0, NAS_TDLS_DONE, &st) != 0 ||
        rd_u32(&m, &r->since_ms) != 0 || mp_read_u64(&m, &r->subject) != 0 || mp_read_u64(&m, &r->sent_by) != 0 ||
        mp_read_cstr(&m, r->sent_by_label, sizeof r->sent_by_label) != 0 || mp_read_bool(&m, &dumped) != 0 ||
        mp_read_bin(&m, &clr) != 0 || clr.n > sizeof r->clr || mp_read_cstr(&m, r->text, sizeof r->text) != 0 ||
        read_picks(&m, r) != 0)
        return -1;
    r->state = (uint8_t)st;
    r->dumped = (uint8_t)(dumped != 0);
    r->nclr = clr.n;
    if (clr.n)
        memcpy(r->clr, clr.p, clr.n);
    return rd_tail(&m, n, TDLS_FIELDS, &r->tail);
}

/* ---- PLAN_CODE ------------------------------------------------------------------------ */

#define PLANCODE_FIELDS 5u

void nas_put_plancoderec(buf *b, const nas_plancoderec *r)
{
    put_head(b, PLANCODE_FIELDS, &r->tail);
    mp_uint(b, r->code);
    mp_uint(b, r->by);
    mp_str(b, r->by_label);
    mp_uint(b, r->at_ms);
    put_tail(b, &r->tail);
}

int nas_read_plancoderec(slice v, nas_plancoderec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t code;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, PLANCODE_FIELDS, &n) != 0 || mp_read_int(&m, 0, 07777, &code) != 0 ||
        mp_read_u64(&m, &r->by) != 0 || mp_read_cstr(&m, r->by_label, sizeof r->by_label) != 0 ||
        rd_u32(&m, &r->at_ms) != 0)
        return -1;
    r->code = (uint16_t)code;
    return rd_tail(&m, n, PLANCODE_FIELDS, &r->tail);
}

/* ---- STRIP_PLAN ------------------------------------------------------------------------- */

#define STRIPPLAN_FIELDS 6u

void nas_put_stripplanrec(buf *b, const nas_stripplanrec *r)
{
    put_head(b, STRIPPLAN_FIELDS, &r->tail);
    mp_bin(b, r->digest, sizeof r->digest);
    mp_uint(b, r->rev);
    mp_bool(b, r->dep_printed);
    mp_bool(b, r->arr_printed);
    mp_uint(b, r->at_ms);
    put_tail(b, &r->tail);
}

int nas_read_stripplanrec(slice v, nas_stripplanrec *r)
{
    mp_reader m;
    uint32_t n;
    int64_t rev;
    int dep, arr;
    slice d;
    memset(r, 0, sizeof *r);
    if (rd_head(&m, v, STRIPPLAN_FIELDS, &n) != 0 || mp_read_bin(&m, &d) != 0 || d.n != sizeof r->digest ||
        mp_read_int(&m, 0, 65535, &rev) != 0 || mp_read_bool(&m, &dep) != 0 || mp_read_bool(&m, &arr) != 0 ||
        rd_u32(&m, &r->at_ms) != 0)
        return -1;
    memcpy(r->digest, d.p, sizeof r->digest);
    r->rev = (uint16_t)rev;
    r->dep_printed = (uint8_t)(dep != 0);
    r->arr_printed = (uint8_t)(arr != 0);
    return rd_tail(&m, n, STRIPPLAN_FIELDS, &r->tail);
}

/* ---- flight plans -------------------------------------------------------------------- */

static int all_digits(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return n > 0;
}

/* A speed and level group: N0450F350, K0830S1130, M082F370, N0120VFR. */
static int speed_level(const char *s, size_t n)
{
    size_t sp;
    if (n < 5)
        return 0;
    if ((s[0] == 'N' || s[0] == 'K') && n >= 5 && all_digits(s + 1, 4))
        sp = 5;
    else if (s[0] == 'M' && all_digits(s + 1, 3))
        sp = 4;
    else
        return 0;
    s += sp;
    n -= sp;
    if (n == 3 && memcmp(s, "VFR", 3) == 0)
        return 1;
    if (n == 4 && (s[0] == 'F' || s[0] == 'A') && all_digits(s + 1, 3))
        return 1;
    if (n == 5 && (s[0] == 'S' || s[0] == 'M') && all_digits(s + 1, 4))
        return 1;
    return 0;
}

static void out_word(char *out, size_t cap, size_t *at, const char *w, size_t n)
{
    if (n == 0)
        return;
    if (*at > 0 && *at + 1u < cap)
        out[(*at)++] = ' ';
    if (*at + n >= cap)
        n = cap - 1u - *at;
    memcpy(out + *at, w, n);
    *at += n;
    out[*at] = '\0';
}

void nas_route_clean(slice in, char *out, size_t cap)
{
    size_t i = 0, at = 0;
    if (cap == 0)
        return;
    out[0] = '\0';
    while (i < in.n) {
        size_t s, n, k;
        while (i < in.n && (in.p[i] == ' ' || in.p[i] == '\t'))
            i++;
        s = i;
        while (i < in.n && in.p[i] != ' ' && in.p[i] != '\t')
            i++;
        n = i - s;
        if (n == 0 || (n == 3 && memcmp(in.p + s, "DCT", 3) == 0) || speed_level(in.p + s, n))
            continue;
        /* a fix with a change of speed and level after it: the fix */
        for (k = 0; k < n && in.p[s + k] != '/'; k++)
            ;
        if (k < n && k > 0 && speed_level(in.p + s + k + 1u, n - k - 1u))
            n = k;
        out_word(out, cap, &at, in.p + s, n);
    }
}

static const char *const ITEM18[] = {"STS/", "PBN/", "NAV/", "COM/", "DAT/", "SUR/", "DEP/", "DEST/", "DOF/",
                                     "REG/", "EET/", "SEL/", "TYP/", "CODE/", "DLE/", "OPR/", "ORGN/", "PER/",
                                     "ALTN/", "RALT/", "TALT/", "RIF/", "RVR/", "RMK/", "IFP/", "EUR/", NULL};

/* Does an item 18 indicator start at p (at a word's start)? Its length. */
static size_t indicator(const char *p, size_t n)
{
    size_t k;
    for (k = 0; ITEM18[k] != NULL; k++) {
        size_t m = strlen(ITEM18[k]);
        if (n >= m && memcmp(p, ITEM18[k], m) == 0)
            return m;
    }
    return 0;
}

void nas_remarks_clean(slice in, char *out, size_t cap)
{
    size_t i, any = 0, rmk = (size_t)-1, rmk_end = in.n, at = 0;
    char voice = 0;
    if (cap == 0)
        return;
    out[0] = '\0';
    for (i = 0; i < in.n; i++) {
        size_t m;
        if (i > 0 && in.p[i - 1] != ' ')
            continue;
        if ((m = indicator(in.p + i, in.n - i)) == 0)
            continue;
        any = 1;
        if (rmk != (size_t)-1 && rmk_end == in.n)
            rmk_end = i;
        if (m == 4 && memcmp(in.p + i, "RMK/", 4) == 0)
            rmk = i + 4u, rmk_end = in.n;
    }
    if (!any) {
        size_t n = in.n < cap - 1u ? in.n : cap - 1u;
        memcpy(out, in.p, n);
        out[n] = '\0';
        return;
    }
    for (i = 0; i + 2 < in.n; i++)
        if (in.p[i] == '/' && in.p[i + 2] == '/' && (i == 0 || in.p[i - 1] == ' ') &&
            (i + 3 == in.n || in.p[i + 3] == ' ')) {
            char c = in.p[i + 1];
            if (c == 'V' || c == 'R' || c == 'T' || c == 'v' || c == 'r' || c == 't')
                voice = (char)(c >= 'a' ? c - 32 : c);
        }
    if (rmk != (size_t)-1) {
        size_t s = rmk, e = rmk_end;
        while (s < e && in.p[s] == ' ')
            s++;
        while (e > s && in.p[e - 1] == ' ')
            e--;
        out_word(out, cap, &at, in.p + s, e - s);
    }
    if (voice) {
        char v[4] = {'/', voice, '/', '\0'};
        int have = 0;
        for (i = 0; i + 3 <= at; i++)
            have |= out[i] == '/' && out[i + 1] == voice && out[i + 2] == '/';
        if (!have)
            out_word(out, cap, &at, v, 3);
    }
}

int nas_satcom(const char *q)
{
    size_t i;
    for (i = 0; q[i] && q[i + 1]; i++)
        if ((q[i] == 'J' && q[i + 1] >= '5' && q[i + 1] <= '7') || (q[i] == 'M' && q[i + 1] >= '1' && q[i + 1] <= '3'))
            return 1;
    return 0;
}
