/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airports (ui_sbxaptxp.h): at the left the file and the search, at
 * the right the airport as it would be, what was left out of it, and what to
 * take. Everything has its place from the start; reading goes on beside it. */
#include "gui/ui_sbxaptxp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "gui/filebox.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "text/gui.h"

#define SIDE 330.0f
#define STRIP 196.0f     /* below the map: what to take, notes, buttons */
#define FACTS 68.0f      /* above it: what it is */
#define ROW 40.0f
#define FOUND 300        /* airports in the list */
#define FILES 8          /* of an X-Plane on this computer */
#define SLOW_S 0.3       /* reading that takes longer is mentioned */
#define CONF "xplane.apt"

enum { O_XP_FILE = 41, O_XP_BAR };

struct sxp {
    sbw *w;
    edk *k;
    xpd *d;
    sbc *c;
    char files[FILES][FL_PATH];
    int nfiles;
    char find[64], searched[64];
    const aptdat_entry *hit[FOUND];
    size_t nhit;
    int fresh;            /* search again: another file, or a new list */
    const aptdat_entry *sel;
    float top, notes;
    int reveal;
    aptdat_options how;
    unsigned drawn;       /* the result the map has */
    double asked_at;
    int want;             /* SXP_USE or SXP_BEHIND was clicked while it was being read */
};

sxp *sxp_new(sbw *w, edk *k)
{
    sxp *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    x->w = w;
    x->k = k;
    x->d = xpd_new(sbw_dir(w));
    x->c = sbc_new();
    if (x->d == NULL || x->c == NULL) {
        sxp_free(x);
        return NULL;
    }
    aptdat_options_init(&x->how);
    return x;
}

void sxp_free(sxp *x)
{
    if (x == NULL)
        return;
    xpd_free(x->d);
    sbc_free(x->c);
    free(x);
}

const xpd_result *sxp_made(const sxp *x) { return xpd_busy(x->d) ? NULL : xpd_made(x->d); }
xpd *sxp_data(sxp *x) { return x->d; }
const sbc *sxp_map(const sxp *x) { return x->c; }

static void pick(sxp *x, const aptdat_entry *e)
{
    x->sel = e;
    x->want = SXP_STAY;
    x->asked_at = x->k->f.now;
    if (e != NULL)
        xpd_pick(x->d, e, &x->how);
}

/* ---- the file --------------------------------------------------------------------------------- */

static void found(void *ud, const char *path)
{
    sxp *x = ud;
    if (x->nfiles < FILES)
        gw_copy(x->files[x->nfiles++], FL_PATH, path);
}

static void use_file(sxp *x, const char *path)
{
    x->sel = NULL;
    x->nhit = 0;
    x->want = SXP_STAY;
    x->fresh = 1;
    x->top = 0.0f;
    xpd_open(x->d, path);
}

void sxp_show(sxp *x)
{
    const char *last = sbw_conf(x->w, CONF);
    if (xpd_state(x->d) == XPD_READY && x->sel != NULL && xpd_made(x->d) == NULL)
        pick(x, x->sel); /* it was taken the last time */
    if (xpd_state(x->d) == XPD_LISTING || xpd_state(x->d) == XPD_READY)
        return;
    x->nfiles = 0;
    xpd_find(found, x);
    if (last[0] && plat_exists(last, NULL))
        use_file(x, last);
    else if (x->nfiles > 0)
        use_file(x, x->files[0]);
}

static void chosen(void *ud, const char *path)
{
    if (path != NULL)
        use_file(ud, path);
}

static void choose_file(sxp *x)
{
    filebox_ask a;
    memset(&a, 0, sizeof a);
    a.title = T(gui_xplane_file_dialog_title);
    a.what = T(gui_xplane_file_dialog_files);
    a.exts = ".dat";
    a.done = chosen;
    a.ud = x;
    sbw_file(x->w, &a);
}

static void file_menu(sxp *x, struct nk_rect at)
{
    edk_item it[FILES + 1];
    int i;
    memset(it, 0, sizeof it);
    for (i = 0; i < x->nfiles; i++) {
        it[i].text = x->files[i];
        it[i].id = i + 1;
        it[i].flags = strcmp(x->files[i], xpd_path(x->d)) == 0 ? EDK_MARK : 0;
    }
    it[i].text = T(gui_xplane_file_another);
    it[i].id = FILES + 1;
    it[i].flags = i > 0 ? EDK_LINE : 0;
    edk_menu(x->k, O_XP_FILE, at, it, (size_t)i + 1u, 300.0f);
}

/* ---- what is chosen --------------------------------------------------------------------------- */

static void search(sxp *x, const char *text)
{
    const aptdat_index *all = xpd_index(x->d);
    size_t i;
    if (!x->fresh && strcmp(text, x->searched) == 0)
        return;
    x->fresh = 0;
    gw_copy(x->searched, sizeof x->searched, text);
    x->top = 0.0f;
    if (text[0])
        x->nhit = aptdat_index_search(all, text, x->hit, FOUND);
    else { /* a file of a few airports shows them at once */
        x->nhit = aptdat_index_count(all) <= FOUND ? aptdat_index_count(all) : 0;
        for (i = 0; i < x->nhit; i++)
            x->hit[i] = aptdat_index_at(all, i);
    }
    if (x->nhit > 0 && x->hit[0] != x->sel)
        pick(x, x->hit[0]);
    else if (x->nhit == 0)
        x->sel = NULL;
}

void sxp_find(sxp *x, const char *text) { gw_copy(x->find, sizeof x->find, text); }

static void step(sxp *x, int by)
{
    size_t i;
    for (i = 0; i < x->nhit && x->hit[i] != x->sel; i++)
        ;
    if (i >= x->nhit || (by < 0 && i == 0) || (by > 0 && i + 1u >= x->nhit))
        return;
    pick(x, x->hit[by < 0 ? i - 1u : i + 1u]);
    x->reveal = 1;
}

/* ---- the left side ------------------------------------------------------------------------------ */

/* "2 runways", "1 stand": parts of several lines, each in a buffer of its own. */
#define PART 120
static void runways(size_t n, char out[PART]) { (void)text_snprintf(out, PART, TN(gui_xplane_facts_runways, n), (int)n); }
static void stands(size_t n, char out[PART]) { (void)text_snprintf(out, PART, TN(gui_xplane_facts_stands, n), (int)n); }

static void results(sxp *x, struct nk_rect r)
{
    edk *k = x->k;
    struct nk_rect clip = k->cv->clip;
    float all = ROW * (float)x->nhit;
    size_t i;
    char z[400], rw[PART], st[PART];
    if (x->nhit == 0) {
        int n = (int)aptdat_index_count(xpd_index(x->d));
        if (x->searched[0])
            gw_copy(z, sizeof z, T(gui_xplane_file_none_found));
        else
            (void)text_snprintf(z, sizeof z, TN(gui_xplane_file_count, n), n);
        (void)edk_wrap(k->cv, k->f.f->ui, z, r.x + GW_EDGE, r.y + 6.0f, r.w - 2.0f * GW_EDGE, 3, GW_DIM, 1);
        return;
    }
    if (edk_over(k, r)) {
        x->top -= k->ctx->input.mouse.scroll_delta.y * 48.0f;
        k->ctx->input.mouse.scroll_delta.y = 0.0f;
    }
    for (i = 0; x->reveal && i < x->nhit; i++)
        if (x->hit[i] == x->sel) {
            float at = ROW * (float)i;
            x->top = at < x->top ? at : at + ROW > x->top + r.h ? at + ROW - r.h : x->top;
        }
    x->reveal = 0;
    x->top = x->top > all - r.h ? all - r.h : x->top;
    x->top = x->top < 0.0f ? 0.0f : x->top;
    nk_push_scissor(k->cv, r);
    for (i = (size_t)(x->top / ROW); i < x->nhit; i++) {
        const aptdat_entry *e = x->hit[i];
        struct nk_rect b = nk_rect(r.x + GW_EDGE, r.y + ROW * (float)i - x->top, r.w - 2.0f * GW_EDGE, ROW - 2.0f);
        const char *code = e->icao[0] ? e->icao : e->id;
        float w = gw_text_w(k->f.f->bold, code);
        if (b.y > r.y + r.h)
            break;
        if (e == x->sel || edk_over(k, b))
            nk_fill_rect(k->cv, b, 4.0f, e == x->sel ? GW_ACCENT_DIM : GW_HOVER);
        edk_label(k, nk_rect(b.x + 8.0f, b.y + 1.0f, w + 2.0f, 20.0f), code, k->f.f->bold, GW_TEXT, 0);
        edk_label(k, nk_rect(b.x + 18.0f + w, b.y + 1.0f, b.w - w - 26.0f, 20.0f), e->name, k->f.f->ui, GW_TEXT, 0);
        runways(e->runways, rw);
        stands(e->ramps, st);
        (void)text_snprintf(z, sizeof z,
                            e->kind == 17   ? T(gui_xplane_facts_row_heliport)
                            : e->kind == 16 ? T(gui_xplane_facts_row_seaplane)
                                            : T(gui_xplane_facts_row),
                            rw, st, e->taxi_edges > 0 ? T(gui_xplane_facts_taxi_routes) : T(gui_xplane_facts_no_taxi_routes));
        edk_label(k, nk_rect(b.x + 8.0f, b.y + 19.0f, b.w - 16.0f, 17.0f), z, k->f.f->small, GW_DIM, 0);
        if (edk_pressed(k, b) && e != x->sel)
            pick(x, e);
    }
    edk_scroll(k, O_XP_BAR, nk_rect(r.x + r.w - 10.0f, r.y, 9.0f, r.h), 0, all, r.h, &x->top);
    nk_push_scissor(k->cv, clip);
}

static void listing(sxp *x, struct nk_rect r)
{
    edk *k = x->k;
    struct nk_rect b = nk_rect(r.x + GW_EDGE, r.y + 32.0f, r.w - 2.0f * GW_EDGE, 8.0f);
    char z[160];
    int part = xpd_percent(x->d);
    (void)text_snprintf(z, sizeof z, T(gui_xplane_file_listing), part);
    edk_label(k, nk_rect(b.x, r.y + 6.0f, b.w, 20.0f), z, k->f.f->ui, GW_TEXT, 0);
    nk_fill_rect(k->cv, b, 4.0f, GW_FIELD);
    if (part > 0)
        nk_fill_rect(k->cv, nk_rect(b.x, b.y, b.w * (float)part / 100.0f, b.h), 4.0f, GW_ACCENT);
    (void)edk_wrap(k->cv, k->f.f->small, T(gui_xplane_file_listing_text), b.x, b.y + 16.0f, b.w, 2, GW_DIM, 1);
    if (edk_button(k, nk_rect(b.x, b.y + 58.0f, b.w, 28.0f), T(gui_xplane_file_stop), EDK_PLAIN, 1, T(gui_xplane_file_stop_tip)))
        xpd_stop(x->d);
}

static void side(sxp *x, struct nk_rect r)
{
    edk *k = x->k;
    const char *path = xpd_path(x->d), *typed;
    struct nk_rect b = nk_rect(r.x + r.w - GW_EDGE - 80.0f, r.y + 50.0f, 80.0f, 28.0f), list = nk_rect(r.x, r.y + 130.0f, r.w, r.h - 130.0f - 84.0f);
    int state = xpd_state(x->d), i;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x + r.w - 0.5f, r.y, r.x + r.w - 0.5f, r.y + r.h, 1.0f, GW_LINE);
    gw_text(k->cv, r.x + GW_EDGE, r.y + 14.0f, T(gui_xplane_file_title), k->f.f->title, GW_TEXT);
    edk_label(k, nk_rect(r.x + GW_EDGE, b.y, b.x - r.x - GW_EDGE - EDK_GAP, 28.0f), path[0] ? path : T(gui_xplane_file_none), k->f.f->small, GW_DIM, 0);
    if (path[0])
        edk_tip(k, nk_rect(r.x + GW_EDGE, b.y, b.x - r.x - GW_EDGE - EDK_GAP, 28.0f), path);
    if (edk_drop_button(k, b, T(gui_xplane_file_file), EDK_PLAIN, 1, T(gui_xplane_file_file_tip)))
        file_menu(x, b);
    i = edk_picked(k, O_XP_FILE);
    if (i == FILES + 1)
        choose_file(x);
    else if (i > 0 && i <= x->nfiles)
        use_file(x, x->files[i - 1]);
    k->about = 0;
    if (state == XPD_READY && (edk_typing(k, F_XP_FIND) != NULL || !k->ed)) {
        if (edk_key(k, NK_KEY_UP))
            step(x, -1);
        if (edk_key(k, NK_KEY_DOWN))
            step(x, 1);
    }
    (void)edk_field(k, F_XP_FIND, nk_rect(r.x + GW_EDGE, r.y + 90.0f, r.w - 2.0f * GW_EDGE, 28.0f), x->find, T(gui_xplane_file_find), 0);
    typed = edk_typing(k, F_XP_FIND);
    if (typed != NULL)
        gw_copy(x->find, sizeof x->find, typed);
    state = xpd_state(x->d);
    if (state == XPD_READY) {
        search(x, x->find);
        results(x, list);
    } else if (state == XPD_LISTING)
        listing(x, list);
    else if (state == XPD_FAILED) {
        (void)edk_wrap(k->cv, k->f.f->ui, xpd_why(x->d), list.x + GW_EDGE, list.y + 6.0f, list.w - 2.0f * GW_EDGE, 4, GW_ERR, 1);
        if (edk_button(k, nk_rect(list.x + GW_EDGE, list.y + 84.0f, list.w - 2.0f * GW_EDGE, 28.0f), T(gui_xplane_file_again), EDK_PLAIN, 1, T(gui_xplane_file_again_tip)))
            use_file(x, path);
    }
    nk_stroke_line(k->cv, r.x + GW_EDGE, r.y + r.h - 80.0f, r.x + r.w - GW_EDGE, r.y + r.h - 80.0f, 1.0f, GW_LINE);
    (void)edk_wrap(k->cv, k->f.f->small, T(gui_xplane_file_licence),
                   r.x + GW_EDGE, r.y + r.h - 72.0f, r.w - 2.0f * GW_EDGE, 4, GW_DIM, 1);
}

/* ---- the right side ------------------------------------------------------------------------------- */

static void ask_for_file(sxp *x, struct nk_rect r)
{
    const char *first = T(gui_xplane_choose_first);
    edk *k = x->k;
    float w = 460.0f, px = (float)(int)(r.x + (r.w - w) / 2.0f), y = r.y + 70.0f;
    if (xpd_state(x->d) == XPD_NONE) {
        gw_text(k->cv, px, y, xpd_path(x->d)[0] ? T(gui_xplane_choose_which) : T(gui_xplane_choose_not_found), k->f.f->title, GW_TEXT);
        y += 34.0f;
        y += edk_wrap(k->cv, k->f.f->ui, T(gui_xplane_choose_text), px, y, w, 5, GW_DIM, 1);
        if (edk_button(k, nk_rect(px, y + 14.0f, 150.0f, 30.0f), T(gui_xplane_choose_choose), EDK_PRIMARY, 1, T(gui_xplane_choose_choose_tip)))
            choose_file(x);
    } else if (xpd_state(x->d) == XPD_READY)
        edk_label(k, nk_rect((float)(int)(r.x + (r.w - gw_text_w(k->f.f->ui, first)) / 2.0f), r.y + r.h / 2.0f - 12.0f, r.w, 24.0f), first,
                  k->f.f->ui, GW_DIM, 0);
}

static void options(sxp *x, struct nk_rect r)
{
    static const struct {
        text_ref z, tip;
        size_t at;
    } O[] = {{TR(gui_xplane_take_gates), TR(gui_xplane_take_gates_tip), offsetof(aptdat_options, gates)},
             {TR(gui_xplane_take_hangars), TR(gui_xplane_take_hangars_tip), offsetof(aptdat_options, hangars)},
             {TR(gui_xplane_take_other), TR(gui_xplane_take_other_tip), offsetof(aptdat_options, ga_parking)},
             {TR(gui_xplane_take_holds), TR(gui_xplane_take_holds_tip), offsetof(aptdat_options, hold_points)},
             {TR(gui_xplane_take_pavement), TR(gui_xplane_take_pavement_tip), offsetof(aptdat_options, pavement)},
             {TR(gui_xplane_take_nameless), TR(gui_xplane_take_nameless_tip), offsetof(aptdat_options, name_unnamed)}};
    const char *const D[] = {T(gui_xplane_take_points_all), T(gui_xplane_take_points_usual), T(gui_xplane_take_points_few)};
    static const double FT[] = {0.0, 3.0, 10.0};
    edk *k = x->k;
    int i, changed = 0, now = x->how.simplify_ft < 1.0 ? 0 : x->how.simplify_ft < 5.0 ? 1 : 2;
    edk_label(k, nk_rect(r.x, r.y, r.w, 22.0f), T(gui_xplane_take_head), k->f.f->bold, GW_TEXT, 0);
    for (i = 0; i < 6; i++) {
        int *on = (int *)(void *)((char *)&x->how + O[i].at);
        struct nk_rect b = nk_rect(r.x + (float)(i / 3) * (r.w / 2.0f), r.y + 24.0f + 26.0f * (float)(i % 3), r.w / 2.0f - EDK_GAP, 24.0f);
        if (edk_check(k, b, text_get(text_lang_now, O[i].z), *on, text_get(text_lang_now, O[i].tip))) {
            *on = !*on;
            changed = 1;
        }
    }
    i = edk_choices(k, nk_rect(r.x, r.y + 108.0f, r.w, 28.0f), D, 3, now);
    edk_tip(k, nk_rect(r.x, r.y + 108.0f, r.w, 28.0f), T(gui_xplane_take_points_tip));
    if (i >= 0 && i != now) {
        x->how.simplify_ft = FT[i];
        changed = 1;
    }
    if (changed && x->sel != NULL)
        pick(x, x->sel);
}

static void facts(sxp *x, struct nk_rect r, const xpd_result *m, int slow)
{
    edk *k = x->k;
    const aptdat_entry *e = x->sel;
    char z[4 * PART + 80], rw[PART], st[PART], b[PART], c[PART];
    gm_str s;
    size_t i, n[4] = {0, 0, 0, 0};
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x, r.y + r.h - 0.5f, r.x + r.w, r.y + r.h - 0.5f, 1.0f, GW_LINE);
    r.x += 4.0f;
    r.w -= 4.0f + 76.0f; /* "Back" */
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, e->icao[0] ? e->icao : e->id);
    gm_str_puts(&s, "  ");
    gm_str_puts(&s, e->name);
    edk_label(k, nk_rect(r.x + 12.0f, r.y + 6.0f, r.w - 24.0f, 22.0f), z, k->f.f->bold, GW_TEXT, 0);
    if (m == NULL || !m->ok) {
        (void)edk_wrap(k->cv, k->f.f->small, m != NULL ? m->why : slow ? T(gui_xplane_facts_reading) : "", r.x + 12.0f, r.y + 30.0f, r.w - 24.0f, 2, m != NULL ? GW_ERR : GW_DIM, 1);
        return;
    }
    for (i = 0; i < m->apt.ns; i++)
        n[m->apt.s[i].kind == SBX_RUNWAY ? 0 : m->apt.s[i].kind == SBX_TAXIWAY ? 1 : m->apt.s[i].kind == SBX_PARKING ? 2 : 3]++;
    runways(n[0], rw);
    stands(n[2], st);
    (void)text_snprintf(b, sizeof b, TN(gui_xplane_facts_taxiways, n[1]), (int)n[1]);
    (void)text_snprintf(c, sizeof c, TN(gui_xplane_facts_holds, n[3]), (int)n[3]);
    (void)text_snprintf(z, sizeof z, T(gui_xplane_facts_made), rw, b, st, c);
    edk_label(k, nk_rect(r.x + 12.0f, r.y + 28.0f, r.w - 24.0f, 18.0f), z, k->f.f->small, GW_TEXT, 0);
    runways(m->raw.nrw, rw);
    stands(m->raw.nramp, st);
    (void)text_snprintf(b, sizeof b, TN(gui_xplane_facts_pieces, m->raw.nedge), (int)m->raw.nedge);
    (void)text_snprintf(c, sizeof c, TN(gui_xplane_facts_signs, m->raw.nsign), (int)m->raw.nsign);
    (void)text_snprintf(z, sizeof z, T(gui_xplane_facts_in_file), rw, b, st, c);
    edk_label(k, nk_rect(r.x + 12.0f, r.y + 45.0f, r.w - 24.0f, 18.0f), z, k->f.f->small, GW_DIM, 0);
}

static void what_changed(sxp *x, struct nk_rect r, const xpd_result *m)
{
    edk *k = x->k;
    size_t i, n = m != NULL && m->ok ? m->notes.n : 0;
    char z[160];
    if (n > 0)
        (void)text_snprintf(z, sizeof z, T(gui_xplane_take_notes_count), (int)n);
    else
        gw_copy(z, sizeof z, T(gui_xplane_take_notes));
    edk_label(k, nk_rect(r.x, r.y, r.w, 22.0f), z, k->f.f->bold, GW_TEXT, 0);
    r.y += 22.0f;
    r.h -= 22.0f;
    if (edk_panel(k, "xp-notes", r, &x->notes)) {
        if (n == 0)
            edk_words(k, m != NULL && m->ok ? T(gui_xplane_take_notes_none) : "", GW_DIM, 0);
        for (i = 0; i < n; i++)
            edk_words(k, m->notes.v[i].text, GW_DIM, 0);
        edk_panel_end(k);
    }
}

static int preview(sxp *x, struct nk_rect r, const char *not_behind)
{
    edk *k = x->k;
    struct nk_rect map = nk_rect(r.x, r.y + FACTS, r.w, r.h - FACTS - STRIP), card = nk_rect(r.x, r.y, r.w, FACTS),
                   strip = nk_rect(r.x, r.y + r.h - STRIP, r.w, STRIP), b, all = nk_rect(r.x + r.w - GW_EDGE - 44.0f, map.y + map.h - GW_EDGE - 33.0f, 44.0f, 33.0f);
    const xpd_result *m = xpd_made(x->d);
    int busy = xpd_busy(x->d), can = busy || (m != NULL && m->ok), raw = busy || (m != NULL && m->have_raw), out = SXP_STAY;
    float half = (float)(int)(r.w * 0.46f);
    if (m != NULL && m->gen != x->drawn) {
        x->drawn = m->gen;
        (void)sbc_airport(x->c, m->ok ? &m->apt : NULL);
        if (!m->ok && m->have_raw) {
            sbx_pt at;
            at.lat = (double)m->raw.info.lat;
            at.lon = (double)m->raw.info.lon;
            sbc_look(x->c, at, 1.0);
        }
    }
    if (m != NULL && strcmp(m->raw.info.id, x->sel->id) != 0 && (m->ok || busy))
        m = NULL; /* of another airport: what is said is about this one */
    nk_push_scissor(k->cv, map);
    sbc_block(x->c, all);
    sbc_begin(x->c, k->ctx, map, k->f.f, k->f.scale, k->f.now, k->f.live && !k->mute.used);
    if (m != NULL && !m->ok && m->have_raw)
        sxb_draw(&m->raw, 1, x->c, NULL, 1);
    sbc_end(x->c);
    nk_fill_rect(k->cv, all, 8.0f, GW_CARD);
    if (edk_button(k, all, T(gui_xplane_facts_all), EDK_QUIET, 1, T(gui_xplane_facts_all_tip)))
        sbc_fit_airport(x->c);
    nk_push_scissor(k->cv, r);
    facts(x, card, m, k->f.now - x->asked_at > SLOW_S);
    nk_fill_rect(k->cv, strip, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, strip.x, strip.y + 0.5f, strip.x + strip.w, strip.y + 0.5f, 1.0f, GW_LINE);
    options(x, nk_rect(strip.x + GW_EDGE, strip.y + 8.0f, half - 2.0f * GW_EDGE, STRIP - 60.0f));
    what_changed(x, nk_rect(strip.x + half + GW_EDGE, strip.y + 8.0f, strip.w - half - 2.0f * GW_EDGE, STRIP - 60.0f), m);
    b = nk_rect(strip.x + strip.w - GW_EDGE - 150.0f, strip.y + STRIP - 40.0f, 150.0f, 28.0f);
    if (edk_button(k, b, T(gui_xplane_take_use), EDK_PRIMARY, can, can ? T(gui_xplane_take_use_tip) : T(gui_xplane_take_use_why)))
        x->want = SXP_USE;
    b.x -= b.w + EDK_GAP;
    if (edk_button(k, b, T(gui_xplane_take_trace), EDK_PLAIN, not_behind == NULL && raw,
                   !raw ? T(gui_xplane_take_trace_why) : not_behind != NULL ? not_behind : T(gui_xplane_take_trace_tip)))
        x->want = SXP_BEHIND;
    if (x->want != SXP_STAY && !xpd_busy(x->d)) {
        m = xpd_made(x->d);
        if (m != NULL && (x->want == SXP_USE ? m->ok : m->have_raw))
            out = x->want;
        x->want = SXP_STAY;
    }
    return out;
}

int sxp_page(sxp *x, struct nk_rect r, const char *not_behind)
{
    edk *k = x->k;
    struct nk_rect clip = k->cv->clip, left = nk_rect(r.x, r.y, SIDE, r.h), right = nk_rect(r.x + SIDE, r.y, r.w - SIDE, r.h);
    int out = SXP_STAY;
    if (xpd_poll(x->d))
        k->again = 1;
    if (xpd_state(x->d) != XPD_READY) {
        x->sel = NULL; /* it is of a list that is gone */
        x->nhit = 0;
        x->fresh = 1;
        x->want = SXP_STAY;
    } else if (strcmp(sbw_conf(x->w, CONF), xpd_path(x->d)) != 0)
        sbw_conf_set(x->w, CONF, xpd_path(x->d));
    nk_push_scissor(k->cv, r);
    nk_fill_rect(k->cv, right, 0.0f, GW_BG);
    side(x, left);
    if (x->sel != NULL && xpd_state(x->d) == XPD_READY)
        out = preview(x, right, not_behind);
    else
        ask_for_file(x, right);
    nk_push_scissor(k->cv, r);
    if (edk_button(k, nk_rect(r.x + r.w - GW_EDGE - 66.0f, r.y + GW_EDGE, 66.0f, 28.0f), T(gui_xplane_back), EDK_PLAIN, 1, T(gui_xplane_back_tip)))
        out = SXP_BACK;
    nk_push_scissor(k->cv, clip);
    return out;
}

double sxp_next(const sxp *x, double now)
{
    return xpd_state(x->d) == XPD_LISTING || xpd_busy(x->d) ? now + 0.05 : -1.0;
}

/* ---- behind the airport ----------------------------------------------------------------------------- */

void sxb_set(sxb *b, aptdat_airport *a, int routes)
{
    if (b->there)
        aptdat_free(&b->a);
    memset(b, 0, sizeof *b);
    if (a != NULL) {
        b->a = *a;
        b->there = 1;
        b->routes = routes;
        memset(a, 0, sizeof *a);
    }
}

static void name_at(sbc *c, uint64_t key, int prio, sbv_xy at, const char *z, struct nk_color col)
{
    sbc_tag_def t;
    memset(&t, 0, sizeof t);
    t.key = key;
    t.prio = prio;
    t.at = at;
    t.gap = 7.0f;
    t.line[0] = z;
    t.col[0] = col;
    t.below = 1;
    sbc_tag(c, &t);
}

void sxb_draw(const aptdat_airport *a, int routes, sbc *c, const sbx_apt *d, int names)
{
    static const struct nk_color EDGE = {92, 104, 124, 255}, ROUTE = {126, 112, 168, 255}, SIGN = {196, 160, 74, 255}, RAMP = {122, 144, 172, 255};
    const sbv_view *v = sbc_view(c);
    double hw = (double)v->w / 2.0 / v->ppf, hh = (double)v->h / 2.0 / v->ppf; /* what is seen, on the plane */
    size_t i, j;
    sbv_xy *p = NULL;
    size_t cap = 0;
    for (i = 0; (d == NULL || d->nring == 0) && i < a->nring; i++) {
        const aptdat_ring *g = &a->ring[i];
        double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18;
        if (g->npt < 3u)
            continue;
        if (g->npt + 1u > cap) {
            void *q = realloc(p, (g->npt + 1u) * sizeof *p);
            if (q == NULL)
                break;
            p = q;
            cap = g->npt + 1u;
        }
        for (j = 0; j < g->npt; j++) {
            p[j] = sbc_xy(c, g->pt[j]);
            x0 = p[j].x < x0 ? p[j].x : x0;
            x1 = p[j].x > x1 ? p[j].x : x1;
            y0 = p[j].y < y0 ? p[j].y : y0;
            y1 = p[j].y > y1 ? p[j].y : y1;
        }
        if (x1 < v->cx - hw || x0 > v->cx + hw || y1 < v->cy - hh || y0 > v->cy + hh || (x1 - x0 + y1 - y0) * v->ppf < 3.0)
            continue;
        p[g->npt] = p[0];
        sbc_line(c, SBC_GROUND, p, g->npt + 1u, 1.0f, 0.0f, EDGE);
    }
    free(p);
#define SEEN(q) (fabs((q).x - v->cx) < hw + 200.0 && fabs((q).y - v->cy) < hh + 200.0)
    for (i = 0; routes && i < a->nedge; i++) {
        const aptdat_edge *e = &a->edge[i];
        sbv_xy q[2];
        if (e->a >= a->nnode || e->b >= a->nnode || v->ppf < 0.03)
            continue;
        q[0] = sbc_xy(c, a->node[e->a].pt);
        q[1] = sbc_xy(c, a->node[e->b].pt);
        if (SEEN(q[0]) || SEEN(q[1]))
            sbc_line(c, SBC_GROUND, q, 2, 1.0f, 5.0f, ROUTE);
    }
    for (i = 0; names && v->ppf > 0.25 && i < a->nsign; i++) {
        sbv_xy q = sbc_xy(c, a->sign[i].pt);
        char z[sizeof a->sign[i].text];
        if (!SEEN(q))
            continue;
        xpd_sign_text(a->sign[i].text, z, sizeof z);
        if (z[0] == '\0')
            continue;
        sbc_symbol(c, SBC_GROUND, q, SBC_SQUARE, 2.0f, 0.0f, SIGN);
        name_at(c, ((uint64_t)1 << 40) | i, 3, q, z, SIGN);
    }
    for (i = 0; names && v->ppf > 0.12 && i < a->nramp; i++) {
        const aptdat_ramp *g = &a->ramp[i];
        sbv_xy q = sbc_xy(c, g->pt);
        if (!SEEN(q))
            continue;
        for (j = 0; d != NULL && j < d->ns; j++)
            if (d->s[j].kind == SBX_PARKING && d->s[j].npt > 0 && fabs(d->s[j].pt[0].lat - g->pt.lat) < 0.0001 &&
                fabs(d->s[j].pt[0].lon - g->pt.lon) < 0.0002)
                break;
        if (d != NULL && j < d->ns)
            continue; /* it is a stand already, with a name */
        sbc_symbol(c, SBC_GROUND, q, SBC_RING, 4.0f, 1.0f, RAMP);
        name_at(c, ((uint64_t)2 << 40) | i, 2, q, g->name, RAMP);
    }
#undef SEEN
}
