/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* TEST ONLY: the sweatbox of the stand-in libraries (adapters/native/tests/stub.c and
 * adapters/managed/tests/fake/fake_oa.c), which include this file. One training session with three
 * aircraft, enough to show and use every part of a window: commands change what they say they change,
 * a file takes a few polls to arrive, and one that begins with "bad" is refused with its problems.
 * There is no server, so nothing here says how one behaves.
 *
 * fake_sweatbox(state) makes it OA_SBX_* for everyone who enabled it; it starts as UNSUPPORTED. */
#ifndef OPENFSD_TESTS_FAKE_SWEATBOX_H
#define OPENFSD_TESTS_FAKE_SWEATBOX_H

#include <stdio.h>
#include <string.h>

OA_API void fake_sweatbox(int state);
OA_API int fake_sweatbox_enabled(void);

static struct {
    int state, enabled, admin, paused, joined;
    uint32_t gen, polls, elapsed, nac, nfile, nsession;
    uint32_t cmd, file_cmd, file_done, file_all;  /* the newest command; the file on its way */
    int file_kind, file_bad, file_down, ended[64];
    char file_name[56];
    oa_sbx_aircraft ac[260];
    oa_sbx_file file[8];
    oa_sbx_session session[3];
    uint64_t nline;
    oa_sbx_line line[128];
} fsb;

static void fsb_line(uint32_t cmd, int kind, const char *cs, const char *text)
{
    oa_sbx_line *l = &fsb.line[fsb.nline % 128u];
    memset(l, 0, sizeof *l);
    l->seq = ++fsb.nline;
    l->cmd = cmd;
    l->kind = kind;
    l->at = 1800000000 + (int64_t)fsb.nline;
    l->aircraft = cs[0] ? 7 : 0;
    (void)snprintf(l->callsign, sizeof l->callsign, "%s", cs);
    (void)snprintf(l->text, sizeof l->text, "%s", text);
    if (kind == OA_SBX_L_OK || kind == OA_SBX_L_ERROR)
        fsb.ended[cmd % 64u] = kind == OA_SBX_L_OK ? OA_SBX_P_DONE : OA_SBX_P_REFUSED;
    fsb.gen++;
}

static void fsb_aircraft(const char *cs, const char *type, int st, const char *status, const char *todo)
{
    oa_sbx_aircraft *a = &fsb.ac[fsb.nac];
    memset(a, 0, sizeof *a);
    a->session = 7u + fsb.nac++;
    a->st = st;
    a->lat = 53.42;
    a->lon = -6.27;
    a->alt_ft = 242;
    a->on_ground = st < OA_SBX_ST_DEPARTING;
    a->squawk = 2000;
    a->want_hdg = a->want_alt = a->want_kt = -1;
    a->hdg = 279;
    a->engine[0] = 'J';
    a->weight[0] = 'L';
    a->rules[0] = 'I';
    (void)snprintf(a->callsign, sizeof a->callsign, "%s", cs);
    (void)snprintf(a->type, sizeof a->type, "%s", type);
    (void)snprintf(a->status, sizeof a->status, "%s", status);
    (void)snprintf(a->todo, sizeof a->todo, "%s", todo);
    (void)snprintf(a->dep, sizeof a->dep, "EIDW");
    (void)snprintf(a->arr, sizeof a->arr, "EGLL");
    (void)snprintf(a->runway, sizeof a->runway, "28L");
}

static void fsb_file(int kind, const char *name, uint32_t bytes)
{
    oa_sbx_file *f = &fsb.file[fsb.nfile < 7u ? fsb.nfile++ : 7u];
    memset(f, 0, sizeof *f);
    f->kind = kind;
    f->mine = 1;
    f->bytes = bytes;
    f->aircraft = kind == OA_SBX_SCENARIO ? 3u : 0u;
    f->changed = 1800000000;
    (void)snprintf(f->name, sizeof f->name, "%s", name);
    (void)snprintf(f->icao, sizeof f->icao, "EIDW");
    (void)snprintf(f->owner, sizeof f->owner, "Fake Owner");
}

static void fsb_session(const char *name)
{
    oa_sbx_session *s = &fsb.session[fsb.nsession];
    memset(s, 0, sizeof *s);
    s->id = ++fsb.nsession;
    s->mine = 1;
    s->reports = 1;
    s->freq_khz = 199997;
    (void)snprintf(s->name, sizeof s->name, "%s", name);
    (void)snprintf(s->owner, sizeof s->owner, "EIDW_I");
}

void fake_sweatbox(int state)
{
    uint32_t gen = fsb.gen + 1u;
    int enabled = fsb.enabled;
    uint32_t cmd = fsb.cmd;
    memset(&fsb, 0, sizeof fsb);
    fsb.state = state;
    fsb.gen = gen;
    fsb.enabled = enabled;
    fsb.cmd = cmd;
    fsb.admin = 1;
    if (state < OA_SBX_READY)
        return;
    fsb_file(OA_SBX_AIRPORT, "EIDW Dublin", 70000);
    fsb_file(OA_SBX_SCENARIO, "Morning", 9000);
    fsb_file(OA_SBX_SAVED, "Before lunch", 20000);
    fsb_session("Fake class");
    fsb.joined = 1;
    (void)snprintf(fsb.session[0].icao, sizeof fsb.session[0].icao, "EIDW");
    (void)snprintf(fsb.session[0].airport, sizeof fsb.session[0].airport, "EIDW Dublin");
    fsb_aircraft("BAW456", "B738", OA_SBX_ST_FINAL, "Final 28L, 4 nm", "Land 28L");
    fsb_aircraft("EIN123", "A320", OA_SBX_ST_HOLD_SHORT, "Holding short of 28L", "Taxi to 28L via B");
    fsb_aircraft("RYR9", "B738", OA_SBX_ST_PARKED, "Parked at 12", "");
    fsb_line(0, OA_SBX_L_NOTICE, "", "Morning: two departures and an arrival");
    fsb_line(0, OA_SBX_L_REPORT, "BAW456", "Dublin Tower, final 28L");
}

int fake_sweatbox_enabled(void) { return fsb.enabled; }
void oa_sweatbox_enable(oa *k, int32_t on)
{
    (void)k;
    fsb.enabled = on != 0;
}

/* A quarter of a second has passed, or whatever the caller polls with. */
static void fsb_tick(void)
{
    fsb.polls++;
    if (!fsb.paused && fsb.polls % 4u == 0) {
        fsb.elapsed++;
        if (fsb.nac > 0) {
            fsb.ac[0].alt_ft = 1200 - (int)(fsb.elapsed % 60u) * 16;
            fsb.ac[0].gs_kt = 140;
        }
        fsb.gen++;
    }
    if (fsb.file_all > 0) {
        fsb.file_done += fsb.file_all / 4u + 1u;
        fsb.gen++;
        if (fsb.file_done >= fsb.file_all) {
            fsb.file_done = fsb.file_all;
            if (fsb.file_bad) {
                fsb_line(fsb.file_cmd, OA_SBX_L_TEXT, "", "Line 3: runway 28 has no other end");
                fsb_line(fsb.file_cmd, OA_SBX_L_TEXT, "", "Line 9: a taxiway needs two points");
                fsb_line(fsb.file_cmd, OA_SBX_L_ERROR, "", "The file has 2 problems and is not stored.");
            } else {
                if (!fsb.file_down)
                    fsb_file(fsb.file_kind, fsb.file_name, fsb.file_all);
                fsb_line(fsb.file_cmd, OA_SBX_L_OK, "", fsb.file_down ? "" : "Stored.");
            }
            fsb.file_all = 0;
        }
    }
}

void oa_sweatbox_status(oa *k, oa_sbx_status *out)
{
    uint32_t size = out->size;
    (void)k;
    memset(out, 0, sizeof *out);
    out->size = size;
    if (!fsb.enabled)
        return;
    if (fsb.state == OA_SBX_READY)
        fsb_tick();
    out->state = fsb.state ? fsb.state : OA_SBX_UNSUPPORTED;
    out->enabled = out->state == OA_SBX_READY || out->state == OA_SBX_FORBIDDEN;
    out->may_admin = fsb.admin;
    out->may_operate = out->state == OA_SBX_READY;
    out->min_rating = 8;
    out->max_sessions = 8;
    out->max_aircraft = 200;
    out->session = (uint32_t)fsb.joined;
    out->sessions = fsb.nsession;
    out->aircraft = fsb.joined ? fsb.nac : 0u;
    out->files = fsb.nfile;
    out->gen = out->gen_sessions = out->gen_aircraft = out->gen_files = fsb.gen;
    out->last_line = fsb.nline;
}

/* sizeof the caller's struct is the library's: the stand-ins are built with the adapter. */
size_t oa_sweatbox_sessions(oa *k, oa_sbx_session *out, size_t item, size_t cap)
{
    size_t i;
    (void)k;
    for (i = 0; i < fsb.nsession; i++) {
        oa_sbx_session *s = &fsb.session[i];
        s->paused = fsb.paused;
        s->elapsed_s = fsb.elapsed;
        s->rewind_s = fsb.elapsed;
        s->aircraft = (int)s->id == fsb.joined ? fsb.nac : 0u;
        if (i < cap && item == sizeof *s)
            out[i] = *s;
    }
    return fsb.nsession;
}

size_t oa_sweatbox_aircraft(oa *k, oa_sbx_aircraft *out, size_t item, size_t cap)
{
    (void)k;
    if (!fsb.joined)
        return 0;
    if (item == sizeof *out)
        memcpy(out, fsb.ac, (cap < fsb.nac ? cap : fsb.nac) * sizeof *out);
    return fsb.nac;
}

size_t oa_sweatbox_files(oa *k, oa_sbx_file *out, size_t item, size_t cap)
{
    (void)k;
    if (item == sizeof *out)
        memcpy(out, fsb.file, (cap < fsb.nfile ? cap : fsb.nfile) * sizeof *out);
    return fsb.nfile;
}

size_t oa_sweatbox_lines(oa *k, uint64_t after, oa_sbx_line *out, size_t item, size_t cap)
{
    size_t n = 0;
    (void)k;
    if (fsb.nline > 128u && after < fsb.nline - 128u)
        after = fsb.nline - 128u;
    while (after < fsb.nline && n < cap && item == sizeof *out)
        out[n++] = fsb.line[after++ % 128u];
    return n;
}

uint32_t oa_sweatbox_command(oa *k, uint64_t aircraft, const char *line)
{
    uint32_t cmd, i;
    const char *cs = "";
    (void)k;
    if (fsb.state < OA_SBX_OFF || line[0] == '\0' || strlen(line) > OA_SBX_LINE_MAX)
        return 0;
    cmd = ++fsb.cmd;
    for (i = 0; i < fsb.nac; i++)
        if (fsb.ac[i].session == aircraft)
            cs = fsb.ac[i].callsign;
    fsb_line(cmd, OA_SBX_L_SENT, cs, line);
    if (strcmp(line, "p") == 0 || strcmp(line, "un") == 0) {
        fsb.paused = line[0] == 'p';
    } else if (strcmp(line, "sweatbox on") == 0 || strcmp(line, "sweatbox off") == 0) {
        uint64_t n = fsb.nline;
        oa_sbx_line keep = fsb.line[(n - 1u) % 128u];
        fake_sweatbox(line[10] == 'n' ? OA_SBX_READY : OA_SBX_OFF);
        fsb.line[fsb.nline++ % 128u] = keep;
        fsb.line[(fsb.nline - 1u) % 128u].seq = fsb.nline;
    } else if (strncmp(line, "open", 4) == 0 && fsb.nsession < 3u) {
        fsb_session(line[4] ? line + 5 : "New session");
        fsb.joined = (int)fsb.nsession;
    } else if (strncmp(line, "join ", 5) == 0) {
        fsb.joined = line[5] - '0';
    } else if (strcmp(line, "leave") == 0) {
        fsb.joined = 0;
    } else if (strcmp(line, "del") == 0 && cs[0]) {
        for (i = 0; fsb.ac[i].session != aircraft; i++) {
        }
        memmove(&fsb.ac[i], &fsb.ac[i + 1u], (--fsb.nac - i) * sizeof fsb.ac[0]);
        cs = "";
    } else if (strcmp(line, "crowd") == 0) { /* as many as a session may have */
        while (fsb.nac < 200u) {
            char t[16];
            (void)snprintf(t, sizeof t, "TST%03u", (unsigned)fsb.nac);
            fsb_aircraft(t, "C172", OA_SBX_ST_TAXI, "Taxiing on B", "Taxi to 28L via B");
        }
    } else if (strcmp(line, "nonsense") == 0) {
        fsb_line(cmd, OA_SBX_L_ERROR, cs, "nonsense: there is no such command. Try help.");
        return cmd;
    }
    fsb_line(cmd, OA_SBX_L_OK, cs, cs[0] ? "Wilco" : "");
    return cmd;
}

static uint32_t fsb_transfer(int kind, const char *name, size_t n, int bad, int down)
{
    if (fsb.state != OA_SBX_READY || fsb.file_all > 0 || n == 0 || n > OA_SBX_FILE_MAX || kind < 1 || kind > 3)
        return 0;
    fsb.file_cmd = ++fsb.cmd;
    fsb.ended[fsb.file_cmd % 64u] = OA_SBX_P_RUNNING;
    fsb.file_all = (uint32_t)n;
    fsb.file_done = 0;
    fsb.file_kind = kind;
    fsb.file_bad = bad;
    fsb.file_down = down;
    (void)snprintf(fsb.file_name, sizeof fsb.file_name, "%s", name);
    fsb_line(fsb.file_cmd, OA_SBX_L_SENT, "", down ? "download" : "upload");
    return fsb.file_cmd;
}

uint32_t oa_sweatbox_upload(oa *k, int32_t kind, const char *name, const void *data, size_t n)
{
    (void)k;
    return fsb_transfer(kind, name, n, n >= 3 && memcmp(data, "bad", 3) == 0, 0);
}

uint32_t oa_sweatbox_download(oa *k, int32_t kind, const char *name)
{
    (void)k;
    return fsb_transfer(kind, name, 12, 0, 1);
}

void oa_sweatbox_cancel(oa *k, uint32_t cmd)
{
    (void)k;
    if (fsb.file_all == 0 || cmd != fsb.file_cmd)
        return;
    fsb.file_all = 0;
    fsb_line(cmd, OA_SBX_L_ERROR, "", "Cancelled.");
}

void oa_sweatbox_progress(oa *k, uint32_t cmd, oa_sbx_progress *out)
{
    (void)k;
    out->state = cmd == 0 || cmd > fsb.cmd ? OA_SBX_P_UNKNOWN : fsb.ended[cmd % 64u];
    out->done = cmd == fsb.file_cmd ? fsb.file_done : 0u;
    out->all = cmd == fsb.file_cmd && fsb.file_all ? fsb.file_all : out->done;
}

int oa_sweatbox_take(oa *k, uint32_t cmd, void *buf, size_t cap, size_t *n)
{
    (void)k;
    if (cmd != fsb.file_cmd || !fsb.file_down || fsb.file_all > 0)
        return 0;
    *n = 12;
    if (cap < 12)
        return -1;
    memcpy(buf, "{\"fake\":1}\r\n", 12);
    fsb.file_down = 0;
    return 1;
}

int oa_sweatbox_help(size_t i, oa_sbx_command *out, size_t item)
{
    static const oa_sbx_command t[] = {
        {"taxi", "", "taxiways", "Taxi along these taxiways", "taxi b", "On the ground", 1, OA_SBX_C_AIRCRAFT},
        {"p", "pause", "", "Pause the session", "p", "The session", 5, 0},
    };
    if (i >= sizeof t / sizeof t[0] || item != sizeof *out)
        return -1;
    *out = t[i];
    return 0;
}

size_t oa_sweatbox_actions(const oa_sbx_aircraft *ac, size_t ac_size, oa_sbx_action *out, size_t item, size_t cap)
{
    static const oa_sbx_action parked[] = {{1, 0, "Taxi...", "taxi ", "Taxi along these taxiways"},
                                           {0, 1, "Delete", "del", "Take it out of the session"}};
    static const oa_sbx_action other[] = {{0, 0, "Take off", "cto", "Cleared for take-off"},
                                          {0, 0, "Line up", "pos", "Line up and wait"},
                                          {1, 0, "Heading...", "fh ", "Fly this heading"},
                                          {0, 1, "Delete", "del", "Take it out of the session"}};
    const oa_sbx_action *a = ac->st == OA_SBX_ST_PARKED ? parked : other;
    size_t n = a == parked ? 2u : 4u;
    if (ac_size != sizeof *ac || item != sizeof *out)
        return 0;
    memcpy(out, a, (cap < n ? cap : n) * sizeof *out);
    return n;
}

/* A line that begins with "t" is on its way to be "taxi". */
size_t oa_sweatbox_complete(oa *k, uint64_t aircraft, const char *line, size_t cursor, oa_sbx_completion *out,
                            size_t item, size_t cap)
{
    (void)k, (void)aircraft;
    if (item != sizeof *out || cap < 2u || cursor == 0)
        return 0;
    memset(out, 0, 2u * sizeof *out);
    if (strncmp("taxi ", line, cursor) == 0 && cursor < 5u) {
        (void)snprintf(out[0].text, sizeof out[0].text, "taxi ");
        (void)snprintf(out[0].hint, sizeof out[0].hint, "taxiways: Taxi along these taxiways");
        (void)snprintf(out[1].text, sizeof out[1].text, "tb");
        (void)snprintf(out[1].hint, sizeof out[1].hint, "Turn base");
        return cursor == 1u ? 2u : 1u;
    }
    if (strncmp(line, "taxi ", 5) != 0)
        return 0;
    out[0].kind = 5;
    (void)snprintf(out[0].hint, sizeof out[0].hint, "taxi taxiways: Taxi along these taxiways");
    return 1;
}

#endif
