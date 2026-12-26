/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* native/sw_voice.c between a mock of the library and the stand-in for swift (standin.c): what is heard, what is sent,
 * and what swift is told, frame by frame. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "standin.h"
#include "text/swift.h"

#include <windows.h>

static int fails, checks;
#define OK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

sw_fns sw, sw_real;
uint64_t host_ms = 100000;

/* ---- the framework ------------------------------------------------------- */

static volatile LONG enabled = 1;
static char log_[1 << 16];
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile LONG fault_in_send, fault_in_next, fault_in_radios, library_gone;

const oan_settings *oan_get_settings(void)
{
    static oan_settings s;
    s.voice_file = "/there/voice.conf";
    return &s;
}
oa *oan_session(void) { return (oa *)(void *)&enabled; }
int oan_enabled(void) { return enabled; }
void oan_refused(void) {}
const char *oan_refusal(void) { return "off"; }
void oan_log(const char *f, ...)
{
    va_list a;
    size_t n;
    pthread_mutex_lock(&log_lock);
    n = strlen(log_);
    va_start(a, f);
    (void)vsnprintf(log_ + n, sizeof log_ - n - 2, f, a);
    va_end(a);
    strcat(log_, "\n");
    pthread_mutex_unlock(&log_lock);
}

static __thread jmp_buf marks[16];
static __thread int depth;
int oan_guard_begin_always(oan_guard *g)
{
    if (depth == 16)
        abort();
    g->active = 1;
    g->regs[0] = (uintptr_t)depth++;
    return 1;
}
int oan_guard_begin(oan_guard *g)
{
    g->active = 0;
    return enabled ? oan_guard_begin_always(g) : 0;
}
void oan_guard_end(oan_guard *g)
{
    if (g->active)
        depth = (int)g->regs[0];
}
jmp_buf *host_mark(oan_guard *g) { return &marks[g->regs[0]]; }
void host_fault(void)
{
    if (depth == 0)
        abort(); /* nothing guards it: swift would have crashed */
    InterlockedExchange(&enabled, 0);
    si_refuse();
    longjmp(marks[depth - 1], 1);
}

/* The same in the library: from then on each call to it ends in the guard it is made in. */
static void library_fault(void)
{
    InterlockedExchange(&library_gone, 1);
    host_fault();
}

/* ---- the rest of the glue ------------------------------------------------ */

static int ui_offered = -2, ui_again;
static char ui_line[700], said[700];
void sw_ui_voice(int offered, const char *line)
{
    ui_offered = offered;
    (void)snprintf(ui_line, sizeof ui_line, "%s", line);
}
static int says(int severity, const char *text) /* sw_say's last */
{
    char t[700];
    (void)snprintf(t, sizeof t, "%d %s", severity, text);
    return strcmp(said, t) == 0;
}
void sw_ui_voice_again(void) { ui_again++; }
void sw_ui_voice_over(void) { strcpy(ui_line, "off"); }
static int tones_found;
static volatile LONG tones_wanted = 1;
void sw_ui_tones(int shown) { InterlockedExchange(&tones_wanted, shown); } /* swift's main thread does it later */
/* 1: the switches for tones are there on both pages, 0: on neither, -1: something else. The rest stays as it was. */
static int tones(void)
{
    static const char *const page[] = {"comp_AudioNotification", "comp_AudioNotificaton"};
    int i, n = 0;
    tones_found = sw_show_tones(si_window, tones_wanted);
    for (i = 0; i < 2; i++) {
        n += si_shown(page[i], "cb_SetupXClicked") + si_shown(page[i], "cb_SetupXBlocked");
        if (si_shown(page[i], "cb_SetupAudioPTTClickDown") != 1)
            return -1;
    }
    return tones_found != 4 ? -1 : n == 4 ? 1 : n == 0 ? 0 : -1;
}
void sw_say(int severity, const char *text) { (void)snprintf(said, sizeof said, "%d %s", severity, text); }
/* sw_refuse.c has the other gates too: nothing here goes through them */
void sw_ui_close_login(void *page) { (void)page; abort(); }
sw_user *sw_our_user(sw_user *u) { (void)u; abort(); }
sw_server *sw_our_server(sw_server *s) { (void)s; abort(); }
void sw_let_go(void **shared) { (void)shared; abort(); }
sw_str *sw_qs(sw_str *q, const char *s) { return sw.q_str_utf8(q, s, -1); }
const char *sw_u8(const sw_str *q, char *out, size_t cap)
{
    (void)sw_utf16_to_utf8(q->p, (size_t)q->n, out, cap);
    return out;
}

/* ---- the library --------------------------------------------------------- */

static struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int started, stopped, idle;       /* idle: the pump waits and has nothing */
    oa_voice_config cfg;
    oa_voice_frame q[256];
    float pcm[256][SW_FRAME];
    int n;
    oa_radios radios;
    int nradios, start_fails;
    struct { uint32_t radios; size_t len; int last; uint8_t first; } sent[256];
    int nsent;
    int neffects, effects;
    int late; /* a wait for a frame is over */
} L = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};

int oa_voice_start(oa *k, const oa_voice_config *c, char *err, size_t cap)
{
    (void)k;
    if (L.start_fails) {
        (void)snprintf(err, cap, "no");
        return -1;
    }
    L.cfg = *c;
    L.started = 1;
    L.stopped = 0;
    return 0;
}
void oa_voice_stop(oa *k)
{
    (void)k;
    if (library_gone)
        library_fault();
    pthread_mutex_lock(&L.lock);
    L.stopped = 1;
    pthread_cond_broadcast(&L.changed);
    pthread_mutex_unlock(&L.lock);
}
int oa_voice_next(oa *k, oa_voice_frame *out, int timeout_ms)
{
    static float pcm[SW_FRAME];
    int r = 1;
    (void)k; (void)timeout_ms;
    if (fault_in_next || library_gone)
        library_fault();
    pthread_mutex_lock(&L.lock);
    while (L.n == 0 && !L.stopped && L.late == 0) {
        L.idle = 1;
        pthread_cond_broadcast(&L.changed);
        pthread_cond_wait(&L.changed, &L.lock);
    }
    L.idle = 0;
    if (L.stopped) {
        r = -1;
    } else if (L.n == 0) {
        r = 0; /* nothing came in time */
        L.late = 0;
    } else {
        *out = L.q[0];
        memcpy(pcm, L.pcm[0], sizeof pcm);
        out->data = pcm;
        L.n--;
        memmove(&L.q[0], &L.q[1], (size_t)L.n * sizeof L.q[0]);
        memmove(L.pcm[0], L.pcm[1], (size_t)L.n * sizeof L.pcm[0]);
    }
    pthread_mutex_unlock(&L.lock);
    return r;
}
int oa_voice_send(oa *k, uint32_t radios, const void *opus, size_t len, int last)
{
    (void)k;
    if (fault_in_send || library_gone)
        library_fault();
    if (L.nsent < 256) {
        L.sent[L.nsent].radios = radios;
        L.sent[L.nsent].len = len;
        L.sent[L.nsent].last = last;
        L.sent[L.nsent++].first = len > 0 ? *(const uint8_t *)opus : 0;
    }
    return 0;
}
void oa_voice_settings_init(oa_voice_settings *s)
{
    uint32_t size = s->size;
    memset(s, 0, sizeof *s);
    s->size = size;
    s->effects = 1;
}
int oa_voice_set(oa *k, const oa_voice_settings *s) { (void)k; L.neffects++; L.effects = s->effects; return 0; }
int oa_set_radios(oa *k, const oa_radios *r)
{
    (void)k;
    if (fault_in_radios || library_gone)
        library_fault();
    L.nradios++;
    L.radios = *r;
    return 0;
}
void oa_get_voice_status(oa *k, oa_voice_status *s) { (void)k; s->offered = -1; }

/* ---- a sound that can be told apart, sample by sample -------------------- */

static float tone(int radio, int at) { return (float)((at % 9973) + 1) / 10000.0f * (radio ? -1.0f : 1.0f); }

static int made[2]; /* samples given to each radio */

/* A frame of a radio; who: "EIN1,BAW2"; a name after '-' has just stopped. */
static void frame(int radio, uint32_t khz, int flags, const char *who)
{
    oa_voice_frame *f;
    char names[200], *p, *save = NULL;
    int i;
    pthread_mutex_lock(&L.lock);
    if (L.n == 256)
        abort();
    f = &L.q[L.n];
    memset(f, 0, sizeof *f);
    f->size = sizeof *f;
    f->flags = flags;
    f->format = OA_SOUND_F32;
    f->len = SW_FRAME * sizeof(float);
    for (i = 0; i < SW_FRAME; i++)
        L.pcm[L.n][i] = tone(radio & 1, made[radio & 1]++);
    f->nheard = 1;
    f->heard[0].index = radio;
    f->heard[0].freq_khz = khz;
    f->heard[0].ratio = 0.3f;
    (void)snprintf(names, sizeof names, "%s", who);
    for (p = strtok_r(names, ",", &save); p != NULL; p = strtok_r(NULL, ",", &save)) {
        oa_talker *t = &f->talker[f->ntalkers++];
        if (*p == '-')
            t->flags = OA_TALKER_END;
        (void)snprintf(t->callsign, sizeof t->callsign, "%s", strcmp(p, "?") == 0 ? "" : p + (*p == '-'));
    }
    L.n++;
    pthread_cond_broadcast(&L.changed);
    pthread_mutex_unlock(&L.lock);
}

/* All frames are through the pump, and what it posted has run. */
static void run(void)
{
    pthread_mutex_lock(&L.lock);
    while (!L.stopped && !(L.idle && L.n == 0))
        pthread_cond_wait(&L.changed, &L.lock);
    pthread_mutex_unlock(&L.lock);
    si_run();
}

/* Nothing has come for so long that the pump looks around. */
static void tick(void)
{
    pthread_mutex_lock(&L.lock);
    L.late = 1;
    pthread_cond_broadcast(&L.changed);
    while (L.late != 0 || !L.idle)
        pthread_cond_wait(&L.changed, &L.lock);
    pthread_mutex_unlock(&L.lock);
    si_run();
}

/* The library reads the settings file when it likes, and then what is in it counts. */
static void file_is_read(int effects)
{
    pthread_mutex_lock(&L.lock);
    L.effects = effects;
    pthread_mutex_unlock(&L.lock);
    host_ms += 1000;
    tick();
}

static void state(int code, const char *text)
{
    oa_event e;
    memset(&e, 0, sizeof e);
    e.type = OA_EV_VOICE;
    e.code = code;
    e.text = text;
    OK(sw_voice_event(&e) == 1);
    si_run();
}

/* In out[from..to): the first sample that is not 0, or to. */
static int first_sound(const float *out, int from, int to)
{
    while (from < to && out[from] == 0.0f)
        from++;
    return from;
}
/* out[from..] is the tone from sample `at` on: how many samples of it, exactly as the library made them */
static int same(const float *out, int from, int to, int radio, int at)
{
    int n = 0;
    while (from + n < to && out[from + n] == tone(radio, at + n))
        n++;
    return n;
}
static void quiet(si_client *c) { c->r[0].nout = c->r[1].nout = 0; }

/* What is in swift's buffer when its voice goes off is still ours, and its own effects must not touch it. */
static void rest(si_client *c, int from)
{
    int at, n;
    quiet(c);
    si_card(c, SW_CUSHION_MAX + 4 * SW_FRAME);
    at = first_sound(c->r[1].out, 0, c->r[1].nout);
    n = same(c->r[1].out, at, c->r[1].nout, 1, from);
    OK(n == 2 * SW_FRAME);
    OK(first_sound(c->r[1].out, at + n, c->r[1].nout) == c->r[1].nout);
}

/* ---- the tests ----------------------------------------------------------- */

static void test_cushion(void)
{
    sw_cushion c;
    float in[SW_FRAME], out[SW_FRAME_MAX];
    int len, i, fill, worst;
    double clock;
    sw_cushion_init(&c);
    OK(sw_cushion_next(&c, 0, &len) == 2880 && len == SW_FRAME && c.dry == 0);
    OK(sw_cushion_next(&c, 2880, &len) == 0 && len == SW_FRAME);
    OK(sw_cushion_next(&c, 0, &len) == 3840 && c.dry == 1); /* dry in the middle: more from now on */
    for (i = 0; i < 10; i++)
        (void)sw_cushion_next(&c, 0, &len);
    OK(c.want == SW_CUSHION_MAX);
    sw_cushion_begin(&c);
    OK(sw_cushion_next(&c, 0, &len) == SW_CUSHION_MAX && c.dry == 11); /* a new stream finds it empty: nothing wrong */
    OK(sw_cushion_next(&c, 14401, &len) == 0 && len == 0 && c.cut == 1);
    /* a sound card that runs 0.1 % fast, then slow: ten minutes each without a gap, and without piling up */
    for (i = -1; i <= 1; i += 2) {
        int k;
        sw_cushion_init(&c);
        fill = 0;
        worst = 0;
        clock = 0;
        for (k = 0; k < 30000; k++) {
            fill += sw_cushion_next(&c, fill, &len);
            fill += len;
            clock += SW_FRAME * (1.0 + i * 0.001);
            if ((int)clock >= 480) {
                int take = (int)clock / 480 * 480;
                clock -= take;
                fill = fill > take ? fill - take : 0;
            }
            if (k > 1000 && fill > worst)
                worst = fill;
        }
        OK(c.dry == 0 && c.cut == 0 && worst < 5000);
        if (c.dry != 0 || worst >= 5000)
            printf("  %+d: dry %u, cut %u, most %d\n", i, (unsigned)c.dry, (unsigned)c.cut, worst);
    }
    for (i = 0; i < SW_FRAME; i++)
        in[i] = (float)sin(i * 0.05);
    sw_stretch(in, SW_FRAME, out, SW_FRAME);
    OK(memcmp(in, out, sizeof in) == 0);
    for (len = SW_FRAME - 4; len <= SW_FRAME + 4; len += 8) {
        float far = 0;
        sw_stretch(in, SW_FRAME, out, len);
        OK(out[0] == in[0] && out[len - 1] == in[SW_FRAME - 1]);
        for (i = 0; i < len; i++)
            far = fmaxf(far, fabsf(out[i] - (float)sin(i * 0.05 * (SW_FRAME - 1) / (len - 1))));
        OK(far < 0.001f);
    }
}

static void test_no_client_yet(void)
{
    state(OA_VOICE_OFFLINE, NULL);
    OK(ui_offered == -1 && ui_line[0] == '\0');
}

static void test_codec(void)
{
    static const int want[][2] = {{4004, 1103}, {4006, 1}, {4010, 5}, {4012, 0}, {4016, 0}, {4024, 3001}};
    size_t i;
    int k, found = 0;
    for (i = 0; i < sizeof want / sizeof want[0]; i++)
        for (k = 0; k < si_ncodec; k++)
            found += si_codec[k][0] == want[i][0] && si_codec[k][1] == want[i][1];
    OK(si_rate == 16000 && found == 6 && si_ncodec == 6);
}

static void test_connected(si_client *c)
{
    /* the start: nothing is on, the radios are known */
    si_run();
    OK(!si_connected(c) && !si_alive(c) && c->signals_status == 0);
    OK(L.radios.n == 2 && L.radios.radio[0].index == 0 && L.radios.radio[0].freq_khz == 122800 && L.radios.radio[0].rx &&
       L.radios.radio[0].tx && !L.radios.radio[1].tx && L.radios.radio[1].rx && L.radios.radio[0].volume == 1.0f);
    si_login(c);
    OK(c->own_connects == 0);
    OK(tones() == 1);
    state(OA_VOICE_LISTEN_ONLY, NULL);
    OK(tones() == 0); /* they do nothing now */
    OK(si_connected(c) && si_alive(c) && c->signals_status == 1 && c->connected == 1 && c->effects_off == 1);
    OK(ui_offered == 1 && strcmp(ui_line, T(swift_voice_listen_only)) == 0);
    state(OA_VOICE_READY, "Voice is there.");
    OK(c->signals_status == 1 && strcmp(ui_line, "Voice is there.") == 0); /* no second signal */
    file_is_read(0);
    OK(L.neffects == 0 && L.effects == 0); /* what the user chose in the openfsd app counts */
}

static void test_received(si_client *c)
{
    int i, at, got;
    const float *out = c->r[0].out;
    char wrong[200]; /* the line's beginning, whatever its numbers */
    (void)snprintf(wrong, sizeof wrong, "%s", TE(swift_voice_log_frame_wrong));
    wrong[strcspn(wrong, "%")] = '\0';
    made[0] = made[1] = 0;
    quiet(c);
    c->khz[1] = 118600;
    si_tuned(c);
    for (i = 0; i < 20; i++) {
        frame(0, 122800, i == 0 ? OA_FRAME_BEGIN : 0, i < 10 ? "EIN123" : "EIN123,BAW7");
        frame(1, 118600, i == 0 ? OA_FRAME_BEGIN : 0, "?");
        run();
        if (i == 0)
            OK(strcmp(c->lamp[0], "EIN123") == 0 && strcmp(c->lamp[1], "UNKNOWN") == 0);
        si_card(c, SW_FRAME);
    }
    OK(strcmp(c->lamp[0], "EIN123,BAW7") == 0);
    for (i = 0; i < 5; i++) {
        frame(0, 122800, i == 4 ? OA_FRAME_END : 0, "-EIN123");
        frame(1, 118600, i == 4 ? OA_FRAME_END : 0, "-EIN9");
        run();
        si_card(c, SW_FRAME);
    }
    OK(c->lamp[0][0] == '\0' && c->lamp[1][0] == '\0'); /* the tail: nobody speaks */
    for (i = 0; i < 10; i++)
        si_card(c, SW_FRAME);
    /* 60 ms of silence, then the library's samples to the last one, then nothing */
    at = first_sound(out, 0, c->r[0].nout);
    got = same(out, at, c->r[0].nout, 0, 0);
    OK(at == 2880 && got == 25 * SW_FRAME && first_sound(out, at + got, c->r[0].nout) == c->r[0].nout);
    at = first_sound(c->r[1].out, 0, c->r[1].nout);
    OK(at == 2880 && same(c->r[1].out, at, c->r[1].nout, 1, 0) == 25 * SW_FRAME);
    OK(!c->r[0].in[0].in_use && !c->r[1].in[0].in_use); /* its inputs are free again */
    OK(c->other_packets == 0 && c->too_long == 0 && c->tones == 0);
    OK(si_flag(1 << 14) && si_flag(1 << 3)); /* swift's other uses of its settings */
    OK(strstr(log_, wrong) == NULL);
    c->khz[1] = 122800;
    si_tuned(c);
}

/* The network, or the computer, stands still for a moment. */
static void test_stall(si_client *c)
{
    int i, at, n;
    made[0] = 0;
    quiet(c);
    for (i = 0; i < 6; i++) {
        frame(0, 122800, i == 0 ? OA_FRAME_BEGIN : 0, "EIN123");
        run();
        si_card(c, SW_FRAME);
    }
    si_card(c, 5 * SW_FRAME); /* runs dry */
    frame(0, 122800, 0, "EIN123");
    run();
    OK(c->r[0].in[0].n == 3840 + SW_FRAME); /* begins again with more in front */
    for (i = 0; i < 60; i++)
        frame(0, 122800, 0, "EIN123");
    pthread_mutex_lock(&L.lock);
    while (!(L.idle && L.n == 0))
        pthread_cond_wait(&L.changed, &L.lock);
    pthread_mutex_unlock(&L.lock);
    OK(si_jobs == 25); /* swift's thread was busy: not more than half a second waits for it */
    si_run();
    OK(c->r[0].in[0].n <= 14400 + SW_FRAME);
    frame(0, 122800, OA_FRAME_END, "-EIN123");
    run();
    for (i = 0; i < 40; i++)
        si_card(c, SW_FRAME);
    OK(!c->r[0].in[0].in_use);
    at = first_sound(c->r[0].out, 0, c->r[0].nout);
    n = same(c->r[0].out, at, c->r[0].nout, 0, 0);
    OK(at == 2880 && n == 6 * SW_FRAME);
}

/* Both radios on one frequency: heard once, both lamps. */
static void test_same_channel(si_client *c)
{
    int i;
    made[0] = made[1] = 0;
    quiet(c);
    for (i = 0; i < 8; i++) {
        frame(0, 122800, i == 0 ? OA_FRAME_BEGIN : 0, "EIN123");
        frame(1, 122800, i == 0 ? OA_FRAME_BEGIN : 0, "EIN123");
        run();
        si_card(c, SW_FRAME);
    }
    OK(strcmp(c->lamp[0], "EIN123") == 0 && strcmp(c->lamp[1], "EIN123") == 0);
    OK(first_sound(c->r[1].out, 0, c->r[1].nout) == c->r[1].nout);
    i = first_sound(c->r[0].out, 0, c->r[0].nout);
    OK(i <= SW_CUSHION_MAX && i % SW_FRAME == 0 && same(c->r[0].out, i, c->r[0].nout, 0, 0) == c->r[0].nout - i);
    /* COM1 is switched off: COM2 goes on, and is heard */
    c->rx[0] = c->tx[0] = 0;
    si_tuned(c);
    OK(L.radios.n == 1 && L.radios.radio[0].index == 1);
    frame(0, 122800, OA_FRAME_END, "-EIN123");
    quiet(c);
    for (i = 0; i < 8; i++) {
        frame(1, 122800, 0, "EIN123");
        run();
        si_card(c, SW_FRAME);
    }
    OK(first_sound(c->r[1].out, 0, c->r[1].nout) < c->r[1].nout);
    frame(1, 122800, OA_FRAME_END, "-EIN123");
    run();
    si_card(c, 20 * SW_FRAME);
    c->rx[0] = c->tx[0] = 1;
    si_tuned(c);
}

static void test_retune(si_client *c)
{
    int i, before = L.nradios, lost;
    made[0] = 0;
    quiet(c);
    si_tuned(c);
    OK(L.nradios == before); /* nothing new: nothing said */
    for (i = 0; i < 3; i++) {
        frame(0, 122800, i == 0 ? OA_FRAME_BEGIN : 0, "EIN123");
        run();
    }
    c->khz[0] = 118024.9996; /* as swift's own arithmetic has 118.025 */
    si_tuned(c);
    OK(L.nradios == before + 1 && L.radios.radio[0].freq_khz == 118025);
    frame(0, 122800, OA_FRAME_END, "-EIN123"); /* was on its way: swift has another frequency there now */
    run();
    OK(c->r[0].in[0].n == 0 && !c->r[0].in[0].in_use);
    lost = made[0];
    for (i = 0; i < 6; i++) {
        frame(0, 118025, i == 0 ? OA_FRAME_BEGIN : 0, "DLH5");
        run();
        si_card(c, SW_FRAME);
    }
    OK(strcmp(c->lamp[0], "DLH5") == 0);
    i = first_sound(c->r[0].out, 0, c->r[0].nout);
    OK(i <= SW_CUSHION_MAX && i < c->r[0].nout && same(c->r[0].out, i, c->r[0].nout, 0, lost) == c->r[0].nout - i);
    frame(0, 118025, OA_FRAME_END, "-DLH5");
    run();
    si_card(c, 20 * SW_FRAME);
    c->khz[0] = 122800;
    si_tuned(c);
}

static void test_sent(si_client *c)
{
    static const uint8_t p[200] = {0x48, 1, 2, 3};
    int i;
    char not_sent[200];
    (void)snprintf(not_sent, sizeof not_sent, TE(swift_voice_log_packet_not_sent), 161);
    L.nsent = 0;
    si_mic(c, p, 40);
    OK(L.nsent == 0); /* the microphone runs all the time */
    si_press(c, 1);
    for (i = 0; i < 5; i++) {
        si_mic(c, p, 40);
        host_ms += 20;
    }
    si_press(c, 0);
    for (i = 0; i < 3; i++) {
        si_mic(c, p, 40);
        host_ms += 20;
    }
    OK(L.nsent == 6 && L.sent[0].radios == 1 && L.sent[0].len == 40 && L.sent[0].first == 0x48 && !L.sent[4].last && L.sent[5].last);
    OK(c->own_sent == 0);
    /* on COM2 */
    c->tx[0] = 0;
    c->tx[1] = 1;
    si_tuned(c);
    L.nsent = 0;
    si_press(c, 1);
    si_mic(c, p, 40);
    si_mic(c, p, 161);
    OK(L.nsent == 1 && L.sent[0].radios == 2 && strstr(log_, not_sent) != NULL);
    host_ms += 500;
    si_press(c, 0);
    si_mic(c, p, 40);
    OK(L.nsent == 1); /* the library has ended that one itself */
    /* no radio transmits */
    c->tx[1] = 0;
    si_tuned(c);
    si_press(c, 1);
    si_mic(c, p, 40);
    si_press(c, 0);
    si_mic(c, p, 40);
    OK(L.nsent == 1);
    c->tx[0] = 1;
    si_tuned(c);
}

static void test_own_test(si_client *c)
{
    static const uint8_t p[] = {0x48, 1, 2, 3};
    int i, names;
    L.nsent = 0;
    c->loopback = 1;
    c->khz[1] = 118600; /* COM2 is not silent while COM1 transmits */
    si_tuned(c);
    quiet(c);
    si_press(c, 1);
    names = c->signals_names;
    for (i = 0; i < 10; i++) {
        si_mic(c, p, sizeof p);
        si_card(c, SW_FRAME);
    }
    OK(L.nsent == 0 && c->r[1].out[9 * SW_FRAME] == 0.25f && c->signals_names > names && strstr(c->lamp[1], "loopback") != NULL);
    si_press(c, 0);
    c->loopback = 0;
    si_forget(c);
    c->khz[1] = 122800;
    si_tuned(c);
    si_card(c, SW_FRAME);
}

static void test_muted(si_client *c)
{
    static const uint8_t p[] = {0x48};
    state(OA_VOICE_MUTED, "A supervisor has muted you.");
    OK(c->blocked && si_connected(c) && says(SW_SAY_WARNING, "A supervisor has muted you."));
    L.nsent = 0;
    si_press(c, 1);
    si_mic(c, p, 1);
    OK(!c->transmit && L.nsent == 0);
    state(OA_VOICE_READY, NULL);
    OK(!c->blocked);
    si_press(c, 1);
    si_mic(c, p, 1);
    OK(L.nsent == 1);
    /* too long: the library is told of the key until the user releases it, and what it says stays on the page until then */
    state(OA_VOICE_CUT, NULL);
    OK(c->transmit && says(SW_SAY_WARNING, T(swift_voice_cut)));
    si_mic(c, p, 1);
    OK(L.nsent == 2 && !L.sent[1].last);
    si_press(c, 0);
    si_mic(c, p, 1);
    OK(L.nsent == 3 && L.sent[2].last);
    state(OA_VOICE_READY, NULL);
}

static void test_effects(si_client *c)
{
    int n = L.neffects;
    si_effects(c, 1);
    OK(L.neffects == n + 1 && L.effects == 0 && c->effects_off == 1);
    si_effects(c, 1);
    OK(L.neffects == n + 1);
    si_effects(c, 0);
    OK(L.neffects == n + 2 && L.effects == 1 && c->effects_off == 1); /* swift's own stay off */
    /* what the user has chosen in swift wins, now and each time the openfsd app writes its file */
    file_is_read(0);
    OK(L.effects == 1);
    si_effects(c, 1);
    file_is_read(1);
    OK(L.effects == 0);
    file_is_read(1);
    OK(L.effects == 0);
    si_effects(c, 0);
    OK(L.effects == 1);
}

static void test_lost_and_none(si_client *c)
{
    static const uint8_t p[] = {0x48};
    int i, signals = c->signals_status;
    made[0] = made[1] = 0;
    c->khz[1] = 118600;
    si_tuned(c);
    si_card(c, 20 * SW_FRAME);
    /* the session breaks while somebody is heard and the key is down (which makes swift forget what COM1 has) */
    frame(0, 122800, OA_FRAME_BEGIN, "EIN123");
    frame(1, 118600, OA_FRAME_BEGIN, "BAW2");
    frame(1, 118600, 0, "BAW2");
    run();
    si_press(c, 1);
    si_mic(c, p, 1);
    state(OA_VOICE_OFFLINE, NULL);
    OK(!si_connected(c) && c->connected == 0 && c->signals_status == signals + 1 && c->lamp[0][0] == '\0');
    OK(tones() == 1);
    rest(c, 0);
    OK(c->effects_off == 1);
    host_ms += 1000;
    tick();
    OK(c->effects_off == 0); /* as the user has it */
    L.nsent = 0;
    si_mic(c, p, 1);
    si_mic(c, p, 1);
    OK(L.nsent <= 1 && c->own_sent == 0);
    si_press(c, 0);
    frame(0, 122800, 0, "EIN123"); /* late */
    i = c->signals_names;
    run();
    OK(c->signals_names == i);
    said[0] = '\0';
    state(OA_VOICE_NONE, NULL);
    OK(ui_offered == 0 && strcmp(ui_line, T(swift_voice_none)) == 0 && says(SW_SAY_INFO, T(swift_voice_none)));
    OK(!si_connected(c) && c->signals_status == signals + 1);
    said[0] = '\0';
    state(OA_VOICE_NONE, NULL);
    OK(said[0] == '\0'); /* once */
    state(OA_VOICE_ELSEWHERE, NULL);
    OK(!si_connected(c) && ui_offered == 1 && says(SW_SAY_WARNING, T(swift_voice_elsewhere)) && tones() == 1);
    said[0] = '\0';
    state(OA_VOICE_OFFLINE, NULL); /* the library has asked again whether it is still so */
    state(OA_VOICE_ELSEWHERE, NULL);
    OK(said[0] == '\0');
    state(OA_VOICE_READY, NULL);
    OK(si_connected(c) && c->signals_status == signals + 2 && c->effects_off == 1 && tones() == 0);
    si_card(c, 20 * SW_FRAME);
}

/* The key is up, or counts as up: whatever the microphone hears, nothing goes out. The next press works at once. */
static void not_until_pressed(si_client *c)
{
    static const uint8_t p[] = {0x48};
    int i, frames = 0;
    for (i = 0; i < 10; i++) {
        host_ms += 20;
        si_mic(c, p, 1);
    }
    for (i = 0; i < L.nsent; i++)
        frames += L.sent[i].len > 0 && !L.sent[i].last;
    OK(frames == 0 && !c->transmit);
    si_press(c, 0); /* who has held it lets go now */
    L.nsent = 0;
    si_press(c, 1);
    si_mic(c, p, 1);
    OK(c->transmit && L.nsent == 1 && !L.sent[0].last);
    si_press(c, 0);
    si_mic(c, p, 1);
    OK(L.nsent == 2 && L.sent[1].last);
    L.nsent = 0;
}

/* Another device is chosen while the key is down: swift hears nothing of a release while its audio is stopped. */
static void test_restart(si_client *c)
{
    static const uint8_t p[] = {0x48};
    int held;
    for (held = 0; held < 2; held++) {
        L.nsent = 0;
        si_press(c, 1);
        si_mic(c, p, 1);
        OK(L.nsent == 1);
        si_audio(c, 0);
        if (!held)
            si_press(c, 0);
        OK(c->transmit); /* so swift still takes it for down */
        si_audio(c, 1);
        OK(L.nsent == 2 && L.sent[1].last); /* what was being said is over */
        L.nsent = 0;
        not_until_pressed(c);
    }
    si_audio(c, 0); /* long: the library has ended it itself */
    si_press(c, 1); /* not taken */
    host_ms += 60000;
    si_audio(c, 1);
    OK(L.nsent == 0);
    not_until_pressed(c);
}

/* Voice goes away while the key is down, and comes back. */
static void test_outage(si_client *c)
{
    static const int gone[] = {OA_VOICE_OFFLINE, OA_VOICE_NONE, OA_VOICE_ELSEWHERE};
    static const uint8_t p[] = {0x48};
    int i, how;
    for (i = 0; i < 3; i++)
        for (how = 0; how < 4; how++) {
            L.nsent = 0;
            si_press(c, 1);
            si_mic(c, p, 1);
            OK(L.nsent == 1);
            L.nsent = 0; /* what comes from here on was said during the outage, or after it */
            if (how == 3) { /* back before swift's thread has seen it */
                oa_event e;
                memset(&e, 0, sizeof e);
                e.type = OA_EV_VOICE;
                e.code = gone[i];
                (void)sw_voice_event(&e);
            } else {
                state(gone[i], NULL);
                OK(!c->transmit);
            }
            if (how == 1)
                si_press(c, 0);
            if (how == 2) { /* and swift's audio is stopped as well when the user lets go */
                si_audio(c, 0);
                si_press(c, 0);
                si_audio(c, 1);
            }
            state(OA_VOICE_LISTEN_ONLY, NULL);
            state(OA_VOICE_READY, NULL);
            not_until_pressed(c);
        }
    /* pressed while the server does not know yet where the radios are */
    state(OA_VOICE_LISTEN_ONLY, NULL);
    L.nsent = 0;
    si_press(c, 1);
    si_mic(c, p, 1);
    OK(L.nsent == 0);
    state(OA_VOICE_READY, NULL);
    not_until_pressed(c);
    /* pressed while voice is away */
    state(OA_VOICE_OFFLINE, NULL);
    si_press(c, 1);
    si_mic(c, p, 1);
    state(OA_VOICE_READY, NULL);
    not_until_pressed(c);
    /* a supervisor's mute, over while the key is still down */
    si_press(c, 1);
    si_mic(c, p, 1);
    state(OA_VOICE_MUTED, NULL);
    si_mic(c, p, 1);
    L.nsent = 0;
    state(OA_VOICE_READY, NULL);
    not_until_pressed(c);
}

/* The user stops swift's audio: who speaks is still shown. */
static void test_audio_off(si_client *c)
{
    c->started = 0;
    frame(0, 122800, OA_FRAME_BEGIN, "EIN123");
    run();
    OK(c->r[0].in[0].n == 0 && strcmp(c->lamp[0], "EIN123") == 0);
    c->started = 1;
    frame(0, 122800, 0, "EIN123");
    run();
    OK(c->r[0].in[0].n == 2880 + SW_FRAME || c->r[0].in[0].n == 3840 + SW_FRAME || c->r[0].in[0].n == 4800 + SW_FRAME);
    frame(0, 122800, OA_FRAME_END, "-EIN123");
    run();
    si_card(c, 20 * SW_FRAME);
}

/* swift ends its voice client and makes another. */
static si_client *test_another_client(si_client *c)
{
    frame(0, 122800, OA_FRAME_BEGIN, "EIN123");
    pthread_mutex_lock(&L.lock);
    while (!(L.idle && L.n == 0))
        pthread_cond_wait(&L.changed, &L.lock);
    pthread_mutex_unlock(&L.lock);
    OK(si_jobs == 1);
    si_delete(c);
    OK(si_jobs == 0 && L.radios.n == 0 && tones() == 1);
    frame(0, 122800, 0, "EIN123"); /* nobody to give it to */
    run();
    c = si_new();
    OK(!si_connected(c));
    si_run();
    OK(si_connected(c) && c->signals_status == 1 && c->connected == 1 && c->effects_off == 1 && L.radios.n == 2 && tones() == 0);
    frame(0, 122800, 0, "EIN123");
    run();
    OK(c->r[0].in[0].n == 2880 + SW_FRAME && strcmp(c->lamp[0], "EIN123") == 0);
    return c;
}

static void test_bad_frames(si_client *c)
{
    int i;
    for (i = 0; i < 3; i++) {
        frame(0, 122800, 0, "EIN123");
        pthread_mutex_lock(&L.lock);
        if (L.n > 0 && i == 0)
            L.q[L.n - 1].format = OA_SOUND_OPUS;
        pthread_mutex_unlock(&L.lock);
        run();
    }
    frame(7, 122800, 0, "EIN123");
    run();
    (void)c;
}

/* The adapter's code fails: swift goes on without voice, and does not reach its own server. */
static void test_fault(si_client *c)
{
    static const uint8_t p[] = {0x48};
    si_effects(c, 1);
    si_effects(c, 0);
    made[1] = 0;
    c->khz[1] = 118600;
    si_tuned(c);
    si_card(c, 20 * SW_FRAME);
    frame(1, 118600, OA_FRAME_BEGIN, "BAW2");
    frame(1, 118600, 0, "BAW2");
    run();
    si_press(c, 1);
    fault_in_send = 1;
    si_mic(c, p, 1);
    fault_in_send = 0;
    OK(!enabled && !si_connected(c) && !si_alive(c));
    frame(0, 122800, 0, "EIN123");
    OK(tones() == 0);
    pthread_mutex_lock(&L.lock); /* the pump waits in the library: there such a wait ends by itself */
    L.stopped = 1;
    pthread_cond_broadcast(&L.changed);
    pthread_mutex_unlock(&L.lock);
    sw_voice_end(1); /* as sw_on_disabled does it */
    OK(tones() == 1);
    si_run();
    OK(tones() == 1);
    OK(L.stopped && c->connected == 0 && !si_connected(c) && strcmp(ui_line, "off") == 0);
    rest(c, 0); /* swift's effects stay off until it is started again: nothing of ours can wait for the right moment now */
    si_login(c);
    OK(c->own_connects == 0);
    L.nsent = 0;
    si_press(c, 0);
    si_press(c, 1);
    si_mic(c, p, 1);
    OK(L.nsent == 0 && c->own_sent == 0);
    OK(si_flag(1 << 14));
}

/* The same while a frame is on its way through swift. */
static int fault_on_the_way(void)
{
    si_client *c;
    si_install();
    sw_voice_start();
    c = si_new();
    si_run();
    state(OA_VOICE_READY, NULL);
    frame(0, 122800, OA_FRAME_BEGIN, "EIN123");
    run();
    OK(c->r[0].in[0].n == 2880 + SW_FRAME);
    si_fault_in_buffer = 1;
    frame(0, 122800, 0, "EIN123");
    run();
    si_fault_in_buffer = 0;
    OK(!enabled && c->r[0].in[0].n == 2880 + 2 * SW_FRAME); /* swift's own silence */
    OK(si_flag(1 << 14));
    sw_voice_end(1);
    si_run();
    OK(L.stopped && !si_connected(c) && c->connected == 0 && tones() == 1);
    si_delete(c);
    OK(si_strings == 0 && si_sets == 0 && si_jobs == 0);
    if (fails)
        printf("%s", log_);
    printf("swift voice, a fault: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

/* The library fails while it is asked for the next sound, or told the radios (then also in our lock). */
static int fault_in_library(int radios)
{
    si_client *c;
    int i;
    si_install();
    sw_voice_start();
    c = si_new();
    si_run();
    state(OA_VOICE_READY, NULL);
    frame(0, 122800, OA_FRAME_BEGIN, "EIN123");
    run();
    OK(enabled && si_connected(c));
    if (radios) {
        fault_in_radios = 1;
        c->khz[0] = 118600;
        si_tuned(c);
        OK(!enabled && c->r[0].hz == 118600000); /* swift's own radio is tuned all the same */
        si_tuned(c);                             /* and nobody waits for a lock */
        pthread_mutex_lock(&L.lock);
        L.stopped = 1;
        pthread_cond_broadcast(&L.changed);
        pthread_mutex_unlock(&L.lock);
    } else {
        fault_in_next = 1;
        frame(0, 122800, 0, "EIN123");
        for (i = 0; i < 2000 && enabled; i++)
            Sleep(1);
        OK(!enabled);
    }
    si_login(c);
    OK(c->own_connects == 0 && !si_connected(c) && !si_alive(c));
    sw_voice_end(1); /* comes back, and has ended the thread */
    OK(tones() == 1);
    si_run();
    OK(c->connected == 0);
    si_press(c, 1);
    si_delete(c);
    sw_voice_end(0);
    OK(si_strings == 0 && si_sets == 0 && si_jobs == 0);
    if (fails)
        printf("%s", log_);
    printf("swift voice, a fault in the library (%s): %d checks, %d failed\n", radios ? "radios" : "next", checks, fails);
    return fails != 0;
}

int main(int argc, char **argv)
{
    si_client *c;
    if (argc > 1)
        return strcmp(argv[1], "fault") == 0 ? fault_on_the_way() : fault_in_library(strcmp(argv[1], "radios") == 0);
    test_cushion();
    si_install();
    sw_voice_start();
    OK(L.started && L.cfg.mode == OA_VOICE_OPUS && L.cfg.receive == OA_RECEIVE_RENDERED && L.cfg.format == OA_SOUND_F32 &&
       strcmp(L.cfg.settings_file, "/there/voice.conf") == 0);
    L.started = 0;
    sw_voice_start();
    OK(!L.started); /* once */
    test_no_client_yet();
    c = si_new();
    test_codec();
    test_connected(c);
    test_received(c);
    test_stall(c);
    test_same_channel(c);
    test_retune(c);
    test_sent(c);
    test_own_test(c);
    test_muted(c);
    test_effects(c);
    test_restart(c);
    test_outage(c);
    test_lost_and_none(c);
    test_audio_off(c);
    c = test_another_client(c);
    test_bad_frames(c);
    test_fault(c);
    si_delete(c);
    sw_voice_end(0);
    OK(si_strings == 0 && si_sets == 0 && si_jobs == 0);
    if (fails)
        printf("%s", log_);
    printf("swift voice: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
