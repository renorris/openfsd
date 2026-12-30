/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The server for the bench: see desk.h. */
#include "desk.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "client/internal.h"
#include "gui/sbxtry.h"
#include "gui/sbxview.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/navdata.h"
#include "sweatbox/sim.h"
#include "sweatbox/wind.h"

v2_sbx_server desk_server;
v2_sbx_session desk_session[8];
int desk_sessions;
uint32_t desk_current;
v2_sbx_aircraft desk_ac[DESK_AC];
int desk_nac;
v2_sbx_file desk_file[32];
int desk_files;
static struct { char callsign[16]; int squawk, temp_ft; } entered; /* by a controller, in a program of their own */
int desk_retries, desk_supported, desk_silent, desk_slow, desk_old, desk_hold, desk_flood, desk_full;
static int aircraft_in;       /* frames until they are sent */

static struct v2c client;
static int tell, reset_ac;
static char sent[512][V2_SBX_LINE_MAX + 32];
static int nsent;
static char refuse_word[32], refuse_why[200];

typedef struct {
    uint32_t id;
    uint64_t aircraft;
    char line[V2_SBX_LINE_MAX + 1];
} asked;
static asked inbox[64];
static int ninbox;
typedef struct {
    uint32_t id;
    int kind;
    uint64_t aircraft;
    char text[400];
} said;
static said outbox[256];
static int noutbox;
/* The library's contents, and what was asked for and has yet to be sent. */
static struct {
    int kind;
    char name[V2_SBX_FILENAME_MAX + 1];
    char *p;
    size_t n;
} shelf[16];
static int nshelf;
static struct {
    uint32_t id;
    int shelf;                 /* < 0: there is no such file */
} wanted[8];
static int nwanted;
static uint64_t told_gone[DESK_AC];
static int ngone;
static buf live;               /* the airport of the session joined, as a file */
static int tell_live;
static buf live_nav;           /* its navigation data, as a file: nothing of it when it is private */
static int tell_nav;
static sbx_sim *sim;           /* desk_fly: the real one flies */
static double sim_at, sim_told, sim_speed;
static uint32_t say_id;
static int said_lines;

/* ---- what client/sweatbox.c wants of the client core ---- */

v2c *desk_client(void) { return &client; }
uint32_t desk_net_ms(void) { return 4294960000u + (uint32_t)(bn_now * 1000.0); } /* over 2^32 soon */
uint64_t v2c_server_caps(const v2c *c)
{
    (void)c;
    return desk_supported ? V2_CAP_SWEATBOX : 0u;
}
int v2c_online(const v2c *c)
{
    (void)c;
    return 1;
}
size_t tp_conn_stream_pending(const tp_conn *c)
{
    (void)c;
    return 0;
}

static const v2_sbx_aircraft *by_id(uint64_t id)
{
    int i;
    for (i = 0; i < desk_nac; i++)
        if (desk_ac[i].session == id)
            return &desk_ac[i];
    return NULL;
}

static void note(uint64_t aircraft, const char *line)
{
    const v2_sbx_aircraft *a = by_id(aircraft);
    char *z = sent[nsent % 512];
    snprintf(z, sizeof sent[0], "%s%s%s", aircraft ? (a != NULL ? a->callsign : "?") : "", aircraft ? ": " : "", line);
    nsent++;
}

static int on_shelf(int kind, slice name)
{
    int i;
    for (i = 0; i < nshelf; i++)
        if (shelf[i].kind == kind && slice_eq_cstr(name, shelf[i].name))
            return i;
    return -1;
}

static unsigned saves;

void desk_shelve(int kind, const char *name, const char *p, size_t n)
{
    int i = on_shelf(kind, slice_cstr(name));
    if (i < 0) {
        CHECK(nshelf < 16);
        i = nshelf++;
        shelf[i].kind = kind;
        shelf[i].p = NULL;
        gw_copy(shelf[i].name, sizeof shelf[i].name, name);
    }
    free(shelf[i].p);
    shelf[i].p = malloc(n + 1u);
    memcpy(shelf[i].p, p, n);
    shelf[i].n = n;
    for (i = 0; i < desk_files; i++)
        if (desk_file[i].kind == kind && strcmp(desk_file[i].name, name) == 0)
            break;
    if (i == desk_files) {
        memset(&desk_file[i], 0, sizeof desk_file[i]);
        desk_file[i].kind = (uint8_t)kind;
        gw_copy(desk_file[i].name, sizeof desk_file[i].name, name);
        gw_copy(desk_file[i].owner, sizeof desk_file[i].owner, "SBX1");
        desk_file[i].mine = 1;
        desk_file[i].owner_cid = DESK_CID;
        desk_files++;
    }
    desk_file[i].size = (uint32_t)n;
    if (kind == V2_SBX_F_NAVDATA) { /* what the file says of itself */
        const sbx_nav *nav = NULL;
        sbx_nav_about about;
        char err[200];
        if (sbx_nav_read(slice_make(p, n), &nav, 0, err, sizeof err) == 0) {
            sbx_nav_get_about(nav, &about);
            gw_copy(desk_file[i].icao, sizeof desk_file[i].icao, about.icao);
            gw_copy(desk_file[i].cycle, sizeof desk_file[i].cycle, about.cycle);
            gw_copy(desk_file[i].from, sizeof desk_file[i].from, about.from);
            gw_copy(desk_file[i].to, sizeof desk_file[i].to, about.to);
            gw_copy(desk_file[i].source, sizeof desk_file[i].source, about.source);
        }
        sbx_nav_drop(nav);
    }
    desk_file[i].changed = 1798700000u + 60u * ++saves; /* a minute later than the last one */
    tell = 1;
}

const char *desk_shelf(int kind, const char *name, size_t *n)
{
    int i = on_shelf(kind, slice_cstr(name));
    *n = i < 0 ? 0 : shelf[i].n;
    return i < 0 ? NULL : shelf[i].p;
}

/* A piece of a file the window sends: the first one makes room for all of it. */
static void shelve_piece(const v2_sweatbox_file *f)
{
    static char *p;
    static size_t have;
    char name[V2_SBX_FILENAME_MAX + 1];
    if (f->offset == 0) {
        free(p);
        p = malloc((size_t)f->total + 1u);
        have = 0;
    }
    CHECK(p != NULL && f->offset == have && have + f->data.n <= f->total);
    if (p == NULL || f->offset != have || have + f->data.n > f->total)
        return;
    memcpy(p + have, f->data.p, f->data.n);
    have += f->data.n;
    if (have == f->total) {
        snprintf(name, sizeof name, "%.*s", (int)f->name.n, f->name.p);
        desk_shelve(f->kind, name, p, have);
    }
}

int v2c_send(v2c *c, v2_msg *m)
{
    (void)c;
    if (desk_full && m->type == V2_MSG_SWEATBOX_FILE && m->u.sbx_file.op == V2_SBX_OP_PUT)
        return -1;
    if (m->type == V2_MSG_SWEATBOX_COMMAND && ninbox < 64) {
        asked *a = &inbox[ninbox++];
        size_t n = m->u.sbx_command.line.n;
        a->id = m->u.sbx_command.id;
        a->aircraft = m->u.sbx_command.aircraft;
        n = n < V2_SBX_LINE_MAX ? n : V2_SBX_LINE_MAX;
        memcpy(a->line, m->u.sbx_command.line.p, n);
        a->line[n] = '\0';
        if (strncmp(a->line, "watch", 5) != 0)
            note(a->aircraft, a->line);
    } else if (m->type == V2_MSG_SWEATBOX_FILE && ninbox < 64) {
        const v2_sweatbox_file *f = &m->u.sbx_file;
        if (f->op == V2_SBX_OP_GET) {
            char z[80];
            if (nwanted < 8) {
                wanted[nwanted].id = f->id;
                wanted[nwanted++].shelf = on_shelf(f->kind, f->name);
            }
            snprintf(z, sizeof z, "(get) %.*s", (int)f->name.n, f->name.p);
            note(0, z);
            return 0;
        }
        if (refuse_why[0] == '\0' || strcmp(refuse_word, "(put)") != 0)
            shelve_piece(f);
        if (f->op == V2_SBX_OP_PUT && f->offset + f->data.n == f->total) {
            asked *a = &inbox[ninbox++];
            a->id = f->id;
            a->aircraft = 0;
            snprintf(a->line, sizeof a->line, "(put) %s %.*s", f->kind == V2_SBX_F_AIRPORT ? "airport" : f->kind == V2_SBX_F_NAVDATA ? "navdata" : "scenario",
                     (int)f->name.n, f->name.p);
            note(0, a->line);
        }
    }
    return 0;
}

/* ---- the server's side ---- */

int desk_sent(void) { return nsent; }
const char *desk_line(int i)
{
    if (i < 0)
        i += nsent;
    return i < 0 || i >= nsent ? "" : sent[i % 512];
}
const char *desk_last(void) { return desk_line(-1); }
void desk_tell(void) { tell = 1; }

void desk_refuse(const char *word, const char *why)
{
    gw_copy(refuse_word, sizeof refuse_word, word);
    gw_copy(refuse_why, sizeof refuse_why, why);
}

static void say(uint32_t id, int kind, uint64_t aircraft, const char *text)
{
    said *s;
    if (noutbox == 256)
        return;
    s = &outbox[noutbox++];
    s->id = id;
    s->kind = kind;
    s->aircraft = aircraft;
    gw_copy(s->text, sizeof s->text, text);
}

void desk_say(int kind, uint64_t aircraft, const char *text) { say(0, kind, aircraft, text); }

static v2_sbx_session *current(void)
{
    int i;
    for (i = 0; i < desk_sessions; i++)
        if (desk_session[i].id == desk_current)
            return &desk_session[i];
    return NULL;
}

static void forget(uint64_t id)
{
    int i;
    for (i = 0; i < desk_nac; i++)
        if (desk_ac[i].session == id) {
            memmove(&desk_ac[i], &desk_ac[i + 1], (size_t)(desk_nac - i - 1) * sizeof desk_ac[0]);
            desk_nac--;
            if (ngone < DESK_AC)
                told_gone[ngone++] = id;
            return;
        }
}

void desk_forget(uint64_t id)
{
    forget(id);
    tell = 1;
}

static int begins(const char *z, const char *word)
{
    size_t n = strlen(word);
    return strncmp(z, word, n) == 0 && (z[n] == '\0' || z[n] == ' ');
}

void desk_airport(const sbx_apt *a)
{
    buf_free(&live);
    buf_init(&live, SBX_FILE_MAX);
    if (a != NULL)
        CHECK(sbx_airport_write(a, &live) == 0);
    tell_live = 1;
}

/* The session's navigation data from now on: that file of the library, "" none. 0, or -1: there is no such file. */
int desk_navdata(const char *name, int closed)
{
    v2_sbx_session *s = current();
    sbx_nav_about about;
    const sbx_nav *nav = NULL;
    size_t n = 0;
    const char *p = name[0] != '\0' ? desk_shelf(V2_SBX_F_NAVDATA, name, &n) : NULL;
    char err[200] = "";
    if (s == NULL || (name[0] != '\0' && p == NULL))
        return -1;
    memset(&about, 0, sizeof about);
    if (p != NULL) {
        CHECK(sbx_nav_read(slice_make(p, n), &nav, 0, err, sizeof err) == 0);
        if (nav == NULL)
            return -1;
        sbx_nav_get_about(nav, &about);
    }
    if (sim != NULL)
        sbx_sim_set_nav(sim, nav, name);
    sbx_nav_drop(nav);
    gw_copy(s->navdata, sizeof s->navdata, closed ? "" : name); /* its name is for its owner */
    gw_copy(s->nav_cycle, sizeof s->nav_cycle, about.cycle);
    gw_copy(s->nav_to, sizeof s->nav_to, about.to);
    s->nav_private = closed != 0;
    buf_free(&live_nav);
    buf_init(&live_nav, V2_SBX_NAVDATA_MAX);
    if (p != NULL && !closed)
        buf_put(&live_nav, p, n);
    tell_nav = tell = 1;
    return 0;
}

static v2_sbx_file file_gone[8]; /* what the window is still to be told */
static int nfile_gone;

static void rm(int kind, const char *name)
{
    int i = on_shelf(kind, slice_cstr(name));
    if (i >= 0) {
        free(shelf[i].p);
        shelf[i] = shelf[--nshelf];
    }
    for (i = 0; i < desk_files; i++)
        if (desk_file[i].kind == kind && strcmp(desk_file[i].name, name) == 0) {
            if (nfile_gone < 8)
                file_gone[nfile_gone++] = desk_file[i];
            tell = 1;
            memmove(&desk_file[i], &desk_file[i + 1], (size_t)(--desk_files - i) * sizeof desk_file[0]);
            break;
        }
}

static int kind_of_word(const char *z)
{
    return begins(z, "airport") ? V2_SBX_F_AIRPORT : begins(z, "scenario") ? V2_SBX_F_SCENARIO
           : begins(z, "navdata") ? V2_SBX_F_NAVDATA : V2_SBX_F_SAVED;
}

/* ---- the real simulation ---- */

static void sim_says(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    (void)ud, (void)khz;
    say(0, kind == SBX_SAY_NOTICE ? V2_SBX_R_NOTICE : V2_SBX_R_REPORT, id ? 1000u + id : 0, text);
}

static void sim_line(void *ctx, const char *line)
{
    char *last = ctx; /* the one before is not the last */
    if (said_lines++ > 0)
        say(say_id, V2_SBX_R_LINE, 0, last);
    gw_copy(last, 400, line);
}

void desk_fly(double speed)
{
    sbx_sim_config c;
    char err[200] = "";
    memset(&c, 0, sizeof c);
    c.seed = 7;
    c.say = sim_says;
    c.real_wind = 1;
    sbx_sim_free(sim);
    sim = sbx_sim_new(&c);
    CHECK(sim != NULL && sbx_sim_set_airport(sim, desk_apt(1), err, sizeof err) == 0);
    if (err[0])
        printf("desk_fly: %s\n", err);
    sim_speed = speed;
    sim_at = sim_told = bn_now;
    desk_nac = 0;
    reset_ac = tell = 1;
}

void desk_lesson(const sbx_apt *a, const sbx_air *air, const char *name, double speed)
{
    v2_sbx_session *s;
    sbx_issues is;
    char err[200] = "";
    desk_fly(speed);
    if ((s = current()) == NULL)
        return;
    CHECK(sbx_sim_set_airport(sim, a, err, sizeof err) == 0);
    if (err[0])
        printf("desk_lesson: %s\n", err);
    sbx_issues_init(&is);
    CHECK(sbx_sim_add_scenario(sim, air, &is) > 0 && is.errors == 0 && is.warnings == 0);
    if (is.n > 0)
        printf("desk_lesson: %s\n", is.v[0].text);
    sbx_issues_free(&is);
    sbx_sim_set_paused(sim, 1);
    gw_copy(s->name, sizeof s->name, name);
    gw_copy(s->icao, sizeof s->icao, a->icao);
    gw_copy(s->airport, sizeof s->airport, a->icao);
    desk_airport(a);
}

sbx_sim *desk_sim(void) { return sim; }

static int whole(double v) { return (int)floor(v + 0.5); }

int64_t desk_unix = 1767268800; /* 2026-01-01 12:00 */

void desk_weather(int lack)
{
    static const unsigned have[SBX_WG_WHAT] = {(1u << SBX_WG_LEVELS) - 1u, (1u << SBX_WG_LEVELS) - 1u, 0};
    sbx_wind_need n;
    unsigned l, i, j, k;
    sbx_sim_wind_source(sim, lack != V2_SBX_WIND_NO_SOURCE);
    sbx_sim_wind_real(sim);
    if (lack == V2_SBX_WIND_LOST)
        sbx_sim_wind_missing(sim);
    if (lack != 0)
        return;
    CHECK(sbx_sim_wind_need(sim, desk_unix, &n) == 1);
    for (k = 0; k < 2; k++) {
        sbx_windgrid *g = sbx_windgrid_new(n.at[k]);
        CHECK(g != NULL);
        for (l = 0; l < SBX_WG_LEVELS; l++)
            for (i = 0; i < SBX_WG_LATS; i++)
                for (j = 0; j < SBX_WG_LONS; j++) {
                    sbx_windgrid_set(g, l, SBX_WG_U, i, j, 8.0 + 5.0 * l);
                    sbx_windgrid_set(g, l, SBX_WG_V, i, j, -4.0);
                }
        CHECK(sbx_windgrid_finish(g, have) == 0);
        sbx_windgrid_set_made(g, desk_unix - 7 * 3600);
        sbx_sim_wind_grid(sim, g);
        sbx_windgrid_drop(g);
    }
    sbx_sim_wind_report(sim, sbx_sim_airport(sim)->icao, slice_cstr("011140Z 28012G24KT 9999 BKN030 09/06 Q1008"), desk_unix);
}

static int32_t desk_since(int64_t at) { return at == 0 ? -1 : (int32_t)((desk_unix - at) / 60); }

/* As src/v2srv/sweatbox_view.c does. */
static void from_wind(v2_sbx_session *s)
{
    sbx_wind_view v;
    size_t i;
    sbx_sim_wind_text(sim, s->wind, sizeof s->wind);
    sbx_sim_wind_view(sim, &v);
    s->wind_base = v.real ? V2_SBX_WIND_REAL : V2_SBX_WIND_NONE;
    s->wind_from = v.ground == SBX_BLOW_HAND ? V2_SBX_WIND_BY_HAND : v.ground == SBX_BLOW_REPORT ? V2_SBX_WIND_REPORT : v.ground ? V2_SBX_WIND_ESTIMATE : 0;
    s->wind_lack = (uint8_t)v.lack;
    s->forecast_min = desk_since(v.made);
    s->report_min = desk_since(v.report);
    s->nwind = (uint32_t)v.nrow;
    for (i = 0; i < v.nrow; i++) {
        s->aloft[i].ft = (uint32_t)v.row[i].ft;
        s->aloft[i].dir = (uint32_t)v.row[i].dir;
        s->aloft[i].kt = (uint32_t)v.row[i].kt;
        s->aloft[i].hand = v.row[i].hand != 0;
    }
}

static void from_sim(void)
{
    v2_sbx_session *s = current();
    sbx_sim_state st;
    size_t i;
    int k, next = 0;
    if (s == NULL)
        return;
    sbx_sim_get_state(sim, &st);
    s->paused = st.paused != 0;
    s->elapsed_s = st.elapsed_ms / 1000u;
    from_wind(s);
    s->arrivals = st.arrivals;
    s->departures = st.departures;
    s->spacing = st.spacing != 0;
    s->delete_parked = st.delete_parked != 0;
    s->reports = st.reports != 0;
    s->taxi_kt = (uint32_t)st.taxi_kt;
    s->waiting = (uint32_t)sbx_sim_waiting(sim, &next);
    s->next_s = (uint32_t)next;
    s->rewind_s = s->elapsed_s > SBX_REWIND_S ? SBX_REWIND_S : s->elapsed_s;
    for (k = desk_nac - 1; k >= 0; k--)
        if (sbx_sim_get(sim, (uint32_t)(desk_ac[k].session - 1000u)) == NULL && ngone < DESK_AC)
            told_gone[ngone++] = desk_ac[k].session;
    desk_nac = 0;
    for (i = 0; i < sbx_sim_count(sim) && desk_nac < DESK_AC; i++) {
        const sbx_ac *a = sbx_sim_at(sim, i);
        v2_sbx_aircraft *o = &desk_ac[desk_nac++];
        double var = sbx_sim_airport(sim)->magvar;
        memset(o, 0, sizeof *o);
        o->session = 1000u + a->id;
        gw_copy(o->callsign, sizeof o->callsign, a->callsign);
        gw_copy(o->type, sizeof o->type, a->type);
        o->engine = (uint8_t)a->engine;
        o->weight = (uint8_t)a->weight;
        o->rules = (uint8_t)a->rules;
        gw_copy(o->dep, sizeof o->dep, a->dep);
        gw_copy(o->arr, sizeof o->arr, a->arr);
        o->cruise_ft = (uint32_t)a->cruise_ft;
        gw_copy(o->route, sizeof o->route, a->route);
        gw_copy(o->route_rest, sizeof o->route_rest, a->route + strlen(o->route));
        o->rerouted = a->rerouted != 0;
        gw_copy(o->remarks, sizeof o->remarks, a->remarks);
        o->squawk = (uint32_t)a->squawk;
        o->xpdr = (uint8_t)a->xpdr;
        o->lat_e7 = (int32_t)(a->pos.lat * 1e7);
        o->lon_e7 = (int32_t)(a->pos.lon * 1e7);
        o->alt_ft = whole(a->alt_ft);
        o->vs_fpm = whole(a->vs_fpm);
        o->gs_kt = (uint32_t)whole(a->gs_kt);
        o->ias_kt = a->on_ground ? 0 : (uint32_t)whole(a->ias_kt);
        o->hdg = (uint32_t)(whole(a->hdg + var + 360.0) % 360);
        o->track = (uint32_t)(whole(a->track + 360.0) % 360);
        o->on_ground = a->on_ground != 0;
        o->st = (uint8_t)a->st;
        gw_copy(o->status, sizeof o->status, a->status);
        gw_copy(o->todo, sizeof o->todo, a->todo);
        gw_copy(o->runway, sizeof o->runway, a->runway);
        gw_copy(o->hold_short, sizeof o->hold_short, a->hold_short);
        gw_copy(o->on, sizeof o->on, a->on);
        o->want_hdg = a->want_hdg < 0 ? -1 : whole(a->want_hdg);
        o->want_alt = a->want_alt < 0 ? -1 : whole(a->want_alt);
        o->want_kt = a->want_kt < 0 ? -1 : whole(a->want_kt);
        o->landing = (uint8_t)a->landing;
        o->cleared_takeoff = a->cleared_takeoff != 0;
        o->traffic = a->traffic;
        o->helo = a->engine == 'H';
        o->way = a->way;
        o->way_ft = (uint32_t)whole(a->way_ft);
        o->way_held = a->way_held;
        o->fms = a->fms;
        o->fms_leg = a->fms != 0 ? a->fms_leg : -1;
        o->lnav = (uint8_t)a->lnav;
        o->vnav = (uint8_t)a->vnav;
        gw_copy(o->next, sizeof o->next, a->next);
        o->next_nm10 = a->fms == 0 || a->next_nm < 0 ? -1 : whole(a->next_nm * 10.0);
        o->next_s = a->fms == 0 || a->next_s < 0 ? -1 : whole(a->next_s);
        gw_copy(o->approach, sizeof o->approach, a->approach);
        o->app_cleared = (uint8_t)a->app_cleared;
        o->missed = a->missed != 0;
        gw_copy(o->exit, sizeof o->exit, a->exit);
        o->exit_side = a->exit_side;
        o->waits = (uint8_t)a->waits;
        o->waits_s = a->waits == SBX_WAITS_NO ? -1 : (int32_t)a->waits_s;
        gw_copy(o->behind, sizeof o->behind, a->behind);
        o->cleared_land = a->cleared_land != 0;
        o->sid_top = (uint32_t)whole(a->sid_top);
        o->sid_top_by = (uint8_t)a->sid_top_by;
        gw_copy(o->contact, sizeof o->contact, a->contact);
        if (desk_old) /* V2_SBX_CLR_OLD */
            continue;
        o->clearance = a->clearance == SBX_CLR_NEEDS_NONE ? V2_SBX_CLR_NONE : a->clearance == SBX_CLR_WAITS ? V2_SBX_CLR_WAITS : V2_SBX_CLR_GIVEN;
        gw_copy(o->clr, sizeof o->clr, a->clr);
        if (strcmp(entered.callsign, a->callsign) == 0) {
            o->atc_squawk = (uint32_t)entered.squawk;
            o->atc_temp_ft = (uint32_t)entered.temp_ft;
        }
    }
}

void desk_entered(const char *callsign, int squawk, int temp_ft)
{
    gw_copy(entered.callsign, sizeof entered.callsign, callsign);
    entered.squawk = squawk;
    entered.temp_ft = temp_ft;
}

/* Its flight plan and the line it will fly, as the server puts them into records. */
static int plan_from_sim(uint64_t session, v2_sbx_fms *f, v2_sbx_fms_line *l)
{
    static sbx_fms w;
    size_t i;
    if (sim == NULL || !sbx_sim_fms(sim, (uint32_t)(session - 1000u), &w))
        return 0;
    if (f != NULL) {
        sbt_plan(&w, f);
        f->session = session;
        return 1;
    }
    memset(l, 0, sizeof *l);
    l->session = session;
    l->fms = w.no;
    for (i = 0; i < w.npt && i < V2_SBX_FMS_POINTS; i++) {
        l->point[i].lat_e7 = (int32_t)(w.pt[i].lat * 1e7);
        l->point[i].lon_e7 = (int32_t)(w.pt[i].lon * 1e7);
    }
    l->npoint = (uint32_t)i;
    return 1;
}

static uint32_t way_points(const sbx_way *w, v2_sbx_point *p, v2_sbx_hold *h, uint32_t *nhold)
{
    size_t i;
    for (i = 0; i < w->npt; i++) {
        p[i].lat_e7 = (int32_t)(w->pt[i].lat * 1e7);
        p[i].lon_e7 = (int32_t)(w->pt[i].lon * 1e7);
    }
    for (i = 0; i < w->nhold; i++) {
        h[i].at = (uint32_t)w->hold[i].at;
        gw_copy(h[i].name, sizeof h[i].name, w->hold[i].name);
    }
    *nhold = (uint32_t)w->nhold;
    return (uint32_t)w->npt;
}

static int route_from_sim(uint64_t session, v2_sbx_route *o)
{
    static sbx_way w;
    const uint32_t id = (uint32_t)(session - 1000u);
    if (sim == NULL)
        return 0;
    memset(o, 0, sizeof *o);
    o->session = session;
    if (sbx_sim_way(sim, id, &w)) {
        o->way = w.no;
        o->length_ft = (uint32_t)whole(w.length_ft);
        o->back = (uint32_t)w.back;
        o->push = w.push != 0;
        o->npoint = way_points(&w, o->point, o->hold, &o->nhold);
    }
    if (!desk_old && sbx_sim_then(sim, id, &w)) {
        o->then_back = (uint32_t)w.back;
        o->nthen = way_points(&w, o->then, o->then_hold, &o->nthen_hold);
    }
    return o->way != 0 || o->nthen > 0;
}

/* The one that was sent for that aircraft last, by its place on the list? It is, from now on. NULL: it has none. */
static int same_route(int i, const v2_sbx_route *r)
{
    static v2_sbx_route was[DESK_AC];
    if (r == NULL) {
        memset(&was[i], 0, sizeof was[i]);
        return 1;
    }
    if (memcmp(&was[i], r, sizeof *r) == 0)
        return 1;
    was[i] = *r;
    return 0;
}

/* What the server gives to the simulation; the rest is the desk's. */
static int obey_sim(const asked *a)
{
    const sbx_cmd *c = sbx_cmd_find(a->line, strcspn(a->line, " "));
    char last[400] = "";
    int r;
    if (sim == NULL || c == NULL || (c->flags & SBX_C_DESK))
        return 0;
    say_id = a->id;
    said_lines = 0;
    r = sbx_sim_command(sim, a->aircraft ? (uint32_t)(a->aircraft - 1000u) : 0, a->line, sim_line, last);
    say(a->id, r == 0 ? V2_SBX_R_OK : V2_SBX_R_ERROR, a->aircraft, last);
    from_sim();
    tell = 1;
    return 1;
}

/* A session of ours, joined. */
static v2_sbx_session *begin_session(const char *name)
{
    v2_sbx_session *s;
    if (desk_sessions == 8)
        return NULL;
    s = &desk_session[desk_sessions++];
    memset(s, 0, sizeof *s);
    s->id = (uint32_t)desk_sessions + 10u;
    s->freq_khz = 199998 - (uint32_t)desk_sessions;
    gw_copy(s->name, sizeof s->name, name[0] != '\0' ? name : "Session");
    gw_copy(s->owner, sizeof s->owner, "SBX1");
    s->mine = 1;
    desk_current = s->id;
    desk_nac = 0;
    reset_ac = 1;
    return s;
}

static void obey(const asked *a)
{
    v2_sbx_session *s = current();
    if (refuse_why[0] && (refuse_word[0] == '\0' || begins(a->line, refuse_word))) {
        say(a->id, V2_SBX_R_ERROR, a->aircraft, refuse_why);
        refuse_why[0] = '\0';
        return;
    }
    if (obey_sim(a))
        return;
    tell = 1;
    if (begins(a->line, "watch"))
        reset_ac = tell_live = tell_nav = 1;
    else if (strcmp(a->line, "p") == 0 && s != NULL)
        s->paused = 1;
    else if (strcmp(a->line, "un") == 0 && s != NULL)
        s->paused = 0;
    else if (strcmp(a->line, "sweatbox on") == 0)
        desk_server.enabled = 1;
    else if (strcmp(a->line, "sweatbox off") == 0)
        desk_server.enabled = 0, desk_current = 0, desk_sessions = 0, desk_nac = 0, reset_ac = 1;
    else if (begins(a->line, "open")) {
        if (begin_session(a->line[4] ? a->line + 5 : "") != NULL)
            say(a->id, V2_SBX_R_LINE, 0, "Session 11 is open: Session. Its frequency is 136.975. Next: airport NAME");
    } else if (begins(a->line, "join")) {
        desk_current = (uint32_t)(a->line[5] - '0') + (a->line[6] ? 0u : 0u);
        reset_ac = 1;
    } else if (strcmp(a->line, "leave") == 0)
        desk_current = 0, desk_nac = 0, reset_ac = 1;
    else if (strcmp(a->line, "close") == 0 && s != NULL) {
        *s = desk_session[--desk_sessions];
        desk_current = 0, desk_nac = 0, reset_ac = 1;
    } else if ((begins(a->line, "airport") || begins(a->line, "scenario") || begins(a->line, "resume")) &&
               strchr(a->line, ' ') != NULL &&
               (s != NULL || (s = begin_session(strchr(a->line, ' ') + 1)) != NULL)) { /* each opens one if there is none */
        const char *name = strchr(a->line, ' ') + 1;
        if (a->line[0] == 'a' || s->icao[0] == '\0') {
            gw_copy(s->airport, sizeof s->airport, a->line[0] == 'a' ? name : "EIZZ");
            gw_copy(s->icao, sizeof s->icao, "EIZZ");
            desk_airport(desk_apt(1));
        }
        if (a->line[0] != 'a') {
            s->paused = 1;
            say(a->id, V2_SBX_R_LINE, 0, "It is paused; go on with: un");
        }
    } else if (begins(a->line, "navdata")) {
        if (desk_navdata(strcmp(a->line, "navdata off") == 0 || a->line[7] == '\0' ? "" : a->line + 8, 0) != 0) {
            say(a->id, V2_SBX_R_ERROR, 0, "There is no such file.");
            return;
        }
    } else if (begins(a->line, "share navdata") || begins(a->line, "unshare navdata")) {
        const char *name = strstr(a->line, "navdata ");
        int i;
        for (i = 0; name != NULL && i < desk_files; i++)
            if (desk_file[i].kind == V2_SBX_F_NAVDATA && strcmp(desk_file[i].name, name + 8) == 0)
                desk_file[i].shared = a->line[0] == 's';
    } else if (begins(a->line, "rm")) {
        const char *name = strchr(a->line + 3, ' ');
        rm(kind_of_word(a->line + 3), name != NULL ? name + 1 : "");
    } else if (begins(a->line, "save"))
        desk_shelve(V2_SBX_F_SAVED, a->line + 5, "", 0);
    else if (s != NULL && begins(a->line, "spacing"))
        s->spacing = strcmp(a->line, "spacing on") == 0;
    else if (s != NULL && begins(a->line, "autodel"))
        s->delete_parked = strcmp(a->line, "autodel on") == 0;
    else if (s != NULL && begins(a->line, "reports"))
        s->reports = strcmp(a->line, "reports on") == 0;
    else if (s != NULL && begins(a->line, "taxispeed"))
        s->taxi_kt = (uint32_t)strtoul(a->line + 9, NULL, 10); /* "normal": 0 */
    else if (begins(a->line, "sweatbox rating"))
        desk_server.min_rating = (uint8_t)(a->line[16] - '0');
    else if (strcmp(a->line, "del") == 0)
        forget(a->aircraft);
    else if (strcmp(a->line, "delall") == 0)
        while (desk_nac > 0)
            forget(desk_ac[0].session);
    say(a->id, V2_SBX_R_OK, a->aircraft, "");
}

static v2_msg state;
static buf body;

static void flush(sbw *w)
{
    v2c_event e;
    if (body.len == 0)
        return;
    v2_msg_init(&state, V2_MSG_SWEATBOX_STATE);
    state.u.sbx_state.body = slice_make(body.p, body.len);
    memset(&e, 0, sizeof e);
    e.type = V2C_EV_MESSAGE;
    e.msg = &state;
    sbw_event(w, &client, &e);
    body.len = 0;
}

static void file(sbw *w, uint32_t id, int op, int kind, const char *name, const char *p, size_t n)
{
    v2_msg m;
    v2c_event e;
    size_t at = 0;
    memset(&e, 0, sizeof e);
    e.type = V2C_EV_MESSAGE;
    e.msg = &m;
    do {
        size_t k = n - at > V2_SBX_BODY_MAX ? V2_SBX_BODY_MAX : n - at;
        v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
        m.u.sbx_file.id = id;
        m.u.sbx_file.op = (uint8_t)op;
        m.u.sbx_file.kind = (uint8_t)kind;
        m.u.sbx_file.name = slice_cstr(name);
        m.u.sbx_file.total = (uint32_t)n;
        m.u.sbx_file.offset = (uint32_t)at;
        m.u.sbx_file.data = k > 0 ? slice_make(p + at, k) : slice_make("", 0);
        sbw_event(w, &client, &e);
        at += k;
    } while (at < n);
}

static void put(sbw *w, const v2_sbx_record *r)
{
    if (v2_sbx_put(&body, r) != 0) {
        flush(w);
        CHECK(v2_sbx_put(&body, r) == 0);
    }
}

void desk_step(sbw *w, int first)
{
    v2_sbx_record r;
    v2c_event e;
    v2_msg m;
    int i, due;
    memset(&e, 0, sizeof e);
    if (first) {
        e.type = V2C_EV_ONLINE;
        sbw_event(w, &client, &e);
    }
    if (desk_silent) {
        ninbox = 0;
        return;
    }
    if (desk_hold)
        return;
    due = tell;
    tell = 0;
    for (i = 0; i < ninbox; i++)
        obey(&inbox[i]);
    ninbox = 0;
    if (sim != NULL) {
        for (; sim_at + SBX_STEP_MS / 1000.0 / sim_speed <= bn_now; sim_at += SBX_STEP_MS / 1000.0 / sim_speed)
            sbx_sim_step(sim);
        if (bn_now - sim_told >= 1.0 / (sim_speed > 5.0 ? 5.0 : 1.0)) {
            sim_told = bn_now;
            from_sim();
            tell = 1;
        }
    }
    for (i = 0; i < nwanted; i++) {
        int k = wanted[i].shelf;
        if (k >= 0)
            file(w, wanted[i].id, V2_SBX_OP_DATA, shelf[k].kind, shelf[k].name, shelf[k].p, shelf[k].n);
        say(wanted[i].id, k >= 0 ? V2_SBX_R_OK : V2_SBX_R_ERROR, 0, k >= 0 ? "" : "There is no such file.");
    }
    nwanted = 0;
    if (aircraft_in > 0 && --aircraft_in == 0)
        tell = 1;
    /* as the server does it: the answers at once, and what they changed a moment later */
    for (i = 0; i < noutbox; i++) {
        v2_msg_init(&m, V2_MSG_SWEATBOX_REPLY);
        m.u.sbx_reply.id = outbox[i].id;
        m.u.sbx_reply.kind = (uint8_t)outbox[i].kind;
        m.u.sbx_reply.aircraft = outbox[i].aircraft;
        m.u.sbx_reply.text = slice_cstr(outbox[i].text);
        e.type = V2C_EV_MESSAGE;
        e.msg = &m;
        sbw_event(w, &client, &e);
    }
    for (; noutbox > 0 && desk_flood > 0; desk_flood--) {
        v2_msg_init(&m, V2_MSG_SWEATBOX_REPLY);
        m.u.sbx_reply.kind = V2_SBX_R_REPORT;
        m.u.sbx_reply.text = slice_cstr("ready to taxi");
        e.type = V2C_EV_MESSAGE;
        e.msg = &m;
        sbw_event(w, &client, &e);
    }
    noutbox = 0;
    if (due && desk_supported) {
        if (body.p == NULL)
            buf_init(&body, V2_SBX_BODY_MAX);
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_SERVER;
        r.u.server = desk_server;
        put(w, &r);
        if (desk_server.enabled && desk_server.may_operate) {
            for (i = 0; i < desk_sessions; i++) {
                r.kind = V2_SBX_K_SESSION;
                r.u.session = desk_session[i];
                r.u.session.aircraft = desk_session[i].id == desk_current ? (uint32_t)desk_nac : 3u;
                put(w, &r);
            }
            r.kind = V2_SBX_K_CURRENT;
            r.u.id = desk_current;
            put(w, &r);
            if (reset_ac) {
                r.kind = V2_SBX_K_RESET;
                put(w, &r);
            }
            for (i = 0; i < ngone; i++) {
                r.kind = V2_SBX_K_GONE;
                r.u.gone = told_gone[i];
                put(w, &r);
            }
            if (reset_ac && desk_slow)
                aircraft_in = desk_slow;
            for (i = 0; i < desk_nac && aircraft_in == 0; i++) {
                const int has = route_from_sim(desk_ac[i].session, &r.u.route), same = same_route(i, has ? &r.u.route : NULL);
                if (has && (reset_ac || !same)) {
                    r.kind = V2_SBX_K_ROUTE; /* first, and only another one: as the server does it */
                    put(w, &r);
                }
                r.kind = V2_SBX_K_AIRCRAFT;
                r.u.ac = desk_ac[i];
                put(w, &r);
                if (desk_ac[i].fms != 0 && plan_from_sim(desk_ac[i].session, &r.u.fms, NULL)) {
                    r.kind = V2_SBX_K_FMS;
                    put(w, &r);
                    (void)plan_from_sim(desk_ac[i].session, NULL, &r.u.line);
                    r.kind = V2_SBX_K_FMS_LINE;
                    put(w, &r);
                }
            }
            for (i = 0; i < nfile_gone; i++) {
                r.kind = V2_SBX_K_FILE_GONE;
                r.u.file = file_gone[i];
                put(w, &r);
            }
            for (i = 0; i < desk_files; i++) {
                r.kind = V2_SBX_K_FILE;
                r.u.file = desk_file[i];
                put(w, &r);
            }
        }
        ngone = nfile_gone = 0;
        reset_ac = 0;
        flush(w);
        if (tell_live && desk_server.enabled && desk_server.may_operate)
            file(w, 0, V2_SBX_OP_LIVE, V2_SBX_F_AIRPORT, "", live.p, desk_current ? live.len : 0);
        tell_live = 0;
        if (tell_nav && desk_server.enabled && desk_server.may_operate)
            file(w, 0, V2_SBX_OP_LIVE, V2_SBX_F_NAVDATA, "", live_nav.p, desk_current ? live_nav.len : 0);
        tell_nav = 0;
    }
}

void desk_reset(void)
{
    memset(&client, 0, sizeof client);
    memset(&desk_server, 0, sizeof desk_server);
    desk_server.enabled = desk_server.may_operate = desk_server.may_admin = 1;
    desk_server.min_rating = 8;
    desk_server.max_sessions = 8;
    desk_server.max_aircraft = 200;
    desk_server.max_navdata = V2_SBX_NAVDATA_MAX;
    desk_sessions = desk_nac = desk_files = desk_retries = desk_silent = 0;
    while (nshelf > 0) {
        nshelf--;
        free(shelf[nshelf].p);
        shelf[nshelf].p = NULL;
    }
    desk_current = 0;
    desk_supported = 1;
    ninbox = noutbox = nsent = ngone = nfile_gone = 0;
    refuse_why[0] = '\0';
    tell = reset_ac = 1;
    memset(&entered, 0, sizeof entered);
    nwanted = desk_slow = desk_old = desk_hold = desk_flood = desk_full = aircraft_in = 0;
    sbx_sim_free(sim);
    sim = NULL;
    desk_airport(NULL);
    buf_free(&live_nav);
    tell_nav = 1;
}

/* ---- the airport ---- */

static sbv_plane plane;
static int have_plane;

sbx_pt desk_at(double e, double n)
{
    sbx_pt mid;
    sbv_xy p;
    if (!have_plane) {
        mid.lat = 53.42;
        mid.lon = -6.27;
        sbv_plane_at(&plane, mid);
        have_plane = 1;
    }
    p.x = e;
    p.y = n;
    return sbv_from(&plane, p);
}

static sbx_surface *surface(sbx_apt *a, sbx_kind kind, const char *name, const char *name2, const double *xy, size_t n)
{
    sbx_surface *s;
    size_t i;
    a->s = realloc(a->s, (a->ns + 1u) * sizeof *a->s);
    s = &a->s[a->ns++];
    a->caps = a->ns;
    memset(s, 0, sizeof *s);
    s->kind = kind;
    gw_copy(s->name, sizeof s->name, name);
    gw_copy(s->name2, sizeof s->name2, name2);
    s->pt = malloc(n * sizeof *s->pt);
    s->npt = s->cappt = n;
    for (i = 0; i < n; i++)
        s->pt[i] = desk_at(xy[2u * i], xy[2u * i + 1u]);
    return s;
}

static void ring(sbx_apt *a, const double *xy, size_t n, int hole)
{
    size_t i;
    a->ring = realloc(a->ring, (a->nring + 1u) * sizeof *a->ring);
    a->ring[a->nring].pt = malloc(n * sizeof(sbx_pt));
    a->ring[a->nring].npt = n;
    a->ring[a->nring].hole = hole;
    a->ring[a->nring].extra = NULL;
    for (i = 0; i < n; i++)
        a->ring[a->nring].pt[i] = desk_at(xy[2u * i], xy[2u * i + 1u]);
    a->nring++;
}

#define N(a) (sizeof(a) / sizeof(a)[0] / 2u)

const sbx_apt *desk_apt(int rich)
{
    static sbx_apt apt[2];
    static int made[2];
    sbx_apt *a = &apt[rich != 0];
    static const double north[] = {-5200, 2600, -3000, 2600, -1000, 2600, 1500, 2600, 3500, 2600, 5000, 2600};
    static const double south[] = {-4000, -2800, -1500, -2800, 1000, -2800, 3000, -2800, 4500, -2800};
    static const double cross[] = {2300, 4200, 1900, 2600, 1650, 1700, 900, -1100, 500, -2800, 300, -3700};
    static const double ta[] = {-5200, 1700, -3000, 1700, -1000, 1700, 1650, 1700, 3500, 1700, 5000, 1700};
    static const double ta1[] = {-5200, 2600, -5200, 1700}, ta2[] = {5000, 2600, 5000, 1700}, te[] = {-3000, 2600, -3000, 1700},
                        tf[] = {-1000, 2600, -1000, 1700}, tg[] = {3500, 2600, 3500, 1700};
    static const double tb[] = {-4000, -1900, -1500, -1900, 700, -1900, 1000, -1900, 3000, -1900, 4500, -1900};
    static const double tb1[] = {-4000, -2800, -4000, -1900}, tb2[] = {4500, -2800, 4500, -1900}, tb3[] = {-1500, -2800, -1500, -1900},
                        tb4[] = {3000, -2800, 3000, -1900};
    static const double tk[] = {-1500, -1900, -1700, -1000, -1700, 0, -1500, 900, -1000, 1700}, tk2[] = {-1700, 0, -900, 300, -200, 900, -1000, 1700};
    static const double tl[] = {3000, -1900, 2700, -300, 2500, 900, 3500, 1700};
    static const double outline[] = {-5400, 1500, -5400, 2750, 5150, 2750, 5150, 1500, 3900, 1500, 2850, 700, 3300, -1700, 4700, -1700,
                                     4700, -2950, -4200, -2950, -4200, -1700, -3500, -1700, -3400, 800, -2000, 1500};
    static const double grass1[] = {-4900, 1850, -4900, 2450, -3150, 2450, -3150, 1850}, grass2[] = {-2850, 1850, -2850, 2450, -1150, 2450, -1150, 1850},
                        grass3[] = {-850, 1850, -850, 2450, 1700, 2450, 1550, 1850}, grass4[] = {2000, 1850, 2150, 2450, 3350, 2450, 3350, 1850},
                        grass5[] = {-3800, -2650, -3800, -2050, -1650, -2050, -1650, -2650}, grass6[] = {-1350, -2650, -1350, -2050, 450, -2050, 350, -2650},
                        grass7[] = {-1400, 700, -1200, -1700, 550, -1700, 1400, 1500, 0, 1500, -100, 900, -800, 100};
    sbx_surface *s;
    int i;
    char name[8];
    if (made[rich != 0])
        return a;
    made[rich != 0] = 1;
    memset(a, 0, sizeof *a);
    gw_copy(a->icao, sizeof a->icao, "EIZZ");
    a->magvar = 3.0;
    a->field_ft = 240;
    a->pattern_ft = 1240;
    a->pattern_nm = 1;
    s = surface(a, SBX_RUNWAY, "10L", "28R", north, N(north));
    if (rich)
        s->width_ft = 200, s->have_displaced = 1, s->displaced_ft[0] = 800;
    s = surface(a, SBX_RUNWAY, "10R", "28L", south, N(south));
    if (rich)
        s->width_ft = 150;
    s = surface(a, SBX_RUNWAY, "19", "01", cross, N(cross));
    if (rich)
        s->width_ft = 100;
    surface(a, SBX_TAXIWAY, "A", "", ta, N(ta));
    surface(a, SBX_TAXIWAY, "A1", "", ta1, N(ta1));
    surface(a, SBX_TAXIWAY, "A2", "", ta2, N(ta2));
    surface(a, SBX_TAXIWAY, "E", "", te, N(te));
    surface(a, SBX_TAXIWAY, "F", "", tf, N(tf));
    surface(a, SBX_TAXIWAY, "G", "", tg, N(tg));
    surface(a, SBX_TAXIWAY, "B", "", tb, N(tb));
    surface(a, SBX_TAXIWAY, "B1", "", tb1, N(tb1));
    surface(a, SBX_TAXIWAY, "B2", "", tb2, N(tb2));
    surface(a, SBX_TAXIWAY, "B3", "", tb3, N(tb3));
    surface(a, SBX_TAXIWAY, "B4", "", tb4, N(tb4));
    surface(a, SBX_TAXIWAY, "K", "", tk, N(tk));
    surface(a, SBX_TAXIWAY, rich ? "K" : "K1", "", tk2, N(tk2));
    surface(a, SBX_TAXIWAY, "L", "", tl, N(tl));
    for (i = 0; i < 9; i++) { /* a pier of stands */
        double p[2];
        p[0] = -2050;
        p[1] = -1200 + 220 * i;
        snprintf(name, sizeof name, "%d", 101 + i);
        s = surface(a, SBX_PARKING, name, "", p, 1);
        if (rich)
            s->have_heading = 1, s->heading = 270, s->size = i < 6 ? 'C' : 'D';
        p[0] = -2600;
        snprintf(name, sizeof name, "%d", 201 + i);
        s = surface(a, SBX_PARKING, name, "", p, 1);
        if (rich)
            s->have_heading = 1, s->heading = 90, s->size = i < 6 ? 'C' : 'E';
    }
    for (i = 0; i < 5; i++) {
        double p[2];
        p[0] = 3000 + 100 * i;
        p[1] = 1100 - 160 * i;
        snprintf(name, sizeof name, "GA%d", i + 1);
        surface(a, SBX_PARKING, name, "", p, 1);
    }
    {
        static const struct {
            const char *name, *rwy;
            double x, y;
            int kind;
        } h[] = {{"A1H", "10L", -5200, 2250, SBX_HOLD_RUNWAY}, {"A2H", "28R", 5000, 2250, SBX_HOLD_RUNWAY}, {"EH", "10L", -3000, 2300, SBX_HOLD_RUNWAY},
                 {"FH", "10L", -1000, 2300, SBX_HOLD_ILS}, {"GH", "28R", 3500, 2300, SBX_HOLD_RUNWAY}, {"B1H", "10R", -4000, -2500, SBX_HOLD_RUNWAY},
                 {"B2H", "28L", 4500, -2500, SBX_HOLD_RUNWAY}, {"K9", "", -1700, -500, SBX_HOLD_INTERMEDIATE}};
        for (i = 0; i < (int)(sizeof h / sizeof h[0]); i++) {
            double p[2];
            p[0] = h[i].x;
            p[1] = h[i].y;
            s = surface(a, SBX_HOLD, h[i].name, "", p, 1);
            if (rich) {
                s->hold = h[i].kind;
                gw_copy(s->hold_runway, sizeof s->hold_runway, h[i].rwy);
            }
        }
    }
    if (rich) {
        gw_copy(a->name, sizeof a->name, "Made-up International");
        ring(a, outline, N(outline), 0);
        ring(a, grass1, N(grass1), 1);
        ring(a, grass2, N(grass2), 1);
        ring(a, grass3, N(grass3), 1);
        ring(a, grass4, N(grass4), 1);
        ring(a, grass5, N(grass5), 1);
        ring(a, grass6, N(grass6), 1);
        ring(a, grass7, N(grass7), 1);
        a->nfreq = 2;
        gw_copy(a->freq[0].name, sizeof a->freq[0].name, "Tower");
        a->freq[0].khz = 118600;
        gw_copy(a->freq[1].name, sizeof a->freq[1].name, "Ground");
        a->freq[1].khz = 121800;
    }
    return a;
}

/* ---- aircraft in every state ---- */

v2_sbx_aircraft *desk_find(const char *cs)
{
    int i;
    for (i = 0; i < desk_nac; i++)
        if (strcmp(desk_ac[i].callsign, cs) == 0)
            return &desk_ac[i];
    return NULL;
}

typedef struct {
    const char *cs, *type;
    char engine, weight, rules;
    int st;
    double x, y;
    int alt, gs, hdg, vs;
    const char *status, *todo, *runway, *hs, *on;
} actor;

static const actor cast[] = {
    {"EIN12A", "A320", 'J', 'L', 'I', SBX_ST_HOLD_SHORT, 4990, 2240, 240, 0, 3, 0, "Holding short of 28R", "Taxi to 28R via A A2", "28R", "28R", "A2"},
    {"RYR4CX", "B738", 'J', 'L', 'I', SBX_ST_TAXI, 1200, 1700, 240, 14, 93, 0, "Taxiing", "Taxi to 28R via K A G, hold short 01", "28R", "", "A"},
    {"BAW837", "A20N", 'J', 'L', 'I', SBX_ST_PARKED, -2050, -540, 240, 0, 273, 0, "Parked at 104", "", "", "", "104"},
    {"EIN45P", "AT76", 'T', 'L', 'I', SBX_ST_POSITION, 4900, 2600, 240, 0, 273, 0, "Lined up on 28R", "Waiting for takeoff clearance", "28R", "", "28R"},
    {"EIABC", "C172", 'P', 'S', 'V', SBX_ST_DOWNWIND, 2000, 9300, 1240, 92, 93, 0, "Left downwind 28R", "Touch and go", "28R", "", ""},
    {"EIDEF", "PA28", 'P', 'S', 'V', SBX_ST_FINAL, 13500, 2600, 760, 71, 273, -480, "Final 28R, cleared to land", "Full stop", "28R", "", ""},
    {"DLH4WN", "A321", 'J', 'L', 'I', SBX_ST_FINAL, 42000, 2600, 2150, 158, 273, -760, "Final 28R, not cleared to land", "Full stop", "28R", "", ""},
    {"AFR61JK", "A318", 'J', 'L', 'I', SBX_ST_CLEAR, -3000, 2250, 240, 0, 183, 0, "Clear of 28R on E", "Waiting for taxi instructions", "", "", "E"},
    {"UAE161", "B77W", 'J', 'H', 'I', SBX_ST_DEPARTING, -14000, 3400, 2900, 187, 281, 2350, "Climbing out", "Climb 5000", "28R", "", ""},
    {"EIN9KR", "A320", 'J', 'L', 'I', SBX_ST_FOLLOW, 700, 1700, 240, 0, 93, 0, "Waiting behind RYR4CX", "Taxi to 28R via K A G", "28R", "", "A"},
    {"EIXYZ", "R44", 'H', 'S', 'V', SBX_ST_FLYING, 6000, -9000, 1000, 80, 330, 0, "Heading 330", "", "", "", ""},
    {"EIGHI", "C152", 'P', 'S', 'V', SBX_ST_STOPPED, 2600, -2800, 240, 0, 273, 0, "Stopped on 28L", "Stop and go: waiting for go", "28L", "", "28L"},
    {"SAS1Q", "CRJ9", 'J', 'L', 'I', SBX_ST_HOLD, -1700, -900, 240, 0, 3, 0, "Holding position", "Taxi to 28R via K A G", "28R", "", "K"},
    {"KLM93B", "E190", 'J', 'L', 'I', SBX_ST_LANDING, -400, 2600, 240, 96, 273, 0, "Landing on 28R", "Exit left", "28R", "", "28R"},
    {"EICRW", "C172", 'P', 'S', 'V', SBX_ST_BASE, 11500, 6500, 980, 74, 183, -500, "Left base 28R", "Touch and go", "28R", "", ""},
    {"WZZ7QT", "A21N", 'J', 'L', 'I', SBX_ST_TAKEOFF, -300, -2800, 240, 88, 273, 0, "Taking off from 28L", "", "28L", "", "28L"},
};

void desk_scene(int n)
{
    int i, k = (int)(sizeof cast / sizeof cast[0]);
    v2_sbx_session *s;
    desk_sessions = 2;
    s = &desk_session[0];
    memset(desk_session, 0, sizeof desk_session);
    s->id = 1;
    gw_copy(s->name, sizeof s->name, "Tower exam");
    gw_copy(s->icao, sizeof s->icao, "EIZZ");
    gw_copy(s->airport, sizeof s->airport, "EIZZ");
    gw_copy(s->owner, sizeof s->owner, "SBX1");
    gw_copy(s->operators, sizeof s->operators, "SBX1");
    s->mine = s->spacing = s->reports = 1;
    s->elapsed_s = 1834;
    s->arrivals = 7;
    s->departures = 5;
    s->waiting = 2;
    s->next_s = 45;
    s->rewind_s = 900;
    s->freq_khz = 199997;
    gw_copy(s->wind, sizeof s->wind, "270/12");
    s->wind_base = V2_SBX_WIND_REAL;
    s->wind_from = V2_SBX_WIND_REPORT;
    s->forecast_min = 410;
    s->report_min = 25;
    for (s->nwind = 0; s->nwind < SBX_WIND_SHOWN; s->nwind++) {
        s->aloft[s->nwind].ft = (uint32_t)sbx_wind_standard_ft[s->nwind];
        s->aloft[s->nwind].dir = 270 + 10 * (s->nwind / 3);
        s->aloft[s->nwind].kt = 18 + 9 * s->nwind;
    }
    s = &desk_session[1];
    s->id = 2;
    gw_copy(s->name, sizeof s->name, "Ground practice");
    gw_copy(s->icao, sizeof s->icao, "EICK");
    gw_copy(s->airport, sizeof s->airport, "EICK");
    gw_copy(s->owner, sizeof s->owner, "EICK_I_GND");
    s->elapsed_s = 300;
    s->paused = 1;
    desk_current = 1;
    desk_nac = 0;
    for (i = 0; i < n && i < DESK_AC; i++) {
        const actor *c = &cast[i % k];
        v2_sbx_aircraft *a = &desk_ac[desk_nac++];
        sbx_pt p = desk_at(c->x + 300.0 * (i / k), c->y - 1200.0 * (i / k));
        memset(a, 0, sizeof *a);
        a->session = 1000u + (uint64_t)i;
        if (i < k)
            gw_copy(a->callsign, sizeof a->callsign, c->cs);
        else
            snprintf(a->callsign, sizeof a->callsign, "TST%d", 100 + i);
        gw_copy(a->type, sizeof a->type, c->type);
        a->engine = (uint8_t)c->engine;
        a->weight = (uint8_t)c->weight;
        a->rules = (uint8_t)c->rules;
        gw_copy(a->dep, sizeof a->dep, c->st >= SBX_ST_UPWIND ? "EGLL" : "EIZZ");
        gw_copy(a->arr, sizeof a->arr, c->st >= SBX_ST_UPWIND ? "EIZZ" : "EHAM");
        a->cruise_ft = c->rules == 'I' ? 34000 : 2500;
        gw_copy(a->route, sizeof a->route, "NEVRI UL975 LIFFY UL9 KONAN");
        a->squawk = c->rules == 'I' ? 2201u + (unsigned)i % 7u : 7000u;
        a->xpdr = 1;
        a->lat_e7 = (int32_t)(p.lat * 1e7);
        a->lon_e7 = (int32_t)(p.lon * 1e7);
        a->alt_ft = c->alt;
        a->gs_kt = (uint32_t)c->gs;
        a->hdg = (uint32_t)c->hdg;
        a->track = (uint32_t)((c->hdg + 357) % 360);
        a->vs_fpm = c->vs;
        a->on_ground = c->alt == 240;
        a->st = (uint8_t)c->st;
        if (c->st == SBX_ST_FINAL && c->rules == 'V')
            a->cleared_land = 1;
        else if (c->st == SBX_ST_FINAL) { /* it is far out, and waits for that: what only the server can say */
            a->waits = V2_SBX_WAITS_YOU;
            a->waits_s = 1791;
        }
        gw_copy(a->status, sizeof a->status, c->status);
        gw_copy(a->todo, sizeof a->todo, c->todo);
        gw_copy(a->runway, sizeof a->runway, c->runway);
        gw_copy(a->hold_short, sizeof a->hold_short, c->hs);
        gw_copy(a->on, sizeof a->on, c->on);
        a->want_hdg = a->want_alt = a->want_kt = -1;
        a->traffic = c->st == SBX_ST_DOWNWIND || c->st == SBX_ST_BASE ? -1 : 0;
        a->helo = c->engine == 'H';
        a->landing = strstr(c->todo, "Touch") != NULL ? SBX_LAND_TOUCH_GO : SBX_LAND_FULL_STOP;
    }
    desk_file[0].kind = V2_SBX_F_AIRPORT;
    desk_files = 5;
    for (i = 0; i < desk_files; i++) {
        static const char *const names[] = {"EIZZ", "EICK", "EIZZ easy", "EIZZ busy evening", "exam 3"};
        memset(&desk_file[i], 0, sizeof desk_file[i]);
        desk_file[i].kind = (uint8_t)(i < 2 ? V2_SBX_F_AIRPORT : i < 4 ? V2_SBX_F_SCENARIO : V2_SBX_F_SAVED);
        gw_copy(desk_file[i].name, sizeof desk_file[i].name, names[i]);
        gw_copy(desk_file[i].icao, sizeof desk_file[i].icao, i == 1 ? "EICK" : "EIZZ");
        gw_copy(desk_file[i].owner, sizeof desk_file[i].owner, "SBX1");
        desk_file[i].mine = i != 1;
        desk_file[i].size = 14000u + 900u * (unsigned)i;
        desk_file[i].aircraft = i == 2 ? 6 : i == 3 ? 24 : 0;
        desk_file[i].changed = 1798000000u + 86400u * (unsigned)i;
    }
    desk_airport(desk_apt(1));
    reset_ac = tell = 1;
}
