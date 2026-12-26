/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What swift's gates do once the adapter is off, whatever the reason, for the rest of the process's life ("Gates and
 * passes" in client.h). swift was started for an openfsd network: its own server list, the user's saved account and
 * VATSIM's feeds stay out of reach. Nothing here uses the session or what the glue remembers. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "sw_glue.h"
#include "sw_targets.h"
#include "text/swift.h"

extern sw_fns sw_real;

/* Every way to connect asks this first. swift shows the text itself, as an error. */
sw_bool rf_h_can_connect(const sw_server *s, sw_str *message, int timeout)
{
    (void)s;
    (void)timeout;
    oan_log(TE(swift_log_refused));
    OAN_TRY_ALWAYS {
        sw_str why;
        if (message != NULL) {
            (void)sw_qs(&why, oan_refusal());
            sw.q_str_dtor(message);
            *message = why; /* the string moves: nothing is left to destroy */
        }
    } OAN_END;
    return 0;
}

/* The login page must not be there: somebody could type the password of another network into it. */
void rf_h_login_ui(void *page)
{
    sw_real.h_login_ui(page);
    OAN_TRY_ALWAYS {
        sw_ui_close_login(page);
    } OAN_END;
}

void rf_h_initiate(void *nc, void **socket, const sw_str *host)
{
    (void)nc;
    (void)host;
    OAN_TRY_ALWAYS {
        sw_let_go(socket);
    } OAN_END;
}

void rf_h_line(void *nc, const sw_str *line)
{
    (void)nc;
    (void)line;
}

/* swift takes it for a voice server that does not answer, and stays without voice. */
sw_bool rf_v_login(void *audio)
{
    (void)audio;
    return 0;
}

void rf_v_connect(void *vc, const sw_str *id, const sw_str *password, const sw_str *callsign, const sw_str *client)
{
    (void)vc;
    (void)id;
    (void)password;
    (void)callsign;
    (void)client;
}

sw_server *rf_h_last_server(const void *self, sw_server *ret) { (void)self; return sw_our_server(ret); }
sw_server *rf_h_last_vatsim(const void *self, sw_server *ret) { (void)self; return sw_our_server(ret); }
sw_server *rf_h_cur_server(const void *self, sw_server *ret) { (void)self; return sw_our_server(ret); }
sw_user *rf_h_form_user(const void *self, sw_user *ret) { (void)self; return sw_our_user(ret); }

/* "saved" */
sw_msg *rf_h_set_last(void *self, sw_msg *ret, const sw_server *s)
{
    (void)self;
    (void)s;
    (void)sw.msg_ctor(ret);
    return ret;
}
sw_msg *rf_h_set_vatsim(void *self, sw_msg *ret, const sw_server *s) { return rf_h_set_last(self, ret, s); }

sw_bool rf_h_vatsim_tab(const void *self) { (void)self; return 0; }
void rf_h_crash_user(void *self, const sw_str *who) { (void)self; (void)who; }

void rf_h_plan_user(void *self, const sw_user *saved)
{
    sw_user ours;
    (void)saved;
    sw_our_user(&ours);
    sw_real.h_plan_user(self, &ours);
    sw.user_dtor(&ours);
}

/* The object must exist: swift reads its own project's data with it. */
void *rf_h_webdata(void *self, uint32_t readers, const void *config, void *owner)
{
    return sw_real.h_webdata(self, readers & ~SW_VATSIM_READERS, config, owner);
}

void rf_h_version_list(void *app) { (void)app; }

void rf_h_new_version(void *app, sw_bool only_if_new)
{
    (void)app;
    if (!only_if_new)
        OAN_TRY_ALWAYS {
            sw_say(SW_SAY_ERROR, oan_refusal());
        } OAN_END;
}
