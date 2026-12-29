/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The command table of the sweatbox (src/sweatbox/cmd.c). */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/slice.h"
#include "sweatbox/cmd.h"

/* TWRTrainer's language: every command, then its aliases. (`luaw` is ours: what US controllers write for `pos`.) */
static const char *const twr[] = {
    "add", "taxi", "hold stop", "res", "cross", "cto", "ctoc cancel can", "ctomlt", "ctomrt", "pos ph luaw", "hs", "ctopp",
    "nostop nohold", "fh", "tr", "tl", "fph fch", "cm dm", "spd ds is slow sl speed", "erc", "erd", "erb", "elc", "eld",
    "elb", "ef", "land", "tg", "sg", "la", "fs", "go", "ext", "ga", "mlt", "mrt", "msa", "mna", "ps", "tc tcn", "td tdn",
    "tb tbn", "er", "el", "lahso", "ml3 ml360", "mr3 mr360", "m2 m270", "no270", "mls sturn sturns", "mrs", "p pause",
    "un unpause unp u up", "del", "id", "sq", "sqi", "sn", "ss", "remarks", "fp", "vp", "ops stats", "fhn", "sln isn",
    "getcoords", "moveto", "appmode", "setairline"};

static const sbx_cmd *find(const char *w) { return sbx_cmd_find(w, strlen(w)); }

static int plain(const char *s)
{
    for (; *s; s++)
        if (*s < ' ' || *s > '~')
            return 0;
    return 1;
}

static void test_table(void)
{
    size_t i, k, theirs = 0;
    int group = 1, in_group[SBX_G_COUNT] = {0};
    T_CASE("table");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        const char *a = c->aliases, *what;
        T_ASSERT(find(c->name) == c); /* so no name is there twice, or an earlier alias */
        while (*a) {
            k = strcspn(a, " ");
            T_ASSERT(k > 0 && sbx_cmd_find(a, k) == c);
            a += k + (a[k] == ' ');
        }
        T_ASSERT(c->group == group || c->group == group + 1); /* together, in the order of the numbers */
        group = c->group;
        in_group[group]++;
        what = sbx_cmd_what(c, TEXT_ENGLISH);
        k = strlen(what);
        T_ASSERT(k > 0 && k <= SBX_HELP_MAX && what[k - 1u] == '.'); /* of other languages tools/text.c checks the length */
        T_ASSERT(plain(c->name) && plain(c->aliases) && plain(c->params) && plain(what) && plain(c->example));
        T_ASSERT(sbx_cmd_find(c->example, strcspn(c->example, " ")) == c);
        /* an example has parameters if the command has any that are needed, and none if it has none */
        T_ASSERT(c->params[0] || strchr(c->example, ' ') == NULL);
        T_ASSERT(!c->params[0] || c->params[0] == '[' || strchr(c->example, ' ') != NULL);
        T_ASSERT(!(c->flags & SBX_C_DESK) || (c->flags & SBX_C_EXT));
        theirs += !(c->flags & SBX_C_EXT);
    }
    for (i = 1; i < SBX_G_COUNT; i++)
        T_ASSERT(in_group[i] > 0 && sbx_group_name((int)i, TEXT_ENGLISH)[0] != '\0');
    T_ASSERT(sbx_group_name(0, TEXT_ENGLISH)[0] == '\0' && sbx_group_name(-1, TEXT_ENGLISH)[0] == '\0');
    T_ASSERT(sbx_group_name(SBX_G_COUNT, TEXT_ENGLISH)[0] == '\0');
    T_ASSERT(sbx_cmd_at(sbx_cmd_count()) == NULL);

    T_CASE("all of TWRTrainer's, and what is ours is marked");
    T_EQ_INT(theirs, sizeof twr / sizeof twr[0]);
    for (i = 0; i < sizeof twr / sizeof twr[0]; i++) {
        const char *p = twr[i];
        const sbx_cmd *c = sbx_cmd_find(p, strcspn(p, " "));
        T_ASSERT(c != NULL);
        if (c == NULL)
            continue;
        T_ASSERT(!(c->flags & SBX_C_EXT));
        T_EQ_SLICE(slice_make(p, strcspn(p, " ")), c->name);
        p += strcspn(p, " ");
        T_EQ_STR(p + (*p == ' '), c->aliases);
    }

    T_CASE("find");
    T_ASSERT(find("TAXI") == find("taxi") && find("Ph") == find("pos"));
    T_ASSERT(find("tax") == NULL && find("taxii") == NULL && find("") == NULL && find("slow sl") == NULL);
    T_ASSERT(sbx_cmd_find("taxi a b", 4) == find("taxi"));
    T_ASSERT(find("watch")->flags & SBX_C_HIDDEN);
}

static void test_said(void)
{
    static const struct {
        const char *line, *cmd, *args;
        int alone; /* also when it is for no aircraft */
    } T[] = {{"on course", "rejoin", "", 1},           {"  On  Course  DUB", "rejoin", "DUB", 1},   {"proceed on course", "rejoin", "", 1},
             {"proceed on course, dub", "rejoin", "dub", 1}, {"resume own navigation", "rejoin", "", 0}, {"resume nav", "rejoin", "", 0},
             {"resume nav at dub", "rejoin", "at dub", 0}, {"RESUME FLIGHT PLAN", "rejoin", "", 0},     {"own navigation", "rejoin", "", 1},
             {"cleared as filed", "asfiled", "", 1},   {"as filed", "asfiled", "", 1},              {"asfiled", "asfiled", "", 1},
             {"onc", "rejoin", "", 1},                 {"oncourse dub", "rejoin", "dub", 1},        {"proceed dub on course", "dct", "dub on course", 1},
             {"resume exam 3", "resume", "exam 3", 1}, {"resume nav exam", "resume", "nav exam", 1}, {"resume", "resume", "", 1}};
    const char *rest;
    size_t i;
    T_CASE("said in several words");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        const sbx_cmd *c = sbx_cmd_read(T[i].line, 1, &rest);
        t_checks++;
        if (c == NULL || strcmp(c->name, T[i].cmd) != 0 || strcmp(rest, T[i].args) != 0)
            t_fail(__FILE__, __LINE__, "\"%s\" is \"%s\" with \"%s\"", T[i].line, c != NULL ? c->name : "", rest);
        c = sbx_cmd_read(T[i].line, 0, NULL);
        t_checks++;
        if (c == NULL || strcmp(c->name, T[i].alone ? T[i].cmd : "resume") != 0)
            t_fail(__FILE__, __LINE__, "\"%s\" for no aircraft is \"%s\"", T[i].line, c != NULL ? c->name : "");
    }
    T_ASSERT(sbx_cmd_read("on", 1, &rest) == NULL && rest[0] == '\0');
    T_ASSERT(sbx_cmd_read("nonsense on course", 1, &rest) == NULL && strcmp(rest, "on course") == 0);
    T_ASSERT(sbx_cmd_read("", 1, NULL) == NULL && sbx_cmd_read("cleared", 1, NULL) == NULL && sbx_cmd_read("on coursework", 1, NULL) == NULL);
    T_ASSERT(sbx_cmd_said("on course", "asfiled") == NULL);
}

static void test_address(void)
{
    static const char *const none[] = {"", ",", "A, taxi", "taxi a b", "say hello, world", "EIN 123, taxi", "EIN12345678, p",
                                       "EIN.1, p", "EIN123", "\xc3\x89IN, p"};
    char cs[11];
    const char *rest = NULL;
    size_t i;
    T_CASE("address");
    T_ASSERT(sbx_cmd_address("EIN123, taxi a b 28R", cs, sizeof cs, &rest));
    T_EQ_STR(cs, "EIN123");
    T_EQ_STR(rest, "taxi a b 28R");
    T_ASSERT(sbx_cmd_address("  eidw_i_gnd,p", cs, sizeof cs, &rest));
    T_EQ_STR(cs, "EIDW_I_GND");
    T_EQ_STR(rest, "p");
    T_ASSERT(sbx_cmd_address("EI-ABC,  ", cs, sizeof cs, &rest));
    T_EQ_STR(cs, "EI-ABC");
    T_EQ_STR(rest, "");
    for (i = 0; i < sizeof none / sizeof none[0]; i++) {
        memcpy(cs, "same", 5);
        T_ASSERT(!sbx_cmd_address(none[i], cs, sizeof cs, &rest));
        T_EQ_STR(cs, "same");
    }
    T_ASSERT(!sbx_cmd_address("EIN123, p", cs, 6, &rest) && sbx_cmd_address("EIN123, p", cs, 7, &rest));
}

/* All parts of a line, '/' between them. */
static const char *parts(const char *line)
{
    static char all[200];
    char one[100];
    size_t n = 0;
    int first = 1;
    do {
        line = sbx_cmd_split(line, one, sizeof one);
        if (!first)
            all[n++] = '/';
        first = 0;
        memcpy(all + n, one, strlen(one));
        n += strlen(one);
    } while (line != NULL);
    all[n] = '\0';
    return all;
}

static void test_split(void)
{
    char small[5];
    T_CASE("split");
    T_EQ_STR(parts("taxi a b 28r"), "taxi a b 28r");
    T_EQ_STR(parts(" taxi a b 28r ;pos;  sq 2000  "), "taxi a b 28r/pos/sq 2000");
    T_EQ_STR(parts("EIN123, sn; cto"), "EIN123, sn/cto");
    T_EQ_STR(parts(""), "");
    T_EQ_STR(parts(";; p;"), "//p/");
    T_EQ_STR(parts("sn; say hello; it is me"), "sn/say hello; it is me");
    T_EQ_STR(parts("EIN123, SAY one; two"), "EIN123, SAY one; two");
    T_EQ_STR(parts("in 30 say one; two"), "in 30 say one; two");
    T_EQ_STR(parts("in 30 EIN123, in 5 remarks one; two"), "in 30 EIN123, in 5 remarks one; two");
    T_EQ_STR(parts("in 30 cto; p"), "in 30 cto/p");
    T_EQ_STR(parts("in; say a; b"), "in/say a; b");
    T_EQ_STR(parts("sayings; p"), "sayings/p");
    T_CASE("too long is nothing, not half of it");
    T_ASSERT(sbx_cmd_split("delal; p", small, sizeof small) != NULL);
    T_EQ_STR(small, "");
    T_ASSERT(sbx_cmd_split("back; p", small, sizeof small) != NULL);
    T_EQ_STR(small, "back");
}

void suite_sbx_cmd(void)
{
    test_said();
    test_table();
    test_address();
    test_split();
}
