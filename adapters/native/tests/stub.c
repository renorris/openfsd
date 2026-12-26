/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A stand-in for the adapter library (adapter/adapter.h) in the tests of the
 * native part: it joins no network. A login with the password "test-password"
 * goes online, one peer appears, and every text message sent comes back.
 * Any other password is refused.
 * Voice, in mode OPUS: while a session is there, what is sent is received
 * again on the first radio given, from a talker "EIN123", as one stream; its
 * format is always Opus. The other modes only have a status. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/adapter.h"

#define CAP 256
#define VOICE_CAP 64

/* tools that check packages look for this text */
__attribute__((used)) static const char mark[] = "openfsd stand-in adapter library for tests: never publish this file";

struct oa {
    oa_config cfg;
    CRITICAL_SECTION lock;
    oa_event q[CAP];
    char text[CAP][256];
    size_t head, count;
    int state;
    uint64_t in, out;
    char callsign[16], returned[256];
    /* voice, under the lock too */
    int mode, inside, talking;
    uint32_t seq, sent, received, transmission;
    oa_radios radios;
    struct {
        uint8_t data[160];
        uint32_t len;
        int32_t flags;
    } f[VOICE_CAP];
    size_t fhead, fcount;
    uint8_t playing[160];
};

static void push(oa *k, const oa_event *ev, const char *text)
{
    EnterCriticalSection(&k->lock);
    if (k->count < CAP) {
        size_t i = (k->head + k->count++) % CAP;
        k->q[i] = *ev;
        (void)snprintf(k->text[i], sizeof k->text[i], "%s", text);
    }
    LeaveCriticalSection(&k->lock);
}

static void simple(oa *k, int type, int code, const char *text)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.session = 1;
    push(k, &ev, text);
}

static DWORD WINAPI waker(void *arg)
{
    oa *k = arg;
    k->cfg.wake(k->cfg.ud); /* from another thread, as the library does */
    return 0;
}

static void wake(oa *k)
{
    HANDLE t = CreateThread(NULL, 0, waker, k, 0, NULL);
    if (t != NULL)
        CloseHandle(t);
}

void (oa_config_init)(oa_config *cfg)
{
    cfg->size = cfg->abi = 0; /* the adapter's, as in the real library */
    cfg->p2p = OA_P2P_UNSET;
    cfg->hold_s = 60;
    cfg->log_level = OA_LOG_INFO;
}

oa *oa_new(const oa_config *cfg, char *err, size_t err_cap)
{
    oa *k;
    if (cfg->abi != OA_ABI || cfg->wake == NULL || cfg->join_link == NULL || strncmp(cfg->join_link, "openfsd://", 10) != 0) {
        (void)snprintf(err, err_cap, "The join link is not valid.");
        return NULL;
    }
    k = calloc(1, sizeof *k);
    if (k == NULL)
        return NULL;
    k->cfg = *cfg;
    InitializeCriticalSection(&k->lock);
    if (cfg->log != NULL)
        cfg->log(cfg->ud, OA_LOG_INFO, "stub library: joins no network");
    return k;
}

void oa_free(oa *k)
{
    oa_voice_stop(k);
    oa_disconnect(k);
}

int oa_connect(oa *k, const oa_login *l)
{
    oa_event ev;
    if (k->state != 0)
        return -1;
    simple(k, OA_EV_CONNECTING, 0, "");
    if (l->password == NULL || strcmp(l->password, "test-password") != 0) {
        simple(k, OA_EV_OFFLINE, OA_OFF_REFUSED, "The password is wrong.");
        wake(k);
        return 0;
    }
    k->state = 2;
    (void)snprintf(k->callsign, sizeof k->callsign, "%s", l->callsign);
    simple(k, OA_EV_ONLINE, 0, "");
    memset(&ev, 0, sizeof ev);
    ev.type = OA_EV_PEER_APPEAR;
    ev.peer.session = 2;
    ev.peer.kind = OA_PILOT;
    ev.pose.lat = 53.42;
    ev.pose.lon = -6.27;
    memcpy(ev.peer.callsign, "EIN123", 7);
    push(k, &ev, "");
    wake(k);
    return 0;
}

void oa_disconnect(oa *k)
{
    if (k->state == 0)
        return;
    k->state = 0;
    simple(k, OA_EV_OFFLINE, OA_OFF_REQUESTED, "");
    wake(k);
}

void oa_abandon(oa *k) { (void)k; }

int oa_next(oa *k, oa_event *out)
{
    int have;
    EnterCriticalSection(&k->lock);
    have = k->count > 0;
    if (have) {
        *out = k->q[k->head];
        out->size = (uint32_t)sizeof *out;
        memcpy(k->returned, k->text[k->head], sizeof k->returned);
        out->text = k->returned;
        out->msg.text = k->returned;
        if (out->msg.name == NULL)
            out->msg.name = "";
        k->head = (k->head + 1) % CAP;
        k->count--;
        k->in++;
    }
    LeaveCriticalSection(&k->lock);
    return have;
}

int oa_set_own(oa *k, const oa_own *own) { return k->state == 2 && own->size == sizeof *own ? 0 : -1; }
int oa_set_controller(oa *k, const oa_controller *c) { return k->state == 2 && c->size == sizeof *c ? 0 : -1; }

int oa_send(oa *k, const oa_msg *m)
{
    oa_event ev;
    if (k->state != 2)
        return -1;
    memset(&ev, 0, sizeof ev);
    ev.type = OA_EV_MESSAGE;
    ev.msg = *m;
    ev.msg.from = 2;
    k->out++;
    push(k, &ev, m->text != NULL ? m->text : "");
    wake(k);
    return 0;
}

int oa_pose_now(oa *k, uint64_t session, oa_pose *out)
{
    memset(out, 0, sizeof *out);
    out->lat = 53.42;
    out->lon = -6.27;
    return k->state == 2 && session == 2 ? 0 : -1;
}

size_t oa_peers(oa *k, oa_peer *out, size_t cap)
{
    (void)out;
    (void)cap;
    return k->state == 2 ? 1u : 0u;
}

int oa_find(oa *k, const char *callsign, oa_peer *out)
{
    memset(out, 0, sizeof *out);
    out->session = 2;
    return k->state == 2 && strcmp(callsign, "EIN123") == 0 ? 0 : -1;
}

void oa_get_status(oa *k, oa_status *out)
{
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    out->state = k->state;
    out->peers = k->state == 2;
    out->messages_in = k->in;
    out->messages_out = k->out;
    memcpy(out->callsign, k->callsign, sizeof out->callsign);
}

const char *oa_version(void) { return "openfsd-adapter stub"; }

/* ---- voice ------------------------------------------------------------- */

static int voice_state(const oa *k) { return k->mode == 0 ? OA_VOICE_STOPPED : k->state == 2 ? OA_VOICE_READY : OA_VOICE_OFFLINE; }

static void talk(oa *k, int type, int code, int radio)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.flags = type == OA_EV_TALK ? radio : (int32_t)(1u << radio);
    if (type == OA_EV_TALK) {
        ev.session = ev.peer.session = 2;
        ev.peer.kind = OA_PILOT;
        memcpy(ev.peer.callsign, "EIN123", 7);
        memcpy(ev.peer.label, "EIN123", 7);
        ev.msg.nfreq = 1;
        ev.msg.freq_khz[0] = k->radios.radio[0].freq_khz;
        ev.msg.op = (int32_t)k->transmission;
        ev.msg.code = 255;
    }
    push(k, &ev, "");
}

int oa_voice_start(oa *k, const oa_voice_config *c, char *err, size_t err_cap)
{
    if (k->mode != 0 || c->mode < OA_VOICE_OPUS || c->mode > OA_VOICE_PCM) {
        if (err != NULL)
            (void)snprintf(err, err_cap, k->mode != 0 ? "Voice has started already." : "The mode is not valid.");
        return -1;
    }
    EnterCriticalSection(&k->lock);
    k->mode = c->mode;
    k->fcount = 0;
    k->talking = 0;
    k->seq = k->sent = k->received = 0;
    LeaveCriticalSection(&k->lock);
    simple(k, OA_EV_VOICE, voice_state(k), "");
    wake(k);
    return 0;
}

void oa_voice_stop(oa *k)
{
    int inside;
    EnterCriticalSection(&k->lock);
    k->mode = 0;
    LeaveCriticalSection(&k->lock);
    do {
        EnterCriticalSection(&k->lock);
        inside = k->inside;
        LeaveCriticalSection(&k->lock);
        if (inside)
            Sleep(1);
    } while (inside);
}

int oa_set_radios(oa *k, const oa_radios *r)
{
    if (r->size != sizeof *r || r->n > OA_RADIOS)
        return -1;
    EnterCriticalSection(&k->lock);
    k->radios = *r;
    LeaveCriticalSection(&k->lock);
    return 0;
}

int oa_set_sites(oa *k, const oa_sites *s)
{
    (void)k;
    return s->size == sizeof *s && s->n <= OA_SITES ? 0 : -1;
}

void oa_ptt(oa *k, uint32_t radios, int on)
{
    (void)k;
    (void)radios;
    (void)on;
}

int oa_voice_send(oa *k, uint32_t radios, const void *opus, size_t len, int last)
{
    int begins = 0, ends = 0;
    size_t i;
    if (len > sizeof k->f[0].data || (len == 0 && !last))
        return -1;
    EnterCriticalSection(&k->lock);
    if (k->mode != OA_VOICE_OPUS || k->state != 2 || radios == 0 || k->radios.n == 0 || k->fcount == VOICE_CAP) {
        LeaveCriticalSection(&k->lock);
        return -1;
    }
    if (!k->talking && len > 0) {
        begins = k->talking = 1;
        k->transmission = k->transmission % 65535u + 1u;
    }
    if (k->talking) {
        i = (k->fhead + k->fcount++) % VOICE_CAP;
        if (len > 0)
            memcpy(k->f[i].data, opus, len);
        else
            k->f[i].data[0] = 0xf8; /* fullband, 20 ms, and nothing in it: a decoder conceals */
        k->f[i].len = len > 0 ? (uint32_t)len : 1u;
        k->f[i].flags = (begins ? OA_FRAME_BEGIN : 0) | (last ? OA_FRAME_END : 0);
        k->sent++;
        ends = last;
        if (last)
            k->talking = 0;
    }
    LeaveCriticalSection(&k->lock);
    if (begins) {
        talk(k, OA_EV_TRANSMIT, 1, k->radios.radio[0].index);
        talk(k, OA_EV_TALK, 1, k->radios.radio[0].index);
    }
    if (ends) {
        talk(k, OA_EV_TRANSMIT, 0, k->radios.radio[0].index);
        talk(k, OA_EV_TALK, 0, k->radios.radio[0].index);
    }
    if (begins || ends)
        wake(k);
    return 0;
}

int oa_voice_next(oa *k, oa_voice_frame *out, int timeout_ms)
{
    int r = 0;
    EnterCriticalSection(&k->lock);
    k->inside++;
    for (;;) {
        if (k->mode != OA_VOICE_OPUS) {
            r = -1;
            break;
        }
        if (k->fcount > 0) {
            uint32_t size = out->size;
            memset(out, 0, sizeof *out);
            out->size = size;
            memcpy(k->playing, k->f[k->fhead].data, sizeof k->playing);
            out->data = k->playing;
            out->len = k->f[k->fhead].len;
            out->flags = k->f[k->fhead].flags;
            out->format = OA_SOUND_OPUS;
            out->seq = ++k->seq;
            out->nheard = out->ntalkers = 1;
            out->heard[0].index = k->radios.radio[0].index;
            out->heard[0].freq_khz = k->radios.radio[0].freq_khz;
            out->heard[0].ratio = out->talker[0].ratio = 1.0f;
            out->heard[0].quality = out->talker[0].quality = 255;
            out->talker[0].session = 2;
            memcpy(out->talker[0].callsign, "EIN123", 7);
            out->talker[0].transmission = k->transmission;
            out->talker[0].flags = out->flags & (OA_FRAME_BEGIN | OA_FRAME_END);
            k->fhead = (k->fhead + 1) % VOICE_CAP;
            k->fcount--;
            k->received++;
            r = 1;
            break;
        }
        if (timeout_ms-- <= 0)
            break;
        LeaveCriticalSection(&k->lock);
        Sleep(1);
        EnterCriticalSection(&k->lock);
    }
    k->inside--;
    LeaveCriticalSection(&k->lock);
    return r;
}

void oa_voice_put_pcm(oa *k, const float *pcm, size_t n)
{
    (void)k;
    (void)pcm;
    (void)n;
}

void oa_voice_get_pcm(oa *k, float *headset, float *speaker, size_t n)
{
    (void)k;
    memset(headset, 0, n * sizeof *headset);
    if (speaker != NULL)
        memset(speaker, 0, n * sizeof *speaker);
}

void oa_voice_settings_init(oa_voice_settings *s)
{
    uint32_t size = s->size;
    memset(s, 0, sizeof *s);
    s->size = size;
    s->mic_volume = s->headset_volume = s->speaker_volume = 1.0f;
    s->auto_gain = s->effects = s->hf_squelch = 1;
}

int oa_voice_set(oa *k, const oa_voice_settings *s)
{
    (void)k;
    return s->size == sizeof *s ? 0 : -1;
}

void oa_voice_focus(oa *k, int in_front)
{
    (void)k;
    (void)in_front;
}

size_t oa_voice_devices(oa *k, oa_audio_device *out, size_t cap)
{
    (void)k;
    (void)out;
    (void)cap;
    return 0;
}

void oa_voice_learn(oa *k, int on)
{
    if (on) {
        simple(k, OA_EV_VOICE_KEY, 0, ""); /* nobody presses one */
        wake(k);
    }
}

int oa_voice_loop(oa *k, int loop, const oa_recording *r)
{
    (void)k;
    return loop >= 0 && loop < OA_LOOPS && (r == NULL || (r->size == sizeof *r && r->npackets > 0)) ? 0 : -1;
}

void oa_get_voice_status(oa *k, oa_voice_status *out)
{
    uint32_t i;
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    EnterCriticalSection(&k->lock);
    out->state = voice_state(k);
    out->offered = k->state == 2 ? 1 : -1;
    out->frames_in = k->received;
    out->frames_out = k->sent;
    for (i = 0; i < k->radios.n; i++)
        if (k->radios.radio[i].index >= 0 && k->radios.radio[i].index < OA_RADIOS)
            out->radio[k->radios.radio[i].index].freq_khz = k->radios.radio[i].freq_khz;
    LeaveCriticalSection(&k->lock);
}

#include "../../../tests/adapter/fake_sweatbox.h"
