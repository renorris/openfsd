/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The clients this program starts, and where they are installed (adapters.h). */
#include "gui/adapters.h"

#include <stdio.h>
#include <string.h>

#include "text/gui.h"

static const gad_info known[GAD_COUNT] = {
    {"vpilot", "vPilot", TR(gui_clients_vpilot_about), GAD_PILOT, "OpenfsdVpilot", 0, 0,
     {"vPilot.exe", NULL, NULL}, "Software\\vPilot", "Install_Dir", "vPilot",
     {"%LOCALAPPDATA%\\vPilot", NULL, NULL, NULL}, {NULL, NULL, NULL}, {NULL, NULL, NULL}},
    {"xpilot", "xPilot", TR(gui_clients_xpilot_about), GAD_PILOT, "openfsd-xpilot", 0, 1,
     {"xPilot.exe", NULL, NULL}, NULL, NULL, "xPilot",
     {"%ProgramFiles%\\xPilot", "%ProgramFiles(x86)%\\xPilot", "%LOCALAPPDATA%\\xPilot", NULL},
     /* 4 and later; 3 and older were in a directory of their own */
     {"/Applications/xPilot.app", "~/Applications/xPilot.app", "/Applications/xPilot/xPilot.app"},
     {"~/xPilot/xPilot.AppImage", "/opt/xPilot/xPilot.AppImage", NULL}},
    {"swift", "swift", TR(gui_clients_swift_about), GAD_PILOT, "openfsd-swift", 0, 1,
     {"bin\\swiftguistd.exe", "swiftguistd.exe", NULL}, NULL, NULL, "swift",
     {"%ProgramFiles%\\swift", "%ProgramFiles(x86)%\\swift", "%LOCALAPPDATA%\\swift", NULL},
     {"/Applications/swift/swiftguistd.app", "/Applications/swiftguistd.app", NULL},
     {"/opt/swift/bin/swiftguistd", "~/swift/bin/swiftguistd", NULL}},
    {"euroscope", "EuroScope", TR(gui_clients_controller_about), GAD_ATC, "openfsd-euroscope", 0, 1,
     {"EuroScope.exe", NULL, NULL}, NULL, NULL, "EuroScope",
     {"%ProgramFiles(x86)%\\EuroScope", "%ProgramFiles%\\EuroScope", "%LOCALAPPDATA%\\EuroScope", NULL},
     {NULL, NULL, NULL}, {NULL, NULL, NULL}},
    {"vatsys", "vatSys", TR(gui_clients_controller_about), GAD_ATC, "openfsd-vatsys", 1, 0,
     {"bin\\vatSys.exe", "vatSys.exe", NULL}, NULL, NULL, "vatSys",
     {"%ProgramFiles(x86)%\\vatSys", "%ProgramFiles%\\vatSys", "%LOCALAPPDATA%\\vatSys", NULL},
     {NULL, NULL, NULL}, {NULL, NULL, NULL}},
    {"vrc", "VRC", TR(gui_clients_controller_about), GAD_ATC, "openfsd-vrc", 0, 1,
     {"VRC.exe", NULL, NULL}, NULL, NULL, "VRC",
     {"%ProgramFiles(x86)%\\VRC", "%ProgramFiles%\\VRC", "%LOCALAPPDATA%\\VRC", NULL},
     {NULL, NULL, NULL}, {NULL, NULL, NULL}},
};

size_t gad_count(void) { return GAD_COUNT; }

const gad_info *gad_at(size_t i) { return i < GAD_COUNT ? &known[i] : NULL; }

int gad_index(const char *id)
{
    int i;
    for (i = 0; id != NULL && i < GAD_COUNT; i++)
        if (strcmp(known[i].id, id) == 0)
            return i;
    return -1;
}

const gad_info *gad_find(const char *id)
{
    int i = gad_index(id);
    return i >= 0 ? &known[i] : NULL;
}

static int join3(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    int n = snprintf(out, cap, "%s%s%s", a, b, c);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

int gad_program(const gad_info *a, const char *platform, char *out, size_t cap)
{
    return join3(out, cap, a->program, strncmp(platform, "windows-", 8) == 0 ? ".exe" : "", "");
}

/* ---- where a client is ------------------------------------------------------------ */

/* "%NAME%\rest" or "~/rest" with the first part looked up. */
static int expand(const gad_probe *p, const char *path, char *out, size_t cap)
{
    char name[40], val[GAD_DIR_MAX];
    const char *end;
    if (path[0] == '~')
        return p->env(p->ud, "HOME", val, sizeof val) == 0 && val[0] ? join3(out, cap, val, path + 1, "") : -1;
    if (path[0] != '%')
        return join3(out, cap, path, "", "");
    end = strchr(path + 1, '%');
    if (end == NULL || (size_t)(end - path) > sizeof name)
        return -1;
    memcpy(name, path + 1, (size_t)(end - path - 1));
    name[end - path - 1] = '\0';
    return p->env(p->ud, name, val, sizeof val) == 0 && val[0] ? join3(out, cap, val, end + 1, "") : -1;
}

static void take(const gad_probe *p, const char *dir, const char *program, gad_found *out)
{
    out->found = 1;
    memcpy(out->dir, dir, strlen(dir) + 1u);
    if (p->version == NULL || p->version(p->ud, program, out->version, sizeof out->version) != 0)
        out->version[0] = '\0';
}

/* Whether the client's program is in dir; takes its version along. */
static int in_dir(const gad_info *a, const gad_probe *p, const char *dir, gad_found *out)
{
    char path[GAD_DIR_MAX + 64], clean[GAD_DIR_MAX];
    size_t i;
    if (gad_dir_clean(a, dir, clean) != 0)
        return 0;
    for (i = 0; i < sizeof a->exe / sizeof a->exe[0] && a->exe[i] != NULL; i++) {
        if (join3(path, sizeof path, clean, "\\", a->exe[i]) != 0 || !p->exists(p->ud, path))
            continue;
        take(p, clean, path, out);
        return 1;
    }
    return 0;
}

void gad_detect(const gad_info *a, const gad_probe *p, const char *chosen, gad_found *out)
{
    char dir[GAD_DIR_MAX];
    size_t i;
    int k;
    memset(out, 0, sizeof *out);
    if (p->os != GAD_WINDOWS) {
        const char *const *app = p->os == GAD_MACOS ? a->mac_app : a->linux_app;
        if (chosen != NULL && chosen[0] && strlen(chosen) < sizeof out->dir && p->exists(p->ud, chosen)) {
            take(p, chosen, chosen, out);
            return;
        }
        for (i = 0; i < 3 && app[i] != NULL; i++) {
            if (expand(p, app[i], dir, sizeof dir) == 0 && p->exists(p->ud, dir)) {
                take(p, dir, dir, out);
                return;
            }
        }
        return;
    }
    if (chosen != NULL && chosen[0] && in_dir(a, p, chosen, out))
        return;
    if (a->key != NULL && p->reg != NULL && p->reg(p->ud, a->key, a->value, dir, sizeof dir) == 0 &&
        in_dir(a, p, dir, out))
        return;
    for (k = 0; p->installed != NULL && k < 32 && p->installed(p->ud, a->listed, k, dir, sizeof dir) == 0; k++)
        if (in_dir(a, p, dir, out))
            return;
    for (i = 0; i < sizeof a->win_dir / sizeof a->win_dir[0] && a->win_dir[i] != NULL; i++)
        if (expand(p, a->win_dir[i], dir, sizeof dir) == 0 && in_dir(a, p, dir, out))
            return;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* `path` ends with a separator and then `tail`, in any case. */
static int ends_in(const char *path, size_t n, const char *tail)
{
    size_t t = strlen(tail), i;
    if (n <= t + 1u || (path[n - t - 1u] != '\\' && path[n - t - 1u] != '/'))
        return 0;
    for (i = 0; i < t; i++) {
        char c = path[n - t + i];
        if (lower(c == '/' ? '\\' : c) != lower(tail[i]))
            return 0;
    }
    return 1;
}

int gad_dir_clean(const gad_info *a, const char *text, char out[GAD_DIR_MAX])
{
    size_t n = strlen(text), i, from = 0;
    while (from < n && (text[from] == ' ' || text[from] == '"' || text[from] == '\t'))
        from++;
    while (n > from && (text[n - 1u] == ' ' || text[n - 1u] == '"' || text[n - 1u] == '\t' || text[n - 1u] == '\r' ||
                        text[n - 1u] == '\n'))
        n--;
    text += from;
    n -= from;
    for (i = 0; i < n; i++)
        if ((unsigned char)text[i] < 0x20 || text[i] == '"' || text[i] == 0x7f)
            return -1;
    /* its program, or the bin directory its program is in */
    for (i = 0; i < sizeof a->exe / sizeof a->exe[0] && a->exe[i] != NULL; i++) {
        if (ends_in(text, n, a->exe[i])) {
            n -= strlen(a->exe[i]) + 1u;
            break;
        }
    }
    while (n > 1u && (text[n - 1u] == '\\' || text[n - 1u] == '/'))
        n--;
    if (strncmp(a->exe[0], "bin\\", 4) == 0 && ends_in(text, n, "bin"))
        n -= 4u;
    /* C:\... or \\server\share..., or /... elsewhere */
    if (n < 3u || n >= GAD_DIR_MAX)
        return -1;
    if (!((((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z')) && text[1] == ':' &&
           (text[2] == '\\' || text[2] == '/')) ||
          (text[0] == '\\' && text[1] == '\\') || text[0] == '/'))
        return -1;
    memmove(out, text, n);
    out[n] = '\0';
    return 0;
}

/* ---- versions --------------------------------------------------------------------- */

/* A version without its trailing ".0" parts: its length. */
static size_t trimmed(const char *v, size_t n)
{
    while (n > 2u && v[n - 1u] == '0' && v[n - 2u] == '.')
        n -= 2u;
    return n;
}

int gad_version_shown(const gad_info *a, const char *file, const char *builds, char *out, size_t cap)
{
    const char *from = NULL;
    size_t n = 0;
    while (file[0] && *builds) {
        size_t w = strcspn(builds, " "), v = strcspn(builds, "= ");
        if (v < w && strlen(file) == w - v - 1u && memcmp(builds + v + 1u, file, w - v - 1u) == 0) {
            from = builds;
            n = v;
            break;
        }
        builds += w;
        while (*builds == ' ')
            builds++;
    }
    if (from == NULL && file[0] != '#' && !a->other_version) {
        from = file;
        n = strlen(file);
    }
    out[0] = '\0';
    if (from == NULL || n == 0 || n >= cap)
        return -1;
    memcpy(out, from, n);
    out[n] = '\0';
    return 0;
}

int gad_version_listed(const char *version, const char *list)
{
    size_t vn = trimmed(version, strlen(version)), any = 0;
    if (vn == 0)
        return 1;
    while (*list) {
        size_t n = strcspn(list, " "), t;
        if (n > 0) {
            any = 1;
            t = trimmed(list, n);
            if (t == vn && memcmp(list, version, vn) == 0)
                return 1;
        }
        list += n;
        while (*list == ' ')
            list++;
    }
    return any ? 0 : 1;
}
