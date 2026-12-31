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
#include "gui/sbxctl.h"
#include "gui/sbxtry.h"
#include "gui/sbxview.h"
#include "sweatbox/aptdat.h"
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
int desk_retries, desk_supported, desk_silent, desk_slow, desk_old, desk_hold, desk_late, desk_flood, desk_full;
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
    int part;                  /* so many percent of it went already */
} wanted[8];
static int nwanted;
#define ALL_PLACES (-2)              /* as `shelf`: not a file of the library, but where all airports are; */
#define ANSWERED (-3)                /* and once they are there */
static buf all_places;
static int nplaces;                  /* so often it was asked for that */
static uint64_t told_gone[DESK_AC];
static int ngone;
static buf live;               /* the airport of the session joined, as a file */
static int tell_live;
static buf live_nav;           /* its navigation data, as a file: nothing of it when it is private, as on older servers */
static int tell_nav;
static sbx_sim *sim;           /* desk_fly: the real one flies */
static double sim_at, sim_told, sim_speed;
static uint32_t say_id;
static int said_lines;
/* Several airports: see desk.h. */
desk_place desk_more[DESK_PLACES];
int desk_nmore, desk_one;
v2_sbx_source desk_source;
static buf more_file[DESK_PLACES];   /* their layouts, by the same number */
static int more_told[DESK_PLACES];   /* the window has it */
static v2_sbx_airport own;           /* the primary one, as far as its layout says it */
static char place_gone[DESK_PLACES][8];
static int nplace_gone;
static char first_told[8];           /* the primary one that the window has */
static char watched[80];             /* the newest `watch` */
static int says_airports;
static uint32_t places_of;           /* the session whose airports the window has */
static uint32_t layouts;
typedef struct {
    uint32_t id;                     /* the command that waits for the airport */
    char icao[8];
    int worked;
    double since;                    /* asked then */
} asked_for;
static asked_for quest[24];
static int nquest;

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
    if (desk_full && m->type == V2_MSG_SWEATBOX_FILE && m->u.sbx_file.op != V2_SBX_OP_GET)
        return -1;
    if (m->type == V2_MSG_SWEATBOX_COMMAND && ninbox < 64) {
        asked *a = &inbox[ninbox++];
        size_t n = m->u.sbx_command.line.n;
        a->id = m->u.sbx_command.id;
        a->aircraft = m->u.sbx_command.aircraft;
        n = n < V2_SBX_LINE_MAX ? n : V2_SBX_LINE_MAX;
        memcpy(a->line, m->u.sbx_command.line.p, n);
        a->line[n] = '\0';
        if (strncmp(a->line, "watch", 5) != 0 && strncmp(a->line, "find ", 5) != 0)
            note(a->aircraft, a->line);
    } else if (m->type == V2_MSG_SWEATBOX_FILE && ninbox < 64) {
        const v2_sweatbox_file *f = &m->u.sbx_file;
        if (f->op == V2_SBX_OP_GET) {
            char z[80];
            if (f->kind == V2_SBX_F_PLACES) {
                nplaces++;
                if (nwanted < 8) {
                    wanted[nwanted].id = f->id;
                    wanted[nwanted].part = 0;
                    wanted[nwanted++].shelf = ALL_PLACES;
                }
                return 0;
            }
            if (nwanted < 8) {
                wanted[nwanted].id = f->id;
                wanted[nwanted].part = 0;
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

/* What a layout says of its airport. */
static void place_about(v2_sbx_airport *r, const sbx_apt *a)
{
    sbx_pt mid = {0, 0};
    (void)sbx_apt_centre(a, &mid);
    gw_copy(r->name, sizeof r->name, a->name);
    r->lat_e7 = (int32_t)(mid.lat * 1e7);
    r->lon_e7 = (int32_t)(mid.lon * 1e7);
    r->field_ft = (int32_t)a->field_ft;
    r->var10 = (int32_t)floor(-10.0 * a->magvar + 0.5);
    r->state = V2_SBX_APT_HERE;
    r->gen = ++layouts;
}

void desk_airport(const sbx_apt *a)
{
    buf_free(&live);
    buf_init(&live, SBX_FILE_MAX);
    memset(&own, 0, sizeof own);
    if (a != NULL) {
        CHECK(sbx_airport_write(a, &live) == 0);
        place_about(&own, a);
        own.source = V2_SBX_FROM_LIBRARY;
    }
    tell_live = 1;
}

/* ---- several airports ---- */

static int place_of(const char *icao)
{
    int i;
    for (i = 0; i < desk_nmore && (desk_more[i].session != desk_current || strcmp(desk_more[i].r.icao, icao) != 0); i++) {}
    return i < desk_nmore ? i : -1;
}

v2_sbx_airport *desk_add(const char *icao, const sbx_apt *a, int worked)
{
    int i = place_of(icao);
    v2_sbx_airport *r;
    if (i < 0) {
        CHECK(desk_nmore < DESK_PLACES - 1);
        i = desk_nmore < DESK_PLACES - 1 ? desk_nmore++ : 0;
        memset(&desk_more[i], 0, sizeof desk_more[i]);
        buf_init(&more_file[i], SBX_FILE_MAX);
        desk_more[i].session = desk_current;
        gw_copy(desk_more[i].r.icao, sizeof desk_more[i].r.icao, icao);
        desk_more[i].r.state = V2_SBX_APT_COMING;
        more_told[i] = 1;
    }
    r = &desk_more[i].r;
    r->worked = worked != 0;
    if (a != NULL) {
        more_file[i].len = 0;
        CHECK(sbx_airport_write(a, &more_file[i]) == 0);
        place_about(r, a);
        r->source = V2_SBX_FROM_LIBRARY;
        more_told[i] = 0;
        if (sim != NULL) {
            char err[200];
            sbx_field *f = sbx_field_make(buf_slice(&more_file[i]), text_lang_now, err, sizeof err);
            CHECK(f != NULL && sbx_sim_add_field(sim, f, err, sizeof err) == 0);
            sbx_field_drop(f);
        }
    }
    tell = 1;
    return r;
}

static void place_out(int i)
{
    buf_free(&more_file[i]);
    desk_nmore--;
    memmove(&desk_more[i], &desk_more[i + 1], (size_t)(desk_nmore - i) * sizeof desk_more[0]);
    memmove(&more_file[i], &more_file[i + 1], (size_t)(desk_nmore - i) * sizeof more_file[0]);
    memmove(&more_told[i], &more_told[i + 1], (size_t)(desk_nmore - i) * sizeof more_told[0]);
}

void desk_drop(const char *icao)
{
    int i = place_of(icao);
    CHECK(i >= 0);
    if (i < 0)
        return;
    place_out(i);
    if (nplace_gone < DESK_PLACES)
        gw_copy(place_gone[nplace_gone++], sizeof place_gone[0], icao);
    tell = 1;
}

/* One of the made-up ones, or the library's by its name or its code. *mine: free it. */
static const sbx_apt *known(const char *name, sbx_apt *mine, int *is_mine)
{
    int i, by_name;
    *is_mine = 0;
    for (i = 0; i < DESK_PLACES; i++)
        if (strcmp(desk_apt_no(i)->icao, name) == 0)
            return desk_apt_no(i);
    for (by_name = 1; by_name >= 0; by_name--)
        for (i = 0; i < nshelf; i++)
            if (shelf[i].kind == V2_SBX_F_AIRPORT && (!by_name || strcmp(shelf[i].name, name) == 0) &&
                sbx_airport_read(slice_make(shelf[i].p, shelf[i].n), mine, NULL, NULL) == 0) {
                if (by_name || strcmp(mine->icao, name) == 0) {
                    *is_mine = 1;
                    return mine;
                }
                sbx_apt_free(mine);
            }
    return NULL;
}

static int count_at(const char *icao, int what);

/* It is the primary one now: a session without aircraft gets another. */
static void primary(v2_sbx_session *s, const char *name, const sbx_apt *a)
{
    int i;
    gw_copy(s->airport, sizeof s->airport, name);
    gw_copy(s->icao, sizeof s->icao, a->icao);
    if ((i = place_of(a->icao)) >= 0)
        place_out(i);
    desk_airport(a);
}

static const aptdat_index *world_of(void);

/* `airport NAME [off]`, `center NAME`, from a window that says `airports`. 1: the answer is there, or will come. */
static int obey_place(const asked *a, v2_sbx_session *s)
{
    char name[V2_SBX_FILENAME_MAX + 1], up[8];
    const int look = begins(a->line, "center");
    const char *at = strchr(a->line, ' ');
    size_t n = at != NULL ? strlen(at + 1) : 0, i;
    int off = 0, mine, k;
    sbx_apt read;
    const sbx_apt *got;
    if (n > 4 && strcmp(at + 1 + n - 4, " off") == 0)
        off = 1, n -= 4;
    if (n == 0 || n > V2_SBX_FILENAME_MAX)
        return 0;
    memcpy(name, at + 1, n);
    name[n] = '\0';
    for (i = 0; i <= n && i < sizeof up; i++)
        up[i] = name[i] >= 'a' && name[i] <= 'z' ? (char)(name[i] - 'a' + 'A') : name[i];
    if (n < sizeof up)
        memcpy(name, up, n + 1u);
    k = place_of(name);
    if (strcmp(name, s->icao) == 0 || k >= 0) { /* it is here */
        const int was = k < 0 || desk_more[k].r.worked;
        if (k >= 0 && !look)
            desk_more[k].r.worked = !off;
        if (!look && !off && was && count_at(name, 0) == 0 && (i = (size_t)on_shelf(V2_SBX_F_AIRPORT, slice_cstr(name))) < (size_t)nshelf &&
            sbx_airport_read(slice_make(shelf[i].p, shelf[i].n), &read, NULL, NULL) == 0) { /* again: its layout can be another one */
            if (k < 0)
                primary(s, name, &read);
            else
                (void)desk_add(name, &read, 1);
            sbx_apt_free(&read);
        }
        say(a->id, k < 0 && off ? V2_SBX_R_ERROR : V2_SBX_R_OK, 0, "");
        return 1;
    }
    got = known(name, &read, &mine);
    if (got != NULL && !look && desk_nac == 0)
        primary(s, name, got);
    else if (got != NULL)
        (void)desk_add(got->icao, got, !look);
    else if (world_of() != NULL && n < sizeof up && aptdat_index_find(world_of(), name) != NULL && nquest < (int)(sizeof quest / sizeof quest[0])) {
        asked_for *q = &quest[nquest++];
        if (s->icao[0] != '\0')
            (void)desk_add(name, NULL, !look);
        q->id = a->id;
        q->since = bn_now;
        q->worked = !look;
        gw_copy(q->icao, sizeof q->icao, name);
        return 1;
    } else {
        say(a->id, V2_SBX_R_ERROR, 0, "Nobody here has this airport.");
        return 1;
    }
    if (mine)
        sbx_apt_free(&read);
    say(a->id, V2_SBX_R_OK, 0, "");
    return 1;
}

static void obey_places(const asked *a, const v2_sbx_session *s)
{
    char z[200];
    int i;
    snprintf(z, sizeof z, "%s %s", s->icao, own.name);
    for (i = 0; i < desk_nmore; i++)
        if (desk_more[i].session == desk_current) {
            say(a->id, V2_SBX_R_LINE, 0, z);
            snprintf(z, sizeof z, "%.7s %.47s%s", desk_more[i].r.icao, desk_more[i].r.name, desk_more[i].r.worked ? "" : " (by itself)");
        }
    say(a->id, V2_SBX_R_OK, 0, z);
}

const char *desk_watched(void) { return watched; }

/* ---- the airports that it has beside its library ---- */

static char *world;                  /* made-up.apt.dat */
static aptdat_index *world_index;

static const aptdat_index *world_of(void)
{
    FILE *f;
    size_t n = 0;
    if (desk_source.state != V2_SBX_SOURCE_READY)
        return NULL;
    if (world_index != NULL)
        return world_index;
    f = fopen("tests/fixtures/sweatbox/made-up.apt.dat", "rb");
    world = calloc(1, 1u << 20);
    CHECK(f != NULL && world != NULL);
    if (f != NULL) {
        n = fread(world, 1, (1u << 20) - 1u, f);
        fclose(f);
    }
    world_index = aptdat_index_new();
    CHECK(aptdat_index_feed(world_index, world, n) == 0 && aptdat_index_done(world_index) == 0);
    return world_index;
}

static void a_place(const char *code, int size, sbx_pt at)
{
    v2_sbx_place p;
    memset(&p, 0, sizeof p);
    gw_copy(p.code, sizeof p.code, code);
    p.size = (uint8_t)size;
    p.lat_e7 = (int32_t)lround(at.lat * 1e7);
    p.lon_e7 = (int32_t)lround(at.lon * 1e7);
    CHECK(v2_sbx_places_put(&all_places, &p) == 0);
}

void desk_world(int others)
{
    unsigned x = 4711;
    int i;
    char code[16];
    buf_free(&all_places);
    buf_init(&all_places, V2_SBX_PLACES_MAX);
    CHECK(v2_sbx_places_begin(&all_places) == 0);
    for (i = 0; i < DESK_PLACES; i++)
        a_place(desk_apt_no(i)->icao, V2_SBX_PLACE_LARGE, desk_at_no(i, 0, 0));
    {
        const sbx_pt merrow = {5.0, 88.0};
        a_place("ZZMA", V2_SBX_PLACE_TOWER, merrow);
    }
    for (i = 0; i < others; i++) { /* all over the place, up to 600 miles away, most of them small */
        double r[2];
        int k;
        for (k = 0; k < 2; k++) {
            x = x * 1103515245u + 12345u;
            r[k] = ((double)((x >> 12) & 0xffffu) / 65535.0 - 0.5) * 1200.0 * SBV_FT_PER_NM;
        }
        snprintf(code, sizeof code, "Q%d", i);
        a_place(code, i < others / 8 ? V2_SBX_PLACE_TOWER : i < others / 4 ? V2_SBX_PLACE_TAXIWAYS : V2_SBX_PLACE_STRIP, desk_at_no(0, r[0], r[1]));
    }
    desk_source.state = V2_SBX_SOURCE_READY;
    desk_source.places = 1;
    tell = 1;
}

int desk_places_asked(void) { return nplaces; }

static const char *code_of(const aptdat_entry *e) { return e->icao[0] != '\0' ? e->icao : e->id; }

static void hit(v2_sbx_found *f, const char *icao, const char *name, double lat, double lon, int library)
{
    v2_sbx_hit *h;
    if (f->nhit == V2_SBX_FOUND_MAX)
        return;
    h = &f->hit[f->nhit++];
    memset(h, 0, sizeof *h);
    gw_copy(h->icao, sizeof h->icao, icao);
    gw_copy(h->name, sizeof h->name, name);
    h->lat_e7 = (int32_t)(lat * 1e7);
    h->lon_e7 = (int32_t)(lon * 1e7);
    h->library = library != 0;
}

/* `find TEXT` and `find @LAT,LON`. The answer goes with the replies. */
static v2_sbx_found found[8];
static int nfound, nfind;
static char find_text[80];

/* The library lists such an airport. */
static int in_library(const char *name)
{
    int i;
    for (i = 0; i < desk_files && !(desk_file[i].kind == V2_SBX_F_AIRPORT && (strcmp(desk_file[i].name, name) == 0 || strcmp(desk_file[i].icao, name) == 0)); i++) {}
    return i < desk_files;
}

/* The made-up ones (desk_apt_no) are found like all others when it has those, else only as files. */
static int has(const sbx_apt *a) { return world_of() != NULL || in_library(a->icao); }

static void obey_find(const asked *a)
{
    const aptdat_entry *e[V2_SBX_FOUND_MAX];
    const char *text = a->line + strspn(a->line + 4, " ") + 4;
    v2_sbx_found *f = &found[nfound < 8 ? nfound++ : 7];
    size_t i, n = 0;
    sbx_pt at;
    memset(f, 0, sizeof *f);
    f->id = a->id;
    f->coming = desk_source.state == V2_SBX_SOURCE_COMING;
    nfind++;
    gw_copy(find_text, sizeof find_text, text);
    if (sscanf(text, "@%lf,%lf", &at.lat, &at.lon) == 2) {
        for (i = 0; i < DESK_PLACES; i++) {
            const sbx_pt mid = desk_at_no((int)i, 0, 0);
            if (has(desk_apt_no((int)i)) && gm_dist_nm(at.lat, at.lon, mid.lat, mid.lon) < 3.0)
                hit(f, desk_apt_no((int)i)->icao, desk_apt_no((int)i)->name, mid.lat, mid.lon, 0);
        }
        n = aptdat_index_around(world_of(), at, 3.0, e, V2_SBX_FOUND_MAX);
    } else {
        char up[8];
        for (i = 0; text[i] != '\0' && i + 1u < sizeof up; i++)
            up[i] = text[i] >= 'a' && text[i] <= 'z' ? (char)(text[i] - 'a' + 'A') : text[i];
        up[i] = '\0';
        for (i = 0; i < DESK_PLACES; i++) {
            const sbx_pt mid = desk_at_no((int)i, 0, 0);
            const sbx_apt *p = desk_apt_no((int)i);
            if (has(p) && (strncmp(p->icao, up, strlen(up)) == 0 || (i > 0 && strncmp(p->name, text, strlen(text)) == 0)))
                hit(f, p->icao, p->name, mid.lat, mid.lon, 0);
        }
        n = world_of() != NULL ? aptdat_index_search(world_of(), text, e, V2_SBX_FOUND_MAX) : 0;
    }
    for (i = 0; i < n; i++)
        hit(f, code_of(e[i]), e[i]->name, (double)e[i]->lat, (double)e[i]->lon, 0);
    say(a->id, V2_SBX_R_OK, 0, "");
}

int desk_finds(void) { return nfind; }
const char *desk_found(void) { return find_text; }

/* Commands that wait for one of these airports: it is there. */
static void quests(void)
{
    int i;
    for (i = 0; i < nquest; i++) {
        asked_for q = quest[i];
        const aptdat_entry *e = world_of() != NULL ? aptdat_index_find(world_of(), q.icao) : NULL;
        v2_sbx_session *s = current();
        aptdat_airport raw;
        aptdat_options how;
        sbx_apt a;
        if (bn_now - q.since < 0.3)
            continue;
        memmove(&quest[i], &quest[i + 1], (size_t)(--nquest - i) * sizeof quest[0]);
        i--;
        aptdat_options_init(&how);
        CHECK(e != NULL && aptdat_parse(slice_make(world + e->off, (size_t)e->len), &raw) == 0 && aptdat_convert(&raw, &how, &a, NULL) == 0);
        if (s != NULL && s->icao[0] == '\0') { /* its first one */
            primary(s, "", &a);
            own.source = V2_SBX_FROM_SERVER;
        } else
            desk_add(q.icao, &a, q.worked)->source = V2_SBX_FROM_SERVER;
        sbx_apt_free(&a);
        aptdat_free(&raw);
        say(q.id, V2_SBX_R_OK, 0, "");
        tell = 1;
    }
}

static int count_at(const char *icao, int what) /* 0 that belong to it, 1 filed to it, 2 of its own that wait */
{
    const v2_sbx_session *s = current();
    const char *first = s != NULL ? s->icao : "";
    int i, n = 0;
    for (i = 0; i < desk_nac; i++) {
        const int here = strcmp(desk_ac[i].at[0] != '\0' ? desk_ac[i].at : first, icao) == 0;
        n += what == 0 ? here : what == 1 ? !here && strcmp(desk_ac[i].arr, icao) == 0 : here && sct_waits(&desk_ac[i]) == V2_SBX_WAITS_YOU;
    }
    return n;
}

static void counted(v2_sbx_airport *r)
{
    r->aircraft = (uint32_t)count_at(r->icao, 0);
    r->inbound = (uint32_t)count_at(r->icao, 1);
    r->waiting = (uint32_t)count_at(r->icao, 2);
}

/* The airports that are worked, when there is more than the first. */
static void worked_ones(const v2_sbx_session *s, char *out, size_t cap)
{
    int i;
    size_t n = strlen(s->icao);
    out[0] = '\0';
    for (i = 0; i < desk_nmore; i++)
        if (desk_more[i].session == s->id && desk_more[i].r.worked) {
            if (out[0] == '\0')
                gw_copy(out, cap, s->icao);
            snprintf(out + n, cap - n, " %s", desk_more[i].r.icao);
            n = strlen(out);
        }
}

/* What the window wants to hear. */
static void watch_as(const char *line)
{
    gw_copy(watched, sizeof watched, line);
    says_airports = !desk_one && strstr(line, " airports") != NULL;
}

/* The session's navigation data from now on: that file of the library, "" none. closed: as an older server has that of another
 * account. 0, or -1: there is no such file. */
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

/* As src/v2srv/sweatbox_view.c does: the wind at an airport of the session, in the fields that SESSION and AIRPORT both have. */
#define PUT_WIND(R, ICAO, V)                                                                                                             \
    do {                                                                                                                                 \
        size_t i_;                                                                                                                       \
        sbx_sim_wind_text(sim, ICAO, (R)->wind, sizeof(R)->wind);                                                                        \
        sbx_sim_wind_view(sim, ICAO, V);                                                                                                 \
        (R)->wind_from = (V)->ground == SBX_BLOW_HAND ? V2_SBX_WIND_BY_HAND : (V)->ground == SBX_BLOW_REPORT ? V2_SBX_WIND_REPORT        \
                         : (V)->ground ? V2_SBX_WIND_ESTIMATE : 0;                                                                       \
        (R)->report_min = desk_since((V)->report);                                                                                       \
        (R)->nwind = (uint32_t)(V)->nrow;                                                                                                \
        for (i_ = 0; i_ < (V)->nrow; i_++) {                                                                                             \
            (R)->aloft[i_].ft = (uint32_t)(V)->row[i_].ft;                                                                               \
            (R)->aloft[i_].dir = (uint32_t)(V)->row[i_].dir;                                                                             \
            (R)->aloft[i_].kt = (uint32_t)(V)->row[i_].kt;                                                                               \
            (R)->aloft[i_].hand = (V)->row[i_].hand != 0;                                                                                \
        }                                                                                                                                \
    } while (0)

static void from_wind(v2_sbx_session *s)
{
    sbx_wind_view v;
    PUT_WIND(s, "", &v);
    s->wind_base = v.real ? V2_SBX_WIND_REAL : V2_SBX_WIND_NONE;
    s->wind_lack = (uint8_t)v.lack;
    s->forecast_min = desk_since(v.made);
}

/* The first one's is in SESSION too; the others have what the simulation says, if there is one. */
static void wind_of(v2_sbx_airport *r)
{
    const v2_sbx_session *s = current();
    sbx_wind_view v;
    if (r->primary) {
        gw_copy(r->wind, sizeof r->wind, s->wind);
        r->wind_from = s->wind_from;
        r->report_min = s->report_min;
        r->nwind = s->nwind;
        memcpy(r->aloft, s->aloft, sizeof r->aloft);
    } else if (sim != NULL)
        PUT_WIND(r, r->icao, &v);
    r->runway_from = 0;
    r->runways[0] = '\0';
    if (sim != NULL && !desk_old)
        r->runway_from = (uint8_t)sbx_sim_active(sim, r->icao, r->runways, sizeof r->runways);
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
        o->tod_nm10 = a->tod == SBX_TOD_NONE ? 0 : a->tod_nm > -0.1 && a->tod_nm < 0.1 ? 1 : whole(a->tod_nm * 10.0);
        gw_copy(o->contact, sizeof o->contact, a->contact);
        if (desk_old) /* V2_SBX_CLR_OLD */
            continue;
        o->circuit = a->circuit;
        o->circuit_nm10 = (uint32_t)whole(a->circuit_nm * 10.0);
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
    if (says_airports && begins(a->line, "find")) {
        obey_find(a);
        return;
    }
    if (world_of() != NULL && s == NULL && begins(a->line, "airport") && a->line[7] != '\0' && !in_library(a->line + 8))
        s = begin_session(a->line + 8); /* one that is not in the library */
    if (says_airports && s != NULL && (begins(a->line, "airport") || begins(a->line, "center")) && obey_place(a, s))
        return;
    if (says_airports && s != NULL && strcmp(a->line, "airports") == 0) {
        obey_places(a, s);
        return;
    }
    if (begins(a->line, "watch")) {
        watch_as(a->line);
        reset_ac = tell_live = tell_nav = 1;
        memset(more_told, 0, sizeof more_told);
    } else if (strcmp(a->line, "p") == 0 && s != NULL)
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
            const int i = a->line[0] == 'a' ? on_shelf(V2_SBX_F_AIRPORT, slice_cstr(name)) : nshelf;
            sbx_apt mine;
            if (i >= 0 && i < nshelf && sbx_airport_read(slice_make(shelf[i].p, shelf[i].n), &mine, NULL, NULL) == 0) {
                primary(s, name, &mine);
                sbx_apt_free(&mine);
            } else {
                gw_copy(s->airport, sizeof s->airport, a->line[0] == 'a' ? name : "EIZZ");
                gw_copy(s->icao, sizeof s->icao, "EIZZ");
                desk_airport(desk_apt(1));
            }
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

static int part;                     /* so many percent of the next files, 0 all */
static size_t from;                  /* where the next file goes on */

static void file(sbw *w, uint32_t id, int op, int kind, const char *name, const char *p, size_t n)
{
    v2_msg m;
    v2c_event e;
    size_t at = from;
    const size_t end = part != 0 ? n * (size_t)part / 100u : n; /* the rest is still on its way */
    memset(&e, 0, sizeof e);
    e.type = V2C_EV_MESSAGE;
    e.msg = &m;
    from = 0;
    do {
        size_t k = end - at > V2_SBX_BODY_MAX ? V2_SBX_BODY_MAX : end - at;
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
    } while (at < end);
}

static void put(sbw *w, const v2_sbx_record *r)
{
    if (v2_sbx_put(&body, r) != 0) {
        flush(w);
        CHECK(v2_sbx_put(&body, r) == 0);
    }
}

/* The airports of the session: which there are, then (desk_step) the layouts that the window does not have. */
static void put_places(sbw *w)
{
    const v2_sbx_session *s = current();
    v2_sbx_record r;
    int i;
    memset(&r, 0, sizeof r);
    if (places_of != desk_current) { /* it has forgotten those of the session before */
        places_of = desk_current;
        memset(more_told, 0, sizeof more_told);
        tell_live = 1;
        nplace_gone = 0;
        first_told[0] = '\0';
    }
    if (first_told[0] != '\0' && s != NULL && strcmp(first_told, s->icao) != 0 && place_of(first_told) < 0 && nplace_gone < DESK_PLACES)
        gw_copy(place_gone[nplace_gone++], sizeof place_gone[0], first_told); /* another one took its place */
    gw_copy(first_told, sizeof first_told, s != NULL ? s->icao : "");
    r.kind = V2_SBX_K_AIRPORT_GONE;
    for (i = 0; i < nplace_gone; i++) {
        gw_copy(r.u.airport.icao, sizeof r.u.airport.icao, place_gone[i]);
        put(w, &r);
    }
    nplace_gone = 0;
    r.kind = V2_SBX_K_AIRPORT;
    if (s != NULL && s->icao[0] != '\0') {
        r.u.airport = own;
        gw_copy(r.u.airport.icao, sizeof r.u.airport.icao, s->icao);
        gw_copy(r.u.airport.file, sizeof r.u.airport.file, s->airport);
        r.u.airport.primary = r.u.airport.worked = 1;
        if (own.state == 0)
            r.u.airport.state = V2_SBX_APT_COMING;
        counted(&r.u.airport);
        wind_of(&r.u.airport);
        put(w, &r);
    }
    for (i = 0; i < desk_nmore; i++)
        if (desk_more[i].session == desk_current) {
            r.u.airport = desk_more[i].r;
            counted(&r.u.airport);
            wind_of(&r.u.airport);
            put(w, &r);
        }
}

static void answer(sbw *w, const said *s)
{
    v2_msg m;
    v2c_event e;
    memset(&e, 0, sizeof e);
    v2_msg_init(&m, V2_MSG_SWEATBOX_REPLY);
    m.u.sbx_reply.id = s->id;
    m.u.sbx_reply.kind = (uint8_t)s->kind;
    m.u.sbx_reply.aircraft = s->aircraft;
    m.u.sbx_reply.text = slice_cstr(s->text);
    e.type = V2C_EV_MESSAGE;
    e.msg = &m;
    sbw_event(w, &client, &e);
}

/* Who waits hears now and then that it is still on its way, as from the real server (sweatbox_apt.c). */
static void still_at_it(sbw *w)
{
    static double told;
    said s;
    int i;
    if (ninbox == 0 || told > bn_now)
        told = bn_now;
    if (bn_now - told < 8.0)
        return;
    told = bn_now;
    for (i = 0; i < ninbox; i++) {
        memset(&s, 0, sizeof s);
        s.id = inbox[i].id;
        s.kind = V2_SBX_R_LINE;
        gw_copy(s.text, sizeof s.text, "The layout is on its way.");
        answer(w, &s);
    }
}

void desk_step(sbw *w, int first)
{
    v2_sbx_record r;
    v2c_event e;
    v2_msg m;
    int i, due, comes;
    memset(&e, 0, sizeof e);
    if (first) {
        e.type = V2C_EV_ONLINE;
        sbw_event(w, &client, &e);
    }
    if (desk_silent) {
        ninbox = 0;
        return;
    }
    if (desk_hold) {
        if (desk_hold > 1)
            still_at_it(w);
        return;
    }
    due = tell;
    tell = 0;
    for (i = 0; i < ninbox; i++)
        obey(&inbox[i]);
    ninbox = 0;
    quests();
    if (sim != NULL) {
        for (; sim_at + SBX_STEP_MS / 1000.0 / sim_speed <= bn_now; sim_at += SBX_STEP_MS / 1000.0 / sim_speed)
            sbx_sim_step(sim);
        if (bn_now - sim_told >= 1.0 / (sim_speed > 5.0 ? 5.0 : 1.0)) {
            sim_told = bn_now;
            from_sim();
            tell = 1;
        }
    }
    for (comes = i = 0; i < nwanted; i++) {
        int k = wanted[i].shelf;
        if (k == ALL_PLACES) { /* a piece in each frame, as a server sends it that has other things to do */
            const size_t gone = (size_t)wanted[i].part * V2_SBX_BODY_MAX, n = all_places.len;
            if (!desk_source.places) {
                say(wanted[i].id, V2_SBX_R_ERROR, 0, "");
                wanted[i].shelf = ANSWERED;
            } else if (gone >= n) {
                say(wanted[i].id, V2_SBX_R_OK, 0, "");
                wanted[i].shelf = ANSWERED;
            } else if (desk_late == 0 || gone * 100u < n * (size_t)desk_late) {
                v2_msg f;
                v2c_event fe;
                memset(&fe, 0, sizeof fe);
                fe.type = V2C_EV_MESSAGE;
                fe.msg = &f;
                v2_msg_init(&f, V2_MSG_SWEATBOX_FILE);
                f.u.sbx_file.id = wanted[i].id;
                f.u.sbx_file.op = V2_SBX_OP_DATA;
                f.u.sbx_file.kind = V2_SBX_F_PLACES;
                f.u.sbx_file.name = slice_cstr("");
                f.u.sbx_file.total = (uint32_t)n;
                f.u.sbx_file.offset = (uint32_t)gone;
                f.u.sbx_file.data = slice_make(all_places.p + gone, n - gone < V2_SBX_BODY_MAX ? n - gone : V2_SBX_BODY_MAX);
                wanted[i].part++;
                sbw_event(w, &client, &fe);
            }
            comes |= wanted[i].shelf == ALL_PLACES;
            continue;
        }
        if (k == ANSWERED)
            continue;
        if (desk_late && k >= 0) { /* once, and the rest later */
            if (wanted[i].part == 0) {
                part = wanted[i].part = desk_late;
                file(w, wanted[i].id, V2_SBX_OP_DATA, shelf[k].kind, shelf[k].name, shelf[k].p, shelf[k].n);
                part = 0;
            }
            continue;
        }
        from = k >= 0 ? shelf[k].n * (size_t)wanted[i].part / 100u : 0;
        if (k >= 0)
            file(w, wanted[i].id, V2_SBX_OP_DATA, shelf[k].kind, shelf[k].name, shelf[k].p, shelf[k].n);
        say(wanted[i].id, k >= 0 ? V2_SBX_R_OK : V2_SBX_R_ERROR, 0, k >= 0 ? "" : "There is no such file.");
        wanted[i].shelf = ANSWERED;
    }
    if (!desk_late && !comes)
        nwanted = 0;
    if (aircraft_in > 0 && --aircraft_in == 0)
        tell = 1;
    if (body.p == NULL)
        buf_init(&body, V2_SBX_BODY_MAX);
    for (i = 0; i < nfound; i++) {
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_FOUND;
        r.u.found = found[i];
        put(w, &r);
        flush(w);
    }
    nfound = 0;
    /* as the server does it: the answers at once, and what they changed a moment later */
    for (i = 0; i < noutbox; i++)
        answer(w, &outbox[i]);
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
        memset(&r, 0, sizeof r);
        r.kind = V2_SBX_K_SERVER;
        r.u.server = desk_server;
        r.u.server.max_airports = says_airports ? DESK_PLACES : 0;
        put(w, &r);
        if (says_airports) {
            r.kind = V2_SBX_K_SOURCE;
            r.u.source = desk_source;
            put(w, &r);
        }
        if (desk_server.enabled && desk_server.may_operate) {
            for (i = 0; i < desk_sessions; i++) {
                r.kind = V2_SBX_K_SESSION;
                r.u.session = desk_session[i];
                r.u.session.aircraft = desk_session[i].id == desk_current ? (uint32_t)desk_nac : 3u;
                worked_ones(&desk_session[i], r.u.session.airports, sizeof r.u.session.airports);
                put(w, &r);
            }
            r.kind = V2_SBX_K_CURRENT;
            memset(&r.u.current, 0, sizeof r.u.current);
            r.u.current.id = desk_current;
            put(w, &r);
            if (says_airports)
                put_places(w);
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
        part = desk_late;
        if (tell_live && desk_server.enabled && desk_server.may_operate)
            file(w, 0, V2_SBX_OP_LIVE, V2_SBX_F_AIRPORT, says_airports && current() != NULL ? current()->icao : "", live.p, desk_current ? live.len : 0);
        tell_live = tell_live && desk_late;
        for (i = 0; i < desk_nmore && says_airports && desk_server.enabled && desk_server.may_operate; i++)
            if (!more_told[i] && desk_more[i].session == desk_current) {
                more_told[i] = !desk_late;
                file(w, 0, V2_SBX_OP_LIVE, V2_SBX_F_AIRPORT, desk_more[i].r.icao, more_file[i].p, more_file[i].len);
            }
        if (tell_nav && desk_server.enabled && desk_server.may_operate)
            file(w, 0, V2_SBX_OP_LIVE, V2_SBX_F_NAVDATA, "", live_nav.p, desk_current ? live_nav.len : 0);
        tell_nav = tell_nav && desk_late;
        part = 0;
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
    nwanted = desk_slow = desk_old = desk_hold = desk_late = desk_flood = desk_full = aircraft_in = 0;
    sbx_sim_free(sim);
    sim = NULL;
    desk_airport(NULL);
    buf_free(&live_nav);
    tell_nav = 1;
    while (desk_nmore > 0)
        place_out(desk_nmore - 1);
    nquest = nfound = nfind = 0;
    memset(&desk_source, 0, sizeof desk_source);
    buf_free(&all_places);
    nplaces = 0;
    desk_one = says_airports = nplace_gone = 0;
    watched[0] = '\0';
    places_of = 0;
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

/* ---- the same airport in other places ---- */

/* The plane of the i-th: 40 miles from EIZZ and more, around it. */
static const sbv_plane *plane_no(int i)
{
    static sbv_plane p[DESK_PLACES];
    static int made_it;
    int k;
    (void)desk_at(0, 0);
    for (k = 0; !made_it && k < DESK_PLACES; k++) {
        double ft = k == 0 ? 0.0 : (40.0 + 12.0 * (k - 1)) * SBV_FT_PER_NM;
        sbv_plane_at(&p[k], desk_at(ft * sin(2.4 * k), ft * cos(2.4 * k)));
    }
    made_it = 1;
    return &p[i];
}

sbx_pt desk_at_no(int i, double e, double n)
{
    sbv_xy p;
    p.x = e;
    p.y = n;
    return sbv_from(plane_no(i), p);
}

/* A place at EIZZ as the same place at the i-th. */
static sbx_pt moved(int i, sbx_pt at) { return sbv_from(plane_no(i), sbv_to(&plane, at)); }

const sbx_apt *desk_apt_no(int i)
{
    static sbx_apt apt[DESK_PLACES];
    static int made[DESK_PLACES];
    sbx_apt *a = &apt[i];
    size_t k, m;
    if (i <= 0)
        return desk_apt(1);
    if (made[i])
        return a;
    made[i] = 1;
    CHECK(sbx_apt_copy(a, desk_apt(1)) == 0);
    for (k = 0; k < a->ns; k++)
        for (m = 0; m < a->s[k].npt; m++)
            a->s[k].pt[m] = moved(i, a->s[k].pt[m]);
    for (k = 0; k < a->nring; k++)
        for (m = 0; m < a->ring[k].npt; m++)
            a->ring[k].pt[m] = moved(i, a->ring[k].pt[m]);
    snprintf(a->icao, sizeof a->icao, "EIZ%c", 'A' + i - 1);
    snprintf(a->name, sizeof a->name, "Made-up Field %d", i);
    a->magvar += 0.5 * (i % 5);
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

void desk_scene_at(int places, int n)
{
    int i;
    desk_scene(n);
    places = places > DESK_PLACES ? DESK_PLACES : places;
    for (i = 1; i < places; i++)
        (void)desk_add(desk_apt_no(i)->icao, desk_apt_no(i), i % 2);
    for (i = 0; i < desk_nac && places > 1; i++) {
        const int k = i % places;
        v2_sbx_aircraft *a = &desk_ac[i];
        sbx_pt p;
        if (k == 0)
            continue;
        p.lat = a->lat_e7 / 1e7;
        p.lon = a->lon_e7 / 1e7;
        p = moved(k, p);
        a->lat_e7 = (int32_t)(p.lat * 1e7);
        a->lon_e7 = (int32_t)(p.lon * 1e7);
        gw_copy(a->at, sizeof a->at, desk_apt_no(k)->icao);
        if (strcmp(a->dep, "EIZZ") == 0)
            gw_copy(a->dep, sizeof a->dep, a->at);
        if (strcmp(a->arr, "EIZZ") == 0)
            gw_copy(a->arr, sizeof a->arr, a->at);
    }
}
