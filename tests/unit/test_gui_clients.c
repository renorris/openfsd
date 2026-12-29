/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The user's clients on the launcher, the pure half: where each is
 * (src/gui/adapters.c), its row's state and words (clistat.c), requests and
 * links from outside (request.c), and what settings keep of them. */
#include <stdio.h>
#include <string.h>

#include "../../adapters/native/wire.h"
#include "core/buf.h"
#include "core/text.h"
#include "gui/adapters.h"
#include "gui/clistat.h"
#include "gui/mapstat.h"
#include "gui/request.h"
#include "gui/settings.h"
#include "gui/update.h"
#include "harness.h"
#include "suites.h"
#include "text/gui.h"

/* A text as the program puts it together; the last few of them stay. */
static const char *said(const char *fmt, ...) TEXT_PRINTF(1, 2);
static const char *said(const char *fmt, ...)
{
    static char z[8][GCS_SAY_MAX + 400u];
    static unsigned at;
    char *out = z[at++ % 8u];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(out, sizeof z[0], fmt, ap);
    va_end(ap);
    return out;
}

/* ---- a computer to look on ---- */

typedef struct {
    const char *files[8];      /* programs that are there */
    const char *reg[3];        /* key, value, data */
    const char *list[4][2];    /* installed programs: name, directory */
    const char *version;
} pc;

static int same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

static int give(const char *z, char *out, size_t cap)
{
    size_t n = strlen(z);
    if (n >= cap)
        return -1;
    memcpy(out, z, n + 1u);
    return 0;
}

static int t_env(void *ud, const char *name, char *out, size_t cap)
{
    static const char *const env[][2] = {{"LOCALAPPDATA", "C:\\Users\\Zo\xc3\xab\\AppData\\Local"},
                                         {"ProgramFiles", "C:\\Program Files"},
                                         {"ProgramFiles(x86)", "C:\\Program Files (x86)"},
                                         {"HOME", "/home/zoe"}};
    size_t i;
    (void)ud;
    for (i = 0; i < sizeof env / sizeof env[0]; i++)
        if (strcmp(env[i][0], name) == 0)
            return give(env[i][1], out, cap);
    return -1;
}

static int t_exists(void *ud, const char *path)
{
    const pc *c = ud;
    size_t i;
    for (i = 0; i < 8 && c->files[i] != NULL; i++)
        if (same(c->files[i], path))
            return 1;
    return 0;
}

static int t_reg(void *ud, const char *key, const char *value, char *out, size_t cap)
{
    const pc *c = ud;
    if (c->reg[0] == NULL || !same(c->reg[0], key) || !same(c->reg[1], value))
        return -1;
    return give(c->reg[2], out, cap);
}

static int t_installed(void *ud, const char *listed, int i, char *dir, size_t cap)
{
    const pc *c = ud;
    size_t k;
    for (k = 0; k < 4 && c->list[k][0] != NULL; k++) {
        char head[64];
        size_t n = strlen(listed);
        if (strlen(c->list[k][0]) < n)
            continue;
        memcpy(head, c->list[k][0], n);
        head[n] = '\0';
        if (same(head, listed) && i-- == 0)
            return give(c->list[k][1], dir, cap);
    }
    return -1;
}

static int t_version(void *ud, const char *path, char *out, size_t cap)
{
    const pc *c = ud;
    (void)path;
    return c->version != NULL ? give(c->version, out, cap) : -1;
}

static gad_found look(const pc *c, int os, const char *id, const char *chosen)
{
    gad_probe p;
    gad_found f;
    union {
        const pc *c;
        void *v;
    } ud;
    ud.c = c;
    memset(&p, 0, sizeof p);
    p.ud = ud.v;
    p.os = os;
    p.env = t_env;
    p.exists = t_exists;
    p.reg = t_reg;
    p.installed = t_installed;
    p.version = t_version;
    gad_detect(gad_find(id), &p, chosen, &f);
    return f;
}

static void test_table(void)
{
    static const char *const ids[] = {"vpilot", "xpilot", "swift", "euroscope", "vatsys", "vrc"};
    char z[64];
    size_t i;
    T_CASE("gui clients: the six");
    T_EQ_INT((long long)gad_count(), 6);
    for (i = 0; i < 6; i++) {
        const gad_info *a = gad_find(ids[i]);
        T_ASSERT(a != NULL);
        if (a == NULL)
            continue;
        T_ASSERT(gup_adapter_id_ok(a->id));
        T_ASSERT(a->name[0] && text_get(TEXT_ENGLISH, a->about)[0] && a->exe[0] != NULL && a->listed != NULL && a->win_dir[0] != NULL);
        T_EQ_INT(a->kind, i < 3 ? GAD_PILOT : GAD_ATC);
        T_EQ_INT(gad_index(ids[i]), (long long)i);
    }
    T_ASSERT(gad_find("nope") == NULL && gad_find(NULL) == NULL && gad_at(6) == NULL);
    T_EQ_INT(gad_program(gad_find("vpilot"), "windows-x86_64", z, sizeof z), 0);
    T_EQ_STR(z, "OpenfsdVpilot.exe");
    T_EQ_INT(gad_program(gad_find("vrc"), "windows-x86_64", z, sizeof z), 0);
    T_EQ_STR(z, "openfsd-vrc.exe");
    T_EQ_INT(gad_program(gad_find("xpilot"), "macos", z, sizeof z), 0);
    T_EQ_STR(z, "openfsd-xpilot");
    T_EQ_INT(gad_program(gad_find("xpilot"), "macos", z, 5), -1);
}

static void test_detect(void)
{
    static const pc empty = {{NULL}, {NULL}, {{NULL}}, NULL};
    gad_found f;
    size_t i;
    T_CASE("gui clients: a computer without any");
    for (i = 0; i < gad_count(); i++) {
        T_ASSERT(!look(&empty, GAD_WINDOWS, gad_at(i)->id, NULL).found);
        T_ASSERT(!look(&empty, GAD_MACOS, gad_at(i)->id, "").found);
        T_ASSERT(!look(&empty, GAD_LINUX, gad_at(i)->id, NULL).found);
    }
    T_CASE("gui clients: in the usual directory");
    {
        static const pc c = {{"C:\\Users\\Zo\xc3\xab\\AppData\\Local\\vPilot\\vPilot.exe",
                              "C:\\Program Files (x86)\\vatSys\\bin\\vatSys.exe", NULL},
                             {NULL}, {{NULL}}, "3.12.1"};
        f = look(&c, GAD_WINDOWS, "vpilot", NULL);
        T_ASSERT(f.found);
        T_EQ_STR(f.dir, "C:\\Users\\Zo\xc3\xab\\AppData\\Local\\vPilot");
        T_EQ_STR(f.version, "3.12.1");
        f = look(&c, GAD_WINDOWS, "vatsys", NULL);
        T_ASSERT(f.found);
        T_EQ_STR(f.dir, "C:\\Program Files (x86)\\vatSys");
        T_ASSERT(!look(&c, GAD_WINDOWS, "vrc", NULL).found);
    }
    T_CASE("gui clients: where its installer says");
    {
        static const pc c = {{"D:\\Flying\\vPilot\\vPilot.exe", NULL},
                             {"Software\\vPilot", "Install_Dir", "D:\\Flying\\vPilot\\"}, {{NULL}}, NULL};
        f = look(&c, GAD_WINDOWS, "vpilot", NULL);
        T_ASSERT(f.found);
        T_EQ_STR(f.dir, "D:\\Flying\\vPilot");
        T_EQ_STR(f.version, "");
    }
    T_CASE("gui clients: the list of installed programs, past others of a like name");
    {
        static const pc c = {{"E:\\VRC\\VRC.exe", "E:\\VRChat\\VRChat.exe", NULL}, {NULL},
                             {{"VRChat", "E:\\VRChat"}, {"VRC 1.3", "E:\\VRC"}, {NULL, NULL}}, "1.3"};
        f = look(&c, GAD_WINDOWS, "vrc", NULL);
        T_ASSERT(f.found);
        T_EQ_STR(f.dir, "E:\\VRC");
    }
    T_CASE("gui clients: removed, but still registered");
    {
        static const pc c = {{NULL}, {"Software\\vPilot", "Install_Dir", "D:\\Gone"},
                             {{"EuroScope", "D:\\Gone too"}, {NULL, NULL}}, NULL};
        T_ASSERT(!look(&c, GAD_WINDOWS, "vpilot", NULL).found);
        T_ASSERT(!look(&c, GAD_WINDOWS, "euroscope", NULL).found);
    }
    T_CASE("gui clients: the user's directory comes first, and a wrong one does not hide the rest");
    {
        static const pc c = {{"C:\\Program Files (x86)\\EuroScope\\EuroScope.exe", "D:\\ES\\EuroScope.exe", NULL}, {NULL},
                             {{NULL}}, NULL};
        T_EQ_STR(look(&c, GAD_WINDOWS, "euroscope", "D:\\ES").dir, "D:\\ES");
        T_EQ_STR(look(&c, GAD_WINDOWS, "euroscope", "\"D:\\ES\\EuroScope.exe\"").dir, "D:\\ES");
        T_EQ_STR(look(&c, GAD_WINDOWS, "euroscope", "D:\\Nothing").dir, "C:\\Program Files (x86)\\EuroScope");
    }
    T_CASE("gui clients: macOS and Linux");
    {
        static const pc c = {{"/Applications/xPilot/xPilot.app", "/home/zoe/xPilot/xPilot.AppImage", "/opt/other", NULL},
                             {NULL}, {{NULL}}, NULL};
        static const pc both = {{"/Applications/xPilot/xPilot.app", "/Applications/xPilot.app", NULL}, {NULL}, {{NULL}},
                                "4.0.0-beta.9"};
        T_EQ_STR(look(&c, GAD_MACOS, "xpilot", NULL).dir, "/Applications/xPilot/xPilot.app");
        T_EQ_STR(look(&c, GAD_LINUX, "xpilot", NULL).dir, "/home/zoe/xPilot/xPilot.AppImage");
        T_EQ_STR(look(&c, GAD_LINUX, "xpilot", "/opt/other").dir, "/opt/other");
        T_ASSERT(!look(&c, GAD_MACOS, "vpilot", NULL).found);
        /* an old one beside the new one */
        T_EQ_STR(look(&both, GAD_MACOS, "xpilot", NULL).dir, "/Applications/xPilot.app");
        T_EQ_STR(look(&both, GAD_MACOS, "xpilot", NULL).version, "4.0.0-beta.9");
        T_EQ_STR(look(&both, GAD_MACOS, "xpilot", "/Applications/xPilot/xPilot.app").dir, "/Applications/xPilot/xPilot.app");
        T_EQ_STR(look(&c, GAD_MACOS, "xpilot", NULL).version, "");
    }
}

static void test_dir_clean(void)
{
    static const char *const ok[][3] = {
        {"vpilot", "C:\\vPilot", "C:\\vPilot"},
        {"vpilot", "  \"C:\\vPilot\\vPilot.exe\" ", "C:\\vPilot"},
        {"vpilot", "C:/vPilot/vpilot.EXE", "C:/vPilot"},
        {"vatsys", "C:\\vatSys\\bin\\vatSys.exe", "C:\\vatSys"},
        {"vatsys", "C:\\vatSys\\bin\\", "C:\\vatSys"},
        {"vrc", "\\\\server\\share\\VRC", "\\\\server\\share\\VRC"},
        {"xpilot", "/opt/xPilot/", "/opt/xPilot"},
    };
    static const char *const bad[] = {"", "  ", "\"\"", "vPilot", "..\\vPilot", "C:", "C:vPilot", "C:\\a\nb", "C:\\a\"b",
                                      "--client"};
    char out[GAD_DIR_MAX], big[GAD_DIR_MAX + 8];
    size_t i;
    T_CASE("gui clients: a directory the user gives");
    for (i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        T_EQ_INT(gad_dir_clean(gad_find(ok[i][0]), ok[i][1], out), 0);
        T_EQ_STR(out, ok[i][2]);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(gad_dir_clean(gad_find("vpilot"), bad[i], out), -1);
    memset(big, 'a', sizeof big);
    memcpy(big, "C:\\", 3);
    big[sizeof big - 1u] = '\0';
    T_EQ_INT(gad_dir_clean(gad_find("vpilot"), big, out), -1);
}

static void test_versions(void)
{
    T_CASE("gui clients: the versions an adapter works with");
    T_ASSERT(gad_version_listed("3.12.1", "3.12.1"));
    T_ASSERT(gad_version_listed("3.12.1.0", "3.11.0 3.12.1"));
    T_ASSERT(gad_version_listed("1.3", "1.3.0"));
    T_ASSERT(!gad_version_listed("3.12.10", "3.12.1"));
    T_ASSERT(!gad_version_listed("3.12.1", "3.12.10 3.12"));
    T_ASSERT(gad_version_listed("", "3.12.1"));
    T_ASSERT(gad_version_listed("3.12.1", ""));
    T_ASSERT(gad_version_listed("3.12.1", "  "));
}

static void test_known_as(void)
{
    static const char list[] = "1.4.1=0.9.1 1.4.2=0.9.12 1.3.0=#5300000";
    static const struct {
        const char *id, *file, *builds, *shown;
    } t[] = {
        {"vpilot", "3.12.1", "", "3.12.1"},    /* what the file says is what people say */
        {"vpilot", "3.12.1", list, "3.12.1"},
        {"vatsys", "0.9.1", list, "1.4.1"},    /* it is not */
        {"vatsys", "0.9.12", list, "1.4.2"},
        {"vatsys", "0.9.123", list, ""},       /* a build nobody has listed: rather nothing */
        {"vatsys", "0.9.1", "", ""},           /* no list yet */
        {"vrc", "#5300000", list, "1.3.0"},    /* the file says nothing */
        {"vrc", "#530000", list, ""},          /* never a size */
        {"vrc", "#5300000", "", ""},
        {"vrc", "", list, ""},
        {"vrc", "1.3.1", list, "1.3.1"},       /* a later one that does say */
        {"vrc", "#1", "=#1 x #1", ""},         /* lines the reader refuses */
    };
    char out[32], tiny[5];
    size_t i;
    T_CASE("gui clients: the version people know a client by");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        int r = gad_version_shown(gad_find(t[i].id), t[i].file, t[i].builds, out, sizeof out);
        T_EQ_STR(out, t[i].shown);
        T_EQ_INT(r, t[i].shown[0] ? 0 : -1);
    }
    T_EQ_INT(gad_version_shown(gad_find("vrc"), "#5300000", list, tiny, sizeof tiny), -1);
    T_EQ_STR(tiny, "");
}

/* ---- links ---- */

#define KEY "l7YkjccJPuSfqablrl8RBVasaCtjntQ3bk37e_hgpn4"

/* The key's text as openfsd writes it, from a round trip of a made key. */
static void make_link(char out[JOINLINK_MAX + 1], const char *host, uint16_t port, uint8_t fill)
{
    uint8_t pub[32];
    memset(pub, fill, sizeof pub);
    T_ASSERT(joinlink_format(out, JOINLINK_MAX + 1, host, port, pub) > 0);
}

static void test_links(void)
{
    char good[JOINLINK_MAX + 1], out[JOINLINK_MAX + 1], z[600];
    size_t i;
    make_link(good, "fly.example.net", 6810, 7);
    T_CASE("gui clients: a link from outside is a join link or nothing");
    T_EQ_INT(greq_link(good, out), 0);
    T_EQ_STR(out, good);
    (void)snprintf(z, sizeof z, "OPENFSD%s", good + 7);
    T_EQ_INT(greq_link(z, out), 0); /* browsers may change the scheme's case */
    T_EQ_STR(out, good);
    {
        static const char *const tail[] = {" ", " --map", "\" --config x", "\n", "%22", "&calc", "'", ";ls", "\\", "\x01"};
        for (i = 0; i < sizeof tail / sizeof tail[0]; i++) {
            (void)snprintf(z, sizeof z, "%s%s", good, tail[i]);
            T_EQ_INT(greq_link(z, out), -1);
            T_EQ_STR(out, "");
        }
    }
    {
        static const char *const bad[] = {"", "openfsd://", "openfsd:", "https://example.net", "file:///etc/passwd",
                                          "openfsd://host", "openfsd://host:6810", "openfsd://host:6810#",
                                          "openfsd://host:0#" KEY, "openfsd://host:99999#" KEY, "openfsd://a b:1#" KEY,
                                          "openfsd://-x:6810#" KEY, "openfsd://user@host:6810#" KEY, "openfsd://$(x):1#" KEY};
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            if (greq_link(bad[i], out) != -1 || out[0])
                t_fail(__FILE__, __LINE__, "\"%s\" was taken for a join link", bad[i]);
            t_checks++;
        }
    }

    T_CASE("gui clients: a link on the command line cannot bring options along");
    {
        char prog[] = "openfsd-client", url[] = "--url", cfg[] = "--config", dir[] = "/x", map[] = "--map", page[] = "https://x";
        char *a1[] = {prog, url, good}, *a2[] = {prog, cfg, dir, url, good}, *a3[] = {prog, url, good, cfg, dir},
             *a4[] = {prog, good}, *a5[] = {prog, good, map}, *a6[] = {prog, url}, *a7[] = {prog, map},
             *a8[] = {prog, url, page};
        T_EQ_INT(greq_args(3, a1, out), GREQ_ARGS_OK);
        T_EQ_STR(out, good);
        T_EQ_INT(greq_args(5, a2, out), GREQ_ARGS_OK);
        T_EQ_INT(greq_args(5, a3, out), GREQ_ARGS_REFUSED);
        T_EQ_STR(out, "");
        T_EQ_INT(greq_args(2, a4, out), GREQ_ARGS_OK);
        T_EQ_INT(greq_args(3, a5, out), GREQ_ARGS_NONE); /* main.c knows no such option: refused there */
        T_EQ_INT(greq_args(2, a6, out), GREQ_ARGS_REFUSED);
        T_EQ_INT(greq_args(2, a7, out), GREQ_ARGS_NONE);
        T_EQ_INT(greq_args(3, a8, out), GREQ_ARGS_BAD);
        T_EQ_INT(greq_args(1, a1, out), GREQ_ARGS_NONE);
    }
}

static int request(greq *r, const char *z) { return greq_parse(r, z, strlen(z)); }

static void test_requests(void)
{
    char good[JOINLINK_MAX + 1], z[GREQ_MAX + 2];
    greq r, q;
    int n;
    make_link(good, "2001:db8::1", 6810, 9);
    T_CASE("gui clients: requests between two starts of the launcher");
    memset(&r, 0, sizeof r);
    T_EQ_INT(greq_format(&r, z, sizeof z), -1);
    r.kind = GREQ_SHOW;
    n = greq_format(&r, z, sizeof z);
    T_EQ_STR(z, "show\n");
    T_ASSERT(n == 5 && greq_parse(&q, z, 5) == 0 && q.kind == GREQ_SHOW);
    r.kind = GREQ_JOIN;
    memcpy(r.link, good, strlen(good) + 1u);
    n = greq_format(&r, z, sizeof z);
    T_ASSERT(n > 0 && greq_parse(&q, z, (size_t)n) == 0 && q.kind == GREQ_JOIN);
    T_EQ_STR(q.link, good);
    r.kind = GREQ_LAUNCH;
    memcpy(r.id, "vrc", 4);
    n = greq_format(&r, z, sizeof z);
    T_ASSERT(n > 0 && greq_parse(&q, z, (size_t)n) == 0 && q.kind == GREQ_LAUNCH);
    T_EQ_STR(q.id, "vrc");
    T_EQ_INT(greq_format(&r, z, 5), -1);
    /* the client's own windows */
    T_ASSERT(request(&q, "launch sweatbox\n") == 0 && q.kind == GREQ_LAUNCH);
    T_EQ_STR(q.id, "sweatbox");
    T_EQ_INT(greq_window(q.id), GUI_WIN_SWEATBOX);
    T_EQ_INT(request(&q, "launch map\n"), 0);
    T_EQ_INT(greq_window(q.id), GUI_WIN_MAP);
    T_EQ_INT(greq_window("vrc"), -1);
    /* a link that does not work still opens the page that says so */
    T_EQ_INT(request(&q, "join https://x"), 0);
    T_ASSERT(q.kind == GREQ_JOIN && q.link[0] == '\0');
    T_EQ_INT(request(&q, ""), -1);
    T_EQ_INT(request(&q, "launch ../x\n"), -1);
    T_EQ_INT(greq_parse(&q, "launch vrc\0x", 12), -1);
    T_EQ_INT(request(&q, "format c:\n"), -1);
    T_ASSERT(q.kind == GREQ_NONE);
}

static void test_match(void)
{
    static gset s;
    char a[JOINLINK_MAX + 1], b[JOINLINK_MAX + 1];
    gset_net n;
    int i;
    gset_defaults(&s);
    make_link(a, "fly.example.net", 6810, 1);
    gset_net_init(&n, a);
    T_EQ_INT(gset_net_add(&s, &n), 0);
    make_link(a, "atc.example.net", 6810, 2);
    gset_net_init(&n, a);
    T_EQ_INT(gset_net_add(&s, &n), 1);
    T_CASE("gui clients: a link against the saved networks");
    make_link(b, "ATC.example.net", 6810, 2);
    T_EQ_INT(greq_match(&s, b, &i), GREQ_NET_SAVED);
    T_EQ_INT(i, 1);
    make_link(b, "atc.example.net", 6811, 2);
    T_EQ_INT(greq_match(&s, b, &i), GREQ_NET_MOVED);
    T_EQ_INT(i, 1);
    /* the same address with another key is another network, never the saved one */
    make_link(b, "fly.example.net", 6810, 3);
    T_EQ_INT(greq_match(&s, b, &i), GREQ_NET_NEW);
    T_EQ_INT(i, -1);
}

/* ---- rows ---- */

static gcs_in row(const char *id)
{
    gcs_in in;
    memset(&in, 0, sizeof in);
    in.a = gad_find(id);
    in.found = 1;
    in.version = "3.12.1";
    in.installed = "";
    in.listed = GCS_LIST_YES;
    in.supports = "3.12.1";
    in.percent = -1;
    in.why = "";
    in.since_start = -1.0;
    in.exit_code = -1;
    in.on = "";
    in.windows = 1;
    return in;
}

static int status(gcs_file *f, const char *z) { return gcs_parse(f, z, strlen(z)); }

#define ROW(want_state, want_enabled, want_text)                                                                       \
    do {                                                                                                               \
        gcs_decide(&in, &o);                                                                                           \
        T_EQ_INT(o.state, want_state);                                                                                 \
        T_EQ_INT(o.enabled, want_enabled);                                                                             \
        T_EQ_STR(o.text, want_text);                                                                                   \
    } while (0)

static void test_rows(void)
{
    gcs_in in;
    gcs_out o;
    static const char online[] =
        "{\"attached\":true,\"client_connected\":true,\"online\":true,\"reconnecting\":false,\"callsign\":\"EIN123\","
        "\"lines_in\":10,\"stopped\":false,\"error\":\"\",\"rtt_ms\":12}";
    T_CASE("gui clients: before a start");
    in = row("vpilot");
    ROW(GCS_READY, 1, "");
    T_EQ_STR(o.button, said(T(gui_clients_fly), "vPilot"));
    in = row("euroscope");
    ROW(GCS_READY, 1, "");
    T_EQ_STR(o.button, said(T(gui_clients_control), "EuroScope"));
    in.found = 0;
    ROW(GCS_ABSENT, 0, T(gui_clients_absent));
    in = row("vrc");
    in.listed = GCS_LIST_NO;
    ROW(GCS_NONE, 0, said(T(gui_clients_no_adapter), "VRC"));
    in.windows = 0;
    ROW(GCS_NONE, 0, said(T(gui_clients_no_adapter_here), "VRC"));
    in.installed = "1.0.0"; /* taken off the list: what is here still starts */
    ROW(GCS_READY, 1, "");
    in = row("vrc");
    in.listed = GCS_LIST_UNKNOWN; /* before the list is here */
    ROW(GCS_READY, 1, "");
    in = row("vpilot");
    in.version = "3.13.0";
    in.supports = "3.11.2 3.12.0 3.12.1";
    {
        char two[100], three[100];
        text_snprintf(two, sizeof two, T(gui_clients_list_more), "3.11.2", "3.12.0");
        text_snprintf(three, sizeof three, T(gui_clients_list_and), two, "3.12.1");
        ROW(GCS_READY, 1, said(T(gui_clients_may_not_work), "vPilot 3.13.0", "vPilot", three));
    }

    T_CASE("gui clients: getting the adapter");
    in = row("vpilot");
    in.working = 1;
    ROW(GCS_WORKING, 0, said(T(gui_clients_getting), "vPilot"));
    in.percent = 40;
    ROW(GCS_WORKING, 0, said(T(gui_clients_getting_percent), "vPilot", 40));
    in.working = 0;
    in.why = T(gui_adapters_damaged);
    ROW(GCS_FAILED, 1, said(T(gui_clients_get_failed), "vPilot", T(gui_adapters_damaged)));

    T_CASE("gui clients: a set-up of the client's own first");
    in = row("swift");
    in.installed = "1.0.0";
    in.alive = 1;
    in.since_start = 1000.0; /* no time limit */
    T_EQ_INT(status(&in.file, "{\"online\":false,\"stopped\":false,\"preparing\":true,\"message\":\"Finish  it\\u0000\"}"), 0);
    T_EQ_INT(status(&in.file, "{\"online\":false,\"stopped\":false,\"preparing\":true,"
                              "\"message\":\" Finish\\n\\u0007the \\u0085 set-up\\u007f. \"}"), 0);
    ROW(GCS_PREPARING, 0, "Finish the set-up .");
    in.file.age = 100.0; /* the computer slept: still, while its process is there */
    ROW(GCS_PREPARING, 0, "Finish the set-up .");
    T_EQ_INT(gcs_live(&in.file, 1), 1);
    T_EQ_INT(gcs_live(&in.file, 0), 0);
    in.file.age = 0.0;
    in.alive = 0; /* started by an openfsd client before this one */
    in.since_start = -1.0;
    ROW(GCS_PREPARING, 0, "Finish the set-up .");
    T_EQ_INT(status(&in.file, "{\"stopped\":false,\"preparing\":true}"), 0);
    ROW(GCS_PREPARING, 0, said(T(gui_clients_finish_setup), "swift"));
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"preparing\":true,\"message\":\"x\"}"), 0);
    ROW(GCS_READY, 1, "");
    {
        /* a text of any length: cut between characters, never through one */
        static const char head[] = "{\"preparing\":true,\"message\":\"";
        char z[3000];
        size_t n, k;
        for (n = 0; n < 4; n++) {
            gcs_file f;
            char *p = z;
            memset(&f, 0, sizeof f);
            memcpy(p, head, sizeof head - 1u);
            p += sizeof head - 1u;
            for (k = 0; k < n; k++)
                *p++ = 'a';
            for (k = 0; k < 800; k++, p += 3)
                memcpy(p, "\xe2\x82\xac", 3); /* the euro sign: three bytes */
            memcpy(p, "\"}", 3);
            T_EQ_INT(status(&f, z), 0);
            k = strlen(f.message);
            T_ASSERT(f.preparing && k < GCS_SAY_MAX && k > GCS_SAY_MAX - 8u);
            T_EQ_STR(f.message + k - 6, "\xe2\x82\xac...");
        }
    }

    T_CASE("gui clients: a start");
    in = row("vpilot");
    in.installed = "1.0.0";
    in.since_start = 2.0;
    in.alive = 1;
    ROW(GCS_STARTING, 0, said(T(gui_clients_starting), "vPilot"));
    in.alive = 0;
    in.exit_code = 0; /* its program has done its part: the adapter in the client says the rest */
    ROW(GCS_STARTING, 0, said(T(gui_clients_starting), "vPilot"));
    in.since_start = 61.0;
    ROW(GCS_READY, 1, said(T(gui_clients_closed), "vPilot"));
    in.alive = 1;
    in.exit_code = -1;
    ROW(GCS_FAILED, 1, said(T(gui_clients_not_started_yet), "vPilot"));

    T_CASE("gui clients: a start, second by second");
    {
        enum { STARTS, SLOW, OPEN, HANGS };
        const char *text[4];
        /* status: it writes one; window: it has one */
        static const struct {
            double t;
            int status, window, state, on;
            int text;
        } v[] = {
            /* the adapter's word comes long before the window */
            {0.5, 0, 0, GCS_STARTING, 0, STARTS}, {3.0, 1, 0, GCS_STARTING, 0, STARTS},
            {14.9, 1, 0, GCS_STARTING, 0, STARTS}, {15.0, 1, 0, GCS_STARTING, 0, SLOW},
            {20.0, 1, 1, GCS_RUNNING, 0, OPEN}, {300.0, 1, 1, GCS_RUNNING, 0, OPEN},
            /* a window at once */
            {0.6, 1, 1, GCS_RUNNING, 0, OPEN},
            /* a window, and nothing said yet */
            {2.0, 0, 1, GCS_STARTING, 0, STARTS}, {59.9, 0, 1, GCS_STARTING, 0, SLOW},
            /* never one: what the adapter says holds in the end */
            {59.9, 1, 0, GCS_STARTING, 0, SLOW}, {60.0, 1, 0, GCS_RUNNING, 0, OPEN},
            /* and never a word */
            {59.9, 0, 0, GCS_STARTING, 0, SLOW},
            {60.0, 0, 0, GCS_FAILED, 1, HANGS},
        };
        size_t k;
        text[STARTS] = said(T(gui_clients_starting), "vatSys");
        text[SLOW] = said(T(gui_clients_starting_slow), "vatSys");
        text[OPEN] = said(T(gui_clients_open_controller), "vatSys");
        text[HANGS] = said(T(gui_clients_not_started_yet), "vatSys");
        for (k = 0; k < sizeof v / sizeof v[0]; k++) {
            in = row("vatsys");
            in.installed = "1.0.0";
            in.alive = 1;
            in.exit_code = -1;
            in.since_start = v[k].t;
            in.no_window = !v[k].window;
            if (v[k].status) {
                T_EQ_INT(status(&in.file, "{\"online\":false,\"client_connected\":false,\"stopped\":false}"), 0);
                in.seen = 1;
            }
            ROW(v[k].state, v[k].on, text[v[k].text]);
        }
        /* no window is no news about these */
        in.since_start = 5.0;
        in.no_window = in.seen = 1;
        T_EQ_INT(status(&in.file, online), 0);
        ROW(GCS_ONLINE, 0, said(T(gui_clients_online_as), "EIN123"));
        T_EQ_INT(status(&in.file, "{\"online\":false,\"stopped\":false,\"error\":\"It cannot.\"}"), 0);
        ROW(GCS_FAILED, 0, "It cannot.");
        /* started by a launcher before this one: nobody looked for its window */
        T_EQ_INT(status(&in.file, "{\"online\":false,\"stopped\":false}"), 0);
        in.alive = 0;
        in.since_start = -1.0;
        ROW(GCS_RUNNING, 0, text[OPEN]);
    }

    T_CASE("gui clients: its window comes to the front once, and only from the app");
    {
        gcs_window w;
        memset(&w, 0, sizeof w);
        T_EQ_INT(gcs_window_step(&w, 0, 1), 0); /* none yet */
        T_EQ_INT(w.there, 0);
        T_EQ_INT(gcs_window_step(&w, 1, 1), 1);
        T_EQ_INT(w.there, 1);
        T_EQ_INT(gcs_window_step(&w, 1, 1), 0); /* the user came back to the app */
        T_EQ_INT(gcs_window_step(&w, 0, 1), 0); /* a splash screen went, the main window comes */
        T_EQ_INT(gcs_window_step(&w, 1, 1), 0);
        memset(&w, 0, sizeof w); /* the user is somewhere else, or the client came by itself */
        T_EQ_INT(gcs_window_step(&w, 0, 1), 0);
        T_EQ_INT(gcs_window_step(&w, 1, 0), 0);
        T_EQ_INT(w.there, 1);
        T_EQ_INT(gcs_window_step(&w, 1, 1), 0);
        memset(&w, 0, sizeof w); /* a system that does not say: taken as there */
        T_EQ_INT(gcs_window_step(&w, -1, 1), 0);
        T_EQ_INT(w.there, 1);
    }
    in = row("vpilot");
    in.installed = "1.0.0";
    in.since_start = 61.0;
    in.alive = 1;

    T_CASE("gui clients: what the status file says");
    in.seen = 1;
    T_EQ_INT(status(&in.file, "{\"online\":false,\"client_connected\":false,\"stopped\":false}"), 0);
    ROW(GCS_RUNNING, 0, said(T(gui_clients_open_pilot), "vPilot"));
    in.a = gad_find("vatsys");
    ROW(GCS_RUNNING, 0, said(T(gui_clients_open_controller), "vatSys"));
    in.a = gad_find("vpilot");
    T_EQ_INT(status(&in.file, "{\"online\":false,\"client_connected\":false,\"stopped\":false,"
                              "\"error\":\"openfsd has stopped working in this window. Close it.\"}"), 0);
    ROW(GCS_FAILED, 0, "openfsd has stopped working in this window. Close it.");
    in.on = "Home";
    ROW(GCS_FAILED, 0, "openfsd has stopped working in this window. Close it.");
    in.on = "";
    in.file.client_connected = 1; /* the user tries again: the last reason is old */
    ROW(GCS_RUNNING, 0, T(gui_clients_signing_in));
    in.file.reconnecting = 1;
    ROW(GCS_RUNNING, 0, T(gui_clients_reconnecting));
    T_EQ_INT(status(&in.file, online), 0);
    ROW(GCS_ONLINE, 0, said(T(gui_clients_online_as), "EIN123"));
    in.on = "Home";
    ROW(GCS_ONLINE, 0, said(T(gui_clients_online_as_on), "EIN123", "Home"));
    T_EQ_INT(status(&in.file, "{\"online\":true,\"stopped\":false}"), 0);
    ROW(GCS_ONLINE, 0, said(T(gui_clients_online_on), "Home"));
    T_EQ_INT(status(&in.file, "{\"client_connected\":true,\"stopped\":false}"), 0);
    ROW(GCS_RUNNING, 0, said(T(gui_clients_signing_in_on), "Home"));
    T_EQ_INT(status(&in.file, "{\"reconnecting\":true,\"stopped\":false}"), 0);
    ROW(GCS_RUNNING, 0, said(T(gui_clients_reconnecting_on), "Home"));
    T_EQ_INT(status(&in.file, "{\"stopped\":false}"), 0);
    ROW(GCS_RUNNING, 0, said(T(gui_clients_open_pilot_on), "vPilot", "Home"));
    T_EQ_INT(status(&in.file, online), 0);
    in.file.age = 9.0; /* it stopped writing */
    ROW(GCS_FAILED, 1, said(T(gui_clients_no_answer), "vPilot"));
    in.alive = 0;
    in.exit_code = 3; /* the client's own exit code, after it ran */
    ROW(GCS_READY, 1, said(T(gui_clients_closed), "vPilot"));

    T_CASE("gui clients: how it ended");
    in.file.age = 0.0;
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"error\":\"\"}"), 0);
    ROW(GCS_READY, 1, said(T(gui_clients_closed), "vPilot"));
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"error\":\"Wrong password.\\nTry\"}"), 0);
    ROW(GCS_FAILED, 1, "Wrong password. Try");
    in = row("vpilot"); /* a launcher opened later: an old failure is not news */
    in.installed = "1.0.0";
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"error\":\"Wrong password.\"}"), 0);
    in.file.age = 3600.0;
    ROW(GCS_READY, 1, "");
    in.since_start = 3.0;
    in.exit_code = 4;
    in.file.have = 0;
    ROW(GCS_FAILED, 1, said(T(gui_clients_start_failed), "vPilot", 4));

    T_CASE("gui clients: it said why it ends, and its exit code is still to come");
    in = row("vpilot");
    in.installed = "1.0.0";
    in.version = "3.13.0";
    in.since_start = 1.0;
    in.alive = 1;
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"error\":\"The adapter works with vPilot 3.12.1.\"}"), 0);
    in.file.age = 0.0;
    ROW(GCS_STARTING, 0, said(T(gui_clients_starting), "vPilot"));
    in.file.age = 3.5; /* it hangs: what it said is all there is */
    in.since_start = 4.5;
    ROW(GCS_FAILED, 1, "The adapter works with vPilot 3.12.1.");
    in.file.age = 0.0;
    in.alive = 0;
    in.exit_code = 4;
    ROW(GCS_FAILED, 1, "The adapter works with vPilot 3.12.1.");
    in.exit_code = GCS_EXIT_UNSUPPORTED;
    ROW(GCS_UNSUPPORTED, 1,
        said("%s %s", "The adapter works with vPilot 3.12.1.", T(gui_clients_adapter_comes)));

    T_CASE("gui clients: a version that is not supported");
    in = row("vpilot");
    in.installed = "1.0.0";
    in.version = "3.13.0";
    in.since_start = 1.0;
    in.exit_code = GCS_EXIT_UNSUPPORTED;
    in.looking = 1;
    ROW(GCS_UNSUPPORTED, 0,
        said("%s %s", said(T(gui_clients_unsupported_knows), "vPilot 3.13.0", "vPilot", "3.12.1"), T(gui_clients_looking)));
    in.looking = 0;
    ROW(GCS_UNSUPPORTED, 1,
        said("%s %s", said(T(gui_clients_unsupported_knows), "vPilot 3.13.0", "vPilot", "3.12.1"),
             T(gui_clients_adapter_comes)));
    in.version = "3.12.1"; /* the right version, other bytes */
    ROW(GCS_UNSUPPORTED, 1,
        said(T(gui_clients_changed), "vPilot", "vPilot 3.12.1"));

    in.version = "3.13.0"; /* another version: the adapter's own words, when it said any */
    T_EQ_INT(status(&in.file, "{\"stopped\":true,\"error\":\"The adapter works with vPilot 3.12.1.\"}"), 0);
    in.file.age = 0.0;
    ROW(GCS_UNSUPPORTED, 1,
        said("%s %s", "The adapter works with vPilot 3.12.1.", T(gui_clients_adapter_comes)));
    in.looking = 1;
    ROW(GCS_UNSUPPORTED, 0, said("%s %s", "The adapter works with vPilot 3.12.1.", T(gui_clients_looking)));
    in.looking = 0;
    in.supports = "";
    ROW(GCS_UNSUPPORTED, 1,
        said("%s %s", "The adapter works with vPilot 3.12.1.", T(gui_clients_adapter_comes)));
    in.file.age = 60.0; /* from before this start: not about it */
    ROW(GCS_UNSUPPORTED, 1,
        said("%s %s", said(T(gui_clients_unsupported), "vPilot 3.13.0"), T(gui_clients_adapter_comes)));

    T_CASE("gui clients: whether the adapter has said how support for a new version comes");
    {
        /* the adapter's word for it; without one, what its adapters did before there was one */
        static const struct {
            const char *id, *status;
            int more;
        } v[] = {
            {"vpilot", "{\"stopped\":true,\"error\":\"No.\"}", 1},
            {"vatsys", "{\"stopped\":true,\"error\":\"No.\"}", 1},
            {"vrc", "{\"stopped\":true,\"error\":\"No.\"}", 0},
            {"euroscope", "{\"stopped\":true,\"error\":\"No.\"}", 0},
            {"swift", "{\"stopped\":true,\"error\":\"No.\"}", 0},
            {"xpilot", "{\"stopped\":true,\"error\":\"No.\"}", 0},
            {"vpilot", "{\"stopped\":true,\"error\":\"No.\",\"updates_told\":true}", 0},
            {"vrc", "{\"stopped\":true,\"error\":\"No.\",\"updates_told\":false}", 1},
            {"vrc", "{\"stopped\":true,\"error\":\"No.\",\"updates_told\":7}", 0},
        };
        size_t k;
        for (k = 0; k < sizeof v / sizeof v[0]; k++) {
            in = row(v[k].id);
            in.installed = "1.0.0";
            in.version = "9.0";
            in.since_start = 1.0;
            in.exit_code = GCS_EXIT_UNSUPPORTED;
            T_EQ_INT(status(&in.file, v[k].status), 0);
            ROW(GCS_UNSUPPORTED, 1, v[k].more ? said("%s %s", "No.", T(gui_clients_adapter_comes)) : "No.");
            in.looking = 1; /* what happens now is said in any case */
            ROW(GCS_UNSUPPORTED, 0, said("%s %s", "No.", T(gui_clients_looking)));
        }
    }

    T_CASE("gui clients: what is not a status");
    T_EQ_INT(status(&in.file, ""), -1);
    T_EQ_INT(status(&in.file, "[1]"), -1);
    T_EQ_INT(status(&in.file, "{\"online\":tr"), -1);
    T_ASSERT(!in.file.have);
    T_EQ_INT(status(&in.file, "{\"online\":\"yes\",\"callsign\":7}"), 0);
    T_ASSERT(in.file.have && !in.file.online && in.file.callsign[0] == '\0' && in.file.updates_told == -1);
    T_EQ_INT(status(&in.file, "{\"error\":7}"), 0);
    T_EQ_STR(in.file.error, T(gui_clients_error_unreadable));
}

static void test_settings(void)
{
    static gset a, b;
    static char text[GSET_MAX], net[65];
    gset_net n;
    char link[JOINLINK_MAX + 1];
    int i;
    T_CASE("gui clients: what the settings keep of them");
    gset_defaults(&a);
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    T_ASSERT(strstr(text, "client-dir") == NULL && strstr(text, "adapter-key") == NULL);
    memcpy(a.client_dir[gad_index("euroscope")], "D:\\My ES", sizeof "D:\\My ES");
    memset(net, 'a', 64);
    net[64] = '\0';
    gset_set_adapter_key(&a, gad_index("vrc"), net, 100003);
    gset_set_adapter_key(&a, gad_index("vrc"), net, 100003);
    T_EQ_INT((long long)a.nadkey, 1);
    make_link(link, "fly.example.net", 6810, 1);
    gset_net_init(&n, link);
    n.signed_in = 1;
    n.p2p_there = -1;
    n.sbx_there = 1;
    n.cid = 100003;
    (void)gset_net_add(&a, &n);
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    gset_defaults(&b);
    T_EQ_INT(gset_parse(&b, text, strlen(text)), 0);
    T_EQ_STR(b.client_dir[gad_index("euroscope")], "D:\\My ES");
    T_ASSERT(gset_adapter_key(&b, gad_index("vrc"), net, 100003));
    T_ASSERT(!gset_adapter_key(&b, gad_index("vrc"), net, 100004));
    T_ASSERT(!gset_adapter_key(&b, gad_index("vpilot"), net, 100003));
    T_ASSERT(b.nnet == 1 && b.net[0].signed_in == 1 && b.net[0].p2p_there == -1 &&
             b.net[0].sbx_there == 1);
    {
        static const char bad[] = "client-dir nope C:\\x\nclient-dir vrc\nclient-dir vrc relative\nadapter-key vrc zz 1\n";
        gset_defaults(&b);
        T_EQ_INT(gset_parse(&b, bad, sizeof bad - 1u), 0);
        T_ASSERT(b.client_dir[gad_index("vrc")][0] == '\0' && b.nadkey == 0);
    }
    gset_defaults(&b);
    for (i = 0; i < (int)GSET_ADKEYS + 3; i++)
        gset_set_adapter_key(&b, 0, net, (uint32_t)i + 1u);
    T_EQ_INT((long long)b.nadkey, (long long)GSET_ADKEYS);
    T_ASSERT(!gset_adapter_key(&b, 0, net, 3) && gset_adapter_key(&b, 0, net, GSET_ADKEYS + 3u));
}

/* ---- a network's name ---- */

#define LINK_A "openfsd://fsd.example.org:6810#" KEY
#define KEY_2 "iPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE"

static void clean_is(const char *in, const char *want)
{
    char out[GSET_TITLE_MAX + 1];
    T_EQ_INT((long long)gset_name_clean(in, out, sizeof out), (long long)strlen(want));
    T_EQ_STR(out, want);
}

static void test_names(void)
{
    char z[GSET_TITLE_MAX + 1], small[9], text[GSET_MAX];
    gset_net n;
    int k;
    T_CASE("gui names: text from a stranger becomes one plain line");
    clean_is("Dublin Virtual", "Dublin Virtual");
    clean_is("\"N\xc3\xa1\xc5\xa1\" 100% \\ \xe2\x9c\x88", "\"N\xc3\xa1\xc5\xa1\" 100% \\ \xe2\x9c\x88"); /* as it is */
    clean_is(" \t two\r\nlines\xc2\xa0\xe2\x80\xa8here  ", "two lines here");
    clean_is("a\x01\x1b[31mb\x7f\xc2\x9b" "c", "a[31mbc");
    clean_is("abc\xe2\x80\xae" "gpj.exe\xe2\x81\xa6\xe2\x80\x8f", "abcgpj.exe"); /* nothing turns around */
    clean_is("\xe2\x80\x8b\xef\xbb\xbf\xe3\x85\xa4\xc2\xad\xef\xb8\x8f\xf3\xa0\x81\x81", ""); /* nothing to see */
    clean_is("a\xc0\xaf\xed\xa0\x80\xff" "b\xe2\x9c", "ab");                 /* not UTF-8 */
    clean_is("", "");
    T_EQ_INT((long long)gset_name_clean("abcdefg\xc3\xa9x", small, sizeof small), 7); /* whole characters */
    T_EQ_STR(small, "abcdefg");
    T_EQ_INT((long long)gset_name_clean("abcdefg h", small, sizeof small), 7); /* no space at the cut */
    for (k = 0; k < (int)sizeof text - 1; k++)
        text[k] = 'x';
    text[k] = '\0';
    T_EQ_INT((long long)gset_name_clean(text, z, sizeof z), GSET_TITLE_MAX);

    T_CASE("gui names: the server's, until the user types one");
    gset_net_init(&n, LINK_A);
    T_EQ_STR(n.title, "fsd.example.org");
    T_EQ_INT(gset_net_named(&n, ""), 0);
    T_EQ_INT(gset_net_named(&n, "openfsd"), 0); /* a server from before its name went along */
    T_EQ_INT(gset_net_named(&n, "\xe2\x80\xae"), 0);
    T_EQ_STR(n.title, "fsd.example.org");
    T_EQ_INT(gset_net_named(&n, "OPENFSD"), 1);
    T_EQ_INT(gset_net_named(&n, "OPENFSD"), 0);
    T_EQ_INT(gset_net_named(&n, " Dublin\nVirtual "), 1); /* it follows a change */
    T_EQ_STR(n.title, "Dublin Virtual");
    T_EQ_INT(gset_net_named(&n, ""), 0); /* one that does not say now */
    T_EQ_STR(n.title, "Dublin Virtual");
    gset_net_typed(&n, "Home");
    T_EQ_INT(gset_net_named(&n, "Dublin Virtual"), 0);
    T_EQ_STR(n.title, "Home");
    gset_net_typed(&n, "fsd.example.org"); /* who wants the address keeps it */
    T_EQ_INT(gset_net_named(&n, "Dublin Virtual"), 0);
    T_EQ_STR(n.title, "fsd.example.org");
    gset_net_typed(&n, ""); /* emptied: the server's again */
    T_EQ_STR(n.title, "fsd.example.org");
    T_EQ_INT(gset_net_named(&n, "Dublin Virtual"), 1);

    T_CASE("gui names: another join link");
    gset_net_set_link(&n, "openfsd://new.example.org:6810#" KEY); /* the same network, moved */
    T_EQ_STR(n.title, "Dublin Virtual");
    gset_net_set_link(&n, "openfsd://other.example.net:6810#" KEY_2);
    T_EQ_STR(n.title, "other.example.net"); /* that name was not this one's */
    gset_net_set_link(&n, "openfsd://moved.example.net:6810#" KEY_2);
    T_EQ_STR(n.title, "moved.example.net");
    gset_net_typed(&n, "Mine");
    gset_net_set_link(&n, LINK_A);
    T_EQ_STR(n.title, "Mine");
    T_EQ_STR(n.link, LINK_A);
}

static void test_twins(void)
{
    static gset s, b;
    char z[GSET_TITLE_MAX + 1], w[GSET_WHERE_MAX], text[GSET_MAX];
    gset_net n;
    int k, i;
    T_CASE("gui names: two networks with the same one");
    gset_defaults(&s);
    gset_net_init(&n, LINK_A);
    T_EQ_INT(gset_net_named(&n, "OPENFSD"), 1);
    T_EQ_INT(gset_net_add(&s, &n), 0);
    gset_net_where(&s, 0, w);
    T_EQ_STR(w, "");
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "OPENFSD");
    gset_net_init(&n, "openfsd://192.0.2.7:6810#" KEY_2);
    T_EQ_INT(gset_net_named(&n, "OpenFSD"), 1);
    T_EQ_INT(gset_net_add(&s, &n), 1);
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "OPENFSD (fsd.example.org)");
    gset_net_shown(&s, 1, z);
    T_EQ_STR(z, "OpenFSD (192.0.2.7)");
    gset_net_init(&n, "openfsd://FSD.example.org:6811#" KEY_2); /* one host, two servers */
    T_EQ_INT(gset_net_named(&n, "OPENFSD"), 1);
    T_EQ_INT(gset_net_add(&s, &n), 2);
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "OPENFSD (fsd.example.org:6810)");
    gset_net_shown(&s, 2, z);
    T_EQ_STR(z, "OPENFSD (FSD.example.org:6811)");
    gset_net_where(&s, 1, w);
    T_EQ_STR(w, "192.0.2.7");
    gset_net_shown(&s, 9, z);
    T_EQ_STR(z, "");

    T_CASE("gui names: long ones keep what tells them apart");
    for (k = 0; k < 2; k++) {
        gset_net_init(&n, k == 0 ? "openfsd://one.virtual-airlines.dublin.example.org:6810#" KEY
                                 : "openfsd://two.virtual-airlines.dublin.example.org:6810#" KEY);
        T_EQ_INT(gset_net_named(&n, "The Dublin and Greater Leinster Virtual Network"), 1);
        s.net[k] = n;
    }
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "The Dublin and (one.virtual-a...in.example.org)");
    gset_net_shown(&s, 1, z);
    T_EQ_STR(z, "The Dublin and (two.virtual-a...in.example.org)");
    memcpy(s.net[0].title, " --state x\t", 12);
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "state x"); /* never an option */
    s.net[0].title[0] = '\0';
    gset_net_shown(&s, 0, z);
    T_EQ_STR(z, "one.virtual-airlines.dublin.example.org");

    T_CASE("gui names: in the settings");
    gset_net_typed(&s.net[0], "Home \"N\xc3\xa1\xc5\xa1\"");
    k = gset_format(&s, text, sizeof text);
    gset_defaults(&b);
    T_ASSERT(k > 0 && gset_parse(&b, text, (size_t)k) == 0 && b.nnet == 3);
    for (i = 0; i < 3; i++) {
        T_EQ_STR(b.net[i].title, s.net[i].title);
        T_EQ_INT(b.net[i].own_title, i == 0);
    }
    { /* from a client before this one: only the host is not the user's */
        static const char old[] = "net 1 title fsd.example.org\nnet 1 link " LINK_A "\nnet 2 title Home\nnet 2 link " LINK_A
                                  "\nnet 3 title New network\n";
        gset_defaults(&b);
        T_EQ_INT(gset_parse(&b, old, sizeof old - 1u), 0);
        T_ASSERT(b.nnet == 3 && !b.net[0].own_title && b.net[1].own_title && !b.net[2].own_title);
    }
}

/* What a Windows program gets from its command line (CommandLineToArgvW's
 * rules after the program's name): argument `want` into out. */
static void split(const char *line, int want, char *out, size_t cap)
{
    int at = 0, quoted = 0;
    size_t n = 0, bs = 0;
    for (;; line++) {
        if (*line == '\\') {
            bs++;
            continue;
        }
        if (at == want) {
            size_t k = *line == '"' ? bs / 2u : bs;
            for (; k > 0 && n + 1u < cap; k--)
                out[n++] = '\\';
        }
        if (*line == '"' && bs % 2u == 0u) {
            bs = 0;
            quoted = !quoted;
            continue;
        }
        bs = 0;
        if (*line == '\0')
            break;
        if (!quoted && (*line == ' ' || *line == '\t')) {
            if (at++ == want)
                break;
            continue;
        }
        if (at == want && n + 1u < cap)
            out[n++] = *line;
    }
    out[n] = '\0';
}

static void test_quoting(void)
{
    static const char *const v[] = {
        "C:\\Program Files\\openfsd\\openfsd-vrc.exe", "--network", "\"N\xc3\xa1\xc5\xa1\" 100% %PATH% ^&|<> \xe2\x9c\x88",
        "", "two  spaces\ttab", "ends with \\", "C:\\dir\\", "\\\\server\\share name\\", "\\\"", "a\\\\\"b c", "\"", "--state x\" --hold 1",
        "plain"};
    enum { N = sizeof v / sizeof v[0] };
    char line[1024], got[200], tiny[8];
    size_t at = 0, i;
    T_CASE("gui names: a Windows command line gives each argument back whole");
    for (i = 0; i < N; i++)
        T_EQ_INT(greq_quote(line, sizeof line, &at, v[i]), 0);
    T_EQ_INT((long long)at, (long long)strlen(line));
    for (i = 0; i < N; i++) {
        split(line, (int)i, got, sizeof got);
        T_EQ_STR(got, v[i]);
    }
    at = 0;
    T_EQ_INT(greq_quote(tiny, sizeof tiny, &at, "1234567"), 0);
    at = 0;
    T_EQ_INT(greq_quote(tiny, sizeof tiny, &at, "12345678"), -1);
    at = 0;
    T_EQ_INT(greq_quote(tiny, sizeof tiny, &at, "1 34567"), -1);
}

static void test_release(void)
{
    T_CASE("which adapters are of this client's release");
    T_ASSERT(gcs_same_release("v2.1.0", "2.1.0") && gcs_same_release("v2.1.0-dev.7", "2.1.0-dev.7"));
    T_ASSERT(!gcs_same_release("v2.1.0", "2.0.9") && !gcs_same_release("v2.1.0", "2.1.0-rc.1") &&
             !gcs_same_release("v2.1.0-rc.1", "2.1.0") && !gcs_same_release("v2.1.0", "2.1.01"));
    T_ASSERT(!gcs_same_release("v1.0.0", "v1.0.0")); /* from before the adapters had a list */
    T_ASSERT(!gcs_same_release("", "") && !gcs_same_release("v", "") && !gcs_same_release("v2.1.0", ""));
}

static int read_args(size_t m, const char **v, const oan_product *p, oan_opts *o, char *why, size_t cap)
{
    char *w[GCS_ARGS_MAX + 1];
    memcpy(w, v, sizeof w);
    return oan_opts_parse((int)m, w, p, o, why, cap);
}

/* The launch contract, both ends: what the launcher passes is what the
 * adapters' shared launcher (adapters/native/wire.c) reads, and what that
 * writes in status.json is what the launcher shows. */
static void test_contract(void)
{
    static const oan_product prod; /* refuses no client options */
    const char *v[GCS_ARGS_MAX + 1] = {NULL};
    char why[160];
    gset_net n;
    oan_opts o;
    oan_status st;
    gcs_file f;
    buf b;
    size_t m;
    T_CASE("the launch contract against the shared adapter launcher");
    gset_net_init(&n, "openfsd://fsd.example.net:6810#" KEY);
    n.p2p = V2_P2P_GROUP;
    memcpy(n.p2p_group, "REDARROWS", 10);
    memcpy(n.real_name, "Ann \"--hold 1\" EIDW", 20);
    v[0] = "openfsd-vrc.exe";
    m = 1 + gcs_args(v + 1, GCS_ARGS_MAX, &n, "1000003", "C:\\s\\vrc", "--headless", "C:\\Program Files\\VRC",
                     "C:\\s\\voice.conf", "pt-BR");
    T_ASSERT(m > 1 && m <= GCS_ARGS_MAX && v[m] == NULL);
    T_EQ_INT(read_args(m, v, &prod, &o, why, sizeof why), 0);
    T_ASSERT(o.headless && o.no_dialogs && o.password_stdin && o.rest == (int)m);
    T_EQ_INT(o.cid, 1000003);
    T_EQ_INT(o.p2p, OA_P2P_GROUP);
    T_EQ_INT(o.hold_s, 60); /* the name's words stay a name */
    T_EQ_STR(o.join, n.link);
    T_EQ_STR(o.p2p_group, "REDARROWS");
    T_EQ_STR(o.name, n.real_name);
    T_EQ_STR(o.network, "--headless"); /* a value, whatever it looks like */
    T_EQ_STR(o.state, "C:\\s\\vrc");
    T_EQ_STR(o.client, "C:\\Program Files\\VRC");
    T_EQ_STR(o.voice, "C:\\s\\voice.conf");
    T_EQ_STR(o.language, "pt-BR");
    T_EQ_INT((long long)m, GCS_ARGS_MAX); /* all there are, and the NULL for the program */
    T_EQ_INT((long long)gcs_args(v, GCS_ARGS_MAX - 1u, &n, "1", "s", "", "", "", ""), 0);
    { /* the network's name, from the server's settings to the client's windows */
        static gset s;
        static char got[GCS_ARGS_MAX + 1][600];
        static const char said[] = "\"N\xc3\xa1\xc5\xa1\" let  100% \\ \xd0\x9d\xd0\xb5\xd0\xb1\xd0\xbe\xe2\x80\xae \xe2\x9c\x88\\\"";
        static const char want[] = "\"N\xc3\xa1\xc5\xa1\" let 100% \\ \xd0\x9d\xd0\xb5\xd0\xb1\xd0\xbe \xe2\x9c\x88\\\"";
        char name[GSET_TITLE_MAX + 1], line[4096], shown[200];
        size_t at = 0, i;
        gset_defaults(&s);
        (void)gset_net_add(&s, &n);
        T_EQ_INT(gset_net_named(&s.net[0], said), 1);
        gset_net_shown(&s, 0, name);
        m = 1 + gcs_args(v + 1, GCS_ARGS_MAX, &n, "1000003", "C:\\s\\vrc\\", name, "C:\\Program Files\\VRC\\",
                         "C:\\s\\J\xc3\xbcrgen H\\voice.conf", "");
        for (i = 0; i < m; i++)
            T_EQ_INT(greq_quote(line, sizeof line, &at, v[i]), 0);
        for (i = 0; i < m; i++) {
            split(line, (int)i, got[i], sizeof got[i]);
            v[i] = got[i];
        }
        T_EQ_INT(read_args(m, v, &prod, &o, why, sizeof why), 0);
        T_EQ_STR(o.client, "C:\\Program Files\\VRC\\");
        T_EQ_STR(o.voice, "C:\\s\\J\xc3\xbcrgen H\\voice.conf");
        oan_network_name(o.network, o.join, shown, sizeof shown);
        T_EQ_STR(shown, want);
    }
    n.p2p = V2_P2P_OFF;
    n.real_name[0] = '\0';
    m = 1 + gcs_args(v + 1, GCS_ARGS_MAX, &n, "7", "s", "", "", "", "");
    T_EQ_INT(read_args(m, v, &prod, &o, why, sizeof why), 0);
    T_ASSERT(o.p2p == OA_P2P_OFF && o.name == NULL && o.network == NULL && o.client == NULL && o.p2p_group == NULL && o.voice == NULL &&
             o.language == NULL);

    T_EQ_INT(OAN_EXIT_UNSUPPORTED, GCS_EXIT_UNSUPPORTED);
    memset(&st, 0, sizeof st);
    st.attached = st.client_connected = st.online = 1;
    st.messages_in = st.messages_out = st.states_in = st.states_out = st.resumes = UINT64_MAX;
    st.peers = st.peers_direct = st.rtt_ms = UINT32_MAX;
    memcpy(st.callsign, "EIN123", 7);
    buf_init(&b, 4096);
    oan_status_json(&b, &st, 0, NULL, NULL);
    T_EQ_INT(gcs_parse(&f, (const char *)b.p, b.len), 0);
    T_ASSERT(f.have && f.client_connected && f.online && !f.reconnecting && !f.stopped);
    T_EQ_STR(f.callsign, "EIN123");
    T_EQ_STR(f.error, "");
    T_ASSERT(f.voice == GCS_VOICE_OFF && f.voice_error[0] == '\0');
    T_ASSERT(!f.preparing && f.message[0] == '\0');
    buf_free(&b);
    buf_init(&b, 4096);
    memset(&st, 0, sizeof st);
    oan_status_json(&b, &st, 1, "It says \"no\".", NULL);
    T_EQ_INT(gcs_parse(&f, (const char *)b.p, b.len), 0);
    T_ASSERT(f.stopped && !f.online);
    T_EQ_STR(f.error, "It says \"no\".");
    buf_free(&b);

    { /* voice: every state of the library, in the file, on the row */
        const char *online = said(T(gui_clients_online_as), "EIN123");
        const struct {
            int oa, gcs, warn;
            const char *text; /* said() has room for all of them */
        } w[] = {
            {OA_VOICE_STOPPED, GCS_VOICE_OFF, 0, online},
            {OA_VOICE_OFFLINE, GCS_VOICE_OFFLINE, 0, online},
            {OA_VOICE_NONE, GCS_VOICE_NONE, 0, said(T(gui_clients_voice_none), online)},
            {OA_VOICE_ELSEWHERE, GCS_VOICE_ELSEWHERE, 1, said(T(gui_clients_voice_elsewhere), online)},
            {OA_VOICE_LISTEN_ONLY, GCS_VOICE_LISTEN, 0, said(T(gui_clients_voice_listen), online)},
            {OA_VOICE_READY, GCS_VOICE_READY, 0, said(T(gui_clients_voice_ready), online)},
            {OA_VOICE_MUTED, GCS_VOICE_MUTED, 1, said(T(gui_clients_voice_muted), online)},
            {OA_VOICE_CUT, GCS_VOICE_CUT, 1, said(T(gui_clients_voice_cut), online)},
        };
        oa_status up;
        static oa_voice_status vs;
        size_t i;
        int gone;
        memset(&up, 0, sizeof up);
        up.state = 2;
        memcpy(up.callsign, "EIN123", 7);
        memset(&vs, 0, sizeof vs);
        memcpy(vs.text, "The microphone is not connected.", 33);
        for (i = 0; i < sizeof w / sizeof w[0]; i++)
            for (gone = 0; gone < 2; gone++) {
                gcs_in in = row("vrc");
                gcs_out out;
                char want[400];
                int can = w[i].gcs >= GCS_VOICE_LISTEN;
                vs.state = w[i].oa;
                vs.problems = gone ? OA_VOICE_NO_MIC : 0;
                oan_status_from(&st, &up, &vs);
                buf_init(&b, 4096);
                oan_status_json(&b, &st, 0, "", NULL);
                T_EQ_INT(gcs_parse(&in.file, (const char *)b.p, b.len), 0);
                T_EQ_INT(in.file.voice, w[i].gcs);
                gcs_decide(&in, &out);
                T_EQ_INT(out.state, GCS_ONLINE);
                (void)snprintf(want, sizeof want, "%s", w[i].text);
                if (gone && can)
                    text_snprintf(want, sizeof want, T(gui_clients_voice_error), w[i].text, "The microphone is not connected.");
                T_EQ_STR(out.text, want);
                T_EQ_INT(out.warn, w[i].warn || (gone && can));
                buf_free(&b);
            }
    }

    /* a program of the client's own runs first */
    buf_init(&b, 4096);
    oan_status_json(&b, &st, 0, "", "Finish the \"first set-up\": the client starts after it.");
    T_EQ_INT(gcs_parse(&f, (const char *)b.p, b.len), 0);
    T_ASSERT(f.preparing && !f.stopped && gcs_live(&f, 1));
    T_EQ_STR(f.message, "Finish the \"first set-up\": the client starts after it.");
    buf_free(&b);

    /* what it says about a version it does not know shows whole, with a long sentence of the product's own */
    {
        static const oan_build builds[3] = {{.version = "3.11.2.100"}, {.version = "3.12.0.200"}, {.version = "3.12.1.300"}};
        static const char own[] = "You can get a version that works from the client's own website, under downloads for "
                                  "older versions; take the one for all users, and start it once by itself before you "
                                  "start it here, so that it can finish its own set-up on this computer.";
        static const char *const unsupported[TEXT_LANGS] = {own};
        oan_product p = prod;
        char text[900];
        gcs_in in;
        gcs_out out;
        p.name = "Example Radar Client";
        p.builds = builds;
        p.nbuilds = 3;
        p.unsupported = unsupported;
        oan_unsupported_text(&p, text, sizeof text);
        T_ASSERT(strlen(text) > 400 && strstr(text, own) != NULL);
        buf_init(&b, 4096);
        oan_status_json(&b, &st, 1, text, NULL);
        in = row("vrc");
        in.version = "3.13.0";
        T_EQ_INT(gcs_parse(&in.file, (const char *)b.p, b.len), 0);
        T_EQ_STR(in.file.error, text);
        in.installed = "1.0.0";
        in.exit_code = OAN_EXIT_UNSUPPORTED;
        in.since_start = 1.0;
        gcs_decide(&in, &out);
        T_EQ_INT(out.state, GCS_UNSUPPORTED);
        T_EQ_STR(out.text, text);
        buf_free(&b);
    }
}

void suite_gui_clients(void)
{
    test_release();
    test_contract();
    test_table();
    test_detect();
    test_dir_clean();
    test_versions();
    test_known_as();
    test_links();
    test_requests();
    test_match();
    test_rows();
    test_settings();
    test_names();
    test_twins();
    test_quoting();
}
