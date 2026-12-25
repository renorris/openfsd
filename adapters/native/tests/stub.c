/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A stand-in for the adapter library (adapter/adapter.h) in the tests of the
 * native part: it joins no network. A login with the password "test-password"
 * goes online, one peer appears, and every text message sent comes back.
 * Any other password is refused. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/adapter.h"

#define CAP 256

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

void oa_free(oa *k) { oa_disconnect(k); }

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

#include "../../../tests/adapter/fake_sweatbox.h"
