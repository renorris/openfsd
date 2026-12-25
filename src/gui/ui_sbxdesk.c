/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's desk: sessions, the server's files, settings and all
 * commands; and what is shown when there is nothing to steer. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <stdlib.h>
#include <string.h>

#include "sweatbox/air.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"

#define NAV_W 158.0f
#define ROW_H 44.0f

static const struct nk_color C_NONE = {0, 0, 0, 0};

static const struct {
    int desk, kind;
    const char *name, *command, *format, *none;
} FILES[3] = {
    {DESK_AIRPORTS, V2_SBX_F_AIRPORT, "airport", "airport ", "EIDW.airport.json, KMIA.apt",
     "No airports on this server yet. Take one from a file: .airport.json, or TWRTrainer's .apt."},
    {DESK_SCENARIOS, V2_SBX_F_SCENARIO, "scenario", "scenario ", "morning.scenario.json, morning.air",
     "No scenarios on this server yet. Take one from a file (.scenario.json, .air), or make one in the Scenario tab."},
    {DESK_SAVED, V2_SBX_F_SAVED, "saved", "resume ", "",
     "Nothing is saved yet. Save keeps the whole session as it is now, to go on with it another day."},
};

static ctl_sent *expect(ctl *t, uint32_t cmd, int why, int file, const char *name)
{
    ctl_sent *s = &t->sent[t->sent_at];
    t->sent_at = (t->sent_at + 1) % SENT_MAX;
    memset(s, 0, sizeof *s);
    s->cmd = cmd;
    s->why = why;
    s->file = file;
    gw_copy(s->line, sizeof s->line, name);
    return s;
}

static void say2(ctl *t, const char *a, const char *b)
{
    char line[V2_SBX_LINE_MAX + 1];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    ctl_say(t, 0, line);
}

/* ---- files ----------------------------------------------------------------------------------- */

static const v2_sbx_file *file_of(const ctl *t, int kind, const char *name)
{
    size_t i;
    for (i = 0; i < t->v->nfiles; i++)
        if (t->v->files[i].kind == kind && strcmp(t->v->files[i].name, name) == 0)
            return &t->v->files[i];
    return NULL;
}

static int same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if ((*a >= 'A' && *a <= 'Z' ? *a - 'A' + 'a' : *a) != *b)
            return 0;
    return *a == *b;
}

/* "/x/KMIA (new).apt" as a name the server takes. */
static void name_of_path(const char *path, char *out, size_t cap)
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, SBX_SCENARIO_EXT, ".apt", ".air", ".json", NULL};
    const char *base = path;
    size_t n, i;
    int e;
    for (i = 0; path[i] != '\0'; i++)
        if (path[i] == '/' || path[i] == '\\')
            base = path + i + 1;
    n = strlen(base);
    for (e = 0; ext[e] != NULL; e++) {
        size_t m = strlen(ext[e]);
        if (n > m && same(base + n - m, ext[e])) {
            n -= m;
            break;
        }
    }
    n = n < cap ? n : cap - 1u;
    for (i = 0; i < n; i++) {
        char c = base[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("._-() ", c) != NULL;
        out[i] = ok && c != '\0' ? c : '-';
    }
    while (n > 0 && (out[n - 1u] == ' ' || out[n - 1u] == '.'))
        n--;
    for (i = 0; i < n && (out[i] == ' ' || out[i] == '.'); i++)
        out[i] = '-';
    out[n] = '\0';
    if (n == 0)
        gw_copy(out, cap, "file");
}

static void put_file(ctl *t)
{
    uint32_t n;
    if (t->up_text == NULL)
        return;
    n = sbw_upload(t->w, t->up_kind, t->up_name, t->up_text, t->up_n);
    free(t->up_text);
    t->up_text = NULL;
    if (n == 0)
        return;
    t->up_cmd = n;
    (void)expect(t, n, FOR_USE, t->up_kind, t->up_name);
}

static void replace_it(void *ud, int answer)
{
    ctl *t = ud;
    if (answer >= 0 && !t->up_mine)
        answer++; /* there it was not offered */
    if (answer == 0)
        put_file(t);
    else if (answer == 1) { /* beside it, under a name that is free */
        char base[V2_SBX_FILENAME_MAX + 1];
        int i;
        gw_copy(base, sizeof base - 4u, t->up_name);
        for (i = 2; i < 100; i++) {
            gm_str s;
            gm_str_init(&s, t->up_name, sizeof t->up_name);
            gm_str_puts(&s, base);
            gm_str_putc(&s, ' ');
            gm_str_zpad(&s, (uint64_t)i, 1);
            if (file_of(t, t->up_kind, t->up_name) == NULL)
                break;
        }
        put_file(t);
    } else {
        free(t->up_text);
        t->up_text = NULL;
    }
}

static void picked(void *ud, const char *path)
{
    ctl *t = ud;
    const v2_sbx_file *old;
    sbx_format f;
    buf b;
    if (path == NULL)
        return;
    buf_init(&b, SBX_FILE_MAX);
    if (sbw_load(t->w, path, &b) != 0) {
        buf_free(&b);
        return;
    }
    f = sbx_format_of(slice_make(b.p, b.len));
    if (t->up_kind == V2_SBX_F_AIRPORT ? f != SBX_FMT_AIRPORT && f != SBX_FMT_APT : f != SBX_FMT_SCENARIO && f != SBX_FMT_AIR) {
        sbw_say(t->w, SBW_ERROR, t->up_kind == V2_SBX_F_AIRPORT ? "That file is not an airport." : "That file is not a scenario.");
        buf_free(&b);
        return;
    }
    free(t->up_text);
    t->up_text = malloc(b.len + 1u);
    if (t->up_text != NULL) {
        memcpy(t->up_text, b.p, b.len);
        t->up_n = b.len;
    }
    buf_free(&b);
    if (t->up_text == NULL) {
        sbw_say(t->w, SBW_ERROR, "Out of memory.");
        return;
    }
    name_of_path(path, t->up_name, sizeof t->up_name);
    old = file_of(t, t->up_kind, t->up_name);
    if (old != NULL) {
        sbw_question q;
        char z[200];
        gm_str s;
        int i;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "The server has ");
        gm_str_puts(&s, t->up_name);
        gm_str_puts(&s, " already");
        gm_str_puts(&s, old->mine ? "." : ", and it is another operator's.");
        memset(&q, 0, sizeof q);
        q.title = old->mine ? "Replace it?" : "Keep both?";
        q.text = z;
        i = 0;
        if (old->mine)
            q.answer[i++] = "Replace";
        q.answer[i++] = "Keep both";
        q.answer[i] = "Cancel";
        t->up_mine = old->mine;
        q.danger = -1;
        q.done = replace_it;
        q.ud = t;
        sbw_ask(t->w, &q);
        return;
    }
    put_file(t);
}

static void remove_it(void *ud, int answer)
{
    ctl *t = ud;
    if (answer == 0)
        say2(t, t->rm_line, "");
}

static void ask_remove(ctl *t, const char *word, const char *name)
{
    sbw_question q;
    char z[160];
    gm_str s;
    gm_str_init(&s, t->rm_line, sizeof t->rm_line);
    gm_str_puts(&s, "rm ");
    gm_str_puts(&s, word);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, name);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, name);
    gm_str_puts(&s, " is deleted on the server, for everyone.");
    memset(&q, 0, sizeof q);
    q.title = "Delete the file?";
    q.text = z;
    q.answer[0] = "Delete";
    q.answer[1] = "Cancel";
    q.danger = 0;
    q.done = remove_it;
    q.ud = t;
    sbw_ask(t->w, &q);
}

/* A file that was asked for is there, or one that was sent is stored. */
void ctl_fetched(ctl *t, const ctl_sent *s)
{
    char *data = NULL;
    size_t n = 0;
    if (s->why == FOR_USE) { /* stored: now it is loaded */
        t->up_cmd = 0;
        say2(t, s->file == V2_SBX_F_AIRPORT ? "airport " : "scenario ", s->line);
        return;
    }
    if (!sbw_take(t->w, s->cmd, &data, &n))
        return;
    if (s->why == FOR_EDIT) { /* ctl_edit opens it */
        free(t->edit_text);
        t->edit_text = data;
        t->edit_n = n;
        t->edit_file = s->file;
        gw_copy(t->edit_name, sizeof t->edit_name, s->line);
        return;
    }
    if (s->why == FOR_BRIEFING) {
        sbx_air a;
        sbx_air_init(&a);
        free(t->brief);
        t->brief = NULL;
        t->brief_open = 0;
        if (sbx_scenario_read(slice_make(data, n), &a, NULL, NULL) == 0 && a.briefing != NULL && a.briefing[0] != '\0') {
            size_t k = strlen(a.briefing) + 1u;
            gw_copy(t->brief_title, sizeof t->brief_title, a.title[0] ? a.title : s->line);
            t->brief = malloc(k);
            if (t->brief != NULL) {
                memcpy(t->brief, a.briefing, k);
                t->brief_open = 1;
                t->brief_y = 0;
            }
        }
        sbx_air_free(&a);
    }
    free(data);
}

void ctl_edit(ctl *t)
{
    char *data = t->edit_text;
    if (data == NULL)
        return;
    t->edit_text = NULL;
    sbw_open_text(t->w, t->edit_file == V2_SBX_F_AIRPORT ? SBW_AIRPORT : SBW_SCENARIO, t->edit_name,
                  slice_make(data, t->edit_n));
    free(data);
}

/* A rating as controllers and administrators know it: "S1 (2)". */
static void rating_put(gm_str *s, uint32_t r)
{
    static const char *const names[] = {"OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM"};
    if (r >= 1 && r <= 12) {
        gm_str_puts(s, names[r - 1u]);
        gm_str_puts(s, " (");
    }
    gm_str_zpad(s, r, 1);
    if (r >= 1 && r <= 12)
        gm_str_putc(s, ')');
}

/* "2026-12-03", of a time in seconds since 1970. */
static void date_of(char *out, size_t cap, uint64_t sec)
{
    uint64_t d = sec / 86400u + 719468u, era = d / 146097u, doe = d % 146097u,
             yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u, doy = doe - (365u * yoe + yoe / 4u - yoe / 100u),
             mp = (5u * doy + 2u) / 153u, day = doy - (153u * mp + 2u) / 5u + 1u, month = mp < 10u ? mp + 3u : mp - 9u,
             year = yoe + era * 400u + (month <= 2u ? 1u : 0u);
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_zpad(&s, year, 4);
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, month, 2);
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, day, 2);
}

/* ---- the pages ------------------------------------------------------------------------------- */

static void row_back(ctl *t, struct nk_rect r, int on)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    int over = t->f->live && gw_in_rect(r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y);
    nk_fill_rect(cv, r, 5.0f, on ? nk_rgb(28, 44, 66) : over ? nk_rgb(27, 34, 44) : GW_CARD);
}

static void heading(ctl *t, float x, float *y, float w, const char *title, const char *text)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    gw_text(cv, x, *y, title, t->f->f->title, GW_TEXT);
    *y += 28.0f;
    if (text != NULL)
        *y += gw_lines(cv, t->f->f->ui, text, x, *y, w, GW_DIM, 1);
    *y += 8.0f;
}

static float page_sessions(ctl *t, float x, float y, float w)
{
    const gui_fonts *f = t->f->f;
    float y0 = y;
    size_t i;
    int online = sbw_can_send(t->w), off = online ? 0 : LOOK_OFF;
    char z[160], q[16];
    gm_str s;
    heading(t, x, &y, w, "Sessions", "A session is one exercise: an airport, its aircraft and its clock. Several can run side by side.");
    gw_at(t->f->ctx, nk_rect(x, y, w - 154.0f > 320.0f ? 320.0f : w - 154.0f, 30.0f));
    if ((sbw_edit(t->f, EDIT_NEW_NAME, t->new_name, (int)sizeof t->new_name, nk_filter_default, "Name, if you like",
                  (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER) & NK_EDIT_COMMITED) != 0 ||
        ctl_button(t, nk_rect(x + (w - 154.0f > 320.0f ? 326.0f : w - 148.0f), y, 148.0f, 30.0f), "New session", "open", SCT_FIRST | off)) {
        say2(t, t->new_name[0] ? "open " : "open", t->new_name);
        t->new_name[0] = '\0';
    }
    y += 44.0f;
    if (t->v->nsessions == 0) {
        gw_text(nk_window_get_canvas(t->f->ctx), x, y, "No session is running.", f->ui, GW_FAINT);
        y += 24.0f;
    }
    for (i = 0; i < t->v->nsessions; i++) {
        const v2_sbx_session *e = &t->v->sessions[i];
        int here = e->id == t->v->current;
        struct nk_rect r = nk_rect(x, y, w, ROW_H);
        float bx = x + w - 10.0f;
        row_back(t, r, here);
        ctl_num(q, sizeof q, e->id, 0);
        bx -= 88.0f;
        if (!here) {
            char line[24];
            gm_str_init(&s, line, sizeof line);
            gm_str_puts(&s, "join ");
            gm_str_puts(&s, q);
            if (ctl_button(t, nk_rect(bx, y + 7.0f, 88.0f, 30.0f), "Join", line, SCT_PLAIN | off)) {
                ctl_say(t, 0, line);
                t->desk = DESK_SHUT;
            }
        } else {
            if (ctl_button(t, nk_rect(bx, y + 7.0f, 88.0f, 30.0f), "Leave", "leave", SCT_PLAIN | off))
                ctl_say(t, 0, "leave");
            bx -= 94.0f;
            if (e->mine && ctl_button(t, nk_rect(bx, y + 7.0f, 88.0f, 30.0f), "Close", "close", LOOK_DANGER | off)) {
                sbw_question a;
                memset(&a, 0, sizeof a);
                a.title = "Close the session?";
                a.text = "Its aircraft go, for all operators and for the students. To go on another day, save it first.";
                a.answer[0] = "Close it";
                a.answer[1] = "Cancel";
                a.danger = 0;
                a.done = ctl_close_session;
                a.ud = t;
                sbw_ask(t->w, &a);
            }
        }
        ctl_text(t, x + 14.0f, y + 6.0f, bx - x - 24.0f, e->name, f->bold, GW_TEXT);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, e->icao[0] ? e->icao : "no airport");
        gm_str_puts(&s, "   ");
        gm_str_zpad(&s, e->aircraft, 1);
        gm_str_puts(&s, " aircraft   ");
        ctl_time(q, sizeof q, e->elapsed_s);
        gm_str_puts(&s, q);
        gm_str_puts(&s, e->paused ? "   paused   " : "   ");
        gm_str_puts(&s, e->operators[0] ? e->operators : e->owner);
        ctl_text(t, x + 14.0f, y + 25.0f, bx - x - 24.0f, z, f->small, GW_DIM);
        y += ROW_H + 6.0f;
    }
    return y - y0;
}

static float page_files(ctl *t, float x, float y, float w, int k)
{
    const gui_fonts *f = t->f->f;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float y0 = y;
    int kind = FILES[k].kind, saved = kind == V2_SBX_F_SAVED, off = sbw_can_send(t->w) ? 0 : LOOK_OFF, any = 0;
    int use_off = off | (saved || (t->s != NULL && t->s->mine) || (kind == V2_SBX_F_AIRPORT && t->s == NULL) ||
                         (kind == V2_SBX_F_SCENARIO && t->s == NULL) ? 0 : LOOK_OFF);
    size_t i, done, all;
    char z[200], line[120];
    gm_str s;
    heading(t, x, &y, w, saved ? "Saved sessions" : kind == V2_SBX_F_AIRPORT ? "Airports" : "Scenarios",
            saved ? "A saved session has everything: airport, aircraft, what they were told, and the time."
            : kind == V2_SBX_F_AIRPORT ? "The airports on this server. Using one begins the session with it."
                                       : "Aircraft for an exercise. Using one adds them and pauses, so that you can look first.");
    if (saved) {
        int can = t->can && t->save_name[0] != '\0' && v2_sbx_filename_ok(slice_cstr(t->save_name));
        float ew = w - 154.0f > 320.0f ? 320.0f : w - 154.0f;
        nk_flags fl;
        gw_at(t->f->ctx, nk_rect(x, y, ew, 30.0f));
        fl = sbw_edit(t->f, EDIT_SAVE_NAME, t->save_name, (int)sizeof t->save_name, nk_filter_default,
                      t->s != NULL ? "Name for this session" : "No session to save", (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
        if (ctl_button(t, nk_rect(x + ew + 6.0f, y, 148.0f, 30.0f), "Save", "save", can ? SCT_FIRST : LOOK_OFF) ||
            ((fl & NK_EDIT_COMMITED) && can)) {
            say2(t, "save ", t->save_name);
            t->save_name[0] = '\0';
        }
        y += 44.0f;
    } else {
        if (ctl_button(t, nk_rect(x, y, 148.0f, 30.0f), "From a file", "", SCT_FIRST | LOOK_ASK | use_off)) {
            filebox_ask a;
            memset(&a, 0, sizeof a);
            t->up_kind = kind;
            a.title = kind == V2_SBX_F_AIRPORT ? "Use an airport from a file" : "Use a scenario from a file";
            a.what = kind == V2_SBX_F_AIRPORT ? "Airports" : "Scenarios";
            a.exts = kind == V2_SBX_F_AIRPORT ? SBW_EXT_AIRPORT : SBW_EXT_SCENARIO;
            a.done = picked;
            a.ud = t;
            sbw_file(t->w, &a);
        }
        z[0] = '\0';
        if (t->up_cmd != 0 && sbxc_progress(sbw_box(t->w), t->up_cmd, &done, &all) && all > 0) {
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, "Sending ");
            gm_str_puts(&s, t->up_name);
            gm_str_puts(&s, ", ");
            gm_str_zpad(&s, done * 100u / all, 1);
            gm_str_puts(&s, " %");
        }
        ctl_text(t, x + 160.0f, y + 8.0f, w - 160.0f, z[0] ? z : FILES[k].format, f->small, z[0] ? GW_TEXT : GW_FAINT);
        y += 44.0f;
    }
    for (i = 0; i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        struct nk_rect r = nk_rect(x, y, w, ROW_H);
        float bx = x + w - 98.0f;
        char day[16];
        int here = t->s != NULL && kind == V2_SBX_F_AIRPORT && strcmp(t->s->airport, e->name) == 0;
        if (e->kind != kind)
            continue;
        any = 1;
        row_back(t, r, here);
        gm_str_init(&s, line, sizeof line);
        gm_str_puts(&s, FILES[k].command);
        gm_str_puts(&s, e->name);
        if (here)
            ctl_text(t, bx + 14.0f, y + 15.0f, 74.0f, "in use", f->small, GW_OK);
        else if (ctl_button(t, nk_rect(bx, y + 7.0f, 88.0f, 30.0f), saved ? "Go on" : "Use", line, SCT_PLAIN | use_off)) {
            ctl_say(t, 0, line);
            t->desk = DESK_SHUT;
        }
        if (!saved) {
            bx -= 74.0f;
            if (ctl_button(t, nk_rect(bx, y + 7.0f, 68.0f, 30.0f), "Edit", "", SCT_PLAIN | off))
                (void)ctl_send(t, 0, "", FOR_EDIT, kind, e->name);
        }
        bx -= 74.0f;
        if (ctl_button(t, nk_rect(bx, y + 7.0f, 68.0f, 30.0f), "Delete", "", LOOK_DANGER | (e->mine ? off : LOOK_OFF)))
            ask_remove(t, FILES[k].name, e->name);
        ctl_text(t, x + 14.0f, y + 6.0f, bx - x - 24.0f, e->name, f->bold, GW_TEXT);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, e->icao);
        if (e->icao[0])
            gm_str_puts(&s, "   ");
        if (kind != V2_SBX_F_AIRPORT) {
            gm_str_zpad(&s, e->aircraft, 1);
            gm_str_puts(&s, " aircraft   ");
        }
        date_of(day, sizeof day, e->changed);
        gm_str_puts(&s, day);
        if (e->owner[0]) {
            gm_str_puts(&s, "   by ");
            gm_str_puts(&s, e->owner);
        }
        ctl_text(t, x + 14.0f, y + 25.0f, bx - x - 24.0f, z, f->small, GW_DIM);
        y += ROW_H + 6.0f;
    }
    if (!any)
        y += gw_lines(cv, f->ui, FILES[k].none, x, y, w > 460.0f ? 460.0f : w, GW_FAINT, 1);
    return y - y0;
}

/* A setting that is on or off, said with the command that changes it. */
static float toggle(ctl *t, float x, float y, float w, const char *name, const char *text, const char *word, int on, int off)
{
    char line[32];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, word);
    gm_str_puts(&s, on ? " off" : " on");
    if (ctl_button(t, nk_rect(x, y, 170.0f, 30.0f), on ? "On" : "Off", line, (on ? SCT_ON : SCT_PLAIN) | off))
        ctl_say(t, 0, line);
    ctl_text(t, x + 184.0f, y, w - 184.0f, name, t->f->f->ui, GW_TEXT);
    ctl_text(t, x + 184.0f, y + 17.0f, w - 184.0f, text, t->f->f->small, GW_DIM);
    return 42.0f;
}

/* A field and the button that sends it. */
static float setting(ctl *t, float x, float y, float w, int id, char *text, int cap, const char *hint, const char *button,
                     const char *word, const char *about, int off)
{
    char line[80];
    gm_str s;
    nk_flags fl;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, word);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, text);
    gw_at(t->f->ctx, nk_rect(x, y, 170.0f, 30.0f));
    fl = sbw_edit(t->f, id, text, cap, nk_filter_ascii, hint, (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    if (ctl_button(t, nk_rect(x + 176.0f, y, 150.0f, 30.0f), button, word, text[0] ? SCT_PLAIN | off : LOOK_OFF) ||
        ((fl & NK_EDIT_COMMITED) && text[0] && !off)) {
        ctl_say(t, 0, line);
        text[0] = '\0';
    }
    ctl_text(t, x + 338.0f, y + 8.0f, w - 338.0f, about, t->f->f->small, GW_DIM);
    return 40.0f;
}

static float page_settings(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_server *g = &t->v->server;
    float y0 = y;
    int off = t->can ? 0 : LOOK_OFF;
    char z[400];
    gm_str s;
    size_t i;
    if (t->s != NULL) {
        heading(t, x, &y, w, "This session", NULL);
        y += toggle(t, x, y, w, "Keep apart on the ground", "Aircraft wait behind others by themselves.", "spacing", t->s->spacing, off);
        y += toggle(t, x, y, w, "Delete arrivals once parked", "They make room on the stands.", "autodel", t->s->delete_parked, off);
        y += toggle(t, x, y, w, "Reports to you", "Holding short, midfield downwind and so on, in the conversation.", "reports",
                    t->s->reports, off);
        y += 6.0f;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Commands are also taken by text on ");
        gm_str_zpad(&s, t->s->freq_khz / 1000u, 1);
        gm_str_putc(&s, '.');
        gm_str_zpad(&s, t->s->freq_khz % 1000u, 3);
        gm_str_puts(&s, ".");
        y += setting(t, x, y, w, EDIT_FREQ, t->freq, (int)sizeof t->freq, "199.997", "Set frequency", "freq", z, off);
        y += setting(t, x, y, w, EDIT_ALLOW, t->allow, (int)sizeof t->allow, "EIDW_I_GND", "Let steer", "allow",
                     "Another operator may give commands here too.", off);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Operators: ");
        gm_str_puts(&s, t->s->operators[0] ? t->s->operators : t->s->owner);
        ctl_text(t, x, y + 2.0f, w, z, f->small, GW_DIM);
        y += 22.0f;
        if (t->apt != NULL && t->apt->nfreq > 0) {
            gm_str_init(&s, z, sizeof z);
            for (i = 0; i < t->apt->nfreq; i++) {
                gm_str_puts(&s, i ? "    " : "Airport: ");
                gm_str_puts(&s, t->apt->freq[i].name);
                gm_str_putc(&s, ' ');
                gm_str_zpad(&s, t->apt->freq[i].khz / 1000u, 1);
                gm_str_putc(&s, '.');
                gm_str_zpad(&s, t->apt->freq[i].khz % 1000u, 3);
            }
            y += gw_lines(cv, f->small, z, x, y, w, GW_DIM, 1);
        }
        y += 18.0f;
    }
    heading(t, x, &y, w, "This server", NULL);
    if (g->may_admin) {
        if (g->forced) {
            gw_text(cv, x, y, "The server's own settings say whether the sweatbox is on.", f->ui, GW_DIM);
            y += 26.0f;
        } else
            y += toggle(t, x, y, w, "Sweatbox", "Off: all sessions close, and nobody can open one.", "sweatbox", g->enabled, 0);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Operators need rating ");
        rating_put(&s, g->min_rating);
        gm_str_puts(&s, " or higher now.");
        y += setting(t, x, y, w, EDIT_RATING, t->rating, (int)sizeof t->rating, "2", "Set rating", "sweatbox rating", z, 0);
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "At most ");
    gm_str_zpad(&s, g->max_sessions, 1);
    gm_str_puts(&s, " sessions, and ");
    gm_str_zpad(&s, g->max_aircraft, 1);
    gm_str_puts(&s, " aircraft in each.");
    ctl_text(t, x, y + 2.0f, w, z, f->small, GW_DIM);
    return y + 24.0f - y0;
}

static float page_commands(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    float y0 = y, wide = w * 0.42f > 330.0f ? 330.0f : w * 0.42f;
    size_t i, n = sbx_cmd_count();
    int g;
    heading(t, x, &y, w, "Commands", "Click one to write it. For another aircraft than the one selected put its callsign and a comma in front.");
    for (g = 1; g < SBX_G_COUNT; g++) {
        int first = 1;
        for (i = 0; i < n; i++) {
            const sbx_cmd *c = sbx_cmd_at(i);
            struct nk_rect r;
            float h, h2;
            struct nk_style_button b = t->f->ctx->style.button;
            char z[120];
            gm_str s;
            if (c->group != g || (c->flags & SBX_C_HIDDEN))
                continue;
            if (first) {
                gw_text(cv, x, y + 8.0f, sbx_group_name(g), f->bold, GW_ACCENT);
                y += 30.0f;
                first = 0;
            }
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, c->name);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, c->params);
            h = gw_lines(cv, f->mono, z, 0, 0, wide - 12.0f, GW_TEXT, 0);
            h2 = gw_lines(cv, f->small, c->help, 0, 0, w - wide - 6.0f, GW_DIM, 0);
            h = (h > h2 ? h : h2) + 6.0f;
            r = nk_rect(x, y, w, h);
            b.normal = nk_style_item_color(C_NONE);
            b.hover = b.active = nk_style_item_color(GW_HOVER);
            b.border = 0.0f;
            b.rounding = 3.0f;
            gw_at(t->f->ctx, r);
            if (nk_button_label_styled(t->f->ctx, &b, "")) {
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, c->name);
                if (c->params[0])
                    gm_str_putc(&s, ' ');
                ctl_write(t, z);
            }
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, c->name);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, c->params);
            (void)gw_lines(cv, f->mono, z, x + 6.0f, y + 3.0f, wide - 12.0f, GW_TEXT, 1);
            (void)gw_lines(cv, f->small, c->help, x + wide, y + 3.0f, w - wide - 6.0f, GW_DIM, 1);
            y += h;
        }
    }
    return y + 10.0f - y0;
}

void ctl_close_session(void *ud, int answer)
{
    if (answer == 0)
        ctl_say(ud, 0, "close");
}

void ctl_desk(ctl *t, struct nk_rect r)
{
    static const char *const nav[] = {"Sessions", "Airports", "Scenarios", "Saved", "Settings", "Commands"};
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_rect body = nk_rect(r.x + NAV_W, r.y, r.w - NAV_W, r.h);
    struct nk_vec2 o;
    float w, x;
    int i;
    nk_fill_rect(cv, r, 0.0f, GW_BG);
    nk_fill_rect(cv, nk_rect(r.x, r.y, NAV_W, r.h), 0.0f, GW_PANEL);
    nk_stroke_line(cv, r.x + NAV_W - 0.5f, r.y, r.x + NAV_W - 0.5f, r.y + r.h, 1.0f, GW_LINE);
    for (i = 0; i < 6; i++)
        if (ctl_button(t, nk_rect(r.x + 10.0f, r.y + 12.0f + 36.0f * (float)i, NAV_W - 20.0f, 30.0f), nav[i], "",
                       t->desk == DESK_SESSIONS + i ? SCT_FIRST : SCT_PLAIN) && t->desk != DESK_SESSIONS + i) {
            t->desk = DESK_SESSIONS + i;
            t->desk_y = 0;
        }
    if (t->s != NULL && ctl_button(t, nk_rect(r.x + 10.0f, r.y + r.h - 42.0f, NAV_W - 20.0f, 30.0f), "Back to the map", "", SCT_PLAIN))
        t->desk = DESK_SHUT;
    if (t->desk == DESK_SHUT || !ctl_scroll_begin(t, "sbx-desk", body, &t->desk_x, &t->desk_y, t->desk_tall, GW_BG, &o, &w))
        return;
    x = o.x + 24.0f;
    w = w - 48.0f > 860.0f ? 860.0f : w - 48.0f;
    o.y += 18.0f;
    switch (t->desk) {
    case DESK_SESSIONS: t->desk_tall = page_sessions(t, x, o.y, w); break;
    case DESK_SETTINGS: t->desk_tall = page_settings(t, x, o.y, w); break;
    case DESK_COMMANDS: t->desk_tall = page_commands(t, x, o.y, w); break;
    default: t->desk_tall = page_files(t, x, o.y, w, t->desk - DESK_AIRPORTS); break;
    }
    t->desk_tall += 36.0f;
    ctl_scroll_end(t);
}

/* ---- the scenario's briefing -------------------------------------------------------------------- */

/* The height of a briefing's text in a panel w wide. */
static float brief_tall(const ctl *t, float w)
{
    return gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->ui, t->brief, 0, 0, w - 44.0f, GW_TEXT, 0) + 8.0f;
}

/* As small as its text allows: the map is under it. */
struct nk_rect ctl_briefing_at(const ctl *t, struct nk_rect map)
{
    float w = map.w - 20.0f > 430.0f ? 430.0f : map.w - 20.0f, most = map.h - 60.0f > 250.0f ? 250.0f : map.h - 60.0f,
          h = brief_tall(t, w) + 42.0f;
    h = h > most ? most : h;
    return nk_rect(map.x + 10.0f, map.y + 42.0f, w, h);
}

void ctl_briefing(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    struct nk_vec2 o;
    float w, tall = brief_tall(t, r.w);
    nk_fill_rect(cv, r, 6.0f, GW_CARD);
    nk_stroke_rect(cv, r, 6.0f, 1.0f, nk_rgb(58, 70, 86));
    ctl_text(t, r.x + 14.0f, r.y + 10.0f, r.w - 60.0f, t->brief_title, f->bold, GW_TEXT);
    gw_at(ctx, nk_rect(r.x + r.w - 36.0f, r.y + 4.0f, 30.0f, 28.0f));
    if (gw_button_flat(ctx, "x", GW_TEXT))
        t->brief_open = 0;
    r = nk_rect(r.x + 2.0f, r.y + 36.0f, r.w - 4.0f, r.h - 40.0f);
    if (!ctl_scroll_begin(t, "sbx-brief", r, &t->brief_x, &t->brief_y, tall, GW_CARD, &o, &w))
        return;
    (void)gw_lines(nk_window_get_canvas(ctx), f->ui, t->brief, o.x + 12.0f, o.y, r.w - 40.0f, GW_TEXT, 1);
    ctl_scroll_end(t);
}

/* ---- nothing to steer ----------------------------------------------------------------------------- */

/* A card in the middle: what is the matter, and what can be done. Returns 1 when its button was pressed. */
static int card(ctl *t, struct nk_rect a, struct nk_color dot, const char *title, const char *text, const char *button, const char *cmd)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    float w = a.w - 40.0f > 470.0f ? 470.0f : a.w - 40.0f, th = gw_lines(cv, f->ui, text, 0, 0, w - 56.0f, GW_DIM, 0),
          h = 72.0f + th + (button != NULL ? 52.0f : 8.0f);
    struct nk_rect r = nk_rect((float)(int)(a.x + (a.w - w) / 2.0f), (float)(int)(a.y + (a.h - h) * 0.42f), w, h);
    nk_fill_rect(cv, r, 10.0f, GW_CARD);
    nk_stroke_rect(cv, r, 10.0f, 1.0f, GW_LINE);
    gw_dot(cv, r.x + 33.0f, r.y + 34.0f, 4.5f, dot);
    ctl_text(t, r.x + 48.0f, r.y + 24.0f, w - 76.0f, title, f->title, GW_TEXT);
    (void)gw_lines(cv, f->ui, text, r.x + 28.0f, r.y + 60.0f, w - 56.0f, GW_DIM, 1);
    return button != NULL && ctl_button(t, nk_rect(r.x + 28.0f, r.y + h - 50.0f, 190.0f, 32.0f), button, cmd, SCT_FIRST);
}

int ctl_nothing(ctl *t, struct nk_rect r)
{
    const char *why;
    char z[400];
    gm_str s;
    int net = sbw_net(t->w, &why), state = t->v->state;
    const char *name = sbw_net_name(t->w);
    gm_str_init(&s, z, sizeof z);
    switch (net) {
    case SBW_NO_NET:
        (void)card(t, r, GW_FAINT, "No network",
                   "This window was opened without one: the Scenario and Airport tabs work, on files. To steer aircraft, open the "
                   "sweatbox from the launcher, with the button beside a network.", NULL, "");
        return 1;
    case SBW_CONNECTING:
        gm_str_puts(&s, name[0] ? name : "The network");
        gm_str_puts(&s, ". This takes a second or two.");
        (void)card(t, r, GW_WARN, "Connecting", z, NULL, "");
        return 1;
    case SBW_FAILED:
        gm_str_puts(&s, why[0] ? why : "The server did not answer.");
        if (card(t, r, GW_ERR, "Not connected", z, "Try again", ""))
            sbw_retry(t->w);
        return 1;
    default: break;
    }
    if (net == SBW_LOST || state == SBXC_UNKNOWN) {
        if (t->s != NULL)
            return 0; /* what was is still shown, under a card */
        (void)card(t, r, GW_WARN, net == SBW_LOST ? "Reconnecting" : "One moment",
                   net == SBW_LOST ? "The connection was lost. The session goes on, on the server, and comes back here by itself."
                                   : "The server is asked for its sessions and files.", NULL, "");
        return 1;
    }
    if (state == SBXC_UNSUPPORTED) {
        gm_str_puts(&s, name[0] ? name : "This network");
        gm_str_puts(&s, " runs a version of openfsd without a sweatbox. Whoever runs it can update it. The Scenario and Airport tabs work "
                        "all the same.");
        (void)card(t, r, GW_FAINT, "This server has no sweatbox", z, NULL, "");
        return 1;
    }
    if (state == SBXC_OFF) {
        const v2_sbx_server *g = &t->v->server;
        if (card(t, r, GW_FAINT, "The sweatbox is off",
                 g->forced ? "It is switched off in this server's own settings (OPENFSD_SWEATBOX), where it can be switched on."
                 : g->may_admin ? "You are an administrator here, so you can switch it on. Operators then need the rating it is set to."
                                : "An administrator of this network can switch it on: in this window, or on the server's web page.",
                 g->may_admin && !g->forced ? "Switch it on" : NULL, "sweatbox on"))
            (void)sbw_send(t->w, 0, "sweatbox on");
        return 1;
    }
    if (state == SBXC_FORBIDDEN) {
        gm_str_puts(&s, "The sweatbox here is for accounts with rating ");
        rating_put(&s, t->v->server.min_rating);
        gm_str_puts(&s, " or higher. An administrator of this network can change yours, or the rating it takes.");
        (void)card(t, r, GW_WARN, "Not for this account", z, NULL, "");
        return 1;
    }
    return 0;
}

/* Over the session while there is no connection: it is seen, and cannot be touched. */
void ctl_lost(ctl *t, struct nk_rect r)
{
    nk_fill_rect(nk_window_get_canvas(t->f->ctx), r, 0.0f, nk_rgba(14, 18, 24, 170));
    (void)card(t, r, GW_WARN, "Reconnecting",
               "The connection was lost. The session goes on, on the server, and comes back here by itself. Nothing can be sent until then.",
               NULL, "");
}
