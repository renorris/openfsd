/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* voicecore.c between a made-up client, library and window: what each is
 * told, and in which order. Every call to the library and the client goes
 * into a journal. tests/voice.sh runs it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"
#include "voicecore.h"

static int checks, fails;
#define CHECK(x)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(x)) {                                                 \
            fails++;                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);     \
        }                                                           \
    } while (0)

static char journal[4000];
static int locked, woken;
static uint32_t now_ms = 5;
static void note(const char *text)
{
    size_t n = strlen(journal);
    (void)snprintf(journal + n, sizeof journal - n, "%s%s", n > 0 ? "; " : "", text);
}
/* What was noted since the last time. */
static int noted(const char *want)
{
    int same = strcmp(journal, want) == 0;
    if (!same)
        printf("  \"%s\" instead of \"%s\"\n", journal, want);
    journal[0] = '\0';
    return same;
}

/* the caller */
void vc_lock(void)
{
    CHECK(!locked);
    locked = 1;
}
void vc_unlock(void)
{
    CHECK(locked);
    locked = 0;
}
void vc_wake(void)
{
    CHECK(!locked);
    woken = 1;
}
uint32_t vc_now(void) { return now_ms; }
static void home(void)
{
    if (woken) {
        woken = 0;
        vc_apply();
    }
}

/* the library */
static oa *const K = (oa *)&journal;
static oa_voice_status status;
static oa_radios given;
static int loop_result;
int oa_set_radios(oa *k, const oa_radios *r)
{
    char t[40];
    CHECK(k == K && !locked && r->size == sizeof *r);
    given = *r;
    (void)snprintf(t, sizeof t, "radios %u", (unsigned)r->n);
    note(t);
    return 0;
}
int oa_voice_loop(oa *k, int loop, const oa_recording *r)
{
    char t[60];
    CHECK(k == K && loop == 0);
    if (r != NULL) {
        CHECK(r->size == sizeof *r && r->data != NULL && r->len != NULL);
        (void)snprintf(t, sizeof t, "loop %u, %u packets", (unsigned)r->freq_khz, (unsigned)r->npackets);
    }
    note(r != NULL ? t : "loop off");
    return loop_result;
}
void oa_ptt(oa *k, uint32_t r, int on)
{
    CHECK(k == K && r == 0 && !locked);
    note(on ? "key down" : "key up");
}
void oa_get_voice_status(oa *k, oa_voice_status *out)
{
    CHECK(k == K && !locked && out->size == sizeof *out);
    *out = status;
}

/* the client */
static uint32_t primary = 118600;
static void announce(void)
{
    uint32_t f[VL_FREQS], n = vc_freqs(primary, f), i;
    char t[120] = "announce";
    CHECK(!locked);
    for (i = 0; i < n; i++)
        (void)snprintf(t + strlen(t), sizeof t - strlen(t), " %u", (unsigned)f[i]);
    note(t);
}
static void receive(int row, int on)
{
    char t[40];
    CHECK(!locked);
    (void)snprintf(t, sizeof t, "row %d %s", row, on ? "heard" : "quiet");
    note(t);
}
static void transmit(int prim, int on)
{
    char t[40];
    CHECK(!locked);
    (void)snprintf(t, sizeof t, "talking%s %s", prim ? " on primary" : "", on ? "begins" : "ends");
    note(t);
}
static void heard(const char *who)
{
    char t[200];
    CHECK(!locked);
    (void)snprintf(t, sizeof t, "now [%s]", who);
    note(t);
}
static const char *const list_says[TEXT_LANGS] = {"RX and TX there switch text and voice."};
static const char *const no_primary[TEXT_LANGS] = {"Choose a primary frequency first."};
static const oan_voice_client C = {"Example Radar", list_says, no_primary, 0, NULL, announce, receive, transmit, heard};

static vl_row rows[12];
static void row(int i, uint32_t khz, int rx, int tx)
{
    memset(&rows[i], 0, sizeof rows[i]);
    rows[i].row = i;
    rows[i].khz = khz;
    rows[i].rx = rx;
    rows[i].tx = tx;
}
static void event(int type, int code, int flags, const char *who, int transmission)
{
    static oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.flags = flags;
    ev.msg.op = transmission;
    (void)snprintf(ev.peer.callsign, sizeof ev.peer.callsign, "%s", who);
    vc_event(&ev);
}
static void give(vwav_recording *r, uint32_t n)
{
    uint32_t i;
    r->data = malloc(n);
    r->len = malloc(n * sizeof r->len[0]);
    r->npackets = n;
    r->bytes = n;
    memset(r->data, 7, n);
    for (i = 0; i < n; i++)
        r->len[i] = 1;
}
static vv_state S;
static vlist L;
static const char *notice(void)
{
    vc_look(&S, &L);
    return S.notice;
}
static int says(const char *text) { return strcmp(notice(), text) == 0; }
static int at(uint32_t khz)
{
    vc_look(&S, &L);
    return vl_find(&L, khz);
}
static int on_air(void) /* radios with TX, as the library was last told */
{
    int i, n = 0;
    for (i = 0; i < (int)given.n; i++)
        n += given.radio[i].tx != 0;
    return n;
}

int main(void)
{
    static const char saved[] = "added 121500 1\nstation 121800 speaker 50\natis-frequency 124525\natis-file C:\\a.wav\n";
    char t[VV_FILE_MAX];
    vv_place p;
    vwav_recording r;
    int i, ninth;

    vc_apply(); /* before it began, everything is quiet */
    event(OA_EV_TALK, 1, 0, "X", 1);
    CHECK(noted(""));
    vc_begin(&C, K, saved, sizeof saved - 1u, "");
    status.state = OA_VOICE_OFFLINE;
    status.offered = -1;
    row(0, 118600, 1, 1);
    row(1, 121800, 1, 0);
    vc_rows(rows, 2, primary, 0);
    vc_apply();
    CHECK(noted("radios 3")); /* what is announced without a session would count for the next login */
    event(OA_EV_ONLINE, 0, 0, "", 0);
    vc_apply();
    CHECK(noted("announce 118600"));
    vc_rows(rows, 2, primary, 0);
    vc_apply();
    CHECK(noted(""));
    i = at(121800);
    CHECK(L.s[i].speaker && L.s[i].volume == 50 && S.atis_khz == 124525 && S.state == OA_VOICE_OFFLINE && strcmp(S.client, "Example Radar") == 0);
    CHECK(L.s[at(121500)].rx && strcmp(S.list_says, list_says[TEXT_ENGLISH]) == 0);

    /* a switch in the window: announced first, then used */
    status.state = OA_VOICE_READY;
    status.offered = 1;
    vc_press(VV_TX, i);
    CHECK(noted("") && woken);
    home();
    CHECK(noted("announce 118600 121800; radios 3"));
    vc_press(VV_LOUDER, i);
    home();
    CHECK(noted("radios 3") && L.s[i].volume == 50 && at(121800) == i && L.s[i].volume == 60);
    vc_press(VV_XC, i);
    CHECK(says(T(adapters_voice_notice_couple_second)));
    now_ms += 10001;
    CHECK(notice()[0] == '\0');
    vc_press(VV_XC, at(118600));
    home();
    CHECK(noted("radios 3") && given.radio[0].group + given.radio[1].group + given.radio[2].group == 2);
    vc_press(VV_RX, 31);
    vc_press(VV_RX, -1);
    vc_press(999, i);
    CHECK(!woken);

    /* the button to talk */
    vc_talk(1);
    vc_talk(1);
    vc_talk(0);
    vc_talk(0);
    CHECK(noted("key down; key up"));

    /* who is heard, for the client */
    event(OA_EV_TALK, 1, i, "", 5);
    CHECK(noted("row 1 heard"));
    event(OA_EV_TALK, 2, i, "EIN123", 5);
    CHECK(noted("now [EIN123]"));
    event(OA_EV_TALK, 1, at(118600), "BAW12", 6);
    CHECK(noted("row 0 heard; now [EIN123:BAW12]"));
    vc_talkers(0, t, sizeof t);
    CHECK(strcmp(t, "BAW12") == 0);
    vc_talkers(7, t, sizeof t);
    CHECK(t[0] == '\0');
    event(OA_EV_TALK, 0, i, "EIN123", 5);
    CHECK(noted("row 1 quiet; now [BAW12]"));
    vc_rows(rows + 1, 1, 121800, 0); /* its row goes */
    CHECK(noted("row 0 quiet; now []"));
    vc_rows(rows, 2, primary, 0);
    vc_apply();
    journal[0] = '\0';

    /* the own voice */
    event(OA_EV_TRANSMIT, 1, 1 << at(118600) | 1 << at(121800), "", 0);
    CHECK(noted("talking on primary begins"));
    event(OA_EV_TRANSMIT, 1, 1 << at(121800), "", 0);
    CHECK(noted("talking on primary ends; talking begins"));
    event(OA_EV_TRANSMIT, 0, 0, "", 0);
    event(OA_EV_TRANSMIT, 0, 0, "", 0);
    CHECK(noted("talking ends"));

    /* another frequency */
    CHECK(!vc_add("  ") && says(T(adapters_voice_notice_frequency_empty)));
    CHECK(!vc_add("hello") && says(T(adapters_voice_notice_frequency_wrong)) && !woken);
    CHECK(vc_add("122.8") && notice()[0] == '\0' && at(122800) >= 0);
    home();
    CHECK(noted("radios 4"));
    vc_press(VV_REMOVE, at(122800));
    home();
    CHECK(noted("radios 3") && at(122800) == VL_NONE);

    /* the ATIS */
    vc_atis_run("124.525");
    CHECK(says(T(adapters_voice_atis_choose_first)) && !vc_atis_runs());
    vc_atis_file("C:\\x\\y.wav", NULL, 0, T(adapters_voice_recording_not_wav));
    CHECK(says(T(adapters_voice_recording_not_wav)) && S.atis_file[0] == '\0');
    give(&r, 50);
    vc_atis_file("C:\\x\\eidw.wav", &r, 1, "");
    CHECK(r.data == NULL && strcmp(notice(), "") == 0 && strcmp(S.atis_file, "eidw.wav") == 0 && S.atis_seconds == 1);
    woken = 0;
    vc_atis_run("nonsense");
    CHECK(says(T(adapters_voice_atis_frequency_empty)));
    vc_atis_run("124.53");
    home();
    CHECK(noted("announce 118600 124530 121800; loop 124530, 50 packets") && vc_atis_runs());
    give(&r, 10);
    vc_atis_file("C:\\other.wav", &r, 1, "");
    CHECK(says(T(adapters_voice_atis_stop_first)) && strcmp(S.atis_file, "eidw.wav") == 0);
    vc_atis_run("");
    home();
    CHECK(noted("loop off; announce 118600 121800") && !vc_atis_runs());
    /* stopped and started anew before the client had time for it: the old one ends, the new one is told */
    vc_atis_run("124.53");
    home();
    CHECK(noted("announce 118600 124530 121800; loop 124530, 50 packets"));
    vc_atis_run("");
    vc_atis_run("126.25");
    home();
    CHECK(noted("loop off; announce 118600 126250 121800; loop 126250, 50 packets") && vc_atis_runs());
    vc_atis_run("");
    give(&r, 20);
    vc_atis_file("C:\\x\\eidw.wav", &r, 1, "");
    vc_atis_run("126.25"); /* the same frequency, another recording */
    vc_apply();
    vc_apply();
    CHECK(noted("loop off; loop 126250, 20 packets"));
    vc_atis_run("");
    vc_atis_run("126.25");
    vc_atis_run("");
    vc_apply();
    CHECK(noted("loop off; announce 118600 121800") && !vc_atis_runs());
    give(&r, 50);
    vc_atis_file("C:\\x\\eidw.wav", &r, 1, "");

    vc_atis_run("124.53");
    home();
    journal[0] = '\0';
    event(OA_EV_OFFLINE, 0, 0, "", 0); /* it does not begin again by itself, and nothing is announced any more */
    CHECK(noted("loop off") && !vc_atis_runs() && says(T(adapters_voice_atis_stopped_offline)));
    vc_press(VV_TX, at(121500));
    home();
    CHECK(noted("radios 3"));
    vc_press(VV_TX, at(121500));
    home();
    CHECK(noted("radios 3"));

    /* where it cannot run, it does not seem to: offline (Enter in its field), on 121.500, as an observer */
    status.state = OA_VOICE_OFFLINE;
    vc_atis_run("124.53");
    CHECK(says(T(adapters_voice_atis_connect_first)) && !vc_atis_runs());
    status.state = OA_VOICE_LISTEN_ONLY;
    vc_atis_run("124.53");
    CHECK(says(T(adapters_voice_atis_not_ready)) && !vc_atis_runs());
    status.state = OA_VOICE_READY;
    event(OA_EV_ONLINE, 0, 0, "", 0);
    vc_apply();
    CHECK(noted("announce 118600 121800"));
    vc_atis_run("121.5");
    CHECK(says(T(adapters_voice_atis_frequency_guard)) && !vc_atis_runs());
    vc_rows(rows, 2, primary, OAN_VOICE_ANYWHERE | OAN_VOICE_NO_RECORDING);
    vc_atis_run("124.53");
    CHECK(says(T(adapters_voice_atis_observer)) && !vc_atis_runs());
    vc_rows(rows, 2, primary, 0);
    woken = 0;
    vc_apply();
    CHECK(noted(""));
    loop_result = -1;
    vc_atis_run("124.53");
    home();
    home();
    CHECK(noted("announce 118600 124530 121800; loop 124530, 50 packets; announce 118600 121800") && !vc_atis_runs() &&
          says(T(adapters_voice_atis_not_taken)));
    loop_result = 0;
    vc_rows(rows, 2, 0, 0);
    vc_atis_run("124.53");
    CHECK(says(T(adapters_voice_atis_needs_primary)) && !vc_atis_runs());
    /* TX without a primary frequency: the network would ignore it, so nothing is on, and the switch says why */
    vc_apply();
    for (i = 0; i < (int)given.n; i++)
        CHECK(!given.radio[i].tx && !given.radio[i].group);
    CHECK(L.s[at(121800)].tx);
    now_ms += 10001;
    vc_press(VV_TX, at(121800)); /* it is on, although it waits: off, and it stays off when there is a primary again */
    CHECK(notice()[0] == '\0' && !L.s[at(121800)].tx);
    vc_rows(rows, 2, primary, 0);
    vc_apply();
    CHECK(!given.radio[at(121800)].tx && given.radio[at(118600)].tx);
    vc_rows(rows, 2, 0, 0);
    vc_press(VV_TX, at(121800)); /* on: it waits again, and that is said */
    CHECK(says(no_primary[TEXT_ENGLISH]) && L.s[at(121800)].tx);
    vc_press(VV_XC, at(121800));
    CHECK(says(no_primary[TEXT_ENGLISH]) && L.s[at(121800)].xc);
    now_ms += 10001;
    vc_press(VV_XC, at(121800));
    CHECK(notice()[0] == '\0' && !L.s[at(121800)].xc);
    vc_apply();
    journal[0] = '\0';
    primary = 0;
    vc_rows(rows, 2, 0, 1); /* a supervisor needs none */
    vc_apply();
    CHECK(given.radio[at(121800)].tx && noted("radios 3"));
    vc_atis_run("124.53");
    home();
    CHECK(noted("loop 124530, 50 packets") && vc_atis_runs());
    vc_atis_run("");
    home();
    journal[0] = '\0';

    primary = 118600;

    /* eight at most, the ATIS among them */
    for (i = 0; i < 8; i++)
        row(i, 118600u + 1000u * (uint32_t)i, 1, 1);
    vc_rows(rows, 8, primary, 0);
    vc_atis_run("124.53");
    CHECK(says(T(adapters_voice_atis_too_many)) && !vc_atis_runs());
    row(8, 131000, 1, 0);
    vc_rows(rows, 9, primary, 0);
    vc_press(VV_TX, at(131000));
    CHECK(says(T(adapters_voice_notice_too_many)) && !L.s[at(131000)].tx);
    /* the client's own list may have nine: the ninth waits, can be switched off, and stays off when another one goes */
    rows[8].tx = 1;
    vc_rows(rows, 9, primary, 0);
    vc_apply();
    vc_look(&S, &L);
    ninth = vl_waits(&L);
    CHECK(ninth >= 0 && on_air() == 8 && L.s[ninth].tx);
    vc_press(VV_TX, ninth);
    vc_apply();
    vc_look(&S, &L);
    CHECK(!L.s[ninth].tx && on_air() == 8);
    i = at(ninth == at(121600) ? 122600 : 121600);
    vc_press(VV_TX, i);
    vc_apply();
    vc_look(&S, &L);
    CHECK(!L.s[i].tx && !L.s[ninth].tx && on_air() == 7);
    vc_press(VV_TX, i);
    vc_apply();
    vc_look(&S, &L);
    CHECK(L.s[i].tx && !L.s[ninth].tx && on_air() == 8);

    /* connection and voice end */
    event(OA_EV_TALK, 1, at(118600), "EIN9", 9);
    event(OA_EV_TRANSMIT, 1, 1 << at(118600), "", 0);
    woken = 0;
    vc_apply();
    journal[0] = '\0';
    event(OA_EV_VOICE, OA_VOICE_READY, 0, "", 0);
    CHECK(noted(""));
    event(OA_EV_VOICE, OA_VOICE_NONE, 0, "", 0);
    CHECK(noted("talking on primary ends; row 0 quiet; now []"));

    /* what is kept */
    vc_place(&p);
    CHECK(!p.known && strcmp(p.atis_path, "C:\\x\\eidw.wav") == 0);
    now_ms += 3000;
    CHECK(vc_save(t, sizeof t, 0) > 0 && vc_save(t, sizeof t, 1) == 0);
    p.known = 1;
    p.x = 10;
    p.w = 500;
    vc_set_place(&p);
    CHECK(vc_save(t, sizeof t, 0) == 0);
    CHECK(vc_save(t, sizeof t, 1) > 0 && strstr(t, "place 10 0 500\n") != NULL && strstr(t, "added 121500 1\n") != NULL &&
          strstr(t, "station 121800 speaker 60\n") != NULL && strstr(t, "atis-frequency 124530\n") != NULL);
    vc_set_place(&p);
    CHECK(vc_save(t, sizeof t, 1) == 0);

    /* why there is none, although the network has it */
    vc_begin(&C, K, "", 0, "Voice could not start: out of memory.");
    status.state = OA_VOICE_STOPPED;
    vc_look(&S, &L);
    CHECK(strcmp(S.text, "Voice could not start: out of memory.") == 0 && vv_wanted(&S, 0));
    status.offered = 0;
    vc_look(&S, &L);
    CHECK(S.text[0] == '\0' && !vv_wanted(&S, 0));

    /* the keys, as the launcher writes them */
    {
        static const char conf[] = "# voice\r\ninput x y\nradio-effects on\r\npush-to-talk tx key LeftCtrl; tx mouse 4; radio2 key A\r\n";
        char mouse[40], stick[60], unnamed[60], two[140], want[200];
        (void)text_snprintf(mouse, sizeof mouse, T(adapters_voice_key_mouse), 4);
        (void)text_snprintf(two, sizeof two, T(adapters_voice_key_more), "Left Ctrl", mouse);
        vc_keys(conf, sizeof conf - 1u, t, 200);
        CHECK(strcmp(t, two) == 0);
        vc_keys("push-to-talk ", 13, t, 200);
        CHECK(t[0] == '\0');
        vc_keys("push-to-talk nonsense", 21, t, 200);
        CHECK(t[0] == '\0');
        vc_keys(conf, sizeof conf - 1u, t, 12);
        CHECK(strcmp(t, "Left Ctrl") == 0);
        vc_keys("push-to-talk tx joy 044f:b10a 5 T.16000M; tx key F12; tx joy 1:2 3", 67, t, 200);
        (void)text_snprintf(stick, sizeof stick, T(adapters_voice_key_joystick), "T.16000M", 5);
        (void)text_snprintf(unnamed, sizeof unnamed, T(adapters_voice_key_joystick_unnamed), 3);
        (void)text_snprintf(two, sizeof two, T(adapters_voice_key_more), stick, "F12");
        (void)text_snprintf(want, sizeof want, T(adapters_voice_key_more), two, unnamed);
        CHECK(strcmp(t, want) == 0);
    }
    vc_atis_file("x", NULL, 0, "");
    give(&r, 0 + 1);
    vc_atis_file("/a/very/long/name/that-does-not-fit-the-place-there-is-for-it-by-some-\xc3\xa9-letters.wav", &r, 1, "");
    vc_look(&S, &L);
    CHECK(strlen(S.atis_file) == 63 || strlen(S.atis_file) == 62);
    memset(&r, 0, sizeof r);
    vc_atis_file("", &r, 0, ""); /* the test frees it */
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
