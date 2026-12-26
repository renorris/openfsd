/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voiceview.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- words --------------------------------------------------------------- */

static int any_tx(const vlist *l)
{
    int i;
    for (i = 0; i < VL_MAX; i++)
        if (l->s[i].used && l->s[i].tx)
            return 1;
    return 0;
}

int vv_sentence(const vv_state *v, const vlist *l, char *out, size_t cap)
{
    const char *text = "", *unit;
    unsigned long left;
    int colour = VV_WARN, waits;
    if (v->broken && v->text[0] != '\0') {
        (void)snprintf(out, cap, "%s", v->text);
        return VV_WARN;
    }
    if (v->broken) {
        (void)snprintf(out, cap, "Voice has stopped working. The rest of %s goes on; start it again to have voice back.", v->client);
        return VV_WARN;
    }
    switch (v->state) {
    case OA_VOICE_NONE: text = "This network has no voice. Text works as always."; colour = VV_TEXT; break;
    case OA_VOICE_STOPPED: text = v->text[0] != '\0' ? v->text : "Voice is switched off."; break;
    case OA_VOICE_OFFLINE: text = "Not connected. Voice begins when you connect."; colour = VV_TEXT; break;
    case OA_VOICE_ELSEWHERE:
        text = "Another program on this computer has voice for your account. Close it to have voice here.";
        break;
    case OA_VOICE_MUTED:
        left = v->seconds < 90u ? v->seconds : (v->seconds + 59u) / 60u;
        unit = v->seconds < 90u ? "second" : "minute";
        if (left > 0)
            (void)snprintf(out, cap, "A supervisor has muted you for %lu more %s%s. You can still listen.", left, unit, left == 1u ? "" : "s");
        else
            (void)snprintf(out, cap, "A supervisor has muted you. You can still listen.");
        return VV_WARN;
    case OA_VOICE_CUT: text = "You talked for too long and were cut off. Let go of the key, then press it again."; break;
    case OA_VOICE_LISTEN_ONLY: text = "You can listen, but not talk yet: the network does not know where you are."; break;
    default: break;
    }
    if (text[0] == '\0' && v->text[0] != '\0')
        text = v->text;
    if (text[0] == '\0' && v->problems != 0)
        text = (v->problems & OA_VOICE_NO_MIC) ? "Your microphone cannot be used. Choose one in the openfsd app, page Voice."
               : (v->problems & OA_VOICE_NO_SOUND_IN)
                   ? "Your microphone is silent. Is it switched off, or closed to programs in the Windows privacy settings?"
               : (v->problems & OA_VOICE_NO_HEADSET) ? "Your headset cannot be used. Choose one in the openfsd app, page Voice."
               : (v->problems & OA_VOICE_NO_SPEAKER) ? "Your speaker cannot be used. Choose one in the openfsd app, page Voice."
               : (v->problems & OA_VOICE_NO_SETTINGS)
                   ? "Your voice settings cannot be read. Voice uses the computer's default devices, and there is no key for talking."
                   : "Something is wrong with your sound devices. See page Voice in the openfsd app.";
    if (text[0] == '\0' && vl_unheard(l))
        text = v->no_primary;
    if (text[0] == '\0' && (waits = vl_waits(l)) >= 0) {
        char khz[16];
        vl_khz_text(l->s[waits].khz, khz);
        (void)snprintf(out, cap, "You can transmit on 8 frequencies at most, and %s is one too many. Switch TX off for another one.", khz);
        return VV_WARN;
    }
    if (text[0] == '\0' && v->transmitting == 0 && (v->keyed != 0 || v->holding) && !any_tx(l))
        text = "Nobody hears you: no station has TX. Switch it on for the station you want to talk on.";
    if (text[0] == '\0' && v->state == OA_VOICE_READY && v->holding && v->keyed == 0 && v->transmitting == 0) /* the library let go of it */
        text = "Voice was away while you held the button. Let go of it, then press it again to talk.";
    if (text[0] == '\0' && v->transmitting != 0) {
        text = "You are talking.";
        colour = VV_GOOD;
    }
    if (text[0] == '\0') {
        text = "Voice is ready.";
        colour = VV_GOOD;
    }
    (void)snprintf(out, cap, "%s", text);
    return colour;
}

const char *vv_hint(int id)
{
    switch (id) {
    case VV_RX: return "RX: listen to this station. It lights up while someone talks.";
    case VV_TX: return "TX: your key to talk transmits here too. It lights up while you talk.";
    case VV_XC: return "XC: stations with XC are coupled. What is heard on one goes out on the others.";
    case VV_SPEAKER: return "Where you hear this station: headset or speaker. Both are chosen in the openfsd app, page Voice.";
    case VV_SOFTER:
    case VV_LOUDER: return "How loud you hear this station. 100 % is as received.";
    case VV_REMOVE: return "Take this frequency off the list. Only those added here can be.";
    case VV_TALK: return "Talk on all stations with TX, for as long as you hold this (or the space bar on it).";
    case VV_TOP: return "Keep this window above the others.";
    case VV_ADD_KHZ:
    case VV_ADD: return "Listen to another frequency, such as 121.500. It is not added to the client's own list.";
    case VV_ATIS_FILE: return "A recording of your ATIS: WAV, 16 bit, at most 60 seconds.";
    case VV_ATIS_KHZ:
    case VV_ATIS_RUN: return "The network repeats the recording on this frequency until you stop it or disconnect.";
    default: return "";
    }
}

int vv_level(float peak)
{
    float db = peak > 0.001f ? 20.0f * log10f(peak) : -60.0f;
    return db >= 0.0f ? 1000 : db <= -60.0f ? 0 : (int)((db + 60.0f) * (1000.0f / 60.0f));
}

int vv_wanted(const vv_state *v, int shown)
{
    return shown || v->state >= OA_VOICE_ELSEWHERE || (v->offered == 1 && v->state != OA_VOICE_NONE);
}

/* ---- layout -------------------------------------------------------------- */

typedef struct {
    const vv_metrics *m;
    vv_item *out;
    size_t cap, n;
    int width, y;
} page;

static int S(const page *p, int v) { return (v * p->m->dpi + 48) / 96; }
static int text_w(const page *p, int font, const char *t) { return p->m->width(p->m->ud, font, t); }

static vv_item *add(page *p, int kind, int id, int index, int x, int y, int w, int h, const char *text)
{
    static vv_item spare;
    vv_item *i = p->n < p->cap ? &p->out[p->n++] : &spare;
    memset(i, 0, sizeof *i); /* items are compared as bytes */
    i->kind = kind;
    i->id = id;
    i->index = index;
    i->x = x;
    i->y = y;
    i->w = w;
    i->h = h;
    (void)snprintf(i->text, sizeof i->text, "%s", text);
    return i;
}

/* Text on one line: cut at a character, with "...", when it is too long. */
static vv_item *line(page *p, int x, int y, int w, int font, int colour, const char *text)
{
    vv_item *i = add(p, VV_LABEL, 0, 0, x, y, w, p->m->height[font], text);
    size_t n = strlen(i->text);
    i->font = font;
    i->colour = colour;
    if (text_w(p, font, i->text) <= w)
        return i;
    if (n > sizeof i->text - 4u)
        n = sizeof i->text - 4u;
    while (n > 0) {
        do
            n--;
        while (n > 0 && ((unsigned char)i->text[n] & 0xc0u) == 0x80u);
        memcpy(i->text + n, "\xe2\x80\xa6", 4);
        if (text_w(p, font, i->text) <= w)
            break;
    }
    return i;
}

/* Text over as many lines as it needs, broken between words. Moves p->y. */
static void block(page *p, int x, int w, int font, int colour, const char *text)
{
    char part[208];
    while (*text != '\0') {
        size_t n = 0, good = 0;
        while (text[n] != '\0') {
            size_t e = n + strcspn(text + n, " ");
            if (e >= sizeof part)
                break;
            memcpy(part, text, e);
            part[e] = '\0';
            if (good > 0 && text_w(p, font, part) > w)
                break;
            good = e;
            n = text[e] == ' ' ? e + 1u : e;
        }
        if (good == 0) /* one endless word: line() cuts it */
            good = strcspn(text, " ") < sizeof part - 1u ? strcspn(text, " ") : sizeof part - 1u;
        memcpy(part, text, good);
        part[good] = '\0';
        (void)line(p, x, p->y, w, font, colour, part);
        p->y += p->m->height[font];
        text += good;
        while (*text == ' ')
            text++;
    }
}

typedef struct {
    int pad, gap, button, rx, out, step, percent, freq, cross;
} columns;

static int widest(const page *p, int font, const char *a, const char *b)
{
    int x = text_w(p, font, a), y = text_w(p, font, b);
    return x > y ? x : y;
}

static columns measure(const page *p)
{
    columns c;
    c.pad = S(p, 10);
    c.gap = S(p, 4);
    c.button = p->m->height[VV_NORMAL] + S(p, 8);
    c.rx = widest(p, VV_BOLD, "RX", "XC") + S(p, 14);
    c.out = widest(p, VV_NORMAL, "Headset", "Speaker") + S(p, 14);
    c.step = c.button;
    c.percent = text_w(p, VV_NORMAL, "200 %") + S(p, 4);
    c.freq = text_w(p, VV_BOLD, "188.888") + S(p, 8);
    c.cross = c.button;
    return c;
}

/* What stands right of the name in a station's row. */
static int switches(const columns *c)
{
    return 3 * (c->rx + c->gap) + c->gap + c->out + 2 * c->gap + 2 * c->step + c->percent + c->gap + c->cross;
}

int vv_min_width(const vv_metrics *m)
{
    page p;
    columns c;
    int rows, atis;
    memset(&p, 0, sizeof p);
    p.m = m;
    c = measure(&p);
    rows = c.freq + text_w(&p, VV_NORMAL, "EIDW_M_TWR") + 2 * c.gap + switches(&c);
    atis = text_w(&p, VV_NORMAL, "Choose a recording\xe2\x80\xa6") + S(&p, 16) + text_w(&p, VV_NORMAL, "recording.wav") + 4 * c.gap +
           text_w(&p, VV_NORMAL, "on") + c.freq + S(&p, 10) + widest(&p, VV_NORMAL, "Start", "Stop") + S(&p, 24);
    return (rows > atis ? rows : atis) + 2 * c.pad;
}

static vv_item *button(page *p, int id, int index, int x, int y, int w, int h, int look, const char *text)
{
    vv_item *i = add(p, VV_BUTTON, id, index, x, y, w, h, text);
    i->look = look;
    i->centred = 1;
    return i;
}

static void rule(page *p, const columns *c)
{
    p->y += S(p, 6);
    (void)add(p, VV_RULE, 0, 0, c->pad, p->y, p->width - 2 * c->pad, S(p, 1) > 0 ? S(p, 1) : 1, "");
    p->y += S(p, 7);
}

/* Voice is not what the client's list says: how. */
static const char *difference(const vl_station *s)
{
    if (!vl_apart(s))
        return "";
    if (s->rx && !s->client_rx && !s->client_tx)
        return "voice only, no text";
    if (!s->rx)
        return "text only, no voice";
    return s->tx && !s->client_tx ? "TX: voice only" : !s->tx && s->client_tx ? "TX: text only" : "";
}

static void station(page *p, const columns *c, const vv_state *v, const vlist *l, int index)
{
    const vl_station *s = &l->s[index];
    uint32_t bit = (uint32_t)1 << index;
    int top = p->y, two = p->m->height[VV_NORMAL] + p->m->height[VV_SMALL] + S(p, 2);
    int row = two > c->button ? two : c->button, by = top + (row - c->button) / 2;
    int x = p->width - c->pad - switches(c), names = c->pad + c->freq, colour = VV_DIM;
    char t[96], who[72];
    vv_item *i;
    vl_khz_text(s->khz, t);
    (void)line(p, c->pad, top, c->freq, VV_BOLD, s->rx ? VV_TEXT : VV_DIM, t);
    (void)line(p, names, top, x - c->gap - names, VV_NORMAL, s->rx ? VV_TEXT : VV_DIM, s->name[0] ? s->name : s->listed ? "" : "added here");
    if (vl_talkers(l, index, who, sizeof who) > 0 || (v->receiving & bit)) {
        (void)snprintf(t, sizeof t, "Talking: %s", who[0] ? who : "...");
        colour = VV_GOOD;
    } else if (s->tx && !vl_airs(l, index)) {
        (void)snprintf(t, sizeof t, "%s", l->primary == 0 ? "TX waits: no primary" : "TX waits: 8 others");
        colour = VV_WARN;
    } else if (difference(s)[0] != '\0') {
        (void)snprintf(t, sizeof t, "%s", difference(s));
    } else {
        (void)snprintf(t, sizeof t, "%s%s", s->last[0] ? "Last: " : "", s->last);
    }
    (void)line(p, c->pad, top + p->m->height[VV_NORMAL] + S(p, 2), x - c->gap - c->pad, VV_SMALL, colour, t);

    i = button(p, VV_RX, index, x, by, c->rx, c->button, (v->receiving & bit) ? VV_HEARD : s->rx ? VV_ON : VV_PLAIN, "RX");
    i->font = VV_BOLD;
    x += c->rx + c->gap;
    i = button(p, VV_TX, index, x, by, c->rx, c->button, (v->transmitting & bit) ? VV_SENDS : vl_airs(l, index) ? VV_ON : VV_PLAIN, "TX");
    i->font = VV_BOLD;
    x += c->rx + c->gap;
    i = button(p, VV_XC, index, x, by, c->rx, c->button, s->xc ? VV_ON : VV_PLAIN, "XC");
    i->font = VV_BOLD;
    x += c->rx + 2 * c->gap;
    (void)button(p, VV_SPEAKER, index, x, by, c->out, c->button, VV_PLAIN, s->speaker ? "Speaker" : "Headset");
    x += c->out + 2 * c->gap;
    button(p, VV_SOFTER, index, x, by, c->step, c->button, VV_PLAIN, "\xe2\x88\x92")->disabled = s->volume <= 0;
    x += c->step;
    (void)snprintf(t, sizeof t, "%d %%", s->volume);
    i = line(p, x, top + (row - p->m->height[VV_NORMAL]) / 2, c->percent, VV_NORMAL, VV_TEXT, t);
    i->centred = 1;
    x += c->percent;
    button(p, VV_LOUDER, index, x, by, c->step, c->button, VV_PLAIN, "+")->disabled = s->volume >= VL_VOLUME_MAX;
    x += c->step + c->gap;
    if (s->added)
        (void)button(p, VV_REMOVE, index, x, by, c->cross, c->button, VV_PLAIN, "\xc3\x97");
    p->y = top + row + S(p, 6);
}

size_t vv_build(const vv_state *v, const vlist *l, const vv_metrics *m, int width, vv_item *out, size_t cap, int *height)
{
    page p;
    columns c;
    char t[208];
    int order[VL_MAX], w, x, colour, inner;
    size_t i, n;
    vv_item *b;
    memset(&p, 0, sizeof p);
    p.m = m;
    p.out = out;
    p.cap = cap;
    p.width = width;
    c = measure(&p);
    inner = width - 2 * c.pad;
    p.y = c.pad;

    /* how it stands */
    colour = vv_sentence(v, l, t, sizeof t);
    if (v->broken || v->state == OA_VOICE_NONE) { /* one sentence, and nothing that does not work */
        block(&p, c.pad, inner, VV_NORMAL, colour, t);
        *height = p.y + c.pad;
        return p.n;
    }
    w = text_w(&p, VV_NORMAL, "On top") + S(&p, 16);
    (void)button(&p, VV_TOP, 0, width - c.pad - w, p.y, w, c.button, v->top ? VV_ON : VV_PLAIN, "On top");
    x = p.y;
    p.y += (c.button - m->height[VV_NORMAL]) / 2;
    block(&p, c.pad, inner - w - 2 * c.gap, VV_NORMAL, colour, t);
    if (p.y < x + c.button)
        p.y = x + c.button;
    p.y += S(&p, 6);

    /* talking */
    w = widest(&p, VV_BOLD, "Hold to talk", "Talking") + S(&p, 28);
    b = button(&p, VV_TALK, 0, c.pad, p.y, w, c.button + S(&p, 6), v->transmitting ? VV_SENDS : VV_PLAIN,
               v->transmitting ? "Talking" : "Hold to talk");
    b->font = VV_BOLD;
    b->disabled = v->state < OA_VOICE_READY || v->state == OA_VOICE_MUTED;
    x = c.pad + w + S(&p, 12);
    if (v->key[0] != '\0')
        (void)snprintf(t, sizeof t, "Key: %.190s", v->key);
    else
        (void)snprintf(t, sizeof t, "No key to talk yet: set one in the openfsd app, page Voice.");
    (void)line(&p, x, p.y, width - c.pad - x, VV_SMALL, v->key[0] ? VV_DIM : VV_WARN, t);
    w = text_w(&p, VV_SMALL, "Microphone") + S(&p, 8);
    (void)line(&p, x, p.y + m->height[VV_SMALL] + S(&p, 3), w, VV_SMALL, VV_DIM, "Microphone");
    b = add(&p, VV_METER, 0, 0, x + w, p.y + m->height[VV_SMALL] + S(&p, 3) + (m->height[VV_SMALL] - S(&p, 8)) / 2, width - c.pad - x - w,
            S(&p, 8), "");
    b->value = vv_level(v->mic);
    p.y += 2 * m->height[VV_SMALL] + S(&p, 3) > c.button + S(&p, 6) ? 2 * m->height[VV_SMALL] + S(&p, 3) : c.button + S(&p, 6);
    rule(&p, &c);

    /* the stations */
    n = vl_order(l, order);
    for (i = 0; i < n; i++)
        station(&p, &c, v, l, order[i]);
    if (n == 0) {
        block(&p, c.pad, inner, VV_NORMAL, VV_TEXT, "No station yet.");
        p.y += S(&p, 6);
    }
    /* one more */
    x = c.pad;
    w = text_w(&p, VV_NORMAL, "Frequency") + S(&p, 8);
    (void)line(&p, x, p.y + (c.button - m->height[VV_NORMAL]) / 2, w, VV_NORMAL, VV_TEXT, "Frequency");
    x += w;
    (void)add(&p, VV_EDIT, VV_ADD_KHZ, 0, x, p.y, c.freq + S(&p, 10), c.button, "");
    x += c.freq + S(&p, 10) + c.gap;
    w = text_w(&p, VV_NORMAL, "Add") + S(&p, 24);
    (void)button(&p, VV_ADD, 0, x, p.y, w, c.button, VV_PLAIN, "Add");
    x += w + 2 * c.gap;
    if (v->notice[0] != '\0') {
        w = p.y;
        p.y += (c.button - m->height[VV_SMALL]) / 2;
        block(&p, x, width - c.pad - x, VV_SMALL, VV_WARN, v->notice);
        p.y = p.y > w + c.button ? p.y : w + c.button;
    } else {
        p.y += c.button;
    }
    rule(&p, &c);

    /* the ATIS */
    w = text_w(&p, VV_NORMAL, "Choose a recording\xe2\x80\xa6") + S(&p, 16);
    button(&p, VV_ATIS_FILE, 0, c.pad, p.y, w, c.button, VV_PLAIN, "Choose a recording\xe2\x80\xa6")->disabled = v->atis_on;
    colour = c.pad + w + 2 * c.gap;     /* where the file's name begins */
    w = widest(&p, VV_NORMAL, "Start", "Stop") + S(&p, 24);
    x = width - c.pad - w;
    button(&p, VV_ATIS_RUN, 0, x, p.y, w, c.button, v->atis_on ? VV_ON : VV_PLAIN, v->atis_on ? "Stop" : "Start")->disabled =
        !v->atis_on && (v->atis_file[0] == '\0' || v->state < OA_VOICE_READY);
    x -= c.gap + c.freq + S(&p, 10);
    vl_khz_text(v->atis_khz, t);
    add(&p, VV_EDIT, VV_ATIS_KHZ, 0, x, p.y, c.freq + S(&p, 10), c.button, v->atis_khz ? t : "")->disabled = v->atis_on;
    w = text_w(&p, VV_NORMAL, "on") + S(&p, 4);
    x -= c.gap + w;
    (void)line(&p, x, p.y + (c.button - m->height[VV_NORMAL]) / 2, w, VV_NORMAL, VV_TEXT, "on");
    if (v->atis_file[0] != '\0')
        (void)snprintf(t, sizeof t, "%s, %u:%02u", v->atis_file, (unsigned)(v->atis_seconds / 60u), (unsigned)(v->atis_seconds % 60u));
    else
        (void)snprintf(t, sizeof t, "ATIS");
    (void)line(&p, colour, p.y + (c.button - m->height[VV_NORMAL]) / 2, x - c.gap - colour, VV_NORMAL, VV_DIM, t);
    p.y += c.button;
    rule(&p, &c);

    /* what is what: room for two lines, so that the window does not jump */
    x = p.y;
    block(&p, c.pad, inner, VV_SMALL, VV_DIM, vv_hint(v->hint)[0] != '\0' ? vv_hint(v->hint) : v->list_says);
    w = x + 3 * m->height[VV_SMALL];
    if (p.y < w)
        p.y = w;
    *height = p.y + c.pad;
    return p.n;
}

/* ---- the keyboard and the mouse ------------------------------------------ */

static int takes_focus(const vv_item *i) { return i->id != VV_NONE && !i->disabled; }

int vv_at(const vv_item *it, size_t n, int id, int index)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (id != VV_NONE && it[i].id == id && it[i].index == index)
            return (int)i;
    return -1;
}

int vv_next(const vv_item *it, size_t n, int now, int back)
{
    size_t k, at = now >= 0 && (size_t)now < n ? (size_t)now : back ? 0 : n - 1u;
    for (k = 0; k < n; k++) {
        at = back ? (at + n - 1u) % n : (at + 1u) % n;
        if (takes_focus(&it[at]))
            return (int)at;
    }
    return -1;
}

int vv_beside(const vv_item *it, size_t n, int now, int dx, int dy)
{
    int best = -1;
    long least = 0;
    size_t i;
    if (now < 0 || (size_t)now >= n)
        return vv_next(it, n, -1, 0);
    for (i = 0; i < n; i++) {
        int ex = (it[i].x + it[i].w / 2) - (it[now].x + it[now].w / 2), ey = (it[i].y + it[i].h / 2) - (it[now].y + it[now].h / 2);
        long along = (long)ex * dx + (long)ey * dy, across = (long)(dx ? ey : ex), far;
        int same_row = it[i].y < it[now].y + it[now].h && it[now].y < it[i].y + it[i].h;
        if ((int)i == now || !takes_focus(&it[i]) || along <= 0 || (dx != 0) != same_row)
            continue;
        far = dx ? along : along * 4 + (across < 0 ? -across : across);
        if (best < 0 || far < least) {
            best = (int)i;
            least = far;
        }
    }
    return best;
}

int vv_hit(const vv_item *it, size_t n, int x, int y)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (it[i].id != VV_NONE && x >= it[i].x && x < it[i].x + it[i].w && y >= it[i].y && y < it[i].y + it[i].h)
            return (int)i;
    return -1;
}

/* ---- the file ------------------------------------------------------------ */

size_t vv_save(const vv_place *p, const vlist *l, char *out, size_t cap)
{
    size_t n = 0, i;
    int k;
#define PUT(...)                                        \
    do {                                                \
        k = snprintf(out + n, cap - n, __VA_ARGS__);    \
        if (k < 0 || (size_t)k >= cap - n)              \
            return 0;                                   \
        n += (size_t)k;                                 \
    } while (0)
    if (p->known)
        PUT("place %d %d %d\n", p->x, p->y, p->w);
    PUT("small %d\ntop %d\n", p->small, p->top);
    if (p->atis_khz != 0)
        PUT("atis-frequency %u\n", (unsigned)p->atis_khz);
    if (p->atis_path[0] != '\0' && strpbrk(p->atis_path, "\r\n") == NULL)
        PUT("atis-file %s\n", p->atis_path);
    for (i = 0; i < VL_MAX; i++)
        if (l->s[i].used && l->s[i].added)
            PUT("added %u %d\n", (unsigned)l->s[i].khz, l->s[i].rx);
    for (i = 0; i < VL_PREFS && l->pref[i].khz != 0; i++)
        PUT("station %u %s %d\n", (unsigned)l->pref[i].khz, l->pref[i].speaker ? "speaker" : "headset", l->pref[i].volume);
#undef PUT
    return n;
}

void vv_load(vv_place *p, vlist *l, const char *text, size_t n)
{
    size_t prefs = 0;
    memset(p, 0, sizeof *p);
    vl_init(l);
    while (n > 0) {
        char t[600], what[12];
        size_t len = 0, k;
        unsigned khz;
        int a, b, c;
        while (len < n && text[len] != '\n')
            len++;
        k = len < sizeof t - 1u ? len : 0; /* no line of ours is that long */
        memcpy(t, text, k);
        t[k] = '\0';
        t[strcspn(t, "\r")] = '\0';
        len += len < n;
        text += len;
        n -= len;
        if (sscanf(t, "place %7d %7d %5d", &a, &b, &c) == 3 && c > 0) {
            p->known = 1;
            p->x = a;
            p->y = b;
            p->w = c;
        } else if (sscanf(t, "small %1d", &a) == 1) {
            p->small = a != 0;
        } else if (sscanf(t, "top %1d", &a) == 1) {
            p->top = a != 0;
        } else if (sscanf(t, "atis-frequency %7u", &khz) == 1) {
            (void)snprintf(what, sizeof what, "%u", khz);
            p->atis_khz = vl_parse(what);
        } else if (strncmp(t, "atis-file ", 10) == 0) {
            (void)snprintf(p->atis_path, sizeof p->atis_path, "%.519s", t + 10);
        } else if (sscanf(t, "added %7u %1d", &khz, &a) == 2) {
            (void)snprintf(what, sizeof what, "%u", khz);
            khz = vl_parse(what);
            if (khz != 0 && (b = vl_add(l, khz)) >= 0 && !a)
                (void)vl_set(l, b, VL_RX, 0);
        } else if (sscanf(t, "station %7u %11s %3d", &khz, what, &a) == 3 && khz != 0 && prefs < VL_PREFS) {
            l->pref[prefs].khz = vl_channel(khz);
            l->pref[prefs].speaker = strcmp(what, "speaker") == 0;
            l->pref[prefs++].volume = a < 0 ? 0 : a > VL_VOLUME_MAX ? VL_VOLUME_MAX : a;
        }
    }
    for (prefs = 0; prefs < VL_MAX; prefs++) { /* those added by hand have theirs too */
        size_t k;
        for (k = 0; k < VL_PREFS && l->s[prefs].used; k++)
            if (l->pref[k].khz == vl_channel(l->s[prefs].khz)) {
                l->s[prefs].speaker = l->pref[k].speaker;
                l->s[prefs].volume = l->pref[k].volume;
            }
    }
}
