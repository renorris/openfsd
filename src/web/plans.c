/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Prefiled flight plans: the plan fields of the API and the web form, to
 * and from the stored form (the $FP fields after the recipient). A plan is
 * checked with the rules a v2 FLIGHT_PLAN and an FSD $FP line have, by
 * encoding it as one and reading it back. */
#include <stdlib.h>
#include <string.h>

#include "v2/fsdmap.h"
#include "web/internal.h"

const char *const web_plan_names[WEB_PLAN_FIELDS] = {
    "flight_rules", "aircraft",      "cruise_tas",  "departure",       "deptime",
    "actual_deptime", "altitude",    "arrival",     "enroute_hours",   "enroute_minutes",
    "fuel_hours",   "fuel_minutes",  "alternate",   "remarks",         "route",
};

/* The resolver knows one aircraft: the plan's callsign as session 1. */
typedef struct {
    const char *callsign;
} one_cs;

static int r_to_session(void *user, slice callsign, uint64_t *session)
{
    one_cs *o = user;
    if (!slice_eq_cstr(callsign, o->callsign))
        return -1;
    *session = 1;
    return 0;
}

static int r_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    one_cs *o = user;
    size_t n = strlen(o->callsign);
    if (session != 1 || n > cap)
        return -1;
    memcpy(out, o->callsign, n);
    return (int)n;
}

static slice *plan_slot(v2_plan *p, int i)
{
    slice *s[WEB_PLAN_FIELDS];
    s[0] = &p->rules;
    s[1] = &p->aircraft;
    s[2] = &p->tas;
    s[3] = &p->dep;
    s[4] = &p->dep_time;
    s[5] = &p->act_dep_time;
    s[6] = &p->alt;
    s[7] = &p->dest;
    s[8] = &p->hrs_enroute;
    s[9] = &p->min_enroute;
    s[10] = &p->hrs_fuel;
    s[11] = &p->min_fuel;
    s[12] = &p->alternate;
    s[13] = &p->remarks;
    s[14] = &p->route;
    return s[i];
}

static void resolver(one_cs *o, v2_resolver *r)
{
    memset(r, 0, sizeof *r);
    r->user = o;
    r->to_session = r_to_session;
    r->to_callsign = r_to_callsign;
    r->self = 1;
}

/* "$FP<callsign>:*A:<plan>" read as a FLIGHT_PLAN; slices into line and
 * map (its arena). */
static int read_line(v2_fsdmap *map, const char *callsign, const char *plan, size_t n, buf *line, v2_plan *out)
{
    one_cs o;
    v2_resolver r;
    v2_fsd_result res;
    o.callsign = callsign;
    resolver(&o, &r);
    v2_fsdmap_init(map, &r, NULL);
    buf_reset(line);
    buf_puts(line, "$FP");
    buf_puts(line, callsign);
    buf_puts(line, ":*A:");
    buf_put(line, plan, n);
    if (line->err || v2_fsd_to_v2(map, slice_make(line->p, line->len), &res) != V2_FSD_MSG ||
        res.msg.type != V2_MSG_FLIGHT_PLAN)
        return -1;
    *out = res.msg.u.fp.plan;
    return 0;
}

int web_plan_compose(const char *callsign, const char *const fields[WEB_PLAN_FIELDS], char *out, size_t cap,
                     const char **why)
{
    v2_msg m;
    v2_plan back;
    one_cs o;
    v2_resolver r;
    v2_fsdmap *map;
    buf b, line;
    const char *end, *c1, *c2;
    size_t n;
    int i, rc = -1;
    *why = "invalid flight plan";
    if (!v2_label_valid(slice_cstr(callsign))) {
        *why = "callsign must be 2-10 of A-Z, 0-9, - and _";
        return -1;
    }
    if (fields[3][0] == '\0' || fields[7][0] == '\0') {
        *why = "departure and arrival are required";
        return -1;
    }
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.from = 1;
    m.u.fp.subject = 1;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    for (i = 0; i < WEB_PLAN_FIELDS; i++)
        *plan_slot(&m.u.fp.plan, i) = slice_cstr(fields[i]);
    if ((map = malloc(sizeof *map)) == NULL)
        return -1;
    buf_init(&b, 8192);
    buf_init(&line, 8192);
    /* The v2 rules: field sizes, printable text. */
    if (v2_msg_encode(&b, &m) != V2_MSG_OK || b.err) {
        *why = "a field is too long or holds characters a flight plan cannot";
        goto out;
    }
    /* The FSD form, as the server stores what a pilot files. */
    o.callsign = callsign;
    resolver(&o, &r);
    v2_fsdmap_init(map, &r, NULL);
    buf_reset(&b);
    if (v2_fsd_from_v2(map, &m, &b) != 1 || b.err)
        goto out;
    end = b.p + b.len;
    c1 = memchr(b.p, ':', b.len);
    c2 = c1 ? memchr(c1 + 1, ':', (size_t)(end - c1 - 1)) : NULL;
    if (c2 == NULL)
        goto out;
    n = (size_t)(end - (c2 + 1));
    while (n > 0 && (c2[n] == '\n' || c2[n] == '\r'))
        n--;
    if (n >= cap) {
        *why = "the flight plan is too long";
        goto out;
    }
    /* Read back: a field that does not survive the FSD form (a ':' inside
     * one, a character Latin-1 lacks) is refused. */
    if (read_line(map, callsign, c2 + 1, n, &line, &back) != 0)
        goto out;
    for (i = 0; i < WEB_PLAN_FIELDS; i++)
        if (!slice_eq_cstr(*plan_slot(&back, i), fields[i])) {
            *why = "a field holds ':' or a character an FSD flight plan cannot carry";
            goto out;
        }
    memcpy(out, c2 + 1, n);
    out[n] = '\0';
    rc = 0;
out:
    buf_free(&b);
    buf_free(&line);
    free(map);
    return rc;
}

int web_plan_fields(const char *callsign, const char *plan, char *text, size_t cap, const char *out[WEB_PLAN_FIELDS])
{
    v2_fsdmap *map;
    v2_plan p;
    buf line;
    size_t used = 0;
    int i, rc = -1;
    if ((map = malloc(sizeof *map)) == NULL)
        return -1;
    buf_init(&line, 8192);
    if (read_line(map, callsign, plan, strlen(plan), &line, &p) != 0)
        goto done;
    for (i = 0; i < WEB_PLAN_FIELDS; i++) {
        slice f = *plan_slot(&p, i);
        if (f.n >= cap - used)
            goto done;
        memcpy(text + used, f.p, f.n);
        text[used + f.n] = '\0';
        out[i] = text + used;
        used += f.n + 1u;
    }
    rc = 0;
done:
    buf_free(&line);
    free(map);
    return rc;
}

int web_plans_load(wreq *q)
{
    int i, n = 0;
    long long since = now_unix() - q->w->dep.fp_relink_s;
    if (store_fp_list_cid(q->w->dep.d, q->v.u.cid, 0, q->fps, WEB_PLANS_PER_ACCOUNT, &q->n) != 0)
        return -1;
    for (i = 0; i < q->n; i++)
        if (q->fps[i].active_at >= since)
            q->fps[n++] = q->fps[i];
    q->n = n;
    return 0;
}
