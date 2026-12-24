/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The fake client adapter for Windows (tests/gui/windows.ps1): the launch
 * contract's command line and status file (docs/adapters.md) with a plain
 * window in place of a client. What it does is what fake-adapter.sh does by
 * default: open, online after a second, until its window is closed. No
 * client, no network. It writes its command line to STATE\args.txt and
 * whether it was given a password, never the password.
 *
 * The program's name says which client it stands for: openfsd-vrc.exe.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

static char state[1024], network[128], cid[32], id[32];
static int seconds, closed;

static void status(int client, int online, int stopped)
{
    char tmp[1100], path[1100];
    FILE *f;
    snprintf(tmp, sizeof tmp, "%s\\status.json.new", state);
    snprintf(path, sizeof path, "%s\\status.json", state);
    f = fopen(tmp, "wb");
    if (f == NULL)
        return;
    fprintf(f, "{\"client_connected\":%s,\"online\":%s,\"reconnecting\":false,\"callsign\":\"%s%s\",\"stopped\":%s,"
               "\"error\":\"\"}",
            client ? "true" : "false", online ? "true" : "false", online ? "TST" : "", online ? cid : "",
            stopped ? "true" : "false");
    fclose(f);
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b)
{
    if (m == WM_TIMER) {
        seconds++;
        status(seconds > 1, seconds > 1, 0);
        InvalidateRect(w, NULL, TRUE);
        return 0;
    }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        char z[300];
        int n = snprintf(z, sizeof z, "%s: CID %s on %s", seconds > 1 ? "Online" : "Signing in", cid, network);
        TextOutA(dc, 20, 30, z, n);
        EndPaint(w, &ps);
        return 0;
    }
    if (m == WM_DESTROY) {
        closed = 1;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, m, a, b);
}

int main(int argc, char **argv)
{
    char pw[160], path[1100];
    const char *base = strrchr(argv[0], '\\');
    WNDCLASSA c;
    HWND w;
    MSG m;
    FILE *f;
    int i, unknown = 0;
    base = base != NULL ? base + 1 : argv[0];
    snprintf(id, sizeof id, "%s", strncmp(base, "openfsd-", 8) == 0 ? base + 8 : "vpilot");
    id[strcspn(id, ".")] = '\0';
    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (strcmp(a, "--headless") == 0 || strcmp(a, "--no-dialogs") == 0 || strcmp(a, "--password-stdin") == 0)
            continue;
        if (strcmp(a, "--state") == 0)
            snprintf(state, sizeof state, "%s", v);
        else if (strcmp(a, "--network") == 0)
            snprintf(network, sizeof network, "%s", v);
        else if (strcmp(a, "--cid") == 0)
            snprintf(cid, sizeof cid, "%s", v);
        else if (strcmp(a, "--join") != 0 && strcmp(a, "--name") != 0 && strcmp(a, "--p2p") != 0 &&
                 strcmp(a, "--p2p-group") != 0 && strcmp(a, "--client") != 0 && strcmp(a, "--hold") != 0)
            unknown = 1;
        i++;
    }
    if (state[0] == '\0' || unknown)
        return 2;
    if (fgets(pw, (int)sizeof pw, stdin) == NULL)
        pw[0] = '\0';
    pw[strcspn(pw, "\r\n")] = '\0';
    snprintf(path, sizeof path, "%s\\args.txt", state);
    f = fopen(path, "wb");
    if (f != NULL) {
        for (i = 1; i < argc; i++)
            fprintf(f, "%s\n", argv[i]);
        fprintf(f, "password: %s\n", pw[0] ? "given" : "none");
        fclose(f);
    }
    SecureZeroMemory(pw, sizeof pw);
    memset(&c, 0, sizeof c);
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleA(NULL);
    c.lpszClassName = "openfsd-fake-client";
    c.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassA(&c);
    snprintf(path, sizeof path, "%s (a stand-in for tests)", id);
    w = CreateWindowA(c.lpszClassName, path, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 520, 160, NULL, NULL, c.hInstance,
                      NULL);
    if (w == NULL)
        return 4;
    status(0, 0, 0);
    SetTimer(w, 1, 1000, NULL);
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    status(0, 0, 1);
    return 0;
}
