/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voicelist.h"

#include <stdio.h>
#include <string.h>

void vl_init(vlist *l) { memset(l, 0, sizeof *l); }

/* ---- frequencies --------------------------------------------------------- */

/* As the server does it (docs/protocol-v2-voice.md, "Channels"). */
uint32_t vl_channel(uint32_t khz)
{
    if (khz < 117975u || khz > 137000u)
        return khz;
    switch (khz % 100u) {
    case 5: case 30: case 55: case 80: return khz - 5u;
    case 20: case 45: case 70: case 95: return khz + 5u;
    default: return khz;
    }
}

static int valid(uint32_t khz) { return (khz >= 118000u && khz < 137000u) || (khz >= 2000u && khz < 30000u); }

uint32_t vl_parse(const char *text)
{
    uint32_t whole = 0, part = 0, khz;
    int digits = 0, after = -1;
    for (; *text == ' ' || *text == '\t'; text++)
        ;
    for (; *text != '\0'; text++) {
        if (*text >= '0' && *text <= '9') {
            uint32_t d = (uint32_t)(*text - '0');
            if (after < 0) {
                if (++digits > 6)
                    return 0;
                whole = whole * 10u + d;
            } else if (after < 3) {
                part = part * 10u + d;
                after++;
            } else if (d != 0) {
                return 0; /* finer than a kHz */
            }
        } else if ((*text == '.' || *text == ',') && after < 0 && digits > 0) {
            after = 0;
        } else {
            break;
        }
    }
    for (; *text == ' ' || *text == '\t'; text++)
        ;
    if (*text != '\0' || digits == 0)
        return 0;
    for (; after >= 0 && after < 3; after++)
        part *= 10u;
    khz = after < 0 && whole >= 1000u ? whole : whole * 1000u + part;
    return valid(khz) ? khz : 0;
}

void vl_khz_text(uint32_t khz, char out[16])
{
    (void)snprintf(out, 16, "%u.%03u", (unsigned)(khz / 1000u % 100000u), (unsigned)(khz % 1000u));
}

int vl_find(const vlist *l, uint32_t khz)
{
    int i;
    for (i = 0; i < VL_MAX; i++)
        if (l->s[i].used && vl_channel(l->s[i].khz) == vl_channel(khz))
            return i;
    return VL_NONE;
}

/* ---- stations ------------------------------------------------------------ */

static void remember(vlist *l, const vl_station *s)
{
    size_t i;
    for (i = 0; i + 1u < VL_PREFS && l->pref[i].khz != 0 && l->pref[i].khz != vl_channel(s->khz); i++)
        ;
    memmove(&l->pref[1], &l->pref[0], i * sizeof l->pref[0]);
    l->pref[0].khz = vl_channel(s->khz);
    l->pref[0].speaker = s->speaker;
    l->pref[0].volume = s->volume;
}

static int make(vlist *l, uint32_t khz)
{
    int i;
    size_t k;
    vl_station *s;
    for (i = 0; i < VL_MAX && l->s[i].used; i++)
        ;
    if (i == VL_MAX)
        return VL_FULL;
    s = &l->s[i];
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->khz = khz;
    s->row = -1;
    s->volume = 100;
    for (k = 0; k < VL_PREFS; k++)
        if (l->pref[k].khz == vl_channel(khz)) {
            s->speaker = l->pref[k].speaker;
            s->volume = l->pref[k].volume;
            break;
        }
    return i;
}

static void drop(vlist *l, int index)
{
    size_t i;
    l->s[index].used = 0;
    for (i = 0; i < VL_TALKS; i++)
        if (l->talk[i].index == index)
            l->talk[i].used = 0;
}

int vl_apart(const vl_station *s) { return s->listed && (s->rx != s->client_rx || s->tx != s->client_tx); }

static void set_voice(vl_station *s, int rx, int tx)
{
    s->rx = rx || tx;
    s->tx = tx;
    if (!s->rx || !s->tx)
        s->xc = 0;
}

int vl_rows(vlist *l, const vl_row *r, size_t n, uint32_t primary)
{
    vl_row seen[VL_MAX];          /* by index; khz 0: not in the list now */
    int i, what = 0;
    size_t k;
    memset(seen, 0, sizeof seen);
    for (k = 0; k < n; k++) {
        if (r[k].khz == 0)
            continue;
        i = vl_find(l, r[k].khz);
        if (i == VL_NONE) {
            if ((i = make(l, r[k].khz)) < 0)
                continue;
            what |= VL_LOOKS;
        }
        if (seen[i].khz == 0) {
            seen[i] = r[k];
            seen[i].name[sizeof seen[i].name - 1u] = '\0';
        } else { /* two rows with one frequency are one radio */
            seen[i].rx |= r[k].rx;
            seen[i].tx |= r[k].tx;
        }
    }
    for (i = 0; i < VL_MAX; i++) {
        vl_station *s = &l->s[i];
        int rx = seen[i].rx != 0, tx = seen[i].tx != 0;
        if (!s->used)
            continue;
        if (seen[i].khz == 0) {
            if (!s->listed)
                continue;
            what |= VL_LOOKS | VL_RADIOS;
            if (!s->added) {
                drop(l, i);
                continue;
            }
            s->listed = 0; /* what was added by hand stays as it is */
            s->row = -1;
            s->name[0] = '\0';
            s->client_rx = s->client_tx = 0;
            continue;
        }
        if (!s->listed || s->row != seen[i].row || strcmp(s->name, seen[i].name) != 0)
            what |= VL_LOOKS;
        if (s->khz != seen[i].khz) { /* another name of the same channel */
            s->khz = seen[i].khz;
            what |= VL_LOOKS | VL_RADIOS;
        }
        s->listed = 1;
        s->row = seen[i].row;
        memcpy(s->name, seen[i].name, sizeof s->name);
        if (rx != s->client_rx || tx != s->client_tx) {
            s->client_rx = rx;
            s->client_tx = tx;
            set_voice(s, rx, tx);
            what |= VL_LOOKS | VL_RADIOS;
        }
    }
    if (l->primary != primary) {
        l->primary = primary;
        what |= VL_LOOKS | VL_RADIOS;
    }
    return what;
}

/* The frequencies beside the primary one that have to be announced. */
static uint32_t others(const vlist *l, uint32_t primary, uint32_t *out, uint32_t cap)
{
    uint32_t n = 0;
    int i;
    for (i = -1; i < VL_MAX; i++) {
        uint32_t khz = i < 0 ? l->loop_khz : l->s[i].used && l->s[i].tx ? l->s[i].khz : 0, k;
        if (khz == 0 || vl_channel(khz) == VL_GUARD_KHZ || (primary != 0 && vl_channel(khz) == vl_channel(primary)) ||
            (i >= 0 && l->loop_khz != 0 && vl_channel(khz) == vl_channel(l->loop_khz)))
            continue;
        k = n++;
        if (out != NULL && k < cap)
            out[k] = khz;
    }
    return n;
}

int vl_set(vlist *l, int index, int what, int on)
{
    vl_station *s, was;
    if (index < 0 || index >= VL_MAX || !l->s[index].used)
        return VL_NONE;
    s = &l->s[index];
    was = *s;
    switch (what) {
    case VL_RX: set_voice(s, on != 0, on != 0 && s->tx); break;
    case VL_TX: set_voice(s, s->rx, on != 0); break;
    case VL_XC:
        if (on)
            set_voice(s, 1, 1);
        s->xc = on != 0;
        break;
    case VL_SPEAKER: s->speaker = on != 0; break;
    case VL_VOLUME: s->volume = on < 0 ? 0 : on > VL_VOLUME_MAX ? VL_VOLUME_MAX : on; break;
    default: return VL_NONE;
    }
    if (s->tx && !was.tx && others(l, l->primary, NULL, 0) > VL_FREQS - 1u) {
        *s = was;
        return VL_TOO_MANY;
    }
    if (memcmp(s, &was, sizeof was) == 0)
        return 0;
    if (s->speaker != was.speaker || s->volume != was.volume)
        remember(l, s);
    return VL_RADIOS | VL_LOOKS;
}

int vl_loop(vlist *l, uint32_t khz)
{
    uint32_t was = l->loop_khz;
    l->loop_khz = khz;
    if (khz != 0 && others(l, l->primary, NULL, 0) > VL_FREQS - 1u) {
        l->loop_khz = was;
        return VL_TOO_MANY;
    }
    return VL_RADIOS | VL_LOOKS;
}

int vl_add(vlist *l, uint32_t khz)
{
    int i = vl_find(l, khz);
    if (i == VL_NONE) {
        if ((i = make(l, khz)) < 0)
            return i;
        l->s[i].added = 1;
    }
    if (!l->s[i].rx)
        set_voice(&l->s[i], 1, 0);
    return i;
}

int vl_remove(vlist *l, int index)
{
    if (index < 0 || index >= VL_MAX || !l->s[index].used || !l->s[index].added)
        return VL_NONE;
    if (l->s[index].listed) /* the client has it too */
        l->s[index].added = 0;
    else
        drop(l, index);
    return VL_RADIOS | VL_LOOKS;
}

static int before(const vl_station *a, const vl_station *b)
{
    if (a->listed != b->listed)
        return a->listed;
    return a->listed ? a->row < b->row : a->khz < b->khz;
}

size_t vl_order(const vlist *l, int out[VL_MAX])
{
    size_t n = 0, k;
    int i;
    for (i = 0; i < VL_MAX; i++) {
        if (!l->s[i].used)
            continue;
        for (k = n++; k > 0 && before(&l->s[i], &l->s[out[k - 1u]]); k--)
            out[k] = out[k - 1u];
        out[k] = i;
    }
    return n;
}

/* ---- for the library ----------------------------------------------------- */

uint32_t vl_freqs(const vlist *l, uint32_t primary, uint32_t out[VL_FREQS])
{
    uint32_t n;
    memset(out, 0, VL_FREQS * sizeof out[0]);
    if (primary == 0)
        return 0;
    out[0] = primary;
    n = others(l, primary, out + 1, VL_FREQS - 1u);
    return 1u + (n < VL_FREQS - 1u ? n : VL_FREQS - 1u);
}

int vl_airs(const vlist *l, int index)
{
    uint32_t f[VL_FREQS], i, n, ch;
    if (index < 0 || index >= VL_MAX || !l->s[index].used || !l->s[index].tx)
        return 0;
    ch = vl_channel(l->s[index].khz);
    if (l->anywhere || ch == VL_GUARD_KHZ)
        return 1;
    n = vl_freqs(l, l->primary, f);
    for (i = 0; i < n; i++)
        if (vl_channel(f[i]) == ch)
            return 1;
    return 0;
}

int vl_waits(const vlist *l)
{
    int i;
    for (i = 0; i < VL_MAX && l->primary != 0; i++)
        if (l->s[i].used && l->s[i].tx && !vl_airs(l, i))
            return i;
    return VL_NONE;
}

int vl_unheard(const vlist *l) { return l->primary == 0 && !l->anywhere && others(l, 0, NULL, 0) > 0; }

int vl_coupled(const vlist *l)
{
    int i, n = 0;
    for (i = 0; i < VL_MAX; i++)
        n += l->s[i].used && l->s[i].xc;
    return n;
}

void vl_radios(const vlist *l, oa_radios *out)
{
    int i, coupled = 0;
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    for (i = 0; i < VL_MAX; i++)
        coupled += l->s[i].xc && vl_airs(l, i);
    for (i = 0; i < VL_MAX; i++) {
        const vl_station *s = &l->s[i];
        oa_radio *r;
        float v;
        if (!s->used)
            continue;
        r = &out->radio[out->n++];
        v = (float)s->volume / 100.0f;
        r->index = i;
        r->freq_khz = s->khz;
        r->rx = s->rx;
        r->tx = vl_airs(l, i);
        r->group = s->xc && r->tx && coupled > 1;
        r->speaker = s->speaker;
        r->volume = v * v; /* as the settings page counts: 50 % is a quarter, 200 % four times */
    }
}

/* ---- who talks ----------------------------------------------------------- */

int vl_talks(vlist *l, int index, uint32_t transmission, int code, const char *callsign)
{
    size_t i;
    if (index < 0 || index >= VL_MAX || !l->s[index].used)
        return VL_NONE;
    for (i = 0; i < VL_TALKS; i++)
        if (l->talk[i].used && l->talk[i].index == index && l->talk[i].transmission == transmission)
            break;
    if (callsign == NULL)
        callsign = "";
    if (i == VL_TALKS) {
        if (code == 0)
            return index; /* it began before this list did */
        for (i = 0; i < VL_TALKS && l->talk[i].used; i++)
            ;
        if (i == VL_TALKS) /* the oldest one goes */
            i = 0;
        memmove(&l->talk[i], &l->talk[i + 1u], (VL_TALKS - 1u - i) * sizeof l->talk[0]);
        i = VL_TALKS - 1u;
        memset(&l->talk[i], 0, sizeof l->talk[i]);
        l->talk[i].used = 1;
        l->talk[i].index = index;
        l->talk[i].transmission = transmission;
    }
    if (callsign[0] != '\0') {
        (void)snprintf(l->talk[i].callsign, sizeof l->talk[i].callsign, "%s", callsign);
        (void)snprintf(l->s[index].last, sizeof l->s[index].last, "%s", callsign);
    }
    if (code == 0)
        l->talk[i].used = 0;
    return index;
}

void vl_quiet(vlist *l) { memset(l->talk, 0, sizeof l->talk); }

int vl_talkers(const vlist *l, int index, char *out, size_t cap)
{
    size_t i, n = 0;
    int count = 0;
    out[0] = '\0';
    for (i = 0; i < VL_TALKS; i++) {
        int k;
        if (!l->talk[i].used || l->talk[i].index != index)
            continue;
        k = snprintf(out + n, cap - n, "%s%s", count++ > 0 ? ", " : "", l->talk[i].callsign[0] ? l->talk[i].callsign : "...");
        if (k < 0 || (size_t)k >= cap - n)
            break;
        n += (size_t)k;
    }
    return count;
}

int vl_callsigns(const vlist *l, char *out, size_t cap)
{
    size_t i, k, n = 0;
    int count = 0;
    out[0] = '\0';
    for (i = 0; i < VL_TALKS; i++) {
        const char *c = l->talk[i].callsign;
        if (!l->talk[i].used || c[0] == '\0')
            continue;
        for (k = 0; k < i && !(l->talk[k].used && strcmp(l->talk[k].callsign, c) == 0); k++)
            ;
        if (k < i || n + strlen(c) + 2u > cap)
            continue;
        n += (size_t)snprintf(out + n, cap - n, "%s%s", count++ > 0 ? ":" : "", c);
    }
    return count;
}

int vl_news(vlist *l, int *row, int *on)
{
    int i;
    size_t k;
    for (i = 0; i < VL_MAX; i++) {
        int now = 0;
        for (k = 0; k < VL_TALKS && l->s[i].used && l->s[i].listed; k++)
            if (l->talk[k].used && l->talk[k].index == i)
                now = l->s[i].row + 1;
        if (now == l->told[i])
            continue;
        *on = l->told[i] == 0;
        *row = (*on ? now : l->told[i]) - 1;
        l->told[i] = *on ? now : 0;
        return 1;
    }
    return 0;
}
