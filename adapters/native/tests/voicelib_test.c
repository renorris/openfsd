/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* voicecore.c with the real adapter library on this computer, never
 * connected: the library takes the radios and the recording as they are made
 * here. adapters/native/tests/voice.sh runs it when the library is there
 * (make adapter-lib). It runs only with OPENFSD_VOICE_TEST=1, with which the
 * library has no devices but "null": a test never listens to a room. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "core/thread.h"
#include "text/adapters.h"
#include "voice/codec.h"
#include "voicecore.h"

static int checks, fails;
#define CHECK(x)                                              \
    do {                                                      \
        checks++;                                             \
        if (!(x)) {                                           \
            fails++;                                          \
            printf("FAIL line %d: %s\n", __LINE__, #x);       \
        }                                                     \
    } while (0)

void vc_lock(void) {}
void vc_unlock(void) {}
void vc_wake(void) { vc_apply(); }
uint32_t vc_now(void) { return 1; }

static void wake(void *ud) { (void)ud; }
static int announced;
static void announce(void) { announced++; }
static const char *const list_says[TEXT_LANGS] = {""};
static const char *const no_primary[TEXT_LANGS] = {"No primary frequency."};
static const oan_voice_client C = {"Example Radar", list_says, no_primary, 0, NULL, announce, NULL, NULL, NULL};
static int encode(void *e, const float *pcm, uint8_t out[VWAV_PACKET_MAX]) { return voice_encode(e, pcm, out); }

/* 60 s of something with a voice's range at 16 kHz: the longest one there is. */
static size_t recording(uint8_t *p)
{
    static const uint8_t head[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                                     0x80, 0x3e, 0, 0, 0, 0x7d, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0x4c, 0x1d, 0};
    uint32_t i, x = 1;
    int32_t low = 0;
    memcpy(p, head, 44);
    for (i = 0; i < 16000u * 60u; i++) {
        x = x * 1103515245u + 12345u;
        low += ((int32_t)(x >> 16 & 0x7fff) - 16384 - low) / 4;
        p[44 + 2 * i] = (uint8_t)((uint32_t)low & 0xff);
        p[45 + 2 * i] = (uint8_t)((uint32_t)low >> 8 & 0xff);
    }
    return 44 + 2u * 16000u * 60u;
}

int main(int argc, char **argv)
{
    static uint8_t file[44 + 2 * 16000 * 60];
    static vv_state v;
    static vlist l;
    char err[200] = "", why[200] = "";
    vl_row r[2];
    oa_config cfg;
    oa_voice_config voice;
    oa *k;
    vwav w;
    vwav_recording rec;
    voice_encoder *e = voice_encoder_new(16000, 5);
    size_t i, sum = 0;
    if (argc != 2)
        return 2;
    if (getenv("OPENFSD_VOICE_TEST") == NULL || strcmp(getenv("OPENFSD_VOICE_TEST"), "1") != 0) {
        printf("OPENFSD_VOICE_TEST=1 is not set: this test would have the computer's own devices\n");
        return 2;
    }
    oa_config_init(&cfg);
    cfg.join_link = "openfsd://127.0.0.1:1#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE";
    if (argv[1][0] != '\0')
        cfg.state_dir = argv[1];
    cfg.client_name = "voicelib_test";
    cfg.wake = wake;
    k = oa_new(&cfg, err, sizeof err);
    if (k == NULL) {
        printf("no session object: %s\n", err);
        return 1;
    }
    memset(&voice, 0, sizeof voice);
    voice.size = (uint32_t)sizeof voice;
    voice.mode = OA_VOICE_DEVICES;
    CHECK(oa_voice_start(k, &voice, err, sizeof err) == 0);
    vc_begin(&C, k, "added 121500 1\n", 15, "");
    memset(r, 0, sizeof r);
    r[0].khz = 118600;
    r[0].rx = r[0].tx = 1;
    r[1].row = 1;
    r[1].khz = 8879;
    r[1].rx = 1;
    vc_rows(r, 2, 118600, 0);
    vc_apply();
    CHECK(announced == 0); /* never connected */
    vc_look(&v, &l);
    CHECK(v.state == OA_VOICE_OFFLINE && v.offered == -1 && !vv_wanted(&v, 0));
    { /* what the library is given, it takes */
        oa_radios o;
        vl_radios(&l, &o);
        CHECK(o.n == 3 && oa_set_radios(k, &o) == 0);
        o.radio[1].index = o.radio[0].index;
        CHECK(oa_set_radios(k, &o) == -1); /* so it does look */
    }
    CHECK(e != NULL && vwav_open(&w, file, recording(file), why, sizeof why) == 0 && w.frames == 3000);
    CHECK(vwav_record(&w, encode, e, &rec) == 0 && rec.npackets == 3000);
    for (i = 0; i < rec.npackets; i++) {
        CHECK(voice_packet_ok(rec.data + sum, rec.len[i]));
        sum += rec.len[i];
    }
    CHECK(sum == rec.bytes && sum + 2 * rec.npackets < 262144);
    printf("60 s are %u bytes\n", (unsigned)sum);
    { /* the library takes it */
        oa_recording o;
        memset(&o, 0, sizeof o);
        o.size = (uint32_t)sizeof o;
        o.freq_khz = 124525;
        o.data = rec.data;
        o.len = rec.len;
        o.npackets = rec.npackets;
        o.pause_ms = 500;
        CHECK(oa_voice_loop(k, 0, &o) == 0 && oa_voice_loop(k, 0, NULL) == 0);
    }
    vc_atis_file("atis.wav", &rec, 60, "");
    vc_atis_run("124.525"); /* not without a session: it would begin with the next login */
    vc_look(&v, &l);
    CHECK(!v.atis_on && strcmp(v.notice, T(adapters_voice_atis_connect_first)) == 0 && l.loop_khz == 0);
    vc_talk(1);
    vc_talk(0);
    oa_voice_stop(k);
    vc_look(&v, &l);
    CHECK(v.state == OA_VOICE_STOPPED);
    oa_free(k);
    if (argv[1][0] != '\0') { /* settings that are there and cannot be read (a folder): voice goes on, and the window says so */
        static vv_state say;
        oa_voice_status st;
        char t[256];
        int tries = 0;
        k = oa_new(&cfg, err, sizeof err);
        voice.settings_file = argv[1];
        CHECK(k != NULL && oa_voice_start(k, &voice, err, sizeof err) == 0);
        do {
            thread_sleep_ms(10);
            memset(&st, 0, sizeof st);
            st.size = (uint32_t)sizeof st;
            oa_get_voice_status(k, &st);
        } while (st.problems == 0 && ++tries < 1000);
        CHECK((st.problems & OA_VOICE_NO_SETTINGS) != 0);
        say.state = OA_VOICE_READY;
        say.offered = 1;
        say.problems = st.problems;
        CHECK(vv_sentence(&say, &l, t, sizeof t) == VV_WARN && strcmp(t, T(adapters_voice_state_no_settings)) == 0);
        printf("unreadable settings: %s\n", t);
        oa_voice_stop(k);
        oa_free(k);
    }
    voice_encoder_free(e);
    memset(&rec, 0, sizeof rec);
    vc_atis_file("", &rec, 0, "");
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
