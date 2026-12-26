/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What is wrong or doubtful in an airport. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/geom.h"
#include "sweatbox/text.h"
#include "text/sweatbox.h"

#define MISS_FT (3.0 * SBX_JOIN_FT)
#define FAR_NM 8.0           /* from the middle: nothing of an airport is that far away */
#define NUMBER_OFF_DEG 12.0
#define MODEL_YEAR 2025.0    /* the magnetic model's: the same answer every day */

static int is_way(const sbx_surface *s) { return (s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY) && s->npt >= 2; }

static int is_point(sbx_pt p) { return p.lat >= -90 && p.lat <= 90 && p.lon >= -180 && p.lon <= 180; }


/* ---- the airport's own values ---------------------------------------------- */

static void check_values(const sbx_apt *a, sbx_issues *is)
{
    text_lang lang = is->lang;
    if (strlen(a->icao) != 4 || strchr(a->icao, '_') != NULL || !sbx_name_ok(SBX_PARKING, a->icao, 1))
        sbx_issue_add_code(is, SBX_I_ICAO, SBX_WARN, 0, -1, -1, -1, TL(lang, sweatbox_apt_check_icao_bad), a->icao);
    else if (strcmp(a->icao, "DFLT") == 0)
        sbx_issue_add_code(is, SBX_I_ICAO, SBX_WARN, 0, -1, -1, -1, TL(lang, sweatbox_apt_check_icao_none));
#define VALUE(...) sbx_issue_add_code(is, SBX_I_VALUE, SBX_WARN, 0, -1, -1, -1, __VA_ARGS__)
    if (!(a->pattern_ft > a->field_ft))
        VALUE(TL(lang, sweatbox_apt_check_pattern_low), a->pattern_ft, a->field_ft);
    else if (a->pattern_ft - a->field_ft > 5000)
        VALUE(TL(lang, sweatbox_apt_check_pattern_high), a->pattern_ft - a->field_ft);
    if (!(a->pattern_nm >= 0.5 && a->pattern_nm <= 20))
        VALUE(TL(lang, sweatbox_apt_check_pattern_size), a->pattern_nm);
    if (!(a->climb_props_ft > a->field_ft))
        VALUE(TL(lang, sweatbox_apt_check_climb_props), a->climb_props_ft);
    if (!(a->climb_jets_ft > a->field_ft))
        VALUE(TL(lang, sweatbox_apt_check_climb_jets), a->climb_jets_ft);
}

/* Returns 1 when the sign was found to be the wrong one; *model: the real value. */
static int check_variation(const sbx_apt *a, sbx_pt mid, double *model, sbx_issues *is)
{
    text_lang lang = is->lang;
    double off, other, have = fabs(a->magvar), want;
    int east = a->magvar < 0;
    *model = sbx_magvar_west(mid.lat, mid.lon, a->field_ft, MODEL_YEAR);
    off = fabs(sbx_angle(*model, a->magvar));
    other = fabs(sbx_angle(*model, -a->magvar));
    want = fabs(*model);
    if (off > other + 1.5 && other <= 3) {
        sbx_issue_add_code(is, SBX_I_VARIATION_SIGN, SBX_WARN, 0, -1, -1, -1,
                           east ? TL(lang, sweatbox_apt_check_sign_east_west) : TL(lang, sweatbox_apt_check_sign_west_east),
                           have, want);
        return 1;
    }
    if (off > 4)
        sbx_issue_add_code(is, SBX_I_VARIATION, SBX_WARN, 0, -1, -1, -1,
                           east ? (*model < 0 ? TL(lang, sweatbox_apt_check_variation_east_east) :
                                                TL(lang, sweatbox_apt_check_variation_east_west)) :
                                  (*model < 0 ? TL(lang, sweatbox_apt_check_variation_west_east) :
                                                TL(lang, sweatbox_apt_check_variation_west_west)),
                           have, want);
    return 0;
}

/* ---- each surface ------------------------------------------------------------ */

static void check_name(const sbx_apt *a, int i, sbx_issues *is)
{
    const sbx_surface *s = &a->s[i];
    text_lang lang = is->lang;
    char l[SBX_FULL_NAME_MAX];
    int other = -1, k;
    sbx_full_name(s, l, sizeof l);
    if (!sbx_name_ok(s->kind, s->name, 0) || (s->kind == SBX_RUNWAY && !sbx_name_ok(SBX_RUNWAY, s->name2, 0))) {
        sbx_issue_add_code(is, SBX_I_NAME_BAD, SBX_ERROR, 0, i, -1, -1,
                           SBX_BY_KIND(s->kind, TL(lang, sweatbox_apt_check_name_bad_parking),
                                       TL(lang, sweatbox_apt_check_name_bad_runway),
                                       TL(lang, sweatbox_apt_check_name_bad_taxiway),
                                       TL(lang, sweatbox_apt_check_name_bad_hold)), l);
        return;
    }
    if (s->kind != SBX_TAXIWAY) /* its parts share a name */
        other = sbx_apt_find(a, (int)s->kind, s->name, NULL);
    if (s->kind == SBX_RUNWAY && (k = sbx_apt_find(a, SBX_RUNWAY, s->name2, NULL)) >= 0 && k < i &&
        (other < 0 || other >= i))
        other = k;
    if (other >= 0 && other < i) {
        sbx_issue_add_code(is, SBX_I_NAME_TWICE, SBX_ERROR, 0, i, -1, other,
                           s->kind == SBX_PARKING ? TL(lang, sweatbox_apt_check_name_twice_parking) :
                           s->kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_name_twice_runway) :
                                                   TL(lang, sweatbox_apt_check_name_twice_hold), l);
        return;
    }
    if (s->kind == SBX_HOLD && (k = sbx_apt_find(a, SBX_TAXIWAY, s->name, NULL)) >= 0)
        sbx_issue_add_code(is, SBX_I_NAME_TWICE, SBX_WARN, 0, i, -1, k,
                           TL(lang, sweatbox_apt_check_hold_like_taxiway), s->name);
}

/* Returns 1 when its points are fit for the rest of the checks. */
static int check_points(const sbx_apt *a, int i, sbx_pt mid, sbx_issues *is)
{
    const sbx_surface *s = &a->s[i];
    int one = s->kind == SBX_PARKING || s->kind == SBX_HOLD;
    text_lang lang = is->lang;
    char l[SBX_FULL_NAME_MAX];
    size_t k, far_at = s->npt;
    double far_nm = FAR_NM;
    sbx_full_name(s, l, sizeof l);
    if (one ? s->npt != 1 : s->npt < 2) {
        sbx_issue_add_code(is, SBX_I_FEW_POINTS, SBX_ERROR, 0, i, -1, -1,
                           SBX_BY_KIND(s->kind,
                                       s->npt ? TL(lang, sweatbox_apt_check_parking_points) :
                                                TL(lang, sweatbox_apt_check_parking_no_point),
                                       TL(lang, sweatbox_apt_check_runway_few_points),
                                       TL(lang, sweatbox_apt_check_taxiway_few_points),
                                       s->npt ? TL(lang, sweatbox_apt_check_hold_points) :
                                                TL(lang, sweatbox_apt_check_hold_no_point)), l);
        return 0;
    }
    for (k = 0; k < s->npt; k++) {
        double d;
        if (!is_point(s->pt[k])) {
            sbx_issue_add_code(is, SBX_I_FAR_AWAY, SBX_ERROR, 0, i, (int)k, -1,
                               SBX_BY_KIND(s->kind, TL(lang, sweatbox_apt_check_nowhere_parking),
                                           TL(lang, sweatbox_apt_check_nowhere_runway),
                                           TL(lang, sweatbox_apt_check_nowhere_taxiway),
                                           TL(lang, sweatbox_apt_check_nowhere_hold)), (int)k + 1, l);
            return 0;
        }
        d = fabs(s->pt[k].lat - mid.lat) * 60.0;
        if (d <= FAR_NM && fabs(s->pt[k].lon - mid.lon) * 60.0 <= FAR_NM)
            continue; /* most of them, without a sine */
        if ((d = sbx_dist_nm(mid, s->pt[k])) > far_nm) {
            far_nm = d;
            far_at = k;
        }
    }
    if (far_at < s->npt)
        sbx_issue_add_code(is, SBX_I_FAR_AWAY, SBX_WARN, 0, i, (int)far_at, -1,
                           SBX_BY_KIND(s->kind, TL(lang, sweatbox_apt_check_far_parking),
                                       TL(lang, sweatbox_apt_check_far_runway), TL(lang, sweatbox_apt_check_far_taxiway),
                                       TL(lang, sweatbox_apt_check_far_hold)), (int)far_at + 1, l, far_nm);
    return 1;
}

static void check_line(const sbx_apt *a, int i, sbx_issues *is)
{
    const sbx_surface *s = &a->s[i];
    sbx_plane pl;
    sbx_xy p, q, r, first, last;
    text_lang lang = is->lang;
    char l[SBX_FULL_NAME_MAX];
    size_t k;
    int turns = 0, turn = 0;
    sbx_full_name(s, l, sizeof l);
    sbx_plane_init(&pl, s->pt[0]);
    first = p = sbx_to_xy(&pl, s->pt[0]);
    last = sbx_to_xy(&pl, s->pt[s->npt - 1u]);
    q = sbx_to_xy(&pl, s->pt[1]);
    for (k = 1; k + 1u < s->npt; k++, p = q, q = r) {
        double ax = q.x - p.x, ay = q.y - p.y, bx, by, la, lb, t;
        sbx_xy n;
        r = sbx_to_xy(&pl, s->pt[k + 1u]);
        bx = r.x - q.x;
        by = r.y - q.y;
        la = sqrt(ax * ax + ay * ay);
        lb = sqrt(bx * bx + by * by);
        /* Once is how a fork is drawn as one taxiway: out along one arm and back.
         * Points in the wrong order turn twice. */
        if (la > 50 && lb > 50 && ax * bx + ay * by < -0.9 * la * lb) {
            if (turns++ == 0) {
                turn = (int)k;
            } else {
                sbx_issue_add_code(is, SBX_I_ORDER, SBX_WARN, 0, i, turn, -1,
                                   s->kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_order_runway) :
                                                           TL(lang, sweatbox_apt_check_order_taxiway),
                                   l, turn + 1, (int)k + 1);
                return;
            }
        }
        if (s->kind == SBX_RUNWAY && sbx_seg_near(first, last, q, &t, &n) > SBX_JOIN_FT) {
            sbx_issue_add_code(is, SBX_I_ORDER, SBX_WARN, 0, i, (int)k, -1, TL(lang, sweatbox_apt_check_off_runway),
                               (int)k + 1, l);
            return;
        }
    }
}

static int end_number(const char *name)
{
    int n = 0;
    for (; *name >= '0' && *name <= '9' && n < 1000; name++)
        n = 10 * n + (*name - '0');
    return n;
}

static char end_letter(const char *name)
{
    size_t n = strlen(name);
    char c = n > 0 ? sbxt_up(name[n - 1u]) : '\0';
    return c >= 'A' ? c : '\0';
}

static void check_runway(const sbx_apt *a, int i, int wrong_sign, double model, sbx_issues *is)
{
    const sbx_surface *s = &a->s[i];
    int na = end_number(s->name), nb = end_number(s->name2);
    char la = end_letter(s->name), lb = end_letter(s->name2);
    double course, off, other, len = sbx_dist_ft(s->pt[0], s->pt[s->npt - 1u]);
    text_lang lang = is->lang;
    if ((na + 17) % 36 + 1 != nb || (la == 'L' ? 'R' : la == 'R' ? 'L' : la) != lb)
        sbx_issue_add_code(is, SBX_I_RUNWAY_ENDS, SBX_WARN, 0, i, -1, -1, TL(lang, sweatbox_apt_check_runway_ends),
                           s->name, s->name2);
    course = sbx_bearing(s->pt[0], s->pt[s->npt - 1u]);
    off = fabs(sbx_angle(na * 10.0, course + a->magvar));
    other = fabs(sbx_angle(na * 10.0, course + model));
    if (off > NUMBER_OFF_DEG && !(wrong_sign && other <= NUMBER_OFF_DEG)) { /* that was said once, for all */
        double back = fabs(sbx_angle(na * 10.0, course + 180.0 + a->magvar));
        /* worth saying only if the model does not say that the sign is right */
        double sign = fabs(-a->magvar - model) < fabs(a->magvar - model) ? fabs(sbx_angle(na * 10.0, course - a->magvar)) : 180;
        sbx_issue_add_code(is, SBX_I_RUNWAY_NUMBER, SBX_WARN, 0, i, -1, -1,
                           back <= NUMBER_OFF_DEG ? TL(lang, sweatbox_apt_check_number_other_end) :
                           sign <= NUMBER_OFF_DEG ? TL(lang, sweatbox_apt_check_number_other_sign) :
                                                    TL(lang, sweatbox_apt_check_number_off),
                           s->name, s->name2, sbx_norm360(course + a->magvar), off);
    }
    if (s->have_displaced && s->displaced_ft[0] + s->displaced_ft[1] >= len)
        sbx_issue_add_code(is, SBX_I_DISPLACED, SBX_WARN, 0, i, -1, -1,
                           TL(lang, sweatbox_apt_check_displaced), s->name, s->name2, len, s->displaced_ft[0],
                           s->displaced_ft[1]);
}

/* ---- where they meet ------------------------------------------------------- */

typedef struct {
    int met;                 /* something is within reach */
    int end_met[2];          /* at its first, its last point */
    int miss[2];             /* the place just short of, or -1 */
} way;

static void check_places(const sbx_apt *a, way *w, sbx_issues *is)
{
    sbx_meets m;
    size_t i;
    int k;
    text_lang lang = is->lang;
    char l[SBX_FULL_NAME_MAX], o[SBX_FULL_NAME_MAX];
    if (sbx_meets_find(a, -1, SBX_JOIN_FT, &m) != 0)
        return;
    if (m.partial || sbx_way_points(a) > SBX_APT_MAX_WAY_POINTS)
        sbx_say_too_much(is, 0, !m.partial);
    for (i = 0; i < m.n; i++) {
        const sbx_meet *x = &m.v[i];
        int ta = a->s[x->sa].kind == SBX_TAXIWAY || a->s[x->sb].kind != SBX_TAXIWAY; /* speak of the taxiway */
        int s = ta ? x->sa : x->sb, other = ta ? x->sb : x->sa;
        for (k = 0; k < 2; k++) {
            way *y = &w[k ? x->sb : x->sa];
            double at0 = k ? x->b0 : x->a0, at1 = k ? x->b1 : x->a1;
            const double *along = m.along[k ? x->sb : x->sa];
            size_t n = a->s[k ? x->sb : x->sa].npt;
            y->met = 1;
            if (at0 <= SBX_JOIN_FT)
                y->end_met[0] = 1;
            if (at1 >= along[n - 1u] - SBX_JOIN_FT)
                y->end_met[1] = 1;
        }
        if (x->joined)
            continue;
        sbx_full_name(&a->s[s], l, sizeof l);
        sbx_full_name(&a->s[other], o, sizeof o);
        if (x->ft <= SBX_SAME_FT)
            sbx_issue_add_code(is, SBX_I_CROSSING, SBX_WARN, 0, s, ta ? x->ia : x->ib, other,
                               a->s[s].kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_meets_runway_runway) :
                               a->s[other].kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_meets_taxiway_runway) :
                                                                TL(lang, sweatbox_apt_check_meets_taxiway_taxiway),
                               l, o, (ta ? x->ia : x->ib) + 1);
        else
            sbx_issue_add_code(is, SBX_I_CROSSING, SBX_WARN, 0, s, ta ? x->ia : x->ib, other,
                               a->s[s].kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_passes_runway_runway) :
                               a->s[other].kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_passes_taxiway_runway) :
                                                                TL(lang, sweatbox_apt_check_passes_taxiway_taxiway),
                               l, o, x->ft);
    }
    sbx_meets_free(&m);
    if (sbx_meets_find(a, -1, MISS_FT, &m) != 0)
        return;
    for (i = 0; i < m.n; i++) {
        const sbx_meet *x = &m.v[i];
        if (x->ft <= SBX_JOIN_FT || m.partial)
            continue;
        for (k = 0; k < 2; k++) {
            int s = k ? x->sb : x->sa, at_end, e;
            const sbx_xy *p = m.xy[s];
            size_t n = a->s[s].npt;
            const sbx_xy *tip, *before, *oa;
            sbx_xy q;
            double dx, dy, vx, vy, t = k ? x->ta : x->tb;
            if (a->s[s].kind != SBX_TAXIWAY || !(x->ends & (k ? 2 : 1)))
                continue;
            at_end = (k ? x->lb : x->la) > SBX_SAME_FT;
            e = at_end ? 1 : 0;
            if (w[s].end_met[e] || (w[s].miss[e] >= 0 && m.v[w[s].miss[e]].ft <= x->ft))
                continue;
            /* does it lead there, or only end beside it? */
            tip = at_end ? &p[n - 1u] : &p[0];
            before = at_end ? &p[n - 2u] : &p[1];
            oa = &m.xy[k ? x->sa : x->sb][k ? x->ia : x->ib];
            q.x = oa[0].x + t * (oa[1].x - oa[0].x);
            q.y = oa[0].y + t * (oa[1].y - oa[0].y);
            dx = tip->x - before->x;
            dy = tip->y - before->y;
            vx = q.x - tip->x;
            vy = q.y - tip->y;
            if (dx * vx + dy * vy < 0.5 * sqrt((dx * dx + dy * dy) * (vx * vx + vy * vy)))
                continue;
            w[s].miss[e] = (int)i;
        }
    }
    for (i = 0; i < a->ns; i++) {
        for (k = 0; k < 2; k++) {
            const sbx_meet *x;
            int other;
            if (w[i].miss[k] < 0)
                continue;
            x = &m.v[w[i].miss[k]];
            other = x->sa == (int)i ? x->sb : x->sa;
            sbx_issue_add_code(is, SBX_I_NEAR_MISS, SBX_WARN, 0, (int)i, k ? (int)a->s[i].npt - 1 : 0, other,
                               a->s[other].kind == SBX_RUNWAY ? TL(lang, sweatbox_apt_check_short_of_runway) :
                                                                TL(lang, sweatbox_apt_check_short_of_taxiway),
                               sbx_full_name(&a->s[i], l, sizeof l), x->ft, sbx_full_name(&a->s[other], o, sizeof o),
                               SBX_JOIN_FT);
            w[i].met = 1; /* said */
        }
    }
    sbx_meets_free(&m);
}

/* ---- hold points ------------------------------------------------------------- */

typedef struct {
    unsigned char *on;
} holds;

static int hold_near(void *ctx, const sbx_seg *a, const sbx_seg *b)
{
    holds *h = ctx;
    const sbx_seg *w = a->group ? b : a, *p = a->group ? a : b;
    double t;
    sbx_xy q;
    if (sbx_seg_near(w->a, w->b, p->a, &t, &q) <= SBX_JOIN_FT)
        h->on[p->s] = 1;
    return 0;
}

static void check_holds(const sbx_apt *a, sbx_pt mid, sbx_issues *is)
{
    sbx_plane pl;
    sbx_seg *v;
    holds h;
    size_t i, k, n = 0, m = 0, nh = 0;
    for (i = 0; i < a->ns; i++) {
        n += a->s[i].npt;
        nh += a->s[i].kind == SBX_HOLD;
    }
    if (nh == 0)
        return;
    v = malloc(n * sizeof *v);
    h.on = calloc(a->ns, 1);
    if (v == NULL || h.on == NULL) {
        free(v);
        free(h.on);
        return;
    }
    sbx_plane_init(&pl, mid);
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        if (!is_way(s) && s->kind != SBX_HOLD)
            continue;
        for (k = 0; k + 1u < s->npt || (k == 0 && s->kind == SBX_HOLD && s->npt == 1); k++, m++) {
            v[m].a = sbx_to_xy(&pl, s->pt[k]);
            v[m].b = s->kind == SBX_HOLD ? v[m].a : sbx_to_xy(&pl, s->pt[k + 1u]);
            v[m].s = (int)i;
            v[m].i = (int)k;
            v[m].group = s->kind == SBX_HOLD;
            sbx_seg_box(&v[m]);
        }
    }
    if (sbx_seg_pairs(v, m, SBX_JOIN_FT, 0, hold_near, &h) == 0)
        for (i = 0; i < a->ns; i++)
            if (a->s[i].kind == SBX_HOLD && a->s[i].npt == 1 && !h.on[i])
                sbx_issue_add_code(is, SBX_I_HOLD_ALONE, SBX_WARN, 0, (int)i, 0, -1,
                                   TL(is->lang, sweatbox_apt_check_hold_alone), a->s[i].name);
    free(v);
    free(h.on);
}

void sbx_apt_check(const sbx_apt *a, sbx_issues *is)
{
    sbx_pt mid = {0, 0};
    way *w;
    size_t i;
    double model = 0;
    int have_mid, wrong_sign = 0, runways = 0, taxiways = 0, fit = 1;
    if (is == NULL)
        return;
    check_values(a, is);
    have_mid = sbx_apt_median(a, 0, &mid) == 0 && is_point(mid);
    if (have_mid)
        wrong_sign = check_variation(a, mid, &model, is);
    w = calloc(a->ns + 1u, sizeof *w);
    if (w == NULL)
        return;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        w[i].miss[0] = w[i].miss[1] = -1;
        runways += s->kind == SBX_RUNWAY;
        taxiways += s->kind == SBX_TAXIWAY;
        check_name(a, (int)i, is);
        if (!check_points(a, (int)i, mid, is)) {
            fit = 0;
            continue;
        }
        if (is_way(s))
            check_line(a, (int)i, is);
        if (s->kind == SBX_RUNWAY)
            check_runway(a, (int)i, wrong_sign, model, is);
        if (s->kind == SBX_HOLD && s->hold_runway[0] && sbx_apt_find(a, SBX_RUNWAY, s->hold_runway, NULL) < 0)
            sbx_issue_add_code(is, SBX_I_HOLD_RUNWAY, SBX_WARN, 0, (int)i, -1, -1,
                               TL(is->lang, sweatbox_apt_check_hold_runway), s->name, s->hold_runway);
    }
    if (runways == 0)
        sbx_issue_add_code(is, SBX_I_NO_RUNWAY, SBX_WARN, 0, -1, -1, -1, TL(is->lang, sweatbox_apt_check_no_runway));
    if (fit && have_mid) {
        check_places(a, w, is);
        check_holds(a, mid, is);
        for (i = 0; i < a->ns && runways + taxiways > 1; i++) {
            char l[SBX_FULL_NAME_MAX];
            if (is_way(&a->s[i]) && !w[i].met)
                sbx_issue_add_code(is, SBX_I_ALONE, SBX_WARN, 0, (int)i, -1, -1,
                                   a->s[i].kind == SBX_RUNWAY ? TL(is->lang, sweatbox_apt_check_alone_runway) :
                                                                TL(is->lang, sweatbox_apt_check_alone_taxiway),
                                   sbx_full_name(&a->s[i], l, sizeof l));
        }
    }
    free(w);
}
