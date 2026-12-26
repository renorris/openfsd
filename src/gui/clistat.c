/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A client's row on the launcher, decided (clistat.h). */
#include "gui/clistat.h"

#include <string.h>

#include "core/json.h"
#include "core/slice.h"
#include "gui/model.h"
#include "text/gui.h"

/* The bytes of the character at p, or 0: not UTF-8. */
static size_t char_len(const unsigned char *p)
{
    size_t m = p[0] < 0x80u ? 1u : p[0] < 0xc2u ? 0u : p[0] < 0xe0u ? 2u : p[0] < 0xf0u ? 3u : p[0] < 0xf5u ? 4u : 0u, k;
    for (k = 1; k < m; k++)
        if ((p[k] & 0xc0u) != 0x80u) /* the final 0 too */
            return 0;
    return m;
}

/* What an adapter says, as one line of plain text, cut at the end of a
 * character. */
static void say(const json_tok *t, char out[GCS_SAY_MAX], const char *unreadable)
{
    char z[4096]; /* as long as a whole status file */
    const unsigned char *p = (const unsigned char *)z;
    size_t n = 0, m;
    if (json_string(t, z, sizeof z) != 0) {
        text_snprintf(out, GCS_SAY_MAX, "%s", unreadable);
        return;
    }
    for (; *p; p += m > 0 ? m : 1u) {
        m = char_len(p);
        if (m == 0)
            continue;
        if (*p <= 0x20u || *p == 0x7fu || (*p == 0xc2u && p[1] < 0xa0u)) { /* controls and spaces: one space */
            if (n > 0 && out[n - 1u] != ' ' && n + 4u < GCS_SAY_MAX)
                out[n++] = ' ';
            continue;
        }
        if (n + m + 4u > GCS_SAY_MAX) {
            memcpy(out + n, "...", 3u);
            n += 3u;
            break;
        }
        memcpy(out + n, p, m);
        n += m;
    }
    while (n > 0 && out[n - 1u] == ' ')
        n--;
    out[n] = '\0';
}

int gcs_parse(gcs_file *f, const char *text, size_t n)
{
    json_tok t[64];
    int nt = json_parse(slice_make(text, n), t, (int)(sizeof t / sizeof t[0])), k;
    double age = f->age;
    memset(f, 0, sizeof *f);
    f->age = age;
    if (nt <= 0 || t[0].kind != JSON_OBJECT)
        return -1;
    f->have = 1;
    f->updates_told = -1;
    if ((k = json_get(t, 0, "client_connected")) >= 0)
        (void)json_bool(&t[k], &f->client_connected);
    if ((k = json_get(t, 0, "online")) >= 0)
        (void)json_bool(&t[k], &f->online);
    if ((k = json_get(t, 0, "reconnecting")) >= 0)
        (void)json_bool(&t[k], &f->reconnecting);
    if ((k = json_get(t, 0, "stopped")) >= 0)
        (void)json_bool(&t[k], &f->stopped);
    if ((k = json_get(t, 0, "callsign")) >= 0 && json_string(&t[k], f->callsign, sizeof f->callsign) != 0)
        f->callsign[0] = '\0';
    if ((k = json_get(t, 0, "error")) >= 0)
        say(&t[k], f->error, T(gui_clients_error_unreadable));
    if ((k = json_get(t, 0, "updates_told")) >= 0 && json_bool(&t[k], &f->updates_told) != 0)
        f->updates_told = -1;
    if ((k = json_get(t, 0, "preparing")) >= 0)
        (void)json_bool(&t[k], &f->preparing);
    if ((k = json_get(t, 0, "message")) >= 0)
        say(&t[k], f->message, "");
    if ((k = json_get(t, 0, "voice")) >= 0) {
        static const char *const words[] = {"off", "offline", "none", "elsewhere", "listen", "ready", "muted", "cut"};
        char w[16];
        size_t i;
        for (i = 0; json_string(&t[k], w, sizeof w) == 0 && i < sizeof words / sizeof words[0]; i++)
            if (strcmp(w, words[i]) == 0)
                f->voice = (int)i;
    }
    if ((k = json_get(t, 0, "voice_error")) >= 0)
        say(&t[k], f->voice_error, "");
    return 0;
}

#define NAMED_MAX 128u
/* "vPilot 3.12.1", or the name alone */
static const char *named(const gcs_in *in, char out[NAMED_MAX])
{
    if (in->version[0])
        text_snprintf(out, NAMED_MAX, "%s %s", in->a->name, in->version);
    else
        text_snprintf(out, NAMED_MAX, "%s", in->a->name);
    return out;
}

/* "3.12.1 3.12.2" as "3.12.1 and 3.12.2" */
void gcs_versions(const char *list, char out[GCS_VERSIONS_MAX])
{
    char so_far[GCS_VERSIONS_MAX], one[64];
    const char *p = list;
    int i;
    out[0] = '\0';
    while (*p == ' ')
        p++;
    for (i = 0; *p; i++) {
        size_t n = strcspn(p, " "), k = n < sizeof one ? n : sizeof one - 1u;
        memcpy(one, p, k);
        one[k] = '\0';
        p += n;
        while (*p == ' ')
            p++;
        memcpy(so_far, out, sizeof so_far);
        if (i == 0)
            text_snprintf(out, GCS_VERSIONS_MAX, "%s", one);
        else
            text_snprintf(out, GCS_VERSIONS_MAX, *p ? T(gui_clients_list_more) : T(gui_clients_list_and), so_far, one);
    }
}

/* said: the adapter's own words, or "" */
static void unsupported(gcs_out *out, const gcs_in *in, const char *said)
{
    const char *more = in->looking ? T(gui_clients_looking) : T(gui_clients_adapter_comes);
    char client[NAMED_MAX], versions[GCS_VERSIONS_MAX];
    size_t n;
    if (in->version[0] && in->supports[0] && gad_version_listed(in->version, in->supports) && !in->looking) {
        /* the right version, but not the file its makers publish: patched for an
           older openfsd server, most likely */
        text_snprintf(out->text, sizeof out->text, T(gui_clients_changed), in->a->name, named(in, client));
        return;
    }
    if (said[0]) { /* they may say where to get a version that works */
        int told = in->file.updates_told >= 0 ? in->file.updates_told : in->a->tells_updates;
        text_snprintf(out->text, sizeof out->text, "%s", said);
        if (told && !in->looking)
            return;
    } else if (in->supports[0]) {
        gcs_versions(in->supports, versions);
        text_snprintf(out->text, sizeof out->text, T(gui_clients_unsupported_knows), named(in, client), in->a->name,
                      versions);
    } else {
        text_snprintf(out->text, sizeof out->text, T(gui_clients_unsupported), named(in, client));
    }
    n = strlen(out->text);
    text_snprintf(out->text + n, sizeof out->text - n, " %s", more);
}

int gcs_live(const gcs_file *f, int proc)
{
    return f->have && !f->stopped && (f->age <= GCS_STALE_S || (f->preparing && proc));
}

size_t gcs_args(const char **argv, size_t cap, const gset_net *n, const char *cid, const char *state,
                const char *network, const char *client_dir, const char *voice, const char *language)
{
    size_t m = 0;
    if (cap < GCS_ARGS_MAX)
        return 0;
    argv[m++] = "--headless";
    argv[m++] = "--no-dialogs";
    argv[m++] = "--join";
    argv[m++] = n->link;
    argv[m++] = "--state";
    argv[m++] = state;
    argv[m++] = "--p2p";
    argv[m++] = gset_p2p_name(n->p2p);
    if (n->p2p == V2_P2P_GROUP && n->p2p_group[0]) {
        argv[m++] = "--p2p-group";
        argv[m++] = n->p2p_group;
    }
    argv[m++] = "--cid";
    argv[m++] = cid;
    if (n->real_name[0]) {
        argv[m++] = "--name";
        argv[m++] = n->real_name;
    }
    if (network[0]) {
        argv[m++] = "--network";
        argv[m++] = network;
    }
    if (client_dir[0]) {
        argv[m++] = "--client";
        argv[m++] = client_dir;
    }
    if (voice[0]) {
        argv[m++] = "--voice";
        argv[m++] = voice;
    }
    if (language[0]) {
        argv[m++] = "--language";
        argv[m++] = language;
    }
    argv[m++] = "--password-stdin";
    argv[m] = NULL;
    return m;
}

int gcs_same_release(const char *client, const char *adapter)
{
    if (client[0] == 'v')
        client++;
    return client[0] != '\0' && strcmp(client, adapter) == 0;
}

int gcs_window_step(gcs_window *w, int found, int in_front)
{
    if (w->there || found == 0)
        return 0;
    w->there = 1;
    return found > 0 && in_front;
}

/* The row's line: a text with what is put into it, or one as it is. */
#define SAY(key, ...) text_snprintf(out->text, sizeof out->text, T(key), __VA_ARGS__)
#define SAY_AS(z) text_snprintf(out->text, sizeof out->text, "%s", (z))

static void starting(const gcs_in *in, gcs_out *out)
{
    out->state = GCS_STARTING;
    text_snprintf(out->text, sizeof out->text,
                  in->since_start >= GCS_SLOW_S ? T(gui_clients_starting_slow) : T(gui_clients_starting), in->a->name);
}

/* The client is open, and in->on is the network it is on when the page shows another. */
static void open_text(const gcs_in *in, gcs_out *out)
{
    const char *name = in->a->name, *on = in->on;
    const gcs_file *f = &in->file;
    char callsign[4u * sizeof f->callsign];
    gm_str s;
    gm_str_init(&s, callsign, sizeof callsign);
    gm_str_text(&s, f->callsign, strlen(f->callsign));
    if (f->online && f->callsign[0]) {
        if (on[0])
            SAY(gui_clients_online_as_on, callsign, on);
        else
            SAY(gui_clients_online_as, callsign);
    } else if (f->online) {
        if (on[0])
            SAY(gui_clients_online_on, on);
        else
            SAY_AS(T(gui_clients_online));
    } else if (f->reconnecting) {
        if (on[0])
            SAY(gui_clients_reconnecting_on, on);
        else
            SAY_AS(T(gui_clients_reconnecting));
    } else if (f->client_connected) {
        if (on[0])
            SAY(gui_clients_signing_in_on, on);
        else
            SAY_AS(T(gui_clients_signing_in));
    } else if (in->a->kind == GAD_ATC) {
        if (on[0])
            SAY(gui_clients_open_controller_on, name, on);
        else
            SAY(gui_clients_open_controller, name);
    } else if (on[0]) {
        SAY(gui_clients_open_pilot_on, name, on);
    } else {
        SAY(gui_clients_open_pilot, name);
    }
}

/* What there is to say about voice, after "Online as EIN123". */
static void voice_words(const gcs_file *f, gcs_out *out)
{
    char online[sizeof out->text];
    memcpy(online, out->text, sizeof online);
    switch (f->voice) {
    case GCS_VOICE_NONE: SAY(gui_clients_voice_none, online); break;
    case GCS_VOICE_ELSEWHERE: SAY(gui_clients_voice_elsewhere, online); break;
    case GCS_VOICE_LISTEN: SAY(gui_clients_voice_listen, online); break;
    case GCS_VOICE_READY: SAY(gui_clients_voice_ready, online); break;
    case GCS_VOICE_MUTED: SAY(gui_clients_voice_muted, online); break;
    case GCS_VOICE_CUT: SAY(gui_clients_voice_cut, online); break;
    default: return;
    }
    out->warn = f->voice == GCS_VOICE_ELSEWHERE || f->voice == GCS_VOICE_MUTED || f->voice == GCS_VOICE_CUT;
    if (f->voice >= GCS_VOICE_LISTEN && f->voice_error[0]) {
        memcpy(online, out->text, sizeof online);
        SAY(gui_clients_voice_error, online, f->voice_error);
        out->warn = 1;
    }
}

void gcs_decide(const gcs_in *in, gcs_out *out)
{
    const char *name = in->a->name;
    const gcs_file *f = &in->file;
    int fresh = f->have && !f->stopped && f->age <= GCS_STALE_S;
    int mine = in->since_start >= 0.0; /* started by this launcher */
    /* what a status file says about the end, unless it is from before this start */
    int ended = f->have && f->stopped && (!mine || f->age <= in->since_start + 1.0);

    memset(out, 0, sizeof *out);
    text_snprintf(out->button, sizeof out->button, in->a->kind == GAD_ATC ? T(gui_clients_control) : T(gui_clients_fly),
                  name);

    if (f->preparing && !f->online && gcs_live(f, in->alive)) {
        out->state = GCS_PREPARING;
        if (f->message[0])
            SAY_AS(f->message);
        else
            SAY(gui_clients_finish_setup, name);
        return;
    }
    if (fresh && f->error[0] && !f->online && !f->reconnecting && !f->client_connected) {
        out->state = GCS_FAILED; /* open, and only closing it or connecting there helps: no button */
        SAY_AS(f->error);
        return;
    }
    /* its adapter runs, but there is nothing to press Connect in yet */
    if (fresh && !f->online && !f->reconnecting && !f->client_connected && mine && in->no_window &&
        in->since_start < GCS_START_S) {
        starting(in, out);
        return;
    }
    if (fresh) {
        out->state = f->online ? GCS_ONLINE : GCS_RUNNING;
        open_text(in, out);
        if (f->online)
            voice_words(f, out);
        return;
    }
    if (in->working) {
        out->state = GCS_WORKING;
        if (in->percent > 0)
            SAY(gui_clients_getting_percent, name, in->percent);
        else
            SAY(gui_clients_getting, name);
        return;
    }
    /* it has said why it ends, and which kind of end that is comes a moment later: its exit code */
    if (mine && ended && in->alive && !in->seen && f->error[0] && f->age <= GCS_END_S) {
        starting(in, out);
        return;
    }
    /* its program may end at once and leave the status to the adapter in the client */
    if (mine && !ended && !in->seen && in->exit_code <= 0 && in->since_start < GCS_START_S) {
        starting(in, out);
        return;
    }
    if (mine && !ended && in->alive) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        text_snprintf(out->text, sizeof out->text,
                      in->seen ? T(gui_clients_no_answer) : T(gui_clients_not_started_yet), name);
        return;
    }
    if (!in->found) {
        out->state = GCS_ABSENT;
        SAY_AS(T(gui_clients_absent));
        return;
    }
    /* once it ran, the exit code is the client's own and says nothing here */
    if (mine && !in->seen && in->exit_code == GCS_EXIT_UNSUPPORTED) {
        out->state = GCS_UNSUPPORTED;
        out->enabled = !in->looking;
        unsupported(out, in, ended ? f->error : "");
        return;
    }
    if (in->why[0]) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        SAY(gui_clients_get_failed, name, in->why);
        return;
    }
    if (ended && f->error[0] && f->age <= GCS_FRESH_ERR_S) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        SAY_AS(f->error);
        return;
    }
    if (mine && !in->seen && in->exit_code > 0) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        SAY(gui_clients_start_failed, name, in->exit_code);
        return;
    }
    if (in->installed[0] == '\0') {
        if (in->listed == GCS_LIST_NO) {
            out->state = GCS_NONE;
            text_snprintf(out->text, sizeof out->text,
                          in->windows ? T(gui_clients_no_adapter) : T(gui_clients_no_adapter_here), name);
            return;
        }
    }
    out->state = GCS_READY;
    out->enabled = 1;
    if (!gad_version_listed(in->version, in->supports)) {
        char client[NAMED_MAX], versions[GCS_VERSIONS_MAX];
        gcs_versions(in->supports, versions);
        SAY(gui_clients_may_not_work, named(in, client), name, versions);
    } else if (mine && !in->alive) {
        SAY(gui_clients_closed, name);
    }
}
