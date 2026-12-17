/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Open position records, handoff strings, the leader (posrec.h). */
#include "nas/posrec.h"

#include <string.h>

#include "core/msgpack.h"

#define VERSION 1

static const char *const ROLES[] = {"Controller", "Observer", "Student", "Instructor"};

const char *nas_role_name(int role) { return role >= 0 && role < 4 ? ROLES[role] : ROLES[0]; }

int nas_role_of(const char *name)
{
    int i;
    for (i = 0; i < 4; i++)
        if (strcmp(name, ROLES[i]) == 0)
            return i;
    return NAS_ROLE_CONTROLLER;
}

static void put_pos(buf *b, const nas_pr_pos *p)
{
    uint8_t i;
    mp_array(b, 17);
    mp_bool(b, p->primary);
    mp_bool(b, p->active);
    if (p->has_subset)
        mp_int(b, p->subset);
    else
        mp_nil(b);
    mp_str(b, p->facility);
    mp_str(b, p->position);
    mp_str(b, p->name);
    mp_str(b, p->facility_name);
    mp_str(b, p->type);
    mp_str(b, p->radar_facility);
    mp_str(b, p->sector);
    mp_str(b, p->radio_name);
    mp_str(b, p->handoff);
    mp_str(b, p->nas_id);
    mp_str(b, p->callsign);
    mp_uint(b, p->freq_hz);
    mp_array(b, p->ntrk);
    for (i = 0; i < p->ntrk; i++)
        mp_uint(b, p->trk[i]);
    mp_nil(b); /* room for later */
}

void nas_put_posrec(buf *b, const nas_posrec *r)
{
    uint8_t i;
    mp_array(b, 9);
    mp_int(b, VERSION);
    mp_bool(b, r->active);
    mp_int(b, r->role);
    mp_int(b, r->rating);
    mp_uint(b, r->alive_ms);
    mp_str(b, r->callsign);
    mp_str(b, r->real_name);
    mp_array(b, r->npos);
    for (i = 0; i < r->npos; i++)
        put_pos(b, &r->pos[i]);
    mp_array(b, r->nshows); /* appended: older readers stop before it */
    for (i = 0; i < r->nshows; i++)
        mp_str(b, r->shows[i]);
}

static int rd_str(mp_reader *m, char *out, size_t cap) { return mp_read_cstr(m, out, cap); }

static int rd_bool(mp_reader *m, uint8_t *out)
{
    int v;
    if (mp_read_bool(m, &v) != 0)
        return -1;
    *out = (uint8_t)(v != 0);
    return 0;
}

static int read_pos(mp_reader *m, nas_pr_pos *p)
{
    uint32_t n, k, i;
    int64_t v;
    uint64_t u;
    memset(p, 0, sizeof *p);
    if (mp_read_array(m, &n) != 0 || n < 17 || rd_bool(m, &p->primary) != 0 || rd_bool(m, &p->active) != 0)
        return -1;
    if (mp_read_nil_opt(m) != 1) {
        if (mp_read_int(m, 0, 99, &v) != 0)
            return -1;
        p->has_subset = 1;
        p->subset = (int)v;
    }
    if (rd_str(m, p->facility, sizeof p->facility) != 0 || rd_str(m, p->position, sizeof p->position) != 0 ||
        rd_str(m, p->name, sizeof p->name) != 0 || rd_str(m, p->facility_name, sizeof p->facility_name) != 0 ||
        rd_str(m, p->type, sizeof p->type) != 0 || rd_str(m, p->radar_facility, sizeof p->radar_facility) != 0 ||
        rd_str(m, p->sector, sizeof p->sector) != 0 || rd_str(m, p->radio_name, sizeof p->radio_name) != 0 ||
        rd_str(m, p->handoff, sizeof p->handoff) != 0 || rd_str(m, p->nas_id, sizeof p->nas_id) != 0 ||
        rd_str(m, p->callsign, sizeof p->callsign) != 0 || mp_read_u64(m, &u) != 0 || u > 0xffffffffu)
        return -1;
    p->freq_hz = (uint32_t)u;
    if (mp_read_array(m, &k) != 0)
        return -1;
    for (i = 0; i < k; i++) {
        if (mp_read_u64(m, &u) != 0)
            return -1;
        if (p->ntrk < NAS_PR_MAX_TRK)
            p->trk[p->ntrk++] = u;
    }
    for (i = 16; i < n; i++)
        if (mp_skip(m) != 0)
            return -1;
    return 0;
}

int nas_read_posrec(slice v, nas_posrec *r)
{
    mp_reader m;
    uint32_t n, k, i;
    int64_t x;
    uint64_t u;
    memset(r, 0, sizeof *r);
    mp_reader_init(&m, v.p, v.n);
    if (mp_read_array(&m, &n) != 0 || n < 8 || mp_read_int(&m, 0, 255, &x) != 0 || x != VERSION)
        return -1;
    if (rd_bool(&m, &r->active) != 0 || mp_read_int(&m, 0, 255, &x) != 0)
        return -1;
    /* a role this version does not know controls nothing */
    r->role = x <= NAS_ROLE_INSTRUCTOR ? (uint8_t)x : (uint8_t)NAS_ROLE_OBSERVER;
    if (mp_read_int(&m, 0, 255, &x) != 0)
        return -1;
    r->rating = (uint8_t)x;
    if (mp_read_u64(&m, &u) != 0 || u > 0xffffffffu)
        return -1;
    r->alive_ms = (uint32_t)u;
    if (rd_str(&m, r->callsign, sizeof r->callsign) != 0 || rd_str(&m, r->real_name, sizeof r->real_name) != 0 ||
        mp_read_array(&m, &k) != 0 || k == 0)
        return -1;
    for (i = 0; i < k; i++) {
        nas_pr_pos p;
        if (read_pos(&m, &p) != 0)
            return -1;
        if (r->npos < NAS_PR_MAX_POS)
            r->pos[r->npos++] = p;
    }
    if (!r->pos[0].primary)
        return -1;
    if (n >= 9) {
        if (mp_read_array(&m, &k) != 0)
            return -1;
        for (i = 0; i < k; i++) {
            char f[NAS_ID_MAX + 1];
            if (rd_str(&m, f, sizeof f) != 0)
                return -1;
            if (r->nshows < NAS_PR_MAX_SHOWS)
                memcpy(r->shows[r->nshows++], f, sizeof f);
        }
    }
    return 0;
}

int nas_posrec_shows(const nas_posrec *r, const char *facility)
{
    uint8_t i;
    for (i = 0; i < r->nshows; i++)
        if (strcmp(r->shows[i], facility) == 0)
            return 1;
    return 0;
}

int nas_posrec_stale(const nas_posrec *r, uint32_t now_ms)
{
    int32_t age = (int32_t)(now_ms - r->alive_ms);
    return age > (int32_t)NAS_PR_STALE_MS;
}

int nas_posrec_works(const nas_posrec *r, const char *position)
{
    uint8_t i;
    for (i = 0; i < r->npos; i++)
        if ((r->pos[i].primary || r->pos[i].active) && strcmp(r->pos[i].position, position) == 0)
            return 1;
    return 0;
}

const nas_pr_pos *nas_posrec_owner_pos(const nas_posrec *r, uint64_t target)
{
    uint8_t i, k;
    for (i = 1; i < r->npos; i++)
        for (k = 0; k < r->pos[i].ntrk; k++)
            if (r->pos[i].trk[k] == target)
                return &r->pos[i];
    return r->npos > 0 ? &r->pos[0] : NULL;
}

/* ---- handoff strings ------------------------------------------------------------- */

static size_t add(char out[NAS_HS_MAX][24], size_t n, const char *a, const char *b, const char *c)
{
    size_t i;
    char s[24];
    s[0] = '\0';
    nas_cat(s, sizeof s, a, b ? b : "", c ? c : "", (const char *)NULL);
    if (s[0] == '\0' || n >= NAS_HS_MAX)
        return n;
    for (i = 0; i < n; i++)
        if (strcmp(out[i], s) == 0)
            return n;
    memcpy(out[n], s, sizeof s);
    return n + 1u;
}

static size_t open_in(const nas_hs_pos *all, size_t n, int stars, const char *facility)
{
    size_t i, k = 0;
    for (i = 0; i < n; i++)
        if (all[i].active && all[i].stars == stars && all[i].eram == !stars && all[i].facility != NULL &&
            strcmp(all[i].facility, facility) == 0)
            k++;
    return k;
}

size_t nas_handoff_strings(const nas_hs_pos *all, size_t n, size_t i, const nas_hs_stars *ids, size_t nids,
                           char out[NAS_HS_MAX][24])
{
    const nas_hs_pos *p = &all[i];
    size_t k = 0, j;
    if (p->stars && p->sector != NULL && p->facility != NULL) {
        char tcp[24], sub[12];
        int one = open_in(all, n, 1, p->facility) == 1;
        (void)nas_dec(sub, sizeof sub, p->subset, 0);
        nas_cat(tcp, sizeof tcp, sub, p->sector, (const char *)NULL);
        k = add(out, k, tcp, NULL, NULL);
        k = add(out, k, p->sector, NULL, NULL);
        for (j = 0; j < nids; j++) {
            char one_c[2];
            if (strcmp(ids[j].facility, p->facility) != 0)
                continue;
            one_c[0] = ids[j].single;
            one_c[1] = '\0';
            if (ids[j].single) {
                k = add(out, k, one_c, tcp, NULL);
                if (one)
                    k = add(out, k, one_c, NULL, NULL);
            }
            if (ids[j].stars_id && ids[j].stars_id[0]) {
                k = add(out, k, ids[j].stars_id, tcp, NULL);
                if (one)
                    k = add(out, k, ids[j].stars_id, NULL, NULL);
            }
            if (ids[j].number >= 0) {
                char num[12];
                (void)nas_dec(num, sizeof num, ids[j].number, 0);
                k = add(out, k, "`", num, tcp);
                k = add(out, k, "`", num, p->sector);
            }
        }
    } else if (p->eram && p->sector != NULL && p->nas_id != NULL) {
        k = add(out, k, p->nas_id, p->sector, NULL);
        k = add(out, k, p->sector, NULL, NULL);
        if (p->facility != NULL && open_in(all, n, 0, p->facility) == 1)
            k = add(out, k, p->nas_id, NULL, NULL);
    }
    return k;
}

/* ---- the leader ------------------------------------------------------------------- */

uint64_t nas_leader_pick(const nas_leader_cand *c, size_t n)
{
    uint64_t best = 0, any = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        if (!c[i].works || !c[i].alive || c[i].session == 0)
            continue;
        if (c[i].controls && (best == 0 || c[i].session < best))
            best = c[i].session;
        if (any == 0 || c[i].session < any)
            any = c[i].session;
    }
    return best ? best : any;
}

/* ---- callsigns ---------------------------------------------------------------------- */

int nas_callsign_alt(const char *cs, int k, char *out, size_t cap)
{
    const char *us = strrchr(cs, '_');
    char num[12];
    size_t head, need;
    if (cap > 0)
        out[0] = '\0';
    if (k <= 0 || nas_dec(num, sizeof num, k, 0) != 0)
        return -1;
    head = us ? (size_t)(us - cs) : strlen(cs);
    need = strlen(cs) + strlen(num) + 1u + (us ? 0u : 0u);
    if (need + 1u > cap || need > NAS_CS_MAX)
        return -1;
    memcpy(out, cs, head);
    out[head] = '_';
    memcpy(out + head + 1u, num, strlen(num));
    if (us)
        memcpy(out + head + 1u + strlen(num), us, strlen(us) + 1u);
    else
        out[head + 1u + strlen(num)] = '\0';
    return 0;
}
