/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The status and command files between the GUI client's launcher and its
 * map windows (src/gui/mapstat.c): paths, a status round trip, what is
 * refused, and commands. */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/mapstat.h"

#define NET "991764b04cc971a2205bd400e8b570b9053f2b10b5bb86b4d91930983b057b03"

static void test_paths(void)
{
    char p[256], small[16];
    T_CASE("gui_mapstat paths");
    T_EQ_INT(gms_path("/cfg", NET, 2001, ".json", p, sizeof p), 0);
#ifdef _WIN32
    T_EQ_STR(p, "/cfg\\run\\map-991764b04cc971a2-2001.json");
#else
    T_EQ_STR(p, "/cfg/run/map-991764b04cc971a2-2001.json");
#endif
    T_EQ_INT(gms_path("/cfg", NET, 2001, "", p, sizeof p), 0);
#ifdef _WIN32
    T_EQ_STR(p, "/cfg\\run");
#else
    T_EQ_STR(p, "/cfg/run");
#endif
    T_EQ_INT(gms_path("/cfg", "991764b0", 2001, ".json", p, sizeof p), -1);        /* not a network */
    T_EQ_INT(gms_path("/cfg", NET "zz", 2001, ".json", p, sizeof p), -1);
    T_EQ_INT(gms_path("/cfg", NET, 2001, ".json", small, sizeof small), -1); /* does not fit */
}

static void test_round_trip(void)
{
    gms_status s, r;
    char text[GMS_MAX];
    int n;
    T_CASE("gui_mapstat round trip");
    memset(&s, 0, sizeof s);
    s.state = GMS_RECONNECTING;
    memcpy(s.label, "OBS1", 5);
    s.auth = V2_AUTH_DEVICE;
    s.traffic = 4000000000u;
    memcpy(s.reason, "the server said \"wait\"\n", 24);
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && (size_t)n < sizeof text);
    T_EQ_INT(gms_parse(&r, text, (size_t)n), 0);
    T_EQ_INT(r.state, GMS_RECONNECTING);
    T_EQ_STR(r.label, "OBS1");
    T_EQ_INT(r.auth, V2_AUTH_DEVICE);
    T_ASSERT(r.traffic == 4000000000u);
    T_EQ_STR(r.reason, "the server said \"wait\"\n");
    T_EQ_STR(gms_state_name(GMS_RECONNECTING), "reconnecting");
    T_EQ_INT(r.p2p_offered, 0);
    T_EQ_INT(r.sweatbox, 0);
    T_ASSERT(r.draw_ms == 0);
    T_EQ_STR(r.network, "");
    T_EQ_INT(r.language_said, 0);
    s.language_said = 1; /* the account has none */
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0);
    T_ASSERT(r.language_said && r.language[0] == '\0');
    memcpy(s.language, "pt-BR", sizeof "pt-BR");
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0);
    T_ASSERT(r.language_said);
    T_EQ_STR(r.language, "pt-BR");
    { /* the longest name there can be, whatever it is made of */
        size_t i;
        for (i = 0; i < V2_NETWORK_MAX; i++)
            s.network[i] = i % 2u ? '"' : '\\';
        n = gms_format(&s, text, sizeof text);
        T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0);
        T_EQ_STR(r.network, s.network);
        memcpy(s.network, "Dublin \xe2\x9c\x88", sizeof "Dublin \xe2\x9c\x88");
        n = gms_format(&s, text, sizeof text);
        T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0);
        T_EQ_STR(r.network, "Dublin \xe2\x9c\x88");
    }

    T_EQ_INT(r.wrong_password, 0);
    s.state = GMS_FAILED;
    s.wrong_password = 1;
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0 && r.wrong_password == 1);
    T_EQ_STR(r.reason, s.reason);
    s.wrong_password = 0;
    s.state = GMS_SLOW;
    s.draw_ms = 412;
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0 && r.draw_ms == 412u);
    T_EQ_INT(r.state, GMS_SLOW);
    s.draw_ms = 0;
    s.state = GMS_ONLINE;
    s.auth = -1; /* no login yet */
    s.p2p_offered = s.sweatbox = -1; /* nor word about what the network has */
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0);
    T_EQ_INT(gms_parse(&r, text, (size_t)n), 0);
    T_EQ_INT(r.auth, -1);
    T_EQ_INT(r.p2p_offered, -1);
    T_EQ_INT(r.sweatbox, -1);
    s.p2p_offered = 1;
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0 && r.p2p_offered == 1 && r.sweatbox == -1);
    s.sweatbox = 1;
    n = gms_format(&s, text, sizeof text);
    T_ASSERT(n > 0 && gms_parse(&r, text, (size_t)n) == 0 && r.p2p_offered == 1 && r.sweatbox == 1);
    T_EQ_INT(gms_format(&s, text, 20), -1); /* does not fit */
}

static void test_refused(void)
{
    gms_status r;
    static const char *const bad[] = {
        "", "{}", "[1]", "{\"state\":\"flying\"}", "{\"state\":1}", "{\"state\":\"online\"", "nonsense",
    };
    size_t i;
    T_CASE("gui_mapstat refused");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(gms_parse(&r, bad[i], strlen(bad[i])), -1);
    /* only the state is needed; the rest falls back */
    {
        static const char fallback[] = "{\"state\":\"failed\",\"auth\":\"magic\",\"traffic\":-3}";
        T_EQ_INT(gms_parse(&r, fallback, sizeof fallback - 1u), 0);
    }
    T_EQ_INT(r.state, GMS_FAILED);
    T_EQ_INT(r.auth, -1);
    T_ASSERT(r.traffic == 0);
}

static void test_commands(void)
{
    T_CASE("gui_mapstat commands");
    T_EQ_INT(gms_cmd_parse("show", 4), GMS_CMD_SHOW);
    T_EQ_INT(gms_cmd_parse("close\n", 6), GMS_CMD_CLOSE);
    T_EQ_INT(gms_cmd_parse("close \r\n", 8), GMS_CMD_CLOSE);
    T_EQ_INT(gms_cmd_parse("clos", 4), GMS_CMD_NONE);
    T_EQ_INT(gms_cmd_parse("", 0), GMS_CMD_NONE);
    T_EQ_INT(gms_cmd_parse("showme", 6), GMS_CMD_NONE);
    T_EQ_STR(gms_cmd_name(GMS_CMD_CLOSE), "close");
}

void suite_gui_mapstat(void)
{
    test_paths();
    test_round_trip();
    test_refused();
    test_commands();
}
