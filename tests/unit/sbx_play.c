/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sbx_play.h"

#include <stdarg.h>
#include <string.h>

char play_said[SAY_MAX];   /* the last line a command answered */
unsigned play_lines;       /* and how many */
char play_heard[4000];     /* what was reported since the last time it was cleared */
uint32_t play_khz;
sbx_check play_check;
unsigned char play_done[200][8], play_refused[200];

int play_like(const char *got, const char *sentence)
{
    const char *w = sentence;
    if (*sentence == '\0')
        return 1;
    for (; *w != '\0' && *w != '%'; w++, got++)
        if (*got != *w)
            return 0;
    if (*w == '\0')
        return *got == '\0';
    w += 1 + strcspn(w + 1, "cdfgsux"); /* to the end of the placeholder: something is there */
    if (*w == '\0' || w[1] == '\0')
        return *w != '\0' && *got != '\0';
    while (*got != '\0')
        if (play_like(++got, w + 1))
            return 1;
    return 0;
}

const char *play_text(const char *fmt, ...)
{
    static char kept[16][SAY_MAX];
    static unsigned at;
    char *out = kept[at++ % 16u];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(out, SAY_MAX, fmt, ap);
    va_end(ap);
    return out;
}

int play_was_heard(const char *sentence)
{
    char line[SAY_MAX];
    const char *p = play_heard;
    while (*p != '\0') {
        size_t n = strcspn(p, "\n");
        snprintf(line, sizeof line, "%.*s", (int)n, p);
        if (play_like(line, sentence))
            return 1;
        p += n + (p[n] == '\n');
    }
    return 0;
}

static void on_line(void *ctx, const char *line)
{
    (void)ctx;
    snprintf(play_said, sizeof play_said, "%s", line);
    play_lines++;
}

void play_hear(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    size_t n = strlen(play_heard);
    (void)ud;
    (void)id;
    if (kind == SBX_SAY_RADIO)
        play_khz = khz;
    snprintf(play_heard + n, sizeof play_heard - n, "%s\n", text);
}

/* Which command a line is, and by which of its names. */
static void note(uint32_t id, const char *line, int rc)
{
    size_t n = strcspn(line, " "), i, k = 1;
    const sbx_cmd *c = sbx_cmd_find(line, n);
    const char *a;
    if (c == NULL)
        return;
    for (i = 0; sbx_cmd_at(i) != c; i++) {}
    if (rc != 0) {
        play_refused[i] |= id != 0 || !(c->flags & SBX_C_AIRCRAFT);
        return;
    }
    if (strlen(c->name) == n && strncmp(c->name, line, n) == 0)
        play_done[i][0] = 1;
    for (a = c->aliases; *a != '\0'; k++) {
        size_t m = strcspn(a, " ");
        if (m == n && strncmp(a, line, n) == 0 && k < sizeof play_done[0])
            play_done[i][k] = 1;
        a += m + (a[m] == ' ');
    }
}

static void play_told(sbx_sim *s, uint32_t id, const char *line)
{
    unsigned before = play_check.bad;
    sbx_check_text(&play_check, s, id);
    t_checks++;
    if (play_check.bad > 0 && before == 0)
        t_fail(__FILE__, __LINE__, "after \"%s\": %s", line, play_check.first);
}

int play_cmd(sbx_sim *s, uint32_t id, const char *line)
{
    int rc;
    play_said[0] = '\0';
    play_lines = 0;
    rc = sbx_sim_command(s, id, line, on_line, NULL);
    note(id, line, rc);
    if (rc == 0 && id != 0)
        play_told(s, id, line);
    return rc;
}

void play_airport(const char *file, sbx_apt *a)
{
    FILE *f = fopen(file, "rb");
    static char b[200000];
    size_t n = 0;
    if (f == NULL) {
        t_fail(__FILE__, __LINE__, "cannot open %s", file);
        sbx_apt_init(a);
        return;
    }
    n = fread(b, 1, sizeof b, f);
    fclose(f);
    T_EQ_INT(sbx_apt_read(slice_make(b, n), a, NULL), 0);
}

sbx_sim *play_start_on(const sbx_apt *a, uint64_t seed)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = seed;
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_set_airport(s, a, err, sizeof err), 0);
    play_heard[0] = '\0';
    sbx_check_init(&play_check);
    return s;
}

sbx_sim *play_start(uint64_t seed)
{
    sbx_apt a;
    sbx_sim *s;
    play_airport(EIDW, &a);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    return s;
}

void play_step(sbx_sim *s)
{
    unsigned before = play_check.bad;
    sbx_sim_step(s);
    sbx_check_step(&play_check, s);
    if (play_check.bad > 0 && before == 0)
        t_fail(__FILE__, __LINE__, "%s", play_check.first);
}

void play_run(sbx_sim *s, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0 + 0.5); i++)
        play_step(s);
}

int play_until(sbx_sim *s, uint32_t id, int st, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0); i++) {
        const sbx_ac *c = sbx_sim_get(s, id);
        if (c == NULL)
            return 0;
        if ((int)c->st == st)
            return 1;
        play_step(s);
    }
    return 0;
}

uint32_t play_add(sbx_sim *s, const char *args)
{
    char line[200];
    snprintf(line, sizeof line, "add %s", args);
    T_EQ_INT(play_cmd(s, 0, line), 0);
    return sbx_sim_count(s) > 0 ? sbx_sim_at(s, sbx_sim_count(s) - 1u)->id : 0;
}

const sbx_ac *play_at(const sbx_sim *s, uint32_t id)
{
    static const sbx_ac none;
    const sbx_ac *c = sbx_sim_get(s, id);
    return c != NULL ? c : &none;
}
