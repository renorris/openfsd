/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The map of the Scenario tab (ui_sbxair.h): the airport with the aircraft of
 * the scenario on it, moved and turned with the mouse, and where that airport
 * comes from.
 *
 * A scenario names its airport ("EIDW"), and the places in it are for that one.
 * It is looked for by that name: in the file itself, in the Airport tab, beside
 * the scenario, where it was the last time, in the session, on the server. What
 * is taken from the Airport tab or the session follows what is done to it there. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui/platform.h"
#include "gui/ui_sbxair.h"
#include "sweatbox/native.h"
#include "sweatbox/types.h"
#include "text/gui.h"

#define GRAB 11.0f

static struct nk_color faded(struct nk_color c, int a)
{
    c.a = (nk_byte)a;
    return c;
}

/* ---- where the airport is from ------------------------------------------------------------------ */

static int same_code(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if ((*a & ~32) != (*b & ~32))
            return 0;
    return *a == *b;
}

/* Take it. leaf: what its file or place is called. */
static int use(airtab *t, const sbx_apt *a, int src, const char *path, const char *leaf, uint32_t gen)
{
    int other = t->e.apt == NULL || !same_code(t->e.apt->icao, a->icao);
    if (aed_set_airport(&t->e, a) != 0)
        return -1;
    t->src = src;
    t->src_gen = gen;
    gw_copy(t->src_path, sizeof t->src_path, path);
    gw_copy(t->src_name, sizeof t->src_name, leaf);
    gw_copy(t->src_code, sizeof t->src_code, t->e.head.airport);
    if (other)
        t->fit = 1;
    return 0;
}

/* The user chose it: a scenario that says it is for another airport is for this one from now on. */
static void is_for(airtab *t)
{
    char why[AED_WHY];
    const char *code = t->e.apt != NULL ? t->e.apt->icao : "";
    if (code[0] == '\0' || t->e.head.airport[0] == '\0' || same_code(code, t->e.head.airport))
        return;
    aed_seal(&t->e); /* each choice is a step of its own */
    if (aed_set_head(&t->e, AED_F_AIRPORT, code, why, sizeof why) == 0)
        gw_copy(t->src_code, sizeof t->src_code, t->e.head.airport);
}

/* Quietly: 0, or -1 when there is none, or it is not for that code. */
static int from_path(airtab *t, const char *path, const char *code)
{
    uint64_t size = 0;
    FILE *f;
    buf b;
    char z[8192];
    size_t n;
    sbx_apt a;
    int rc = -1;
    if (!plat_exists(path, &size) || size == 0 || size > SBX_FILE_MAX || (f = plat_fopen(path, "rb")) == NULL)
        return -1;
    buf_init(&b, SBX_FILE_MAX);
    while ((n = fread(z, 1, sizeof z, f)) > 0)
        buf_put(&b, z, n);
    if (!ferror(f) && !b.err) {
        sbx_format fmt = sbx_format_of(buf_slice(&b));
        if ((fmt == SBX_FMT_AIRPORT || fmt == SBX_FMT_APT) && sbx_airport_read(buf_slice(&b), &a, NULL, NULL) == 0) {
            if (code == NULL || same_code(a.icao, code))
                rc = use(t, &a, AIR_FROM_FILE, path, fl_leaf(path, plat_is_windows()), 0);
            sbx_apt_free(&a);
        }
    }
    fclose(f);
    buf_free(&b);
    return rc;
}

static void key_of(const char *code, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, "air.at.");
    for (; *code; code++) { /* keys are letters: digits as letters too */
        char c = *code;
        gm_str_putc(&s, (char)(c >= 'A' && c <= 'Z' ? c + 32 : c >= '0' && c <= '9' ? 'a' + (c - '0') : c));
    }
}

static int is_code(const char *z, size_t n)
{
    size_t i;
    if (n < 3 || n > 4)
        return 0;
    for (i = 0; i < n; i++)
        if (!((z[i] >= 'A' && z[i] <= 'Z') || (z[i] >= 'a' && z[i] <= 'z') || (z[i] >= '0' && z[i] <= '9' && i > 0)))
            return 0;
    return 1;
}

/* The code most flights begin or end at. */
static void usual(const airtab *t, char out[8])
{
    const sbx_air *d = &t->e.d;
    size_t i, j, best = 0, end;
    out[0] = '\0';
    for (i = 0; i < d->n && i < 300u; i++)
        for (end = 0; end < 2; end++) {
            const char *z = end ? d->e[i].ac.arr : d->e[i].ac.dep;
            size_t n = 0;
            if (!d->e[i].is_ac || !is_code(z, strlen(z)))
                continue;
            for (j = 0; j < d->n; j++)
                n += d->e[j].is_ac && (same_code(d->e[j].ac.dep, z) || same_code(d->e[j].ac.arr, z));
            if (n > best) {
                best = n;
                gw_copy(out, 8, z);
                gw_upper(out);
            }
        }
}

static const v2_sbx_file *in_library(const airtab *t, const char *code)
{
    const sbxc_view *v = sbxc_get(sbw_box(t->w));
    size_t i;
    if (!sbw_can_send(t->w))
        return NULL;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == V2_SBX_F_AIRPORT && same_code(v->files[i].icao, code))
            return &v->files[i];
    return NULL;
}

/* The airport of that code, from the nearest place that has it: 1 found, or it is on its way. */
static int look_for(airtab *t, const char *code)
{
    static const char *const EXT[] = {SBX_AIRPORT_EXT, ".apt"};
    char dir[FL_PATH], leaf[FL_NAME], path[FL_PATH], key[40], low[8];
    const v2_sbx_file *f;
    const sbx_apt *a;
    uint32_t gen = 0;
    int i, win = plat_is_windows();
    size_t n;
    if (code[0] == '\0')
        return 0;
    a = sbw_apt(t->w, SBW_APT_EDITOR, &gen);
    if (a != NULL && same_code(a->icao, code))
        return use(t, a, AIR_FROM_EDITOR, "", "", gen) == 0;
    gw_copy(low, sizeof low, code);
    for (n = 0; low[n]; n++)
        if (low[n] >= 'A' && low[n] <= 'Z')
            low[n] = (char)(low[n] + 32);
    if (t->d.path[0] || t->src_path[0]) { /* beside the scenario */
        if (fl_parent(t->d.path[0] ? t->d.path : t->src_path, win, dir, sizeof dir) == 0)
            for (i = 0; i < 4; i++) {
                air_words(leaf, sizeof leaf, i < 2 ? code : low, EXT[i % 2], "");
                if (fl_join(dir, leaf, win, path, sizeof path) == 0 && from_path(t, path, NULL) == 0)
                    return 1;
            }
    }
    key_of(code, key, sizeof key);
    if (sbw_conf(t->w, key)[0] && from_path(t, sbw_conf(t->w, key), code) == 0)
        return 1;
    a = sbw_apt(t->w, SBW_APT_SESSION, &gen);
    if (a != NULL && same_code(a->icao, code))
        return use(t, a, AIR_FROM_SESSION, "", "", gen) == 0;
    f = in_library(t, code);
    if (f != NULL && t->want == 0) {
        gw_copy(t->src_name, sizeof t->src_name, f->name);
        t->want = sbw_download(t->w, V2_SBX_F_AIRPORT, f->name);
        t->want_it = 0;
    }
    return t->want != 0;
}

static void remember(airtab *t)
{
    char key[40];
    if (t->src != AIR_FROM_FILE || t->e.apt == NULL)
        return;
    key_of(t->e.apt->icao, key, sizeof key);
    if (strcmp(sbw_conf(t->w, key), t->src_path) != 0)
        sbw_conf_set(t->w, key, t->src_path);
}

/* The codes the scenario could be for: what it says, the name of its file, where most of its flights go. */
static int look(airtab *t)
{
    char z[8];
    size_t n;
    if (t->e.head.airport[0])
        return look_for(t, t->e.head.airport);
    n = strcspn(t->d.name, " ._-");
    if (is_code(t->d.name, n) && n == 4u) {
        memcpy(z, t->d.name, n);
        z[n] = '\0';
        gw_upper(z);
        if (look_for(t, z))
            return 1;
    }
    usual(t, z);
    return look_for(t, z);
}

void air_source(airtab *t)
{
    uint32_t gen = 0;
    const sbx_apt *a;
    char *data;
    size_t n;
    if (t->src > AIR_OWN && t->e.head.airport[0] && strcmp(t->src_code, t->e.head.airport) != 0) {
        /* it says it is for another one now (typed, or undone) */
        if (t->e.apt == NULL || !same_code(t->e.apt->icao, t->e.head.airport)) {
            (void)aed_set_airport(&t->e, NULL);
            t->src = AIR_NOWHERE;
        }
        gw_copy(t->src_code, sizeof t->src_code, t->e.head.airport);
    }
    if (t->src == AIR_FROM_EDITOR || t->src == AIR_FROM_SESSION) { /* it goes with what is done to it there */
        a = sbw_apt(t->w, t->src == AIR_FROM_EDITOR ? SBW_APT_EDITOR : SBW_APT_SESSION, &gen);
        if (a != NULL && gen != t->src_gen && t->e.apt != NULL && same_code(a->icao, t->e.apt->icao) && t->e.drag == AED_D_NONE)
            (void)use(t, a, t->src, "", "", gen);
    }
    if (t->want && sbw_take(t->w, t->want, &data, &n)) {
        sbx_apt got;
        char name[64];
        t->want = 0;
        gw_copy(name, sizeof name, t->src_name);
        if (sbx_airport_read(slice_make(data, n), &got, NULL, NULL) == 0) {
            if (use(t, &got, AIR_FROM_SERVER, "", name, 0) == 0 && t->want_it)
                is_for(t);
            sbx_apt_free(&got);
        } else if (t->want_it)
            sbw_say(t->w, SBW_ERROR, T(gui_scenario_say_airport_unreadable));
        free(data);
    } else if (t->want && !sbxc_pending(sbw_box(t->w), t->want)) {
        t->want = 0;
        if (t->want_it)
            sbw_say(t->w, SBW_ERROR, T(gui_scenario_say_airport_missing));
    }
    if (t->src == AIR_NOWHERE && t->want == 0) {
        /* Once for each code and whenever another place has something: cheap enough to ask then. */
        unsigned long mark = t->d.doc * 31ul;
        const char *z;
        uint32_t g2 = 0;
        (void)sbw_apt(t->w, SBW_APT_EDITOR, &gen);
        (void)sbw_apt(t->w, SBW_APT_SESSION, &g2);
        mark = (mark + gen) * 31ul + g2;
        mark = mark * 31ul + (unsigned long)(sbw_can_send(t->w) ? sbxc_get(sbw_box(t->w))->nfiles + 1u : 0u);
        for (z = t->e.head.airport; *z; z++)
            mark = mark * 31ul + (unsigned char)*z;
        if (mark != t->looked_for) {
            t->looked_for = mark;
            (void)look(t);
        }
    }
}

void air_source_words(const airtab *t, char *out, size_t cap)
{
    switch (t->src) {
    case AIR_OWN: gw_copy(out, cap, T(gui_scenario_file_source_file)); break;
    case AIR_FROM_EDITOR: gw_copy(out, cap, T(gui_scenario_file_source_editor)); break;
    case AIR_FROM_SESSION: gw_copy(out, cap, T(gui_scenario_file_source_session)); break;
    case AIR_FROM_SERVER: (void)text_snprintf(out, cap, T(gui_scenario_file_source_server), t->src_name); break;
    case AIR_FROM_FILE: gw_copy(out, cap, t->src_name); break;
    default: gw_copy(out, cap, t->want ? T(gui_scenario_file_source_coming) : T(gui_scenario_file_source_none)); break;
    }
}

enum { SRC_FILE = 1, SRC_EDITOR, SRC_SESSION, SRC_LIB = 10 };

void air_source_menu(airtab *t, struct nk_rect at)
{
    const sbxc_view *v = sbxc_get(sbw_box(t->w));
    const sbx_apt *ed = sbw_apt(t->w, SBW_APT_EDITOR, NULL), *ss = sbw_apt(t->w, SBW_APT_SESSION, NULL);
    edk_item *it = calloc(v->nfiles + 4u, sizeof *it);
    size_t n = 0, i, first;
    if (it == NULL)
        return;
    it[n].text = T(gui_scenario_source_file), it[n].note = ".airport.json, .apt", it[n++].id = SRC_FILE;
    it[n].text = T(gui_scenario_source_editor), it[n].note = ed != NULL ? ed->icao : T(gui_scenario_source_editor_none), it[n].flags = ed != NULL ? 0 : EDK_OFF;
    it[n++].id = SRC_EDITOR;
    it[n].text = T(gui_scenario_source_session), it[n].note = ss != NULL ? ss->icao : T(gui_scenario_source_session_none), it[n].flags = ss != NULL ? 0 : EDK_OFF;
    it[n++].id = SRC_SESSION;
    for (i = 0, first = n; sbw_can_send(t->w) && i < v->nfiles; i++)
        if (v->files[i].kind == V2_SBX_F_AIRPORT) {
            it[n].text = v->files[i].name;
            it[n].note = T(gui_scenario_source_server);
            it[n].flags = n == first ? EDK_LINE : 0;
            it[n++].id = SRC_LIB + (int)i;
        }
    edk_menu(&t->k, AO_SOURCE, at, it, n, 240.0f);
    free(it);
}

static void chosen_file(void *ud, const char *path)
{
    airtab *t = ud;
    if (path == NULL)
        return;
    if (from_path(t, path, NULL) != 0) {
        sbw_say(t->w, SBW_ERROR, T(gui_scenario_say_no_airport_file));
        return;
    }
    is_for(t);
    remember(t);
}

void air_source_picked(airtab *t)
{
    const sbxc_view *v = sbxc_get(sbw_box(t->w));
    int id = edk_picked(&t->k, AO_SOURCE);
    uint32_t gen = 0;
    const sbx_apt *a;
    if (id == SRC_FILE) {
        filebox_ask q;
        memset(&q, 0, sizeof q);
        q.title = T(gui_scenario_source_dialog);
        q.what = T(gui_scenario_source_dialog_files);
        q.exts = SBW_EXT_AIRPORT;
        q.done = chosen_file;
        q.ud = t;
        sbw_file(t->w, &q);
    } else if (id == SRC_EDITOR || id == SRC_SESSION) {
        a = sbw_apt(t->w, id == SRC_EDITOR ? SBW_APT_EDITOR : SBW_APT_SESSION, &gen);
        if (a != NULL && use(t, a, id == SRC_EDITOR ? AIR_FROM_EDITOR : AIR_FROM_SESSION, "", "", gen) == 0)
            is_for(t);
    } else if (id >= SRC_LIB && (size_t)(id - SRC_LIB) < v->nfiles) {
        gw_copy(t->src_name, sizeof t->src_name, v->files[id - SRC_LIB].name);
        t->want = sbw_download(t->w, V2_SBX_F_AIRPORT, v->files[id - SRC_LIB].name);
        t->want_it = 1;
    }
}

/* ---- the view ------------------------------------------------------------------------------------ */

static double feet(const airtab *t, float units)
{
    double ppf = sbc_view(t->c)->ppf;
    return ppf > 0.0 ? (double)units / ppf : 0.0;
}

/* The airport (1), or all aircraft with it (2). */
static void fit(airtab *t, int what)
{
    const aed *e = &t->e;
    sbx_pt *p;
    size_t i, k, n = 0, cap = e->d.n + (t->have_made ? t->made.n : 0u);
    if (e->apt != NULL)
        for (i = 0; i < e->apt->ns; i++)
            cap += e->apt->s[i].npt;
    if (what == 1 || (p = malloc((cap + 1u) * sizeof *p)) == NULL) {
        sbc_fit_airport(t->c);
        return;
    }
    if (e->apt != NULL)
        for (i = 0; i < e->apt->ns; i++)
            for (k = 0; k < e->apt->s[i].npt; k++)
                p[n++] = e->apt->s[i].pt[k];
    for (i = 0; i < e->d.n; i++)
        if (e->d.e[i].is_ac && e->d.e[i].ac.resolved)
            p[n++] = e->d.e[i].ac.pos;
    for (i = 0; what == 3 && t->have_made && i < t->made.n; i++)
        if (t->made.e[i].is_ac && t->made.e[i].ac.resolved)
            p[n++] = t->made.e[i].ac.pos;
    if (n > 0)
        sbc_fit_points(t->c, p, n);
    free(p);
}

static int ground(const airtab *t, const sbx_acdef *d)
{
    return d->at == SBX_AT_PARKING || (d->speed_kt <= 30.0 && d->alt_ft < (t->e.apt != NULL ? t->e.apt->field_ft : 0.0) + 100.0);
}

void air_see(airtab *t, size_t row, int close)
{
    const sbx_acdef *d;
    aed_update(&t->e);
    d = aed_aircraft(&t->e, row);
    if (d == NULL || !d->resolved || t->map.w <= 0.0f)
        return;
    if (close)
        sbc_look(t->c, d->pos, ground(t, d) ? 0.3 : 4.0);
    else if (ground(t, d)) /* one far out would take the airport away: an arrow says where it is */
        sbc_reveal(t->c, d->pos, 50.0f);
}

/* ---- what is drawn on it --------------------------------------------------------------------------- */

static void aircraft(airtab *t, const sbx_acdef *d, struct nk_color col, int layer)
{
    const sbx_type *y = sbx_type_like(d->type, d->engine, 'L');
    double mv = t->e.apt != NULL ? t->e.apt->magvar : 0.0;
    /* magnetic = true + variation (west is positive) */
    sbc_aircraft(t->c, layer, sbc_xy(t->c, d->pos), sbc_dir(t->c, d->pos, sbx_norm360(d->heading - mv)), y != NULL ? (char)(y->engine | 32) : 'j',
                 y != NULL ? y->length_ft : 100.0, 15.0f, col, nk_rgba(10, 14, 20, 220));
}

static void finals(airtab *t)
{
    const sbx_apt *a = t->e.apt;
    size_t i;
    int end, nm;
    for (i = 0; a != NULL && i < a->ns; i++)
        for (end = 0; end < 2; end++) {
            sbx_runway r;
            sbv_xy l[2];
            const char *name = end ? a->s[i].name2 : a->s[i].name;
            int on;
            if (a->s[i].kind != SBX_RUNWAY || sbx_apt_runway(a, name, &r) != 0)
                continue;
            on = t->e.spot.at == SBX_AT_FINAL && strcmp(t->e.spot.name, name) == 0;
            l[0] = sbc_xy(t->c, r.threshold);
            l[1] = sbc_xy(t->c, sbx_offset(r.threshold, sbx_norm360(r.course + 180.0), 20.0));
            sbc_line(t->c, SBC_LINES, l, 2, on ? 2.0f : 1.0f, 7.0f, on ? GW_ACCENT : faded(GW_DIM, 120));
            for (nm = 5; nm <= 20; nm += 5)
                sbc_symbol(t->c, SBC_LINES, sbc_xy(t->c, sbx_offset(r.threshold, sbx_norm360(r.course + 180.0), nm)), SBC_DOT, on ? 3.0f : 2.0f, 1.0f,
                           on ? GW_ACCENT : GW_DIM);
        }
}

static void draw(airtab *t)
{
    int taken = 0;
    aed *e = &t->e;
    size_t i;
    int moving = e->drag == AED_D_MOVE;
    sbx_pt h;
    aed_update(e);
    if (t->marked != e->rev || t->marked_gen != e->apt_gen) { /* which stands are taken */
        t->marked = e->rev;
        t->marked_gen = e->apt_gen;
        sbc_mark_none(t->c);
        for (i = 0; i < e->nview && e->apt != NULL; i++) {
            const sbx_acdef *d = aed_aircraft(e, i);
            int s = d != NULL && d->at == SBX_AT_PARKING ? sbx_apt_find(e->apt, SBX_PARKING, d->at_name, NULL) : -1;
            if (s >= 0)
                sbc_mark(t->c, s, SBC_MARK_TAKEN);
        }
    }
    if (moving)
        finals(t);
    if (t->panel == AIR_MANY && t->have_made)
        for (i = 0; i < t->made.n; i++)
            if (t->made.e[i].is_ac && t->made.e[i].ac.resolved)
                aircraft(t, &t->made.e[i].ac, faded(GW_OK, 150), SBC_UNDER);
    for (i = 0; i < e->nview; i++) {
        const sbx_acdef *d = aed_aircraft(e, i);
        int cur = i == e->cur && !t->at_new, on = d != NULL && (cur || aed_marked(e, i)), dragged = moving && air_id(t, i) == e->grab;
        sbc_tag_def g;
        char place[120], two[160];
        long who;
        if (d == NULL || !d->resolved)
            continue;
        aircraft(t, d, on ? GW_ACCENT : d->delay_s ? GW_DIM : GW_TEXT, on ? SBC_TOP : SBC_OVER);
        if (cur)
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, d->pos), SBC_RING, 14.0f, 1.5f, GW_ACCENT);
        memset(&g, 0, sizeof g);
        g.key = (uint64_t)air_id(t, i) + 1000u;
        g.prio = cur ? 98 : on ? 90 : t->over == (int)i ? 85 : d->delay_s ? 45 : 60;
        g.must = cur || t->over == (int)i;
        g.at = sbc_xy(t->c, d->pos);
        g.gap = 14.0f;
        g.line[0] = d->callsign;
        g.col[0] = on ? GW_TEXT : d->delay_s ? GW_DIM : GW_TEXT;
        g.col[1] = GW_DIM;
        g.leader = 1;
        if (cur || t->over == (int)i || dragged) {
            aed_put_place(d, place, sizeof place);
            if (dragged && e->spot.at == SBX_AT_PARKING && (who = aed_on_stand(e, e->spot.name, (long)i)) >= 0) {
                (void)text_snprintf(two, sizeof two, T(gui_scenario_suggest_taken), aed_aircraft(e, (size_t)who)->callsign);
                taken = 1;
                g.line[2] = two;
                g.col[2] = GW_WARN;
            } else if (d->delay_s && !dragged) {
                aed_put_time(d->delay_s, two, sizeof two);
                g.line[2] = two;
                g.col[2] = GW_DIM;
            }
            g.line[1] = place;
            g.back = GW_CARD;
            g.edge = cur ? GW_ACCENT : GW_LINE;
        }
        sbc_tag(t->c, &g);
    }
    if (moving && e->spot.at == SBX_AT_PARKING)
        sbc_symbol(t->c, SBC_TOP, sbc_xy(t->c, e->spot.pos), SBC_RING, 18.0f, 2.0f, taken ? GW_WARN : GW_OK);
    if (!moving && !t->at_new && e->nmark < 2 && aed_handle(e, feet(t, GRAB), &h)) { /* it is turned with this */
        const sbx_acdef *d = aed_current(e);
        sbv_xy l[2];
        l[0] = sbc_xy(t->c, d->pos);
        l[1] = sbc_xy(t->c, h);
        sbc_line(t->c, SBC_OVER, l, 2, 1.5f, 0.0f, GW_ACCENT);
        sbc_symbol(t->c, SBC_TOP, l[1], SBC_DOT, 5.0f, 1.0f, GW_ACCENT);
    }
}

static int seen(const airtab *t, sbx_pt p, double *x, double *y)
{
    const struct nk_rect m = t->map;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, p), x, y);
    return *x >= m.x && *x <= m.x + m.w && *y >= m.y && *y <= m.y + m.h;
}

/* Something is outside of what is seen: an arrow at the edge, that way. 1: clicked. `other`: not on that one. */
static int arrow(airtab *t, double x, double y, const char *z, struct nk_color c, struct nk_rect *other, const char *tip)
{
    edk *k = &t->k;
    struct nk_rect m = t->map, b;
    double cx = m.x + m.w / 2.0f, cy = m.y + m.h / 2.0f, dx = x - cx, dy = y - cy, f;
    float w = gw_text_w(k->f.f->small, z) + 38.0f, ax, ay;
    f = fmin(fabs(dx) > 1.0 ? (m.w / 2.0 - w / 2.0 - 8.0) / fabs(dx) : 1e9, fabs(dy) > 1.0 ? (m.h / 2.0 - 22.0) / fabs(dy) : 1e9);
    b = nk_rect((float)floor(cx + dx * f - w / 2.0), (float)floor(cy + dy * f - 13.0), w, 26.0f);
    if (b.x + b.w > m.x + m.w - 156.0f && b.y + b.h > m.y + m.h - 134.0f) /* not on the buttons */
        b.y = m.y + m.h - 134.0f - b.h;
    if (other->w > 0.0f && b.x < other->x + other->w && b.x + b.w > other->x && b.y < other->y + other->h && b.y + b.h > other->y)
        b.y = other->y - b.h - 4.0f > m.y + 8.0f ? other->y - b.h - 4.0f : other->y + other->h + 4.0f;
    *other = b;
    t->arrow[t->arrows++ & 1] = b;
    nk_fill_rect(k->cv, b, 6.0f, edk_over(k, b) ? GW_HOVER : GW_CARD);
    nk_stroke_rect(k->cv, b, 6.0f, 1.0f, c);
    edk_label(k, nk_rect(b.x + 28.0f, b.y, b.w - 32.0f, b.h), z, k->f.f->small, GW_TEXT, 0);
    ax = b.x + 14.0f;
    ay = b.y + 13.0f;
    f = sqrt(dx * dx + dy * dy);
    dx = f > 0.0 ? dx / f : 1.0;
    dy = f > 0.0 ? dy / f : 0.0;
    { /* a dart, so that nobody takes another corner for its point */
        float px = ax + (float)(dx * 8.0), py = ay + (float)(dy * 8.0), nx = ax - (float)(dx * 3.0), ny = ay - (float)(dy * 3.0);
        int side;
        for (side = -1; side <= 1; side += 2)
            nk_fill_triangle(k->cv, px, py, nx, ny, ax + (float)(-dx * 7.0 - side * dy * 6.0), ay + (float)(-dy * 7.0 + side * dx * 6.0), c);
    }
    edk_tip(k, b, tip);
    return edk_pressed(k, b);
}

/* The current one, and those of a preview, that are outside of what is seen. */
static void beyond(airtab *t)
{
    const sbx_acdef *d = t->at_new ? NULL : aed_current(&t->e);
    struct nk_rect at = nk_rect(0, 0, 0, 0);
    double x, y, sx = 0.0, sy = 0.0;
    char z[160], nm[24];
    gm_str s;
    size_t i, n = 0;
    sbx_pt c;
    t->arrows = 0;
    if (t->e.drag != AED_D_NONE)
        return;
    if (d != NULL && d->resolved && !seen(t, d->pos, &x, &y)) {
        if (t->e.apt != NULL && sbx_apt_centre(t->e.apt, &c) == 0) {
            gm_str_init(&s, nm, sizeof nm);
            gm_str_fixed(&s, sbx_dist_nm(c, d->pos), 0);
            (void)text_snprintf(z, sizeof z, T(gui_scenario_map_away), d->callsign, nm);
        } else
            gw_copy(z, sizeof z, d->callsign);
        if (arrow(t, x, y, z, GW_ACCENT, &at, T(gui_scenario_map_away_hint))) {
            t->fit = 2;
            t->k.again = 1;
        }
    }
    if (t->panel != AIR_MANY || !t->have_made)
        return;
    for (i = 0; i < t->made.n; i++)
        if (t->made.e[i].is_ac && t->made.e[i].ac.resolved && !seen(t, t->made.e[i].ac.pos, &x, &y)) {
            n++;
            sx += x;
            sy += y;
        }
    if (n == 0)
        return;
    (void)text_snprintf(z, sizeof z, TN(gui_scenario_map_beyond, n), (int)n);
    if (arrow(t, sx / (double)n, sy / (double)n, z, GW_OK, &at, T(gui_scenario_map_beyond_hint))) {
        const sbv_view *v = sbc_view(t->c);
        sbv_xy mid;
        if (!t->wide_view) {
            mid.x = v->cx;
            mid.y = v->cy;
            t->back_at = sbc_pt(t->c, mid);
            t->back_nm = (double)(v->w < v->h ? v->w : v->h) / v->ppf / SBV_FT_PER_NM;
            t->back_fit = t->fitted;
        }
        t->wide_view = 1;
        t->fit = 3;
        t->k.again = 1;
    }
}

/* The preview is gone: the map as it was, unless the user has moved it since. */
static void go_back(airtab *t)
{
    const sbv_view *v = sbc_view(t->c);
    if (t->wide_view != 2 || (t->panel == AIR_MANY && t->have_made))
        return;
    if (v->cx == t->out_view.cx && v->cy == t->out_view.cy && v->ppf == t->out_view.ppf) {
        sbc_look(t->c, t->back_at, t->back_nm);
        t->fit = t->back_fit;
        t->k.again = 1;
    }
    t->wide_view = 0;
}

static void new_here(airtab *t, const aed_spot *s, struct nk_rect at)
{
    char why[AED_WHY];
    if (aed_new_at(&t->e, s, why, sizeof why) != 0) {
        air_refuse(t, at, why);
        return;
    }
    t->at_new = 0;
    t->reveal = 1;
    t->panel = AIR_ONE;
}

/* ---- the mouse --------------------------------------------------------------------------------------- */

static void menu_on_map(airtab *t, const sbc_mouse *m)
{
    aed *e = &t->e;
    edk_item it[8];
    size_t n = 0;
    aed_spot s;
    static char here[200];
    char nm[24];
    gm_str g;
    long row = aed_hit(e, sbc_pt(t->c, m->at), feet(t, GRAB));
    t->menu_at = sbc_pt(t->c, m->at);
    t->menu_xy = nk_rect((float)m->at.x, (float)m->at.y, 1.0f, 1.0f);
    memset(it, 0, sizeof it);
    if (row >= 0) {
        if (!aed_marked(e, (size_t)row))
            air_go(t, (size_t)row, -1, 0);
        it[n].text = T(gui_scenario_map_details), it[n].note = "", it[n++].id = AM_EDIT;
        it[n].text = T(gui_scenario_map_duplicate), it[n].note = T(gui_scenario_key_duplicate), it[n++].id = AM_DUPLICATE;
        it[n].text = T(gui_scenario_map_close_up), it[n++].id = AM_CENTRE;
        it[n].text = T(gui_scenario_map_delete), it[n].note = T(gui_scenario_key_delete), it[n].flags = EDK_LINE | EDK_RISK, it[n++].id = AM_DELETE;
    } else {
        s = aed_spot_at(e, t->menu_at, feet(t, GRAB), 0);
        if (s.at == SBX_AT_PARKING)
            (void)text_snprintf(here, sizeof here, T(gui_scenario_map_new_on_stand), s.name);
        else if (s.at == SBX_AT_FINAL) {
            gm_str_init(&g, nm, sizeof nm);
            gm_str_fixed(&g, s.nm, 1);
            (void)text_snprintf(here, sizeof here, T(gui_scenario_map_new_on_final), s.name, nm);
        } else
            gw_copy(here, sizeof here, T(gui_scenario_map_new_here));
        it[n].text = here, it[n].note = "", it[n++].id = AM_NEW_HERE;
        if (air_chosen(t) == 1u)
            it[n].text = T(gui_scenario_map_put_here), it[n].note = aed_current(e) != NULL ? aed_current(e)->callsign : "", it[n++].id = AM_PASTE;
    }
    edk_menu(&t->k, AO_MAP, nk_rect(m->x, m->y, 1.0f, 1.0f), it, n, 0.0f);
}

static void pointer(airtab *t)
{
    aed *e = &t->e;
    sbc_mouse m = sbc_mouse_of(t->c);
    sbx_pt at = sbc_pt(t->c, m.at);
    double tol = feet(t, GRAB);
    t->over = -1;
    if (m.press) {
        size_t cur = e->cur;
        int r;
        long hit = aed_hit(e, at, tol);
        if (t->at_new && hit < 0)
            e->cur = e->nview; /* the empty row has no handle to be caught */
        r = aed_press(e, at, tol, m.shift || m.ctrl);
        if (t->at_new && hit < 0)
            e->cur = cur;
        if (r != AED_D_PAN) {
            sbc_grab(t->c);
            t->at_new = 0;
            t->reveal = 1;
        } else if (hit >= 0) { /* chosen with Shift */
            sbc_grab(t->c);
            t->at_new = 0;
        }
    } else if (m.drag && m.moved) {
        (void)aed_drag(e, at, tol, m.ctrl);
        t->k.again = 1; /* the panel was drawn before */
    } else if (m.drop) {
        (void)aed_drag(e, at, tol, m.ctrl);
        aed_release(e);
        t->reveal = 1;
    } else if (m.click) {
        aed_release(e);
        if (m.twice) {
            aed_spot s = aed_spot_at(e, at, tol, m.ctrl);
            if (aed_hit(e, at, tol) >= 0) {
                t->panel = AIR_ONE;
                edk_focus(&t->k, AF_ONE + AED_C_CALLSIGN);
            } else if (e->apt != NULL)
                new_here(t, &s, nk_rect((float)m.at.x, (float)m.at.y, 1.0f, 1.0f));
        } else if (aed_hit(e, at, tol) >= 0) {
            t->back_col = -1;
            if (t->panel != AIR_MANY && t->panel != AIR_PROBLEMS)
                t->panel = AIR_ONE;
        } else if (!m.shift)
            aed_mark_none(e);
    } else if (e->drag != AED_D_NONE && !t->k.ctx->input.mouse.buttons[NK_BUTTON_LEFT].down)
        aed_release(e); /* a dialog came over it */
    if (m.menu)
        menu_on_map(t, &m);
    if (m.over && e->drag == AED_D_NONE)
        t->over = (int)aed_hit(e, at, tol);
}

/* ---- the card in the middle while there is no airport --------------------------------------------------- */

static void no_airport(airtab *t, struct nk_rect r)
{
    edk *k = &t->k;
    float w = r.w - 40.0f < 440.0f ? r.w - 40.0f : 440.0f;
    struct nk_rect b = nk_rect((float)(int)(r.x + (r.w - w) / 2.0f), (float)(int)(r.y + (r.h - 128.0f) / 2.0f), w, 128.0f), q;
    char z[300], code[8];
    gw_copy(code, sizeof code, t->e.head.airport);
    if (code[0] == '\0')
        usual(t, code);
    nk_fill_rect(k->cv, b, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, b, 8.0f, 1.0f, GW_LINE);
    if (code[0])
        (void)text_snprintf(z, sizeof z, t->want ? T(gui_scenario_map_fetching) : T(gui_scenario_map_needed), code);
    else
        gw_copy(z, sizeof z, T(gui_scenario_map_which));
    edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, w - (t->want ? 58.0f : 32.0f), 22.0f), z, k->f.f->bold, GW_TEXT, 0);
    if (t->want)
        gw_spinner(k->cv, b.x + w - 24.0f, b.y + 21.0f, 6.5f, k->f.now, GW_ACCENT);
    (void)edk_wrap(k->cv, k->f.f->small, T(gui_scenario_map_needed_about),
                   b.x + 16.0f, b.y + 36.0f, w - 32.0f, 2, GW_DIM, 1);
    q = nk_rect(b.x + 16.0f, b.y + 84.0f, w - 32.0f, 28.0f);
    if (edk_drop_button(k, q, T(gui_scenario_map_choose), EDK_PRIMARY, t->want == 0, T(gui_scenario_map_choose_hint)))
        air_source_menu(t, q);
}

/* An .air has only coordinates, and what they are is known: a card on the map, so that nothing moves when it
 * goes. Not in the middle of a drag. */
static int offered(airtab *t)
{
    int left = t->offer && t->e.apt != NULL ? aed_unnamed(&t->e) : 0;
    if (t->offer && t->e.apt != NULL && t->e.drag == AED_D_NONE && left == 0)
        t->offer = 0;
    return left > 0;
}

static void offer(airtab *t, struct nk_rect r)
{
    edk *k = &t->k;
    char z[240];
    int n = aed_unnamed(&t->e);
    const float bw = edk_fit(k, T(gui_scenario_map_not_now), 0, edk_fit(k, T(gui_scenario_map_name_stands), 0, 142.0f));
    (void)text_snprintf(z, sizeof z, TN(gui_scenario_map_unnamed, n), n);
    nk_fill_rect(k->cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 8.0f, 1.0f, GW_LINE);
    edk_label(k, nk_rect(r.x + GW_EDGE, r.y, r.w - 3.0f * GW_EDGE - 2.0f * (bw + EDK_GAP), r.h), z, k->f.f->ui, GW_TEXT, 0);
    if (edk_button(k, nk_rect(r.x + r.w - 2.0f * (bw + EDK_GAP), r.y + 6.0f, bw, 28.0f), T(gui_scenario_map_name_stands), EDK_PRIMARY, 1,
                   T(gui_scenario_map_name_stands_hint)))
        air_name_places(t);
    if (edk_button(k, nk_rect(r.x + r.w - bw - EDK_GAP, r.y + 6.0f, bw, 28.0f), T(gui_scenario_map_not_now), EDK_PLAIN, 1, T(gui_scenario_map_not_now_hint)))
        t->offer = 0;
}

/* ---- the map -------------------------------------------------------------------------------------------------- */

void air_map(airtab *t, struct nk_rect r)
{
    static const struct {
        text_ref z;
        unsigned bit;
    } S[] = {{TR(gui_scenario_map_pavement), SBC_SHOW_PAVEMENT}, {TR(gui_scenario_map_runways), SBC_SHOW_RUNWAYS}, {TR(gui_scenario_map_taxiways), SBC_SHOW_TAXIWAYS},
             {TR(gui_scenario_map_stands), SBC_SHOW_STANDS}, {TR(gui_scenario_map_hold_points), SBC_SHOW_HOLDS}, {TR(gui_scenario_map_names), SBC_SHOW_NAMES}, {TR(gui_scenario_map_coast), SBC_SHOW_COAST}};
    const struct {
        const char *z, *tip;
    } Z[4] = {{"+", T(gui_scenario_map_closer)}, {"-", T(gui_scenario_map_farther)},
              {T(gui_scenario_map_field), T(gui_scenario_map_field_hint)}, {T(gui_scenario_map_all), T(gui_scenario_map_all_hint)}};
    edk *k = &t->k;
    const float zw = edk_fit(k, Z[3].z, 0, edk_fit(k, Z[2].z, 0, 58.0f)), sw = edk_fit(k, T(gui_scenario_map_show), 1, 78.0f);
    struct nk_rect zr = nk_rect(r.x + r.w - GW_EDGE - zw - 4.0f, r.y + r.h - GW_EDGE - 118.0f, zw + 4.0f, 118.0f),
                   sr = nk_rect(zr.x - EDK_GAP - sw, r.y + r.h - GW_EDGE - 28.0f, sw, 28.0f);
    float ow = r.w - 2.0f * GW_EDGE < 540.0f ? r.w - 2.0f * GW_EDGE : 540.0f;
    struct nk_rect or = nk_rect((float)(int)(r.x + (r.w - ow) / 2.0f), r.y + GW_EDGE, ow, 40.0f);
    int has = offered(t), i, live = k->f.live && !k->mute.used && k->hold == 0;
    const sbv_view *v = sbc_view(t->c);
    if (r.h < 40.0f)
        return;
    if (t->fitted && (v->cx != t->fit_view.cx || v->cy != t->fit_view.cy || v->ppf != t->fit_view.ppf))
        t->fitted = 0; /* the user moved it */
    if (t->fitted && (r.w != t->map.w || r.h != t->map.h))
        t->fit = t->fitted; /* all of it stays in view when the window changes */
    t->map = r;
    if (t->shown != t->e.apt_gen) {
        t->shown = t->e.apt_gen;
        (void)sbc_airport(t->c, t->e.apt);
        t->marked = 0;
    }
    sbc_show(t->c, t->show);
    sbc_block(t->c, zr);
    sbc_block(t->c, sr);
    if (has)
        sbc_block(t->c, or);
    for (i = 0; i < t->arrows && i < 2; i++)
        sbc_block(t->c, t->arrow[i]);
    sbc_begin(t->c, k->ctx, r, k->f.f, k->f.scale, k->f.now, live);
    if (t->fit) {
        aed_update(&t->e);
        fit(t, t->fit);
        t->fitted = t->fit;
        t->fit = 0;
        t->fit_view = *sbc_view(t->c);
        if (t->fitted == 3) { /* only as long as the preview is there */
            t->fitted = 0;
            t->wide_view = 2;
            t->out_view = t->fit_view;
        }
    }
    go_back(t);
    pointer(t);
    draw(t);
    sbc_end(t->c);
    beyond(t);
    if (has && offered(t)) /* the last one can just have got its name */
        offer(t, or);
    nk_fill_rect(k->cv, zr, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, zr, 8.0f, 1.0f, GW_LINE);
    for (i = 0; i < 4; i++)
        if (edk_button(k, nk_rect(zr.x + 2.0f, zr.y + 2.0f + 28.5f * (float)i, zw, 28.5f), Z[i].z, EDK_QUIET, 1, Z[i].tip)) {
            if (i < 2)
                sbc_step(t->c, i == 0 ? 1 : -1);
            else
                t->fit = i - 1;
            k->again = 1;
        }
    if (edk_drop_button(k, sr, T(gui_scenario_map_show), EDK_PLAIN, 1, T(gui_scenario_map_show_hint))) {
        edk_item it[7];
        memset(it, 0, sizeof it);
        for (i = 0; i < 7; i++) {
            it[i].text = text_get(text_lang_now, S[i].z);
            it[i].id = i + 1;
            it[i].flags = t->show & S[i].bit ? EDK_MARK : 0;
        }
        edk_menu(k, AO_SHOW, sr, it, 7, 130.0f);
    }
    i = edk_picked(k, AO_SHOW);
    if (i > 0)
        t->show ^= S[i - 1].bit;
    if (t->e.apt == NULL)
        no_airport(t, r);
    i = edk_picked(k, AO_MAP);
    if (i == AM_NEW_HERE) {
        aed_spot s = aed_spot_at(&t->e, t->menu_at, feet(t, GRAB), 0);
        new_here(t, &s, t->menu_xy);
    } else if (i == AM_PASTE) {
        char why[AED_WHY];
        aed_spot s = aed_spot_at(&t->e, t->menu_at, feet(t, GRAB), 0);
        int no;
        gw_copy(why, sizeof why, T(gui_scenario_no_one_place));
        aed_seal(&t->e);
        if (s.at == SBX_AT_PARKING)
            no = aed_place_stand(&t->e, s.name, why, sizeof why);
        else if (s.at == SBX_AT_FINAL)
            no = aed_place_final(&t->e, s.name, s.nm, 0.0, why, sizeof why);
        else
            no = aed_place_at(&t->e, t->menu_at);
        if (no != 0)
            air_refuse(t, t->menu_xy, why);
        aed_seal(&t->e);
    } else if (i > 0) {
        if (i == AM_EDIT) {
            t->panel = AIR_ONE;
            edk_focus(k, AF_ONE + AED_C_CALLSIGN);
        } else
            air_do(t, i, nk_rect(r.x + r.w / 2.0f, r.y + 40.0f, 1.0f, 1.0f));
    }
}
