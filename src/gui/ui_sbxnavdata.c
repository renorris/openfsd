/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's navigation data: importing it, which of it is used, and
 * the page about it. See ui_sbxnav.h. */
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/platform.h"

#define CONF_SOURCE "navdata.source"
#define CONF_LAYERS "navdata.layers"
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

static void first_source(ctl_nav *n, const char *path);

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
    first_source(n, n->path);
    nvi_open(n->imp, n->path);
}

/* A new one is the first in the list. */
static void first_source(ctl_nav *n, const char *path)
{
    int i;
    if (is_source(n, path))
        return;
    n->nsource += n->nsource < NAV_SOURCES;
    for (i = n->nsource - 1; i > 0; i--) {
        memcpy(n->source[i], n->source[i - 1], FL_PATH);
        n->own[i] = n->own[i - 1];
    }
    gw_copy(n->source[0], FL_PATH, path);
    n->own[0] = OWN_CHOSEN;
}

int ctl_nav_busy(const ctl *t)
{
    const ctl_nav *n = t->nav;
    return n->imp != NULL && (nvi_state(n->imp) == NVI_READING || n->go != GO_NOWHERE);
}

/* Read the files, if that is not done yet, make a set of them, keep it, and send it. */
static void import(ctl *t)
{
    ctl_nav *n = t->nav;
    look(t);
    if (n->path[0] == '\0')
        return;
    if (n->imp == NULL || strcmp(nvi_path(n->imp), n->path) != 0 || (nvi_state(n->imp) != NVI_READY && nvi_state(n->imp) != NVI_READING))
        read_source(t, n->path);
    if (n->imp == NULL)
        return;
    n->why[0] = n->done[0] = '\0';
    n->notes = 0;
    n->go = GO_MAKE;
}

/* Is this file this account's? "mine" in its record is not that: an administrator may delete every file. */
static int is_own(const ctl *t, const v2_sbx_file *e)
{
    uint32_t cid = sbw_cid(t->w);
    return !e->closed && e->mine && (cid == 0 || e->owner_cid == cid);
}

/* What the server takes for this name: the user's own file first. NULL: it has none. */
static const v2_sbx_file *named_there(const ctl *t, const char *name)
{
    const v2_sbx_file *f = NULL;
    size_t i;
    for (i = 0; i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        if (e->kind != V2_SBX_F_NAVDATA || e->closed || strcmp(e->name, name) != 0)
            continue;
        if (is_own(t, e))
            return e;
        f = f == NULL ? e : f;
    }
    return f;
}

/* Navigation data of the whole world is there once, whoever has stored it, and older files are for one airport. */
static int is_for(const char *icao, const char *airport) { return icao[0] == '\0' || strcmp(icao, airport) == 0; }

/* What there is on the server for the session's airport: the latest. */
static const v2_sbx_file *best_there(const ctl *t)
{
    const v2_sbx_file *f = NULL;
    size_t i;
    for (i = 0; t->s != NULL && i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        if (e->kind == V2_SBX_F_NAVDATA && !e->closed && is_for(e->icao, t->s->icao) &&
            (f == NULL || strcmp(e->cycle, f->cycle) > 0 || (strcmp(e->cycle, f->cycle) == 0 && e->icao[0] == '\0')))
            f = e;
    }
    return f;
}

static void say2(ctl *t, const char *command, const char *name)
{
    char line[V2_SBX_FILENAME_MAX + 32];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, command);
    gm_str_puts(&s, name);
    ctl_say(t, 0, line);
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

/* The server gets a set of this computer, for all instructors, and so does the session, if there is one here; what is there
 * already is not sent once more. fresh: it was made just now. */
static void give(ctl *t, int i, int fresh)
{
    ctl_nav *n = t->nav;
    const nvk_set *k = nvk_at(n->keep, (size_t)i);
    const v2_sbx_file *f;
    const sbx_nav *set;
    buf b;
    uint32_t cmd;
    int use = !ctl_off(t) && t->s->icao[0] != '\0' && k != NULL && is_for(k->about.icao, t->s->icao);
    if (k == NULL || t->v->server.max_navdata == 0 || ctl_off_net(t))
        return;
    f = named_there(t, k->name);
    if (!fresh && f != NULL && f->size == k->bytes) {
        if (use)
            say2(t, "navdata ", k->name);
        return;
    }
    buf_init(&b, SBX_NAV_FILE_MAX + 1u);
    if (nvk_load(n->keep, (size_t)i, &set, &b) != 0) {
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_navdata_kept_broken));
        buf_free(&b);
        return;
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
            if (use)
                ctl_expect_use(t, cmd, V2_SBX_F_NAVDATA, k->name);
        }
    }
    buf_free(&b);
}

/* A set is made: into the folder, and to the server. */
static void keep(ctl *t)
{
    ctl_nav *n = t->nav;
    const nvi_result *r = nvi_made(n->imp);
    const nvk_set *k;
    size_t i;
    int at;
    n->go = GO_NOWHERE;
    n->sent_name[0] = '\0'; /* of the one before it */
    if (r == NULL || r->nav == NULL) {
        gw_copy(n->why, sizeof n->why, r != NULL ? r->why : T(gui_sweatbox_desk_no_memory));
        return;
    }
    n->notes = r->notes.n;
    for (i = 0; i < r->notes.n && i < sizeof n->note / sizeof n->note[0]; i++)
        gw_copy(n->note[i], sizeof n->note[i], r->notes.v[i].text);
    at = nvk_put(n->keep, buf_slice(&r->file));
    (void)nvi_take(n->imp, NULL, NULL); /* much that nobody needs any more */
    k = at >= 0 ? nvk_at(n->keep, (size_t)at) : NULL;
    if (k == NULL) {
        gw_copy(n->why, sizeof n->why, T(gui_sweatbox_navdata_not_kept));
        return;
    }
    gw_copy(n->done, sizeof n->done, k->name);
    sbw_conf_set(t->w, CONF_SOURCE, n->path);
    give(t, at, 1);
}

void ctl_nav_poll(ctl *t)
{
    ctl_nav *n = t->nav;
    int state;
    if (n->imp == NULL || (nvi_state(n->imp) != NVI_READING && !nvi_busy(n->imp) && n->go == GO_NOWHERE))
        return;
    (void)nvi_poll(n->imp);
    state = nvi_state(n->imp);
    if (n->go == GO_MAKE && (state == NVI_FAILED || state == NVI_NONE))
        n->go = GO_NOWHERE; /* the page says why */
    if (state == NVI_FAILED && nvi_beside(n->imp)[0]) { /* the right one is one click away, in the place of the wrong one */
        forget_failed(n);
        first_source(n, nvi_beside(n->imp));
    }
    if (n->go == GO_MAKE && state == NVI_READY && !nvi_busy(n->imp)) {
        uint32_t gen;
        nvi_make(n->imp, t->s != NULL ? sbw_apt(t->w, SBW_APT_SESSION, &gen) : NULL);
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

#define MOVED_NM 300.0 /* so far from where they were laid the layers are laid again, long before their end */

/* The layers of the session's data, about the place that the map is about. */
static void lay(ctl *t)
{
    static const sbv_xy zero = {0.0, 0.0};
    ctl_nav *n = t->nav;
    sbv_plane on;
    sbv_xy now = zero;
    sbv_plane_at(&on, sbc_pt(t->c, zero));
    if (n->map != NULL) {
        sbx_pt ref;
        ref.lat = on.lat0;
        ref.lon = on.lon0;
        now = sbv_to(sbn_plane(n->map), ref);
    }
    if (n->map != NULL && n->map_apt == t->apt_gen && hypot(now.x, now.y) < MOVED_NM * SBV_FT_PER_NM)
        return;
    sbn_free(n->map);
    n->map = sbn_new(n->set, t->s->icao, &on);
    n->map_apt = t->apt_gen;
    n->npt = 0;
}

/* Is the session's data on its way? It can be large. */
static void say_coming(ctl *t)
{
    ctl_nav *n = t->nav;
    size_t done, all;
    n->coming[0] = '\0';
    if (n->set != NULL || t->s == NULL || sbxc_nav(sbw_box(t->w)) != SBXC_NAVDATA_COMING)
        return;
    if (sbxc_nav_progress(sbw_box(t->w), &done, &all) && all > 0)
        (void)text_snprintf(n->coming, sizeof n->coming, T(gui_sweatbox_wait_navdata_part), (int)(done * 100u / all));
    else
        gw_copy(n->coming, sizeof n->coming, T(gui_sweatbox_wait_navdata));
}

void ctl_nav_frame(ctl *t)
{
    ctl_nav *n = t->nav;
    gw_copy(n->preview, sizeof n->preview, n->preview_next);
    n->preview_next[0] = '\0';
    n->preview_kind = n->preview_kind_next;
    gw_copy(n->preview_id, sizeof n->preview_id, n->preview_id_next);
    n->preview_kind_next = PICK_NONE;
    choose_set(t);
    say_coming(t);
    if (n->set == NULL)
        return;
    lay(t);
    if (n->try_set != n->set || n->try_apt != t->apt_gen) {
        sbt_world(n->tries, t->apt, n->set);
        n->try_set = n->set;
        n->try_apt = t->apt_gen;
        n->try_line[0] = '\0';
    }
}

/* ---- the page --------------------------------------------------------------------------------------- */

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

static void file_chosen(void *ud, const char *path)
{
    if (path == NULL)
        return;
    read_source(ud, path);
    import(ud); /* it was chosen for that */
}

/* It begins where the right file is: where downloads go, unless only the folder of the last one has any. */
static void ask_file(ctl *t)
{
    filebox_ask a;
    char name[NVI_NAME], hint[200], dir[FL_PATH] = "", last[FL_PATH], one[FL_PATH];
    int down = plat_downloads(dir, sizeof dir) == 0;
    memset(&a, 0, sizeof a);
    nvi_zip_name(name, (int64_t)sbw_utc(t->w));
    (void)text_snprintf(hint, sizeof hint, T(gui_sweatbox_navdata_open_hint), name);
    if ((!down || !nvi_zip_in(dir, one)) && fl_parent(sbw_conf(t->w, CONF_SOURCE), plat_is_windows(), last, sizeof last) == 0 &&
        (!down || nvi_zip_in(last, one)))
        gw_copy(dir, sizeof dir, last);
    a.title = T(gui_sweatbox_navdata_open);
    a.hint = hint;
    a.what = T(gui_sweatbox_navdata_files);
    a.exts = ".zip .dat .txt .pc .7z";
    a.rank = nvi_rank;
    a.mark = T(gui_sweatbox_navdata_open_mark);
    a.dir = dir;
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

#define PART 12.0f          /* below each part of the page, as on the others */

/* The column of buttons is that of the other pages. */
static float button_w(const ctl *t) { return ctl_fit(t, T(gui_sweatbox_navdata_import), 0, ctl_row_button_w(t)); }

/* How wide the buttons are that come up in a row, all of them. */
static float more_w(const ctl *t)
{
    return ctl_fit(t, T(gui_sweatbox_navdata_remove), 0, ctl_fit(t, T(gui_sweatbox_desk_delete), 0, 64.0f));
}

/* What the session flies by now. */
static float session_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const ctl_nav *n = t->nav;
    const char *say = NULL, *below = NULL;
    char name[300], z[300];
    float y0 = y, bw = button_w(t);
    ctl_item r;
    if (t->s == NULL || t->s->icao[0] == '\0') /* importing needs none of them */
        return t->v->server.max_navdata == 0 && sbw_can_send(t->w) ? gw_lines(cv, f->ui, T(gui_sweatbox_navdata_server_old), x, y, w, GW_DIM, 1) + PART : 0.0f;
    memset(&r, 0, sizeof r);
    r.name = name;
    r.facts = z;
    r.button_w = bw;
    if (!sbxc_has_nav(t->s)) {
        (void)text_snprintf(name, sizeof name, T(gui_sweatbox_navdata_session_none), t->s->icao);
        r.facts = t->v->server.max_navdata == 0 ? T(gui_sweatbox_navdata_server_old) : T(gui_sweatbox_navdata_session_none_text);
    } else {
        (void)text_snprintf(name, sizeof name, T(gui_sweatbox_navdata_session), t->s->icao, t->s->navdata);
        if (t->s->navdata[0] == '\0') /* another account's, on an older server: its name does not come */
            (void)text_snprintf(name, sizeof name, T(gui_sweatbox_navdata_session_private), t->s->icao);
        if (facts(t, z, sizeof z, "", t->s->nav_cycle, t->s->nav_to))
            r.tint = &GW_WARN;
        r.on = 1;
        r.button = T(gui_sweatbox_navdata_off);
        r.look = SCT_PLAIN | ctl_off(t);
        if (sbxc_nav(sbw_box(t->w)) == SBXC_NAVDATA_PRIVATE && n->set == NULL)
            say = T(gui_sweatbox_navdata_private_other);
        else if (n->coming[0] != '\0')
            say = n->coming;
    }
    r.name_w = gw_text_w(f->ui, name) + 2.0f * GW_EDGE; /* one row: what is known of it is right behind it, */
    if (gw_text_w(f->small, r.facts) > (r.button != NULL ? w - bw - CTL_GAP : w) - r.name_w - 2.0f * GW_EDGE) {
        below = r.facts; /* or below it, in a narrow window and a language with long words */
        r.facts = "";
    }
    if (ctl_entry(t, x, &y, w, &r))
        ctl_say(t, 0, "navdata off");
    if (below != NULL)
        y += gw_lines(cv, f->small, below, x + GW_EDGE, y, w - 2.0f * GW_EDGE, r.tint != NULL ? *r.tint : GW_DIM, 1);
    if (n->from == NAV_OTHER_CYCLE && sbxc_has_nav(t->s)) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_map_other), n->about.cycle);
        say = z;
    }
    if (say != NULL)
        y += gw_lines(cv, f->small, say, x + GW_EDGE, y, w - 2.0f * GW_EDGE, GW_DIM, 1);
    return y - y0 + PART;
}

/* What is being done, how far it is, and how it ended. */
static float progress(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    ctl_nav *n = t->nav;
    const nvi_about *a = n->imp != NULL ? nvi_get_about(n->imp) : NULL;
    int state = n->imp != NULL ? nvi_state(n->imp) : NVI_NONE, part, making = n->go == GO_KEEP;
    size_t i;
    char z[500];
    float y0 = y;
    if (state == NVI_READING || making) { /* a row: what is done, a bar, and the button that stops it */
        ctl_item r;
        float at, long_w;
        memset(&r, 0, sizeof r);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_reading), 100);
        at = gw_text_w(f->ui, z);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_making), 100);
        at = GW_EDGE + fmaxf(at, gw_text_w(f->ui, z)) + 2.0f * GW_EDGE; /* it begins at the same place all the time */
        part = nvi_percent(n->imp);
        (void)text_snprintf(z, sizeof z, making ? T(gui_sweatbox_navdata_making) : T(gui_sweatbox_navdata_reading), part);
        r.name = z;
        r.facts = "";
        r.name_w = at + GW_EDGE;
        r.button = making ? NULL : T(gui_sweatbox_navdata_stop); /* that takes a few seconds */
        r.button_w = button_w(t);
        if (ctl_entry(t, x, &y, w, &r)) {
            nvi_stop(n->imp);
            n->go = GO_NOWHERE;
        }
        long_w = w - r.button_w - CTL_GAP - GW_EDGE - at;
        nk_fill_rect(cv, nk_rect(x + at, y0 + 12.0f, long_w, 8.0f), 4.0f, GW_FIELD);
        nk_fill_rect(cv, nk_rect(x + at, y0 + 12.0f, long_w * (float)part / 100.0f, 8.0f), 4.0f, GW_ACCENT);
        return y - y0;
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
    if (n->why[0])
        y += gw_lines(cv, f->ui, n->why, x, y, w, GW_ERR, 1) + 6.0f;
    else if (n->done[0]) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_done), n->done);
        y += gw_lines(cv, f->ui, z, x, y, w, GW_OK, 1) + 2.0f;
        if (sending(t, &part))
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_sending), n->sent_name, part);
        else
            (void)text_snprintf(z, sizeof z, "%s", strcmp(n->sent_name, n->done) == 0 && named_there(t, n->done) != NULL ? T(gui_sweatbox_navdata_for_all)
                                                                                                                         : T(gui_sweatbox_navdata_not_sent));
        y += gw_lines(cv, f->small, z, x, y, w, GW_DIM, 1) + 4.0f;
        if (n->notes > 0) {
            (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_navdata_notes, n->notes), (int)n->notes);
            ctl_text(t, x, y, w, z, f->small, GW_DIM);
            y += 17.0f;
            for (i = 0; i < n->notes && i < sizeof n->note / sizeof n->note[0]; i++)
                y += gw_lines(cv, f->small, n->note[i], x + GW_EDGE, y, w - 2.0f * GW_EDGE, GW_FAINT, 1);
            y += 4.0f;
        }
    }
    return y - y0;
}

/* A path in so much room: when it is too long its first folders go, because the last ones say which X-Plane it is. */
static void path_fit(const struct nk_user_font *f, const char *path, float w, char *out, size_t cap)
{
    const char *p = path;
    gm_str s;
    gw_copy(out, cap, path);
    while (gw_text_w(f, out) > w) {
        p += strcspn(p + 1, "/\\") + 1u;
        if (*p == '\0' || p[1] == '\0') {
            gw_fit(f, path, w, out, cap);
            return;
        }
        gm_str_init(&s, out, cap);
        gm_str_puts(&s, "\xe2\x80\xa6");
        gm_str_puts(&s, p);
    }
}

/* Where data can be imported from: rows with one that is chosen, whose files are read first and what they are is said, each with the
 * button that does all of it. */
static float import_part(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    ctl_nav *n = t->nav;
    char path[FL_PATH + 4u], name[NVI_NAME];
    float y0 = y, bw = button_w(t), wide = w - bw - CTL_GAP, name_w;
    int i, busy = ctl_nav_busy(t);
    struct nk_rect drop;
    look(t);
    ctl_section(t, x, &y, w, T(gui_sweatbox_navdata_import_head), 0, 0);
    for (i = 0; i < n->nsource; i++) {
        struct nk_style_button b = t->f->ctx->style.button;
        float top = y, tw;
        int on = strcmp(n->source[i], n->path) == 0;
        const char *tag = i == 0 && strcmp(n->source[0], sbw_conf(t->w, CONF_SOURCE)) == 0 ? T(gui_sweatbox_navdata_source_last)
                          : n->own[i] == OWN_CHOSEN ? "" : n->own[i] ? T(gui_sweatbox_navdata_source_own) : T(gui_sweatbox_navdata_source_came);
        ctl_item r;
        memset(&r, 0, sizeof r);
        r.name = r.facts = "";
        r.on = on;
        r.button = T(gui_sweatbox_navdata_import);
        r.button_w = bw;
        r.look = busy ? LOOK_WHY(OFF_BUSY)
                 : (on || (n->imp != NULL && strcmp(n->source[i], nvi_beside(n->imp)) == 0)) && !sbxc_has_nav(t->s) ? SCT_FIRST : SCT_PLAIN;
        if (ctl_entry(t, x, &y, w, &r)) {
            if (!on)
                read_source(t, n->source[i]);
            import(t);
            break; /* the list may be another one now */
        }
        tw = tag[0] ? gw_text_w(f->small, tag) + GW_EDGE : 0.0f;
        b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
        b.border = 0.0f;
        gw_at(t->f->ctx, nk_rect(x, top, wide, CTL_ROW_H));
        if (nk_button_label_styled(t->f->ctx, &b, "") && !busy) {
            read_source(t, n->source[i]);
            break;
        }
        gw_dot(cv, x + GW_EDGE + 5.0f, top + 16.0f, 5.0f, GW_LINE);
        gw_dot(cv, x + GW_EDGE + 5.0f, top + 16.0f, 4.0f, on ? GW_ACCENT : GW_BG);
        path_fit(f->ui, n->source[i], wide - 30.0f - tw - GW_EDGE, path, sizeof path);
        ctl_text(t, x + 30.0f, top + 8.0f, wide - 30.0f - tw - GW_EDGE, path, f->ui, GW_TEXT);
        ctl_text_right(t, x + wide - GW_EDGE, top + 9.0f, tag, f->small, GW_FAINT);
    }
    if (n->nsource > 0)
        y += 8.0f;
    y += gw_lines(cv, f->ui, T(gui_sweatbox_navdata_navigraph), x, y, w, GW_DIM, 1) + 4.0f;
    nvi_zip_name(name, (int64_t)sbw_utc(t->w));
    name_w = (float)(int)gw_text_w(f->bold, name) + 2.0f * GW_EDGE;
    nk_fill_rect(cv, nk_rect(x, y, name_w, 28.0f), 4.0f, GW_CARD);
    ctl_text(t, x + GW_EDGE, y + 6.0f, name_w - GW_EDGE, name, f->bold, GW_TEXT);
    ctl_text(t, x + name_w + GW_EDGE, y + 7.0f, w - name_w - GW_EDGE, T(gui_sweatbox_navdata_numbers), f->small, GW_DIM);
    y += 28.0f + 10.0f;
    drop = nk_rect(x, y, wide, CTL_ROW_H); /* the whole window takes it, but this says so */
    nk_stroke_rect(cv, drop, 5.0f, 1.0f, GW_LINE);
    ctl_text(t, x + GW_EDGE, y + 8.0f, wide - 2.0f * GW_EDGE, T(gui_sweatbox_navdata_drop), f->ui, GW_DIM);
    if (ctl_button(t, nk_rect(x + w - bw, y, bw, CTL_ROW_H), T(gui_sweatbox_navdata_choose), "",
                   LOOK_ASK | (busy ? LOOK_WHY(OFF_BUSY) : n->nsource == 0 && !sbxc_has_nav(t->s) ? SCT_FIRST : SCT_PLAIN)))
        ask_file(t);
    y += CTL_ROW_H + 12.0f;
    y += progress(t, x, y, w);
    return y - y0 + PART;
}

/* What comes up in a row of the two lists while the mouse is there: `at` buttons from its end, all as wide as each other. */
static int more(ctl *t, float x, float top, float w, int at, const char *label, int look)
{
    float each = more_w(t);
    return ctl_button(t, nk_rect(x + w - button_w(t) - (float)(at + 1) * (each + CTL_GAP), top, each, CTL_ROW_H), label, "", look);
}

/* Where what is known of a set begins: behind the longest name of both lists. */
static float names_w(const ctl *t, float w)
{
    const struct nk_user_font *f = t->f->f->ui;
    float most = 0.0f;
    size_t i;
    for (i = 0; i < nvk_count(t->nav->keep); i++)
        most = fmaxf(most, gw_text_w(f, nvk_at(t->nav->keep, i)->name));
    for (i = 0; i < t->v->nfiles; i++)
        if (t->v->files[i].kind == V2_SBX_F_NAVDATA)
            most = fmaxf(most, gw_text_w(f, t->v->files[i].name));
    return fminf(most + 2.0f * GW_EDGE, 0.36f * w);
}

/* Sets on this computer. */
static float kept_part(ctl *t, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    float y0 = y;
    size_t i;
    char z[300];
    if (nvk_count(n->keep) == 0)
        return 0.0f;
    ctl_section(t, x, &y, w, T(gui_sweatbox_navdata_kept_head), 0, 0);
    for (i = 0; i < nvk_count(n->keep); i++) {
        const nvk_set *k = nvk_at(n->keep, i);
        float top = y;
        int here = t->s != NULL && is_for(k->about.icao, t->s->icao), part = 0, goes = sending(t, &part) && strcmp(n->sent_name, k->name) == 0,
            off = ctl_off(t) ? ctl_off(t) : t->v->server.max_navdata == 0 ? LOOK_WHY(OFF_OLD_SERVER) : !here ? LOOK_WHY(OFF_OTHER_AIRPORT) : 0;
        ctl_item r;
        memset(&r, 0, sizeof r);
        r.name = k->name;
        r.facts = z;
        r.name_w = names_w(t, w);
        r.button_w = button_w(t);
        r.more = more_w(t) + CTL_GAP;
        if (facts(t, z, sizeof z, k->about.source, "", k->about.to))
            r.tint = &GW_WARN;
        if (goes) {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_sending), k->name, part);
            r.tint = &GW_OK;
            off = LOOK_WHY(OFF_SENDING);
        }
        r.used = !goes && here && strcmp(t->s->navdata, k->name) == 0 && named_there(t, k->name) != NULL;
        r.button = r.used ? NULL : T(gui_sweatbox_desk_use);
        r.look = SCT_PLAIN | off;
        if (ctl_entry(t, x, &y, w, &r))
            give(t, (int)i, 0);
        if (ctl_over_row(t, x, top, w) && more(t, x, top, w, 0, T(gui_sweatbox_navdata_remove), LOOK_DANGER)) {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_remove_text), k->name);
            n->rm_kept = (int)i;
            ask(t, "", "", T(gui_sweatbox_navdata_remove_title), z, T(gui_sweatbox_navdata_remove), 1, do_remove);
        }
    }
    return y - y0 + PART;
}

/* The question before a file is deleted. By its name alone the server would take the administrator's own. */
static void ask_delete(ctl *t, const v2_sbx_file *e, int own)
{
    char whose[V2_SBX_FILENAME_MAX + 16], z[400];
    gm_str s;
    gm_str_init(&s, whose, sizeof whose);
    gm_str_puts(&s, e->name);
    if (own)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_remove_text), e->name);
    else {
        gm_str_puts(&s, " @");
        gm_str_u64(&s, e->owner_cid);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_delete_other), e->name, e->owner);
    }
    ask(t, "rm navdata ", whose, T(gui_sweatbox_desk_remove_title), z, T(gui_sweatbox_desk_remove_yes), 1, do_line);
}

/* Files on the server, which are for everybody. */
static float server_part(ctl *t, float x, float y, float w)
{
    float y0 = y;
    size_t i;
    int any = 0, off = ctl_off(t), net = ctl_off_net(t);
    char z[400];
    for (i = 0; i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        float top;
        int own = is_own(t, e), hidden = !e->closed && named_there(t, e->name) != e, /* by this name another one comes first */
            here = t->s != NULL && is_for(e->icao, t->s->icao), only = hidden || e->closed; /* only to delete, for an administrator */
        ctl_item r;
        gm_str s;
        if (e->kind != V2_SBX_F_NAVDATA || (only && !e->mine))
            continue;
        if (!any)
            ctl_section(t, x, &y, w, T(gui_sweatbox_navdata_server_head), 0, 0);
        any = 1;
        top = y;
        memset(&r, 0, sizeof r);
        r.name = e->name;
        r.facts = z;
        r.name_w = names_w(t, w);
        r.button_w = button_w(t);
        r.more = only ? r.button_w + CTL_GAP : e->mine ? more_w(t) + CTL_GAP : 0.0f;
        r.used = !only && here && strcmp(t->s->navdata, e->name) == 0;
        r.button = r.used || only ? NULL : T(gui_sweatbox_desk_use);
        r.look = SCT_PLAIN | (off ? off : here ? 0 : LOOK_WHY(OFF_OTHER_AIRPORT));
        if (facts(t, z, sizeof z, e->source, "", e->to))
            r.tint = &GW_WARN;
        gm_str_init(&s, z + strlen(z), sizeof z - strlen(z));
        if (!own && e->owner[0]) {
            gm_str_puts(&s, z[0] != '\0' ? "   " : "");
            gm_str_fmt(&s, T(gui_sweatbox_desk_by), e->owner);
        }
        if (ctl_entry(t, x, &y, w, &r))
            say2(t, "navdata ", e->name);
        if (!e->mine || !ctl_over_row(t, x, top, w))
            continue;
        if (only ? ctl_button(t, nk_rect(x + w - r.button_w, top, r.button_w, CTL_ROW_H), T(gui_sweatbox_desk_delete), "", LOOK_DANGER | net)
                 : more(t, x, top, w, 0, T(gui_sweatbox_desk_delete), LOOK_DANGER | net))
            ask_delete(t, e, own);
    }
    return y - y0;
}

float ctl_nav_page(ctl *t, float x, float y, float w)
{
    float y0 = y;
    ctl_heading(t, x, &y, w, T(gui_sweatbox_desk_nav_navdata), T(gui_sweatbox_navdata_text));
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
    return h + (best_there(t) != NULL || nvk_find(t->nav->keep, t->s->icao, NULL, 1) >= 0 || sbw_conf(t->w, CONF_SOURCE)[0] ? 34.0f : 0.0f) + 40.0f;
}

float ctl_nav_offer(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    ctl_nav *n = t->nav;
    const char *last = sbw_conf(t->w, CONF_SOURCE);
    const v2_sbx_file *there = best_there(t);
    float y0 = y;
    char z[200];
    int i, part;
    if (!lacks(t))
        return 0.0f;
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer), t->s->icao);
    y += gw_lines(cv, t->f->f->ui, z, x, y, w, GW_DIM, 1) + 8.0f;
    i = nvk_find(n->keep, t->s->icao, NULL, 1);
    if (ctl_nav_busy(t)) {
        part = nvi_percent(n->imp);
        (void)text_snprintf(z, sizeof z, n->go == GO_KEEP ? T(gui_sweatbox_navdata_making) : T(gui_sweatbox_navdata_reading), part);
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
    if (there != NULL) { /* it was turned off */
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer_kept), there->name);
        if (ctl_button(t, nk_rect(x, y, w, 28.0f), z, "", SCT_PLAIN | ctl_off(t)))
            say2(t, "navdata ", there->name);
    } else if (i >= 0) { /* one click: it is here already */
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_offer_kept), nvk_at(n->keep, (size_t)i)->name);
        if (ctl_button(t, nk_rect(x, y, w, 28.0f), z, "", SCT_PLAIN | ctl_off(t)))
            give(t, i, 0);
    } else if (last[0] && plat_exists(last, NULL)) { /* or can be made from the files used the last time */
        if (ctl_button(t, nk_rect(x, y, w, 28.0f), T(gui_sweatbox_navdata_import), "", SCT_PLAIN | ctl_off(t))) {
            if (n->path[0] == '\0')
                gw_copy(n->path, sizeof n->path, last);
            import(t);
        }
    }
    if (there != NULL || i >= 0 || last[0])
        y += 34.0f;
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
