/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See conf.h. */
#include "conf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"

enum { TOKS = 2048 };

/* Settings that say something about this computer or the user's taste. The account, name, server, home airport and
 * server list are not among them: their values are skipped, never copied or decoded. */
static const char *const KEEP[] = {
    "InputDevice", "SpeakerDevice", "HeadsetDevice", "NotificationAudioDevice", "SplitAudioChannels", "Com1Volume",
    "Com2Volume", "Com1OnHeadset", "Com2OnHeadset", "MicrophoneVolume", "AudioEffectsDisabled", "HFSquelchEnabled",
    "AutoModeC", "AlertPrivateMessage", "AlertRadioMessage", "AlertDirectRadioMessage", "AlertSelcal", "AlertDisconnect",
    "AlertNetworkBroadcast", "XplaneNetworkAddress", "XplanePluginPort", "XplaneUdpPort", "VisualMachines",
    "KeepWindowVisible", "AircraftRadioStackControlsVolume", "RecentConnection", "WindowConfig",
};
/* A value as it was written, its own quotes and escapes included. */
static void copy_value(buf *out, const json_tok *t, int k)
{
    int i, at = k + 1;
    if (t[k].kind == JSON_ARRAY || t[k].kind == JSON_OBJECT) {
        buf_putc(out, t[k].kind == JSON_ARRAY ? '[' : '{');
        for (i = 0; at < t[k].end; i++) {
            if (i > 0)
                buf_putc(out, ',');
            if (t[k].kind == JSON_OBJECT) {
                copy_value(out, t, at++);
                buf_putc(out, ':');
            }
            copy_value(out, t, at);
            at = t[at].end;
        }
        buf_putc(out, t[k].kind == JSON_ARRAY ? ']' : '}');
        return;
    }
    if (t[k].kind == JSON_STRING)
        buf_putc(out, '"');
    buf_put_slice(out, t[k].raw);
    if (t[k].kind == JSON_STRING)
        buf_putc(out, '"');
}
static int is_object(const char *p, size_t n, json_tok *t) { return json_parse(slice_make(p, n), t, TOKS) > 0 && t[0].kind == JSON_OBJECT; }

static void make(const char *in, json_tok *t, uint32_t cid, const char *name, buf *out)
{
    char id[16];
    size_t i;
    (void)snprintf(id, sizeof id, "%u", (unsigned)cid);
    buf_puts(out, "{\"VatsimId\":");
    json_put_string(out, id);
    buf_puts(out, ",\"Name\":");
    json_put_string(out, name);
    /* No server and no password: nothing of ours looks at them, and the ways to use them are gates (life.c). */
    buf_puts(out, ",\"MicrophoneCalibrated\":true,\"SilenceModelInstall\":true");
    if (in == NULL) /* the client's own defaults for a first start are only used without a file */
        buf_puts(out, ",\"WindowConfig\":{\"X\":100,\"Y\":100,\"Width\":840,\"Height\":250,\"Maximized\":false}");
    for (i = 0; in != NULL && i < sizeof KEEP / sizeof KEEP[0]; i++) {
        int k = json_get(t, 0, KEEP[i]);
        if (k < 0)
            continue;
        buf_puts(out, ",\"");
        buf_puts(out, KEEP[i]);
        buf_puts(out, "\":");
        copy_value(out, t, k);
    }
    buf_puts(out, "}\n");
}
int conf_make(const char *in, size_t n, uint32_t cid, const char *name, buf *out)
{
    json_tok *t = malloc(TOKS * sizeof *t);
    int taken = 0;
    if (in != NULL && n >= 3 && memcmp(in, "\xef\xbb\xbf", 3) == 0) { /* the client reads past this mark too */
        in += 3;
        n -= 3;
    }
    if (t != NULL && in != NULL && n <= CONF_MAX && is_object(in, n, t)) {
        make(in, t, cid, name, out);
        taken = !out->err && is_object(out->p, out->len, t); /* else the client would ask its first-run questions */
        if (!taken)
            out->len = 0;
    }
    if (!taken && !out->err)
        make(NULL, NULL, cid, name, out);
    free(t);
    return taken;
}
