/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Departure clearances (TDLS), hold annotations and fix-radial-distance
 * text.
 *
 * A clearance sent to a pilot is kept, with whether it was dumped, in a
 * facility record of the ARTCC about the flight (the server delivers it
 * as a PDC); hold annotations are another. Every controller
 * of the ARTCC sees both in the aircraft's flight plan. The records end
 * when the aircraft leaves for good.
 *
 * Fix-radial-distance text is from the nearest facility of the ARTCC with
 * a known location (the facility id, the bearing from it in degrees true,
 * the distance in nm): the facility data has no navaids.
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "atc/magvar.h"
#include "atc/strips.h"

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }

static void slice_str(char *out, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    if (n)
        memcpy(out, s.p, n);
    out[n] = '\0';
}

static uint64_t hex_id(const char *s)
{
    uint64_t v = 0;
    int n = 0;
    for (; *s && n < 16; s++, n++) {
        char c = *s;
        unsigned d;
        if (c >= '0' && c <= '9')
            d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (unsigned)(c - 'a' + 10);
        else
            return 0;
        v = v << 4 | d;
    }
    return *s ? 0 : v;
}

/* Clearance records: one byte (dumped), then the ClearanceDto (may be
 * empty: dumped before any clearance). */
void nas_tdls_plan(nas *e, uint64_t target, nas_fp *f)
{
    const nas_artcc *a = art(e);
    const nas_frec *r;
    char key[17];
    if (a == NULL)
        return;
    nas_hex64(key, target);
    if ((r = nas_frec_get(e, a->id, NAS_FK_CLEARANCE, key)) != NULL && r->len >= 1) {
        f->tdls_dumped = r->val[0] != 0;
        if (r->len > 1) {
            f->clearance = r->val + 1;
            f->clearance_len = r->len - 1u;
        }
    }
    if ((r = nas_frec_get(e, a->id, NAS_FK_HOLD, key)) != NULL && r->len > 0) {
        f->hold = r->val;
        f->hold_len = r->len;
    }
}

void nas_tdls_frec(nas *e, const nas_frec *r, int del)
{
    v2c_aircraft *a;
    uint64_t target;
    (void)del;
    if ((r->kind != NAS_FK_CLEARANCE && r->kind != NAS_FK_HOLD) || art(e) == NULL || strcmp(r->fac, art(e)->id) != 0)
        return;
    target = hex_id(r->key);
    a = target != 0 && e->c != NULL ? v2c_find_session(e->c, target) : NULL;
    if (is_pilot(a))
        nas_push_plan(e, a);
}

/* ---- commands ---------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    nas_conn *c;
    slice inv;
    const char *method;
    mp_reader *r;
    const char **reply;
} cmd;

static void done(cmd *k)
{
    if (k->reply != NULL)
        *k->reply = NULL;
    else
        nas_hub_complete_void(k->c->h, k->inv);
}

static void fail(cmd *k, const char *text)
{
    if (k->reply != NULL)
        *k->reply = text;
    else
        nas_fail(k->c, k->inv, k->method, text);
}

static int writable(cmd *k)
{
    nas *e = k->e;
    if (e->owner != k->c || e->state != NAS_S_ONLINE || art(e) == NULL) {
        fail(k, "No session is running.");
        return 0;
    }
    if (!e->active || strcmp(e->role, "Observer") == 0) {
        fail(k, "Not allowed in the current state.");
        return 0;
    }
    return 1;
}

/* The flight a command names: an aircraft in view, else a plan the
 * network has for the callsign (its pilot out of view, or not connected:
 * a plan kept for it). */
typedef struct {
    uint64_t subject;
    char name[32];
} flight;

static int flight_arg(cmd *k, flight *f)
{
    char acid[32];
    v2c_aircraft *a;
    const nas_plan *p;
    memset(f, 0, sizeof *f);
    if (mp_read_cstr(k->r, acid, sizeof acid) != 0) {
        fail(k, "Malformed request.");
        return -1;
    }
    if (!writable(k))
        return -1;
    a = acid[0] ? nas_find_name(k->e, acid) : NULL;
    if (is_pilot(a)) {
        f->subject = a->session;
        slice_str(f->name, sizeof f->name, slice_cstr(acx(a)->name));
        return 0;
    }
    if (acid[0] && (p = nas_plan_by_label(k->e, acid)) != NULL && p->subject != 0) {
        f->subject = p->subject;
        slice_str(f->name, sizeof f->name, slice_cstr(p->label));
        return 0;
    }
    fail(k, "Aircraft not found.");
    return -1;
}

static int put_clearance(cmd *k, const flight *f, int dumped, const void *raw, size_t n)
{
    char key[17];
    uint8_t *v = malloc(n + 1u);
    int rc;
    if (v == NULL)
        return -1;
    v[0] = (uint8_t)(dumped ? 1 : 0);
    if (n)
        memcpy(v + 1, raw, n);
    nas_hex64(key, f->subject);
    rc = nas_frec_put(k->e, art(k->e)->id, NAS_FK_CLEARANCE, key, f->subject, v, n + 1u);
    free(v);
    return rc;
}

/* The clearance is kept in the flight's CLEARANCE record; the server's
 * TDLS service (src/v2srv/stripsvc.c) delivers the PDC to the pilot as a
 * message from the server, now or when the pilot connects, and again if
 * it reconnects before departing. */
static void c_send_clearance(cmd *k)
{
    flight f;
    nas_clearance cl;
    slice raw;
    char key[17];
    const nas_frec *r;
    int dumped = 0;
    if (flight_arg(k, &f) != 0)
        return;
    if (nas_read_clearance(k->r, &cl, &raw) != 0) {
        fail(k, "Malformed clearance.");
        return;
    }
    nas_hex64(key, f.subject);
    if ((r = nas_frec_get(k->e, art(k->e)->id, NAS_FK_CLEARANCE, key)) != NULL && r->len >= 1)
        dumped = r->val[0] != 0;
    if (dumped) {
        fail(k, "The flight was dumped from TDLS.");
        return;
    }
    if (r != NULL && r->len > 1) {
        fail(k, "A clearance was already sent.");
        return;
    }
    if (put_clearance(k, &f, dumped, raw.p, raw.n) != 0) {
        fail(k, "Too much shared data.");
        return;
    }
    done(k);
}

static void c_dump(cmd *k)
{
    flight f;
    const nas_frec *r;
    char key[17];
    uint8_t *copy = NULL;
    size_t n = 0;
    int rc;
    if (flight_arg(k, &f) != 0)
        return;
    nas_hex64(key, f.subject);
    if ((r = nas_frec_get(k->e, art(k->e)->id, NAS_FK_CLEARANCE, key)) != NULL && r->len > 1) {
        n = r->len - 1u;
        if ((copy = malloc(n)) == NULL) {
            fail(k, "Out of memory.");
            return;
        }
        memcpy(copy, r->val + 1, n);
    }
    rc = put_clearance(k, &f, 1, copy, n);
    free(copy);
    if (rc != 0) {
        fail(k, "Too much shared data.");
        return;
    }
    done(k);
}

static void c_set_hold(cmd *k)
{
    flight f;
    char key[17];
    slice raw;
    if (flight_arg(k, &f) != 0)
        return;
    if (nas_read_hold(k->r, &raw) != 0) {
        fail(k, "Malformed hold annotations.");
        return;
    }
    nas_hex64(key, f.subject);
    if (nas_frec_put(k->e, art(k->e)->id, NAS_FK_HOLD, key, f.subject, raw.p, raw.n) != 0) {
        fail(k, "Too much shared data.");
        return;
    }
    done(k);
}

static void c_delete_hold(cmd *k)
{
    flight f;
    char key[17];
    if (flight_arg(k, &f) != 0)
        return;
    nas_hex64(key, f.subject);
    if (nas_frec_get(k->e, art(k->e)->id, NAS_FK_HOLD, key) != NULL)
        nas_frec_del(k->e, art(k->e)->id, NAS_FK_HOLD, key);
    done(k);
}

/* An FRD from the nearest navaid of the navigation data; with none within
 * 999 nm, from the nearest airport. */
static void c_frd(cmd *k)
{
    const nas_navdata *nav = &k->e->nav;
    double lat, lon, best = 1e18;
    const nas_airport *closest = NULL;
    nas_geo at;
    char text[64] = "";
    size_t i;
    buf *b;
    if (nas_read_geo(k->r, &lat, &lon) != 0) {
        fail(k, "Malformed location.");
        return;
    }
    at.lat = lat;
    at.lon = lon;
    if (nas_navdata_frd(nav, at, 999.0, nas_decimal_year(nas_unix_s(k->e)), text, sizeof text) != 0) {
        for (i = 0; i < nav->napt; i++) {
            const nas_airport *a = &nav->apt[i];
            double d;
            if (!a->has_loc)
                continue;
            d = nas_dist_nm(a->loc.lat, a->loc.lon, lat, lon);
            if (d < best) {
                best = d;
                closest = a;
            }
        }
        if (closest != NULL)
            nas_frd_text(text, sizeof text, closest->faa[0] ? closest->faa : closest->icao, closest->loc.lat,
                         closest->loc.lon, lat, lon,
                         nas_magvar(closest->loc.lat, closest->loc.lon, nas_decimal_year(nas_unix_s(k->e))));
    }
    b = nas_hub_begin_result(k->c->h, k->inv);
    mp_str(b, text);
    nas_hub_send(k->c->h);
}

typedef struct {
    const char *name;
    void (*fn)(cmd *k);
} cmd_row;

static const cmd_row CMDS[] = {
    {"SendClearance", c_send_clearance},   {"TdlsDump", c_dump},  {"SetHoldAnnotations", c_set_hold},
    {"DeleteHoldAnnotations", c_delete_hold}, {"GenerateFrd", c_frd},
};

void nas_tdls_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    cmd k;
    size_t i;
    memset(&k, 0, sizeof k);
    k.e = e;
    k.c = c;
    k.inv = inv;
    k.method = method;
    k.r = r;
    for (i = 0; i < sizeof CMDS / sizeof CMDS[0]; i++)
        if (strcmp(CMDS[i].name, method) == 0) {
            CMDS[i].fn(&k);
            return;
        }
    fail(&k, "Unknown command.");
}

const char *nas_browser_tdls(nas *e, const char *op, mp_reader *r)
{
    cmd k;
    const char *answer = "Unknown action.";
    memset(&k, 0, sizeof k);
    k.e = e;
    k.c = e->owner;
    k.r = r;
    k.reply = &answer;
    if (strcmp(op, "send") == 0)
        c_send_clearance(&k);
    else if (strcmp(op, "dump") == 0)
        c_dump(&k);
    return answer;
}
