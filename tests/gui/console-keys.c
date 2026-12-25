/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Windows: types into the console window of another process, and says what stands there, for
 * tests/gui/console.ps1:
 *
 *   console-keys PID OUT.txt [WAIT-MS] [TEXT|{ENTER}|{TAB}|{UP}|{LEFT}|{HOME}|{END}|{DELETE}|{BACK}|{ESC}|{CTRL+C}|{CTRL+D}]...
 *
 * OUT.txt gets the window's handle on the first line, then the lines of the screen, UTF-8. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static const struct {
    const wchar_t *name;
    WORD vk;
    wchar_t c;
    DWORD state;
} keys[] = {{L"{ENTER}", VK_RETURN, L'\r', 0},
            {L"{TAB}", VK_TAB, L'\t', 0},
            {L"{UP}", VK_UP, 0, ENHANCED_KEY},
            {L"{LEFT}", VK_LEFT, 0, ENHANCED_KEY},
            {L"{HOME}", VK_HOME, 0, ENHANCED_KEY},
            {L"{END}", VK_END, 0, ENHANCED_KEY},
            {L"{DELETE}", VK_DELETE, 0, ENHANCED_KEY},
            {L"{BACK}", VK_BACK, 8, 0},
            {L"{ESC}", VK_ESCAPE, 27, 0},
            {L"{CTRL+C}", 'C', 3, LEFT_CTRL_PRESSED},
            {L"{CTRL+D}", 'D', 4, LEFT_CTRL_PRESSED}};

static int press(HANDLE in, WORD vk, wchar_t c, DWORD state)
{
    INPUT_RECORD r[2];
    DWORD done = 0;
    ZeroMemory(r, sizeof r);
    r[0].EventType = r[1].EventType = KEY_EVENT;
    r[0].Event.KeyEvent.bKeyDown = TRUE;
    r[0].Event.KeyEvent.wRepeatCount = r[1].Event.KeyEvent.wRepeatCount = 1;
    r[0].Event.KeyEvent.wVirtualKeyCode = r[1].Event.KeyEvent.wVirtualKeyCode = vk;
    r[0].Event.KeyEvent.uChar.UnicodeChar = r[1].Event.KeyEvent.uChar.UnicodeChar = c;
    r[0].Event.KeyEvent.dwControlKeyState = r[1].Event.KeyEvent.dwControlKeyState = state;
    return WriteConsoleInputW(in, r, 2, &done) && done == 2 ? 0 : -1;
}

int wmain(int argc, wchar_t **argv)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    HANDLE in, out;
    FILE *f;
    SHORT y;
    int i, k;
    DWORD ms;
    if (argc < 3)
        return 2;
    f = _wfopen(argv[2], L"wb");
    if (f == NULL)
        return 2;
    FreeConsole();
    for (i = 0; !AttachConsole((DWORD)_wtoi(argv[1])); i++) { /* it may only just be opening it */
        if (i == 50) {
            fprintf(f, "0\nno console: error %lu\n", GetLastError());
            fclose(f);
            return 1;
        }
        Sleep(100);
    }
    SetConsoleCtrlHandler(NULL, TRUE);
    in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ms = argc > 3 ? (DWORD)_wtoi(argv[3]) : 0;
    for (i = 4; i < argc; i++) {
        const wchar_t *z = argv[i];
        for (k = 0; k < (int)(sizeof keys / sizeof keys[0]); k++)
            if (wcscmp(keys[k].name, z) == 0)
                break;
        if (k < (int)(sizeof keys / sizeof keys[0])) {
            if (press(in, keys[k].vk, keys[k].c, keys[k].state) != 0)
                return 1;
        } else
            for (; *z != 0; z++)
                if (press(in, 0, *z, 0) != 0)
                    return 1;
    }
    Sleep(ms);
    fprintf(f, "%lld\n", (long long)(INT_PTR)GetConsoleWindow());
    if (!GetConsoleScreenBufferInfo(out, &info)) {
        fprintf(f, "no screen: error %lu\n", GetLastError());
        fclose(f);
        return 1;
    }
    for (y = info.srWindow.Top; y <= info.srWindow.Bottom; y++) {
        wchar_t row[512];
        char utf[2048];
        DWORD n = 0;
        COORD at;
        int m;
        at.X = 0;
        at.Y = y;
        if (!ReadConsoleOutputCharacterW(out, row, (DWORD)(info.dwSize.X < 512 ? info.dwSize.X : 512), at, &n))
            break;
        while (n > 0 && row[n - 1u] == L' ')
            n--;
        m = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, row, (int)n, utf, (int)sizeof utf, NULL, NULL) : 0;
        fwrite(utf, 1, (size_t)m, f);
        fputc('\n', f);
    }
    fclose(f);
    return 0;
}
