/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox terminal without a terminal (gui/sbxterm.h, gui/lineedit.h). */
#include <stdio.h>
#include <string.h>

#include "core/json.h"
#include "gui/lineedit.h"
#include "gui/sbxterm.h"
#include "sweatbox/sim.h"
#include "text/gui.h"
#include "harness.h"
#include "suites.h"

/* ---- its own words ---- */

static void test_words(void)
{
    st_do d;
    char err[400], one[32], want[400];
    const char *k2;
    size_t n;
    int i;
    T_CASE("no word of its own hides a command");
    for (i = 0; i < ST_WORDS; i++) {
        const st_word *w = st_word_at(i);
        const sbx_cmd *k = sbx_cmd_find(w->name, strlen(w->name));
        T_ASSERT(k == NULL || (k->flags & SBX_C_HIDDEN));
        for (k2 = w->also; *k2 != '\0'; k2 += n + (k2[n] == ' ')) {
            n = strcspn(k2, " ");
            k = sbx_cmd_find(k2, n); /* "exit" alone means nothing to an aircraft: the taxiway is missing */
            T_ASSERT(k == NULL || (k->flags & SBX_C_HIDDEN) || (i == ST_QUIT && k->params[0] != '['));
            T_EQ_INT(st_word_find(k2, n), i);
            T_EQ_INT(st_word_find(k2, n - 1u), -1);
        }
        T_EQ_INT(st_word_find(w->name, strlen(w->name)), i);
        memcpy(one, w->name, strlen(w->name) + 1u);
        one[0] = (char)(one[0] - 32);
        T_EQ_INT(st_word_find(one, strlen(one)), i);
    }
    T_EQ_INT(st_word_find("exit", 4), ST_QUIT);
    T_EQ_INT(st_line_word(" exit "), ST_QUIT);
    T_EQ_INT(st_line_word("quit now"), ST_QUIT);
    T_EQ_INT(st_line_word("exit e6"), -1); /* for an aircraft */
    T_EQ_INT(st_line_word("Upload a.json"), ST_PUT);
    T_EQ_INT(st_line_word(""), -1);
    T_EQ_INT(st_word_find("Upload", 6), ST_PUT);
    T_EQ_INT(st_word_find("send", 4), ST_PUT);
    T_EQ_INT(st_word_find("load", 4), ST_USE);
    T_EQ_INT(st_word_find("download", 8), ST_GET);
    T_EQ_INT(st_word_find("upload send", 11), -1);
    T_EQ_INT(st_word_find("pu", 2), -1);
    T_EQ_INT(st_word_find("", 0), -1);
    T_ASSERT(st_word_at(-1) == NULL && st_word_at(ST_WORDS) == NULL);

    T_CASE("files and names");
    T_EQ_INT(st_parse("put lessons/EIDW morning.scenario.json as early birds", &d, err, sizeof err), 0);
    T_EQ_INT(d.word, ST_PUT);
    T_EQ_STR(d.a, "lessons/EIDW morning.scenario.json");
    T_EQ_STR(d.b, "early birds");
    T_EQ_INT(st_parse("use \"x as y.apt\"", &d, err, sizeof err), 0);
    T_EQ_STR(d.a, "x as y.apt");
    T_EQ_STR(d.b, "");
    T_EQ_INT(st_parse("PUT 'it.apt'  AS  EIDW ", &d, err, sizeof err), 0);
    T_EQ_STR(d.a, "it.apt");
    T_EQ_STR(d.b, "EIDW");
    T_EQ_INT(st_parse("get scenario early birds as \"/tmp/a b.air\"", &d, err, sizeof err), 0);
    T_EQ_INT(d.kind, V2_SBX_F_SCENARIO);
    T_EQ_STR(d.a, "early birds");
    T_EQ_STR(d.b, "/tmp/a b.air");
    T_EQ_INT(st_parse("get navdata EIDW 2601", &d, err, sizeof err), 0);
    T_EQ_INT(d.kind, V2_SBX_F_NAVDATA);
    T_EQ_STR(d.a, "EIDW 2601");
    T_EQ_INT(st_parse("get x", &d, err, sizeof err), -1);
    (void)text_snprintf(want, sizeof want, T(gui_terminal_write_so), "get airport|scenario|saved|navdata NAME [as FILE]");
    T_EQ_STR(err, want);
    T_EQ_INT(st_parse("get airport", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("put", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("put x as ", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("quit now", &d, err, sizeof err), -1);

    T_CASE("wait and watch");
    T_EQ_INT(st_parse("wait 2.5", &d, err, sizeof err), 0);
    T_ASSERT(d.seconds > 2.49 && d.seconds < 2.51 && d.a[0] == '\0');
    T_EQ_INT(st_parse("wait 60 for EIN123 holding", &d, err, sizeof err), 0);
    T_EQ_STR(d.a, "EIN123 holding");
    T_EQ_INT(d.none, 0);
    T_EQ_INT(st_parse("wait 60 for no waiting", &d, err, sizeof err), 0);
    T_EQ_STR(d.a, "waiting");
    T_EQ_INT(d.none, 1);
    T_EQ_INT(st_parse("wait 60 for", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("wait 60 until", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("wait -1", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("wait 1e9", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("wait nan", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("wait x", &d, err, sizeof err), -1);
    T_EQ_INT(st_parse("watch", &d, err, sizeof err), 0);
    T_ASSERT(!d.none && d.a[0] == '\0');
    T_EQ_INT(st_parse("watch off", &d, err, sizeof err), 0);
    T_EQ_INT(d.none, 1);
    T_EQ_INT(st_parse("watch ground", &d, err, sizeof err), 0);
    T_EQ_STR(d.a, "ground");
    T_EQ_INT(st_parse("fly", &d, err, sizeof err), -1);
}

/* ---- completion ---- */

static v2_sbx_file files_[3];
static v2_sbx_aircraft ac_[2];
static sbxc_view view_;

static void views(void)
{
    memset(files_, 0, sizeof files_);
    memset(ac_, 0, sizeof ac_);
    memset(&view_, 0, sizeof view_);
    files_[0].kind = V2_SBX_F_AIRPORT;
    memcpy(files_[0].name, "EIDW", 5);
    files_[1].kind = V2_SBX_F_SCENARIO;
    memcpy(files_[1].name, "early birds", 12);
    files_[2].kind = V2_SBX_F_SCENARIO;
    memcpy(files_[2].name, "Early evening", 14);
    memcpy(ac_[0].callsign, "EIN123", 7);
    memcpy(ac_[1].callsign, "RYR45P", 7);
    ac_[0].session = 1;
    ac_[1].session = 2;
    view_.files = files_;
    view_.nfiles = 3;
    view_.ac = ac_;
    view_.nac = 2;
}

/* The line after Tab. *file: where a file's name begins, else -1. */
static const char *tab(const char *line, long *file)
{
    static char z[256];
    sct_names x = {0};
    sct_hint h;
    size_t n = strlen(line);
    memset(&x, 0, sizeof x);
    x.v = &view_;
    x.mine = "";
    x.nav = NULL;
    memcpy(z, line, n + 1u);
    st_complete(z, n, &x, &h, file);
    if (*file < 0)
        (void)st_take_common(z, sizeof z, n, &h);
    return z;
}

static void test_complete(void)
{
    long f;
    views();
    T_CASE("completion");
    T_EQ_STR(tab("pu", &f), "pu"); /* put, push */
    T_EQ_STR(tab("put", &f), "put ");
    T_EQ_STR(tab("cro", &f), "cross ");
    T_EQ_STR(tab("ta", &f), "taxi"); /* taxi, taxispeed */
    T_EQ_STR(tab("ei", &f), "EIN123, ");
    T_EQ_STR(tab("EIN123, cro", &f), "EIN123, cross ");
    T_EQ_STR(tab("get sc", &f), "get scenario ");
    T_EQ_STR(tab("get airport ", &f), "get airport EIDW");
    T_EQ_STR(tab("get scenario ea", &f), "get scenario early "); /* two begin so */
    T_EQ_STR(tab("get scenario early b", &f), "get scenario early birds");
    T_EQ_INT(f, -1);
    (void)tab("put les", &f);
    T_EQ_INT((int)f, 4);
    (void)tab("list; use a b/c", &f);
    T_EQ_INT((int)f, 10);
    (void)tab("get scenario early birds as x", &f);
    T_EQ_INT((int)f, 28);
    (void)tab("run ", &f);
    T_EQ_INT((int)f, 4);
    (void)tab("put x.apt as na", &f);
    T_EQ_INT((int)f, -1);
    (void)tab("", &f);
    T_EQ_INT((int)f, -1);
}

static void test_common(void)
{
    sct_hint h;
    char z[32] = "a ca z";
    memset(&h, 0, sizeof h);
    T_CASE("what offers have in common");
    h.from = 2;
    h.to = 4;
    T_EQ_INT((int)st_take_common(z, sizeof z, 4, &h), 0);
    h.n = 2;
    memcpy(h.v[0].text, "caf\xC3\xA9 ", 7);
    memcpy(h.v[1].text, "caf\xC3\xA8 ", 7);
    T_EQ_INT((int)st_take_common(z, sizeof z, 4, &h), 5); /* not half a character */
    T_EQ_STR(z, "a caf z");
    h.to = 5;
    T_EQ_INT((int)st_take_common(z, sizeof z, 5, &h), 0);
    T_EQ_STR(z, "a caf z");
}

/* ---- text ---- */

static void is(buf *b, const char *want)
{
    T_EQ_MEM(b->p, b->len, want);
    buf_reset(b);
}

static void test_text(void)
{
    buf b;
    sbxc_line l;
    v2_sbx_session s;
    char p[128], q[14], want[192], red[224], paused[96];
    buf_init(&b, 65536);
    T_CASE("nothing from elsewhere moves the cursor");
    st_clean(&b, "a\x1b[2Jb\r\nc\x7f\xC2\x9B" "1md\te\xC3\xA9", 19);
    is(&b, "a?[2Jb??c??1md e\xC3\xA9");
    memset(&l, 0, sizeof l);
    l.kind = V2_SBX_R_OK;
    st_line(&b, &l, 1);
    is(&b, "");
    l.kind = V2_SBX_R_ERROR;
    st_line(&b, &l, 0);
    (void)text_snprintf(want, sizeof want, T(gui_terminal_error), T(gui_terminal_refused));
    is(&b, want);
    memcpy(l.callsign, "EIN123", 7);
    memcpy(l.text, "No.", 4);
    st_line(&b, &l, 0);
    (void)text_snprintf(want, sizeof want, T(gui_terminal_error), "EIN123: No.");
    is(&b, want);
    st_line(&b, &l, 1);
    snprintf(red, sizeof red, "\x1b[1;31m%s\x1b[0m", want);
    is(&b, red);
    l.kind = V2_SBX_R_REPORT;
    memcpy(l.text, "EIN123 is here", 15); /* it says who already */
    st_line(&b, &l, 0);
    is(&b, "EIN123 is here");

    T_CASE("the prompt");
    memset(&s, 0, sizeof s);
    st_prompt(p, sizeof p, NULL, "", "");
    snprintf(want, sizeof want, "%s> ", T(gui_terminal_prompt_no_session));
    T_EQ_STR(p, want);
    st_prompt(p, sizeof p, &s, "", "");
    snprintf(want, sizeof want, "%s> ", T(gui_terminal_prompt_no_airport));
    T_EQ_STR(p, want);
    memcpy(s.icao, "EIDW", 5);
    s.paused = 1;
    st_prompt(p, sizeof p, &s, "", "EIN123");
    (void)text_snprintf(paused, sizeof paused, T(gui_terminal_prompt_paused), "EIDW");
    snprintf(want, sizeof want, "%s EIN123> ", paused);
    T_EQ_STR(p, want);
    s.paused = 0;
    st_prompt(p, sizeof p, &s, "XXDB", "EIN123"); /* they work at another airport of the session: that is where a command goes */
    T_EQ_STR(p, "XXDB EIN123> ");
    s.paused = 1;
    st_prompt(q, sizeof q, &s, "", "EIN123"); /* cut, and ended */
    T_ASSERT(strlen(q) < sizeof q);

    T_CASE("words stay whole");
    st_wrap(&b, "one two three four five six seven", 33, 25);
    is(&b, "one two three four five\n  six seven");
    st_wrap(&b, "\x1b[1mone two\x1b[0m three four five", 31, 25);
    is(&b, "\x1b[1mone two\x1b[0m three four five");
    st_wrap(&b, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa b", 44, 25); /* a path is not cut */
    is(&b, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n  b");
    st_wrap(&b, "", 0, 25);
    is(&b, "");
    st_wrap(&b, "   ", 3, 25);
    is(&b, "   ");
    buf_free(&b);
}

static void test_table(void)
{
    sct_list l;
    v2_sbx_aircraft a[5];
    v2_sbx_session s;
    buf b;
    char want[200];
    int w, h, i;
    memset(a, 0, sizeof a);
    memset(&l, 0, sizeof l);
    memset(&s, 0, sizeof s);
    memcpy(s.icao, "EIDW", 5);
    s.elapsed_s = 3725;
    for (i = 0; i < 5; i++) {
        memcpy(a[i].callsign, "EIN123\xC3\xA9", 9);
        a[i].callsign[5] = (char)('1' + i);
        a[i].session = (uint64_t)i + 1u;
        memcpy(a[i].type, "B738", 5);
        memcpy(a[i].status, "Holding short of runway 28L at a very long place", 49);
        memcpy(a[i].todo, "Taxi to 28L via F B4 and then some more of it", 46);
        a[i].alt_ft = i == 0 ? -12 : 41000;
        a[i].gs_kt = 480;
        a[i].st = SBX_ST_HOLD_SHORT;
    }
    T_EQ_INT(sct_list_update(&l, a, 5, 0), 0);
    buf_init(&b, 1u << 20);
    T_CASE("every row of the live list has the same width, at every size");
    for (w = 40; w <= 220; w += 3)
        for (h = 4; h <= 12; h++) {
            int rows = 1, n = 0;
            size_t k;
            buf_reset(&b);
            st_table(&b, &l, &s, "", w, h, 0);
            buf_putc(&b, '\n');
            for (k = 0; k < b.len; k++) {
                unsigned char c = (unsigned char)b.p[k];
                if (c == '\r')
                    continue;
                if (c == '\n') {
                    T_EQ_INT(n, w > 40 ? w - 1 : 39);
                    n = 0;
                    rows++;
                } else
                    n += (c & 0xC0u) != 0x80u;
            }
            T_EQ_INT(rows - 1, h);
        }
    buf_reset(&b);
    st_table(&b, &l, &s, "", 200, 12, 1);
    buf_putc(&b, '\0');
    (void)text_snprintf(want, sizeof want, T(gui_terminal_list_head), "EIDW", "1:02:05", 5, 5);
    T_ASSERT(strstr((char *)b.p, want) != NULL);
    T_ASSERT(strstr((char *)b.p, "Taxi to 28L via F B4") != NULL);
    buf_reset(&b);
    st_table(&b, &l, NULL, "", 46, 5, 0);
    buf_putc(&b, '\0');
    (void)text_snprintf(want, sizeof want, TN(gui_terminal_list_more, 4), 4);
    T_ASSERT(strstr((char *)b.p, want) != NULL);
    T_ASSERT(strstr((char *)b.p, "\xE2\x80\xA6") != NULL);
    T_ASSERT(strstr((char *)b.p, T(gui_terminal_list_code)) == NULL && strstr((char *)b.p, T(gui_terminal_list_feet)) != NULL);
    buf_free(&b);
    sct_list_free(&l);
}

/* ---- JSON ---- */

static void parses(buf *b, const char *key, const char *want)
{
    json_tok t[400];
    char v[200];
    int n = json_parse(buf_slice(b), t, 400), at;
    T_ASSERT(n > 0);
    if (n > 0) {
        at = json_get(t, 0, key);
        T_ASSERT(at >= 0);
        if (at >= 0 && want != NULL) {
            T_EQ_INT(json_string(&t[at], v, sizeof v), 0);
            T_EQ_STR(v, want);
        }
    }
    buf_reset(b);
}

static void test_json(void)
{
    buf b;
    sbxc_line l;
    v2_sbx_session s;
    v2_sbx_aircraft a;
    memset(&l, 0, sizeof l);
    memset(&s, 0, sizeof s);
    memset(&a, 0, sizeof a);
    buf_init(&b, 1u << 16);
    T_CASE("each event is an object");
    memcpy(l.text, "say \"no\"\\ \x01", 12);
    l.cmd = 7;
    st_json_line(&b, &l, "", 0);
    parses(&b, "event", "sent");
    l.kind = V2_SBX_R_ERROR;
    st_json_line(&b, &l, "a \"b\".txt", 12);
    T_ASSERT(b.len < 4096 && memchr(b.p, '\n', b.len) == NULL);
    parses(&b, "source", "a \"b\".txt");
    l.kind = V2_SBX_R_COMMAND;
    st_json_line(&b, &l, "", 0);
    parses(&b, "text", "say \"no\"\\ \x01");
    st_json_error(&b, "No.", "stdin", 3);
    parses(&b, "text", "No.");
    st_json_note(&b, "ready", "Go.");
    parses(&b, "event", "ready");
    a.squawk = 21;
    a.lat_e7 = -534200001;
    a.rules = 'V';
    st_json_aircraft(&b, &a);
    T_ASSERT(b.len > 0);
    buf_putc(&b, '\0');
    T_ASSERT(strstr((char *)b.p, "\"lat\":-53.4200001,") != NULL && strstr((char *)b.p, "\"rules\":\"V\"") != NULL);
    b.len--;
    parses(&b, "squawk", "0021");
    st_json_gone(&b, 5, "EIN123");
    parses(&b, "aircraft", "EIN123");
    st_json_session(&b, NULL, 1);
    parses(&b, "id", NULL);
    s.freq_khz = 199997;
    st_json_session(&b, &s, 0);
    parses(&b, "frequency", "199.997");
    st_json_session(&b, &s, 0);
    parses(&b, "elapsed_s", NULL);
    views();
    st_json_files(&b, &view_);
    parses(&b, "files", NULL);
    st_json_sessions(&b, &view_);
    parses(&b, "sessions", NULL);
    buf_free(&b);
}

/* ---- the line being typed ---- */

static int keys(le *e, const char *z)
{
    int r = LE_NONE;
    for (; *z != '\0'; z++)
        r = le_key(e, (unsigned char)*z);
    return r;
}

static void test_edit(void)
{
    le e;
    buf b;
    int i;
    char z[16];
    le_init(&e);
    buf_init(&b, 65536);
    T_CASE("keys");
    T_EQ_INT(keys(&e, "taxi f"), LE_CHANGED);
    T_EQ_INT(keys(&e, "\x1b[D\x1b[D"), LE_CHANGED);
    keys(&e, "X");
    T_EQ_STR(e.line, "taxiX f");
    keys(&e, "\x7f");
    T_EQ_STR(e.line, "taxi f");
    keys(&e, "\x01\x1b[3~");
    T_EQ_STR(e.line, "axi f");
    T_EQ_INT(keys(&e, "\x7f"), LE_NONE); /* nothing before the cursor */
    keys(&e, "\x1b[F b4 28l\x17");
    T_EQ_STR(e.line, "axi f b4 ");
    keys(&e, "\x1b[1;5D\x0b");
    T_EQ_STR(e.line, "axi f ");
    keys(&e, "\x15");
    T_EQ_STR(e.line, "");
    T_EQ_INT(le_key(&e, 0x04), LE_END);
    keys(&e, "ab\x1bOH");
    T_EQ_INT((int)e.cur, 0);
    T_EQ_INT(le_key(&e, 0x04), LE_CHANGED); /* with a line: Delete */
    T_EQ_STR(e.line, "b");
    T_EQ_INT(le_key(&e, 0x03), LE_BREAK);
    T_EQ_INT(keys(&e, "\x1b[200~"), LE_NONE);        /* what is not known is not typed */
    T_EQ_INT(keys(&e, "\x1b[1;2;3;4;5;6;7;8;9;1;2;3~"), LE_NONE);
    T_EQ_STR(e.line, "b");
    le_set(&e, "", 0);

    T_CASE("characters are not cut in two");
    keys(&e, "\xC3\xA9\xE2\x82\xAC\x1b[D");
    T_EQ_INT((int)e.cur, 2);
    keys(&e, "\x7f");
    T_EQ_STR(e.line, "\xE2\x82\xAC");
    keys(&e, "\x1b[3~");
    T_EQ_STR(e.line, "");

    T_CASE("history");
    keys(&e, "one");
    T_EQ_INT(le_key(&e, '\r'), LE_DONE);
    le_next(&e);
    T_EQ_STR(e.line, "");
    keys(&e, "one");
    le_next(&e); /* the same again is kept once */
    keys(&e, "two");
    le_next(&e);
    T_EQ_INT(e.nhist, 2);
    keys(&e, "thr\x1b[A");
    T_EQ_STR(e.line, "two");
    keys(&e, "\x1b[A\x1b[A\x1b[A");
    T_EQ_STR(e.line, "one");
    keys(&e, "\x1b[B\x1b[B");
    T_EQ_STR(e.line, "thr"); /* what was being written is still there */
    T_EQ_INT(keys(&e, "\x1b[B"), LE_NONE);
    le_set(&e, "", 0);
    for (i = 0; i < LE_HISTORY + 5; i++) {
        z[0] = (char)('a' + i % 26);
        z[1] = (char)('a' + i / 26);
        z[2] = '\0';
        keys(&e, z);
        le_next(&e);
    }
    T_EQ_INT(e.nhist, LE_HISTORY);
    keys(&e, "\x1b[A");
    T_EQ_STR(e.line, z);
    le_set(&e, "", 0);

    T_CASE("it is one row, and never more than fits");
    for (i = 0; i < 2000; i++)
        le_key(&e, 'a');
    T_EQ_INT((int)e.n, (int)LE_CAP - 1);
    le_draw(&e, "EIDW> ", 40, &b);
    T_ASSERT(b.len < 70);
    buf_reset(&b);
    le_set(&e, "hello", 2);
    le_draw(&e, "> ", 40, &b);
    is(&b, "\r\x1b[K> hello\r\x1b[4C");
    le_draw(&e, "a very long prompt that takes it all> ", 21, &b); /* its end, and half of the row for the line */
    is(&b, "\r\x1b[Ks it all> hello\r\x1b[12C");
    le_free(&e);

    T_CASE("a password is not shown, not kept");
    le_init(&e);
    e.secret = 1;
    keys(&e, "secret");
    T_EQ_INT(le_key(&e, '\t'), LE_NONE);
    le_draw(&e, "Password: ", 80, &b);
    is(&b, "\r\x1b[KPassword: \r\x1b[10C");
    le_next(&e);
    T_EQ_INT(e.nhist, 0);
    T_EQ_INT(e.line[0] | e.line[1] | e.line[5], 0);
    le_free(&e);
    buf_free(&b);
}

void suite_gui_sbxterm(void)
{
    test_words();
    test_complete();
    test_common();
    test_text();
    test_table();
    test_json();
    test_edit();
}
