/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* src/gui/voiceset.c: the page "Voice" without its window. Devices are files
 * and silence, and time is passed in: no test opens one of the computer's. */
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "core/slice.h"
#include "gui/voiceset.h"
#include "net/fs.h"
#include "text/gui.h"

/* A text with its values. */
static char filled[512];
#define FILLED(...) ((void)text_snprintf(filled, sizeof filled, __VA_ARGS__), filled)

void suite_gui_voice(void); /* suites.h */

#define DIR_ "build/unit-gui-voice"
#define WAV_IN "build/unit-gui-voice-in.wav"
#define WAV_OUT "build/unit-gui-voice-out.wav"
#define MS 1000u

static uint64_t now;

/* ---- a sound system whose devices come and go ------------------------------------ */

static audio_devinfo there[4];
static size_t nthere;
static audio_err refuse;
static int opened[AUDIO_STREAMS];

static int fk_list(void *ctx, audio_devinfo *out, size_t cap)
{
    size_t i;
    (void)ctx;
    for (i = 0; i < nthere && i < cap; i++)
        out[i] = there[i];
    return (int)i;
}

static audio_err fk_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    static int one;
    (void)ctx;
    (void)out;
    opened[w->stream]++;
    if (refuse != AUDIO_OK)
        return refuse;
    *dev = &one;
    return AUDIO_OK;
}

static void fk_close(void *dev) { (void)dev; }

static void put_dev(size_t i, const char *id, const char *name, int input, int is_default)
{
    memset(&there[i], 0, sizeof there[i]);
    (void)snprintf(there[i].id, sizeof there[i].id, "%s", id);
    (void)snprintf(there[i].name, sizeof there[i].name, "%s", name);
    there[i].input = input != 0;
    there[i].is_default = is_default != 0;
}

/* ---- helpers ------------------------------------------------------------------------- */

static void wr(FILE *f, unsigned v, int n)
{
    while (n-- > 0) {
        (void)fputc((int)(v & 0xffu), f);
        v >>= 8;
    }
}

/* One second of a buzz with this peak (of 32767), which repeats. */
static void write_wav(int peak)
{
    FILE *f = fopen(WAV_IN, "wb");
    unsigned i;
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    (void)fputs("RIFF", f);
    wr(f, 36u + 96000u, 4);
    (void)fputs("WAVEfmt ", f);
    wr(f, 16, 4);
    wr(f, 1, 2);
    wr(f, 1, 2);
    wr(f, 48000, 4);
    wr(f, 96000, 4);
    wr(f, 2, 2);
    wr(f, 16, 2);
    (void)fputs("data", f);
    wr(f, 96000, 4);
    for (i = 0; i < 48000u; i++) /* a triangle at 300 Hz: no arithmetic of ours is tested with ours */
        wr(f, (unsigned)((abs((int)(i % 160u) - 80) - 40) * peak / 40) & 0xffffu, 2);
    T_ASSERT(fclose(f) == 0);
}

static unsigned loudest_of(const char *path, long *bytes)
{
    FILE *f = fopen(path, "rb");
    unsigned most = 0;
    int lo, hi;
    *bytes = 0;
    if (f == NULL)
        return 0;
    (void)fseek(f, 44, SEEK_SET);
    while ((lo = fgetc(f)) != EOF && (hi = fgetc(f)) != EOF) {
        int v = lo | hi << 8;
        v = v >= 32768 ? 65536 - v : v;
        if ((unsigned)v > most)
            most = (unsigned)v;
        *bytes += 2;
    }
    (void)fclose(f);
    return most;
}

static gvo *make(const char *dir, const audio_backend *be, int os)
{
    gvo_config c;
    gvo *g;
    memset(&c, 0, sizeof c);
    c.dir = dir;
    c.backend = be;
    c.os = os;
    c.manual = 1;
    c.test_devices = 1;
    g = gvo_new(&c);
    T_ASSERT(g != NULL);
    return g;
}

static void run(gvo *g, uint64_t us)
{
    uint64_t end = now + us;
    while (now < end) {
        now += 5u * MS;
        (void)gvo_step(g, now);
    }
}

/* Until the test is over, or `us` went by: how long it took. */
static uint64_t until_done(gvo *g, uint64_t us)
{
    uint64_t from = now;
    while (gvo_look(g)->test != GVO_TEST_NONE && now - from < us)
        run(g, 5u * MS);
    return now - from;
}

/* What the headset played, once a test is over. A thread of its own writes the
 * file (audio/wavout.h), and it is late when the computer is busy: time here is
 * not real. The device is closed in the next step, which waits for that thread. */
static unsigned headset_played(gvo *g, long *bytes)
{
    run(g, 100u * MS);
    return loudest_of(WAV_OUT, bytes);
}

static void use_files(gvo *g)
{
    voice_conf c = gvo_look(g)->conf;
    (void)snprintf(c.dev[AUDIO_INPUT].id, AUDIO_ID_MAX, "file:" WAV_IN);
    (void)snprintf(c.dev[AUDIO_HEADSET].id, AUDIO_ID_MAX, "file:" WAV_OUT);
    (void)snprintf(c.dev[AUDIO_SPEAKER].id, AUDIO_ID_MAX, "null");
    gvo_set(g, &c, now);
}

static int said(const gvo *g, const char *what) { return strstr(gvo_look(g)->note, what) != NULL; }

/* ---- the tests ------------------------------------------------------------------------- */

static void test_choices(void)
{
    static gvo_choices ch;
    voice_conf_device d;
    T_CASE("gui voice: the choices for a device");
    memset(&d, 0, sizeof d);
    put_dev(0, "m1", "Desk microphone", 1, 1);
    put_dev(1, "h1", "Headset", 0, 0);
    put_dev(2, "h2", "Speakers", 0, 1);
    gvo_choose(&ch, there, 3, 1, &d, 1);
    T_ASSERT(ch.n == 2 && ch.sel == 0 && !ch.gone);
    T_EQ_STR(ch.c[0].text, FILLED(T(gui_voice_system_default_is), "Desk microphone"));
    T_EQ_STR(ch.c[0].dev.id, "");
    T_EQ_STR(ch.c[1].text, "Desk microphone");
    gvo_choose(&ch, there, 3, 1, &d, 0);
    T_ASSERT(ch.n == 3);
    T_EQ_STR(ch.c[0].text, FILLED(T(gui_voice_system_default_is), "Speakers"));
    memcpy(d.id, "h1", 3);
    gvo_choose(&ch, there, 3, 1, &d, 0);
    T_ASSERT(ch.sel == 1 && !ch.gone);
    /* one that is not there is still the user's choice */
    memcpy(d.id, "h9", 3);
    memcpy(d.name, "Old headset", 12);
    gvo_choose(&ch, there, 3, 1, &d, 0);
    T_ASSERT(ch.n == 4 && ch.sel == 3 && ch.gone);
    T_EQ_STR(ch.c[3].text, FILLED(T(gui_voice_not_connected), "Old headset"));
    T_EQ_STR(ch.c[3].dev.id, "h9");
    /* before the first look nobody knows */
    gvo_choose(&ch, NULL, 0, 0, &d, 0);
    T_ASSERT(ch.n == 2 && ch.sel == 1 && !ch.gone);
    T_EQ_STR(ch.c[0].text, T(gui_voice_system_default));
    T_EQ_STR(ch.c[1].text, "Old headset");
}

static void test_meter(void)
{
    T_CASE("gui voice: the level meter");
    T_ASSERT(gvo_meter(0.0f) <= 0.0f && gvo_meter(1.0f) >= 1.0f && gvo_meter(7.0f) <= 1.0f);
    T_ASSERT(gvo_meter(0.1f) > 0.6f && gvo_meter(0.1f) < 0.65f); /* -20 dB */
    T_ASSERT(gvo_meter(0.01f) < gvo_meter(0.1f));
    T_ASSERT(gvo_allow(GVO_WINDOWS) == T(gui_voice_allow_windows) && gvo_allow(GVO_MACOS) == T(gui_voice_allow_macos));
}

static void test_saving(void)
{
    char path[200], text[4096], want[64];
    FILE *f;
    size_t n;
    voice_conf c;
    gvo *g;
    T_CASE("gui voice: settings are kept, and not written over when they cannot be read");
    (void)remove(DIR_ "/" VOICE_CONF_FILE);
    g = make(DIR_, &audio_backend_null, GVO_LINUX);
    T_EQ_INT(gvo_path(g, path, sizeof path), 0);
    T_ASSERT(strstr(path, VOICE_CONF_FILE) != NULL);
    T_EQ_INT(gvo_path(g, path, 10), -1);
    T_EQ_INT(gvo_path(g, path, sizeof path), 0);
    c = gvo_look(g)->conf;
    c.headset_volume = 70;
    gvo_set(g, &c, now);
    c.headset_volume = 60;
    gvo_set(g, &c, now);
    T_ASSERT(fopen(path, "rb") == NULL); /* not with every move of a slider */
    run(g, 600u * MS);
    f = fopen(path, "rb");
    T_ASSERT(f != NULL);
    n = f != NULL ? fread(text, 1, sizeof text - 1u, f) : 0;
    text[n] = '\0';
    if (f != NULL)
        (void)fclose(f);
    (void)snprintf(want, sizeof want, "headset-volume 60");
    T_ASSERT(strstr(text, want) != NULL);
    /* what is not written yet is at the end, or when a client starts */
    c.headset_volume = 50;
    gvo_set(g, &c, now);
    T_EQ_INT(gvo_flush(g), 0);
    c.headset_volume = 40;
    gvo_set(g, &c, now);
    gvo_free(g);
    g = make(DIR_, &audio_backend_null, GVO_LINUX);
    T_EQ_INT(gvo_look(g)->conf.headset_volume, 40);
    gvo_free(g);

    f = fopen(path, "wb"); /* too long: not ours, or broken */
    T_ASSERT(f != NULL);
    for (n = 0; f != NULL && n < VOICE_CONF_MAX + 100u; n++)
        (void)fputc('#', f);
    if (f != NULL)
        (void)fclose(f);
    g = make(DIR_, &audio_backend_null, GVO_LINUX);
    T_ASSERT(gvo_look(g)->unsaved);
    c.headset_volume = 30;
    gvo_set(g, &c, now);
    run(g, 600u * MS);
    T_EQ_INT(gvo_flush(g), -1);
    T_ASSERT(gvo_look(g)->unsaved && gvo_look(g)->conf.headset_volume == 30);
    gvo_free(g);
    f = fopen(path, "rb");
    T_ASSERT(f != NULL && fgetc(f) == '#');
    if (f != NULL)
        (void)fclose(f);
    (void)remove(path);

    g = make(NULL, &audio_backend_null, GVO_LINUX);
    T_EQ_INT(gvo_path(g, path, sizeof path), -1);
    gvo_set(g, &c, now);
    T_EQ_INT(gvo_flush(g), -1);
    gvo_free(g);
}

static void test_devices(void)
{
    static const audio_backend be = {.name = "fake", .list = fk_list, .open = fk_open, .close = fk_close};
    voice_conf c;
    gvo *g;
    T_CASE("gui voice: devices come and go, and the page opens none of them");
    memset(opened, 0, sizeof opened);
    refuse = AUDIO_OK;
    put_dev(0, "m1", "Desk microphone", 1, 1);
    put_dev(1, "h1", "Headset", 0, 1);
    nthere = 2;
    g = make(NULL, &be, GVO_WINDOWS);
    run(g, 3000u * MS);
    T_ASSERT(gvo_look(g)->dev[AUDIO_INPUT].n == 1); /* nobody looks: nothing is asked */
    T_ASSERT(!gvo_busy(g));
    gvo_show(g, 1, now);
    run(g, 500u * MS);
    T_ASSERT(gvo_look(g)->dev[AUDIO_INPUT].n == 2 && gvo_look(g)->dev[AUDIO_HEADSET].n == 2);
    c = gvo_look(g)->conf;
    c.dev[AUDIO_HEADSET] = gvo_look(g)->dev[AUDIO_HEADSET].c[1].dev;
    gvo_set(g, &c, now);
    T_ASSERT(gvo_look(g)->dev[AUDIO_HEADSET].sel == 1 && !gvo_look(g)->dev[AUDIO_HEADSET].gone);
    nthere = 1; /* unplugged */
    run(g, 4000u * MS);
    T_ASSERT(gvo_look(g)->dev[AUDIO_HEADSET].gone);
    T_EQ_STR(gvo_look(g)->conf.dev[AUDIO_HEADSET].id, "h1");
    nthere = 2;
    run(g, 4000u * MS);
    T_ASSERT(!gvo_look(g)->dev[AUDIO_HEADSET].gone && gvo_look(g)->dev[AUDIO_HEADSET].sel == 1);
    T_ASSERT(opened[AUDIO_INPUT] == 0 && opened[AUDIO_HEADSET] == 0 && opened[AUDIO_SPEAKER] == 0);

    /* the system says no: what to do about it, for this system */
    refuse = AUDIO_ERR_DENIED;
    gvo_test(g, GVO_TEST_MIC, now);
    T_ASSERT(gvo_look(g)->test == GVO_TEST_MIC && gvo_look(g)->phase == GVO_OPENING && gvo_busy(g));
    (void)until_done(g, 20000u * MS);
    T_ASSERT(gvo_look(g)->test == GVO_TEST_NONE && gvo_look(g)->note_of == GVO_TEST_MIC && gvo_look(g)->bad);
    T_ASSERT(said(g, T(gui_voice_denied)) && said(g, T(gui_voice_allow_windows)));
    T_ASSERT(opened[AUDIO_INPUT] > 0 && opened[AUDIO_HEADSET] == 0);
    gvo_show(g, 0, now);
    T_EQ_STR(gvo_look(g)->note, "");
    gvo_free(g);
    refuse = AUDIO_OK;
}

static void test_mic(void)
{
    long bytes = 0;
    uint64_t took;
    voice_conf c;
    gvo *g;
    T_CASE("gui voice: the microphone test records, and plays what others hear");
    write_wav(8000);
    (void)remove(WAV_OUT);
    g = make(NULL, &audio_backend_null, GVO_MACOS);
    gvo_test(g, GVO_TEST_MIC, now); /* only on the page */
    T_ASSERT(gvo_look(g)->test == GVO_TEST_NONE && !gvo_keeps(g));
    gvo_show(g, 1, now);
    use_files(g);
    gvo_test(g, GVO_TEST_MIC, now);
    run(g, 1000u * MS);
    T_EQ_INT(gvo_look(g)->phase, GVO_RECORDING);
    T_ASSERT(gvo_keeps(g));
    T_ASSERT(gvo_look(g)->level > 0.2f && gvo_look(g)->done > 0.05f && gvo_look(g)->done < 0.5f);
    T_EQ_INT((long long)loudest_of(WAV_OUT, &bytes), 0); /* the headset is not open meanwhile */
    T_EQ_INT(bytes, 0);
    run(g, 4000u * MS);
    T_EQ_INT(gvo_look(g)->phase, GVO_PLAYING);
    took = 5000u * MS + until_done(g, 20000u * MS);
    T_ASSERT(took > 8000u * MS && took < 11000u * MS);
    T_ASSERT(!gvo_look(g)->bad && said(g, T(gui_voice_heard)));
    T_ASSERT(headset_played(g, &bytes) > 3000u);
    T_ASSERT(bytes > 4 * 96000 && bytes < 6 * 96000);
    T_ASSERT(!gvo_keeps(g)); /* gone once it was heard */

    /* clear, when the user wants no effects; and stopped halfway */
    c = gvo_look(g)->conf;
    c.effects = 0;
    gvo_set(g, &c, now);
    gvo_test(g, GVO_TEST_MIC, now);
    run(g, 6000u * MS);
    T_EQ_INT(gvo_look(g)->phase, GVO_PLAYING);
    gvo_test(g, GVO_TEST_NONE, now);
    T_ASSERT(gvo_look(g)->test == GVO_TEST_NONE && gvo_look(g)->phase == GVO_IDLE);
    run(g, 200u * MS);
    T_ASSERT(!gvo_keeps(g));

    /* or when the page is left */
    gvo_test(g, GVO_TEST_MIC, now);
    run(g, 1000u * MS);
    T_ASSERT(gvo_keeps(g));
    gvo_show(g, 0, now);
    run(g, 200u * MS);
    T_ASSERT(!gvo_keeps(g) && gvo_look(g)->test == GVO_TEST_NONE);
    gvo_show(g, 1, now);

    /* one test in place of another */
    gvo_test(g, GVO_TEST_MIC, now);
    run(g, 1000u * MS);
    gvo_test(g, GVO_TEST_HEADSET, now);
    run(g, 500u * MS);
    T_ASSERT(gvo_look(g)->test == GVO_TEST_HEADSET && gvo_look(g)->phase == GVO_PLAYING);
    gvo_free(g); /* in the middle of it */

    T_CASE("gui voice: what is wrong with a microphone");
    write_wav(20);
    g = make(NULL, &audio_backend_null, GVO_MACOS);
    gvo_show(g, 1, now);
    use_files(g);
    gvo_test(g, GVO_TEST_MIC, now);
    (void)until_done(g, 20000u * MS);
    T_ASSERT(gvo_look(g)->bad && said(g, T(gui_voice_quiet)));
    write_wav(32767);
    gvo_test(g, GVO_TEST_MIC, now);
    (void)until_done(g, 20000u * MS);
    T_ASSERT(gvo_look(g)->bad && said(g, T(gui_voice_loud)));
    write_wav(0); /* digital silence: the system may keep it from us, and may be asking the user */
    gvo_test(g, GVO_TEST_MIC, now);
    run(g, 3000u * MS);
    T_ASSERT(gvo_look(g)->test == GVO_TEST_MIC && gvo_look(g)->phase == GVO_OPENING && said(g, T(gui_voice_waiting)));
    took = until_done(g, 60000u * MS);
    T_ASSERT(took < 20000u * MS && gvo_look(g)->bad && said(g, T(gui_voice_allow_macos)));
    gvo_free(g);
}

static void test_chime(void)
{
    long bytes = 0;
    unsigned loudest;
    voice_conf c;
    gvo *g;
    T_CASE("gui voice: the notes for headset and speaker");
    (void)remove(WAV_OUT);
    g = make(NULL, &audio_backend_null, GVO_LINUX);
    gvo_show(g, 1, now);
    use_files(g);
    gvo_test(g, GVO_TEST_HEADSET, now);
    T_ASSERT(until_done(g, 20000u * MS) < 4000u * MS);
    T_ASSERT(!gvo_look(g)->bad && gvo_look(g)->note_of == GVO_TEST_HEADSET && said(g, T(gui_voice_notes)));
    loudest = headset_played(g, &bytes);
    T_ASSERT(loudest > 3000u && loudest < 32000u);
    c = gvo_look(g)->conf;
    c.headset_volume = 0;
    gvo_set(g, &c, now);
    gvo_test(g, GVO_TEST_HEADSET, now);
    (void)until_done(g, 20000u * MS);
    T_EQ_INT((long long)headset_played(g, &bytes), 0);
    T_ASSERT(bytes > 0);
    gvo_test(g, GVO_TEST_SPEAKER, now);
    run(g, 300u * MS);
    T_ASSERT(gvo_look(g)->level > 0.2f); /* the speaker has a volume of its own */
    (void)until_done(g, 20000u * MS);
    T_EQ_INT(gvo_look(g)->note_of, GVO_TEST_SPEAKER);
    gvo_free(g);
    (void)remove(WAV_OUT);
    (void)remove(WAV_IN);
}

static void test_keys(void)
{
    static const unsigned char joy[12] = {0, 0, 0, 0, 1};
    static const unsigned char idle[12] = {0};
    voice_conf c;
    gvo *g;
    T_CASE("gui voice: push-to-talk keys from the window");
    g = make(NULL, &audio_backend_null, GVO_LINUX);
    T_ASSERT(gvo_key(g, PTT_KEY, 'A', 1) == 0);
    gvo_learn(g, 1); /* only on the page */
    T_ASSERT(!gvo_look(g)->learning);
    gvo_show(g, 1, now);
    T_ASSERT(!gvo_busy(g) && !gvo_wants_joys(g));
    gvo_learn(g, 1);
    T_ASSERT(gvo_look(g)->learning && gvo_busy(g) && gvo_wants_joys(g));
    run(g, 50u * MS);
    T_EQ_INT(gvo_key(g, PTT_KEY, PTT_KEY_LEFT_CTRL, 1), 1); /* not for the widgets */
    run(g, 50u * MS);
    T_ASSERT(!gvo_look(g)->learning && gvo_look(g)->conf.nptt == 1);
    T_EQ_INT(gvo_look(g)->conf.ptt[0].code, PTT_KEY_LEFT_CTRL);
    T_EQ_INT(gvo_look(g)->conf.ptt[0].action, PTT_SELECTED);
    T_ASSERT(gvo_look(g)->key[0][0] != '\0');
    (void)gvo_key(g, PTT_KEY, PTT_KEY_LEFT_CTRL, 0);
    run(g, 100u * MS);
    T_ASSERT(!gvo_look(g)->held && !gvo_wants_joys(g));
    T_EQ_INT(gvo_key(g, PTT_KEY, PTT_KEY_LEFT_CTRL, 1), 0);
    run(g, 20u * MS);
    T_ASSERT(gvo_look(g)->held);
    gvo_unfocus(g);
    run(g, 100u * MS);
    T_ASSERT(!gvo_look(g)->held);

    gvo_learn(g, 1); /* the same once more */
    run(g, 20u * MS);
    (void)gvo_key(g, PTT_KEY, PTT_KEY_LEFT_CTRL, 1);
    run(g, 50u * MS);
    T_ASSERT(gvo_look(g)->conf.nptt == 1 && said(g, T(gui_voice_key_known)));
    (void)gvo_key(g, PTT_KEY, PTT_KEY_LEFT_CTRL, 0);
    gvo_learn(g, 1);
    T_EQ_STR(gvo_look(g)->note, "");
    run(g, 20u * MS);
    (void)gvo_key(g, PTT_KEY, PTT_KEY_ESCAPE, 1);
    run(g, 50u * MS);
    T_ASSERT(!gvo_look(g)->learning && gvo_look(g)->conf.nptt == 1);

    gvo_learn(g, 1);
    gvo_joy(g, "030000004f0400000ab1000000000000", 1, "Stick", idle, sizeof idle);
    run(g, 20u * MS);
    gvo_joy(g, "030000004f0400000ab1000000000000", 1, "Stick", joy, sizeof joy);
    run(g, 50u * MS);
    T_ASSERT(!gvo_look(g)->learning && gvo_look(g)->conf.nptt == 2);
    T_EQ_INT(gvo_look(g)->conf.ptt[1].code, 5);
    T_ASSERT(strstr(gvo_look(g)->key[1], "Stick") != NULL && gvo_wants_joys(g));

    c = gvo_look(g)->conf;
    c.nptt = 0;
    gvo_set(g, &c, now);
    gvo_learn(g, 1); /* and nobody presses anything */
    run(g, 16000u * MS);
    T_ASSERT(!gvo_look(g)->learning && !gvo_busy(g));
    gvo_free(g);
}

void suite_gui_voice(void)
{
    now = 1000000u;
    test_choices();
    test_meter();
    test_saving();
    test_devices();
    test_mic();
    test_chime();
    test_keys();
}
