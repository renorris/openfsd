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

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "fsd/server.h"
#include "text/server.h"

#define OUT_LINES 300u        /* of an answer to a client that shows it in a window */
#define PENDING_MAX 65536u    /* reliable bytes under way to a client: its commands wait */
#define OWN_SESSIONS 4u       /* one account opens, unless it may steer everything */
#define SKIP_MAX_S 1800

enum { DONE = 0, REFUSED = -1, WAIT = 1 };

typedef struct {              /* the command being obeyed */
    sbox *b;
    sb_client *c;
    text_lang lang;           /* c's */
    const sb_ask *a;
    sb_sess *ss;              /* the session it is in, or NULL */
    uint32_t ac;              /* the simulation's number of the aircraft it is for, 0 */
    int named;                /* and this line has its callsign, not one before */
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
        sbt_cat(t, head, " ", (const char *)NULL);
    else
        sbt_cat(t, ", ", (const char *)NULL);
    sbt_cat(t, text, (const char *)NULL);
}

/* One more statement about the same thing: "Taxiing. Squawk 3401, mode C". */
static void state(sb_text *t, text_lang lang, const char *next)
{
    sb_text before = *t;
    sbt_init(t);
    if (before.n > 0)
        sbt_put(t, TL(lang, server_sweatbox_answer_sentences), before.s, next);
    else
        sbt_cat(t, next, (const char *)NULL);
}

/* One more whole sentence. */
static void sentence(sb_text *t, const char *text) { sbt_cat(t, t->n > 0 ? " " : "", text, (const char *)NULL); }

static int refuse(ctx *x, const char *fmt, ...) TEXT_PRINTF(2, 3);
static int refuse(ctx *x, const char *fmt, ...)
{
    va_list ap;
    sbt_init(&x->err);
    va_start(ap, fmt);
    sbt_vput(&x->err, fmt, ap);
    va_end(ap);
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
        sbt_put(&t, TNL(c->lang, server_sweatbox_answer_more_lines, left), (unsigned)left);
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

/* The command `find` does not wait behind the others: a program sends it while somebody types. 0: this is another one. */
static int finds(sbox *b, sb_client *c, const sb_ask *a, slice text)
{
    char what[80];
    if (a->way != SB_WAY_V2 || !c->airports || text.n < 6u || !sb_same_n(text.p, "find ", 5) || !sb_may_operate(b, c))
        return 0;
    sb_cut(what, sizeof what, slice_drop(text, 5));
    if (sb_apt_find(b, c, a->id, what) != 0)
        sb_reply(b, c, a, V2_SBX_R_ERROR, 0, TL(c->lang, server_sweatbox_queue_full));
    return 1;
}

int sb_submit(sbox *b, sb_client *c, const sb_ask *a, slice text)
{
    sb_line *l;
    if (!b->stopping && finds(b, c, a, text))
        return 0;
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

static void put_doing(sb_text *t, text_lang lang, const sbx_ac *ac);
static void put_told(sb_text *t, text_lang lang, double heading, double ft, double kt);
static void put_xpdr(sb_text *t, text_lang lang, const sbx_ac *ac);
static void put_plan(sb_text *t, text_lang lang, const sbx_ac *ac);
static void put_remarks(sb_text *t, text_lang lang, const sbx_ac *ac);
static int whole(double v) { return (int)(v < 0 ? v - 0.5 : v + 0.5); }

/* "0:02:00, running" */
static void put_clock(sb_text *t, text_lang lang, const sb_sess *ss)
{
    sbx_sim_state st;
    unsigned s;
    char d[24];
    sbx_sim_get_state(ss->sim, &st);
    s = st.elapsed_ms / 1000u;
    text_snprintf(d, sizeof d, "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
    sbt_put(t, st.paused ? TL(lang, server_sweatbox_answer_clock_paused) : TL(lang, server_sweatbox_answer_clock_running), d);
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
    text_lang lang = c->lang;
    sb_text t;
    l->did = l->said = 0;
    if (l->ask.way == SB_WAY_V2 || said)
        return;
    sbt_init(&t);
    if (did == 0) {
        sbt_put(&t, "%s", TL(lang, server_sweatbox_answer_no_command));
    } else if (ac != NULL) {
        put_doing(&t, lang, ac);
        if (did & SB_DID_AIR && !ac->todo_told) { /* it may do something else first: roll, turn */
            double ft = ac->want_alt >= 0 ? ac->want_alt : l->did_alt > 0 ? l->did_alt : -1.0;
            if (!ac->on_ground && whole(ft) == whole(ac->alt_ft))
                ft = -1.0; /* it is there, and the line says so */
            put_told(&t, lang, -1.0, ft, ac->want_kt);
        }
        if (did & SB_DID_XPDR)
            put_xpdr(&t, lang, ac);
        if (did & SB_DID_PLAN) {
            put_plan(&t, lang, ac);
            put_remarks(&t, lang, ac);
        }
    } else if (ss != NULL && l->did_ac != 0) {
        sbt_put(&t, "%s", TL(lang, server_sweatbox_aircraft_deleted));
    } else if (ss != NULL) {
        put_clock(&t, lang, ss);
    } else {
        sbt_put(&t, "%s", TL(lang, server_sweatbox_answer_done));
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
        if (left > 0)
            sbt_put(&t, TNL(c->lang, server_sweatbox_answer_not_done, left), err, left);
        else
            sbt_cat(&t, err, (const char *)NULL);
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

/* "8 (I1)" */
typedef struct {
    char s[24];
} rating_text;
static rating_text rating_of(int r)
{
    rating_text t;
    text_snprintf(t.s, sizeof t.s, "%d (%s)", r, rating_name(r));
    return t;
}

/* ---- answers about what there is ---------------------------------------------------------- */

static void help_group(ctx *x, int g)
{
    sb_text t, head;
    size_t i;
    sbt_init(&head);
    sbt_put(&head, TL(x->lang, server_sweatbox_help_group), sbx_group_name(g, x->lang));
    sbt_init(&t);
    for (i = 0; i < sbx_cmd_count(); i++)
        if (sbx_cmd_at(i)->group == g && !(sbx_cmd_at(i)->flags & SBX_C_HIDDEN))
            item(x->b, &t, head.s, sbx_cmd_at(i)->name);
    say_text(x->b, &t);
}


static int d_help(ctx *x)
{
    sbox *b = x->b;
    char w[32];
    const sbx_cmd *cmd;
    sb_text t, usage;
    size_t n;
    int g, found = 0;
    (void)word(x->arg, w, sizeof w);
    n = strlen(w);
    if (*x->arg == '\0') {
        say(b, TL(x->lang, server_sweatbox_help_how));
        say(b, TL(x->lang, server_sweatbox_help_begin));
        say(b, TL(x->lang, server_sweatbox_help_groups));
        say(b, TL(x->lang, server_sweatbox_help_command));
        return DONE;
    }
    if ((cmd = sbx_cmd_read(x->arg, 1, NULL)) != NULL) { /* "help on course" too */
        sbt_init(&usage);
        sbt_cat(&usage, cmd->flags & SBX_C_AIRCRAFT ? "CALLSIGN, " : "", cmd->name, *cmd->params ? " " : "", cmd->params,
                (const char *)NULL);
        sbt_init(&t);
        if (*cmd->aliases)
            sbt_put(&t, TL(x->lang, server_sweatbox_help_also), usage.s, cmd->aliases);
        say_text(b, t.n > 0 ? &t : &usage);
        say(b, sbx_cmd_what(cmd, x->lang));
        sbt_init(&usage);
        sbt_cat(&usage, cmd->flags & SBX_C_AIRCRAFT ? "EIN123, " : "", cmd->example, (const char *)NULL);
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_help_example), usage.s);
        say_text(b, &t);
        found = 1;
    }
    for (g = 1; g < SBX_G_COUNT; g++) {
        const char *p = sb_group_words[g];
        while (*p) {
            size_t k = strcspn(p, " ");
            if (k == n && sb_same_n(p, w, k) && w[k] == '\0') {
                help_group(x, g);
                found = 1;
            }
            p += k + (p[k] == ' ');
        }
    }
    if (found)
        return DONE;
    return w[0] ? refuse(x, TL(x->lang, server_sweatbox_help_nothing), w)
                : refuse(x, "%s", TL(x->lang, server_sweatbox_help_nothing_long));
}

/* "Departing, heading 180, 680 ft. Climb to 6000 ft" */
static void put_doing(sb_text *t, text_lang lang, const sbx_ac *ac)
{
    if (ac->on_ground)
        sbt_cat(t, ac->status, (const char *)NULL);
    else
        sbt_put(t, TL(lang, server_sweatbox_aircraft_in_air), ac->status, whole(ac->alt_ft));
    if (ac->todo[0])
        state(t, lang, ac->todo);
}

/* What it was told to fly; below 0: nothing. */
static void put_told(sb_text *t, text_lang lang, double heading, double ft, double kt)
{
    sb_text one;
    if (heading >= 0) {
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_told_heading), whole(heading));
        state(t, lang, one.s);
    }
    if (ft >= 0) {
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_told_altitude), whole(ft));
        state(t, lang, one.s);
    }
    if (kt >= 0) {
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_told_speed), whole(kt));
        state(t, lang, one.s);
    }
}

/* How fast it flies through the air, and the wind, when somebody who looks at its ground speed would wonder. */
static void put_air(sb_text *t, text_lang lang, const sbx_sim *sim, const sbx_ac *ac)
{
    sb_text one;
    char wind[24];
    double kt = sbx_sim_wind_words(sim, ac->pos, ac->alt_ft, wind, sizeof wind);
    if (ac->on_ground)
        return;
    if (fabs(ac->ias_kt - ac->gs_kt) >= 10.0) {
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_airspeed), whole(ac->ias_kt));
        state(t, lang, one.s);
    }
    if (kt >= 10.0) {
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_wind), wind);
        state(t, lang, one.s);
    }
}

static int d_list(ctx *x)
{
    size_t n = sbx_sim_count(x->ss->sim), i, all = 0, shown = 0, max = x->a->way == SB_WAY_V2 ? OUT_LINES - 2u : 12u;
    char w[64];
    int next = 0;
    size_t waiting = sbx_sim_waiting(x->ss->sim, &next);
    sbx_sim_place places[SBX_SIM_FIELDS];
    int several = sbx_sim_places(x->ss->sim, places) > 1u;
    sb_text t, one;
    v2s_strcpy(w, sizeof w, x->arg);
    for (i = 0; i < n; i++) {
        const sbx_ac *ac = sbx_sim_at(x->ss->sim, i);
        if (*w && !has(ac->callsign, w) && !has(ac->type, w) && !has(ac->status, w) && !has(ac->todo, w) && !has(ac->at, w))
            continue;
        all++;
        if (shown == max)
            continue;
        shown++;
        sbt_init(&one);
        put_doing(&one, x->lang, ac);
        sbt_init(&t);
        sbt_cat(&t, ac->callsign, " ", ac->type, several && ac->at[0] ? ", " : "", several ? ac->at : "", ": ", one.s, (const char *)NULL);
        say_text(x->b, &t);
    }
    sbt_init(&t);
    if (all > shown)
        sbt_put(&t, TNL(x->lang, server_sweatbox_aircraft_more, all - shown), (unsigned)(all - shown));
    else if (all == 0)
        sbt_put(&t, "%s", *w ? TL(x->lang, server_sweatbox_aircraft_none_found) : TL(x->lang, server_sweatbox_aircraft_none));
    if (waiting > 0 && !*w) {
        sbt_init(&one);
        sbt_put(&one, TNL(x->lang, server_sweatbox_aircraft_to_come, waiting), (unsigned)waiting, next);
        sentence(&t, one.s);
    }
    say_text(x->b, &t);
    return DONE;
}

/* 1 to 360 */
static int magnetic(const sbx_apt *apt, double true_deg)
{
    int h = (int)(sbx_norm360(true_deg + (apt != NULL ? apt->magvar : 0.0)) + 0.5) % 360;
    return h == 0 ? 360 : h;
}

static void put_xpdr(sb_text *t, text_lang lang, const sbx_ac *ac)
{
    sb_text one;
    sbt_init(&one);
    sbt_put(&one, ac->xpdr == SBX_XPDR_STANDBY ? TL(lang, server_sweatbox_aircraft_standby)
                  : ac->xpdr == SBX_XPDR_IDENT ? TL(lang, server_sweatbox_aircraft_ident)
                                               : TL(lang, server_sweatbox_aircraft_mode_c), ac->squawk);
    state(t, lang, one.s);
}

static void put_plan(sb_text *t, text_lang lang, const sbx_ac *ac)
{
    sb_text one;
    sbt_init(&one);
    if (!ac->dep[0] && !ac->arr[0] && !ac->route[0])
        sbt_put(&one, "%s", TL(lang, server_sweatbox_aircraft_no_plan));
    else
        sbt_put(&one, TL(lang, server_sweatbox_aircraft_plan),
                ac->rules == 'I' ? "IFR" : ac->rules == 'V' ? "VFR" : ac->rules == 'D' ? "DVFR" : "SVFR",
                ac->dep[0] ? ac->dep : "?", ac->arr[0] ? ac->arr : "?", ac->cruise_ft);
    state(t, lang, one.s);
}

static void put_remarks(sb_text *t, text_lang lang, const sbx_ac *ac)
{
    sb_text one;
    if (ac->remarks[0] == '\0')
        return;
    sbt_init(&one);
    sbt_put(&one, TL(lang, server_sweatbox_aircraft_remarks), ac->remarks);
    state(t, lang, one.s);
}

static void on_out(void *u, const char *line);

static int d_info(ctx *x)
{
    const sbx_ac *ac = sbx_sim_get(x->ss->sim, x->ac);
    const sbx_apt *apt = ac != NULL ? sb_apt_of(sb_apt_at(x->ss, ac->at)) : NULL;
    sbox *b = x->b;
    text_lang lang = x->lang;
    sb_text t, one;
    char fix[12];
    int ft, heading, kt;
    if (ac == NULL)
        return refuse(x, "%s", TL(lang, server_sweatbox_aircraft_gone));
    sbt_init(&one);
    sbt_cat(&one, ac->status, (const char *)NULL);
    if (ac->todo[0])
        state(&one, lang, ac->todo);
    sbt_init(&t);
    sbt_cat(&t, ac->callsign, " ", ac->type, ": ", one.s, (const char *)NULL);
    say_text(b, &t);
    sbt_init(&t);
    ft = whole(ac->alt_ft);
    heading = magnetic(apt, ac->hdg);
    kt = whole(ac->gs_kt);
    if (ac->on[0]) /* on the ground */
        sbt_put(&t, TL(lang, server_sweatbox_aircraft_on), ac->on, ft, heading, kt);
    else if (!ac->on_ground && (ac->vs_fpm > 50 || ac->vs_fpm < -50))
        sbt_put(&t, ac->vs_fpm > 0 ? TL(lang, server_sweatbox_aircraft_climbing)
                                   : TL(lang, server_sweatbox_aircraft_descending),
                ft, heading, kt, (int)(ac->vs_fpm < 0 ? -ac->vs_fpm : ac->vs_fpm));
    else
        sbt_put(&t, TL(lang, server_sweatbox_aircraft_at), ft, heading, kt);
    put_air(&t, lang, x->ss->sim, ac);
    put_told(&t, lang, ac->want_hdg, ac->want_alt, ac->want_kt);
    say_text(b, &t);
    sbt_init(&t);
    put_xpdr(&t, lang, ac);
    put_plan(&t, lang, ac);
    say_text(b, &t);
    sbt_init(&t);
    if (ac->route[0])
        sbt_put(&t, TL(lang, server_sweatbox_aircraft_route), ac->route);
    if (ac->route[0] && ac->remarks[0])
        sbt_cat(&t, "  ", (const char *)NULL);
    if (ac->remarks[0])
        sbt_put(&t, TL(lang, server_sweatbox_aircraft_remarks), ac->remarks);
    say_text(b, &t);
    if (sbx_sim_off_route(x->ss->sim, ac->id, fix)) {
        sbt_init(&t);
        sbt_put(&t, TL(lang, server_sweatbox_aircraft_off_route), fix);
        say_text(b, &t);
    }
    (void)sbx_sim_told_later(x->ss->sim, ac->id, on_out, b); /* what `at` and `in` have for it */
    return DONE;
}

static int no_airport(ctx *x) { return refuse(x, "%s", TL(x->lang, server_sweatbox_airport_none)); }

/* The airport where they work, or the session's first one while that is not here. */
static sb_place *place_here(const ctx *x)
{
    sb_place *p = sb_apt_at(x->ss, x->c->at_apt);
    return sb_apt_of(p) != NULL ? p : sb_apt_at(x->ss, "");
}

static int d_stands(ctx *x)
{
    const sb_place *p = place_here(x);
    const sbx_apt *apt = sb_apt_of(p);
    size_t n = sbx_sim_count(x->ss->sim), i, k, nfree = 0, ntaken = 0;
    char w[16];
    const char *rest = word(x->arg, w, sizeof w);
    sb_text t, f;
    if (apt == NULL)
        return no_airport(x);
    if (w[0] != '\0' && !sb_same("free", w)) { /* "stands EIDW", "stands EIDW free" */
        p = sb_apt_at(x->ss, w);
        if (sb_apt_of(p) != NULL)
            (void)word(rest, w, sizeof w);
        if (p != NULL)
            apt = sb_apt_of(p);
        if (p == NULL || apt == NULL)
            return refuse(x, "%s", TL(x->lang, server_sweatbox_airport_stands_how));
    }
    if (w[0] != '\0' && !sb_same("free", w))
        return refuse(x, "%s", TL(x->lang, server_sweatbox_airport_stands_how));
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
                if (ac->on_ground && strcmp(ac->on, s->name) == 0 && sb_same(ac->at, apt->icao))
                    on = ac;
            }
            if (k == 0 && on != NULL) {
                sb_text o;
                ntaken++;
                sbt_init(&o);
                sbt_cat(&o, s->name, " ", on->callsign, (const char *)NULL);
                if (!*w)
                    item(x->b, &f, TL(x->lang, server_sweatbox_airport_taken), o.s);
            } else if (k == 1 && on == NULL) {
                nfree++;
                item(x->b, &f, TL(x->lang, server_sweatbox_airport_free), s->name);
            }
        }
        say_text(x->b, &f);
    }
    if (nfree + ntaken == 0)
        say(x->b, TL(x->lang, server_sweatbox_airport_no_stands));
    else if (nfree == 0)
        say(x->b, TL(x->lang, server_sweatbox_airport_none_free));
    return DONE;
}

/* "1: Exam, EIDW, by ABC_INS, 3 aircraft, paused, 136.975, with ABC_INS (you are in it)" */
static void put_session(sbox *b, const ctx *x, const sb_sess *ss)
{
    v2_sbx_session r;
    text_lang lang = x->lang;
    sb_text t, all;
    sb_session_record(b, ss, &r);
    sbt_init(&t);
    sbt_num(&t, ss->id);
    sbt_cat(&t, ": ", ss->name, r.icao[0] ? ", " : "", r.icao, ", ", (const char *)NULL);
    sbt_put(&t, TL(lang, server_sweatbox_session_by), ss->owner);
    sbt_cat(&t, ", ", (const char *)NULL);
    sbt_put(&t, TNL(lang, server_sweatbox_aircraft_count, r.aircraft), (unsigned)r.aircraft);
    if (r.paused)
        sbt_cat(&t, ", ", TL(lang, server_sweatbox_session_paused), (const char *)NULL);
    sbt_cat(&t, ", ", (const char *)NULL);
    sbt_khz(&t, ss->khz);
    if (r.operators[0]) {
        sbt_cat(&t, ", ", (const char *)NULL);
        sbt_put(&t, TL(lang, server_sweatbox_session_with), r.operators);
    }
    if (x->c->cur == ss->id) {
        sbt_init(&all);
        sbt_put(&all, TL(lang, server_sweatbox_session_yours), t.s);
        t = all;
    }
    say_text(b, &t);
}

static int d_sessions(ctx *x)
{
    const sb_sess *ss;
    for (ss = x->b->ss; ss; ss = ss->next)
        put_session(x->b, x, ss);
    if (x->b->ss == NULL)
        say(x->b, TL(x->lang, server_sweatbox_session_none_running));
    return DONE;
}

static int d_who(ctx *x)
{
    v2_sbx_session r;
    sb_text t, one;
    sb_session_record(x->b, x->ss, &r);
    sbt_init(&t);
    if (r.operators[0])
        sbt_put(&t, TL(x->lang, server_sweatbox_session_who), x->ss->name, r.operators, x->ss->owner);
    else
        sbt_put(&t, TL(x->lang, server_sweatbox_session_who_nobody), x->ss->name, x->ss->owner);
    if (x->ss->nallowed > 0) {
        sbt_init(&one);
        sbt_put(&one, TNL(x->lang, server_sweatbox_session_let_in, x->ss->nallowed), x->ss->nallowed);
        sentence(&t, one.s);
    }
    say_text(x->b, &t);
    return DONE;
}

/* "Dublin (EIDW): runways 10L/28R 8652 ft, 16/34 6798 ft; 128 stands; elevation 242 ft" */
static void put_airport(ctx *x, sb_sess *ss, const sb_place *p)
{
    const sbx_apt *apt = sb_apt_of(p);
    sb_text t, head, all;
    size_t i, stands = 0;
    char name[96];
    if (apt == NULL)
        return;
    v2s_strcpy(name, sizeof name, p == sb_apt_at(ss, "") && ss->airport[0] ? ss->airport : p->file[0] ? p->file : apt->icao);
    if (apt->icao[0] && !has(name, apt->icao)) {
        size_t n = strlen(name);
        text_snprintf(name + n, sizeof name - n, " (%s)", apt->icao);
    }
    sbt_init(&head);
    sbt_put(&head, TL(x->lang, server_sweatbox_airport_runways), name);
    sbt_init(&t);
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *s = &apt->s[i];
        if (s->kind == SBX_RUNWAY) {
            char both[SBX_FULL_NAME_MAX];
            sbx_runway r;
            sb_text o;
            sbt_init(&o);
            text_snprintf(both, sizeof both, "%s/%s", s->name, s->name2);
            if (sbx_apt_runway(apt, s->name, &r) == 0)
                sbt_put(&o, TL(x->lang, server_sweatbox_airport_runway), both, whole(r.length_ft));
            else
                sbt_cat(&o, both, (const char *)NULL);
            item(x->b, &t, head.s, o.s);
        } else if (s->kind == SBX_PARKING) {
            stands++;
        }
    }
    if (t.n == 0)
        sbt_put(&t, TL(x->lang, server_sweatbox_airport_no_runway), name);
    sbt_init(&all);
    sbt_put(&all, TNL(x->lang, server_sweatbox_airport_summary, stands), t.s, (int)stands, whole(apt->field_ft));
    say_text(x->b, &all);
}

/* What there is to say about navigation data: its cycle, and until when that holds. name NULL: another account's, and not
 * shared. */
static void nav_text(const sbox *b, text_lang lang, const char *name, const char *cycle, const char *to, int in_list, sb_text *t)
{
    sbt_init(t);
    if (name == NULL) {
        if (cycle[0] == '\0')
            sbt_put(t, "%s", TL(lang, server_sweatbox_nav_private_used));
        else if (to[0] == '\0')
            sbt_put(t, TL(lang, server_sweatbox_nav_private_cycle), cycle);
        else
            sbt_put(t, sb_nav_over(b, to) ? TL(lang, server_sweatbox_nav_private_over) : TL(lang, server_sweatbox_nav_private_until), cycle, to);
        return;
    }
    if (cycle[0] != '\0' && to[0] != '\0') {
        int over = sb_nav_over(b, to);
        sbt_put(t, in_list ? over ? TL(lang, server_sweatbox_nav_item_over) : TL(lang, server_sweatbox_nav_item_until)
                   : over  ? TL(lang, server_sweatbox_nav_used_over)
                           : TL(lang, server_sweatbox_nav_used_until), name, cycle, to);
    } else if (cycle[0] != '\0') {
        sbt_put(t, in_list ? TL(lang, server_sweatbox_nav_item_cycle) : TL(lang, server_sweatbox_nav_used_cycle), name, cycle);
    } else if (in_list) {
        sbt_cat(t, name, (const char *)NULL);
    } else {
        sbt_put(t, TL(lang, server_sweatbox_nav_used), name);
    }
}

/* The navigation data of a session. */
static void put_nav(ctx *x, const sb_sess *ss)
{
    const sbx_apt *apt = sbx_sim_airport(ss->sim);
    sb_text t;
    if (ss->nav != NULL) {
        const sbx_nav_about *a = &ss->nav->about;
        int open = sb_nav_open(ss, x->c->cid); /* else its name is not said either */
        nav_text(x->b, x->lang, open ? ss->navdata : NULL, a->cycle, a->to, 0, &t);
        say_text(x->b, &t);
        if (!open)
            say(x->b, TL(x->lang, server_sweatbox_nav_private));
        if (apt == NULL || sbx_sim_field(ss->sim, a->icao) != NULL)
            return;
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_nav_other_airport), a->icao, apt->icao);
    } else if (ss->nav_wait || ss->nav_gone) {
        char name[V2_SBX_FILENAME_MAX + 1];
        const char *ref = sbx_sim_nav_name(ss->sim);
        const sb_file *f = sb_nav_ref_file(x->b, ref);
        sb_nav_called(ref, name);
        sbt_init(&t);
        if (sb_nav_ref_cid(ref) == x->c->cid || (f != NULL && f->shared))
            sbt_put(&t, ss->nav_wait ? TL(x->lang, server_sweatbox_nav_reading) : TL(x->lang, server_sweatbox_nav_gone), name);
        else
            sbt_put(&t, "%s", ss->nav_wait ? TL(x->lang, server_sweatbox_nav_private_reading) : TL(x->lang, server_sweatbox_nav_private_gone));
    } else {
        say(x->b, TL(x->lang, server_sweatbox_nav_none));
        return;
    }
    say_text(x->b, &t);
}

/* A file with navigation data in a list, for this client: 1, or 0: it is another account's. */
static int nav_item(const ctx *x, const sb_file *f, sb_text *t)
{
    sb_text file;
    int own = f->cid > 0 && f->cid == x->c->cid;
    if (!own && !f->shared) {
        if (x->c->max_rating < SB_ADMIN)
            return 0;
        sbt_init(t);
        sbt_put(t, TL(x->lang, server_sweatbox_nav_item_closed), f->name, f->cid, f->owner, (f->size + 999u) / 1000u);
        return 1;
    }
    nav_text(x->b, x->lang, f->name, f->cycle, f->to, 1, t);
    if (!f->shared)
        return 1;
    file = *t;
    sbt_init(t);
    if (own)
        sbt_put(t, TL(x->lang, server_sweatbox_nav_item_shared_own), file.s);
    else
        sbt_put(t, TL(x->lang, server_sweatbox_nav_item_shared), file.s, f->owner);
    return 1;
}

static int d_files(ctx *x)
{
    sbox *b = x->b;
    char w[16];
    int only = 0, kind;
    size_t i, n = 0;
    (void)word(x->arg, w, sizeof w);
    if (*x->arg && (only = sb_kind_of(w, strlen(w))) == 0)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_file_how));
    for (kind = V2_SBX_F_AIRPORT; kind <= V2_SBX_F_NAVDATA; kind++) {
        const char *head = SB_BY_FILE(kind, TL(x->lang, server_sweatbox_file_airports),
                                      TL(x->lang, server_sweatbox_file_scenarios), TL(x->lang, server_sweatbox_file_saved),
                                      TL(x->lang, server_sweatbox_file_navdata));
        sb_text t;
        if (only != 0 && only != kind)
            continue;
        sbt_init(&t);
        for (i = 0; i < SB_ALL_SLOTS; i++) {
            const sb_file *f = &b->files[i];
            if (f->used != 1 || f->kind != kind)
                continue;
            if (kind == V2_SBX_F_NAVDATA) {
                sb_text o;
                if (nav_item(x, f, &o)) {
                    n++;
                    item(b, &t, head, o.s);
                }
                continue;
            }
            n++;
            if (f->icao[0] && !has(f->name, f->icao)) {
                sb_text o;
                sbt_init(&o);
                sbt_cat(&o, f->name, " (", f->icao, ")", (const char *)NULL);
                item(b, &t, head, o.s);
            } else {
                item(b, &t, head, f->name);
            }
        }
        say_text(b, &t);
    }
    if (n == 0)
        say(b, only ? TL(x->lang, server_sweatbox_file_none_such) : TL(x->lang, server_sweatbox_file_none));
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
    (void)refuse(x, TNL(x->lang, server_sweatbox_session_too_many_own, OWN_SESSIONS), OWN_SESSIONS);
    return 0;
}

static sb_sess *open_one(ctx *x, const char *name, sb_sess *made)
{
    char err[SB_WHY_MAX];
    sb_sess *ss;
    if (!may_open(x)) {
        sb_sess_free(made);
        return NULL;
    }
    ss = sb_sess_open(x->b, x->c, name, made, err, sizeof err);
    if (ss == NULL) {
        (void)refuse(x, "%s", err);
        return NULL;
    }
    sb_join(x->b, x->c, ss);
    return ss;
}

static int d_open(ctx *x)
{
    sb_sess *ss;
    sb_text t, khz;
    if (strlen(x->arg) > 32u)
        return refuse(x, TL(x->lang, server_sweatbox_session_name_long), 32u);
    if ((ss = open_one(x, x->arg, NULL)) == NULL)
        return REFUSED;
    sbt_init(&khz);
    sbt_khz(&khz, ss->khz);
    sbt_init(&t);
    sbt_put(&t, TL(x->lang, server_sweatbox_session_opened), (unsigned)ss->id, ss->name, khz.s);
    say_text(x->b, &t);
    return DONE;
}

static int d_join(ctx *x)
{
    sb_sess *ss = NULL, *s;
    int id;
    if (!*x->arg)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_session_join_which));
    if (slice_to_int(slice_cstr(x->arg), 1, 0x7fffffff, &id) == 0)
        ss = sb_sess_find(x->b, (uint32_t)id);
    for (s = x->b->ss; s && ss == NULL; s = s->next)
        if (sb_same(s->name, x->arg))
            ss = s;
    if (ss == NULL)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_session_unknown));
    if (!sb_may_steer(x->b, x->c, ss))
        return refuse(x, TL(x->lang, server_sweatbox_session_join_not), ss->owner, x->c->label);
    sb_join(x->b, x->c, ss);
    put_session(x->b, x, ss);
    if (ss->nav_gone) /* found out when nobody was here */
        put_nav(x, ss);
    return DONE;
}

static int d_leave(ctx *x)
{
    sb_join(x->b, x->c, NULL);
    return DONE;
}

static int d_close(ctx *x)
{
    sb_notice why;
    if (!sb_may_close(x->c, x->ss))
        return refuse(x, TL(x->lang, server_sweatbox_session_close_not), x->ss->owner);
    memset(&why, 0, sizeof why);
    why.what = SB_N_CLOSED;
    why.who = x->c->label;
    x->b->hush = x->c->id;
    sb_lib_forget(x->b, x->ss);
    sb_sess_close(x->b, x->ss, &why);
    x->b->hush = 0;
    x->ss = NULL;
    say(x->b, TL(x->lang, server_sweatbox_session_closed));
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
        return refuse(x, TL(x->lang, server_sweatbox_session_allow_not), x->ss->owner);
    (void)word(x->arg, w, sizeof w);
    if (w[0] == '\0')
        return refuse(x, "%s", TL(x->lang, server_sweatbox_session_allow_whom));
    for (s = b->v->all; s && id == 0; s = s->all_next)
        if (s->virt == NULL && s->state == VS_ONLINE && sb_same(s->label, w))
            id = s->id;
    if (id == 0 && (b->v->fsd == NULL || fsd_id_of(b->v->fsd, slice_cstr(w), &id) != 0))
        id = 0;
    if (id == 0 || (o = sb_client_get(b, id)) == NULL)
        return refuse(x, TL(x->lang, server_sweatbox_session_allow_offline), w);
    if (!sb_may_operate(b, o))
        return refuse(x, TL(x->lang, server_sweatbox_session_allow_rating), w, rating_of(b->min_rating).s);
    for (i = 0; i < x->ss->nallowed && x->ss->allowed[i] != o->cid; i++) {
    }
    if (i == SB_MAX_ALLOWED)
        return refuse(x, TL(x->lang, server_sweatbox_session_allow_full), SB_MAX_ALLOWED);
    if (i == x->ss->nallowed)
        x->ss->allowed[x->ss->nallowed++] = o->cid;
    x->ss->chg = ++b->seq; /* it is theirs to steer now */
    sbt_init(&t);
    sbt_put(&t, TL(o->lang, server_sweatbox_session_invited), x->c->label, x->ss->name, (unsigned)x->ss->id);
    if (o->watch) {
        sb_ask a;
        memset(&a, 0, sizeof a);
        a.way = SB_WAY_V2;
        sb_reply(b, o, &a, V2_SBX_R_NOTICE, 0, t.s);
    } else {
        sb_private(b, b->desk, o->id, t.s);
    }
    sbt_init(&t);
    sbt_put(&t, TL(x->lang, server_sweatbox_session_allowed), o->label);
    say_text(b, &t);
    return DONE;
}

static int d_freq(ctx *x)
{
    sb_text t, khz;
    if (*x->arg) {
        uint32_t k = sb_channel_khz(khz_of(x->arg));
        const sb_sess *s;
        if (k == 0)
            return refuse(x, "%s", TL(x->lang, server_sweatbox_session_frequency_how));
        for (s = x->b->ss; s; s = s->next)
            if (s != x->ss && s->khz == k)
                return refuse(x, TL(x->lang, server_sweatbox_session_frequency_taken), s->name);
        x->ss->khz = k;
        sb_sess_changed(x->ss);
    }
    sbt_init(&khz);
    sbt_khz(&khz, x->ss->khz);
    sbt_init(&t);
    sbt_put(&t, TL(x->lang, server_sweatbox_session_frequency), khz.s);
    if (*x->arg && (x->ss->khz < SB_FREQ_LOW_KHZ || x->ss->khz > SB_FREQ_KHZ))
        sentence(&t, TL(x->lang, server_sweatbox_session_frequency_odd));
    say_text(x->b, &t);
    return DONE;
}

static int d_sweatbox(ctx *x)
{
    sbox *b = x->b;
    char w[16], v[8];
    const char *rest = word(x->arg, w, sizeof w);
    text_lang lang = x->lang;
    sb_text t, one, planes;
    int on, r;
    if (*x->arg == '\0' || sb_same("status", w)) {
        sbt_init(&t);
        if (b->on) {
            sbt_init(&one);
            sbt_put(&one, TNL(lang, server_sweatbox_power_sessions, b->nss), (unsigned)b->nss);
            sbt_init(&planes);
            sbt_put(&planes, TNL(lang, server_sweatbox_aircraft_count, b->planes), (unsigned)b->planes);
            sbt_put(&t, TL(lang, server_sweatbox_power_on), one.s, planes.s);
        } else {
            sbt_put(&t, "%s", TL(lang, server_sweatbox_off));
        }
        sbt_init(&one);
        sbt_put(&one, TL(lang, server_sweatbox_power_rating), rating_of(b->min_rating).s);
        sentence(&t, one.s);
        if (!b->on && x->c->max_rating >= SB_ADMIN && b->v->cfg.sweatbox == V2SRV_SBX_AUTO)
            sentence(&t, TL(lang, server_sweatbox_power_switch_on));
        say_text(b, &t);
        return DONE;
    }
    on = sb_same("on", w);
    if (!on && !sb_same("off", w) && !sb_same("rating", w))
        return refuse(x, "%s", TL(lang, server_sweatbox_power_how));
    if (x->c->max_rating < SB_ADMIN)
        return refuse(x, "%s", TL(lang, server_sweatbox_power_admin_only));
    if (sb_same("rating", w)) {
        if (slice_to_int(slice_cstr(rest), 1, SB_ADMIN, &r) != 0)
            return refuse(x, "%s", TL(lang, server_sweatbox_power_rating_how));
        if (b->v->cfg.sweatbox_min_rating > 0)
            return refuse(x, "%s", TL(lang, server_sweatbox_power_rating_fixed));
        v[v2s_putu(v, sizeof v, 0, (unsigned long long)r, 10)] = '\0';
        x->c->job = 1;
        sb_lib_config(b, x->c, "sweatbox.min_rating", v);
        return WAIT;
    }
    if (b->v->cfg.sweatbox != V2SRV_SBX_AUTO)
        return refuse(x, "%s", TL(lang, server_sweatbox_power_fixed));
    x->c->job = 1;
    sb_lib_config(b, x->c, "sweatbox.enabled", on ? "1" : "0");
    return WAIT;
}

void sb_config_done(sbox *b, sb_client *c, const char *key, const char *value)
{
    const char *who = c != NULL ? c->label : TE(server_sweatbox_log_administrator);
    sb_text t;
    sbt_init(&t);
    if (strcmp(key, "sweatbox.enabled") == 0) {
        int on = value[0] == '1';
        (void)sb_switch(b, on);
        log_info(on ? TE(server_sweatbox_log_switched_on) : TE(server_sweatbox_log_switched_off), who);
        if (c != NULL)
            sb_answer(b, c, on ? TL(c->lang, server_sweatbox_power_is_on) : TL(c->lang, server_sweatbox_off));
    } else {
        int r;
        if (slice_to_int(slice_cstr(value), 1, SB_ADMIN, &r) != 0)
            return;
        sb_set_rating(b, r);
        log_info(TE(server_sweatbox_log_rating), r, who);
        if (c == NULL)
            return;
        sbt_put(&t, TL(c->lang, server_sweatbox_power_rating_set), rating_of(r).s);
        sb_answer(b, c, t.s);
    }
}

static int d_watch(ctx *x)
{
    if (x->a->way != SB_WAY_V2)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_answer_watch));
    x->c->watch = 1;
    x->c->full = 1;
    {
        char w[16];
        const char *rest = x->arg;
        x->c->nav_files = x->c->nav_live = x->c->airports = 0;
        while (*rest != '\0') { /* what the program knows; a later one may know more */
            rest = word(rest, w, sizeof w);
            if (sb_same(w, "navdata"))
                x->c->nav_files = 1;
            else if (sb_same(w, "live"))
                x->c->nav_live = x->c->nav_files;
            else if (sb_same(w, "airports"))
                x->c->airports = 1;
        }
        x->c->find_t = v2s_wall_ms(x->b->v);
        x->c->find_tokens = 5.0;
    }
    x->c->was_may = (uint8_t)sb_may_operate(x->b, x->c);
    return DONE;
}

/* ---- files -------------------------------------------------------------------------------------- */

static int file_name(ctx *x, const char *arg, char name[V2_SBX_FILENAME_MAX + 1])
{
    if (sb_lib_name(slice_cstr(arg), name) == 0)
        return 0;
    if (*arg)
        (void)refuse(x, TL(x->lang, server_sweatbox_file_name_bad), V2_SBX_FILENAME_MAX);
    else
        (void)refuse(x, "%s", TL(x->lang, server_sweatbox_file_which));
    return -1;
}

/* Read a file for this command: it goes on in sb_load_done. */
static int load(ctx *x, int why, int kind)
{
    char name[V2_SBX_FILENAME_MAX + 1], err[SB_WHY_MAX];
    if (file_name(x, x->arg, name) != 0)
        return REFUSED;
    x->c->job = 1;
    if (sb_lib_read(x->b, x->c, why, 0, kind, name, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, "%s", err);
    }
    return WAIT;
}

/* `airport NAME off`: it runs by itself from now on. */
static int airport_off(ctx *x, const char *name, size_t n)
{
    char w[V2_SBX_FILENAME_MAX + 1], code[8];
    sb_text t;
    sb_cut(w, sizeof w, slice_make(name, n));
    if (!sb_apt_code_for(x->b, x->ss, x->ss->owner_cid, w, code) || sb_apt_of(sb_apt_at(x->ss, code)) == NULL)
        return refuse(x, TL(x->lang, server_sweatbox_airport_not_loaded), w);
    if (sbx_sim_work(x->ss->sim, code, 0) != 0)
        return refuse(x, TL(x->lang, server_sweatbox_airport_off_not), code);
    x->ss->apt_dirty = x->ss->more = 1;
    sbt_init(&t);
    sbt_put(&t, TL(x->lang, server_sweatbox_airport_is_off), code, code);
    say_text(x->b, &t);
    sb_echo(x->ss, x->c, x->c->q->text);
    return DONE;
}

/* An airport for the job j, by its code or by the name of a file. 0: it is to be looked for; 1: only by its name. */
static int want_airport(const ctx *x, const char *what, int cid, sb_got *g)
{
    const sb_file *f = sb_apt_file_named(x->b, what, cid);
    const aptdat_entry *e = NULL;
    int rc;
    g->wanted = 1;
    if (f != NULL) {
        g->from = V2_SBX_FROM_LIBRARY;
        g->file = *f;
        v2s_strcpy(g->icao, sizeof g->icao, f->icao);
        return 0;
    }
    g->from = V2_SBX_FROM_SERVER;
    rc = sb_apt_entry(x->b, what, &e);
    /* Also when there is no list of them: it is said why. While that is on its way, a word that is no usual code waits for it as a name. */
    if (rc != -1 && (rc != 0 || strlen(what) == 4u) && sb_apt_code_for(x->b, NULL, cid, what, g->icao))
        return 0;
    g->wanted = 0;
    return 1;
}

static int no_airport_named(ctx *x, const char *name)
{
    sb_text t;
    sb_apt_why(x->b, name, x->b->source.state == V2_SBX_SOURCE_OFF ? SB_NOT_OFF : x->b->source.state == V2_SBX_SOURCE_COMING ? SB_NOT_COMING
                           : x->b->source.state == V2_SBX_SOURCE_FAILED ? SB_NOT_FAILED : SB_NOT_NOBODY, "", x->lang, &t);
    return refuse(x, "%s", t.s);
}

static int d_airport(ctx *x)
{
    size_t n = strlen(x->arg);
    char name[V2_SBX_FILENAME_MAX + 1];
    sb_job *j;
    if (n == 0) {
        const sb_place *p = x->ss != NULL ? place_here(x) : NULL;
        if (sb_apt_of(p) == NULL)
            return no_airport(x);
        put_airport(x, x->ss, p);
        return DONE;
    }
    if (x->ss != NULL && n > 4u && sb_same(x->arg + n - 4u, " off"))
        return airport_off(x, x->arg, n - 4u);
    if (x->ss == NULL && !may_open(x))
        return REFUSED;
    if (sb_lib_name(slice_make(x->arg, n), name) != 0) { /* "Chicago O'Hare" is no file's name, and an airport's */
        if (n > V2_SBX_FILENAME_MAX)
            return file_name(x, x->arg, name) != 0 ? REFUSED : DONE;
        v2s_strcpy(name, sizeof name, x->arg);
    }
    j = sb_lib_job(x->b, J_LAYOUT, x->c);
    if (j == NULL || (j->got = calloc(1, sizeof *j->got)) == NULL) {
        sb_job_free(j);
        return refuse(x, "%s", TL(x->lang, server_sweatbox_out_of_memory));
    }
    j->ngot = 1;
    j->why = SB_FOR_AIRPORT;
    j->client = x->c->id;
    j->ss = x->c->cur;
    j->kind = V2_SBX_F_AIRPORT;
    v2s_strcpy(j->name, sizeof j->name, name);
    if (want_airport(x, name, x->ss != NULL ? x->ss->owner_cid : x->c->cid, j->got) == 0) {
        v2s_strcpy(j->name, sizeof j->name, j->got->from == V2_SBX_FROM_LIBRARY ? j->got->file.name : j->got->icao);
        sb_apt_hold(x->b, x->c, j);
        return WAIT;
    }
    if (sb_apt_named(x->b, x->c, j, name) == 0)
        return WAIT;
    sb_job_free(j);
    return no_airport_named(x, name);
}

/* `center AIRPORT`: they look there from now on, and commands that name no airport are about that one. Nobody else notices. */
static int d_center(ctx *x)
{
    char code[8];
    sb_place *p = NULL;
    sb_text t;
    if (*x->arg == '\0')
        return refuse(x, "%s", TL(x->lang, server_sweatbox_airport_center_how));
    if (!sb_apt_code_for(x->b, x->ss, x->ss->owner_cid, x->arg, code))
        return no_airport_named(x, x->arg);
    if (sb_apt_need(x->ss, code, 1, x->lang, &p) == V2_SBX_APT_NOBODY) {
        sb_apt_why(x->b, code, p != NULL ? p->why : SB_NOT_NOBODY, p != NULL ? p->err : "", x->lang, &t);
        return refuse(x, "%s", t.s);
    }
    sb_works_at(x->c, x->ss, code);
    return DONE;
}

/* `airports`: those of the session, "XXDB, Merrow Field: 3 aircraft, runs by itself". */
static int d_airports(ctx *x)
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    size_t n = x->ss != NULL ? sbx_sim_places(x->ss->sim, at) : 0, i;
    sb_text t, one;
    int first;
    if (n == 0)
        return no_airport(x);
    for (first = 1; first >= 0; first--)
        for (i = 0; i < n; i++) {
            if (at[i].primary != first)
                continue;
            sbt_init(&one);
            sbt_put(&one, TNL(x->lang, server_sweatbox_aircraft_count, at[i].aircraft), (unsigned)at[i].aircraft);
            sbt_init(&t);
            sbt_cat(&t, at[i].icao, sbx_field_apt(at[i].f)->name[0] ? ", " : "", sbx_field_apt(at[i].f)->name, ": ", one.s, at[i].worked ? "" : ", ",
                    at[i].worked ? "" : TL(x->lang, server_sweatbox_airport_by_itself), (const char *)NULL);
            say_text(x->b, &t);
        }
    return DONE;
}

/* Only for programs: finds() has it when one sent it. */
static int d_find(ctx *x) { return refuse(x, "%s", TL(x->lang, server_sweatbox_answer_find)); }

static int d_scenario(ctx *x)
{
    if (x->ss == NULL && !may_open(x))
        return REFUSED;
    return load(x, SB_FOR_SCENARIO, V2_SBX_F_SCENARIO);
}

/* Which navigation data the session has; another one, or none. */
static int d_navdata(ctx *x)
{
    sbox *b = x->b;
    const sbx_apt *apt = sb_apt_of(place_here(x));
    sb_text t, head;
    size_t i;
    if (apt == NULL)
        return no_airport(x);
    if (sb_same(x->arg, "off")) {
        sb_sess_nav(x->ss, NULL, NULL);
        say(b, TL(x->lang, server_sweatbox_nav_off));
        sb_echo(x->ss, x->c, "navdata off");
        return DONE;
    }
    if (*x->arg != '\0')
        return load(x, SB_FOR_NAVDATA, V2_SBX_F_NAVDATA);
    put_nav(x, x->ss);
    sbt_init(&t);
    sbt_init(&head);
    sbt_put(&head, TL(x->lang, server_sweatbox_nav_there_is), apt->icao);
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        const sb_file *f = &b->files[i];
        sb_text o;
        if (f->used == 1 && f->kind == V2_SBX_F_NAVDATA && sb_same(f->icao, apt->icao) &&
            (f->shared || (f->cid > 0 && f->cid == x->c->cid)) && nav_item(x, f, &o))
            item(b, &t, head.s, o.s);
    }
    if (t.n == 0)
        sbt_put(&t, TL(x->lang, server_sweatbox_nav_there_is_none), apt->icao);
    say_text(b, &t);
    return DONE;
}

static int d_resume(ctx *x)
{
    int rc = may_open(x) ? load(x, SB_FOR_RESUME, V2_SBX_F_SAVED) : REFUSED;
    sb_text t;
    const sbx_cmd *c;
    if (rc != REFUSED || x->ac != 0)
        return rc;
    sbt_init(&t); /* "resume own navigation", with no aircraft chosen */
    sbt_cat(&t, "resume ", x->arg, (const char *)NULL);
    c = sbx_cmd_read(t.s, 1, NULL);
    if (c != NULL && (c->flags & SBX_C_AIRCRAFT)) {
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_file_resume_pilot), x->arg);
        sentence(&x->err, t.s);
    }
    return rc;
}

static int d_save(ctx *x)
{
    char name[V2_SBX_FILENAME_MAX + 1], err[SB_WHY_MAX];
    buf out;
    if (sbx_sim_airport(x->ss->sim) == NULL)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_file_save_nothing));
    if (file_name(x, x->arg, name) != 0)
        return REFUSED;
    buf_init(&out, V2_SBX_FILE_MAX);
    if (sbx_sim_save_with(x->ss->sim, &out, sb_apt_name, x->ss) != 0 || out.err || out.len == 0) {
        int full = out.err;
        buf_free(&out);
        return refuse(x, "%s", full ? TL(x->lang, server_sweatbox_file_save_large)
                                    : TL(x->lang, server_sweatbox_file_save_not));
    }
    x->c->job = 1;
    if (sb_lib_save(x->b, x->c, name, x->ss, out.p, out.len, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, "%s", err);
    }
    return WAIT;
}

/* An administrator may write whose navigation data they mean, "EIDW 2601 @1000001": 1, and *cid; the text without it. */
static int with_owner(const ctx *x, const char *rest, char *name, size_t cap, int *cid)
{
    const char *at = strrchr(rest, '@');
    size_t n = at != NULL ? (size_t)(at - rest) : strlen(rest);
    int is = at != NULL && x->c->max_rating >= SB_ADMIN && slice_to_int(slice_cstr(at + 1), 1, 0x7fffffff, cid) == 0;
    if (!is)
        n = strlen(rest);
    while (is && n > 0 && rest[n - 1u] == ' ')
        n--;
    sb_cut(name, cap, slice_make(rest, n));
    return is;
}

static int d_rm(ctx *x)
{
    char w[16], name[V2_SBX_FILENAME_MAX + 1], what[V2_SBX_LINE_MAX + 1], err[SB_WHY_MAX];
    const char *rest = word(x->arg, w, sizeof w);
    int kind = sb_kind_of(w, strlen(w)), whose, cid = 0;
    sb_file *f;
    if (kind == 0 || !*rest)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_file_delete_how));
    whose = with_owner(x, rest, what, sizeof what, &cid) && kind == V2_SBX_F_NAVDATA;
    if (file_name(x, whose ? what : rest, name) != 0)
        return REFUSED;
    f = whose ? sb_lib_find_of(x->b, name, cid) : sb_lib_find(x->b, kind, name, x->c->cid);
    if (f == NULL && !whose && kind == V2_SBX_F_NAVDATA && x->c->max_rating >= SB_ADMIN &&
        (f = sb_lib_find_other(x->b, name)) != NULL) /* never by a slip */
        return refuse(x, TL(x->lang, server_sweatbox_file_delete_whose), f->owner, f->name, f->cid);
    if (f == NULL)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_file_unknown));
    if (!sb_lib_mine(x->c, f))
        return refuse(x, TL(x->lang, server_sweatbox_file_delete_not), f->owner);
    x->c->job = 1;
    if (sb_lib_remove(x->b, x->c, f, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, "%s", err);
    }
    return WAIT;
}

/* Let others have navigation data, or not any more. */
static int share(ctx *x, int on)
{
    char w[16], name[V2_SBX_FILENAME_MAX + 1], err[SB_WHY_MAX];
    const char *rest = word(x->arg, w, sizeof w);
    const sb_file *f, *other;
    sb_text t;
    if (sb_kind_of(w, strlen(w)) != V2_SBX_F_NAVDATA || !*rest)
        return refuse(x, "%s", on ? TL(x->lang, server_sweatbox_file_share_how) : TL(x->lang, server_sweatbox_file_unshare_how));
    if (file_name(x, rest, name) != 0)
        return REFUSED;
    f = sb_lib_find(x->b, V2_SBX_F_NAVDATA, name, x->c->cid);
    if (f == NULL)
        return refuse(x, TL(x->lang, server_sweatbox_file_no_navdata), name);
    if (f->cid != x->c->cid)
        return refuse(x, TL(x->lang, server_sweatbox_file_share_not), f->owner);
    if (on && f->source[0] == '\0')
        return refuse(x, TL(x->lang, server_sweatbox_file_share_unknown), f->name);
    if (on && !sbx_nav_may_share(f->source))
        return refuse(x, TL(x->lang, server_sweatbox_file_share_licensed), f->name, f->source);
    if (f->shared == (on != 0)) {
        sbt_init(&t);
        if (on)
            sbt_put(&t, TL(x->lang, server_sweatbox_file_shared), f->name, f->name);
        else
            sbt_put(&t, TL(x->lang, server_sweatbox_file_unshared), f->name);
        say_text(x->b, &t);
        return DONE;
    }
    other = on ? sb_lib_find(x->b, V2_SBX_F_NAVDATA, name, 0) : NULL; /* as somebody who has none sees it */
    if (other != NULL && other != f)
        return refuse(x, TL(x->lang, server_sweatbox_file_share_name), other->owner);
    x->c->job = 1;
    if (sb_lib_share(x->b, x->c, f, on, err, sizeof err) != 0) {
        x->c->job = 0;
        return refuse(x, "%s", err);
    }
    return WAIT;
}

static int d_share(ctx *x) { return share(x, 1); }
static int d_unshare(ctx *x) { return share(x, 0); }

/* Text to all operators of a session, and in the answer for the one who asked
 * if nothing else would show it to them. */
static void announce(ctx *x, const char *text, size_t n)
{
    char one[V2_SBX_LINE_MAX + 1];
    int here = x->a->way != SB_WAY_V2 || !x->c->watch;
    sb_notice what;
    sb_cut(one, sizeof one, slice_make(text, n));
    if (one[0] == '\0')
        return;
    if (here) {
        say(x->b, one);
        x->b->hush = x->c->id;
    }
    memset(&what, 0, sizeof what);
    what.text = one;
    sb_tell(x->ss, V2_SBX_R_NOTICE, NULL, &what);
    x->b->hush = 0;
}

/* A session resumed without the navigation data it had, because it is not there or not theirs to have: also when the server
 * comes back, until it gets some. */
static void nav_without(sb_sess *ss)
{
    char name[V2_SBX_FILENAME_MAX + 1], ref[64];
    const char *was = sbx_sim_nav_name(ss->sim), *at = strchr(was, '@');
    int cid = 0;
    ss->nav_gone = 1;
    if (at != NULL)
        (void)slice_to_int(slice_make(at + 1, strcspn(at + 1, "?")), 1, 0x7fffffff, &cid);
    sb_nav_called(was, name);
    sb_nav_ref(name, cid, 1, ref);
    sbx_sim_set_nav(ss->sim, NULL, ref);
}

/* The navigation data that a job got for what it loads. A reason why there is none is told, and does not stop the rest. */
static void take_nav(ctx *x, sb_sess *ss, sb_job *j)
{
    sb_text t;
    int found = j->nav_f.used, had = sbx_sim_nav_name(ss->sim)[0] != '\0';
    int told = found || had; /* a session without any is as it always was */
    int ok = found && sb_lib_nav_ok(x->b, &j->nav_f, x->c->cid);
    if (found && !ok) { /* it went while it was read */
        sb_navset_drop(j->navset);
        j->navset = NULL;
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_file_no_navdata), j->nav_f.name);
        v2s_strcpy(j->nav_err, sizeof j->nav_err, t.s);
    }
    if (j->navset != NULL) {
        sb_sess_nav(ss, j->navset, &j->nav_f);
        j->navset = NULL;
    } else if (found) {
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_nav_failed), j->nav_f.name, j->nav_err);
        say_text(x->b, &t);
        if (j->why == SB_FOR_RESUME && !ok)
            nav_without(ss);
        else if (j->why == SB_FOR_RESUME) /* its name stays: it may be read another time */
            ss->nav_gone = 1;
        else
            sb_sess_nav(ss, NULL, NULL);
        return;
    } else if (j->why == SB_FOR_RESUME) {
        if (had)
            nav_without(ss);
    } else {
        sb_sess_nav(ss, NULL, NULL);
    }
    if (told)
        put_nav(x, ss);
}

/* Does what was loaded want navigation data, too, that a worker has to read first? The newest of the airport, or that
 * which a saved session had. */
static int is_first(const ctx *x, const sbx_apt *apt);
static int waits_for_nav(ctx *x, sb_job *j)
{
    const sbx_apt *apt = j->made != NULL ? sbx_sim_airport(j->made->sim) : j->ngot > 0 && j->got[0].f != NULL ? sbx_field_apt(j->got[0].f->f) : NULL;
    const sb_file *f = NULL;
    if (j->nav_step != 0 || apt == NULL)
        return 0;
    if (j->why == SB_FOR_RESUME) { /* saved by whoever: only what the one who resumes it may have */
        f = sb_nav_ref_file(x->b, sbx_sim_nav_name(j->made->sim));
        if (f != NULL && !f->shared && f->cid != x->c->cid)
            f = NULL;
    } else if (x->ss == NULL || sbx_sim_airport(x->ss->sim) == NULL || (j->why == SB_FOR_AIRPORT && is_first(x, apt)) ||
               sbx_sim_nav_name(x->ss->sim)[0] == '\0') /* a session has one navigation data: another airport does not change it */
        f = sb_lib_nav_for(x->b, apt->icao, x->c->cid);
    j->nav_step = 2;
    return f != NULL && sb_lib_read_nav(x->b, j, f);
}

static int no_session(ctx *x);

static int loaded_nav(ctx *x, sb_job *j)
{
    if (x->ss == NULL)
        return no_session(x);
    if (sbx_sim_airport(x->ss->sim) == NULL)
        return no_airport(x);
    if (!sb_lib_nav_ok(x->b, &j->nav_f, x->c->cid))
        return refuse(x, TL(x->lang, server_sweatbox_file_no_navdata), j->nav_f.name);
    if (j->navset == NULL)
        return refuse(x, "%s", j->nav_err);
    take_nav(x, x->ss, j);
    return DONE;
}

/* Will this airport be the session's only one, in place of what it has? As long as there are no aircraft, and nobody else is there who
 * works at that, nor they themselves at others: but a program that shows one airport shows the first. */
static int is_first(const ctx *x, const sbx_apt *apt)
{
    const sb_sess *ss = x->ss;
    const sbx_apt *first = ss != NULL ? sbx_sim_airport(ss->sim) : NULL;
    sbx_sim_place at[SBX_SIM_FIELDS];
    size_t n, i;
    if (first == NULL)
        return 1;
    if (sbx_sim_count(ss->sim) + sbx_sim_waiting(ss->sim, NULL) > 0)
        return 0;
    n = sbx_sim_places(ss->sim, at);
    for (i = 0; i < n && x->c->airports; i++)
        if (!at[i].primary && at[i].worked)
            return 0;
    for (i = 0; i < x->b->ncl; i++)
        if (x->b->cl[i] != x->c && x->b->cl[i]->cur == ss->id && x->b->cl[i]->airports && !sb_same(first->icao, apt->icao))
            return 0;
    return 1;
}

/* Do aircraft belong to it, or are any still to come there? */
static int has_aircraft(const sb_sess *ss, const char *icao)
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    size_t n = sbx_sim_places(ss->sim, at), i;
    for (i = 0; i < n; i++)
        if (sb_same(at[i].icao, icao))
            return at[i].aircraft + at[i].waiting > 0;
    return 0;
}

static int not_there(ctx *x, const sb_got *g, const char *name)
{
    sb_text t;
    sb_apt_why(x->b, g->icao[0] ? g->icao : name, g->why, g->err, x->lang, &t);
    return refuse(x, "%s", t.s);
}

static int loaded_airport(ctx *x, sb_job *j)
{
    char err[SB_WHY_MAX];
    sb_sess *ss = x->ss;
    const sb_got *g = &j->got[0];
    const sbx_apt *apt;
    const sb_place *p;
    char icao[8];
    int first;
    if (g->f == NULL)
        return not_there(x, g, j->name);
    apt = sbx_field_apt(g->f->f);
    v2s_strcpy(icao, sizeof icao, apt->icao);
    first = is_first(x, apt);
    if (ss == NULL && (ss = open_one(x, j->name, NULL)) == NULL)
        return REFUSED;
    p = sb_apt_at(ss, icao);
    if (first || sb_apt_of(p) == NULL || (strcmp(p->f->digest, g->f->digest) != 0 && !has_aircraft(ss, icao))) {
        err[0] = '\0';
        if (sb_apt_put(ss, g, first, err, sizeof err) != 0) {
            if (x->ss == NULL)
                sb_sess_close(x->b, ss, NULL);
            return refuse(x, "%s", err[0] ? err : TL(x->lang, server_sweatbox_airport_unusable));
        }
    } else if (strcmp(p->f->digest, g->f->digest) != 0 && p == place_here(x)) { /* they are there already: so they want the other layout */
        return refuse(x, TL(x->lang, server_sweatbox_airport_in_use_there), icao);
    }
    x->ss = ss;
    (void)sbx_sim_work(ss->sim, icao, 1);
    sb_works_at(x->c, ss, icao);
    ss->apt_dirty = ss->more = 1;
    put_airport(x, ss, place_here(x));
    if (first || j->navset != NULL)
        take_nav(x, ss, j);
    if (first)
        ss->plans_cid = 0; /* it had no aircraft, and cannot go back to when it had some */
    else if (x->c->watch && !x->c->airports && x->c->at_apt[0] != '\0') {
        sb_text t;
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_airport_map_stays), sbx_sim_airport(ss->sim)->icao);
        say_text(x->b, &t);
    }
    return DONE;
}

/* The airports of a scenario into its session. *opened: that is a new one. */
static int scenario_places(ctx *x, sb_job *j, int *opened)
{
    sb_sess *ss = x->ss;
    text_lang lang = x->lang;
    int have = ss != NULL && sbx_sim_airport(ss->sim) != NULL;
    int named = j->air.airport[0] != '\0' || j->air.own_airport != NULL; /* got[0] is its own one */
    const sb_got *own = named && j->ngot > 0 ? &j->got[0] : NULL;
    char err[SB_WHY_MAX];
    sb_text t;
    size_t i;
    if (!have && own == NULL)
        return refuse(x, "%s", TL(lang, server_sweatbox_scenario_no_airport));
    if (!have && own->f == NULL)
        return own->why == SB_NOT_NOBODY && x->b->source.state == V2_SBX_SOURCE_NONE
                   ? refuse(x, TL(lang, server_sweatbox_scenario_airport_missing), j->air.airport) : not_there(x, own, j->air.airport);
    if (ss == NULL) {
        if ((ss = open_one(x, j->name, NULL)) == NULL)
            return REFUSED;
        *opened = 1;
    }
    for (i = 0; i < j->ngot; i++) {
        const sb_got *g = &j->got[i];
        int first = !have && g == own;
        const char *what = g->icao[0] ? g->icao : g->file.name;
        if (sb_apt_of(sb_apt_at(ss, what)) != NULL && !first) /* the session has it: that layout stays */
            continue;
        err[0] = '\0';
        if (g->f == NULL) {
            sb_apt_why(x->b, what, g->why, g->err, lang, &t);
            say_text(x->b, &t);
        } else if (sb_apt_put(ss, g, first, err, sizeof err) != 0) {
            if (first) {
                if (*opened)
                    sb_sess_close(x->b, ss, NULL);
                return refuse(x, "%s", err[0] ? err : TL(lang, server_sweatbox_airport_unusable_its));
            }
            say(x->b, err);
        } else {
            if (first && g->from == V2_SBX_FROM_FILE)
                say(x->b, TL(lang, server_sweatbox_scenario_own_airport));
            put_airport(x, ss, sb_apt_at(ss, sbx_field_apt(g->f->f)->icao));
        }
        if (first)
            x->ss = ss;
        if (first || (g == own && j->navset != NULL))
            take_nav(x, ss, j); /* before its aircraft: their routes are looked up in it */
    }
    x->ss = ss;
    if (have && own != NULL && own->f == NULL && sb_apt_of(sb_apt_at(ss, j->air.airport)) == NULL) {
        sbt_init(&t);
        sbt_put(&t, TL(lang, server_sweatbox_scenario_other_airport), j->air.airport, sbx_sim_airport(ss->sim)->icao);
        say_text(x->b, &t);
    }
    return DONE;
}

static int loaded_scenario(ctx *x, sb_job *j)
{
    sbox *b = x->b;
    sb_sess *ss;
    int opened = 0, added;
    size_t want = sbx_air_count(&j->air), room = sb_room(b), i, k, first, waiting;
    text_lang lang = x->lang;
    sbx_issues issues;
    sb_text t, one;
    int left;
    if (want == 0)
        return refuse(x, "%s", TL(lang, server_sweatbox_scenario_empty));
    if (want > room)
        return refuse(x, TNL(lang, server_sweatbox_scenario_no_room, want), (unsigned)want, (unsigned)room);
    if (scenario_places(x, j, &opened) != DONE)
        return REFUSED;
    ss = x->ss;
    ss->apt_dirty = 1;
    sbx_issues_init(&issues);
    issues.lang = lang;
    added = sbx_sim_add_scenario(ss->sim, &j->air, &issues);
    sbt_init(&t);
    sbt_put(&t, TNL(lang, server_sweatbox_aircraft_count, added), (unsigned)added);
    for (i = 0, k = 0, first = 0; i < j->air.n; i++)
        if (j->air.e[i].is_ac && j->air.e[i].ac.delay_s > 0)
            k++;
        else if (j->air.e[i].is_ac && j->air.e[i].ac.ncmd > 0)
            first++;
    waiting = sbx_sim_waiting(ss->sim, NULL);
    if (k > waiting)
        k = waiting; /* some were refused */
    if (k > 0) {
        one = t;
        sbt_init(&t);
        sbt_put(&t, TNL(lang, server_sweatbox_scenario_later, k), one.s, (unsigned)k);
    }
    if (sbx_sim_due(ss->sim) > 0 && waiting > k)
        state(&t, lang, TL(lang, server_sweatbox_scenario_soon));
    if (sbx_sim_due(ss->sim) > 0 && first > 0)
        state(&t, lang, TL(lang, server_sweatbox_scenario_commands_follow));
    state(&t, lang, TL(lang, server_sweatbox_answer_go_on));
    say_text(b, &t);
    for (i = 0, k = 0; i < issues.n && k < 3u; i++)
        if (issues.v[i].severity != SBX_INFO) {
            say(b, issues.v[i].text);
            k++;
        }
    left = issues.errors + issues.warnings - (int)k;
    if (left > 0) {
        sbt_init(&t);
        sbt_put(&t, TNL(lang, server_sweatbox_scenario_more_issues, left), left);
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
        return refuse(x, TNL(x->lang, server_sweatbox_file_resume_no_room, n), (unsigned)n, (unsigned)sb_room(b));
    j->made = NULL;
    if ((ss = open_one(x, j->name, ss)) == NULL)
        return REFUSED;
    x->ss = ss;
    sb_apt_adopt(ss, j->has, j->nhas);
    if (sbx_sim_airport(ss->sim) != NULL)
        sb_sess_airport(ss, sbx_sim_airport(ss->sim)->icao);
    sbx_sim_set_paused(ss->sim, 1);
    ss->more = 1;
    put_session(b, x, ss);
    ss->plans_cid = j->f.plans_cid;
    take_nav(x, ss, j);
    for (i = 0; i < sbx_sim_count(ss->sim); i++) {
        const char *cs = sbx_sim_at(ss->sim, i)->callsign;
        if (sb_callsign_taken(b, cs)) {
            sb_text t, better;
            if (++told > 3u)
                break;
            sbt_init(&better);
            sbt_cat(&better, cs, ", rename ", cs[0] == 'X' ? "Y" : "X", cs + 1, (const char *)NULL);
            sbt_init(&t);
            sbt_put(&t, TL(x->lang, server_sweatbox_file_resume_twice), cs, better.s);
            say_text(b, &t);
        }
    }
    say(b, TL(x->lang, server_sweatbox_answer_go_on));
    return DONE;
}

/* The airports that j needs before it can go on: 1: they are looked for, and it comes again; 0: that is done; -1: refused. */
static int waits_for_airports(ctx *x, sb_job *j)
{
    size_t i;
    unsigned wanted = 0;
    if (j->why == SB_FOR_RESUME && j->again) {
        if (!j->got_all) {
            sb_apt_hold(x->b, x->c, j);
        } else {
            for (i = 0; i < j->ngot; i++) /* without it, aircraft on the ground there would be lost */
                if (j->got[i].f == NULL && j->got[i].why == SB_NOT_NOW) {
                    sb_text t;
                    sb_apt_why(x->b, j->got[i].icao[0] != '\0' ? j->got[i].icao : j->got[i].file.name, SB_NOT_NOW, "", x->lang, &t);
                    (void)refuse(x, "%s", t.s);
                    return -1;
                }
            j->again = 0;
            sb_lib_read_again(x->b, j);
        }
        return 1;
    }
    if (j->got_all || j->why == SB_FOR_RESUME || j->why == SB_FOR_NAVDATA)
        return 0;
    if (j->find_step == 2) { /* airports with that name */
        sb_text t;
        if (j->nhit == 0)
            return no_airport_named(x, j->name);
        if (j->nhit > 1 && !sb_same(j->hit[0].name, j->find)) {
            sbt_init(&t);
            for (i = 0; i < j->nhit && i < 8u; i++) {
                sb_text o;
                sbt_init(&o);
                sbt_cat(&o, j->hit[i].icao, " ", j->hit[i].name, (const char *)NULL);
                item(x->b, &t, TL(x->lang, server_sweatbox_airport_several), o.s);
            }
            say_text(x->b, &t);
            return refuse(x, "%s", TL(x->lang, server_sweatbox_airport_which));
        }
        j->find_step = 0;
        j->got->from = V2_SBX_FROM_SERVER;
        j->got->wanted = 1;
        v2s_strcpy(j->got->icao, sizeof j->got->icao, j->hit[0].icao);
        v2s_strcpy(j->name, sizeof j->name, j->hit[0].icao);
    }
    for (i = 0; i < j->ngot && j->why == SB_FOR_SCENARIO; i++) {
        sb_got *g = &j->got[i];
        if (g->made != NULL) {
            (void)sb_apt_got_from(x->b, g, g->digest);
        } else if (g->wanted && x->ss != NULL && sb_apt_of(sb_apt_at(x->ss, g->file.name)) != NULL) {
            v2s_strcpy(g->icao, sizeof g->icao, g->file.name);
            g->wanted = 0; /* the session has it */
        } else if (g->wanted) {
            char name[V2_SBX_FILENAME_MAX + 1];
            memcpy(name, g->file.name, sizeof name);
            if (want_airport(x, name, x->ss != NULL ? x->ss->owner_cid : x->c->cid, g) != 0)
                g->why = x->b->source.state == V2_SBX_SOURCE_OFF ? SB_NOT_OFF : SB_NOT_NOBODY;
        }
    }
    for (i = 0; i < j->ngot; i++)
        wanted += j->got[i].wanted;
    j->got_all = 1;
    if (wanted == 0)
        return 0;
    sb_apt_hold(x->b, x->c, j);
    return 1;
}

void sb_load_done(sbox *b, sb_job *j)
{
    int more;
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
    x.lang = c->lang;
    x.a = &c->q->ask;
    x.cs = x.arg = "";
    x.ss = sb_sess_find(b, c->cur);
    buf_reset(&b->lines);
    if (j->rc != 0)
        rc = refuse(&x, "%s", j->err);
    else if (!sb_may_operate(b, c))
        rc = refuse(&x, "%s", TL(x.lang, server_sweatbox_power_was_switched_off));
    else if (j->ss != 0 && c->cur != j->ss)
        rc = refuse(&x, "%s", TL(x.lang, server_sweatbox_session_was_closed));
    else if ((more = waits_for_airports(&x, j)) > 0)
        return;
    else if (more < 0)
        rc = REFUSED;
    else if (waits_for_nav(&x, j))
        return;
    else if (j->why == SB_FOR_NAVDATA)
        rc = loaded_nav(&x, j);
    else if (j->why == SB_FOR_AIRPORT)
        rc = loaded_airport(&x, j);
    else if (j->why == SB_FOR_RESUME)
        rc = loaded_saved(&x, j);
    else
        rc = loaded_scenario(&x, j);
    emit(b, c, x.a, 0);
    if (rc == DONE && x.ss != NULL) {
        sb_text t;
        sbt_init(&t);
        if (j->why == SB_FOR_NAVDATA && !x.ss->nav_shared)
            sbt_cat(&t, "navdata ...", (const char *)NULL); /* what it is called is for its owner */
        else
            sbt_cat(&t, j->why == SB_FOR_AIRPORT ? "airport " : j->why == SB_FOR_RESUME ? "resume "
                        : j->why == SB_FOR_NAVDATA ? "navdata " : "scenario ", j->name, (const char *)NULL);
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
    {"airport", d_airport, 0},       {"airports", d_airports, F_SESSION}, {"center", d_center, F_SESSION},
    {"find", d_find, F_ALL},         {"scenario", d_scenario, 0},     {"save", d_save, F_SESSION},
    {"resume", d_resume, 0},         {"rm", d_rm, 0},                 {"navdata", d_navdata, F_SESSION},
    {"share", d_share, 0},           {"unshare", d_unshare, 0},
};

static int may_not(ctx *x)
{
    if (!x->b->on) {
        (void)refuse(x, "%s", TL(x->lang, server_sweatbox_off));
        sentence(&x->err, x->c->max_rating >= SB_ADMIN ? TL(x->lang, server_sweatbox_power_switch_on)
                                                       : TL(x->lang, server_sweatbox_power_ask_admin));
        return REFUSED;
    }
    return refuse(x, TL(x->lang, server_sweatbox_power_rating_low), rating_of(x->b->min_rating).s);
}

static int no_session(ctx *x)
{
    return refuse(x, "%s", x->b->ss != NULL ? TL(x->lang, server_sweatbox_session_in_none)
                                            : TL(x->lang, server_sweatbox_session_in_none_open));
}

static void on_out(void *u, const char *line) { say(u, line); }

static int one_of(const sbx_cmd *cmd, const char *const *names)
{
    for (; cmd != NULL && *names != NULL; names++)
        if (strcmp(cmd->name, *names) == 0)
            return 1;
    return 0;
}

/* "6000", "fl120": feet, 0: something else. */
static int feet_of(const char *arg)
{
    char w[12];
    int level = arg[0] == 'f' || arg[0] == 'F', ft;
    (void)word(arg, w, sizeof w);
    if (slice_to_int(slice_cstr(w + (level ? (w[1] == 'l' || w[1] == 'L' ? 2 : 1) : 0)), 1, level ? 600 : 60000, &ft) != 0)
        return 0;
    return level ? ft * 100 : ft;
}

/* "wind", "wind EIDW": what is it? "wind real", "wind 270/15" and "wind EIDW 270/15" change it. */
static int asks_wind(const char *arg)
{
    static const char *const set[] = {"real", "none", "calm", "off"};
    char w[24];
    size_t i;
    if (*word(arg, w, sizeof w) != '\0' || strchr(w, '/') != NULL || strlen(w) > 4u)
        return 0;
    for (i = 0; i < sizeof set / sizeof set[0]; i++)
        if (sb_same(w, set[i]))
            return 0;
    return 1;
}

/* Does this only ask? Then the others need not hear of it. */
static int asks(const sbx_cmd *cmd, const char *arg)
{
    static const char *const names[] = {"ops", "getcoords", "procs", "chart", "fix", "where", NULL};
    return one_of(cmd, names) || (cmd != NULL && strcmp(cmd->name, "wind") == 0 && asks_wind(arg));
}

static int skip(ctx *x)
{
    int s;
    sbx_sim_state st;
    if (slice_to_int(slice_cstr(x->arg), 1, SKIP_MAX_S, &s) != 0)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_answer_skip_how));
    if (x->ss->skip_steps > 0)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_answer_skip_again));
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
        return refuse(x, TL(x->lang, server_sweatbox_aircraft_which), line);
    if (strcmp(cmd->name, "skip") == 0)
        return skip(x);
    if (cmd->group == SBX_G_ADD && sb_room(x->b) == 0)
        return refuse(x, "%s", TL(x->lang, server_sweatbox_aircraft_no_room));
    if (strcmp(cmd->name, "land") == 0 && ac->engine != 'H')
        return refuse(x, "%s", TL(x->lang, server_sweatbox_aircraft_no_helo));
    if (strcmp(cmd->name, "say") == 0 && *x->arg != '\0') {
        char f[16];
        (void)word(x->arg, f, sizeof f);
        p = sb_plane_of(ss, x->ac);
        if ((strchr(f, '.') == NULL || khz_of(f) == 0) && p != NULL && sb_say_khz(ss, p) == 0)
            return refuse(x, "%s", TL(x->lang, server_sweatbox_notice_which_frequency));
    }
    x->b->said_khz = 0;
    if (x->c->q->begun == 1) { /* all instructions of a line are one transmission */
        x->c->q->begun = 2;
        sbx_sim_next_line(ss->sim);
    }
    sbx_sim_set_utc(ss->sim, (int)(v2s_wall_ms(x->b->v) / 1000 % 86400));
    sbx_sim_nav_private(ss->sim, ss->nav != NULL && !sb_nav_open(ss, x->c->cid), !ss->nav_shared);
    /* Asked on the frequency, where others listen: what only the owner of the data may know is not said there. */
    x->c->q->ask.own = x->a->way == SB_WAY_RADIO && (cmd->flags & (SBX_C_LISTS | SBX_C_LOOKS)) && ss->nav != NULL &&
                       !ss->nav_shared && sb_nav_open(ss, x->c->cid);
    /* The wind is an aircraft's only if this line names it, not if the one before did. */
    if (sbx_sim_command(ss->sim, strcmp(cmd->name, "wind") == 0 && !x->named ? 0 : x->ac, line, on_out, x->b) != 0) {
        /* The last line is the reason. */
        const char *q = x->b->lines.p, *last = NULL;
        size_t at = 0;
        while (at < x->b->lines.len) {
            last = q + at;
            at += strlen(last) + 1u;
        }
        (void)refuse(x, "%s", last != NULL && *last ? last : TL(x->lang, server_sweatbox_aircraft_impossible));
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
        sb_text t, khz;
        sbt_init(&khz);
        sbt_khz(&khz, x->b->said_khz);
        sbt_init(&t);
        sbt_put(&t, TL(x->lang, server_sweatbox_aircraft_said), khz.s);
        say_text(x->b, &t);
    }
    if (x->b->lines.len == 0 && x->a->way != SB_WAY_V2 && ac != NULL) {
        /* What the state of the aircraft would not tell. */
        sb_text t;
        sbt_init(&t);
        ac = sbx_sim_get(ss->sim, x->ac);
        if (ac != NULL && strcmp(cmd->name, "rename") == 0) {
            sbt_put(&t, TL(x->lang, server_sweatbox_aircraft_renamed), ac->callsign);
        } else if (strcmp(cmd->name, "in") == 0) {
            char s[12];
            const char *what = word(x->arg, s, sizeof s);
            sbt_put(&t, TL(x->lang, server_sweatbox_aircraft_later), s, what);
        }
        say_text(x->b, &t);
    }
    return DONE;
}

/* Does the command need an airport that is not loaded? WAIT: it is done from its beginning when that is there; REFUSED: nobody has it. */
static int waits_for_place(ctx *x, const sbx_cmd *cmd, const char *line)
{
    sb_place *p = NULL;
    char icao[8];
    sb_text t;
    int state;
    sbx_sim_here(x->ss->sim, x->c->at_apt);
    x->ss->apt_unknown[0] = '\0';
    if (sbx_sim_line_wants(x->ss->sim, x->ac, line, icao)) {
    } else if (x->ss->apt_unknown[0] != '\0') { /* one of the library, and nobody has looked yet where it is */
        memcpy(icao, x->ss->apt_unknown, sizeof icao);
    } else {
        /* One about the airport where they work, while its layout is still on its way. */
        if (x->ac != 0 || !(cmd->flags & SBX_C_PLACES) || x->c->at_apt[0] == '\0' || sbx_sim_field(x->ss->sim, x->c->at_apt) != NULL)
            return DONE;
        memcpy(icao, x->c->at_apt, sizeof icao);
    }
    state = x->c->q->redone < 3u ? sb_apt_need(x->ss, icao, 1, x->lang, &p) : V2_SBX_APT_NOBODY;
    if (state == V2_SBX_APT_HERE) {
        sbx_sim_here(x->ss->sim, x->c->at_apt);
        return DONE;
    }
    if (state == V2_SBX_APT_COMING) {
        sb_apt_wait(x->b, x->c, icao);
        return WAIT;
    }
    sb_apt_why(x->b, icao, p != NULL && p->why != 0 ? p->why : SB_NOT_NOW, p != NULL ? p->err : "", x->lang, &t);
    return refuse(x, "%s", t.s);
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
    int again = l->redo == l->at && l->redo != NULL; /* it waited for an airport */
    buf_reset(&b->lines);
    memset(&x, 0, sizeof x);
    x.b = b;
    x.c = c;
    x.lang = c->lang;
    x.a = &l->ask;
    l->ask.own = 0; /* of the command before */
    l->redo = l->at;
    l->redone = again ? (uint8_t)(l->redone + 1u) : 0;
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
        command_over(b, c, TL(x.lang, server_sweatbox_aircraft_not_yours), 0);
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
            sbt_put(&t, TL(x.lang, server_sweatbox_aircraft_unknown), cs);
            command_over(b, c, t.s, 0);
            return;
        }
        if (l->did && (l->did_ac != ac->id || l->did_ss != c->cur)) {
            answer_quiet(b, c); /* the one before it answers for itself */
            l->did_alt = 0;
        }
        l->ac = ac->id;
        l->ss = c->cur;
        x.named = 1;
        if (*rest == '\0')
            did(l, c->cur, ac->id, 0); /* its name alone: what does it do? */
    }
    x.ac = l->ac;
    if (*rest == '\0') { /* nothing between two ';', or a callsign alone */
        command_over(b, c, NULL, 0);
        return;
    }
    (void)word(rest, w, sizeof w);
    cmd = sbx_cmd_read(rest, x.ac != 0, &x.arg); /* "on course" too */
    was = c->cur;
    if (cmd == NULL && !sb_may_operate(b, c)) {
        rc = may_not(&x);
    } else if (cmd == NULL) {
        sb_text t;
        char why[SB_WHY_MAX];
        sbt_init(&t);
        if (sbx_cmd_why(rest, x.lang, why, sizeof why))
            rc = refuse(&x, "%s", why);
        else {
            if (x.ss != NULL && sbx_sim_find(x.ss->sim, w) != NULL)
                sbt_put(&t, TL(x.lang, server_sweatbox_hint_callsign), w);
            else
                sb_hint(w, x.lang, &t);
            rc = w[0] ? refuse(&x, TL(x.lang, server_sweatbox_answer_unknown_command), w)
                      : refuse(&x, "%s", TL(x.lang, server_sweatbox_answer_unknown_long));
            sentence(&x.err, t.s);
        }
    } else if (cmd->flags & SBX_C_DESK) {
        for (i = 0; i < sizeof desk / sizeof desk[0] && strcmp(desk[i].name, cmd->name) != 0; i++) {
        }
        if (i == sizeof desk / sizeof desk[0])
            rc = refuse(&x, TL(x.lang, server_sweatbox_answer_not_yet), cmd->name);
        else if (!(desk[i].flags & F_ALL) && !sb_may_operate(b, c))
            rc = may_not(&x);
        else if ((desk[i].flags & F_SESSION) && x.ss == NULL)
            rc = no_session(&x);
        else if ((cmd->flags & SBX_C_AIRCRAFT) && x.ac == 0)
            rc = refuse(&x, TL(x.lang, server_sweatbox_aircraft_which), cmd->name);
        else
            rc = desk[i].fn(&x);
    } else if (!sb_may_operate(b, c)) {
        rc = may_not(&x);
    } else if (x.ss == NULL) {
        rc = no_session(&x);
    } else if ((rc = waits_for_place(&x, cmd, rest)) == DONE) {
        const sbx_ac *ac = x.ac != 0 ? sbx_sim_get(x.ss->sim, x.ac) : NULL;
        sbt_init(&echo);
        if (ac != NULL)
            sbt_cat(&echo, ac->callsign, ", ", (const char *)NULL);
        sbt_cat(&echo, rest, (const char *)NULL);
        p = x.ac != 0 ? sb_plane_of(x.ss, x.ac) : NULL;
        if (p != NULL && p->s != NULL)
            plane = p->s->id;
        rc = simulate(&x, cmd, rest, &plane);
        x.ss->apt_dirty = 1;
        sb_sess_changed(x.ss);
        if (rc != REFUSED && !asks(cmd, x.arg))
            sb_echo(x.ss, c, echo.s);
    }
    if (rc == WAIT) /* it ends in sb_job_over, or did so already */
        return;
    if (rc == DONE && strcmp(cmd->name, "cm") == 0)
        l->did_alt = feet_of(x.arg); /* on the runway it only makes a note */
    if (rc == DONE)
        did(l, c->cur, cmd->flags & SBX_C_AIRCRAFT || strcmp(cmd->name, "in") == 0 ? x.ac : 0,
            cmd->group == SBX_G_XPDR && strcmp(cmd->name, "say") != 0 ? SB_DID_XPDR
            : cmd->group == SBX_G_PLAN ? SB_DID_PLAN
            : cmd->group == SBX_G_AIR || cmd->group == SBX_G_NAV || cmd->group == SBX_G_APPROACH ? SB_DID_AIR : 0);
    if (rc == DONE && cmd != NULL && (cmd->flags & SBX_C_DESK) && (desk[i].flags & F_ECHO) && c->cur == was &&
        x.ss != NULL)
        sb_echo(x.ss, c, rest);
    emit(b, c, &l->ask, plane);
    command_over(b, c, rc == DONE ? NULL : x.err.s, plane);
}

void sb_commands(sbox *b)
{
    long long t0, t1;
    size_t i;
    int again = 1;
    sb_accounts_refill(b);
    if (b->ncl == 0)
        return;
    t0 = loop_now_us();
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
