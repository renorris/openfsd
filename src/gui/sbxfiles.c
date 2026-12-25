/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See sbxfiles.h. */
#include "gui/sbxfiles.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "gui/filelist.h"
#include "gui/model.h"
#include "gui/platform.h"
#include "gui/sbxterm.h"
#include "sweatbox/air.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"

#define LINE 2400

static int no(char *err, size_t cap, const char *a, const char *b, const char *c)
{
    gm_str s;
    gm_str_init(&s, err, cap);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    gm_str_puts(&s, c);
    return -1;
}

int sbf_read(const char *path, buf *out, char *err, size_t cap)
{
    FILE *f;
    char b[16384];
    size_t n;
    int bad;
    uint64_t size = 0;
    if (plat_exists(path, &size) && size > SBX_FILE_MAX)
        return no(err, cap, path, " is too large: an airport or scenario has at most 1 MB.", "");
    f = plat_fopen(path, "rb");
    if (f == NULL)
        return no(err, cap, "Cannot read ", path, ".");
    while ((n = fread(b, 1, sizeof b, f)) > 0 && !out->err)
        buf_put(out, b, n);
    bad = ferror(f) != 0 || out->err;
    (void)fclose(f);
    return bad ? no(err, cap, "Cannot read ", path, ".") : 0;
}

int sbf_write(const char *path, const buf *b, char *err, size_t cap)
{
    FILE *f = plat_fopen(path, "wb");
    int bad;
    if (f == NULL)
        return no(err, cap, "Cannot write ", path, ".");
    bad = fwrite(b->p, 1, b->len, f) != b->len;
    bad |= fclose(f) != 0;
    return bad ? no(err, cap, "Cannot write all of ", path, ".") : 0;
}

/* ---- saying ----------------------------------------------------------------------------- */

static void out_buf(const sbf *f, int wrong, buf *b)
{
    buf_putc(b, '\0');
    f->say(f->ud, wrong, b->err ? "" : (const char *)b->p);
    buf_free(b);
}

/* "FILE:12: error: There is ...", as compilers say it. sev < 0: no severity. */
static void say_at(const sbf *f, const char *path, int line, int sev, const char *text)
{
    static const char *const names[] = {"note", "warning", "error"};
    buf b;
    buf_init(&b, LINE * 2);
    if (f->json) {
        buf_puts(&b, sev < 0 ? "{\"event\":\"result\",\"file\":" : "{\"event\":\"issue\",\"file\":");
        json_put_string(&b, path);
        if (line > 0) {
            buf_puts(&b, ",\"line\":");
            buf_put_i64(&b, line);
        }
        if (sev >= 0) {
            buf_puts(&b, ",\"severity\":");
            json_put_string(&b, names[sev]);
        }
        buf_puts(&b, ",\"text\":");
        json_put_string(&b, text);
        buf_putc(&b, '}');
    } else {
        st_clean(&b, path, strlen(path));
        if (line > 0) {
            buf_putc(&b, ':');
            buf_put_i64(&b, line);
        }
        buf_puts(&b, ": ");
        if (sev >= 0) {
            buf_puts(&b, names[sev]);
            buf_puts(&b, ": ");
        }
        st_clean(&b, text, strlen(text));
    }
    out_buf(f, sev == SBX_ERROR && !f->json, &b);
}

static void say_issues(const sbf *f, const char *path, const sbx_issues *l)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        say_at(f, path, l->v[i].line, l->v[i].severity, l->v[i].text);
}

static int refuse(const sbf *f, const char *path, const char *text)
{
    say_at(f, path, 0, SBX_ERROR, text);
    return 1;
}

static int usage(const sbf *f, const char *how)
{
    char z[200];
    buf b;
    (void)no(z, sizeof z, "usage: openfsd-client --sweatbox-cli ", how, "");
    buf_init(&b, 1024);
    if (f->json)
        st_json_error(&b, z, "", 0);
    else
        buf_puts(&b, z);
    out_buf(f, !f->json, &b);
    return 2;
}

/* ---- reading ------------------------------------------------------------------------------ */

typedef struct {
    sbx_format fmt;
    sbx_apt apt;       /* one of these */
    sbx_air air;
    int is_apt, is_air;
} doc;

static void doc_free(doc *d)
{
    if (d->is_apt)
        sbx_apt_free(&d->apt);
    if (d->is_air)
        sbx_air_free(&d->air);
    memset(d, 0, sizeof *d);
}

static int doc_of(slice text, doc *d, sbx_issues *issues, char *err, size_t cap)
{
    memset(d, 0, sizeof *d);
    d->fmt = sbx_format_of(text);
    if (d->fmt == SBX_FMT_AIRPORT || d->fmt == SBX_FMT_APT) {
        d->is_apt = 1;
        if (sbx_airport_read(text, &d->apt, issues, NULL) == 0)
            return 0;
        d->is_apt = 0;
    } else if (d->fmt == SBX_FMT_SCENARIO || d->fmt == SBX_FMT_AIR) {
        d->is_air = 1;
        if (sbx_scenario_read(text, &d->air, issues, NULL) == 0)
            return 0;
        d->is_air = 0;
    } else
        return no(err, cap, "This is neither an airport nor a scenario.", "", "");
    return no(err, cap, "This cannot be read", issues != NULL && issues->n > 0 ? ": " : ".",
              issues != NULL && issues->n > 0 ? issues->v[0].text : "");
}

static int doc_read(const char *path, doc *d, sbx_issues *issues, char *err, size_t cap)
{
    buf b;
    int rc;
    memset(d, 0, sizeof *d);
    buf_init(&b, SBX_FILE_MAX);
    rc = sbf_read(path, &b, err, cap);
    if (rc == 0)
        rc = doc_of(buf_slice(&b), d, issues, err, cap);
    buf_free(&b);
    return rc;
}

/* The airport of a scenario from the file beside it, "EIDW.airport.json" or "EIDW.apt". */
static int beside(const char *path, const char *code, doc *d)
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, ".apt"};
    char dir[1024], name[64], full[1200], err[256];
    size_t i, n = fl_dir_part(path, plat_is_windows());
    gm_str s;
    if (code[0] == '\0' || n >= sizeof dir)
        return -1;
    memcpy(dir, path, n);
    dir[n] = '\0';
    for (i = 0; i < 2; i++) {
        gm_str_init(&s, name, sizeof name);
        gm_str_puts(&s, code);
        gm_str_puts(&s, ext[i]);
        if (fl_leaf(name, plat_is_windows()) != name) /* a code with a path in it */
            return -1;
        gm_str_init(&s, full, sizeof full);
        gm_str_puts(&s, dir);
        gm_str_puts(&s, name);
        if (plat_exists(full, NULL) && doc_read(full, d, NULL, err, sizeof err) == 0) {
            if (d->is_apt)
                return 0;
            doc_free(d);
        }
    }
    return -1;
}

static void count(gm_str *s, size_t n, const char *one, const char *many)
{
    gm_str_u64(s, n);
    gm_str_putc(s, ' ');
    gm_str_puts(s, n == 1u ? one : many);
}

static void apt_words(gm_str *s, const sbx_apt *a)
{
    size_t i, n[5] = {0, 0, 0, 0, 0};
    for (i = 0; i < a->ns; i++)
        n[a->s[i].kind]++;
    gm_str_puts(s, a->icao[0] != '\0' ? a->icao : "an airport without a code");
    if (a->name[0] != '\0') {
        gm_str_puts(s, " ");
        gm_str_puts(s, a->name);
    }
    gm_str_puts(s, ": ");
    count(s, n[SBX_RUNWAY], "runway", "runways");
    gm_str_puts(s, ", ");
    count(s, n[SBX_TAXIWAY], "taxiway part", "taxiway parts");
    gm_str_puts(s, ", ");
    count(s, n[SBX_PARKING], "stand", "stands");
}

/* ---- check ------------------------------------------------------------------------------------ */

static int same_code(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
        if ((*a >= 'a' && *a <= 'z' ? *a - 32 : *a) != (*b >= 'a' && *b <= 'z' ? *b - 32 : *b))
            return 0;
    return *a == *b;
}

/* The airport a scenario is for: its own, one of the files given, the one
 * beside it. An .air does not say which it is: the only one given. */
static const sbx_apt *apt_for(const doc *d, const char *path, const doc *all, int n, doc *found)
{
    int i, k = 0;
    const sbx_apt *one = NULL;
    if (d->air.own_airport != NULL)
        return d->air.own_airport;
    for (i = 0; i < n; i++)
        if (all[i].is_apt) {
            if (d->air.airport[0] != '\0' && same_code(all[i].apt.icao, d->air.airport))
                return &all[i].apt;
            k += one == NULL || !same_code(one->icao, all[i].apt.icao); /* in two formats it is still one */
            one = &all[i].apt;
        }
    if (d->air.airport[0] == '\0' && k == 1)
        return one;
    return beside(path, d->air.airport, found) == 0 ? &found->apt : NULL;
}

static int check(const sbf *f, char *const *file, int n)
{
    doc *d = calloc((size_t)n, sizeof *d);
    sbx_issues *is = calloc((size_t)n, sizeof *is);
    char err[400], z[400];
    int i, bad = 0;
    if (d == NULL || is == NULL) {
        free(d);
        free(is);
        return refuse(f, file[0], "Out of memory.");
    }
    for (i = 0; i < n; i++) { /* all of them first: a scenario may be named before its airport */
        sbx_issues_init(&is[i]);
        if (doc_read(file[i], &d[i], &is[i], err, sizeof err) != 0) {
            is[i].n = 0;
            sbx_issue_add(&is[i], SBX_ERROR, 0, -1, -1, "%s", err);
        } else if (d[i].is_apt)
            sbx_apt_check(&d[i].apt, &is[i]);
    }
    for (i = 0; i < n; i++) {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        if (d[i].is_air) {
            doc found;
            const sbx_apt *a;
            memset(&found, 0, sizeof found);
            a = apt_for(&d[i], file[i], d, n, &found);
            if (a != NULL)
                (void)sbx_air_resolve(&d[i].air, a, &is[i]);
            sbx_air_check(&d[i].air, a, &is[i]);
            count(&s, sbx_air_count(&d[i].air), "aircraft", "aircraft");
            if (a != NULL) {
                gm_str_puts(&s, " at ");
                gm_str_puts(&s, a->icao);
            } else
                gm_str_puts(&s, ", their places not checked: give the airport's file too");
            doc_free(&found);
        } else if (d[i].is_apt)
            apt_words(&s, &d[i].apt);
        say_issues(f, file[i], &is[i]);
        if (d[i].is_apt || d[i].is_air) {
            gm_str_puts(&s, ". ");
            count(&s, (size_t)is[i].errors, "error", "errors");
            gm_str_puts(&s, ", ");
            count(&s, (size_t)is[i].warnings, "warning", "warnings");
            say_at(f, file[i], 0, -1, z);
        }
        bad |= is[i].errors > 0;
    }
    for (i = 0; i < n; i++) {
        doc_free(&d[i]);
        sbx_issues_free(&is[i]);
    }
    free(d);
    free(is);
    return bad;
}

/* ---- convert --------------------------------------------------------------------------------------- */

int sbf_as(slice in, const char *path, const sbx_apt *apt, buf *out, sbx_issues *lost, char *err, size_t cap)
{
    doc d;
    int old, rc;
    if (doc_of(in, &d, lost, err, cap) != 0)
        return -1;
    old = fl_ext(path, ".apt .air") > 0;
    if (!old && out->limit > SBX_FILE_MAX)
        out->limit = SBX_FILE_MAX; /* what is larger cannot be opened again */
    if (fl_ext(path, SBX_AIRPORT_EXT " .apt " SBX_SCENARIO_EXT " .air .json") == 0)
        rc = no(err, cap, "The new file's name has to end in .airport.json, .apt, .scenario.json or .air.", "", "");
    else if (d.is_apt ? fl_ext(path, SBX_SCENARIO_EXT " .air") > 0 : fl_ext(path, SBX_AIRPORT_EXT " .apt") > 0)
        rc = no(err, cap, d.is_apt ? "That is an airport: the new file's name has to end in .airport.json or .apt."
                                   : "That is a scenario: the new file's name has to end in .scenario.json or .air.", "", "");
    else if (d.is_apt) {
        rc = old ? sbx_apt_write(&d.apt, out, lost) : sbx_airport_write(&d.apt, out);
        if (rc != 0)
            (void)no(err, cap, old ? "This airport has errors with which TWRTrainer would refuse it. See check." : "It is too large.", "", "");
    } else {
        const sbx_apt *a = d.air.own_airport != NULL ? d.air.own_airport
                           : apt != NULL && (d.air.airport[0] == '\0' || same_code(d.air.airport, apt->icao)) ? apt : NULL;
        rc = 0;
        if (old && a != NULL)
            (void)sbx_air_resolve(&d.air, a, lost);
        else if (!old && a != NULL && d.fmt == SBX_FMT_AIR)
            (void)sbx_scenario_name_places(&d.air, a);
        rc = old ? sbx_air_write(&d.air, out, lost) : sbx_scenario_write(&d.air, out);
        if (rc != 0 && old && a == NULL)
            (void)no(err, cap, "Its aircraft are at places of ", d.air.airport[0] != '\0' ? d.air.airport : "an airport",
                     ": the airport's file is needed too.");
        else if (rc != 0)
            (void)no(err, cap, old ? "Not all of its aircraft have a place at this airport. See check." : "It is too large.", "", "");
    }
    doc_free(&d);
    return rc;
}

static int convert(const sbf *f, const char *from, const char *to, const char *airport)
{
    buf in, out;
    doc a, d;
    sbx_issues lost;
    char err[400], z[300];
    int rc;
    memset(&a, 0, sizeof a);
    memset(&d, 0, sizeof d);
    buf_init(&in, SBX_FILE_MAX);
    buf_init(&out, SBX_FILE_MAX * 4u);
    sbx_issues_init(&lost);
    rc = sbf_read(from, &in, err, sizeof err);
    if (rc != 0)
        (void)refuse(f, from, err);
    if (rc == 0 && airport != NULL && ((rc = doc_read(airport, &a, NULL, err, sizeof err)) != 0 || !a.is_apt)) {
        (void)refuse(f, airport, rc != 0 ? err : "This is no airport.");
        rc = -1;
    }
    if (rc == 0 && airport == NULL && doc_of(buf_slice(&in), &d, NULL, err, sizeof err) == 0 && d.is_air && d.air.own_airport == NULL)
        (void)beside(from, d.air.airport, &a);
    if (rc == 0 && (rc = sbf_as(buf_slice(&in), to, a.is_apt ? &a.apt : NULL, &out, &lost, err, sizeof err)) != 0) {
        say_issues(f, from, &lost);
        (void)refuse(f, from, err);
    }
    if (rc == 0 && (rc = sbf_write(to, &out, err, sizeof err)) != 0)
        (void)refuse(f, to, err);
    if (rc == 0) {
        gm_str s;
        say_issues(f, from, &lost);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Written");
        if (lost.n > 0) {
            gm_str_puts(&s, ", with ");
            count(&s, (size_t)lost.errors + (size_t)lost.warnings > lost.n ? (size_t)lost.errors + (size_t)lost.warnings : lost.n,
                  "note above", "notes above");
        }
        gm_str_puts(&s, ".");
        say_at(f, to, 0, -1, z);
    }
    doc_free(&a);
    doc_free(&d);
    sbx_issues_free(&lost);
    buf_free(&in);
    buf_free(&out);
    return rc == 0 ? 0 : 1;
}

/* ---- route ------------------------------------------------------------------------------------------- */

/* "101", "@101", a hold point, a runway's end, or "53.42,-6.27". */
static int place(const sbx_apt *a, const char *z, sbx_pt *out)
{
    const char *c = strchr(z, ',');
    sbx_runway r;
    int i;
    if (c != NULL)
        return slice_to_double(slice_make(z, (size_t)(c - z)), &out->lat) == 0 && slice_to_double(slice_cstr(c + 1), &out->lon) == 0 &&
                       out->lat > -90.0 && out->lat < 90.0 && out->lon >= -180.0 && out->lon <= 180.0
                   ? 0 : -1;
    i = sbx_apt_find(a, SBX_PARKING, z[0] == '@' ? z + 1 : z, NULL);
    if (i < 0 && z[0] != '@')
        i = sbx_apt_find(a, SBX_HOLD, z, NULL);
    if (i >= 0 && a->s[i].npt > 0) {
        *out = a->s[i].pt[0];
        return 0;
    }
    if (sbx_apt_runway(a, z, &r) != 0)
        return -1;
    *out = r.start;
    return 0;
}

static int route(const sbf *f, const char *file, const char *from, char *const *word, int n)
{
    char path[1024], err[400], z[600];
    doc d;
    sbx_route r;
    sbx_pt p;
    gm_str s;
    size_t i;
    int k;
    if (doc_read(file, &d, NULL, err, sizeof err) != 0)
        return refuse(f, file, err);
    if (!d.is_apt) {
        doc_free(&d);
        return refuse(f, file, "This is no airport.");
    }
    gm_str_init(&s, path, sizeof path);
    for (k = 0; k < n; k++) {
        gm_str_puts(&s, k > 0 ? " " : "");
        gm_str_puts(&s, word[k]);
    }
    if (place(&d.apt, from, &p) != 0) {
        doc_free(&d);
        (void)no(z, sizeof z, "There is no stand, hold point or runway ", from, ". Coordinates are written 53.42,-6.27.");
        return refuse(f, file, z);
    }
    if (sbx_route_plan(&d.apt, p, path, &r, err, sizeof err) != 0) {
        doc_free(&d);
        return refuse(f, file, err);
    }
    if (f->json) {
        buf b;
        buf_init(&b, 1u << 22);
        buf_puts(&b, "{\"event\":\"route\",\"length_ft\":");
        buf_put_fixed(&b, r.length_ft, 0);
        buf_puts(&b, ",\"holds\":[");
        for (i = 0; i < r.nhold; i++) {
            buf_puts(&b, i > 0 ? "," : "");
            json_put_string(&b, r.hold[i].name);
        }
        buf_puts(&b, "],\"points\":[");
        for (i = 0; i < r.npt; i++) {
            buf_puts(&b, i > 0 ? ",[" : "[");
            buf_put_fixed(&b, r.pt[i].lat, 7);
            buf_putc(&b, ',');
            buf_put_fixed(&b, r.pt[i].lon, 7);
            buf_putc(&b, ']');
        }
        buf_puts(&b, "]}");
        out_buf(f, 0, &b);
    } else {
        double ft = 0.0;
        size_t h = 0;
        for (i = 0; i < r.npt; i++) {
            if (i > 0)
                ft += sbx_dist_ft(r.pt[i - 1u], r.pt[i]);
            for (; h < r.nhold && r.hold[h].at <= i; h++) {
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, "after ");
                gm_str_fixed(&s, ft, 0);
                gm_str_puts(&s, " ft: holds short of ");
                gm_str_text(&s, r.hold[h].name, strlen(r.hold[h].name));
                f->say(f->ud, 0, z);
            }
        }
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "in all: ");
        gm_str_fixed(&s, r.length_ft, 0);
        gm_str_puts(&s, " ft");
        f->say(f->ud, 0, z);
    }
    sbx_route_free(&r);
    doc_free(&d);
    return 0;
}

/* ---- airport ------------------------------------------------------------------------------------------- */

#define PIECE (1u << 20)
#define ONE_MAX (64u << 20) /* bytes of one airport in the data */

static int airport(const sbf *f, const char *id)
{
    aptdat_index *x = aptdat_index_new();
    const aptdat_entry *e = NULL;
    aptdat_airport data;
    aptdat_options opt;
    sbx_issues notes;
    sbx_apt a;
    char *p = malloc(PIECE), code[16], z[600], err[400];
    FILE *in = plat_fopen(f->aptdat, "rb");
    buf out;
    size_t n, i;
    int rc = 1;
    buf_init(&out, SBX_FILE_MAX * 4u);
    sbx_issues_init(&notes);
    if (x == NULL || p == NULL) {
        (void)refuse(f, f->aptdat, "Out of memory.");
        goto end;
    }
    if (in == NULL) {
        (void)refuse(f, f->aptdat, "It cannot be read.");
        goto end;
    }
    while ((n = fread(p, 1, PIECE, in)) > 0)
        if (aptdat_index_feed(x, p, n) != 0)
            break;
    if (n > 0 || ferror(in) || aptdat_index_done(x) != 0) {
        (void)refuse(f, f->aptdat, "This is no airport data of X-Plane (apt.dat, version 1000 to 1200).");
        goto end;
    }
    for (i = 0; id[i] != '\0' && i + 1u < sizeof code; i++)
        code[i] = id[i] >= 'a' && id[i] <= 'z' ? (char)(id[i] - 32) : id[i];
    code[i] = '\0';
    e = aptdat_index_find(x, code);
    if (e == NULL) {
        const aptdat_entry *like[4];
        gm_str s;
        n = aptdat_index_search(x, id, like, 4);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "There is no airport ");
        gm_str_text(&s, id, strlen(id));
        gm_str_puts(&s, " in it.");
        for (i = 0; i < n && i < 4; i++) {
            gm_str_puts(&s, i == 0 ? " Perhaps " : ", ");
            gm_str_text(&s, like[i]->id, strlen(like[i]->id));
            gm_str_puts(&s, " (");
            gm_str_text(&s, like[i]->name, strlen(like[i]->name));
            gm_str_puts(&s, ")");
        }
        gm_str_puts(&s, n > 0 ? "?" : "");
        (void)refuse(f, f->aptdat, z);
        goto end;
    }
    free(p);
    p = e->len > 0 && e->len <= ONE_MAX && e->off <= (uint64_t)LONG_MAX ? malloc((size_t)e->len) : NULL;
    if (p == NULL || fseek(in, (long)e->off, SEEK_SET) != 0 || fread(p, 1, (size_t)e->len, in) != e->len ||
        aptdat_parse(slice_make(p, (size_t)e->len), &data) != 0) {
        (void)refuse(f, f->aptdat, "This airport cannot be read from it.");
        goto end;
    }
    aptdat_options_init(&opt);
    rc = aptdat_convert(&data, &opt, &a, &notes) == 0 ? 0 : 1;
    aptdat_free(&data);
    if (rc != 0) {
        (void)refuse(f, f->aptdat, "Its data is not enough for an airport.");
        goto end;
    }
    if (fl_ext(f->out, ".apt") <= 0)
        out.limit = SBX_FILE_MAX;
    rc = fl_ext(f->out, ".apt") > 0 ? sbx_apt_write(&a, &out, &notes) : sbx_airport_write(&a, &out);
    say_issues(f, f->out, &notes);
    if (rc != 0)
        (void)refuse(f, f->out, "It cannot be written in this format.");
    else if ((rc = sbf_write(f->out, &out, err, sizeof err)) != 0)
        (void)refuse(f, f->out, err);
    else {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Written. ");
        apt_words(&s, &a);
        gm_str_puts(&s, ".");
        say_at(f, f->out, 0, -1, z);
    }
    rc = rc != 0;
    sbx_apt_free(&a);
end:
    if (in != NULL)
        (void)fclose(in);
    free(p);
    aptdat_index_free(x);
    sbx_issues_free(&notes);
    buf_free(&out);
    return rc;
}

/* ---- which -------------------------------------------------------------------------------------------------- */

int sbf_is(const char *w)
{
    return strcmp(w, "check") == 0 || strcmp(w, "convert") == 0 || strcmp(w, "route") == 0 || strcmp(w, "airport") == 0;
}

int sbf_run(const sbf *f, char *const *arg, int n)
{
    if (strcmp(arg[0], "check") == 0)
        return n < 2 ? usage(f, "check FILE...") : check(f, arg + 1, n - 1);
    if (strcmp(arg[0], "convert") == 0)
        return n != 3 && n != 4 ? usage(f, "convert IN OUT [AIRPORT-FILE]") : convert(f, arg[1], arg[2], n == 4 ? arg[3] : NULL);
    if (strcmp(arg[0], "route") == 0)
        return n < 4 ? usage(f, "route AIRPORT-FILE FROM PATH") : route(f, arg[1], arg[2], arg + 3, n - 3);
    return n != 2 || f->aptdat == NULL || f->out == NULL ? usage(f, "airport CODE --aptdat FILE -o OUT") : airport(f, arg[1]);
}
