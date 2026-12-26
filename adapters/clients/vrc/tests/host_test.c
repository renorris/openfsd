/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* glue.c, radio.c and profile.c against a mock session object: what each of the client's calls
 * becomes, what each event does to it, and that the profile's account is neither read nor written. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "vrc.h"
#include "core/thread.h"
#include "text/vrc.h"
ULONGLONG host_ms = 1000;
static int fails, checks, enabled = 1, connects, disconnects, connect_rc, sets, real_reads, real_writes, dirty;
#define OK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static char log_[1 << 16], S[0x400], NM[0x100], *nm = NM; static oa_msg M[8]; static int nm_; static char T[8][3][256]; static oa_controller C;
#define HAS(x) (strstr(log_, x) != NULL)
/* BEFORE and then a text of locale/ */
static int said(const char *before, const char *text) { char t[1200]; (void)snprintf(t, sizeof t, "%s%s", before, text); return HAS(t); }
#define NOT_SENT T(vrc_no_frequency)
static void rec(const char *f, ...) { va_list a; size_t n = strlen(log_); va_start(a, f); vsnprintf(log_ + n, sizeof log_ - n, f, a); va_end(a); strcat(log_, "|"); }
static void clear(void) { log_[0] = 0; nm_ = 0; memset(M, 0, sizeof M); }
/* engine and library */
static oan_settings SET = {"", NULL, "1.3.0", 1, 1234567, "Test \xc3\x89ire", "Test Net\x01work"};
const oan_settings *oan_get_settings(void) { return &SET; }
oa *oan_session(void) { return (oa *)&nm_; }
int oan_connect(const oa_login *l) { connects++; rec("login %s role%d r%d", l->callsign, l->role, l->rating); return connect_rc; }
int oan_enabled(void) { return enabled; }
int oan_guard_begin(oan_guard *g) { (void)g; return enabled; }
void oan_guard_end(oan_guard *g) { (void)g; }
int oan_guard_mark(oan_guard *g) { (void)g; return 0; }
void oan_log(const char *f, ...) { va_list a; char b[256]; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); rec("log:%s", b); }
void oan_refused(void) { rec("REFUSED"); }
void oa_disconnect(oa *k) { (void)k; disconnects++; }
int oa_send(oa *k, const oa_msg *m) { int i = nm_++ & 7; (void)k; M[i] = *m; snprintf(T[i][0], 256, "%s", m->to_name ? m->to_name : ""); snprintf(T[i][1], 256, "%s", m->target_name ? m->target_name : ""); snprintf(T[i][2], 256, "%s", m->text ? m->text : m->argc ? m->argv[0] : ""); return 0; }
int oa_set_controller(oa *k, const oa_controller *c) { (void)k; C = *c; sets++; return 0; }
int oa_pose_now(oa *k, uint64_t id, oa_pose *o) { (void)k; if (id == 6) return -1; memset(o, 0, sizeof *o); o->lat = 51.25; return 0; }
int oa_find(oa *k, const char *c, oa_peer *o) { (void)k; (void)c; memset(o, 0, sizeof *o); o->rating = 5; return 0; }
void oa_get_status(oa *k, oa_status *o) { (void)k; o->rtt_ms = 42; }
static void (*post_fn)(void *); static void *post_arg;
int oan_post(void (*fn)(void *), void *arg) { post_fn = fn; post_arg = arg; return 0; }
static void posted(void) { void (*f)(void *) = post_fn; post_fn = NULL; if (f != NULL) f(post_arg); }
void ui_titles(void) { rec("title%d", G.phase); }
INT_PTR d_connect_dialog(HWND a, UINT b, WPARAM c, LPARAM d) { (void)a; (void)b; (void)c; (void)d; return 0; }
INT_PTR r_connect_dialog(HWND a, UINT b, WPARAM c, LPARAM d) { (void)a; (void)b; (void)c; (void)d; return 0; }
void d_title(void *w) { (void)w; }
static int sweatbox_used; static const char *news;
void oan_sweatbox_use(void) { sweatbox_used++; }
const char *oan_sweatbox_news(void) { const char *n = news; news = NULL; return n; }
extern const oan_client oan_client_glue;
/* voice */
static const oan_voice_client *V; static vl_row R[VL_MAX]; static size_t nr; static uint32_t prim, extra; static int anywhere, voice_events, voice_off, voice_end; static char heard_on[12][32], title_[300];
void oan_voice_begin(const oan_voice_client *c) { V = c; }
void oan_voice_rows(const vl_row *r, size_t n, uint32_t p, int a) { memset(R, 0, sizeof R); memcpy(R, r, n * sizeof *r); nr = n; prim = p; anywhere = a; }
void oan_voice_event(const oa_event *e) { (void)e; voice_events++; }
uint32_t oan_voice_freqs(uint32_t p, uint32_t out[VL_FREQS]) { memset(out, 0, VL_FREQS * sizeof out[0]); out[0] = p; if (p != 0) out[1] = extra; return p == 0 ? 0 : extra != 0 ? 2 : 1; }
void oan_voice_talkers(int row, char *out, size_t cap) { snprintf(out, cap, "%s", heard_on[row]); }
void oan_voice_off(void) { voice_off++; }
void oan_voice_end(void) { voice_end++; }
void ui_comms_title(HWND h, const char *t) { OK(h != NULL); snprintf(title_, sizeof title_, "%s", t); }
const oan_target vrc_targets[1];
/* the client's callbacks */
static void c_state(char *s, int o, int n, void *u) { (void)s; (void)u; rec("state%d>%d", o, n); }
static void c_text(char *s, const char *f, const char *t, const char *x, void *u) { (void)s; (void)u; rec("text %s>%s:%s", f, t, x); }
static void c_freq(char *s, const char *f, int n, const int *q, const char *x, void *u) { (void)s; (void)u; rec("freq %s %d %d:%s", f, n, q[0], x); }
static void c_pos(char *s, const char *c, const vpos *p, void *u) { (void)s; (void)u; rec("pos %s %.2f %.2f %d gs%d sq%04d %c d%d", c, p->lat, p->lon, p->alt, p->gs, p->squawk, p->mode, p->pdelta); }
static void c_atc(char *s, const char *c, const vatc *a, void *u) { (void)s; (void)u; rec("atc %s %d f%d r%d R%d @%.2f", c, a->freq, a->facility, a->range, a->rating, a->lat); }
static void c_1(char *s, const char *a, void *u) { (void)s; (void)u; rec("one %s", a); }
static void c_plan(char *s, const char *w, const vplan *p, void *u) { (void)s; (void)u; rec("plan %s %c %s tas%d %s-%s %s %d:%d r=%s", w, p->type, p->aircraft, p->tas, p->dep, p->dest, p->alt, p->hrs, p->min, p->route); }
static void c_2(char *s, const char *a, const char *b, void *u) { (void)s; (void)u; rec("two %s,%s", a, b); }
static void c_3(char *s, const char *a, const char *b, const char *c, void *u) { (void)s; (void)u; rec("three %s,%s,%s", a, b, c); }
static void c_query(char *s, const char *f, int op, const char *x, void *u) { (void)s; (void)u; (void)x; rec("query %s %d", f, op); }
static void c_reply(char *s, const char *f, int op, const char *a, const char *b, void *u) { (void)s; (void)u; rec("reply %s %d %s %s", f, op, a, b); }
static void c_pairs(char *s, const char *f, const char **kv, void *u) { (void)s; (void)u; rec("pairs %s", f); for (; kv[0]; kv += 2) rec("%s=%s", kv[0], kv[1]); }
static void c_atis(char *s, const char *f, int l, const char *t, void *u) { (void)s; (void)u; rec("atis %s %c %s", f, l, t); }
static void c_err(char *s, int c, const char *t, const char *w, void *u) { (void)s; (void)u; rec("err%d %s [%s]", c, t, w); }
static void c_shared(char *s, const char *f, const char *t, int i, const char *v, void *u) { (void)s; (void)u; rec("shared %s %s %d %s", f, t, i, v); }
static void c_track(char *s, const char *f, const char *t, int op, void *u) { (void)s; (void)u; rec("track %s %s %d", f, t, op); }
static void c_relief(char *s, const char *f, int on, void *u) { (void)s; (void)u; rec("relief %s %d", f, on); }
static void c_strip(char *s, const char *f, const char *t, int ty, const char **n, void *u) { (void)s; (void)u; rec("strip %s %s %d %s", f, t, ty, n[0] ? n[0] : "-"); }
static void c_help(char *s, const char *f, int on, const char *t, void *u) { (void)s; (void)u; rec("help %s %d %s", f, on, t); }
void *test_callback(int cb)
{
    switch (cb) {
    case CB_STATE: return (void *)c_state; case CB_TEXT: return (void *)c_text; case CB_FREQ_TEXT: return (void *)c_freq;
    case CB_POSITION: return (void *)c_pos; case CB_ATC: return (void *)c_atc; case CB_PLAN: return (void *)c_plan;
    case CB_HO_REQUEST: case CB_HO_CANCEL: return (void *)c_2; case CB_HO_ACCEPT: return (void *)c_3;
    case CB_QUERY: return (void *)c_query; case CB_REPLY: return (void *)c_reply; case CB_CAPS: case CB_PLANE_INFO: return (void *)c_pairs;
    case CB_ATIS: return (void *)c_atis; case CB_ERROR: return (void *)c_err; case CB_SHARED: return (void *)c_shared;
    case CB_TRACK: return (void *)c_track; case CB_RELIEF: return (void *)c_relief; case CB_STRIP: return (void *)c_strip;
    case CB_HELP: return (void *)c_help; default: return (void *)c_1;
    }
}
/* the client's profile: only the test's canaries are in it */
static void *r_get(void *s, vstr *r, vstr k) { (void)s; (void)k; real_reads++; memset(r, 0, sizeof *r); r->cap = 15; strcpy(r->u.buf, "REAL"); r->len = 4; return r; }
static int r_geti(void *s, vstr k) { (void)s; (void)k; real_reads++; return 77; }
static void r_set(void *s, vstr k, vstr v) { (void)s; (void)k; (void)v; real_writes++; }
static void r_seti(void *s, vstr k, int v) { (void)s; (void)k; (void)v; real_writes++; }
static void r_dirty(void *s, int on) { (void)s; (void)on; dirty++; }
static void h_assign(vstr *d, const char *p, size_t n) { if (n > 15) { d->u.ptr = malloc(n + 1); d->cap = (uint32_t)n; } memcpy(n > 15 ? d->u.ptr : d->u.buf, p, n); (n > 15 ? d->u.ptr : d->u.buf)[n] = 0; d->len = (uint32_t)n; }
static void h_delete(void *p, size_t n) { (void)n; free(p); }
static vstr str(const char *t) { vstr v; memset(&v, 0, sizeof v); v.cap = 15; h_assign(&v, t, strlen(t)); return v; }
static int get_is(const char *key, const char *want) { vstr r; int ok; d_get_string(NULL, &r, str(key)); ok = strcmp(vs(&r), want) == 0; if (!ok) printf("  %s is \"%s\"\n", key, vs(&r)); if (r.cap > 15) free(r.u.ptr); return ok; }
static void ev(int type, int code, int flags, const char *text) { oa_event e; memset(&e, 0, sizeof e); e.type = type; e.code = code; e.flags = flags; e.text = text; e.session = 9; oan_client_glue.on_event(&e); }
static void peer(int type, uint64_t id, int kind, const char *cs, const char *text) { oa_event e; memset(&e, 0, sizeof e); e.type = type; e.peer.session = id; e.peer.kind = kind; e.peer.rating = 3; strcpy(e.peer.callsign, cs); e.text = text; e.pose.lat = 53.42; e.pose.lon = -6.27; e.pose.alt_ft = 2999.6; e.pose.pressure_alt_ft = 2719.4; e.pose.gs_kt = 180.2; e.pose.squawk = 7000; e.pose.xpdr = 1; oan_client_glue.on_event(&e); }
static oa_event E;
static oa_msg *msg(int type, int op) { memset(&E, 0, sizeof E); E.type = OA_EV_MESSAGE; E.msg.type = type; E.msg.op = op; E.msg.from = 5; E.msg.from_name = "EIDW_TWR"; E.msg.to_name = E.msg.target_name = E.msg.name = E.msg.text = ""; return &E.msg; }
static void go(void) { oan_client_glue.on_event(&E); }
static int radio_n; static void OAN_THISCALL r_radio(void *nm, vstr t) { int f = 118600; (void)nm; (void)t; if (radio_n) d_freq_text(S, 1, &f, "typed"); }
/* a fixed-width font: one unit for each character */
/* the Communications window and its settings */
static struct { int khz, rx, tx; const char *name; } ROW[12]; static int keys_freed; static char COMMS[0x100], *comms_ = COMMS; static void *settings_ = COMMS;
static int row_of(vstr k, const char *begins) { size_t n = strlen(begins); int i = strncmp(vs(&k), begins, n) == 0 ? atoi(vs(&k) + n) : -1; OK(i >= 0 && i < 12); if (k.cap > 15) { free(k.u.ptr); keys_freed++; } return i < 0 ? 0 : i; }
static int c_geti(void *s, vstr k) { OK(s == COMMS); return ROW[row_of(k, "CommsEntryFreq")].khz; }
static void *c_get(void *s, vstr *r, vstr k) { const char *n = ROW[row_of(k, "CommsEntryName")].name; OK(s == COMMS); *r = str(n != NULL ? n : ""); return r; }
static unsigned char c_rx(void *s, int i) { OK(s == COMMS); return (unsigned char)ROW[i].rx; }
static unsigned char c_tx(void *s, int i) { OK(s == COMMS); return (unsigned char)ROW[i].tx; }
static void radios(void)
{
    vatc p;
    memset(&p, 0, sizeof p); p.freq = 118600; p.facility = 4; p.range = 50; p.lat = 53.42; p.lon = -6.27;
    d_own_position(S, &p);
    oan_client_glue.on_start(); OK(V != NULL && V->poll != NULL && V->announce != NULL && V->no_primary == TR(vrc_voice_no_primary) && V->list_says == TR(vrc_voice_list_says));
    V->poll(); OK(nr == 0 && prim == 118600); /* that window is not there yet */
    p_comms = &comms_; p_settings = &settings_; f_row_rx = c_rx; f_row_tx = c_tx; o_get_int = c_geti; o_get_string = c_get;
    V->poll(); OK(nr == 0);
    *(HWND *)(void *)(COMMS + 4) = S;
    ROW[0].khz = 118600; ROW[0].rx = ROW[0].tx = 1; ROW[0].name = "EIDW_TWR";
    ROW[3].khz = VRC_NO_FREQ; ROW[3].rx = 1; ROW[3].name = "none";
    ROW[11].khz = 121800; ROW[11].rx = 1; ROW[11].name = "Caf\xe9 with a name that is longer than forty letters";
    V->poll(); OK(nr == 2 && prim == 118600 && anywhere == 0); OK(R[0].row == 0 && R[0].khz == 118600 && R[0].rx && R[0].tx && !strcmp(R[0].name, "EIDW_TWR"));
    OK(R[1].row == 11 && R[1].khz == 121800 && R[1].rx && !R[1].tx && strncmp(R[1].name, "Caf\xc3\xa9 with", 10) == 0 && strlen(R[1].name) == 39); OK(keys_freed == 3);
    /* another frequency to transmit on: behind the primary one, and once */
    sets = 0; extra = 121800; V->announce(); OK(sets == 1 && C.nfreq == 2 && C.freq_khz[0] == 118600 && C.freq_khz[1] == 121800 && C.facility == 4); V->announce(); OK(sets == 1);
    extra = 0; V->announce(); OK(sets == 2 && C.nfreq == 1 && C.freq_khz[1] == 0);
    p.freq = VRC_NO_FREQ; d_own_position(S, &p); V->poll(); OK(prim == 0 && C.nfreq == 0); p.freq = 118600; d_own_position(S, &p);
    /* a supervisor needs no primary frequency */
    { int was = *(int *)(void *)(S + S_RATING); *(int *)(void *)(S + S_RATING) = 11; V->poll(); OK(anywhere == 1); *(int *)(void *)(S + S_RATING) = was; }
    /* who is heard, in its title */
    V->poll(); OK(title_[0] == 0);
    strcpy(heard_on[11], "EIN123, BAW12"); V->receive(11, 1); OK(!strcmp(title_, "RX 121.800 EIN123, BAW12"));
    strcpy(heard_on[0], "RYR1"); V->transmit(1, 1); OK(!strcmp(title_, "TX  RX 118.600 RYR1, 121.800 EIN123, BAW12"));
    { char small[12]; radio_title(small, sizeof small); OK(strlen(small) == 11); }
    heard_on[0][0] = heard_on[11][0] = 0; V->heard(""); OK(!strcmp(title_, "TX")); V->transmit(1, 0); OK(title_[0] == 0);
    voice_events = 0; ev(OA_EV_TALK, 1, 0, NULL); OK(voice_events == 1);
    strcpy(heard_on[0], "RYR1"); V->receive(0, 1); radio_off(); OK(voice_off == 1 && title_[0] == 0); heard_on[0][0] = 0; voice_off = 0;
    oan_client_glue.on_shutdown(); OK(voice_end == 1);
    o_get_int = r_geti; o_get_string = r_get;
}
static int chars(void *ud, const char *s) { int n = 0; (void)ud; for (; *s; s++) n += ((unsigned char)*s & 0xc0) != 0x80; return n; }
static int line_is(int room, const char *want) { char t[600]; net_line(t, sizeof t, room, chars, NULL); if (strcmp(t, want) != 0) printf("  got: %s\n", t); return strcmp(t, want) == 0; }
int main(void)
{
    *(char **)(void *)(NM + NM_SESSION) = S; p_manager = &nm;
    o_get_string = r_get; o_get_int = r_geti; o_set_string = r_set; o_set_int = r_seti; o_set_dirty = r_dirty; f_assign = h_assign; f_delete = h_delete;
    { char d[] = "/tmp/vrc-host-XXXXXX"; (void)d; SET.state_dir = getenv("VRC_TEST_STATE"); }
    OK(oan_client_glue.on_loaded() == 0); OK(sweatbox_used == 1);
    /* profile */
    OK(get_is("CID", "1234567")); OK(get_is("Password", "openfsd")); OK(get_is("Server", "Test Network")); OK(get_is("RealName", "Test \xc9ire"));
    OK(get_is("Callsign", "")); OK(d_get_int(NULL, str("Rating")) == 1); OK(d_get_int(NULL, str("Facility")) == 0);
    OK(real_reads == 0);
    G.dialog_command = 1;
    d_set_string(NULL, str("Password"), str("a password longer than fifteen")); d_set_string(NULL, str("CID"), str("999")); d_set_string(NULL, str("RealName"), str("Somebody Else Entirely")); d_set_string(NULL, str("Server"), str("X"));
    d_set_string(NULL, str("Callsign"), str("eidw_app")); d_set_int(NULL, str("Facility"), 5); d_set_int(NULL, str("Rating"), 4); d_set_dirty(NULL, 1);
    G.dialog_command = 0;
    { FILE *f; char p[600], l[64] = ""; snprintf(p, sizeof p, "%s\\last-position.txt", SET.state_dir); f = file_open(p, "r"); /* in that very folder */
      OK(f != NULL && fgets(l, sizeof l, f) != NULL && strcmp(l, "callsign=EIDW_APP\n") == 0); if (f != NULL) fclose(f);
      profile_init(); OK(get_is("Callsign", "EIDW_APP")); }
    OK(real_writes == 0); OK(dirty == 0); OK(get_is("Password", "openfsd")); OK(get_is("CID", "1234567")); OK(get_is("Callsign", "EIDW_APP"));
    OK(d_get_int(NULL, str("Facility")) == 5); OK(d_get_int(NULL, str("Rating")) == 4);
    OK(get_is("SectorFile", "REAL")); OK(d_get_int(NULL, str("VisRange")) == 77); OK(real_reads == 2);
    d_set_string(NULL, str("SectorFile"), str("a")); d_set_int(NULL, str("VisRange"), 1); d_set_dirty(NULL, 1); OK(real_writes == 2); OK(dirty == 1);
    /* connect */
    *(vstr *)(void *)(S + S_CALLSIGN) = str("EIDW_APP"); *(vstr *)(void *)(S + S_REALNAME) = str("Test"); *(vstr *)(void *)(S + S_CAPS) = str("ATCINFO=1:SECPOS=1");
    *(int *)(void *)(S + S_RATING) = 4; *(int *)(void *)(S + S_STATE) = VST_IDLE;
    clear(); OK(d_connect(S)); OK(HAS("state1>2")); OK(HAS("login EIDW_APP role2 r4")); d_connect(S); OK(connects == 1);
    clear(); ev(OA_EV_ONLINE, 0, 0, NULL); OK(HAS("state2>3"));
    { /* no sector file: said once, later, in the client's own words; then a real place */
        vatc p; double zero = 0.0; memset(&p, 0, sizeof p); p.freq = 119550; p.facility = 5; p.range = 150;
        clear(); d_own_position(S, &p); OK(sets == 1 && C.lat[0] == 0.0); OK(!HAS(T(vrc_nowhere))); posted(); OK(HAS(T(vrc_nowhere)));
        clear(); p.range = 151; p.lat = -70.0; p.lon = 83.0; d_own_position(S, &p); posted(); OK(sets == 2 && C.lat[0] == 0.0 && !HAS(T(vrc_nowhere)));
        p.lat = p.lon = zero / zero; d_own_position(S, &p); posted(); OK(sets == 2 && C.lat[0] == 0.0 && !HAS(T(vrc_nowhere)));
        p.lat = 0.0; p.lon = -6.27; d_own_position(S, &p); OK(sets == 3 && C.lon[0] == -6.27); /* on the equator is a place */
        sets = 0;
    }
    /* sends */
    { vatc p; memset(&p, 0, sizeof p); p.freq = 119550; p.facility = 5; p.range = 150; p.lat = 53.42; p.lon = -6.27; d_own_position(S, &p); OK(sets == 1 && C.nfreq == 1 && C.freq_khz[0] == 119550 && C.facility == 5 && C.range_nm == 150 && C.ncentres == 1);
      d_own_position(S, &p); OK(sets == 1); d_centre(S, 1, 52.7, -8.9); OK(sets == 2 && C.ncentres == 2 && C.lat[1] == 52.7); host_ms += 200000; p.freq = VRC_NO_FREQ; d_own_position(S, &p); OK(C.nfreq == 0 && C.ncentres == 1); OK(*(double *)(void *)(S + S_LAT) == 53.42); }
#define LAST M[(nm_ - 1) & 7]
#define LT T[(nm_ - 1) & 7]
    clear(); d_text(S, "EIN123", "caf\xe9"); OK(LAST.type == OA_MSG_TEXT && LAST.dest == OA_TO_PEER && !strcmp(LT[0], "EIN123") && !strcmp(LT[2], "caf\xc3\xa9"));
    d_text(S, "*S", "x"); OK(LAST.dest == OA_TO_SUPERVISORS); d_text(S, "*", "x"); OK(LAST.dest == OA_TO_ALL); d_text(S, "@19550&@21800", "x"); OK(LAST.dest == OA_TO_FREQUENCY && LAST.nfreq == 2 && LAST.freq_khz[1] == 121800);
    /* what a sweatbox takes for commands goes out as it was typed, also to a name nobody has */
    { int f = 199997; clear(); d_freq_text(S, 1, &f, "AAL123, taxi a b; hs 28L"); OK(nm_ == 1 && LAST.type == OA_MSG_TEXT && LAST.dest == OA_TO_FREQUENCY && LAST.nfreq == 1 && LAST.freq_khz[0] == 199997 && !strcmp(LT[2], "AAL123, taxi a b; hs 28L")); }
    clear(); d_text(S, "SWEATBOX", "p"); OK(nm_ == 1 && LAST.dest == OA_TO_PEER && !strcmp(LT[0], "SWEATBOX") && !strcmp(LT[2], "p")); d_text(S, "AAL123", "in 30 cto 28L"); OK(LAST.dest == OA_TO_PEER && !strcmp(LT[0], "AAL123") && !strcmp(LT[2], "in 30 cto 28L"));
    { int f[2] = {119550, 121800}, c = VRC_ATC_CHAT; d_freq_text(S, 2, f, "hi"); OK(LAST.dest == OA_TO_FREQUENCY && LAST.nfreq == 2 && LAST.freq_khz[0] == 119550); d_freq_text(S, 1, &c, "hi"); OK(LAST.dest == OA_TO_ATC_CHAT && LAST.nfreq == 0); }
    { int none = VRC_NO_FREQ, two[2] = {VRC_NO_FREQ, 119550}, was = nm_; /* no primary frequency: said, not lost in silence */
      clear(); d_freq_text(S, 1, &none, "x"); OK(nm_ == 0 && said("err5 ", NOT_SENT)); clear(); d_text(S, "@99998", "x"); OK(nm_ == 0 && HAS(NOT_SENT));
      clear(); d_freq_text(S, 2, two, "x"); OK(nm_ == 1 && LAST.nfreq == 1 && LAST.freq_khz[0] == 119550 && !HAS(NOT_SENT)); clear(); d_text(S, "@99998&@19550", "x"); OK(nm_ == 1 && LAST.nfreq == 1 && !HAS(NOT_SENT)); (void)was; }
    { o_radio_text = r_radio; radio_n = 0; clear(); d_radio_text(NULL, str("typed")); OK(nm_ == 0 && HAS(NOT_SENT)); clear(); d_radio_text(NULL, str("")); OK(!HAS(NOT_SENT));
      radio_n = 1; clear(); d_radio_text(NULL, str("typed")); OK(nm_ == 1 && LAST.freq_khz[0] == 118600 && !HAS(NOT_SENT)); }
    d_query(S, VQ_ATC, "EIDW_APP"); OK(LAST.op == OA_Q_ATC && LAST.dest == OA_TO_SERVER && LAST.target == 9); d_query(S, VQ_ATC, "EIDW_TWR"); OK(LAST.target == 0 && !strcmp(LT[1], "EIDW_TWR"));
    d_query(S, VQ_PLAN, "EIN123"); OK(LAST.type == OA_MSG_PLAN_REQUEST && !strcmp(LT[1], "EIN123")); d_query(S, VQ_ATIS, "EIDW_TWR"); OK(LAST.op == OA_Q_ATIS && !strcmp(LT[0], "EIDW_TWR")); d_query(S, VQ_CAPS, "SERVER"); OK(LAST.op == OA_Q_CAPS && LAST.dest == OA_TO_SERVER);
    d_reply(S, VQ_REALNAME, "EIN123", "sector"); OK(LAST.type == OA_MSG_REPLY && LAST.argc == 3); d_atis(S, "EIN123", 'T', "line"); OK(LAST.type == OA_MSG_ATIS && LAST.op == 2);
    d_ho_request(S, "EISN_CTR", "EIN123"); OK(LAST.type == OA_MSG_HANDOFF && LAST.op == 1); d_ho_cancel(S, "EISN_CTR", "EIN123"); OK(LAST.op == 4);
    d_shared(S, NULL, "EIN123", 4, "090"); OK(LAST.op == OA_ATC_TEMP_ALT && LAST.dest == OA_TO_ATC_NEARBY && !strcmp(LT[2], "090")); d_shared(S, "EISN_CTR", "EIN123", 0, "DCT"); OK(LAST.op == OA_ATC_SCRATCHPAD && LAST.dest == OA_TO_PEER); d_shared(S, NULL, "EIN123", 2, "4321"); OK(LAST.op == OA_ATC_BEACON); d_shared(S, NULL, "EIN123", 3, "330"); OK(LAST.op == OA_ATC_FINAL_ALT);
    d_track(S, NULL, "EIN123", 0); OK(LAST.op == OA_ATC_INIT_TRACK); d_track(S, NULL, "EIN123", 1); OK(LAST.op == OA_ATC_DROP_TRACK); d_track(S, "EISN_CTR", "EIN123", 4); OK(LAST.type == OA_MSG_POINTOUT && !strcmp(LT[0], "EISN_CTR"));
    { const char *n[] = {"a", "b", NULL}; d_strip(S, "EISN_CTR", "EIN123", 2, n); OK(LAST.op == OA_ATC_STRIP && LAST.argc == 3); }
    { vplan p = {'I', "A320/L", 440, "EIDW", 1200, 0, "35000", "EGLL", 1, 5, 3, 0, "EGKK", "RMK/", "DCT"}; d_amend(S, "EIN123", &p); OK(LAST.type == OA_MSG_FLIGHT_PLAN && LAST.op == 2 && !strcmp(LT[1], "EIN123")); }
    d_kill(S, "EIN123", "why"); OK(LAST.type == OA_MSG_KILL); d_metar(S, "EIDW"); OK(LAST.type == OA_MSG_METAR_REQUEST); d_relief(S, 1); OK(LAST.op == OA_ATC_RELIEF); d_help(S, 0, ""); OK(LAST.op == OA_ATC_HELP_CANCEL);
    clear(); d_ping(S, "SERVER"); { char t[240]; text_snprintf(t, sizeof t, T(vrc_command_ping), 42ul); OK(said("err5 ", t)); } clear(); d_ping(S, "EIN123"); OK(HAS(T(vrc_command_ping_other)) && !HAS("42")); clear(); d_ver(S, "EISN_CTR"); d_ob(S, "x"); OK(HAS(T(vrc_command_version)) && HAS(T(vrc_command_not_available))); OK(nm_ == 0);
    /* events */
    clear(); peer(OA_EV_PEER_APPEAR, 3, OA_PILOT, "EIN123", NULL); OK(HAS("pos EIN123 53.42 -6.27 3000 gs180 sq7000 N d-280")); clear(); peer(OA_EV_POSITION, 3, OA_PILOT, "EIN123", NULL); OK(HAS("pos EIN123"));
    clear(); peer(OA_EV_PEER_RENAMED, 3, OA_PILOT, "EIN123_2", "EIN123"); OK(HAS("one EIN123|pos EIN123_2")); clear(); peer(OA_EV_PEER_LEAVE, 3, OA_PILOT, "EIN123_2", NULL); OK(HAS("one EIN123_2"));
    { oa_msg *m = msg(OA_MSG_ATC_CONFIG, 0); clear(); m->facility = 4; m->range_nm = 40; m->nfreq = 1; m->freq_khz[0] = 118600; go(); OK(HAS("atc EIDW_TWR 118600 f4 r40 R5 @51.25")); clear(); peer(OA_EV_POSITION, 5, OA_ATC, "EIDW_TWR", NULL); OK(HAS("atc EIDW_TWR 118600 f4 r40 R5 @53.42")); clear(); peer(OA_EV_POSITION, 77, OA_ATC, "EGLL_TWR", NULL); OK(!HAS("atc")); m->from = 6; go(); OK(HAS("@53.42")); m->from = 5; clear(); peer(OA_EV_PEER_CHANGED, 5, OA_ATC, "EIDW_TWR", NULL); OK(HAS("atc EIDW_TWR 118600 f4 r40 R3")); }
    { oa_msg *m = msg(OA_MSG_HANDOFF, 1); clear(); m->target = 3; m->target_name = "EIN123"; go(); OK(HAS("two EIDW_TWR,EIN123")); clear(); d_ho_cancel(S, "EIDW_TWR", "EIN123"); OK(LAST.op == 3); m = msg(OA_MSG_HANDOFF, 2); m->target_name = "EIN123"; go(); OK(HAS("three EIDW_APP,EIDW_TWR,EIN123")); }
    { oa_msg *m = msg(OA_MSG_ATC_DATA, OA_ATC_TEMP_ALT); clear(); m->target_name = "EIN123"; m->argc = 1; m->argv[0] = "090"; go(); OK(HAS("shared EIDW_TWR EIN123 4 090")); m = msg(OA_MSG_POINTOUT, 0); m->target_name = "EIN123"; go(); OK(HAS("track EIDW_TWR EIN123 4")); m = msg(OA_MSG_ATC_DATA, OA_ATC_STRIP); m->target_name = "EIN123"; m->argc = 2; m->argv[0] = "1"; m->argv[1] = "n"; go(); OK(HAS("strip EIDW_TWR EIN123 1 n")); }
    clear(); ev(OA_EV_SWEATBOX, 0, 0, NULL); OK(log_[0] == 0); news = "There is a sweatbox."; ev(OA_EV_SWEATBOX, 0, 0, NULL); OK(HAS("text SERVER>EIDW_APP:There is a sweatbox."));
    { oa_msg *m = msg(OA_MSG_TEXT, 0); clear(); m->dest = OA_TO_PEER; m->to = 9; m->from_name = "SWEATBOX"; m->text = "AAL123: taxi: there is no taxiway Q"; go(); OK(HAS("text SWEATBOX>EIDW_APP:AAL123: taxi: there is no taxiway Q")); }
    { oa_msg *m = msg(OA_MSG_TEXT, 0); clear(); m->dest = OA_TO_PEER; m->to = 9; m->text = "hello"; go(); OK(HAS("text EIDW_TWR>EIDW_APP:hello")); m->dest = OA_TO_FREQUENCY; m->nfreq = 1; m->freq_khz[0] = 119550; go(); OK(HAS("freq EIDW_TWR 1 119550:hello")); m->dest = OA_TO_ATC_CHAT; go(); OK(HAS("freq EIDW_TWR 1 149999:hello")); m->text = "a\r\nb\x07"; m->dest = OA_TO_PEER; go(); OK(HAS(":a  b |")); m->text = "hello"; m->dest = OA_TO_SUPERVISORS; go(); OK(HAS(">*S:hello")); m = msg(OA_MSG_NOTICE, 1); m->from = 0; m->from_name = ""; m->text = "motd"; go(); OK(HAS("text SERVER>EIDW_APP:motd")); }
    { oa_msg *m = msg(OA_MSG_REPLY, OA_Q_ATC); clear(); m->from = 0; m->from_name = ""; m->target = 9; m->argc = 1; m->argv[0] = "Y"; go(); OK(HAS("reply SERVER 6 Y EIDW_APP")); m = msg(OA_MSG_REPLY, OA_Q_CAPS); m->argc = 1; m->argv[0] = "ATCINFO=1"; go(); OK(HAS("pairs EIDW_TWR|ATCINFO=1")); m = msg(OA_MSG_QUERY, OA_Q_ATIS); go(); OK(HAS("query EIDW_TWR 3")); m = msg(OA_MSG_QUERY, OA_Q_CAPS); go(); OK(LAST.type == OA_MSG_REPLY && LAST.argc == 2 && !strcmp(LAST.argv[1], "SECPOS=1")); m = msg(OA_MSG_ATIS, 2); m->text = "line"; go(); OK(HAS("atis EIDW_TWR T line")); }
    { oa_msg *m = msg(OA_MSG_FLIGHT_PLAN, 3); oa_plan p; clear(); memset(&p, 0, sizeof p); p.rules = "V"; p.aircraft = "C172"; p.tas = "110"; p.dep = "EIDW"; p.dest = "EICK"; p.alt = "4500"; p.hrs_enroute = "1"; p.min_enroute = "20"; p.route = "DCT"; m->target_name = "EIN123"; m->plan = &p; go(); OK(HAS("plan EIN123 V C172 tas110 EIDW-EICK 4500 1:20 r=DCT")); }
    { oa_msg *m = msg(OA_MSG_ERROR, 0); clear(); m->code = 7; m->text = "No such callsign"; m->target_name = "XX"; go(); OK(HAS("err7 No such callsign [XX]")); m->code = 11; go(); OK(HAS("err5 ")); }
    radios();
    /* a server restart drops nothing */
    clear(); ev(OA_EV_RECONNECTING, 0, 0, "x"); d_purge(NULL); ev(OA_EV_ONLINE, 0, OA_ONLINE_AGAIN, NULL); OK(!HAS("state")); OK(!HAS("one ")); OK(HAS("title3") && HAS("title2")); OK(said("text SERVER>EIDW_APP:", T(vrc_online_again)) && said("err5 ", T(vrc_reconnecting))); OK(*(int *)(void *)(S + S_STATE) == VST_CONNECTED);
    /* the ends */
    d_disconnect(S, -1); OK(disconnects == 1); clear(); ev(OA_EV_OFFLINE, OA_OFF_REQUESTED, 0, ""); OK(HAS("state3>4")); d_disconnect(S, -1); OK(disconnects == 1);
    clear(); OK(d_connect(S)); { oa_event e; memset(&e, 0, sizeof e); e.type = OA_EV_OFFLINE; e.code = OA_OFF_REFUSED; e.error = 1; e.text = "Callsign in use"; oan_client_glue.on_event(&e); } OK(said("err5 ", T(vrc_refused_callsign_in_use))); OK(HAS("state2>5"));
    clear(); OK(d_connect(S)); ev(OA_EV_ONLINE, 0, 0, NULL); ev(OA_EV_OFFLINE, OA_OFF_KILLED, 0, "bye"); OK(HAS("one bye") && HAS("state3>4"));
    clear(); connect_rc = -1; OK(!d_connect(S)); OK(HAS("state2>5")); connect_rc = 0;
    /* adapter off: no fallback to the client's own network */
    { int was = *(int *)(void *)(S + S_STATE); /* the adapter gives up: "disconnected" only when it was connected */
      *(int *)(void *)(S + S_STATE) = VST_IDLE; clear(); oan_client_glue.on_disabled("x"); OK(!HAS("state"));
      *(int *)(void *)(S + S_STATE) = VST_CONNECTED; clear(); oan_client_glue.on_disabled("x"); OK(HAS("state3>4"));
      *(int *)(void *)(S + S_STATE) = was; }
    enabled = 0; clear(); { int c = connects; vstr t; unsigned char n[0x100] = {0}; OK(!d_connect(S)); OK(connects == c); OK(HAS("REFUSED")); OK(HAS(">5") && !HAS(T(vrc_callsign_invalid))); d_token(NULL, &t); OK(!strcmp(vs(&t), "openfsd")); d_server_list(n); OK(n[NM_SERVERS_READY] == 1); d_wire(S, "#AA%s"); }
    { /* the gates' refusals: nothing connects, the seven account keys hold and take nothing, the other settings go on */
        static const char *const SEVEN[] = {"Callsign", "RealName", "CID", "Password", "Server"};
        int c = connects, reads, i; vstr r;
        clear(); OK(r_connect(S) == 0); OK(connects == c); OK(HAS("REFUSED") && !HAS("state"));
        r_token(NULL, &r); OK(r.len == 0 && r.cap == 15u);
        for (reads = real_reads, i = 0; i < 5; i++) { r_get_string(NULL, &r, str(SEVEN[i])); OK(r.len == 0); }
        (void)r_get_int(NULL, str("Facility")); (void)r_get_int(NULL, str("Rating")); OK(real_reads == reads);
        r_get_string(NULL, &r, str("SectorFile")); OK(strcmp(vs(&r), "REAL") == 0); OK(r_get_int(NULL, str("VisRange")) == 77); OK(real_reads == reads + 2);
        for (reads = real_writes, i = 0; i < 5; i++) r_set_string(NULL, str(SEVEN[i]), str("a value longer than fifteen characters"));
        r_set_int(NULL, str("Facility"), 3); r_set_int(NULL, str("Rating"), 3); OK(real_writes == reads);
        r_set_string(NULL, str("SectorFile"), str("x")); r_set_int(NULL, str("VisRange"), 5); OK(real_writes == reads + 2);
    }
    { struct addrinfo *r = (struct addrinfo *)1; struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x08080808); OK(d_getaddrinfo("x", NULL, NULL, &r) != 0 && r == NULL); r = (struct addrinfo *)1; OK(r_getaddrinfo("localhost", NULL, NULL, &r) != 0 && r == NULL); OK(r_gethostbyname("localhost") == NULL); a.sin_addr.s_addr = htonl(0x7f000001); OK(r_ws_connect(1, (struct sockaddr *)(void *)&a, sizeof a) == SOCKET_ERROR && r_ws_sendto(1, "", 0, 0, (struct sockaddr *)(void *)&a, sizeof a) == SOCKET_ERROR); a.sin_addr.s_addr = htonl(0x08080808); OK(d_gethostbyname("x.example") == NULL); OK(d_ws_connect(1, (struct sockaddr *)(void *)&a, sizeof a) == SOCKET_ERROR); OK(d_ws_sendto(1, "", 0, 0, (struct sockaddr *)(void *)&a, sizeof a) == SOCKET_ERROR); }
    { /* titles: only the connection's part changes */
        char o[200];
        OK(ui_title("[1] VRC 1.3.0 - \"Default\" - Not connected - Filters Enabled", "Net", "Offline", o, sizeof o) &&
           strcmp(o, "[1] VRC 1.3.0 - \"Default\" - Net: Offline - Filters Enabled") == 0);
        OK(ui_title("[2] VRC - Connected to server: A - B - Quicklook Enabled", "Net", "Online", o, sizeof o) &&
           strcmp(o, "[2] VRC - Net: Online - Quicklook Enabled") == 0);
        OK(ui_title("VRC - Not connected - Filters Enabled - Quicklook Enabled", "N", "Online", o, sizeof o) &&
           strcmp(o, "VRC - N: Online - Filters Enabled - Quicklook Enabled") == 0);
        OK(ui_title("VRC - Connected to server: X", "N", "Online", o, sizeof o) && strcmp(o, "VRC - N: Online") == 0);
        OK(!ui_title("VRC 1.3.0", "N", "Online", o, sizeof o) && !ui_title("VRC - Not connected", "N", "Online", o, 8));
    }
    { /* the line in the connect window: all of it, or the longer name shortened; the CID stays */
        SET.network = "Test Network"; SET.real_name = "Test \xc3\x89ire"; profile_init();
        OK(line_is(0, "Test Network \xc2\xb7 Test \xc3\x89ire (1234567)")); OK(line_is(34, "Test Network \xc2\xb7 Test \xc3\x89ire (1234567)")); OK(!strcmp(net_name(), "Test Network"));
        OK(line_is(33, "Test Netwo\xe2\x80\xa6 \xc2\xb7 Test \xc3\x89ire (1234567)")); OK(line_is(27, "Test N\xe2\x80\xa6 \xc2\xb7 Test \xc3\x89\xe2\x80\xa6 (1234567)")); OK(line_is(5, "Test\xe2\x80\xa6 \xc2\xb7 Test\xe2\x80\xa6 (1234567)"));
        SET.network = "Flight Simulation Friends of Western Europe and the North Seas 1"; SET.real_name = ""; profile_init();
        OK(!strcmp(net_name(), "Flight Simulation Friends of Western Eur\xe2\x80\xa6")); OK(line_is(30, "Flight Simulation F\xe2\x80\xa6 \xc2\xb7 1234567")); OK(line_is(0, "Flight Simulation Friends of Western Europe and the North Seas 1 \xc2\xb7 1234567"));
        { char full[300]; memset(full, 'x', 255); full[255] = '\0'; SET.network = full; SET.real_name = full; profile_init(); { char t[600]; net_line(t, sizeof t, 60, chars, NULL); OK(chars(NULL, t) <= 60 && strstr(t, "(1234567)") != NULL); } }
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
