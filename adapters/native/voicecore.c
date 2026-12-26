/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voicecore.h"

#include <stdio.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"

#define NOTICE_MS 10000u
#define SAVE_MS 2000u
#define PAUSE_MS 500u             /* silence behind an ATIS, on top of what the server leaves between two rounds */

static const oan_voice_client *client;
static oa *session;
static volatile int over;          /* vc_over */
static char failed[256];          /* the library's voice did not start: why */

/* Under the lock. */
static vlist list;
static vv_place place;
static struct {
    vwav_recording r;
    char name[64], why[200];
    uint32_t seconds, khz;
    int on;                       /* the user wants it to run */
    unsigned run;                 /* counts the starts */
    unsigned told;                /* the start the library has it of; 0: it has none */
    int refused;                  /* the network takes no recordings from this session */
} atis;
static int holding;
static char notice[400];
static uint32_t notice_at;
static int dirty;
static uint32_t dirty_at;

/* The home thread's own: what the library and the client were told last. */
static uint32_t announced[VL_FREQS];
static oa_radios radios;
static int radios_told;
static int online;                /* from OA_EV_ONLINE to OA_EV_OFFLINE */
static char heard[VL_TALKS * 17];
static int sending, sending_primary;

static void say(const char *text)
{
    (void)snprintf(notice, sizeof notice, "%s", text);
    notice_at = vc_now();
}

static void changed(void)
{
    dirty = 1;
    dirty_at = vc_now();
}

/* ---- the home thread ----------------------------------------------------- */

void vc_begin(const oan_voice_client *c, oa *k, const char *saved, size_t n, const char *why)
{
    session = k;
    (void)snprintf(failed, sizeof failed, "%s", why);
    vc_lock();
    vv_load(&place, &list, saved, n);
    atis.khz = place.atis_khz;
    vc_unlock();
    memset(announced, 0, sizeof announced);
    radios_told = 0;
    online = 0;
    client = c;
}

/* What the client shows, or tells its plug-ins. */
static void tell(void)
{
    char now[sizeof heard];
    int row, on, more;
    do {
        vc_lock();
        more = vl_news(&list, &row, &on);
        vc_unlock();
        if (more && client->receive != NULL)
            client->receive(row, on);
    } while (more);
    vc_lock();
    (void)vl_callsigns(&list, now, sizeof now);
    vc_unlock();
    if (strcmp(now, heard) != 0) {
        memcpy(heard, now, sizeof heard);
        if (client->heard != NULL)
            client->heard(heard);
    }
}

void vc_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere)
{
    int what;
    vc_lock();
    what = vl_rows(&list, r, n, primary);
    if (list.anywhere != ((anywhere & OAN_VOICE_ANYWHERE) != 0)) {
        list.anywhere = (anywhere & OAN_VOICE_ANYWHERE) != 0;
        what |= VL_LOOKS;
    }
    atis.refused = (anywhere & OAN_VOICE_NO_RECORDING) != 0;
    vc_unlock();
    if (what != 0 && client != NULL)
        tell();
}

uint32_t vc_freqs(uint32_t primary, uint32_t out[VL_FREQS])
{
    uint32_t n;
    vc_lock();
    n = vl_freqs(&list, primary, out);
    vc_unlock();
    return n;
}

void vc_talkers(int row, char *out, size_t cap)
{
    int i;
    out[0] = '\0';
    vc_lock();
    for (i = 0; i < VL_MAX; i++)
        if (list.s[i].used && list.s[i].listed && list.s[i].row == row)
            (void)vl_talkers(&list, i, out, cap);
    vc_unlock();
}

void vc_apply(void)
{
    uint32_t f[VL_FREQS], primary;
    oa_radios r;
    int stop, start;
    unsigned run;
    if (client == NULL)
        return;
    vc_lock();
    primary = list.primary;
    (void)vl_freqs(&list, primary, f);
    vl_radios(&list, &r);
    run = atis.on ? atis.run : 0;
    stop = atis.told != 0 && atis.told != run; /* also one that was stopped and started anew meanwhile */
    start = run != 0 && atis.told != run;
    vc_unlock();
    if (stop) { /* before its frequency goes */
        (void)oa_voice_loop(session, 0, NULL);
        vc_lock();
        atis.told = 0;
        vc_unlock();
    }
    /* A radio transmits only on what was announced, so that comes first.
     * Without a session it would count for the next login: that one announces. */
    if (online && memcmp(f, announced, sizeof f) != 0) {
        memcpy(announced, f, sizeof announced);
        client->announce();
    }
    if (!radios_told || memcmp(&r, &radios, sizeof r) != 0) {
        radios = r;
        radios_told = 1;
        (void)oa_set_radios(session, &r);
    }
    if (start) {
        oa_recording rec;
        int taken;
        memset(&rec, 0, sizeof rec);
        rec.size = (uint32_t)sizeof rec;
        rec.pause_ms = PAUSE_MS;
        vc_lock(); /* the recording stays as long as it is held */
        if (!atis.on || atis.run != run) { /* the user was quicker: that wakes us again */
            vc_unlock();
            return;
        }
        rec.freq_khz = list.loop_khz;
        rec.data = atis.r.data;
        rec.len = atis.r.len;
        rec.npackets = atis.r.npackets;
        taken = oa_voice_loop(session, 0, &rec) == 0;
        atis.told = taken ? run : 0;
        if (!taken) {
            atis.on = 0;
            (void)vl_loop(&list, 0);
            say(T(adapters_voice_atis_not_taken));
        }
        vc_unlock();
        if (!taken)
            vc_wake();
    }
}

void vc_event(const oa_event *ev)
{
    int on, primary = 0;
    if (client == NULL)
        return;
    switch (ev->type) {
    case OA_EV_ONLINE: online = 1; break;
    case OA_EV_TALK:
        vc_lock();
        (void)vl_talks(&list, ev->flags, (uint32_t)ev->msg.op, ev->code, ev->peer.callsign);
        vc_unlock();
        tell();
        break;
    case OA_EV_TRANSMIT:
        on = ev->code == 1;
        if (on) {
            int i;
            vc_lock();
            i = list.primary != 0 ? vl_find(&list, list.primary) : VL_NONE;
            primary = i >= 0 && ((uint32_t)ev->flags >> i & 1u) != 0;
            vc_unlock();
        }
        if (client->transmit != NULL && sending && (!on || primary != sending_primary))
            client->transmit(sending_primary, 0);
        if (client->transmit != NULL && on && (!sending || primary != sending_primary))
            client->transmit(primary, 1);
        sending = on;
        sending_primary = primary;
        break;
    case OA_EV_VOICE:
        if (ev->code >= OA_VOICE_LISTEN_ONLY)
            break;
        /* fall through */
    case OA_EV_OFFLINE:
        vc_lock();
        vl_quiet(&list);
        if (ev->type == OA_EV_OFFLINE && atis.on) { /* the next login begins without: nobody would remember it */
            atis.on = 0;
            (void)vl_loop(&list, 0);
            say(T(adapters_voice_atis_stopped_offline));
        }
        vc_unlock();
        if (sending && client->transmit != NULL)
            client->transmit(sending_primary, 0);
        sending = 0;
        if (ev->type == OA_EV_OFFLINE) {
            online = 0;
            memset(announced, 0, sizeof announced); /* the next login announces anew */
        }
        tell();
        vc_apply();
        break;
    default: break;
    }
}

/* ---- the window's thread ------------------------------------------------- */

/* One of the user's keys, "key LeftCtrl", "mouse 4" or "joy 044f:b10a 5 NAME", for the user. */
static size_t key_label(const char *p, size_t n, char *out, size_t cap)
{
    char t[200], id[64], what[64] = "";
    int button = 0, from = 0;
    size_t i, len = 0;
    (void)snprintf(t, sizeof t, "%.*s", (int)(n < sizeof t ? n : sizeof t - 1u), p);
    if (sscanf(t, "key %63s", what) == 1) { /* LeftCtrl: Left Ctrl */
        for (i = 0; what[i] != '\0' && len + 2u < cap; i++) {
            if (i > 0 && what[i - 1u] >= 'a' && what[i - 1u] <= 'z' && ((what[i] >= 'A' && what[i] <= 'Z') || (what[i] >= '0' && what[i] <= '9')))
                out[len++] = ' ';
            out[len++] = what[i];
        }
        out[len] = '\0';
        return len;
    }
    if (sscanf(t, "mouse %3d", &button) == 1)
        (void)text_snprintf(out, cap, T(adapters_voice_key_mouse), button);
    else if (sscanf(t, "joy %63s %3d %n", id, &button, &from) == 2 && from > 0 && t[from] != '\0')
        (void)text_snprintf(out, cap, T(adapters_voice_key_joystick), t + from, button);
    else if (sscanf(t, "joy %63s %3d", id, &button) == 2)
        (void)text_snprintf(out, cap, T(adapters_voice_key_joystick_unnamed), button);
    else
        out[0] = '\0';
    return strlen(out);
}

void vc_keys(const char *conf, size_t n, char *out, size_t cap)
{
    static const char name[] = "push-to-talk ";
    size_t i, k, used;
    out[0] = '\0';
    for (i = 0; i < n; i = k + 1u) {
        size_t at, end, next;
        for (k = i; k < n && conf[k] != '\n'; k++)
            ;
        end = k > i && conf[k - 1u] == '\r' ? k - 1u : k;
        if (end - i < sizeof name || memcmp(conf + i, name, sizeof name - 1u) != 0)
            continue;
        used = 0;
        out[0] = '\0';
        for (at = i + sizeof name - 1u; at < end; at = next + 2u) {
            char t[200], both[400];
            size_t len;
            int all;
            for (next = at; next < end && !(conf[next] == ';' && (next + 1u == end || conf[next + 1u] == ' ')); next++)
                ;
            if (next - at < 4u || memcmp(conf + at, "tx ", 3) != 0) /* those of single radios mean nothing here */
                continue;
            len = key_label(conf + at + 3, next - at - 3u, t, sizeof t);
            if (len == 0)
                continue;
            all = used > 0 ? text_snprintf(both, sizeof both, T(adapters_voice_key_more), out, t) : snprintf(both, sizeof both, "%s", t);
            if (all < 0 || (size_t)all >= cap || (size_t)all >= sizeof both) /* no room: a shorter one may have it */
                continue;
            used = (size_t)all;
            memcpy(out, both, used + 1u);
        }
    }
}

void vc_over(void) { over = 1; }

void vc_look(vv_state *v, vlist *l)
{
    oa_voice_status st;
    memset(v, 0, sizeof *v);
    v->client = client != NULL ? client->name : "";
    v->list_says = client != NULL ? text_get(text_lang_now, client->list_says) : "";
    v->no_primary = client != NULL ? text_get(text_lang_now, client->no_primary) : "";
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    if (session != NULL && !over)
        oa_get_voice_status(session, &st);
    v->state = st.state;
    v->offered = st.offered;
    v->problems = st.problems;
    v->seconds = st.seconds;
    v->transmitting = st.transmitting;
    v->receiving = st.receiving;
    v->keyed = st.keyed;
    v->mic = st.mic_level;
    (void)snprintf(v->text, sizeof v->text, "%.255s", failed[0] != '\0' && st.offered == 1 ? failed : st.text);
    vc_lock();
    if (notice[0] != '\0' && vc_now() - notice_at > NOTICE_MS)
        notice[0] = '\0';
    memcpy(v->notice, notice, sizeof v->notice);
    memcpy(v->atis_file, atis.name, sizeof v->atis_file);
    v->atis_seconds = atis.seconds;
    v->atis_khz = atis.khz;
    v->atis_on = atis.on;
    v->holding = holding;
    *l = list;
    vc_unlock();
}

void vc_press(int id, int index)
{
    int what = 0, r;
    vc_lock();
    if (index >= 0 && index < VL_MAX && list.s[index].used) {
        const vl_station *s = &list.s[index];
        switch (id) {
        case VV_RX: what = vl_set(&list, index, VL_RX, !s->rx); break;
        case VV_TX: what = vl_set(&list, index, VL_TX, !s->tx); break; /* off too when it only waits */
        case VV_XC: what = vl_set(&list, index, VL_XC, !s->xc); break;
        case VV_SPEAKER: what = vl_set(&list, index, VL_SPEAKER, !s->speaker); break;
        case VV_SOFTER: what = vl_set(&list, index, VL_VOLUME, (s->volume - 1) / 10 * 10); break;
        case VV_LOUDER: what = vl_set(&list, index, VL_VOLUME, s->volume / 10 * 10 + 10); break;
        case VV_REMOVE: what = vl_remove(&list, index); break;
        default: break;
        }
        if (what == VL_TOO_MANY)
            say(T(adapters_voice_notice_too_many));
        else if (what > 0)
            notice[0] = '\0';
        if (id == VV_XC && what > 0 && vl_coupled(&list) == 1 && list.s[index].xc)
            say(T(adapters_voice_notice_couple_second));
        if ((id == VV_TX || (id == VV_XC && s->xc)) && what > 0 && s->tx && !vl_airs(&list, index)) /* on, but not lit: why */
            say(list.primary == 0 && client != NULL ? text_get(text_lang_now, client->no_primary) : T(adapters_voice_notice_too_many));
    }
    r = what > 0;
    if (r)
        changed();
    vc_unlock();
    if (r)
        vc_wake();
}

void vc_talk(int on)
{
    int was;
    vc_lock();
    was = holding;
    holding = on != 0;
    vc_unlock();
    if (session != NULL && !over && was != (on != 0))
        oa_ptt(session, 0, on != 0);
}

int vc_add(const char *text)
{
    uint32_t khz = vl_parse(text);
    int i = VL_NONE;
    vc_lock();
    if (khz == 0)
        say(text[strspn(text, " ")] == '\0' ? T(adapters_voice_notice_frequency_empty) : T(adapters_voice_notice_frequency_wrong));
    else if ((i = vl_add(&list, khz)) < 0)
        say(T(adapters_voice_notice_no_room));
    else
        notice[0] = '\0';
    if (i >= 0)
        changed();
    vc_unlock();
    if (i >= 0)
        vc_wake();
    return i >= 0;
}

void vc_notice(const char *text)
{
    vc_lock();
    say(text);
    vc_unlock();
}

void vc_atis_file(const char *path, vwav_recording *r, uint32_t seconds, const char *why)
{
    const char *name = path, *p;
    size_t n;
    vwav_recording old;
    for (p = path; *p != '\0'; p++)
        if (*p == '\\' || *p == '/')
            name = p + 1;
    n = strlen(name);
    if (n >= sizeof atis.name) /* its end is not a half character */
        for (n = sizeof atis.name - 1u; n > 0 && ((unsigned char)name[n] & 0xc0u) == 0x80u; n--)
            ;
    memset(&old, 0, sizeof old);
    vc_lock();
    if (r == NULL || atis.on) {
        if (r != NULL)
            old = *r;
        say(r == NULL ? why : T(adapters_voice_atis_stop_first));
    } else {
        old = atis.r;
        atis.r = *r;
        atis.seconds = seconds;
        memcpy(atis.name, name, n);
        atis.name[n] = '\0';
        (void)snprintf(place.atis_path, sizeof place.atis_path, "%s", strlen(path) < sizeof place.atis_path ? path : "");
        notice[0] = '\0';
        changed();
    }
    vc_unlock();
    if (r != NULL)
        memset(r, 0, sizeof *r);
    vwav_free(&old);
}

int vc_atis_runs(void)
{
    int on;
    vc_lock();
    on = atis.on;
    vc_unlock();
    return on;
}

void vc_atis_run(const char *text)
{
    uint32_t khz = vl_parse(text);
    oa_voice_status st;
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    if (session != NULL && !over)
        oa_get_voice_status(session, &st);
    vc_lock();
    if (atis.on) {
        atis.on = 0;
        (void)vl_loop(&list, 0);
        notice[0] = '\0';
    } else if (atis.r.npackets == 0) {
        say(T(adapters_voice_atis_choose_first));
    } else if (st.state < OA_VOICE_LISTEN_ONLY) { /* or it would begin by itself with the next login */
        say(T(adapters_voice_atis_connect_first));
    } else if (st.state < OA_VOICE_READY) {
        say(T(adapters_voice_atis_not_ready));
    } else if (atis.refused) {
        say(T(adapters_voice_atis_observer));
    } else if (khz == 0) {
        say(T(adapters_voice_atis_frequency_empty));
    } else if (vl_channel(khz) == VL_GUARD_KHZ) {
        say(T(adapters_voice_atis_frequency_guard));
    } else if (list.primary == 0 && !list.anywhere) {
        say(T(adapters_voice_atis_needs_primary)); /* the window's first line says where */
    } else if (vl_loop(&list, khz) < 0) {
        say(T(adapters_voice_atis_too_many));
    } else {
        atis.on = 1;
        if (++atis.run == 0)
            atis.run = 1;
        place.atis_khz = atis.khz = khz;
        notice[0] = '\0';
        changed();
    }
    vc_unlock();
    vc_wake();
}

void vc_atis_path(char *out, size_t cap)
{
    vc_lock();
    (void)snprintf(out, cap, "%s", place.atis_path);
    vc_unlock();
}

void vc_place(vv_place *p)
{
    vc_lock();
    *p = place;
    vc_unlock();
}

void vc_set_place(const vv_place *p)
{
    vc_lock();
    if (p->known != place.known || p->x != place.x || p->y != place.y || p->w != place.w || p->small != place.small || p->top != place.top) {
        place.known = p->known;
        place.x = p->x;
        place.y = p->y;
        place.w = p->w;
        place.small = p->small;
        place.top = p->top;
        changed();
    }
    vc_unlock();
}

size_t vc_save(char *out, size_t cap, int now)
{
    size_t n = 0;
    vc_lock();
    if (dirty && (now || vc_now() - dirty_at >= SAVE_MS)) {
        n = vv_save(&place, &list, out, cap);
        dirty = 0;
    }
    vc_unlock();
    return n;
}
