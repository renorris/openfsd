/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* The radios: the frequencies of the client's Communications window are what
 * voice is tuned to (voice.h). They are read on the client's own thread, five
 * times a second, by its own functions; nothing in it is hooked or changed for
 * voice but the window's title, which says who is heard. */
#include "vrc.h"

#include <stdio.h>
#include <string.h>

#define ROWS 12
#define COMMS_HWND 4
#define SUPERVISOR 11

char **p_comms;                                             /* the Communications window's object */
void **p_settings;
unsigned char (OAN_THISCALL *f_row_rx)(void *, int);
unsigned char (OAN_THISCALL *f_row_tx)(void *, int);

static int sending;
static uint32_t khz_of[ROWS];

static vstr key(const char *fmt, int i) /* freed by who is given it */
{
    vstr v;
    char t[32];
    (void)snprintf(t, sizeof t, fmt, i);
    memset(&v, 0, sizeof v);
    v.cap = 15u;
    f_assign(&v, t, strlen(t));
    return v;
}

static HWND comms_window(void)
{
    char *comms = p_comms != NULL ? *p_comms : NULL;
    HWND h = comms != NULL ? *(HWND *)(void *)(comms + COMMS_HWND) : NULL;
    return h != NULL && IsWindow(h) ? h : NULL;
}

/* "TX  RX 121.800 EIN123, 118.600 BAW12"; "" when it is quiet. Tests read it too. */
void radio_title(char *out, size_t cap)
{
    size_t n = 0;
    int i, first = 1;
    out[0] = '\0';
    if (sending)
        n = (size_t)snprintf(out, cap, "TX");
    for (i = 0; i < ROWS && n < cap; i++) {
        char who[60], khz[16];
        if (khz_of[i] == 0)
            continue;
        oan_voice_talkers(i, who, sizeof who);
        if (who[0] == '\0')
            continue;
        vl_khz_text(khz_of[i], khz);
        n += (size_t)snprintf(out + n, cap - n, "%s%s %s", !first ? ", " : n > 0 ? "  RX " : "RX ", khz, who);
        first = 0;
    }
}

static void show(void)
{
    HWND h = comms_window();
    char t[300];
    radio_title(t, sizeof t);
    if (h != NULL)
        ui_comms_title(h, t);
}

static void poll(void)
{
    vl_row r[ROWS];
    void *settings = p_settings != NULL ? *p_settings : NULL;
    size_t n = 0;
    int i;
    memset(r, 0, sizeof r);
    if (settings != NULL && comms_window() != NULL) {
        for (i = 0; i < ROWS; i++) {
            int khz = o_get_int(settings, key("CommsEntryFreq%d", i));
            vstr name;
            khz_of[i] = 0;
            if (khz < 100000 || khz == VRC_NO_FREQ)
                continue;
            r[n].row = i;
            r[n].khz = khz_of[i] = (uint32_t)khz;
            r[n].rx = f_row_rx(*p_comms, i) != 0;
            r[n].tx = f_row_tx(*p_comms, i) != 0;
            (void)o_get_string(settings, &name, key("CommsEntryName%d", i));
            (void)snprintf(r[n].name, sizeof r[n].name, "%.39s", vrc_utf8(vs(&name)));
            if (name.cap > 15u)
                f_delete(name.u.ptr, (size_t)name.cap + 1u);
            n++;
        }
    }
    oan_voice_rows(r, n, own_primary(), own_rating() >= SUPERVISOR ? OAN_VOICE_ANYWHERE : 0);
    show();
}

static void receive(int row, int on)
{
    (void)row;
    (void)on;
    show();
}
static void transmit(int primary, int on)
{
    (void)primary;
    sending = on;
    show();
}
static void heard(const char *callsigns)
{
    (void)callsigns;
    show();
}

static const oan_voice_client voice = {
    "VRC",
    "PRIM, TX and RX in the Communications window switch text and voice together. The switches here change voice alone.",
    "You have no primary frequency, so nobody can hear you. Tick PRIM for one in the Communications window.",
    0,
    poll,
    push_position,
    receive,
    transmit,
    heard};

void radio_start(void) { oan_voice_begin(&voice); }

void radio_off(void)
{
    HWND h = comms_window();
    oan_voice_off();
    sending = 0;
    if (h != NULL)
        ui_comms_title(h, "");
}
