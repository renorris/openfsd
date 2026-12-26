#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""A person at a terminal, for the upgrade drills: runs a program in a terminal of 80 x 24 and presses keys.

    screens.py LOG 'TEXT=>KEYS'... -- PROGRAM ARG...

Waits until TEXT is on the screen, notes the screen in LOG, presses KEYS (enter, esc, up, down, home, space, clear, or
text to type; several with commas), and goes on with the next one. After the last one the program has to end by
itself: one that waits for a key nobody expected fails. What it prints outside its screens goes to stdout.
The status is the program's. KEYS "hangup": the connection is lost as soon as TEXT is there, and the status is
129. Python standard library only.
"""

import codecs
import fcntl
import os
import pty
import re
import select
import struct
import sys
import termios
import time

KEYS = {"enter": "\r", "esc": "\x1b", "up": "\x1b[A", "down": "\x1b[B", "home": "\x1b[H",
        "space": " ", "clear": "\x15"}
WAIT = 90  # seconds for a screen, and for the end
ESCAPES = re.compile(r"\x1b\[([0-9;?]*)([A-Za-z])|\x1b[()][A-Z0-9]|\x1b[=>78]")
ROWS, COLS = 24, 80


class Screen:
    """What is on the screen. openfsdctl draws only the rows that have changed, so it takes more than the last bytes.
    It knows what openfsdctl uses: rows and columns are set, lines and the screen are cleared, long lines are cut."""

    def __init__(self):
        self.rest, self.rows, self.y, self.x = "", [[" "] * COLS for _ in range(ROWS)], 0, 0

    def feed(self, text):
        text, at = self.rest + text, 0
        self.rest = ""
        while at < len(text):
            c = text[at]
            if c == "\x1b":
                m = ESCAPES.match(text, at)
                if not m:
                    if len(text) - at < 16:  # the rest of it comes with the next bytes
                        self.rest = text[at:]
                        return
                    at += 1
                    continue
                at = m.end()
                if m.group(2):
                    self.control(m.group(1), m.group(2))
                continue
            at += 1
            if c == "\n":
                self.y += 1
                if self.y == ROWS:
                    self.rows, self.y = self.rows[1:] + [[" "] * COLS], ROWS - 1
            elif c == "\r":
                self.x = 0
            elif c >= " " and self.x < COLS:
                self.rows[self.y][self.x] = c
                self.x += 1

    def control(self, args, what):
        n = [int(a) if a.isdigit() else 0 for a in args.split(";")]
        if what == "H":
            self.y = min(max(n[0], 1), ROWS) - 1
            self.x = min(max(n[1] if len(n) > 1 else 1, 1), COLS) - 1
        elif what == "K":
            self.rows[self.y][self.x:] = [" "] * (COLS - self.x)
        elif what == "J" or args == "?1049":
            for y in range(0 if n[0] == 2 or args == "?1049" else self.y + 1, ROWS):
                self.rows[y] = [" "] * COLS
            if n[0] == 0 and what == "J":
                self.rows[self.y][self.x:] = [" "] * (COLS - self.x)

    def text(self):
        return "\n".join("".join(r).rstrip() for r in self.rows).strip("\n")


def main():
    log, args = sys.argv[1], sys.argv[2:]
    cut = args.index("--")
    steps = [a.split("=>", 1) for a in args[:cut]]
    pid, fd = pty.fork()
    if pid == 0:
        os.environ.update(TERM="xterm-256color", LANG="C.UTF-8")
        time.sleep(0.3)  # until the size below is set
        os.execvp(args[cut + 1], args[cut + 1:])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    seen, since, out = "", time.monotonic(), open(log, "w", encoding="utf-8")
    decoder, shown = codecs.getincrementaldecoder("utf-8")("replace"), Screen()

    def screen():
        return shown.text()

    while True:
        if select.select([fd], [], [], 0.2)[0]:
            try:
                data = os.read(fd, 65536)
            except OSError:  # the program has ended
                break
            if not data:
                break
            data = decoder.decode(data)
            seen += data
            shown.feed(data)
            if steps and steps[0][1] == "hangup" and steps[0][0] in screen():  # a screen that keeps moving
                out.write(f"{screen()}\n---- hangup\n")
                os.close(fd)
                os.waitpid(pid, 0)
                sys.exit(129)
        elif steps and steps[0][0] in screen():  # drawn, and quiet
            text, keys = steps.pop(0)
            out.write(f"{screen()}\n---- {keys}\n")
            for key in keys.split(","):
                os.write(fd, KEYS.get(key, key).encode())
                time.sleep(0.2)
            since = time.monotonic()
        if time.monotonic() - since > WAIT:
            os.kill(pid, 9)
            out.write(screen() + "\n---- nothing: it waits\n")
            sys.exit(f"screens.py: it waits {'for ' + steps[0][0] if steps else 'for a key'}; on the screen:\n{screen()}")
    status = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
    # after the alternate screen: what stays in the terminal
    print(ESCAPES.sub("", seen[max(0, seen.rfind("\x1b[?1049l")):]).replace("\r", "").strip())
    if steps:
        sys.exit(f"screens.py: it ended (status {status}) before '{steps[0][0]}' was on the screen")
    sys.exit(status)


main()
