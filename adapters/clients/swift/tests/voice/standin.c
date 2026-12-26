/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "standin.h"
#include "sw_targets.h"

#include <windows.h>

int si_strings, si_sets, si_jobs;
int si_codec[32][2], si_ncodec, si_rate;
extern sw_fns sw_real;

/* ---- its exports, by name ------------------------------------------------ */

#define SI(id) static __typeof__(*((sw_fns *)0)->id) si_##id
SI(q_str_utf8); SI(q_str_dtor); SI(q_invoke); SI(u_khz); SI(freq_value); SI(ac_com1); SI(ac_com2); SI(com_active);
SI(q_children); SI(q_obj_name); SI(w_set_visible); SI(v_login); SI(v_connect); SI(v_connected); SI(v_alive); SI(v_mic); SI(v_ptt); SI(v_effects); SI(v_own); SI(v_radios); SI(v_names);
SI(v_gone); SI(v_heard); SI(v_status); SI(v_set_ptt); SI(v_audio); SI(v_block); SI(v_rx_on); SI(v_tx_on); SI(v_loopback); SI(v_started);
SI(v_add); SI(v_buffered); SI(v_rate); SI(v_codec); SI(v_flag); SI(set_ctor); SI(set_dtor);

static struct { const char *symbol; oan_fn real, now; } exports[] = {
#define E(symbol, id) {symbol, (oan_fn)si_##id, (oan_fn)si_##id}
    E("?fromUtf8@QString@@SA?AV1@PEBD_J@Z", q_str_utf8),
    E("??1QString@@QEAA@XZ", q_str_dtor),
    E("?invokeMethodImpl@QMetaObject@@CA_NPEAVQObject@@PEAVQSlotObjectBase@QtPrivate@@W4ConnectionType@Qt@@PEAX@Z", q_invoke),
    E("?kHz@CFrequencyUnit@physical_quantities@misc@swift@@SA?AV1234@XZ", u_khz),
    E("?value@?$CPhysicalQuantity@VCFrequencyUnit@physical_quantities@misc@swift@@VCFrequency@234@@physical_quantities@misc@swift@@QEBANVCFrequencyUnit@234@@Z", freq_value),
    E("?getCom1System@CSimulatedAircraft@simulation@misc@swift@@QEBAAEBVCComSystem@aviation@34@XZ", ac_com1),
    E("?getCom2System@CSimulatedAircraft@simulation@misc@swift@@QEBAAEBVCComSystem@aviation@34@XZ", ac_com2),
    E("?getFrequencyActive@?$CModulator@VCComSystem@aviation@misc@swift@@@aviation@misc@swift@@QEBA?AVCFrequency@physical_quantities@34@XZ", com_active),
    E("?children@QObject@@QEBAAEBV?$QList@PEAVQObject@@@@XZ", q_children),
    E("?objectName@QObject@@QEBA?AVQString@@XZ", q_obj_name),
    E("?setVisible@QWidget@@UEAAX_N@Z", w_set_visible),
    E("?connectAudioWithNetworkCredentials@CContextAudioBase@context@core@swift@@QEAA_NXZ", v_login),
    E("?connectTo@CAfvClient@clients@afv@core@swift@@QEAAXAEBVQString@@000@Z", v_connect),
    E("?isConnected@CAfvClient@clients@afv@core@swift@@QEBA_NXZ", v_connected),
    E("?isVoiceServerAlive@CAfvClient@clients@afv@core@swift@@AEBA_NXZ", v_alive),
    E("?opusDataAvailable@CAfvClient@clients@afv@core@swift@@AEAAXAEBUOpusDataAvailableArgs@audio@345@@Z", v_mic),
    E("?ptt@CAfvClient@clients@afv@core@swift@@QEAAX_NAEBVCIdentifier@misc@5@@Z", v_ptt),
    E("?setBypassEffects@CAfvClient@clients@afv@core@swift@@QEAAX_N@Z", v_effects),
    E("?updateFromOwnAircraft@CAfvClient@clients@afv@core@swift@@QEAAXAEBVCSimulatedAircraft@simulation@misc@5@_N@Z", v_own),
    E("?updateTransceivers@CAfvClient@clients@afv@core@swift@@AEAAX_N@Z", v_radios),
    E("?receivedCallsignsChanged@CAfvClient@clients@afv@core@swift@@QEAAXAEBVCCallsignSet@aviation@misc@5@0@Z", v_names),
    E("??1CAfvClient@clients@afv@core@swift@@UEAA@XZ", v_gone),
    E("?audioOutDataAvailable@CAfvClient@clients@afv@core@swift@@AEAAXAEBUAudioRxOnTransceiversDto@345@@Z", v_heard),
    E("?connectionStatusChanged@CAfvClient@clients@afv@core@swift@@QEAAXW4ConnectionStatus@12345@@Z", v_status),
    E("?toggleTransmissionCapability@CAfvClient@clients@afv@core@swift@@AEAAX_N@Z", v_block),
    E("?isEnabledTransceiver@CAfvClient@clients@afv@core@swift@@QEBA_NG@Z", v_rx_on),
    E("?isTransmittingTransceiver@CAfvClient@clients@afv@core@swift@@QEBA_NG@Z", v_tx_on),
    E("?isLoopback@CAfvClient@clients@afv@core@swift@@QEBA_NXZ", v_loopback),
    E("?setPtt@CAfvClient@clients@afv@core@swift@@QEAAX_N@Z", v_set_ptt),
    E("?startedAudio@CAfvClient@clients@afv@core@swift@@QEAAXAEBVCAudioDeviceInfo@audio@misc@5@0@Z", v_audio),
    E("?isStarted@CAfvClient@clients@afv@core@swift@@QEBA_NXZ", v_started),
    E("?addSamples@CBufferedWaveProvider@sample_provider@sound@swift@@QEAAXAEBV?$QList@M@@@Z", v_add),
    E("?getBufferedBytes@CBufferedWaveProvider@sample_provider@sound@swift@@QEBAHXZ", v_buffered),
    E("?setBitRate@COpusEncoder@codecs@sound@swift@@QEAAXH@Z", v_rate),
    E("opus_encoder_ctl", v_codec),
    E("?isNotificationFlagSet@CSettings@audio@misc@swift@@QEBA_NW4NotificationFlag@CNotificationSounds@234@@Z", v_flag),
    E("??0CCallsignSet@aviation@misc@swift@@QEAA@AEBV?$QList@VQString@@@@W4TypeHint@CCallsign@123@@Z", set_ctor),
    E("??1CCallsignSet@aviation@misc@swift@@QEAA@XZ", set_dtor),
#undef E
};

static oan_fn *slot_of(oan_fn real)
{
    size_t i;
    for (i = 0; i < sizeof exports / sizeof exports[0]; i++)
        if (exports[i].real == real)
            return &exports[i].now;
    abort();
}
/* a call inside swift: it goes to the hook when there is one */
#define CALL(id) ((__typeof__(((sw_fns *)0)->id))*slot_of((oan_fn)si_##id))

static oan_fn resolve(const char *symbol, oan_fn hook)
{
    size_t i;
    for (i = 0; i < sizeof exports / sizeof exports[0]; i++)
        if (strcmp(exports[i].symbol, symbol) == 0) {
            exports[i].now = hook != NULL ? hook : exports[i].real;
            return exports[i].real;
        }
    return NULL;
}

/* the hooks of sw_voice.c; those of the other files are not in this program */
#define VOICE_HOOKS(H) H(v_audio) H(v_login) H(v_connect) H(v_connected) H(v_alive) H(v_mic) H(v_ptt) H(v_effects) H(v_own) H(v_radios) \
    H(v_names) H(v_gone) H(v_add) H(v_rate) H(v_flag)
#define DECLARE(id) SW_DETOUR(id);
VOICE_HOOKS(DECLARE)
SW_REFUSAL(v_login);
SW_REFUSAL(v_connect);

static oan_fn hook_of(const char *id)
{
#define ONE(name) if (strcmp(id, #name) == 0) return (oan_fn)hk_##name;
    VOICE_HOOKS(ONE)
    return NULL;
}

static void make_window(void);

void si_install(void)
{
    int hooks = 0;
    make_window();
#define TAKE(kind, id, module, symbol) \
    { oan_fn h = hook_of(#id), f = resolve(symbol, h); hooks += h != NULL && f != NULL; memcpy(&sw.id, &f, sizeof f); }
    SW_TARGETS(TAKE)
    if (hooks != 15) {
        printf("%d hooks placed, not 15\n", hooks);
        exit(1);
    }
    sw.v_login = rf_v_login; /* no way to the originals: nothing may ask for them */
    sw.v_connect = rf_v_connect;
}

void si_refuse(void)
{
    *slot_of((oan_fn)si_v_login) = (oan_fn)rf_v_login;
    *slot_of((oan_fn)si_v_connect) = (oan_fn)rf_v_connect;
}

/* ---- values -------------------------------------------------------------- */

static sw_str *si_q_str_utf8(sw_str *ret, const char *s, int64_t n)
{
    int64_t i;
    if (n < 0)
        n = (int64_t)strlen(s);
    ret->d = ret->p = malloc((size_t)(n + 1) * 2);
    for (i = 0; i < n; i++)
        ret->p[i] = (uint8_t)s[i];
    ret->n = n;
    si_strings++;
    return ret;
}
static void si_q_str_dtor(sw_str *s) { free(s->d); si_strings--; }

static void *si_set_ctor(sw_callsigns *set, const sw_strs *names, int hint)
{
    char *all = calloc(1, 80);
    int64_t i, k;
    size_t n = 0;
    (void)hint;
    for (i = 0; i < names->n; i++) {
        if (n > 0)
            all[n++] = ',';
        for (k = 0; k < names->p[i].n && n < 78; k++)
            all[n++] = (char)names->p[i].p[k];
    }
    set->p = all;
    si_sets++;
    return set;
}
static void si_set_dtor(sw_callsigns *set) { free(set->p); si_sets--; }

/* the own aircraft here: a pointer to the two frequencies */
static const void *si_ac_com1(const sw_aircraft *a) { return (const double *)a->p; }
static const void *si_ac_com2(const sw_aircraft *a) { return (const double *)a->p + 1; }
static sw_num *si_com_active(const void *com, sw_num *ret) { ret->d = *(const double *)com; return ret; }
static sw_unit *si_u_khz(sw_unit *u) { u->q[0] = 7; return u; }
static double si_freq_value(const void *f, sw_unit *u) { return u->q[0] == 7 ? ((const sw_num *)f)->d : 0; }

/* ---- its widgets --------------------------------------------------------- */

typedef struct si_widget {
    const char *name;
    int visible;
    sw_ptrs children;            /* QList<QObject *> */
    void *child[4];
} si_widget;
#define W(n) {.name = n, .visible = 1}
/* the names of the switches are made from two parts, in the way of swift's */
static si_widget tones_a[] = {W("cb_SetupXClicked"), W("cb_SetupAudioPTTClickDown"), W("cb_SetupXBlocked")};
static si_widget tones_b[] = {W("cb_SetupXClicked"), W("cb_SetupAudioPTTClickDown"), W("cb_SetupXBlocked")};
static si_widget scroll[] = {W("sa_AudioComponentInner"), W("sa_AudioComponentInner")};
static si_widget pages[] = {W("comp_AudioNotification"), W("comp_AudioNotificaton"), W("comp_Other")};
static si_widget window = W("SwiftGuiStd");
#undef W
void *si_window = &window;

static void put_into(si_widget *in, si_widget *w)
{
    in->child[in->children.n++] = w;
    in->children.p = in->child;
}
static void make_window(void)
{
    int i;
    for (i = 0; i < 3; i++) {
        put_into(&scroll[0], &tones_a[i]);
        put_into(&scroll[1], &tones_b[i]);
    }
    put_into(&window, &pages[2]);
    put_into(&window, &pages[0]);
    put_into(&window, &pages[1]);
    put_into(&pages[0], &scroll[0]);
    put_into(&pages[1], &scroll[1]);
}
static const sw_ptrs *si_q_children(const void *o) { return &((const si_widget *)o)->children; }
static sw_str *si_q_obj_name(const void *o, sw_str *ret) { return si_q_str_utf8(ret, ((const si_widget *)o)->name, -1); }
static void si_w_set_visible(void *w, int on) { ((si_widget *)w)->visible = on; }
int si_shown(const char *page, const char *name)
{
    int i, k;
    for (i = 0; i < 2; i++)
        for (k = 0; k < 3; k++) {
            const si_widget *w = scroll[i].child[k];
            if (strcmp(pages[i].name, page) == 0 && strcmp(w->name, name) == 0)
                return w->visible;
        }
    return -1;
}

/* ---- its event loop ------------------------------------------------------ */

static struct { void *to; sw_slot *slot; } queue[4096];
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

static sw_bool si_q_invoke(void *object, sw_slot *slot, int type, void *ret)
{
    (void)ret;
    if (type != SW_QT_QUEUED || object == NULL)
        abort();
    pthread_mutex_lock(&queue_lock);
    if (si_jobs == 4096)
        abort();
    queue[si_jobs].to = object;
    queue[si_jobs++].slot = slot;
    pthread_mutex_unlock(&queue_lock);
    return 1;
}

static int next_job(void **to, sw_slot **slot)
{
    int have;
    pthread_mutex_lock(&queue_lock);
    have = si_jobs > 0;
    if (have) {
        *to = queue[0].to;
        *slot = queue[0].slot;
        memmove(&queue[0], &queue[1], (size_t)--si_jobs * sizeof queue[0]);
    }
    pthread_mutex_unlock(&queue_lock);
    return have;
}

void si_run(void)
{
    void *to;
    sw_slot *slot;
    while (next_job(&to, &slot)) {
        slot->impl(1, slot, to, NULL, NULL);
        slot->impl(0, slot, NULL, NULL, NULL);
    }
}

/* ---- the voice client ---------------------------------------------------- */

si_client *si_new(void)
{
    si_client *c = calloc(1, sizeof *c);
    int i;
    static struct { void *opus; } encoder;
    encoder.opus = &encoder;
    CALL(v_rate)(&encoder, 16 * 1024);
    c->khz[0] = 122800;
    c->khz[1] = 122800;
    c->rx[0] = c->rx[1] = c->tx[0] = 1;
    for (i = 0; i < 2; i++)
        c->r[i].out = calloc(SI_OUT, sizeof(float));
    c->started = 1;
    si_tuned(c);
    si_effects(c, 0);
    return c;
}

/* What is posted to an object that goes is dropped with it. */
void si_delete(si_client *c)
{
    int i, k, n = 0;
    CALL(v_gone)(c);
    pthread_mutex_lock(&queue_lock);
    for (i = 0; i < si_jobs; i++)
        if (queue[i].to == c)
            queue[i].slot->impl(0, queue[i].slot, NULL, NULL, NULL);
        else
            queue[n++] = queue[i];
    si_jobs = n;
    pthread_mutex_unlock(&queue_lock);
    for (i = 0; i < 2; i++) {
        free(c->r[i].out);
        for (k = 0; k < 4; k++)
            free(c->r[i].in[k].buf);
    }
    free(c);
}
static void si_v_gone(void *vc) { (void)vc; }

static void si_v_connect(void *vc, const sw_str *a, const sw_str *b, const sw_str *c, const sw_str *d)
{
    (void)a; (void)b; (void)c; (void)d;
    ((si_client *)vc)->own_connects++;
}
static sw_bool si_v_login(void *audio)
{
    ((si_client *)audio)->own_connects++;
    return 1;
}
void si_login(si_client *c)
{
    sw_str s;
    (void)CALL(v_login)(c);
    CALL(v_connect)(c, si_q_str_utf8(&s, "1", 1), &s, &s, &s);
    si_q_str_dtor(&s);
}
static sw_bool si_v_connected(const void *vc) { (void)vc; return 0; } /* its own connection: never */
static sw_bool si_v_alive(const void *vc) { (void)vc; return 0; }
int si_connected(const si_client *c) { return CALL(v_connected)(c); }
int si_alive(const si_client *c) { return CALL(v_alive)(c); }
static void si_v_status(void *vc, int connected)
{
    ((si_client *)vc)->signals_status++;
    ((si_client *)vc)->connected = connected;
}
static sw_bool si_v_loopback(const void *vc) { return (sw_bool)((const si_client *)vc)->loopback; }
static sw_bool si_v_started(const void *vc) { return (sw_bool)((const si_client *)vc)->started; }
static sw_bool si_v_rx_on(const void *vc, uint16_t i) { return (sw_bool)((const si_client *)vc)->rx[i]; }
static sw_bool si_v_tx_on(const void *vc, uint16_t i) { return (sw_bool)((const si_client *)vc)->tx[i]; }
static void si_v_effects(void *vc, sw_bool off) { ((si_client *)vc)->effects_off = off; }
void si_effects(si_client *c, int off) { CALL(v_effects)(c, (sw_bool)off); }

static void clear_input(si_input *in) { in->in_use = in->n = in->last = 0; in->name[0] = '\0'; }

void si_forget(si_client *c)
{
    int k;
    for (k = 0; k < 8; k++)
        clear_input(&c->r[k / 4].in[k % 4]);
}

/* The receiver of a radio gets its frequency in whole kHz; another one than before clears it. */
static void si_v_own(void *vc, const sw_aircraft *a, sw_bool signals)
{
    si_client *c = vc;
    const double *khz = a->p;
    int i, k;
    (void)signals;
    for (i = 0; i < 2; i++) {
        uint32_t hz = c->rx[i] ? (uint32_t)(khz[i] + 0.5) * 1000u : 0;
        if (c->r[i].hz != hz)
            for (k = 0; k < 4; k++)
                clear_input(&c->r[i].in[k]);
        c->r[i].hz = hz;
    }
}
void si_tuned(si_client *c)
{
    sw_aircraft a;
    memset(&a, 0, sizeof a);
    a.p = c->khz;
    CALL(v_own)(c, &a, 0);
}
static void si_v_radios(void *vc, sw_bool frequencies) { (void)vc; (void)frequencies; }

/* The key: the radios that transmit are silent meanwhile. */
static void set_ptt(si_client *c, sw_bool down)
{
    int i, k;
    if (!c->started || (down && c->blocked) || c->transmit == down)
        return;
    c->transmit = down;
    for (i = 0; i < 2; i++) {
        c->r[i].mute = down && c->tx[i];
        for (k = 0; k < 4 && c->r[i].mute; k++)
            clear_input(&c->r[i].in[k]);
    }
    CALL(v_ptt)(c, down, NULL);
}
static void si_v_ptt(void *vc, sw_bool down, const void *who) { (void)vc; (void)down; (void)who; }
static void si_v_set_ptt(void *vc, sw_bool down) { set_ptt(vc, down); }
void si_press(si_client *c, int down) { set_ptt(c, (sw_bool)down); }
/* Its audio stops, for another device, and starts again. It takes no notice of the key meanwhile. */
void si_audio(si_client *c, int on)
{
    c->started = on;
    if (on)
        CALL(v_audio)(c, NULL, NULL);
}
static void si_v_audio(void *vc, const void *in, const void *out) { (void)vc; (void)in; (void)out; }
static void si_v_block(void *vc, sw_bool no)
{
    si_client *c = vc;
    if (c->blocked == no)
        return;
    c->blocked = no;
    if (no)
        set_ptt(c, 0);
}

/* Without a server nothing is sent; its own test of the microphone comes back into both radios. */
static void si_v_mic(void *vc, const sw_spoken *s)
{
    si_client *c = vc;
    if (c->loopback && c->transmit) {
        sw_heard h;
        sw_heard_on on[2];
        memset(&h, 0, sizeof h);
        strcpy(h.from.u.text, "loopback");
        h.from.n = 8;
        h.from.cap = 15;
        h.opus.first = s->opus.p;
        h.opus.last = h.opus.end = s->opus.p + s->opus.n;
        on[0].radio = 0; on[0].hz = c->r[0].hz; on[0].ratio = 1;
        on[1].radio = 1; on[1].hz = c->r[1].hz; on[1].ratio = 1;
        h.on.first = on;
        h.on.last = h.on.end = on + 2;
        CALL(v_heard)(c, &h);
        return;
    }
    if (CALL(v_connected)(c))
        c->own_sent++;
}
void si_mic(si_client *c, const void *packet, int n)
{
    sw_spoken s;
    if (!c->started)
        return;
    s.seq = c->mic_seq++;
    s.opus.d = NULL;
    s.opus.p = (char *)(uintptr_t)packet;
    s.opus.n = n;
    CALL(v_mic)(c, &s);
}

static void si_v_add(void *buffer, const sw_floats *v)
{
    si_input *in = buffer;
    if (in->n + (int)v->n > in->cap) {
        in->cap = in->n + (int)v->n + 48000;
        in->buf = realloc(in->buf, (size_t)in->cap * sizeof(float));
    }
    memcpy(in->buf + in->n, v->p, (size_t)v->n * sizeof(float));
    in->n += (int)v->n;
}
int si_fault_in_buffer;
static int si_v_buffered(const void *buffer)
{
    if (si_fault_in_buffer)
        host_fault();
    return ((const si_input *)buffer)->n;
}

/* A frame: for each radio in it that has this frequency and is not silent, the first one alone gets the sound. A new
 * station gets a free input and 120 ms of silence first. The settings are asked for two tones with each frame. */
static void si_v_heard(void *vc, const sw_heard *h)
{
    si_client *c = vc;
    const sw_heard_on *on;
    const uint8_t *p = h->opus.first;
    size_t len = (size_t)((const uint8_t *)h->opus.last - p);
    float pcm[SW_FRAME];
    char name[40];
    int k, i, played = 0, test = strcmp(h->from.u.text, "loopback") == 0;
    if (!test && (len != 3 || p[0] != 0xf8 || p[1] != 0xff || p[2] != 0xfe))
        c->other_packets++;
    if (len > 0 && (p[0] & 3) != 0)
        c->too_long++;
    for (i = 0; i < SW_FRAME; i++)
        pcm[i] = test ? 0.25f : 0.0f;
    (void)snprintf(name, sizeof name, "%.*s", (int)h->from.n, h->from.u.text);
    for (on = h->on.first; on != h->on.last; on++) {
        si_receiver *r = &c->r[on->radio];
        si_input *in = NULL;
        sw_floats v;
        if (r->mute || r->hz != on->hz || played)
            continue;
        played = 1;
        for (k = 0; k < 4 && in == NULL; k++)
            if (strcmp(r->in[k].name, name) == 0)
                in = &r->in[k];
        for (k = 0; k < 4 && in == NULL; k++)
            if (!r->in[k].in_use) {
                static const float none[5760];
                in = &r->in[k];
                strcpy(in->name, name);
                in->in_use = 1;
                v.d = NULL; v.p = none; v.n = 5760;
                CALL(v_add)(in, &v);
            }
        if (in != NULL) {
            v.d = NULL; v.p = pcm; v.n = SW_FRAME;
            CALL(v_add)(in, &v);
            in->last = h->last;
        }
        c->tones += CALL(v_flag)(NULL, 1 << 14) + CALL(v_flag)(NULL, 1 << 15);
    }
}

static sw_bool si_v_flag(const void *settings, int flag) { (void)settings; return (sw_bool)(flag != 0); }
int si_flag(int flag) { return CALL(v_flag)(NULL, flag); }

static void si_v_names(void *vc, const sw_callsigns *one, const sw_callsigns *two)
{
    si_client *c = vc;
    c->signals_names++;
    (void)snprintf(c->lamp[0], sizeof c->lamp[0], "%s", (const char *)one->p);
    (void)snprintf(c->lamp[1], sizeof c->lamp[1], "%s", (const char *)two->p);
}

/* Each radio mixes its inputs. When another number of them is in use than before, the callsigns are told. An input whose
 * last frame has been played is free again. Its effects change the sound unless they are off. */
void si_card(si_client *c, int samples)
{
    int i, k, n;
    for (i = 0; i < 2; i++) {
        si_receiver *r = &c->r[i];
        int used = 0;
        for (k = 0; k < 4; k++)
            used += r->in[k].in_use;
        if (used != r->in_use_before) {
            sw_str s[4];
            sw_strs list = {NULL, s, 0};
            sw_callsigns set[2];
            for (k = 0; k < 4; k++)
                if (r->in[k].name[0] != '\0')
                    (void)si_q_str_utf8(&s[list.n++], r->in[k].name, -1);
            si_set_ctor(&set[i], &list, 0);
            for (k = 0; k < (int)list.n; k++)
                si_q_str_dtor(&s[k]);
            list.n = 0;
            si_set_ctor(&set[1 - i], &list, 0);
            CALL(v_names)(c, &set[0], &set[1]);
            si_set_dtor(&set[0]);
            si_set_dtor(&set[1]);
            r->in_use_before = used;
        }
        if (r->nout + samples > SI_OUT)
            r->nout = 0;
        memset(r->out + r->nout, 0, (size_t)samples * sizeof(float));
        for (k = 0; k < 4; k++) {
            si_input *in = &r->in[k];
            int take = in->n < samples ? in->n : samples;
            for (n = 0; n < take; n++)
                r->out[r->nout + n] += c->effects_off ? in->buf[n] : in->buf[n] * 0.5f + 0.01f;
            if (take > 0)
                memmove(in->buf, in->buf + take, (size_t)(in->n - take) * sizeof(float));
            in->n -= take;
            if (in->in_use && in->last && in->n == 0)
                clear_input(in);
        }
        r->nout += samples;
    }
}

/* ---- its codec ----------------------------------------------------------- */

static void si_v_rate(void *encoder, int bits) { (void)encoder; si_rate = bits; }
static int si_v_codec(void *opus, int request, ...)
{
    va_list ap;
    (void)opus;
    va_start(ap, request);
    si_codec[si_ncodec][0] = request;
    si_codec[si_ncodec][1] = va_arg(ap, int);
    si_ncodec = (si_ncodec + 1) % 32;
    va_end(ap);
    return 0;
}
