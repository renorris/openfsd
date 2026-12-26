/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A client's row on the launcher, decided (clistat.h). */
#include "gui/clistat.h"

#include <string.h>

#include "core/json.h"
#include "core/slice.h"
#include "gui/model.h"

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
        memcpy(out, unreadable, strlen(unreadable) + 1u);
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
        say(&t[k], f->error, "It stopped with an error.");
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

/* "vPilot 3.12.1", or the name alone */
static void named(gm_str *s, const gcs_in *in)
{
    gm_str_puts(s, in->a->name);
    if (in->version[0]) {
        gm_str_putc(s, ' ');
        gm_str_puts(s, in->version);
    }
}

/* "3.12.1 3.12.2" as "3.12.1 and 3.12.2" */
void gcs_versions(gm_str *s, const char *list)
{
    size_t left = 0, i;
    const char *p;
    for (p = list; *p;) {
        size_t n = strcspn(p, " ");
        left += n > 0;
        p += n;
        while (*p == ' ')
            p++;
    }
    for (i = 0, p = list; *p; i++) {
        size_t n = strcspn(p, " ");
        if (i > 0)
            gm_str_puts(s, i + 1u == left ? " and " : ", ");
        gm_str_putn(s, p, n);
        p += n;
        while (*p == ' ')
            p++;
    }
}

static void unsupported(gm_str *s, const gcs_in *in, const char *said)
{
    static const char more[] = "A new adapter installs by itself as soon as there is one.";
    if (in->version[0] && in->supports[0] && gad_version_listed(in->version, in->supports) && !in->looking) {
        /* the right version, but not the file its makers publish: patched for an
           older openfsd server, most likely */
        gm_str_puts(s, "This copy of ");
        gm_str_puts(s, in->a->name);
        gm_str_puts(s, " has been changed, and openfsd starts only the original: install ");
        named(s, in);
        gm_str_puts(s, " again from its own website");
        return;
    }
    if (said[0]) { /* the adapter's own words: they may say where to get a version that works */
        gm_str_puts(s, said);
        if (in->looking || strstr(said, "by itself") == NULL) { /* some end with that themselves */
            gm_str_putc(s, ' ');
            gm_str_puts(s, in->looking ? "Looking for a newer adapter\xe2\x80\xa6" : more);
        }
        return;
    }
    named(s, in);
    gm_str_puts(s, " is not supported yet");
    if (in->supports[0]) {
        gm_str_puts(s, ": openfsd works with ");
        gm_str_puts(s, in->a->name);
        gm_str_putc(s, ' ');
        gcs_versions(s, in->supports);
    }
    gm_str_puts(s, ". ");
    gm_str_puts(s, in->looking ? "Looking for a newer adapter\xe2\x80\xa6" : more);
}

int gcs_live(const gcs_file *f, int proc)
{
    return f->have && !f->stopped && (f->age <= GCS_STALE_S || (f->preparing && proc));
}

size_t gcs_args(const char **argv, size_t cap, const gset_net *n, const char *cid, const char *state,
                const char *network, const char *client_dir, const char *voice)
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

static void starting(const gcs_in *in, gcs_out *out, gm_str *s)
{
    out->state = GCS_STARTING;
    gm_str_puts(s, "Starting ");
    gm_str_puts(s, in->a->name);
    gm_str_puts(s, "\xe2\x80\xa6");
    if (in->since_start >= GCS_SLOW_S)
        gm_str_puts(s, " The first start can take longer.");
}

/* What there is to say about voice, after "Online as EIN123". */
static void voice_words(const gcs_file *f, gcs_out *out, gm_str *s)
{
    switch (f->voice) {
    case GCS_VOICE_NONE: gm_str_puts(s, ". This network has no voice"); break;
    case GCS_VOICE_ELSEWHERE:
        gm_str_puts(s, ". Another program here has the voice of this account: close it to use voice in this one");
        out->warn = 1;
        break;
    case GCS_VOICE_LISTEN: gm_str_puts(s, ". Voice: you hear others, and can talk once your position is known"); break;
    case GCS_VOICE_READY: gm_str_puts(s, ", with voice"); break;
    case GCS_VOICE_MUTED:
        gm_str_puts(s, ". A supervisor has muted you: you hear others, they do not hear you");
        out->warn = 1;
        break;
    case GCS_VOICE_CUT:
        gm_str_puts(s, ". You talked for too long: let go of the key and press it again");
        out->warn = 1;
        break;
    default: return;
    }
    if (f->voice >= GCS_VOICE_LISTEN && f->voice_error[0]) {
        gm_str_puts(s, ". ");
        gm_str_puts(s, f->voice_error);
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
    gm_str s, b;

    memset(out, 0, sizeof *out);
    gm_str_init(&s, out->text, sizeof out->text);
    gm_str_init(&b, out->button, sizeof out->button);
    gm_str_puts(&b, in->a->kind == GAD_ATC ? "Control with " : "Fly with ");
    gm_str_puts(&b, name);

    if (f->preparing && !f->online && gcs_live(f, in->alive)) {
        out->state = GCS_PREPARING;
        if (f->message[0]) {
            gm_str_puts(&s, f->message);
        } else {
            gm_str_puts(&s, "Finish the set-up of ");
            gm_str_puts(&s, name);
            gm_str_puts(&s, " that is open: it starts after that");
        }
        return;
    }
    if (fresh && f->error[0] && !f->online && !f->reconnecting && !f->client_connected) {
        out->state = GCS_FAILED; /* open, and only closing it or connecting there helps: no button */
        gm_str_puts(&s, f->error);
        return;
    }
    /* its adapter runs, but there is nothing to press Connect in yet */
    if (fresh && !f->online && !f->reconnecting && !f->client_connected && mine && in->no_window &&
        in->since_start < GCS_START_S) {
        starting(in, out, &s);
        return;
    }
    if (fresh) {
        if (f->online) {
            out->state = GCS_ONLINE;
            gm_str_puts(&s, "Online");
            if (f->callsign[0]) {
                gm_str_puts(&s, " as ");
                gm_str_text(&s, f->callsign, strlen(f->callsign));
            }
        } else {
            out->state = GCS_RUNNING;
            if (f->reconnecting) {
                gm_str_puts(&s, "Reconnecting\xe2\x80\xa6");
            } else if (f->client_connected) {
                gm_str_puts(&s, "Signing in\xe2\x80\xa6");
            } else {
                gm_str_puts(&s, name);
                gm_str_puts(&s, in->a->kind == GAD_ATC ? " is open: choose your position there and connect"
                                                       : " is open: press Connect there");
            }
        }
        if (in->on[0]) {
            gm_str_puts(&s, " (on ");
            gm_str_puts(&s, in->on);
            gm_str_putc(&s, ')');
        }
        if (f->online)
            voice_words(f, out, &s);
        return;
    }
    if (in->working) {
        out->state = GCS_WORKING;
        gm_str_puts(&s, "Getting the ");
        gm_str_puts(&s, name);
        gm_str_puts(&s, " adapter\xe2\x80\xa6");
        if (in->percent > 0) {
            gm_str_putc(&s, ' ');
            gm_str_u64(&s, (uint64_t)in->percent);
            gm_str_putc(&s, '%');
        }
        return;
    }
    /* it has said why it ends, and which kind of end that is comes a moment later: its exit code */
    if (mine && ended && in->alive && !in->seen && f->error[0] && f->age <= GCS_END_S) {
        starting(in, out, &s);
        return;
    }
    /* its program may end at once and leave the status to the adapter in the client */
    if (mine && !ended && !in->seen && in->exit_code <= 0 && in->since_start < GCS_START_S) {
        starting(in, out, &s);
        return;
    }
    if (mine && !ended && in->alive) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        gm_str_puts(&s, name);
        gm_str_puts(&s, in->seen ? " does not answer" : " has not started yet: close it and try again if it hangs");
        return;
    }
    if (!in->found) {
        out->state = GCS_ABSENT;
        gm_str_puts(&s, "Not found on this computer");
        return;
    }
    /* once it ran, the exit code is the client's own and says nothing here */
    if (mine && !in->seen && in->exit_code == GCS_EXIT_UNSUPPORTED) {
        out->state = GCS_UNSUPPORTED;
        out->enabled = !in->looking;
        unsupported(&s, in, ended ? f->error : "");
        return;
    }
    if (in->why[0]) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        gm_str_puts(&s, "Couldn't get the ");
        gm_str_puts(&s, name);
        gm_str_puts(&s, " adapter: ");
        gm_str_puts(&s, in->why);
        return;
    }
    if (ended && f->error[0] && f->age <= GCS_FRESH_ERR_S) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        gm_str_puts(&s, f->error);
        return;
    }
    if (mine && !in->seen && in->exit_code > 0) {
        out->state = GCS_FAILED;
        out->enabled = 1;
        gm_str_puts(&s, name);
        gm_str_puts(&s, " did not start (the adapter ended with code ");
        gm_str_u64(&s, (uint64_t)in->exit_code);
        gm_str_putc(&s, ')');
        return;
    }
    if (in->installed[0] == '\0') {
        if (in->listed == GCS_LIST_NO) {
            out->state = GCS_NONE;
            gm_str_puts(&s, name);
            gm_str_puts(&s, in->windows ? " is not supported yet" : " is not supported on this kind of computer yet");
            return;
        }
    }
    out->state = GCS_READY;
    out->enabled = 1;
    if (!gad_version_listed(in->version, in->supports)) {
        named(&s, in);
        gm_str_puts(&s, " may not work yet: openfsd knows ");
        gm_str_puts(&s, name);
        gm_str_putc(&s, ' ');
        gcs_versions(&s, in->supports);
    } else if (mine && !in->alive) {
        gm_str_puts(&s, name);
        gm_str_puts(&s, " closed");
    }
}
