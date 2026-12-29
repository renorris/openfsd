/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's navigation data: importing it, which of it is used, and
 * the page about it. See ui_sbxnav.h. */
#include "gui/ui_sbxnav.h"

#include <stdlib.h>
#include <string.h>

#include "gui/platform.h"

#define CONF_SOURCE "navdata.source"
#define CONF_LAYERS "navdata.layers"
#define ROW_H 44.0f
enum { OWN_CAME = 0 /* with X-Plane */, OWN_ADDED /* to X-Plane, by the user */, OWN_CHOSEN /* by the user, here */ };

/* ---- which data the window uses --------------------------------------------------------------- */

static void use_set(ctl *t, const sbx_nav *set, int from)
{
    ctl_nav *n = t->nav;
    if (n->set == set && n->from == from) {
        sbx_nav_drop(set);
        return;
    }
    sbn_free(n->map);
    n->map = NULL;
    n->npt = 0;
    n->try_set = NULL; /* its set may be gone, and another one at the same place */
    n->try_line[0] = '\0';
    n->try_is = -1;
    n->pick = PICK_NONE;
    n->nproc = 0;
    if (n->tries != NULL)
        sbt_world(n->tries, NULL, NULL);
    sbx_nav_drop(n->set);
    n->set = set;
    n->from = set != NULL ? from : NAV_NOWHERE;
    memset(&n->about, 0, sizeof n->about);
    if (set != NULL)
        sbx_nav_get_about(set, &n->about);
    t->hint_line[0] = '\0'; /* names of it can complete the line now */
    t->hint_cursor = SIZE_MAX;
}

/* The user's own import first, if it is what the session flies by; else what the server sent; else the user's own of
 * another cycle, which is better than an empty map. */
static void choose_set(ctl *t)
{
    ctl_nav *n = t->nav;
    const char *icao = t->s != NULL ? t->s->icao : "", *cycle = sbxc_has_nav(t->s) ? t->s->nav_cycle : "";
    const sbx_nav *set = NULL;
    char why[200];
    int i;
    if (n->picked && strcmp(icao, n->for_icao) == 0 && strcmp(cycle, n->for_cycle) == 0 && n->for_gen == t->v->navdata_gen &&
        n->for_kept == nvk_gen(n->keep))
        return;
    n->picked = 1;
    gw_copy(n->for_icao, sizeof n->for_icao, icao);
    gw_copy(n->for_cycle, sizeof n->for_cycle, cycle);
    n->for_gen = t->v->navdata_gen;
    n->for_kept = nvk_gen(n->keep);
    if (icao[0] == '\0') {
        use_set(t, NULL, NAV_NOWHERE);
        return;
    }
    i = nvk_find(n->keep, icao, cycle, 0);
    if (i >= 0 && nvk_load(n->keep, (size_t)i, &set, NULL) == 0) {
        use_set(t, set, NAV_OWN);
        return;
    }
    if (t->v->navdata != NULL && sbx_nav_read(slice_make(t->v->navdata, t->v->navdata_len), &set, text_lang_now, why, sizeof why) == 0) {
        use_set(t, set, NAV_SERVER);
        return;
    }
    i = nvk_find(n->keep, icao, NULL, 1);
    if (i >= 0 && nvk_load(n->keep, (size_t)i, &set, NULL) == 0) {
        use_set(t, set, NAV_OTHER_CYCLE);
        return;
    }
    use_set(t, NULL, NAV_NOWHERE);
}

/* ---- the user's files --------------------------------------------------------------------------- */

static int is_source(const ctl_nav *n, const char *path)
{
    int i;
    for (i = 0; i < n->nsource; i++)
        if (strcmp(n->source[i], path) == 0)
            return 1;
    return 0;
}

static void found(void *ud, const char *path, int own)
{
    ctl_nav *n = ud;
    if (n->nsource == NAV_SOURCES || is_source(n, path) || strlen(path) >= FL_PATH)
        return;
    gw_copy(n->source[n->nsource], FL_PATH, path);
    n->own[n->nsource++] = own;
}

/* The X-Planes on this computer, and first what was used the last time. */
static void look(ctl *t)
{
    ctl_nav *n = t->nav;
    const char *last = sbw_conf(t->w, CONF_SOURCE);
    if (n->looked)
        return;
    n->looked = 1;
    if (last[0] && plat_exists(last, NULL))
        found(n, last, OWN_CHOSEN);
    nvi_find(found, n);
    if (n->path[0] == '\0' && n->nsource > 0)
        gw_copy(n->path, sizeof n->path, n->source[0]);
}

/* What was chosen the last time and could not be read is not offered any longer. */
static void forget_failed(ctl_nav *n)
{
    int i;
    for (i = 0; n->imp != NULL && nvi_state(n->imp) == NVI_FAILED && i < n->nsource; i++)
        if (n->own[i] == OWN_CHOSEN && strcmp(n->source[i], nvi_path(n->imp)) == 0) {
            for (n->nsource--; i < n->nsource; i++) {
                memcpy(n->source[i], n->source[i + 1], FL_PATH);
                n->own[i] = n->own[i + 1];
            }
            return;
        }
}

static void read_source(ctl *t, const char *path)
{
    ctl_nav *n = t->nav;
    if (n->imp == NULL)
        n->imp = nvi_new();
    if (n->imp == NULL) {
        gw_copy(n->why, sizeof n->why, T(gui_sweatbox_desk_no_memory));
        return;
    }
    n->why[0] = n->done[0] = '\0';
    n->notes = 0;
    n->go = GO_NOWHERE;
    if (path != n->path)
        gw_copy(n->path, sizeof n->path, path);
    forget_failed(n);
    if (!is_source(n, n->path)) { /* a new one is the first in the list */
        int i;
        n->nsource += n->nsource < NAV_SOURCES;
        for (i = n->nsource - 1; i > 0; i--) {
            memcpy(n->source[i], n->source[i - 1], FL_PATH);
            n->own[i] = n->own[i - 1];
        }
        gw_copy(n->source[0], FL_PATH, n->path);
        n->own[0] = OWN_CHOSEN;
    }
    nvi_open(n->imp, n->path);
}

int ctl_nav_busy(const ctl *t)
{
    const ctl_nav *n = t->nav;
    return n->imp != NULL && (nvi_state(n->imp) == NVI_READING || n->go != GO_NOWHERE);
}

/* Read the files, if that is not done yet, cut out the session's airport, keep it, and send it. */
static void import(ctl *t)
{
    ctl_nav *n = t->nav;
    look(t);
    if (n->path[0] == '\0' || t->s == NULL || t->s->icao[0] == '\0')
        return;
    if (n->imp == NULL || strcmp(nvi_path(n->imp), n->path) != 0 || (nvi_state(n->imp) != NVI_READY && nvi_state(n->imp) != NVI_READING))
        read_source(t, n->path);
    if (n->imp == NULL)
        return;
    n->why[0] = n->done[0] = '\0';
    n->notes = 0;
    n->go = GO_MAKE;
    gw_copy(n->go_icao, sizeof n->go_icao, t->s->icao);
}

/* Is this file this account's? "mine" in its record is not that: an administrator may delete every file. */
static int is_own(const ctl *t, const v2_sbx_file *e)
{
    uint32_t cid = sbw_cid(t->w);
    return !e->closed && e->mine && (cid == 0 || e->owner_cid == cid);
}

static const v2_sbx_file *mine_there(const ctl *t, const char *name)
{
    size_t i;
    for (i = 0; i < t->v->nfiles; i++)
        if (t->v->files[i].kind == V2_SBX_F_NAVDATA && is_own(t, &t->v->files[i]) && strcmp(t->v->files[i].name, name) == 0)
            return &t->v->files[i];
    return NULL;
}

/* Is a set of navigation data on its way to the server? Then *part of it is there, percent. */
static int sending(ctl *t, int *part)
{
    size_t done, all;
    if (t->nav->sent == 0 || !sbxc_progress(sbw_box(t->w), t->nav->sent, &done, &all) || all == 0)
        return 0;
    *part = (int)(done * 100u / all);
    return 1;
}

/* The session gets a set of this computer: it is sent, unless the server has it already. fresh: it was made just now. 0: it stays
 * on this computer. */
static int give(ctl *t, int i, int fresh)
{
    ctl_nav *n = t->nav;
    const nvk_set *k = nvk_at(n->keep, (size_t)i);
    const v2_sbx_file *f;
    const sbx_nav *set;
    buf b;
    uint32_t cmd;
    int went = 0;
    if (k == NULL || t->v->server.max_navdata == 0 || ctl_off(t))
        return 0;
    f = mine_there(t, k->name);
    if (!fresh && f != NULL && f->size == k->bytes) {
        char line[V2_SBX_FILENAME_MAX + 16];
        gm_str s;
        gm_str_init(&s, line, sizeof line);
        gm_str_puts(&s, "navdata ");
        gm_str_puts(&s, k->name);
        ctl_say(t, 0, line);
        return 1;
    }
    buf_init(&b, SBX_NAV_FILE_MAX + 1u);
    if (nvk_load(n->keep, (size_t)i, &set, &b) != 0) {
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_navdata_kept_broken));
        buf_free(&b);
        return 0;
    }
    sbx_nav_drop(set);
    k = nvk_at(n->keep, (size_t)i);
    if (b.len > t->v->server.max_navdata)
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_navdata_too_large));
    else {
        cmd = sbw_upload(t->w, V2_SBX_F_NAVDATA, k->name, b.p, b.len);
        if (cmd != 0) {
            n->sent = cmd;
            gw_copy(n->sent_name, sizeof n->sent_name, k->name);
            ctl_expect_use(t, cmd, V2_SBX_F_NAVDATA, k->name);
            went = 1;
        }
    }
    buf_free(&b);
    return went;
}

/* A set is made: into the folder, and to the session if that still has this airport. */
static void keep(ctl *t)
{
    ctl_nav *n = t->nav;
    const nvi_result *r = nvi_made(n->imp);
    const nvk_set *k;
    size_t i;
    int at;
    n->go = GO_NOWHERE;
    if (r == NULL || r->nav == NULL) {
        gw_copy(n->why, sizeof n->why, r != NULL ? r->why : T(gui_sweatbox_desk_no_memory));
        return;
    }
    n->notes = r->notes.n;
    for (i = 0; i < r->notes.n && i < sizeof n->note / sizeof n->note[0]; i++)
        gw_copy(n->note[i], sizeof n->note[i], r->notes.v[i].text);
    at = nvk_put(n->keep, buf_slice(&r->file));
    (void)nvi_take(n->imp, NULL, NULL); /* 4 MB that nobody needs any more */
    k = at >= 0 ? nvk_at(n->keep, (size_t)at) : NULL;
    if (k == NULL) {
        gw_copy(n->why, sizeof n->why, T(gui_sweatbox_navdata_not_kept));
        return;
    }
    gw_copy(n->done, sizeof n->done, k->name);
    sbw_conf_set(t->w, CONF_SOURCE, n->path);
    n->done_sent = t->s != NULL && strcmp(t->s->icao, n->go_icao) == 0 && give(t, at, 1);
}

void ctl_nav_poll(ctl *t)
{
    ctl_nav *n = t->nav;
    int state;
    if (n->imp == NULL || (nvi_state(n->imp) != NVI_READING && !nvi_busy(n->imp) && n->go == GO_NOWHERE))
        return;
    (void)nvi_poll(n->imp);
    state = nvi_state(n->imp);
    if (n->go != GO_NOWHERE && (state == NVI_FAILED || state == NVI_NONE))
        n->go = GO_NOWHERE; /* the page says why */
    if (n->go == GO_MAKE && state == NVI_READY) {
        uint32_t gen;
        nvi_make(n->imp, n->go_icao, t->s != NULL && strcmp(t->s->icao, n->go_icao) == 0 ? sbw_apt(t->w, SBW_APT_SESSION, &gen) : NULL);
        n->go = GO_KEEP;
    } else if (n->go == GO_KEEP && !nvi_busy(n->imp))
        keep(t);
}

int ctl_nav_open(ctl *t)
{
    ctl_nav *n = calloc(1, sizeof *n);
    int v = 0;
    if (n == NULL)
        return -1;
    n->keep = nvk_new(sbw_dir(t->w));
    n->tries = sbt_new();
    if (n->keep == NULL || n->tries == NULL) {
        nvk_free(n->keep);
        sbt_free(n->tries);
        free(n);
        return -1;
    }
    if (slice_to_int(slice_cstr(sbw_conf(t->w, CONF_LAYERS)), 0, 15, &v) == 0)
        n->layers = (unsigned)v;
    t->nav = n;
    return 0;
}

void ctl_nav_close(ctl *t)
{
    ctl_nav *n = t->nav;
    if (n == NULL)
        return;
    nvi_free(n->imp);
    sbn_free(n->map);
    sbt_free(n->tries);
    sbx_nav_drop(n->set);
    nvk_free(n->keep);
    free(n);
    t->nav = NULL;
}

static sbv_xy on_plane(const void *ud, sbx_pt at) { return sbc_xy(ud, at); }

void ctl_nav_frame(ctl *t)
{
    ctl_nav *n = t->nav;
    gw_copy(n->preview, sizeof n->preview, n->preview_next);
    n->preview_next[0] = '\0';
    n->preview_kind = n->preview_kind_next;
    gw_copy(n->preview_id, sizeof n->preview_id, n->preview_id_next);
    n->preview_kind_next = PICK_NONE;
    choose_set(t);
    if (n->set == NULL)
        return;
    if (n->map == NULL || n->map_apt != t->apt_gen) { /* the plane is about the airport */
        sbn_free(n->map);
        n->map = sbn_new(n->set, t->s->icao, on_plane, t->c);
        n->map_apt = t->apt_gen;
        n->npt = 0;
    }
    if (n->try_set != n->set || n->try_apt != t->apt_gen) {
        sbt_world(n->tries, t->apt, n->set);
        n->try_set = n->set;
        n->try_apt = t->apt_gen;
        n->try_line[0] = '\0';
    }
}

/* ---- the page --------------------------------------------------------------------------------------- */

int ctl_nav_may_share(const char *source)
{
    return sbx_nav_may_share(source); /* as the server decides */
}

/* The day after which this day is over: is it, by the clock of this computer? */
static int is_over(const ctl *t, const char *day)
{
    char now[16];
    ctl_date(now, sizeof now, (uint64_t)sbw_utc(t->w));
    return day[0] != '\0' && strcmp(now, day) > 0;
}

/* "Navigraph (X-Plane 12)   cycle 2601   valid until 2026-02-18". 1: it is not valid any more. */
static int facts(const ctl *t, char *out, size_t cap, const char *source, const char *cycle, const char *to)
{
    int over = is_over(t, to);
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, source);
    if (cycle[0]) {
        gm_str_puts(&s, source[0] ? "   " : "");
        gm_str_fmt(&s, T(gui_sweatbox_navdata_cycle), cycle);
    }
    if (to[0]) {
        gm_str_puts(&s, "   ");
        gm_str_fmt(&s, over ? T(gui_sweatbox_navdata_expired) : T(gui_sweatbox_navdata_valid), to);
    }
    return over;
}

/* A row: 1 while the mouse is there, which is when what is seldom needed comes up in it. */
static int row(ctl *t, struct nk_rect r, int on)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    int over = t->f->live && gw_in_rect(r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y);
    nk_fill_rect(cv, r, 5.0f, on ? nk_rgb(28, 44, 66) : over ? nk_rgb(27, 34, 44) : GW_CARD);
    return over;
}

static void file_chosen(void *ud, const char *path)
{
    if (path == NULL)
        return;
    read_source(ud, path);
    import(ud); /* it was chosen for that */
}

static void ask_file(ctl *t)
{
    filebox_ask a;
    memset(&a, 0, sizeof a);
    a.title = T(gui_sweatbox_navdata_open);
    a.what = T(gui_sweatbox_navdata_files);
    a.exts = ".zip .dat .txt .pc";
    a.done = file_chosen;
    a.ud = t;
    sbw_file(t->w, &a);
}

static void do_line(void *ud, int answer)
{
    ctl *t = ud;
    if (answer == 0)
        ctl_say(t, 0, t->nav->rm_line);
}

static void do_remove(void *ud, int answer)
{
    ctl *t = ud;
    if (answer == 0 && nvk_remove(t->nav->keep, (size_t)t->nav->rm_kept) != 0)
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_navdata_not_removed));
}

/* A question before `line` is sent. */
static void ask(ctl *t, const char *line, const char *name, const char *title, const char *text, const char *yes, int danger,
                void (*done)(void *ud, int answer))
{
    sbw_question q;
    gm_str s;
    gm_str_init(&s, t->nav->rm_line, sizeof t->nav->rm_line);
    gm_str_puts(&s, line);
    gm_str_puts(&s, name);
    memset(&q, 0, sizeof q);
    q.title = title;
    q.text = text;
    q.answer[0] = yes;
    q.answer[1] = T(gui_sweatbox_desk_remove_no);
    q.danger = danger ? 0 : -1;
    q.done = done;
    q.ud = t;
    sbw_ask(t->w, &q);
}

/* What the session flies by now. */
static float session_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const ctl_nav *n = t->nav;
    const char *say = NULL;
    char z[300];
    float y0 = y, bw;
    int over = 0;
    if (t->s == NULL || t->s->icao[0] == '\0') { /* what comes first, and the way there */
        y += gw_lines(cv, f->ui, t->s == NULL ? T(gui_sweatbox_navdata_no_session) : T(gui_sweatbox_navdata_no_airport), x, y, w, GW_DIM, 1) + 12.0f;
        if (ctl_button(t, nk_rect(x, y, 160.0f, 32.0f), t->s == NULL ? T(gui_sweatbox_desk_nav_sessions) : T(gui_sweatbox_desk_nav_airports), "", SCT_FIRST))
            ctl_desk_go(t, t->s == NULL ? DESK_SESSIONS : DESK_AIRPORTS);
        return y - y0 + 52.0f;
    }
    (void)row(t, nk_rect(x, y, w, ROW_H), sbxc_has_nav(t->s));
    if (!sbxc_has_nav(t->s)) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_session_none), t->s->icao);
        ctl_text(t, x + 14.0f, y + 6.0f, w - 28.0f, z, f->bold, GW_TEXT);
        ctl_text(t, x + 14.0f, y + 25.0f, w - 28.0f,
                 t->v->server.max_navdata == 0 ? T(gui_sweatbox_navdata_server_old) : T(gui_sweatbox_navdata_session_none_text), f->small, GW_DIM);
        y += ROW_H + 6.0f;
    } else {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_session), t->s->icao, t->s->navdata);
        if (t->s->navdata[0] == '\0') /* another account's: its name does not come */
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_session_private), t->s->icao);
        bw = ctl_fit(t, T(gui_sweatbox_navdata_off), 0, 88.0f);
        ctl_text(t, x + 14.0f, y + 6.0f, w - bw - 32.0f, z, f->bold, GW_TEXT);
        over = facts(t, z, sizeof z, "", t->s->nav_cycle, t->s->nav_to);
        ctl_text(t, x + 14.0f, y + 25.0f, w - bw - 32.0f, z, f->small, over ? GW_WARN : GW_DIM);
        if (ctl_button(t, nk_rect(x + w - bw - 10.0f, y + 7.0f, bw, 30.0f), T(gui_sweatbox_navdata_off), "", SCT_PLAIN | ctl_off(t)))
            ctl_say(t, 0, "navdata off");
        y += ROW_H + 6.0f;
        if (sbxc_nav(sbw_box(t->w)) == SBXC_NAVDATA_PRIVATE && n->set == NULL)
            say = T(gui_sweatbox_navdata_private_other);
    }
    if (n->from == NAV_OTHER_CYCLE && sbxc_has_nav(t->s)) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_map_other), n->about.cycle);
        say = z;
    }
    if (say != NULL)
        y += gw_lines(cv, f->small, say, x + 14.0f, y, w - 28.0f, GW_DIM, 1);
    return y - y0 + 14.0f;
}

/* What is being done, how far it is, and how it ended. */
static float progress(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    ctl_nav *n = t->nav;
    const nvi_about *a = n->imp != NULL ? nvi_get_about(n->imp) : NULL;
    int state = n->imp != NULL ? nvi_state(n->imp) : NVI_NONE, part;
    size_t i;
    char z[500];
    float y0 = y;
    if (state == NVI_READING) {
        part = nvi_percent(n->imp);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_reading), part);
        ctl_text(t, x, y, w - 100.0f, z, f->ui, GW_TEXT);
        nk_fill_rect(cv, nk_rect(x, y + 24.0f, w - 100.0f, 8.0f), 4.0f, GW_FIELD);
        nk_fill_rect(cv, nk_rect(x, y + 24.0f, (w - 100.0f) * (float)part / 100.0f, 8.0f), 4.0f, GW_ACCENT);
        if (ctl_button(t, nk_rect(x + w - 88.0f, y + 4.0f, 88.0f, 28.0f), T(gui_sweatbox_navdata_stop), "", SCT_PLAIN)) {
            nvi_stop(n->imp);
            n->go = GO_NOWHERE;
        }
        return 46.0f;
    }
    if (state == NVI_FAILED)
        y += gw_lines(cv, f->ui, nvi_why(n->imp), x, y, w, GW_ERR, 1) + 6.0f;
    if (a != NULL && !(n->done[0] && n->go == GO_NOWHERE)) { /* what was read; once it is in use its row says so */
        int over = facts(t, z, sizeof z, a->source, a->cycle, a->to);
        ctl_text(t, x, y, w, z, f->ui, over ? GW_WARN : GW_TEXT);
        y += 20.0f;
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_read), (int)a->points, (int)a->airways);
        ctl_text(t, x, y, w, z, f->small, GW_DIM);
        y += 20.0f;
        if (over)
            y += gw_lines(cv, f->small, T(gui_sweatbox_navdata_expired_text), x, y, w, GW_WARN, 1) + 4.0f;
    }
    if (n->go != GO_NOWHERE) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_making), n->go_icao);
        ctl_text(t, x, y, w, z, f->ui, GW_TEXT);
        y += 24.0f;
    } else if (n->why[0])
        y += gw_lines(cv, f->ui, n->why, x, y, w, GW_ERR, 1) + 6.0f;
    else if (n->done[0]) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_done), n->done);
        y += gw_lines(cv, f->ui, z, x, y, w, GW_OK, 1) + 2.0f;
        y += gw_lines(cv, f->small, n->done_sent ? T(gui_sweatbox_navdata_private) : T(gui_sweatbox_navdata_not_sent), x, y, w, GW_DIM, 1) + 4.0f;
        if (n->notes > 0) {
            (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_navdata_notes, n->notes), (int)n->notes);
            ctl_text(t, x, y, w, z, f->small, GW_DIM);
            y += 17.0f;
            for (i = 0; i < n->notes && i < sizeof n->note / sizeof n->note[0]; i++)
                y += gw_lines(cv, f->small, n->note[i], x + 14.0f, y, w - 14.0f, GW_FAINT, 1);
            y += 4.0f;
        }
    }
    return y - y0;
}

static float import_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    ctl_nav *n = t->nav;
    char z[120];
    float y0 = y, half;
    int i, busy = ctl_nav_busy(t), none;
    look(t);
    if (t->s == NULL || t->s->icao[0] == '\0') /* only what somebody dropped here */
        return n->imp != NULL ? progress(t, x, y, w) + 14.0f : 0.0f;
    none = n->path[0] == '\0';
    gw_text(cv, x, y, T(gui_sweatbox_navdata_import_head), f->bold, GW_DIM);
    y += 26.0f;
    if (n->nsource == 0)
        y += gw_lines(cv, f->ui, T(gui_sweatbox_navdata_no_source), x, y, w, GW_DIM, 1) + 8.0f;
    for (i = 0; i < n->nsource; i++) {
        struct nk_rect r = nk_rect(x, y, w, 30.0f);
        struct nk_style_button b = t->f->ctx->style.button;
        int on = strcmp(n->source[i], n->path) == 0;
        const char *tag = i == 0 && strcmp(n->source[0], sbw_conf(t->w, CONF_SOURCE)) == 0 ? T(gui_sweatbox_navdata_source_last)
                          : n->own[i] == OWN_CHOSEN ? "" : n->own[i] ? T(gui_sweatbox_navdata_source_own) : T(gui_sweatbox_navdata_source_came);
        float tw = gw_text_w(f->small, tag);
        row(t, r, on);
        b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
        b.border = 0.0f;
        gw_at(t->f->ctx, r);
        if (nk_button_label_styled(t->f->ctx, &b, "") && !busy)
            read_source(t, n->source[i]);
        gw_dot(cv, x + 15.0f, y + 15.0f, 5.0f, GW_LINE);
        gw_dot(cv, x + 15.0f, y + 15.0f, 4.0f, on ? GW_ACCENT : GW_BG);
        ctl_text(t, x + 30.0f, y + 7.0f, w - tw - 58.0f, n->source[i], f->ui, GW_TEXT);
        ctl_text_right(t, x + w - 12.0f, y + 9.0f, tag, f->small, GW_FAINT);
        y += 34.0f;
    }
    y += 6.0f;
    half = ctl_fit(t, T(gui_sweatbox_navdata_choose), 1, 160.0f);
    if (!none) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_import), t->s->icao);
        half = ctl_fit(t, z, 0, half);
        if (ctl_button(t, nk_rect(x, y, half, 32.0f), z, "", busy ? LOOK_WHY(OFF_BUSY) : sbxc_has_nav(t->s) ? SCT_PLAIN : SCT_FIRST))
            import(t);
        x += half + 8.0f;
    }
    if (ctl_button(t, nk_rect(x, y, half, 32.0f), T(gui_sweatbox_navdata_choose), "", LOOK_ASK | (busy ? LOOK_WHY(OFF_BUSY) : none ? SCT_FIRST : SCT_PLAIN)))
        ask_file(t);
    ctl_text(t, x + half + 14.0f, y + 9.0f, w - (none ? 1.0f : 2.0f) * half - 22.0f, T(gui_sweatbox_navdata_drop), f->small, GW_DIM);
    x -= none ? 0.0f : half + 8.0f;
    y += 44.0f;
    y += progress(t, x, y, w);
    return y - y0 + 14.0f;
}

/* Sets on this computer. */
static float kept_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    ctl_nav *n = t->nav;
    float y0 = y;
    size_t i;
    char z[300];
    float uw = ctl_fit(t, T(gui_sweatbox_desk_use), 0, 88.0f), rw = ctl_fit(t, T(gui_sweatbox_navdata_remove), 0, 88.0f);
    if (nvk_count(n->keep) == 0)
        return 0.0f;
    gw_text(cv, x, y, T(gui_sweatbox_navdata_kept_head), f->bold, GW_DIM);
    y += 26.0f;
    for (i = 0; i < nvk_count(n->keep); i++) {
        const nvk_set *k = nvk_at(n->keep, i);
        int here = t->s != NULL && strcmp(t->s->icao, k->about.icao) == 0, over,
            use = here && strcmp(t->s->navdata, k->name) == 0 && mine_there(t, k->name) != NULL,
            off = ctl_off(t) ? ctl_off(t) : t->v->server.max_navdata == 0 ? LOOK_WHY(OFF_OLD_SERVER) : !here ? LOOK_WHY(OFF_OTHER_AIRPORT) : 0, part = 0,
            goes = sending(t, &part) && strcmp(n->sent_name, k->name) == 0, at = row(t, nk_rect(x, y, w, ROW_H), use);
        if (goes)
            ; /* what there is to say is below its name */
        else if (use)
            ctl_text(t, x + w - uw + 4.0f, y + 15.0f, uw - 14.0f, T(gui_sweatbox_desk_airports_in_use), f->small, GW_OK);
        else if (ctl_button(t, nk_rect(x + w - uw - 10.0f, y + 7.0f, uw, 30.0f), T(gui_sweatbox_desk_use), "", SCT_PLAIN | off))
            give(t, (int)i, 0);
        if (at && ctl_button(t, nk_rect(x + w - uw - rw - 16.0f, y + 7.0f, rw, 30.0f), T(gui_sweatbox_navdata_remove), "", LOOK_DANGER)) {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_remove_text), k->name);
            n->rm_kept = (int)i;
            ask(t, "", "", T(gui_sweatbox_navdata_remove_title), z, T(gui_sweatbox_navdata_remove), 1, do_remove);
        }
        ctl_text(t, x + 14.0f, y + 6.0f, w - uw - rw - 44.0f, k->name, f->bold, GW_TEXT);
        over = facts(t, z, sizeof z, k->about.source, "", k->about.to);
        if (goes)
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_sending), k->name, part);
        ctl_text(t, x + 14.0f, y + 25.0f, w - uw - rw - 44.0f, z, f->small, goes ? GW_OK : over ? GW_WARN : GW_DIM);
        y += ROW_H + 6.0f;
    }
    return y - y0 + 14.0f;
}

/* Files on the server: the user's own, and those that others share. */
static float server_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    float y0 = y;
    size_t i;
    int any = 0, off = ctl_off(t), net = ctl_off_net(t);
    float uw = ctl_fit(t, T(gui_sweatbox_desk_use), 0, 88.0f);
    char z[400], line[V2_SBX_FILENAME_MAX + 32];
    for (i = 0; i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        float bx = x + w - uw - 10.0f, bw;
        int own = is_own(t, e), hidden = !own && mine_there(t, e->name) != NULL, /* by this name the user's own comes first */
            at, here = t->s != NULL && strcmp(t->s->icao, e->icao) == 0, use = here && !hidden && strcmp(t->s->navdata, e->name) == 0;
        gm_str s;
        if (e->kind != V2_SBX_F_NAVDATA || ((hidden || e->closed) && !e->mine))
            continue;
        if (!any) {
            gw_text(cv, x, y, T(gui_sweatbox_navdata_server_head), f->bold, GW_DIM);
            y += 26.0f;
            any = 1;
        }
        at = row(t, nk_rect(x, y, w, ROW_H), use);
        gm_str_init(&s, line, sizeof line);
        gm_str_puts(&s, "navdata ");
        gm_str_puts(&s, e->name);
        if (use)
            ctl_text(t, bx + 14.0f, y + 15.0f, uw - 14.0f, T(gui_sweatbox_desk_airports_in_use), f->small, GW_OK);
        else if (hidden || e->closed)
            ; /* only to delete, for an administrator */
        else if (ctl_button(t, nk_rect(bx, y + 7.0f, uw, 30.0f), T(gui_sweatbox_desk_use), "", SCT_PLAIN | (off ? off : here ? 0 : LOOK_WHY(OFF_OTHER_AIRPORT))))
            ctl_say(t, 0, line);
        if (e->mine && at) {
            bw = ctl_fit(t, T(gui_sweatbox_desk_delete), 0, 88.0f);
            bx -= bw + 6.0f;
            if (ctl_button(t, nk_rect(bx, y + 7.0f, bw, 30.0f), T(gui_sweatbox_desk_delete), "", LOOK_DANGER | net)) {
                char whose[V2_SBX_FILENAME_MAX + 16];
                gm_str_init(&s, whose, sizeof whose);
                gm_str_puts(&s, e->name);
                if (own)
                    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_remove_text), e->name);
                else { /* by its name alone the server would take the administrator's own */
                    gm_str_puts(&s, " @");
                    gm_str_u64(&s, e->owner_cid);
                    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_delete_other), e->name, e->owner);
                }
                ask(t, "rm navdata ", whose, T(gui_sweatbox_desk_remove_title), z, T(gui_sweatbox_desk_remove_yes), 1, do_line);
            }
            if (!own)
                ; /* only who has it can share it, or not any more */
            else if (e->shared) {
                bw = ctl_fit(t, T(gui_sweatbox_navdata_unshare), 0, 118.0f);
                bx -= bw + 6.0f;
                if (ctl_button(t, nk_rect(bx, y + 7.0f, bw, 30.0f), T(gui_sweatbox_navdata_unshare), "", SCT_PLAIN | net)) {
                    gm_str_init(&s, line, sizeof line);
                    gm_str_puts(&s, "unshare navdata ");
                    gm_str_puts(&s, e->name);
                    ctl_say(t, 0, line);
                }
            } else if (ctl_nav_may_share(e->source)) { /* never for data that says whose it is */
                bw = ctl_fit(t, T(gui_sweatbox_navdata_share), 1, 88.0f);
                bx -= bw + 6.0f;
                if (ctl_button(t, nk_rect(bx, y + 7.0f, bw, 30.0f), T(gui_sweatbox_navdata_share), "", LOOK_ASK | net))
                    ask(t, "share navdata ", e->name, T(gui_sweatbox_navdata_share_title), T(gui_sweatbox_navdata_share_text), T(gui_sweatbox_navdata_share), 0,
                        do_line);
            }
        }
        ctl_text(t, x + 14.0f, y + 6.0f, bx - x - 24.0f, e->name, f->bold, GW_TEXT);
        (void)facts(t, z, sizeof z, e->source, "", e->to);
        gm_str_init(&s, line, sizeof line);
        gm_str_puts(&s, z[0] != '\0' ? "   " : "");
        gm_str_puts(&s, e->shared ? T(gui_sweatbox_navdata_is_shared) : T(gui_sweatbox_navdata_is_private));
        if (!own && e->owner[0]) {
            gm_str_puts(&s, "   ");
            gm_str_fmt(&s, T(gui_sweatbox_desk_by), e->owner);
        }
        gw_copy(z + strlen(z), sizeof z - strlen(z), line);
        ctl_text(t, x + 14.0f, y + 25.0f, bx - x - 24.0f, z, f->small, is_over(t, e->to) ? GW_WARN : GW_DIM);
        y += ROW_H + 6.0f;
    }
    return y - y0;
}

float ctl_nav_page(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float y0 = y;
    gw_text(cv, x, y, T(gui_sweatbox_desk_nav_navdata), t->f->f->title, GW_TEXT);
    y += 28.0f;
    y += gw_lines(cv, t->f->f->ui, T(gui_sweatbox_navdata_text), x, y, w, GW_DIM, 1) + 14.0f;
    y += session_part(t, x, y, w);
    y += import_part(t, x, y, w);
    y += kept_part(t, x, y, w);
    y += server_part(t, x, y, w);
    return y - y0;
}

/* How much of something is done, 0 to 100, under the line that says what. */
static void bar(ctl *t, float x, float y, float w, int part)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    nk_fill_rect(cv, nk_rect(x, y, w, 6.0f), 3.0f, GW_FIELD);
    nk_fill_rect(cv, nk_rect(x, y, w * (float)part / 100.0f, 6.0f), 3.0f, GW_ACCENT);
}

/* Has the session no data that this operator could give it? */
static int lacks(const ctl *t)
{
    return t->s != NULL && t->s->icao[0] != '\0' && !sbxc_has_nav(t->s) && t->v->server.max_navdata != 0 && t->s->mine;
}

float ctl_nav_offer_h(ctl *t, float w)
{
    char z[200];
    float h;
    int part;
    if (!lacks(t))
        return 0.0f;
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer), t->s->icao);
    h = gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->ui, z, 0, 0, w, GW_DIM, 0) + 8.0f;
    if (ctl_nav_busy(t) || sending(t, &part))
        return h + 42.0f;
    return h + (nvk_find(t->nav->keep, t->s->icao, NULL, 1) >= 0 || sbw_conf(t->w, CONF_SOURCE)[0] ? 32.0f : 0.0f) + 40.0f;
}

float ctl_nav_offer(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    ctl_nav *n = t->nav;
    const char *last = sbw_conf(t->w, CONF_SOURCE);
    float y0 = y;
    char z[200];
    int i, part;
    if (!lacks(t))
        return 0.0f;
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer), t->s->icao);
    y += gw_lines(cv, t->f->f->ui, z, x, y, w, GW_DIM, 1) + 8.0f;
    i = nvk_find(n->keep, t->s->icao, NULL, 1);
    if (ctl_nav_busy(t)) {
        part = nvi_state(n->imp) == NVI_READING ? nvi_percent(n->imp) : 100;
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_reading), part);
        ctl_text(t, x, y + 6.0f, w, z, t->f->f->ui, GW_TEXT);
        y += 24.0f;
        bar(t, x, y, w, part);
        return y - y0 + 18.0f;
    }
    if (sending(t, &part)) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_sending), t->nav->sent_name, part);
        ctl_text(t, x, y + 6.0f, w, z, t->f->f->ui, GW_TEXT);
        y += 24.0f;
        bar(t, x, y, w, part);
        return y - y0 + 18.0f;
    }
    if (i >= 0) { /* one click: it is here already */
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer_kept), nvk_at(n->keep, (size_t)i)->name);
        if (ctl_button(t, nk_rect(x, y, w, 28.0f), z, "", SCT_PLAIN | ctl_off(t)))
            give(t, i, 0);
    } else if (last[0] && plat_exists(last, NULL)) { /* or can be made from the files used the last time */
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_import), t->s->icao);
        if (ctl_button(t, nk_rect(x, y, w, 28.0f), z, "", SCT_PLAIN | ctl_off(t))) {
            if (n->path[0] == '\0')
                gw_copy(n->path, sizeof n->path, last);
            import(t);
        }
    }
    if (i >= 0 || last[0])
        y += 32.0f;
    if (ctl_button(t, nk_rect(x, y, w, 28.0f), T(gui_sweatbox_navdata_offer_page), "", LOOK_ASK)) {
        t->desk = DESK_NAVDATA;
        t->desk_y = 0;
    }
    return y - y0 + 40.0f;
}

static void nothing(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    (void)ud;
    (void)name;
    (void)is_dir;
    (void)size;
    (void)mtime;
}

int ctl_nav_drop(void *p, const char *path)
{
    ctl *t = p;
    static const char *const OTHER[] = {".json", ".apt", ".air"};
    size_t n = strlen(path), i;
    char low[FL_PATH];
    int dir = plat_list(path, nothing, NULL) == 0;
    if (n == 0 || n >= sizeof low)
        return 0;
    sbn_low(path, low, sizeof low);
    for (i = 0; i < sizeof OTHER / sizeof OTHER[0]; i++)
        if (n > strlen(OTHER[i]) && strcmp(low + n - strlen(OTHER[i]), OTHER[i]) == 0)
            return 0;
    if (n >= 7u && strcmp(low + n - 7u, "apt.dat") == 0)
        return 0; /* airports: the Airport tab's */
    if (!dir && t->desk != DESK_NAVDATA && !(n > 4u && (strcmp(low + n - 4u, ".zip") == 0 || strcmp(low + n - 4u, ".dat") == 0)))
        return 0;
    look(t);
    read_source(t, path);
    t->desk = DESK_NAVDATA;
    t->desk_y = 0;
    return 1;
}
