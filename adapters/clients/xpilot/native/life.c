/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The connection's life by the client's own rules: its manager believes it is connected from our first
 * ONLINE to the end, and never hears of a reconnect. */
#include "xp.h"
#include "ui.h"
#include "text/xpilot.h"

#include <stdio.h>
#include <string.h>

xp_state g_state;
void *g_nm;
char g_callsign[24];
int g_observer;
void (*o_nm_connect)(void *, qstr *, qstr *, qstr *, uint8_t);
void (*o_nm_tower)(void *);
void (*o_fsd_disconnect)(void *);
void (*o_nm_disconnect)(void *);
void (*o_sim_state)(void *, uint8_t);

static int g_current;               /* events since the newest connect's CONNECTING belong to it */
static int g_leaving;               /* logging off: the library takes no new login until OFFLINE */
static int g_again;                 /* and one is waiting for that */
static volatile LONG g_sim_lost;    /* set on any thread */

static const char *network(void) /* NULL: it has no name */
{
    const char *n = oan_get_settings()->network;
    return n != NULL && n[0] ? n : NULL;
}
void note(int kind, const char *text)
{
    qstr s = qs(text);
    int32_t type = kind;
    void *args[3];
    args[0] = NULL;
    args[1] = &s;
    args[2] = &type;
    if (g_nm != NULL)
        f_nm_meta(g_nm, 0, SIG_NM_NOTIFY, args);
    qs_free(&s);
}
static void set_state(xp_state s, const char *text)
{
    g_state = s;
    ui_state(s, text);
}

static void login(void)
{
    oa_login l;
    char text[400];
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = g_observer ? OA_OBSERVER : OA_PILOT;
    l.callsign = g_callsign;
    l.rating = 1;
    l.sim_type = own_xp12() ? 16 : 15;
    g_current = 0;
    if (!g_observer && own_fresh())
        (void)oa_set_own(oan_session(), &g_own); /* the login already says where the aircraft is */
    if (oan_connect(&l) == 0) {
        set_state(ST_CONNECTING, T(xpilot_state_connecting));
        return;
    }
    if (g_leaving) { /* the last session is still logging off */
        g_again = 1;
        set_state(ST_CONNECTING, T(xpilot_state_connecting));
        return;
    }
    text_snprintf(text, sizeof text, T(xpilot_message_callsign_invalid), g_callsign);
    note(MSG_ERROR, text);
    set_state(ST_OFFLINE, T(xpilot_state_offline));
}

/* ---- the gates: every way to connect --------------------------------------
 * The dialog's button and its Enter key, the question about an unknown aircraft type, and the command for the tower
 * view end in nm_connect or nm_tower. Both would go on to a look-up of VATSIM's server when the settings say
 * "automatic" (dns_lookup), then to fsd_connect, and after an answer to nm_ident, which sends the account to VATSIM.
 * None of the five ever gets behind us: not when the adapter is off, not ready, or after a logoff. Arguments given
 * by value are not freed when a gate refuses. */

static int g_ready;  /* on_start was there */
static int g_lookup; /* the client wanted to look for a server */

void refuse(void *nm)
{
    OAN_TRY_ALWAYS {
        if (nm != NULL)
            g_nm = nm;
        note(MSG_ERROR, oan_refusal()); /* in the client's own window, so no message box (oan_refused) */
        ui_state(ST_CLOSED, T(xpilot_state_stopped));
        ui_voice(0, 0, 0, ""); /* nor is there voice any more */
    } OAN_END;
}
static int begin(void *nm)
{
    volatile int open = 0;
    OAN_TRY {
        g_nm = nm;
        qs_get(&AT(nm, NM_CALLSIGN, qstr), g_callsign, sizeof g_callsign);
        g_observer = AT(nm, NM_OBSERVER, uint8_t) || AT(nm, NM_TOWERVIEW, uint8_t);
        InterlockedExchange(&g_sim_lost, 0);
        if (g_state == ST_OFFLINE)
            login();
        open = oan_enabled();
    } OAN_END;
    return open;
}
/* What runs instead for good once the adapter is off (client.h, "Gates and passes"). */
void r_nm_connect(void *nm, qstr *callsign, qstr *type, qstr *selcal, uint8_t observer)
{
    (void)callsign; (void)type; (void)selcal; (void)observer;
    refuse(nm);
}
void r_nm_tower(void *nm) { refuse(nm); }
void r_fsd_connect(void *fsd, qstr *host, uint32_t port, uint8_t challenge)
{
    (void)host; (void)port; (void)challenge;
    refuse((char *)fsd - NM_FSD);
}
void r_voice_up(void *voice, qstr *callsign, uint8_t enable) { (void)voice; (void)callsign; (void)enable; }
void r_drop1(void *a) { (void)a; }
void r_drop2(void *a, const void *b) { (void)a; (void)b; }

void h_nm_connect(void *nm, qstr *callsign, qstr *type, qstr *selcal, uint8_t observer)
{
    g_lookup = 0;
    o_nm_connect(nm, callsign, type, selcal, observer);
    if (g_lookup && !begin(nm))
        refuse(nm);
}
void h_nm_tower(void *nm)
{
    g_lookup = 0;
    o_nm_tower(nm);
    if (g_lookup && !begin(nm))
        refuse(nm);
}
void h_dns_lookup(void *lookup) { (void)lookup; g_lookup = 1; }
void h_nm_ident(void *nm, void *pdu) { (void)nm; (void)pdu; }
/* The client's connection object is about to look up a server and connect to it. */
void h_fsd_connect(void *fsd, qstr *host, uint32_t port, uint8_t challenge)
{
    (void)host; (void)port; (void)challenge;
    if (!begin((char *)fsd - NM_FSD))
        refuse((char *)fsd - NM_FSD);
}

static void gone(void)
{
    voice_offline();
    peers_stop();
    peers_reset();
}
/* The client disconnects: the user asked, it is closing, or it lost the simulator. */
void h_fsd_disconnect(void *fsd)
{
    OAN_TRY {
        if (g_state != ST_OFFLINE) {
            gone();
            if (g_sim_lost)
                oa_abandon(oan_session()); /* the same flight goes on when the simulator is back */
            else {
                oa_disconnect(oan_session());
                g_leaving = 1;
            }
            set_state(ST_OFFLINE, g_sim_lost ? T(xpilot_state_offline_simulator) : T(xpilot_state_offline));
        }
    } OAN_END;
    o_fsd_disconnect(fsd);
}
static void ready(void) /* the window may offer Connect */
{
    if (g_defaults) {
        g_defaults = 0;
        note(MSG_INFO, T(xpilot_message_default_settings));
    }
    ui_state(ST_OFFLINE, T(xpilot_state_offline));
    voice_window();
}
void life_ready(void)
{
    g_ready = 1;
    if (g_nm != NULL) /* its window has asked already */
        ready();
}
/* The toolbar's button also ends an attempt to connect, which the client itself cannot. And our main window calls this
 * when it is there, and again for a press on Connect while it does not know that the adapter is ready. */
void h_nm_disconnect(void *nm)
{
    volatile int ours = 0;
    if (!oan_enabled())
        refuse(nm);
    OAN_TRY {
        g_nm = nm;
        if (g_state == ST_OFFLINE && g_ready)
            ready();
        if (g_state == ST_CONNECTING) {
            ours = 1;
            if (!g_again) {
                oa_disconnect(oan_session());
                g_leaving = 1;
            }
            g_again = 0;
            note(MSG_INFO, T(xpilot_message_cancelled));
            set_state(ST_OFFLINE, T(xpilot_state_offline));
        }
    } OAN_END;
    if (!ours)
        o_nm_disconnect(nm);
}
void h_sim_state(void *sim, uint8_t connected) /* any thread */
{
    InterlockedExchange(&g_sim_lost, !connected);
    if (!connected) {
        own_lost();
        voice_sim_lost();
    }
    o_sim_state(sim, connected);
}
/* Gates. The client's voice is another service's, with a login of its own: that never starts. Voice of the session begins
 * when ours is there (voice.c). What its voice library has to say of itself has no purpose. */
void (*o_voice_up)(void *, qstr *, uint8_t);
void h_voice_up(void *voice, qstr *callsign, uint8_t enable)
{
    o_voice_up(voice, callsign, 0); /* only frees the callsign */
    OAN_TRY {
        voice_online(voice, enable); /* 0: tower view */
    } OAN_END;
}
void h_voice_note(void *voice, qstr *text, int32_t kind) { (void)voice; (void)text; (void)kind; }

static void online(void)
{
    qstr none;
    memset(&none, 0, sizeof none);
    set_state(ST_ONLINE, T(xpilot_state_online));
    AT(g_nm, NM_FSD + FSD_CONNECTED, uint8_t) = 1;
    f_nm_connected(g_nm);
    f_nm_login(g_nm, &none); /* starts the client's own timers; its login message is caught */
    own_online();
    peers_start();
}
static void end_session(void) /* the client's own way to end a connection, without ours above it */
{
    gone();
    o_fsd_disconnect((char *)g_nm + NM_FSD);
}
static void offline(const oa_event *ev)
{
    char text[1200], line[1200];
    char why[820];
    const char *net = network();
    xp_state was = g_state;
    if (!g_current) { /* the end of a session from before */
        g_leaving = 0;
        if (g_again) {
            g_again = 0;
            login();
        }
        return;
    }
    g_leaving = 0;
    g_current = 0;
    if (was == ST_OFFLINE)
        return;
    oan_clean_text(ev->text != NULL ? ev->text : "", why, sizeof why, 200);
    switch (ev->code) {
    case OA_OFF_REFUSED:
        if (why[0] && why[strlen(why) - 1] == '.')
            why[strlen(why) - 1] = 0;
        if (net != NULL && why[0])
            text_snprintf(text, sizeof text, T(xpilot_message_refused), net, why);
        else if (net != NULL)
            text_snprintf(text, sizeof text, T(xpilot_message_refused_no_reason), net);
        else if (why[0])
            text_snprintf(text, sizeof text, T(xpilot_message_refused_unnamed), why);
        else
            text_snprintf(text, sizeof text, T(xpilot_message_refused_unnamed_no_reason));
        text_snprintf(line, sizeof line, T(xpilot_state_offline_refused));
        break;
    case OA_OFF_UNREACHABLE:
        if (net != NULL)
            text_snprintf(text, sizeof text, T(xpilot_message_unreachable), net);
        else
            text_snprintf(text, sizeof text, T(xpilot_message_unreachable_unnamed));
        text_snprintf(line, sizeof line, T(xpilot_state_offline_unreachable));
        break;
    case OA_OFF_KILLED:
        (void)snprintf(text, sizeof text, "%s", why);
        if (why[0])
            text_snprintf(line, sizeof line, T(xpilot_state_offline_removed), why);
        else
            text_snprintf(line, sizeof line, T(xpilot_state_offline_removed_no_reason));
        break;
    case OA_OFF_REQUESTED:
        text[0] = 0;
        text_snprintf(line, sizeof line, T(xpilot_state_offline));
        break;
    default:
        if (why[0])
            text_snprintf(text, sizeof text, T(xpilot_message_ended), why);
        else
            text_snprintf(text, sizeof text, T(xpilot_message_ended_no_reason));
        text_snprintf(line, sizeof line, T(xpilot_state_offline_ended));
    }
    if (was != ST_CONNECTING) {
        if (ev->code == OA_OFF_KILLED) { /* makes the client say it was disconnected by force, and why */
            pdu_text k;
            memset(&k, 0, sizeof k);
            k.b.from = qs("SERVER");
            k.b.to = qs(g_callsign);
            k.text = qs(text);
            f_nm_kill(g_nm, &k);
        } else if (text[0])
            note(MSG_ERROR, text);
        g_state = ST_OFFLINE;
        end_session();
    } else if (text[0])
        note(MSG_ERROR, text);
    set_state(ST_OFFLINE, line);
}

void life_event(const oa_event *ev)
{
    switch (ev->type) {
    case OA_EV_CONNECTING:
        g_current = 1;
        return;
    case OA_EV_ONLINE:
        if (g_state == ST_OFFLINE || g_nm == NULL)
            return; /* cancelled just now */
        g_current = 1;
        if (g_state == ST_CONNECTING)
            online();
        else
            set_state(ST_ONLINE, T(xpilot_state_online));
        return;
    case OA_EV_RECONNECTING:
        voice_lost();
        if (g_state == ST_ONLINE)
            set_state(ST_RECONNECTING, T(xpilot_state_reconnecting));
        return;
    case OA_EV_OFFLINE:
        offline(ev);
        return;
    default:
        return;
    }
}
/* The adapter is off: no session is left, so neither may the client think there is one, if it was told so. */
void life_ended(void)
{
#ifdef XP_FAULT_TEST
    if (fault_is("quiet")) /* as if the window could not be told: the gates have to hold by themselves */
        return;
#endif
    if (g_nm != NULL && (g_state == ST_ONLINE || g_state == ST_RECONNECTING))
        end_session();
}
void life_refused(void)
{
    g_state = ST_OFFLINE;
#ifdef XP_FAULT_TEST
    if (fault_is("quiet"))
        return;
#endif
    if (g_nm != NULL) /* or its window is not there yet and asks for itself (h_nm_disconnect) */
        refuse(g_nm);
}

#ifdef XP_FAULT_TEST
int fault_is(const char *moment)
{
    char want[32];
    return GetEnvironmentVariableA("OPENFSD_XP_FAULT", want, sizeof want) != 0 && strcmp(want, moment) == 0;
}
void fault_at(const char *moment)
{
    if (fault_is(moment)) {
        oan_log("test build: a fault, %s", moment);
        *(volatile int *)16 = 1;
    }
}
#endif
