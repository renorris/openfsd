#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""A person at a terminal, for the upgrade drills: runs a program in a terminal of 80 x 24 and presses keys.

    screens.py LOG 'TEXT=>KEYS'... -- PROGRAM ARG...

Waits until TEXT is on the screen, notes the screen in LOG, presses KEYS (enter, esc, up, down, space, clear, or
text to type; several with commas), and goes on with the next one. After the last one the program has to end by
itself: one that waits for a key nobody expected fails. What it prints outside its screens goes to stdout.
The status is the program's. KEYS "hangup": the connection is lost as soon as TEXT is there, and the status is
129. Python standard library only.
"""

import fcntl
import os
import pty
import re
import select
import struct
import sys
import termios
import time

KEYS = {"enter": "\r", "esc": "\x1b", "up": "\x1b[A", "down": "\x1b[B", "space": " ", "clear": "\x15"}
WAIT = 90  # seconds for a screen, and for the end
ESCAPES = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[()][A-Z0-9]|\x1b[=>78]")


def main():
    log, args = sys.argv[1], sys.argv[2:]
    cut = args.index("--")
    steps = [a.split("=>", 1) for a in args[:cut]]
    pid, fd = pty.fork()
    if pid == 0:
        os.environ.update(TERM="xterm-256color", LANG="C.UTF-8")
        time.sleep(0.3)  # until the size below is set
        os.execvp(args[cut + 1], args[cut + 1:])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    seen, since, out = "", time.monotonic(), open(log, "w", encoding="utf-8")

    def plain(start):  # the text since the last START, without colours
        return ESCAPES.sub("", seen[max(0, seen.rfind(start)):]).replace("\r", "").rstrip()

    def screen():
        return plain("\x1b[H")

    while True:
        if select.select([fd], [], [], 0.2)[0]:
            try:
                data = os.read(fd, 65536)
            except OSError:  # the program has ended
                break
            if not data:
                break
            seen += data.decode("utf-8", "replace")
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
                time.sleep(0.15)
            since = time.monotonic()
        if time.monotonic() - since > WAIT:
            os.kill(pid, 9)
            out.write(screen() + "\n---- nothing: it waits\n")
            sys.exit(f"screens.py: it waits {'for ' + steps[0][0] if steps else 'for a key'}; on the screen:\n{screen()}")
    status = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
    # after the alternate screen: what stays in the terminal
    print(plain("\x1b[?1049l").strip())
    if steps:
        sys.exit(f"screens.py: it ended (status {status}) before '{steps[0][0]}' was on the screen")
    sys.exit(status)


main()
