/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox (sweatbox.h): command lines, wherever they came from, and the
 * commands that the server obeys itself. The language is sweatbox/cmd.h: a
 * callsign in front holds for the commands after it too, and the first one
 * that is refused ends the line.
 *
 * A line waits in its client's queue; each tick goes round the clients, one
 * command each, until the time for commands is used up. Who sends more than
 * their share waits longer, and nobody else does. */
#include "v2srv/sweatbox.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "fsd/server.h"

#define OUT_LINES 300u        /* of an answer to a client that shows it in a window */
#define PENDING_MAX 65536u    /* reliable bytes under way to a client: its commands wait */
#define OWN_SESSIONS 4u       /* one account opens, unless it may steer everything */
#define SKIP_MAX_S 1800
#define KM "136.975"

enum { DONE = 0, REFUSED = -1, WAIT = 1 };

typedef struct {              /* the command being obeyed */
    sbox *b;
    sb_client *c;
    const sb_ask *a;
    sb_sess *ss;              /* the session it is in, or NULL */
    uint32_t ac;              /* the simulation's number of the aircraft it is for, 0 */
    const char *cs;           /* the callsign given, "" */
    const char *arg;          /* what follows the command */
    sb_text err;              /* REFUSED: why */
} ctx;

/* ---- what a command says ---------------------------------------------------------- */

/* Lines wait in b->lines, NUL after each, until the command is over. */
static void say(sbox *b, const char *line)
{
    if (b->lines.len + strlen(line) + 1u > 65536u)
        return;
    buf_puts(&b->lines, line);
    buf_putc(&b->lines, '\0');
}

static void say_text(sbox *b, const sb_text *t)
{
    if (t->n > 0)
        say(b, t->s);
}

/* One more of a list, "Head: a, b, c": a new line when this one is full. */
static void item(sbox *b, sb_text *t, const char *head, const char *text)
{
    if (t->n > 0 && t->n + strlen(text) + 2u > SB_CHAT_WIDTH - 10u) {
        say_text(b, t);
        sbt_init(t);
    }
    if (t->n == 0)
        sbt_cat(t, head, (const char *)NULL);
    else
        sbt_cat(t, ", ", (const char *)NULL);
    sbt_cat(t, text, (const char *)NULL);
}

static int refuse(ctx *x, const char *a, const char *b, const char *c)
{
    sbt_init(&x->err);
    sbt_cat(&x->err, a, b, c, (const char *)NULL);
    return REFUSED;
}

/* The lines to whoever asked: all of them to a window, a few short ones to a
 * chat. */
static void emit(sbox *b, sb_client *c, const sb_ask *a, uint64_t plane)
{
    const char *p, *end;
    size_t shown = 0, left = 0;
    int chat = a->way != SB_WAY_V2;
    if (b->lines.len == 0)
        return;
    p = b->lines.p;
    end = p + b->lines.len;
    while (p < end) {
        size_t n = strlen(p), rows = chat ? (n + SB_CHAT_WIDTH - 1u) / SB_CHAT_WIDTH : 1u;
        if (left > 0 || shown + rows > (chat ? SB_CHAT_LINES : OUT_LINES)) {
            left++;
        } else {
            sb_reply(b, c, a, V2_SBX_R_LINE, plane, p);
            shown += rows;
        }
        p += n + 1u;
    }
    if (left > 0) {
        sb_text t;
        sbt_init(&t);
        sbt_cat(&t, "... and ", (const char *)NULL);
        sbt_num(&t, (long long)left);
        sbt_cat(&t, left == 1 ? " more line." : " more lines.", (const char *)NULL);
        sb_reply(b, c, a, V2_SBX_R_LINE, plane, t.s);
    }
    buf_reset(&b->lines);
}

void sb_answer(sbox *b, sb_client *c, const char *text)
{
    if (c->q != NULL)
        sb_reply(b, c, &c->q->ask, V2_SBX_R_LINE, 0, text);
}

/* ---- the queue ------------------------------------------------------------------------ */

int sb_submit(sbox *b, sb_client *c, const sb_ask *a, slice text)
{
    sb_line *l;
    if (b->stopping || c->nq >= SB_MAX_QUEUED || text.n > V2_SBX_LINE_MAX)
        return -1;
    l = calloc(1, sizeof *l);
    if (l == NULL || (l->text = malloc(text.n + 1u)) == NULL) {
        free(l);
        return -1;
    }
    memcpy(l->text, text.p, text.n);
    l->text[text.n] = '\0';
    l->at = l->text;
    l->ask = *a;
    if (c->qlast)
        c->qlast->next = l;
    else
        c->q = l;
    c->qlast = l;
    c->nq++;
    return 0;
}

static void line_free(sb_line *l)
{
    free(l->text);
    free(l);
}

static void line_over(sb_client *c)
{
    sb_line *l = c->q;
    if ((c->q = l->next) == NULL)
        c->qlast = NULL;
    c->nq--;
    line_free(l);
}

void sb_lines_free(sb_client *c)
{
    while (c->q != NULL)
        line_over(c);
}

static void put_doing(sb_text *t, const sbx_ac *ac);
static void put_xpdr(sb_text *t, const sbx_ac *ac);
static void put_plan(sb_text *t, const sbx_ac *ac);

/* "6000 ft", "210 kt", unless the line has it already. */
static void put_told(sb_text *t, double v, const char *unit)
{
    sb_text w;
    if (v < 0)
        return;
    sbt_init(&w);
    sbt_num(&w, (long long)(v + 0.5));
    sbt_cat(&w, unit, (const char *)NULL);
    if (strstr(t->s, w.s) == NULL)
        sbt_cat(t, ". Told ", w.s, (const char *)NULL);
}

/* "0:02:00, running" */
static void put_clock(sb_text *t, const sb_sess *ss)
{
    sbx_sim_state st;
    unsigned s;
    char d[6];
    sbx_sim_get_state(ss->sim, &st);
    s = st.elapsed_ms / 1000u;
    d[0] = (char)('0' + s / 600u % 6u);
    d[1] = (char)('0' + s / 60u % 10u);
    d[2] = ':';
    d[3] = (char)('0' + s / 10u % 6u);
    d[4] = (char)('0' + s % 10u);
    d[5] = '\0';
    sbt_num(t, (long long)(s / 3600u));
    sbt_cat(t, ":", d, st.paused ? ", paused" : ", running", (const char *)NULL);
}

/* In a chat something always comes back, or nobody could tell whether it was
 * heard. Commands that said nothing themselves are answered together, once:
 * with what the aircraft does now, or how the session is. */
static void answer_quiet(sbox *b, sb_client *c)
{
    sb_line *l = c->q;
    unsigned did = l->did;
    const sb_sess *ss = sb_sess_find(b, l->did_ss);
    const sbx_ac *ac = ss != NULL && l->did_ac != 0 ? sbx_sim_get(ss->sim, l->did_ac) : NULL;
    const sb_plane *p = ac != NULL ? sb_plane_of(ss, ac->id) : NULL;
    int said = l->said;
    sb_text t;
    l->did = l->said = 0;
    if (l->ask.way == SB_WAY_V2 || said)
        return;
    sbt_init(&t);
    if (did == 0) {
        sbt_cat(&t, "That is no command. See: help", (const char *)NULL);
    } else if (ac != NULL) {
        put_doing(&t, ac);
        if (did & SB_DID_AIR) { /* it may do something else first: roll, turn */
            put_told(&t, ac->want_alt >= 0 ? ac->want_alt : l->did_alt > 0 ? l->did_alt : -1.0, " ft");
            put_told(&t, ac->want_kt, " kt");
        }
        if (did & SB_DID_XPDR) {
            sbt_cat(&t, ". ", (const char *)NULL);
            put_xpdr(&t, ac);
        }
        if (did & SB_DID_PLAN) {
            sbt_cat(&t, ". ", (const char *)NULL);
            put_plan(&t, ac);
            if (ac->remarks[0])
                sbt_cat(&t, ". Remarks: ", ac->remarks, (const char *)NULL);
        }
    } else if (ss != NULL && l->did_ac != 0) {
        sbt_cat(&t, "Deleted.", (const char *)NULL);
    } else if (ss != NULL) {
        put_clock(&t, ss);
    } else {
        sbt_cat(&t, "Done.", (const char *)NULL);
    }
    sb_reply(b, c, &l->ask, V2_SBX_R_LINE, p != NULL && p->s != NULL ? p->s->id : 0, t.s);
    l->said = 0;
}

/* Something was done, to this aircraft (0: the session). */
static void did(sb_line *l, uint32_t ss, uint32_t ac, unsigned what)
{
    if (!l->did || ac != 0) {
        l->did_ss = ss;
        l->did_ac = ac;
    }
    l->did |= (uint8_t)(SB_DID | what);
}

/* The command the line is at was obeyed (err NULL) or not. */
static void command_over(sbox *b, sb_client *c, const char *err, uint64_t plane)
{
    sb_line *l = c->q;
    c->job = 0;
    c->wait_skip = 0;
    if (err != NULL) {
        char one[V2_SBX_LINE_MAX + 1];
        const char *p = l->at;
        unsigned left = 0;
        sb_text t;
        while (p != NULL) {
            p = sbx_cmd_split(p, one, sizeof one);
            left += one[0] != '\0';
        }
        sbt_init(&t);
        sbt_cat(&t, err, (const char *)NULL);
        if (left > 0) {
            sbt_cat(&t, " (", (const char *)NULL);
            sbt_num(&t, left);
            sbt_cat(&t, left == 1 ? " more command was not done.)" : " more commands were not done.)",
                    (const char *)NULL);
        }
        b->st.refused++;
        sb_reply(b, c, &l->ask, V2_SBX_R_ERROR, plane, t.s);
        line_over(c);
        return;
    }
    b->st.commands++;
    if (l->at == NULL) {
        answer_quiet(b, c);
        if (l->ask.way == SB_WAY_V2)
            sb_reply(b, c, &l->ask, V2_SBX_R_OK, plane, "");
        line_over(c);
    }
}

void sb_job_over(sbox *b, uint64_t client, const char *err)
{
    sb_client *c = sb_client_find(b, client);
    if (c != NULL && c->job && c->q != NULL)
        command_over(b, c, err, 0);
}

void sb_skipped(sbox *b, const sb_sess *ss)
{
    size_t i;
    for (i = 0; i < b->ncl; i++)
        if (b->cl[i]->job && b->cl[i]->wait_skip == ss->id && b->cl[i]->q != NULL)
            command_over(b, b->cl[i], NULL, 0);
}

/* ---- words ----------------------------------------------------------------------------- */

static const char *blanks(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

/* The next word into w ("" none, or too long), and what comes after it. */
static const char *word(const char *p, char *w, size_t cap)
{
    size_t n;
    p = blanks(p);
    n = strcspn(p, " \t");
    if (n < cap) {
        memcpy(w, p, n);
        w[n] = '\0';
    } else {
        w[0] = '\0';
    }
    return blanks(p + n);
}

static int has(const char *text, const char *w)
{
    size_t n = strlen(w);
    for (; *text; text++) {
        size_t i;
        for (i = 0; i < n && text[i]; i++) {
            char a = text[i], c = w[i];
            a = a >= 'A' && a <= 'Z' ? (char)(a - 'A' + 'a') : a;
            c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
            if (a != c)
                break;
        }
        if (i == n)
            return 1;
    }
    return n == 0;
}

/* "136.975", "99.99" is none: kHz, or 0. */
static uint32_t khz_of(const char *s)
{
    uint32_t v = 0;
    unsigned digits = 0, after = 0;
    int dot = 0;
    for (; *s; s++) {
        if (*s == '.' && !dot && digits == 3) {
            dot = 1;
            continue;
        }
        if (*s < '0' || *s > '9' || digits == 6)
            return 0;
        v = v * 10u + (uint32_t)(*s - '0');
        digits++;
        after += dot ? 1u : 0u;
    }
    if (digits < 4 || (!dot && digits != 6))
        return 0;
    for (; after < 3 && dot; after++)
        v *= 10u;
    return v >= 100000u && v <= 199999u ? v : 0;
}

static const char *rating_name(int r)
{
    static const char *const n[] = {"", "OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM"};
    return r > 0 && r <= SB_ADMIN ? n[r] : "?";
}

static void put_rating(sb_text *t, int r)
{
    sbt_num(t, r);
    sbt_cat(t, " (", rating_name(r), ")", (const char *)NULL);
}

/* ---- answers about what there is ---------------------------------------------------------- */

static void help_group(sbox *b, int g)
{
    char head[64];
    sb_text t;
    size_t i;
    v2s_strcpy(head, sizeof head - 2u, sbx_group_name(g));
    v2s_strcpy(head + strlen(head), 3, ": ");
    sbt_init(&t);
    for (i = 0; i < sbx_cmd_count(); i++)
        if (sbx_cmd_at(i)->group == g && !(sbx_cmd_at(i)->flags & SBX_C_HIDDEN))
            item(b, &t, head, sbx_cmd_at(i)->name);
    say_text(b, &t);
}

/* Words that name a group, by its number. */
static const char *const group_words[SBX_G_COUNT] = {
    "", "adding aircraft", "ground", "takeoff departure", "air flying", "pattern landing",
    "transponder radio xpdr", "plan flightplan", "simulation sim", "session sessions", "file files", "debugging debug"};

static int d_help(ctx *x)
{
    sbox *b = x->b;
    char w[32];
    const sbx_cmd *cmd;
    sb_text t;
    size_t n;
    int g, found = 0;
    (void)word(x->arg, w, sizeof w);
    n = strlen(w);
    if (*x->arg == '\0') {
        say(b, "Write CALLSIGN, command - here, to the aircraft, or on the session's frequency. "
               "Several with ; between them.");
        say(b, "To begin: files, then airport NAME, add i l j RUNWAY 10 or scenario NAME, and un to start.");
        say(b, "help GROUP: adding, ground, takeoff, air, pattern, radio, plan, simulation, session, files, debugging");
        say(b, "help COMMAND: what it does. For example: help taxi");
        return DONE;
    }
    if ((cmd = sbx_cmd_find(w, n)) != NULL) {
        sbt_init(&t);
        sbt_cat(&t, cmd->flags & SBX_C_AIRCRAFT ? "CALLSIGN, " : "", cmd->name, *cmd->params ? " " : "", cmd->params,
                (const char *)NULL);
        if (*cmd->aliases)
            sbt_cat(&t, "   (also: ", cmd->aliases, ")", (const char *)NULL);
        say_text(b, &t);
        say(b, cmd->help);
        sbt_init(&t);
        sbt_cat(&t, "For example: ", cmd->flags & SBX_C_AIRCRAFT ? "EIN123, " : "", cmd->example, (const char *)NULL);
        say_text(b, &t);
        found = 1;
    }
    for (g = 1; g < SBX_G_COUNT; g++) {
        const char *p = group_words[g];
        while (*p) {
            size_t k = strcspn(p, " ");
            if (k == n && sb_same_n(p, w, k) && w[k] == '\0') {
                help_group(b, g);
                found = 1;
            }
            p += k + (p[k] == ' ');
        }
    }
    return found ? DONE : refuse(x, "There is no command or group ", w[0] ? w : "of this name", ". See: help");
}

static void put_ft(sb_text *t, double ft)
{
    sbt_num(t, (long long)(ft < 0 ? ft - 0.5 : ft + 0.5));
    sbt_cat(t, " ft", (const char *)NULL);
}

/* "Departing, heading 180, 680 ft. Climb to 6000 ft" */
static void put_doing(sb_text *t, const sbx_ac *ac)
{
    sbt_cat(t, ac->status, (const char *)NULL);
    if (!ac->on_ground) {
        sbt_cat(t, ", ", (const char *)NULL);
        put_ft(t, ac->alt_ft);
    }
    if (ac->todo[0])
        sbt_cat(t, ". ", ac->todo, (const char *)NULL);
}

static int d_list(ctx *x)
{
    size_t n = sbx_sim_count(x->ss->sim), i, all = 0, shown = 0, max = x->a->way == SB_WAY_V2 ? OUT_LINES - 2u : 12u;
    char w[64];
    int next = 0;
    size_t waiting = sbx_sim_waiting(x->ss->sim, &next);
    sb_text t;
    v2s_strcpy(w, sizeof w, x->arg);
    for (i = 0; i < n; i++) {
        const sbx_ac *ac = sbx_sim_at(x->ss->sim, i);
        if (*w && !has(ac->callsign, w) && !has(ac->type, w) && !has(ac->status, w) && !has(ac->todo, w))
            continue;
        all++;
        if (shown == max)
            continue;
        shown++;
        sbt_init(&t);
        sbt_cat(&t, ac->callsign, " ", ac->type, ": ", (const char *)NULL);
        put_doing(&t, ac);
        say_text(x->b, &t);
    }
    sbt_init(&t);
    if (all > shown) {
        sbt_num(&t, (long long)(all - shown));
        sbt_cat(&t, " more. Ask with a word, such as: list hold", (const char *)NULL);
    } else if (all == 0) {
        sbt_cat(&t, *w ? "No aircraft with this word." : "No aircraft in this session.", (const char *)NULL);
    }
    if (waiting > 0 && !*w) {
        sbt_cat(&t, t.n ? " " : "", (const char *)NULL);
        sbt_num(&t, (long long)waiting);
        sbt_cat(&t, " still to come, the next in ", (const char *)NULL);
        sbt_num(&t, next);
        sbt_cat(&t, " s.", (const char *)NULL);
    }
    say_text(x->b, &t);
    return DONE;
}

static void put_mag(sb_text *t, const sbx_apt *apt, double true_deg)
{
    int h = (int)(sbx_norm360(true_deg + (apt != NULL ? apt->magvar : 0.0)) + 0.5) % 360;
    char d[4];
    if (h == 0)
        h = 360;
    d[0] = (char)('0' + h / 100);
    d[1] = (char)('0' + h / 10 % 10);
    d[2] = (char)('0' + h % 10);
    d[3] = '\0';
    sbt_cat(t, d, (const char *)NULL);
}

static void put_squawk(sb_text *t, int q)
{
    char d[5];
    d[0] = (char)('0' + q / 1000 % 10);
    d[1] = (char)('0' + q / 100 % 10);
    d[2] = (char)('0' + q / 10 % 10);
    d[3] = (char)('0' + q % 10);
    d[4] = '\0';
    sbt_cat(t, d, (const char *)NULL);
}

static void put_xpdr(sb_text *t, const sbx_ac *ac)
{
    sbt_cat(t, "Squawk ", (const char *)NULL);
    put_squawk(t, ac->squawk);
    sbt_cat(t, ac->xpdr == SBX_XPDR_STANDBY ? ", standby" : ac->xpdr == SBX_XPDR_IDENT ? ", ident" : ", mode C",
            (const char *)NULL);
}

static void put_plan(sb_text *t, const sbx_ac *ac)
{
    if (!ac->dep[0] && !ac->arr[0] && !ac->route[0]) {
        sbt_cat(t, "No flight plan", (const char *)NULL);
        return;
    }
    sbt_cat(t, ac->rules == 'I' ? "IFR " : ac->rules == 'V' ? "VFR " : ac->rules == 'D' ? "DVFR " : "SVFR ",
            ac->dep[0] ? ac->dep : "?", " to ", ac->arr[0] ? ac->arr : "?", ", ", (const char *)NULL);
    put_ft(t, ac->cruise_ft);
}

static int d_info(ctx *x)
{
    const sbx_ac *ac = sbx_sim_get(x->ss->sim, x->ac);
    const sbx_apt *apt = sbx_sim_airport(x->ss->sim);
    sbox *b = x->b;
    sb_text t;
    if (ac == NULL)
        return refuse(x, "It is not there any more.", "", "");
    sbt_init(&t);
    sbt_cat(&t, ac->callsign, " ", ac->type, ": ", ac->status, ac->todo[0] ? ". " : "", ac->todo, (const char *)NULL);
    say_text(b, &t);
    sbt_init(&t);
    if (ac->on[0])
        sbt_cat(&t, "On ", ac->on, ", ", (const char *)NULL);
    put_ft(&t, ac->alt_ft);
    sbt_cat(&t, ", heading ", (const char *)NULL);
    put_mag(&t, apt, ac->hdg);
    sbt_cat(&t, ", ", (const char *)NULL);
    sbt_num(&t, (long long)(ac->gs_kt + 0.5));
    sbt_cat(&t, " kt", (const char *)NULL);
    if (!ac->on_ground && (ac->vs_fpm > 50 || ac->vs_fpm < -50)) {
        sbt_cat(&t, ac->vs_fpm > 0 ? ", climbing " : ", descending ", (const char *)NULL);
        sbt_num(&t, (long long)(ac->vs_fpm < 0 ? -ac->vs_fpm : ac->vs_fpm));
        sbt_cat(&t, " ft/min", (const char *)NULL);
    }
    if (ac->want_hdg >= 0) {
        sbt_cat(&t, ". Told heading ", (const char *)NULL);
        sbt_num(&t, (long long)(ac->want_hdg + 0.5));
    }
    if (ac->want_alt >= 0) {
        sbt_cat(&t, ". Told ", (const char *)NULL);
        put_ft(&t, ac->want_alt);
    }
    if (ac->want_kt >= 0) {
        sbt_cat(&t, ". Told ", (const char *)NULL);
        sbt_num(&t, (long long)(ac->want_kt + 0.5));
        sbt_cat(&t, " kt", (const char *)NULL);
    }
    say_text(b, &t);
    sbt_init(&t);
    put_xpdr(&t, ac);
    sbt_cat(&t, ". ", (const char *)NULL);
    put_plan(&t, ac);
    say_text(b, &t);
    sbt_init(&t);
    if (ac->route[0])
        sbt_cat(&t, "Route: ", ac->route, (const char *)NULL);
    if (ac->remarks[0])
        sbt_cat(&t, ac->route[0] ? "  Remarks: " : "Remarks: ", ac->remarks, (const char *)NULL);
    say_text(b, &t);
    return DONE;
}

static int no_airport(ctx *x)
{
    return refuse(x, "No airport is loaded. See: files airports, then: airport NAME", "", "");
}

static int d_stands(ctx *x)
{
    const sbx_apt *apt = sbx_sim_airport(x->ss->sim);
    size_t n = sbx_sim_count(x->ss->sim), i, k, nfree = 0, ntaken = 0;
    char w[16];
    sb_text t, f;
    if (apt == NULL)
        return no_airport(x);
    (void)word(x->arg, w, sizeof w);
    if (*x->arg && !sb_same("free", w))
        return refuse(x, "Write: stands, or: stands free", "", "");
    sbt_init(&t);
    for (k = 0; k < 2; k++) { /* first who stands where, then what is free */
        sbt_init(&f);
        for (i = 0; i < apt->ns; i++) {
            const sbx_surface *s = &apt->s[i];
            const sbx_ac *on = NULL;
            size_t j;
            if (s->kind != SBX_PARKING)
                continue;
            for (j = 0; j < n && on == NULL; j++) {
                const sbx_ac *ac = sbx_sim_at(x->ss->sim, j);
                if (ac->on_ground && strcmp(ac->on, s->name) == 0)
                    on = ac;
            }
            if (k == 0 && on != NULL) {
                sb_text o;
                ntaken++;
                sbt_init(&o);
                sbt_cat(&o, s->name, " ", on->callsign, (const char *)NULL);
                if (!*w)
                    item(x->b, &f, "Taken: ", o.s);
            } else if (k == 1 && on == NULL) {
                nfree++;
                item(x->b, &f, "Free: ", s->name);
            }
        }
        say_text(x->b, &f);
    }
    if (nfree + ntaken == 0)
        say(x->b, "This airport has no stands.");
    else if (nfree == 0)
        say(x->b, "None is free.");
    return DONE;
}

static void put_session(sbox *b, const ctx *x, const sb_sess *ss)
{
    v2_sbx_session r;
    sb_text t;
    sb_session_record(b, ss, &r);
    sbt_init(&t);
    sbt_num(&t, ss->id);
    sbt_cat(&t, ": ", ss->name, r.icao[0] ? ", " : "", r.icao, ", by ", ss->owner, ", ", (const char *)NULL);
    sbt_num(&t, r.aircraft);
    sbt_cat(&t, r.aircraft == 1 ? " aircraft, " : " aircraft, ", r.paused ? "paused, " : "", (const char *)NULL);
    sbt_khz(&t, ss->khz);
    if (r.operators[0])
        sbt_cat(&t, ", with ", r.operators, (const char *)NULL);
    if (x->c->cur == ss->id)
        sbt_cat(&t, " (you are in it)", (const char *)NULL);
    say_text(b, &t);
}

static int d_sessions(ctx *x)
{
    const sb_sess *ss;
    for (ss = x->b->ss; ss; ss = ss->next)
        put_session(x->b, x, ss);
    if (x->b->ss == NULL)
        say(x->b, "No session is running. Open one: open NAME, or: airport NAME");
    return DONE;
}

static int d_who(ctx *x)
{
    v2_sbx_session r;
    sb_text t;
    sb_session_record(x->b, x->ss, &r);
    sbt_init(&t);
    sbt_cat(&t, x->ss->name, ": ", r.operators[0] ? r.operators : "nobody", ". Opened by ", x->ss->owner, ".",
            (const char *)NULL);
    if (x->ss->nallowed > 0) {
        sbt_cat(&t, " Let in: ", (const char *)NULL);
        sbt_num(&t, x->ss->nallowed);
        sbt_cat(&t, x->ss->nallowed == 1 ? " account." : " accounts.", (const char *)NULL);
    }
    say_text(x->b, &t);
    return DONE;
}

static void put_airport(sbox *b, const sb_sess *ss)
{
    const sbx_apt *apt = sbx_sim_airport(ss->sim);
    sb_text t;
    size_t i, stands = 0;
    char head[96];
    if (apt == NULL)
        return;
    v2s_strcpy(head, sizeof head, ss->airport[0] ? ss->airport : apt->icao);
    if (apt->icao[0] && !has(head, apt->icao) && strlen(head) + strlen(apt->icao) + 4u < sizeof head) {
        v2s_strcpy(head + strlen(head), sizeof head - strlen(head), " (");
        v2s_strcpy(head + strlen(head), sizeof head - strlen(head), apt->icao);
        v2s_strcpy(head + strlen(head), sizeof head - strlen(head), ")");
    }
    v2s_strcpy(head + strlen(head), sizeof head - strlen(head), ": runways ");
    sbt_init(&t);
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *s = &apt->s[i];
        if (s->kind == SBX_RUNWAY) {
            sbx_runway r;
            sb_text o;
            sbt_init(&o);
            sbt_cat(&o, s->name, "/", s->name2, (const char *)NULL);
            if (sbx_apt_runway(apt, s->name, &r) == 0) {
                sbt_cat(&o, " ", (const char *)NULL);
                put_ft(&o, r.length_ft);
            }
            item(b, &t, head, o.s);
        } else if (s->kind == SBX_PARKING) {
            stands++;
        }
    }
    if (t.n == 0) {
        head[strlen(head) - strlen(" runways ")] = '\0';
        sbt_cat(&t, head, " no runway", (const char *)NULL);
    }
    sbt_cat(&t, "; ", (const char *)NULL);
    sbt_num(&t, (long long)stands);
    sbt_cat(&t, " stands; elevation ", (const char *)NULL);
    put_ft(&t, apt->field_ft);
    say_text(b, &t);
}

static int d_files(ctx *x)
{
    sbox *b = x->b;
    char w[16];
    int only = 0, kind;
    size_t i, n = 0;
    (void)word(x->arg, w, sizeof w);
    if (*x->arg && (only = sb_kind_of(w, strlen(w))) == 0)
        return refuse(x, "Write: files airports, files scenarios, or: files saved", "", "");
    for (kind = V2_SBX_F_AIRPORT; kind <= V2_SBX_F_SAVED; kind++) {
        static const char *const head[] = {"", "Airports: ", "Scenarios: ", "Saved sessions: "};
        sb_text t;
        if (only != 0 && only != kind)
            continue;
        sbt_init(&t);
        for (i = 0; i < SB_SLOTS; i++) {
            const sb_file *f = &b->files[i];
            if (f->used != 1 || f->kind != kind)
                continue;
            n++;
            if (f->icao[0] && !has(f->name, f->icao)) {
                sb_text o;
                sbt_init(&o);
                sbt_cat(&o, f->name, " (", f->icao, ")", (const char *)NULL);
                item(b, &t, head[kind], o.s);
            } else {
                item(b, &t, head[kind], f->name);
            }
        }
        say_text(b, &t);
    }
    if (n == 0)
        say(b, only ? "There are none on this server."
                    : "There are no files on this server yet. Send some with the sweatbox window, or with put in the "
                      "terminal.");
    return DONE;
}

/* ---- sessions -------------------------------------------------------------------------------- */

static int may_open(ctx *x)
{
    const sb_sess *ss;
    unsigned n = 0;
    for (ss = x->b->ss; ss; ss = ss->next)
        n += ss->owner_cid == x->c->cid;
    if (n < OWN_SESSIONS || x->c->max_rating >= SB_SUPERVISOR)
        return 1;
    (void)refuse(x, "You have opened four sessions already. Close one first.", "", "");
    return 0;
}

static sb_sess *open_one(ctx *x, const char *name, sb_sess *made)
{
    char err[200];
    sb_sess *ss;
    if (!may_open(x)) {
        sb_sess_free(made);
        return NULL;
    }
    ss = sb_sess_open(x->b, x->c, name, made, err, sizeof err);
    if (ss == NULL) {
        (void)refuse(x, err, "", "");
        return NULL;
    }
    sb_join(x->b, x->c, ss);
    return ss;
}

static int d_open(ctx *x)
{
    sb_sess *ss;
    sb_text t;
    if (strlen(x->arg) > 32u)
        return refuse(x, "The name is too long: 32 letters at most.", "", "");
    if ((ss = open_one(x, x->arg, NULL)) == NULL)
        return REFUSED;
    sbt_init(&t);
    sbt_cat(&t, "Session ", (const char *)NULL);
    sbt_num(&t, ss->id);
    sbt_cat(&t, " is open: ", ss->name, ". Its frequency is ", (const char *)NULL);
    sbt_khz(&t, ss->khz);
    sbt_cat(&t, ". Next: airport NAME", (const char *)NULL);
    say_text(x->b, &t);
    return DONE;
}

static int d_join(ctx *x)
{
    sb_sess *ss = NULL, *s;
    int id;
    if (!*x->arg)
        return refuse(x, "Which one? Write: join NUMBER. See: sessions", "", "");
    if (slice_to_int(slice_cstr(x->arg), 1, 0x7fffffff, &id) == 0)
        ss = sb_sess_find(x->b, (uint32_t)id);
    for (s = x->b->ss; s && ss == NULL; s = s->next)
        if (sb_same(s->name, x->arg))
            ss = s;
    if (ss == NULL)
        return refuse(x, "There is no such session. See: sessions", "", "");
    if (!sb_may_steer(x->b, x->c, ss))
        return refuse(x, "This session is ", ss->owner, "'s, who can let you in with: allow YOUR-CALLSIGN");
    sb_join(x->b, x->c, ss);
    put_session(x->b, x, ss);
    return DONE;
}

static int d_leave(ctx *x)
{
    sb_join(x->b, x->c, NULL);
    return DONE;
}

static int d_close(ctx *x)
{
    sb_text t;
    if (!sb_may_close(x->c, x->ss))
        return refuse(x, "Only ", x->ss->owner, " or a supervisor can close this session. See: leave");
    sbt_init(&t);
    sbt_cat(&t, x->c->label, " closed the session.", (const char *)NULL);
    x->b->hush = x->c->id;
    sb_lib_forget(x->b, x->ss);
    sb_sess_close(x->b, x->ss, t.s);
    x->b->hush = 0;
    x->ss = NULL;
    say(x->b, "The session is closed.");
    return DONE;
}

static int d_allow(ctx *x)
{
    sbox *b = x->b;
    char w[V2_LABEL_MAX + 1];
    const v2s_sess *s;
    uint64_t id = 0;
    sb_client *o;
    unsigned i;
    sb_text t;
    if (!sb_may_close(x->c, x->ss))
        return refuse(x, "Only ", x->ss->owner, " or a supervisor can let others in.");
    (void)word(x->arg, w, sizeof w);
    if (w[0] == '\0')
        return refuse(x, "Whom? Write: allow CALLSIGN", "", "");
    for (s = b->v->all; s && id == 0; s = s->all_next)
        if (s->virt == NULL && s->state == VS_ONLINE && sb_same(s->label, w))
            id = s->id;
    if (id == 0 && (b->v->fsd == NULL || fsd_id_of(b->v->fsd, slice_cstr(w), &id) != 0))
        id = 0;
    if (id == 0 || (o = sb_client_get(b, id)) == NULL)
        return refuse(x, "Nobody called ", w, " is online.");
    if (!sb_may_operate(b, o))
        return refuse(x, "The account of ", w, " may not operate the sweatbox: its rating is too low.");
    for (i = 0; i < x->ss->nallowed && x->ss->allowed[i] != o->cid; i++) {
    }
    if (i == SB_MAX_ALLOWED)
        return refuse(x, "No more accounts can be let in.", "", "");
    if (i == x->ss->nallowed)
        x->ss->allowed[x->ss->nallowed++] = o->cid;
    x->ss->chg = ++b->seq; /* it is theirs to steer now */
    sbt_init(&t);
    sbt_cat(&t, x->c->label, " lets you into the session ", x->ss->name, ". Write: join ", (const char *)NULL);
    sbt_num(&t, x->ss->id);
    if (o->watch) {
        sb_ask a;
        memset(&a, 0, sizeof a);
        a.way = SB_WAY_V2;
        sb_reply(b, o, &a, V2_SBX_R_NOTICE, 0, t.s);
    } else {
        sb_private(b, b->desk, o->id, t.s);
    }
    sbt_init(&t);
    sbt_cat(&t, o->label, " can join now.", (const char *)NULL);
    say_text(b, &t);
    return DONE;
}

static int d_freq(ctx *x)
{
    sb_text t;
    if (*x->arg) {
        uint32_t k = sb_channel_khz(khz_of(x->arg));
        const sb_sess *s;
        if (k == 0)
            return refuse(x, "That is no frequency. Write it like this: freq " KM, "", "");
        for (s = x->b->ss; s; s = s->next)
            if (s != x->ss && s->khz == k)
                return refuse(x, "The session ", s->name, " has this frequency.");
        x->ss->khz = k;
        sb_sess_changed(x->ss);
    }
    sbt_init(&t);
    sbt_cat(&t, "This session takes commands on ", (const char *)NULL);
    sbt_khz(&t, x->ss->khz);
    sbt_cat(&t, ". Students should not have it.",
            *x->arg && (x->ss->khz < SB_FREQ_LOW_KHZ || x->ss->khz > SB_FREQ_KHZ)
                ? " Some controller clients cannot tune it: they go from 118.000 to 136.975." : "", (const char *)NULL);
    say_text(x->b, &t);
    return DONE;
}

static int d_sweatbox(ctx *x)
{
    sbox *b = x->b;
    char w[16], v[8];
    const char *rest = word(x->arg, w, sizeof w);
    sb_text t;
    int on, r;
    if (*x->arg == '\0' || sb_same("status", w)) {
        sbt_init(&t);
        sbt_cat(&t, "The sweatbox is ", b->on ? "on" : "off", (const char *)NULL);
        if (b->on) {
            sbt_cat(&t, ": ", (const char *)NULL);
            sbt_num(&t, (long long)b->nss);
            sbt_cat(&t, b->nss == 1 ? " session, " : " sessions, ", (const char *)NULL);
            sbt_num(&t, (long long)b->planes);
            sbt_cat(&t, " aircraft", (const char *)NULL);
        }
        sbt_cat(&t, ". Operators need rating ", (const char *)NULL);
        put_rating(&t, b->min_rating);
        sbt_cat(&t, " or higher.", (const char *)NULL);
        if (!b->on && x->c->max_rating >= SB_ADMIN && b->v->cfg.sweatbox == V2SRV_SBX_AUTO)
            sbt_cat(&t, " Switch it on with: sweatbox on", (const char *)NULL);
        say_text(b, &t);
        return DONE;
    }
    on = sb_same("on", w);
    if (!on && !sb_same("off", w) && !sb_same("rating", w))
        return refuse(x, "Write: sweatbox on, sweatbox off, or: sweatbox rating NUMBER", "", "");
    if (x->c->max_rating < SB_ADMIN)
        return refuse(x, "Only an administrator can change this.", "", "");
    if (sb_same("rating", w)) {
        if (slice_to_int(slice_cstr(rest), 1, SB_ADMIN, &r) != 0)
            return refuse(x, "Write a rating from 1 to 12, such as: sweatbox rating 8 (I1)", "", "");
        if (b->v->cfg.sweatbox_min_rating > 0)
            return refuse(x, "The rating is set by the server's options (--sweatbox-min-rating).", "", "");
        v[v2s_putu(v, sizeof v, 0, (unsigned long long)r, 10)] = '\0';
        x->c->job = 1;
        sb_lib_config(b, x->c, "sweatbox.min_rating", v);
        return WAIT;
    }
    if (b->v->cfg.sweatbox != V2SRV_SBX_AUTO)
        return refuse(x, "This is set by the server's options (--sweatbox).", "", "");
    x->c->job = 1;
    sb_lib_config(b, x->c, "sweatbox.enabled", on ? "1" : "0");
    return WAIT;
}

void sb_config_done(sbox *b, sb_client *c, const char *key, const char *value)
{
    sb_text t;
    sbt_init(&t);
    if (strcmp(key, "sweatbox.enabled") == 0) {
        int on = value[0] == '1';
        (void)sb_switch(b, on);
        log_info("sweatbox: switched %s by %s", on ? "on" : "off", c != NULL ? c->label : "an administrator");
        sbt_cat(&t, on ? "The sweatbox is on. Next: files, then airport NAME" : "The sweatbox is off.",
                (const char *)NULL);
    } else {
        int r;
        if (slice_to_int(slice_cstr(value), 1, SB_ADMIN, &r) != 0)
            return;
        sb_set_rating(b, r);
        log_info("sweatbox: rating to operate it set to %d by %s", r, c != NULL ? c->label : "an administrator");
        sbt_cat(&t, "Operators need rating ", (const char *)NULL);
        put_rating(&t, r);
        sbt_cat(&t, " or higher now.", (const char *)NULL);
    }
    if (c != NULL)
        sb_answer(b, c, t.s);
}

static int d_watch(ctx *x)
{
    if (x->a->way != SB_WAY_V2)
        return refuse(x, "watch is for programs. See: help", "", "");
    x->c->watch = 1;
    x->c->full = 1;
    x->c->was_may = (uint8_t)sb_may_operate(x->b, x->c);
    return DONE;
}

/* ---- files -------------------------------------------------------------------------------------- */

static int file_name(ctx *x, const char *arg, char name[V2_SBX_FILENAME_MAX + 1])
{
    if (sb_lib_name(slice_cstr(arg), name) == 0)
        return 0;
    (void)refuse(x, *arg ? "That is no name for a file: letters, digits, blanks and . _ - ( ), at most 48."
                         : "Which one? See: files", "", "");
    return -1;
}

/* Read a file for this command: it goes on in sb_load_done. */
static int load(ctx *x, int why, int kind)
{
    char name[V2_SBX_FILENAME_MAX + 1], err[200];
    if (file_name(x, x->arg, name) != 0)
        return REFUSED;
    x->c->job = 1;
    if (sb_lib_read(x->b, x->c, why, 0, kind, name, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, err, "", "");
    }
    return WAIT;
}

static int busy_airport(ctx *x, const sb_sess *ss)
{
    if (ss == NULL || sbx_sim_count(ss->sim) + sbx_sim_waiting(ss->sim, NULL) == 0)
        return 0;
    (void)refuse(x, "There are aircraft at the airport of this session. Delete them first (delall), ",
                 "or open another session.", "");
    return 1;
}

static int d_airport(ctx *x)
{
    if (*x->arg == '\0') {
        if (x->ss == NULL || sbx_sim_airport(x->ss->sim) == NULL)
            return no_airport(x);
        put_airport(x->b, x->ss);
        return DONE;
    }
    if (busy_airport(x, x->ss) || (x->ss == NULL && !may_open(x)))
        return REFUSED;
    return load(x, SB_FOR_AIRPORT, V2_SBX_F_AIRPORT);
}

static int d_scenario(ctx *x)
{
    if (x->ss == NULL && !may_open(x))
        return REFUSED;
    return load(x, SB_FOR_SCENARIO, V2_SBX_F_SCENARIO);
}

static int d_resume(ctx *x) { return may_open(x) ? load(x, SB_FOR_RESUME, V2_SBX_F_SAVED) : REFUSED; }

static int d_save(ctx *x)
{
    char name[V2_SBX_FILENAME_MAX + 1], err[200];
    buf out;
    if (sbx_sim_airport(x->ss->sim) == NULL)
        return refuse(x, "There is nothing to save yet.", "", "");
    if (file_name(x, x->arg, name) != 0)
        return REFUSED;
    buf_init(&out, V2_SBX_FILE_MAX);
    if (sbx_sim_save(x->ss->sim, &out) != 0 || out.err || out.len == 0) {
        int full = out.err;
        buf_free(&out);
        return refuse(x, full ? "The session is larger than 1 MB: it cannot be saved."
                              : "This session cannot be saved.", "", "");
    }
    x->c->job = 1;
    if (sb_lib_save(x->b, x->c, name, x->ss, out.p, out.len, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, err, "", "");
    }
    return WAIT;
}

static int d_rm(ctx *x)
{
    char w[16], name[V2_SBX_FILENAME_MAX + 1], err[200];
    const char *rest = word(x->arg, w, sizeof w);
    int kind = sb_kind_of(w, strlen(w));
    sb_file *f;
    if (kind == 0 || !*rest)
        return refuse(x, "Write: rm airport NAME, rm scenario NAME, or: rm saved NAME", "", "");
    if (file_name(x, rest, name) != 0)
        return REFUSED;
    if ((f = sb_lib_find(x->b, kind, name)) == NULL)
        return refuse(x, "There is no such file. See: files", "", "");
    if (!sb_lib_mine(x->c, f))
        return refuse(x, "Only ", f->owner, " or an administrator can delete this file.");
    x->c->job = 1;
    if (sb_lib_remove(x->b, x->c, f, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, err, "", "");
    }
    return WAIT;
}

/* Text to all operators of a session, and in the answer for the one who asked
 * if nothing else would show it to them. */
static void announce(ctx *x, const char *text, size_t n)
{
    sb_text t;
    char one[V2_SBX_LINE_MAX + 1];
    int here = x->a->way != SB_WAY_V2 || !x->c->watch;
    sb_cut(one, sizeof one, slice_make(text, n));
    sbt_init(&t);
    sbt_cat(&t, one, (const char *)NULL);
    if (t.n == 0)
        return;
    if (here) {
        say_text(x->b, &t);
        x->b->hush = x->c->id;
    }
    sb_tell(x->ss, V2_SBX_R_NOTICE, NULL, t.s);
    x->b->hush = 0;
}

static int loaded_airport(ctx *x, sb_job *j)
{
    char err[200];
    sb_sess *ss = x->ss;
    if (busy_airport(x, ss))
        return REFUSED;
    if (ss == NULL && (ss = open_one(x, j->name, NULL)) == NULL)
        return REFUSED;
    err[0] = '\0';
    if (j->made == NULL || sbx_sim_take_airport(ss->sim, j->made->sim, err, sizeof err) != 0) {
        if (x->ss == NULL)
            sb_sess_close(x->b, ss, NULL);
        return refuse(x, err[0] ? err : "This airport cannot be used.", "", "");
    }
    x->ss = ss;
    sb_sess_airport(ss, j->name, sb_blob_take(j->text, j->n));
    j->text = NULL;
    put_airport(x->b, ss);
    return DONE;
}

static int loaded_scenario(ctx *x, sb_job *j)
{
    sbox *b = x->b;
    sb_sess *ss = x->ss;
    int have = ss != NULL && sbx_sim_airport(ss->sim) != NULL, opened = 0, added;
    size_t want = sbx_air_count(&j->air), room = sb_room(b), i, k, first, waiting;
    char err[200];
    sbx_issues issues;
    sb_text t;
    if (!have && j->made == NULL) {
        if (j->air.airport[0] == '\0')
            return refuse(x, "The scenario does not say which airport it is for. Load one first: airport NAME", "", "");
        if (sb_lib_read_airport(b, j, j->air.airport, err, sizeof err) == 0)
            return WAIT;
        return refuse(x, "The scenario is for ", j->air.airport,
                      ", which is not on this server. Load an airport first, or upload it.");
    }
    if (want == 0)
        return refuse(x, "There is no aircraft in this scenario.", "", "");
    if (want > room) {
        sbt_init(&t);
        sbt_cat(&t, "The scenario has ", (const char *)NULL);
        sbt_num(&t, (long long)want);
        sbt_cat(&t, " aircraft, and this server has room for ", (const char *)NULL);
        sbt_num(&t, (long long)room);
        sbt_cat(&t, " more.", (const char *)NULL);
        return refuse(x, t.s, "", "");
    }
    if (ss == NULL) {
        if ((ss = open_one(x, j->name, NULL)) == NULL)
            return REFUSED;
        opened = 1;
    }
    x->ss = ss;
    if (!have) {
        err[0] = '\0';
        if (sbx_sim_take_airport(ss->sim, j->made->sim, err, sizeof err) != 0) {
            if (opened) {
                sb_sess_close(b, ss, NULL);
                x->ss = NULL;
            }
            return refuse(x, err[0] ? err : "Its airport cannot be used.", "", "");
        }
        sb_sess_airport(ss, j->apt_name[0] ? j->apt_name : sbx_sim_airport(ss->sim)->icao, sb_blob_take(j->apt_text, j->apt_n));
        j->apt_text = NULL;
        if (j->apt_name[0] == '\0')
            say(b, "The airport is the one in the scenario's own file.");
        put_airport(b, ss);
    } else if (j->air.airport[0] && !sb_same(j->air.airport, sbx_sim_airport(ss->sim)->icao)) {
        sbt_init(&t);
        sbt_cat(&t, "The scenario is for ", j->air.airport, ", and ", sbx_sim_airport(ss->sim)->icao, " is loaded.",
                (const char *)NULL);
        say_text(b, &t);
    }
    sbx_issues_init(&issues);
    added = sbx_sim_add_scenario(ss->sim, &j->air, &issues);
    sbt_init(&t);
    sbt_num(&t, added);
    sbt_cat(&t, " aircraft", (const char *)NULL);
    for (i = 0, k = 0, first = 0; i < j->air.n; i++)
        if (j->air.e[i].is_ac && j->air.e[i].ac.delay_s > 0)
            k++;
        else if (j->air.e[i].is_ac && j->air.e[i].ac.ncmd > 0)
            first++;
    waiting = sbx_sim_waiting(ss->sim, NULL);
    if (k > waiting)
        k = waiting; /* some were refused */
    if (k > 0) {
        sbt_cat(&t, " (", (const char *)NULL);
        sbt_num(&t, (long long)k);
        sbt_cat(&t, " come later)", (const char *)NULL);
    }
    if (sbx_sim_due(ss->sim) > 0)
        sbt_cat(&t, waiting > k ? ". Some of them appear in the next seconds" : "",
                first > 0 ? ". The first commands follow" : "", (const char *)NULL);
    sbt_cat(&t, ". It is paused; go on with: un", (const char *)NULL);
    say_text(b, &t);
    for (i = 0, k = 0; i < issues.n && k < 3u; i++)
        if (issues.v[i].severity != SBX_INFO) {
            say(b, issues.v[i].text);
            k++;
        }
    if ((size_t)(issues.errors + issues.warnings) > k) {
        sbt_init(&t);
        sbt_num(&t, issues.errors + issues.warnings - (long long)k);
        sbt_cat(&t, " more things to look at: open the scenario in the editor.", (const char *)NULL);
        say_text(b, &t);
    }
    sbx_issues_free(&issues);
    if (j->air.title[0])
        announce(x, j->air.title, strlen(j->air.title));
    if (j->air.briefing != NULL) {
        const char *p = j->air.briefing;
        for (k = 0; *p && k < 6u;) {
            size_t n = strcspn(p, "\r\n");
            if (n > 0) {
                announce(x, p, n);
                k++;
            }
            p += n + (p[n] != '\0');
        }
    }
    ss->more = 1;
    sb_sess_changed(ss);
    return DONE;
}

static int loaded_saved(ctx *x, sb_job *j)
{
    sbox *b = x->b;
    sb_sess *ss = j->made;
    size_t n = sbx_sim_count(ss->sim) + sbx_sim_waiting(ss->sim, NULL), i;
    unsigned told = 0;
    if (n > sb_room(b))
        return refuse(x, "There is no room for so many aircraft on this server now.", "", "");
    j->made = NULL;
    if ((ss = open_one(x, j->name, ss)) == NULL)
        return REFUSED;
    x->ss = ss;
    if (sbx_sim_airport(ss->sim) != NULL)
        sb_sess_airport(ss, sbx_sim_airport(ss->sim)->icao, sb_blob_take(j->apt_text, j->apt_n));
    j->apt_text = NULL;
    sbx_sim_set_paused(ss->sim, 1);
    ss->more = 1;
    put_session(b, x, ss);
    for (i = 0; i < sbx_sim_count(ss->sim); i++) {
        const char *cs = sbx_sim_at(ss->sim, i)->callsign;
        if (sb_callsign_taken(b, cs)) {
            sb_text t;
            if (++told > 3u)
                break;
            sbt_init(&t);
            sbt_cat(&t, "There is another ", cs, " on the network. Better: ", cs, ", rename ",
                    cs[0] == 'X' ? "Y" : "X", cs + 1, (const char *)NULL);
            say_text(b, &t);
        }
    }
    say(b, "It is paused; go on with: un");
    return DONE;
}

void sb_load_done(sbox *b, sb_job *j)
{
    sb_client *c = sb_client_find(b, j->client);
    uint64_t client = j->client;
    ctx x;
    int rc = REFUSED;
    if (c == NULL || !c->job || c->q == NULL || b->stopping) {
        sb_job_free(j);
        return;
    }
    memset(&x, 0, sizeof x);
    x.b = b;
    x.c = c;
    x.a = &c->q->ask;
    x.cs = x.arg = "";
    x.ss = sb_sess_find(b, c->cur);
    buf_reset(&b->lines);
    if (j->rc != 0)
        rc = refuse(&x, j->err, "", "");
    else if (!sb_may_operate(b, c))
        rc = refuse(&x, "The sweatbox was switched off.", "", "");
    else if (j->ss != 0 && c->cur != j->ss)
        rc = refuse(&x, "The session was closed.", "", "");
    else if (j->why == SB_FOR_AIRPORT)
        rc = loaded_airport(&x, j);
    else if (j->why == SB_FOR_RESUME)
        rc = loaded_saved(&x, j);
    else
        rc = loaded_scenario(&x, j);
    if (rc == WAIT)
        return; /* the job reads the airport too */
    emit(b, c, x.a, 0);
    if (rc == DONE && x.ss != NULL) {
        sb_text t;
        sbt_init(&t);
        sbt_cat(&t, j->why == SB_FOR_AIRPORT ? "airport " : j->why == SB_FOR_RESUME ? "resume " : "scenario ", j->name,
                (const char *)NULL);
        sb_echo(x.ss, c, t.s);
    }
    sb_job_free(j);
    sb_job_over(b, client, rc == DONE ? NULL : x.err.s);
}

/* ---- one command ----------------------------------------------------------------------------------- */

enum { F_ALL = 1,        /* anyone, also while it is off */
       F_SESSION = 2,    /* needs a session */
       F_ECHO = 4 };     /* the others in the session hear of it */
static const struct {
    const char *name;
    int (*fn)(ctx *x);
    int flags;
} desk[] = {
    {"help", d_help, F_ALL},         {"sweatbox", d_sweatbox, F_ALL}, {"watch", d_watch, F_ALL},
    {"list", d_list, F_SESSION},     {"info", d_info, F_SESSION},     {"stands", d_stands, F_SESSION},
    {"sessions", d_sessions, 0},     {"open", d_open, 0},             {"join", d_join, 0},
    {"leave", d_leave, F_SESSION},   {"close", d_close, F_SESSION},   {"allow", d_allow, F_SESSION | F_ECHO},
    {"who", d_who, F_SESSION},       {"freq", d_freq, F_SESSION},     {"files", d_files, 0},
    {"airport", d_airport, 0},       {"scenario", d_scenario, 0},     {"save", d_save, F_SESSION},
    {"resume", d_resume, 0},         {"rm", d_rm, 0},
};

static int may_not(ctx *x)
{
    sb_text t;
    if (!x->b->on)
        return refuse(x, "The sweatbox is off.",
                      x->c->max_rating >= SB_ADMIN ? " Switch it on with: sweatbox on"
                                                   : " An administrator can switch it on.", "");
    sbt_init(&t);
    sbt_cat(&t, "This account may not operate the sweatbox: it takes rating ", (const char *)NULL);
    put_rating(&t, x->b->min_rating);
    sbt_cat(&t, " or higher.", (const char *)NULL);
    return refuse(x, t.s, "", "");
}

static int no_session(ctx *x)
{
    return refuse(x, "You are in no session. ",
                  x->b->ss != NULL ? "Join one (sessions, then: join NUMBER) or open one (open NAME)."
                                   : "Open one: open NAME, or: airport NAME", "");
}

static void on_out(void *u, const char *line) { say(u, line); }

/* Does this only ask? Then the others need not hear of it. */
static int asks(const sbx_cmd *cmd) { return strcmp(cmd->name, "ops") == 0 || strcmp(cmd->name, "getcoords") == 0; }

static int skip(ctx *x)
{
    int s;
    sbx_sim_state st;
    if (slice_to_int(slice_cstr(x->arg), 1, SKIP_MAX_S, &s) != 0)
        return refuse(x, "Write the seconds, 1 to 1800: skip 120", "", "");
    if (x->ss->skip_steps > 0)
        return refuse(x, "It is still going forward.", "", "");
    sbx_sim_get_state(x->ss->sim, &st);
    x->ss->skip_steps = (uint32_t)s * (1000u / SBX_STEP_MS);
    x->ss->skip_unpaused = st.paused != 0;
    if (st.paused)
        sbx_sim_set_paused(x->ss->sim, 0);
    x->c->job = 1;
    x->c->wait_skip = x->ss->id;
    did(x->c->q, x->ss->id, 0, 0);
    return WAIT;
}

/* A command of the simulation's. */
static int simulate(ctx *x, const sbx_cmd *cmd, const char *line, uint64_t *plane)
{
    sb_sess *ss = x->ss;
    const sbx_ac *ac = x->ac != 0 ? sbx_sim_get(ss->sim, x->ac) : NULL;
    size_t before = sbx_sim_count(ss->sim), i, n;
    sb_plane *p;
    if (cmd->flags & SBX_C_AIRCRAFT && ac == NULL)
        return refuse(x, "Which aircraft? Put its callsign in front: EIN123, ", line, "");
    if (strcmp(cmd->name, "skip") == 0)
        return skip(x);
    if (cmd->group == SBX_G_ADD && sb_room(x->b) == 0)
        return refuse(x, "This server has no room for more aircraft now.", "", "");
    if (strcmp(cmd->name, "land") == 0 && ac->engine != 'H')
        return refuse(x, "Not a helo. To land: app RUNWAY, or fs in the pattern", "", "");
    if (strcmp(cmd->name, "say") == 0 && *x->arg != '\0') {
        char f[16];
        (void)word(x->arg, f, sizeof f);
        p = sb_plane_of(ss, x->ac);
        if ((strchr(f, '.') == NULL || khz_of(f) == 0) && p != NULL && sb_say_khz(ss, p) == 0)
            return refuse(x, "On which frequency? say 118.600 TEXT", "", "");
    }
    x->b->said_khz = 0;
    if (sbx_sim_command(ss->sim, x->ac, line, on_out, x->b) != 0) {
        /* The last line is the reason. */
        const char *q = x->b->lines.p, *last = NULL;
        size_t at = 0;
        while (at < x->b->lines.len) {
            last = q + at;
            at += strlen(last) + 1u;
        }
        (void)refuse(x, last != NULL && *last ? last : "This cannot be done now.", "", "");
        if (last != NULL)
            x->b->lines.len = (size_t)(last - q);
        return REFUSED;
    }
    ss->more = 1;
    if (strcmp(cmd->name, "back") == 0)
        for (i = 0; i < ss->npl; i++)
            ss->pl[i]->jump = 1;
    n = sbx_sim_count(ss->sim);
    if (n > before && cmd->group == SBX_G_ADD) { /* on the network at once: the answer names it */
        sb_sync(ss);
        if (n == before + 1u && (p = sb_plane_of(ss, sbx_sim_at(ss->sim, n - 1u)->id)) != NULL && p->s != NULL)
            *plane = p->s->id;
    }
    if (x->b->said_khz != 0) {
        sb_text t;
        sbt_init(&t);
        sbt_cat(&t, "Said on ", (const char *)NULL);
        sbt_khz(&t, x->b->said_khz);
        say_text(x->b, &t);
    }
    if (x->b->lines.len == 0 && x->a->way != SB_WAY_V2 && ac != NULL) {
        /* What the state of the aircraft would not tell. */
        sb_text t;
        sbt_init(&t);
        ac = sbx_sim_get(ss->sim, x->ac);
        if (ac != NULL && strcmp(cmd->name, "rename") == 0) {
            sbt_cat(&t, "The callsign is ", ac->callsign, " now.", (const char *)NULL);
        } else if (strcmp(cmd->name, "in") == 0) {
            char s[12];
            const char *what = word(x->arg, s, sizeof s);
            sbt_cat(&t, "In ", s, " s: ", what, (const char *)NULL);
        }
        say_text(x->b, &t);
    }
    return DONE;
}

/* The line's next command. Afterwards c->q may be another line, or none. */
static void one(sbox *b, sb_client *c)
{
    sb_line *l = c->q;
    char line[V2_SBX_LINE_MAX + 1], w[32], cs[V2_LABEL_MAX + 1];
    const char *rest = line;
    const sbx_cmd *cmd;
    sb_text echo;
    uint64_t plane = 0;
    uint32_t was;
    sb_plane *p;
    ctx x;
    size_t i = 0;
    int rc;
    buf_reset(&b->lines);
    memset(&x, 0, sizeof x);
    x.b = b;
    x.c = c;
    x.a = &l->ask;
    if (!l->begun) {
        l->begun = 1;
        if (l->ask.way == SB_WAY_RADIO) /* on the air: the others with this frequency hear it */
            sb_radio(b, c->id, l->ask.khz, slice_cstr(l->text), c->id);
        if (l->ask.plane != 0 && (p = sb_plane_find(b, l->ask.plane)) != NULL) {
            if (l->ask.way == SB_WAY_PLANE && c->cur != p->ss->id && sb_may_steer(b, c, p->ss))
                sb_join(b, c, p->ss);
            if (c->cur == p->ss->id) {
                l->ac = p->id;
                l->ss = c->cur;
            }
        }
    }
    l->at = sbx_cmd_split(l->at, line, sizeof line);
    if (l->ask.plane != 0 && l->ac == 0 && line[0]) {
        l->ask.plane = 0;
        command_over(b, c, "This aircraft is not in your session, or not there any more.", 0);
        return;
    }
    x.ss = sb_sess_find(b, c->cur);
    if (x.ss != NULL && !sb_may_steer(b, c, x.ss)) {
        sb_join(b, c, NULL);
        x.ss = NULL;
    }
    if (l->ss != c->cur) /* the aircraft was in another session */
        l->ac = 0;
    if (sbx_cmd_address(line, cs, sizeof cs, &rest) && sb_may_operate(b, c)) {
        const sbx_ac *ac = x.ss != NULL ? sbx_sim_find(x.ss->sim, cs) : NULL;
        l->ac = 0;
        if (ac == NULL) {
            sb_text t;
            if (x.ss == NULL) {
                (void)no_session(&x);
                command_over(b, c, x.err.s, 0);
                return;
            }
            sbt_init(&t);
            sbt_cat(&t, "There is no ", cs, " in this session.", (const char *)NULL);
            command_over(b, c, t.s, 0);
            return;
        }
        if (l->did && (l->did_ac != ac->id || l->did_ss != c->cur)) {
            answer_quiet(b, c); /* the one before it answers for itself */
            l->did_alt = 0;
        }
        l->ac = ac->id;
        l->ss = c->cur;
        if (*rest == '\0')
            did(l, c->cur, ac->id, 0); /* its name alone: what does it do? */
    }
    x.ac = l->ac;
    if (*rest == '\0') { /* nothing between two ';', or a callsign alone */
        command_over(b, c, NULL, 0);
        return;
    }
    x.arg = word(rest, w, sizeof w);
    cmd = sbx_cmd_find(w, strlen(w));
    if (cmd != NULL && strcmp(cmd->name, "go") == 0 && sb_same_n(x.arg, "around", 6)) {
        cmd = NULL; /* `go` ends a stop and go */
        v2s_strcpy(w, sizeof w, "go-around");
    }
    was = c->cur;
    if (cmd == NULL) {
        sb_text t;
        sbt_init(&t);
        if (x.ss != NULL && sbx_sim_find(x.ss->sim, w) != NULL)
            sbt_cat(&t, " For one aircraft: ", w, ", info", (const char *)NULL);
        else
            sb_hint(w, &t);
        rc = !sb_may_operate(b, c) ? may_not(&x)
                                   : refuse(&x, "Unknown command: ", w[0] ? w : "a very long word", ".");
        if (sb_may_operate(b, c))
            sbt_cat(&x.err, t.s, (const char *)NULL);
    } else if (cmd->flags & SBX_C_DESK) {
        for (i = 0; i < sizeof desk / sizeof desk[0] && strcmp(desk[i].name, cmd->name) != 0; i++) {
        }
        if (i == sizeof desk / sizeof desk[0])
            rc = refuse(&x, "This server cannot do this yet: ", cmd->name, "");
        else if (!(desk[i].flags & F_ALL) && !sb_may_operate(b, c))
            rc = may_not(&x);
        else if ((desk[i].flags & F_SESSION) && x.ss == NULL)
            rc = no_session(&x);
        else if ((cmd->flags & SBX_C_AIRCRAFT) && x.ac == 0)
            rc = refuse(&x, "Which aircraft? Put its callsign in front: EIN123, ", cmd->name, "");
        else
            rc = desk[i].fn(&x);
    } else if (!sb_may_operate(b, c)) {
        rc = may_not(&x);
    } else if (x.ss == NULL) {
        rc = no_session(&x);
    } else {
        const sbx_ac *ac = x.ac != 0 ? sbx_sim_get(x.ss->sim, x.ac) : NULL;
        sbt_init(&echo);
        if (ac != NULL)
            sbt_cat(&echo, ac->callsign, ", ", (const char *)NULL);
        sbt_cat(&echo, rest, (const char *)NULL);
        p = x.ac != 0 ? sb_plane_of(x.ss, x.ac) : NULL;
        if (p != NULL && p->s != NULL)
            plane = p->s->id;
        rc = simulate(&x, cmd, rest, &plane);
        sb_sess_changed(x.ss);
        if (rc != REFUSED && !asks(cmd))
            sb_echo(x.ss, c, echo.s);
    }
    if (rc == WAIT) /* it ends in sb_job_over, or did so already */
        return;
    if (rc == DONE && strcmp(cmd->name, "cm") == 0)
        (void)slice_to_int(slice_cstr(x.arg), 1, 60000, &l->did_alt); /* on the runway it only makes a note */
    if (rc == DONE)
        did(l, c->cur, cmd->flags & SBX_C_AIRCRAFT || strcmp(cmd->name, "in") == 0 ? x.ac : 0,
            cmd->group == SBX_G_XPDR && strcmp(cmd->name, "say") != 0 ? SB_DID_XPDR
            : cmd->group == SBX_G_PLAN ? SB_DID_PLAN : cmd->group == SBX_G_AIR ? SB_DID_AIR : 0);
    if (rc == DONE && cmd != NULL && (cmd->flags & SBX_C_DESK) && (desk[i].flags & F_ECHO) && c->cur == was &&
        x.ss != NULL)
        sb_echo(x.ss, c, rest);
    emit(b, c, &l->ask, plane);
    command_over(b, c, rc == DONE ? NULL : x.err.s, plane);
}

void sb_commands(sbox *b)
{
    long long t0 = loop_now_us(), t1;
    size_t i;
    int again = 1;
    sb_accounts_refill(b);
    while (again) {
        again = 0;
        for (i = 0; i < b->ncl; i++) {
            sb_client *c = b->cl[(b->turn + i) % b->ncl];
            sb_account *a = c->acct;
            const v2s_sess *s;
            long long before;
            if (c->q == NULL || c->job || a->cmd_us <= 0.0 || a->cmd_n < 1.0)
                continue;
            if (c->v2 && ((s = v2s_find(b->v, c->id)) == NULL || !v2s_online(s) ||
                          tp_conn_stream_pending(s->conn) > PENDING_MAX))
                continue;
            before = loop_now_us();
            one(b, c);
            t1 = loop_now_us();
            a->cmd_us -= (double)(t1 - before);
            if (a->cmd_us < -SB_CMD_US_BURST) /* the machine stood still: nobody's doing */
                a->cmd_us = -SB_CMD_US_BURST;
            a->cmd_n -= 1.0;
            again = 1;
            if (t1 - t0 >= SB_CMD_BUDGET_US) {
                b->turn = b->ncl > 0 ? (b->turn + i + 1u) % b->ncl : 0;
                return;
            }
        }
    }
    if (b->ncl > 0)
        b->turn = (b->turn + 1u) % b->ncl;
}
