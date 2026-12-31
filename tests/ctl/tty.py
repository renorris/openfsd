#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""However openfsdctl ends, the shell's terminal is as it was: what is typed shows again.

A pty with a session leader that lives on, as a shell does, and in it main() of install.sh with its own traps. The
console is one that only waits for a key: it is left with q, Ctrl-C (also twice), TERM and HUP. Says what is wrong,
one line for each; says nothing when all is well. Used by tests/ctl/check.sh.

    tests/ctl/tty.py install.sh BASH
"""
import os
import pty
import select
import signal
import sys
import termios
import time
from concurrent.futures import ThreadPoolExecutor

LIMIT = 10.0  # a slow machine needs a second or two
WAYS = ("q", "ctrl-c", "ctrl-c twice", "TERM", "HUP")
CONSOLE = r"""
OPENFSDCTL_SOURCE_ONLY=1 . "$1"
as_root() { return 1; }
sudo() { return 1; }
installed() { return 1; }
fleet_count() { echo 1; }
net_console() {
    ui_start
    while ! { ui_key && [ "$KEY" = q ]; }; do :; done
    ui_stop
}
main console
"""


def shell(argv):
    """The session leader: runs argv in the foreground, then says what the terminal is like."""
    for s in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(s, signal.SIG_DFL)  # what is ignored here could not be trapped there
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    os.environ["TERM"] = "xterm-256color"
    before = termios.tcgetattr(0)
    kid = os.fork()
    if kid == 0:
        os.setpgid(0, 0)
        os.tcsetpgrp(0, os.getpid())
        signal.signal(signal.SIGTTOU, signal.SIG_DFL)
        os.execvp(argv[0], argv)
    os.write(1, b"\nPID %d\n" % kid)
    os.waitpid(kid, 0)
    os.tcsetpgrp(0, os.getpid())
    now = termios.tcgetattr(0)
    off = [n for n, i, bit in (("echo", 3, termios.ECHO), ("lines", 3, termios.ICANON), ("Ctrl-C", 3, termios.ISIG),
                               ("newlines", 1, termios.OPOST)) if before[i] & bit and not now[i] & bit]
    os.write(1, b"\nEND %s\n" % (", ".join(off).encode() or b"-"))
    time.sleep(0.5)  # it is read before the terminal goes
    os._exit(0)


def leave(job):
    script, bash, way, wait = job
    leader, tty = pty.fork()
    if leader == 0:
        try:
            shell([bash, "-c", CONSOLE, "bash", script])
        finally:
            os._exit(1)
    seen, begun, at = b"", time.time(), None
    todo = [way] if way != "ctrl-c twice" else ["ctrl-c", "ctrl-c"]
    while time.time() - begun < LIMIT and b"\nEND " not in seen:
        if select.select([tty], [], [], 0.02)[0]:
            try:
                seen += os.read(tty, 65536).replace(b"\r", b"")
            except OSError:
                break
        if at is None and b"\x1b[?1049h" in seen:
            at = time.time() + wait
        if at is not None and todo and time.time() >= at:
            now = todo.pop(0)
            if now == "q":
                os.write(tty, b"q")
            elif now == "ctrl-c":
                os.write(tty, b"\x03")
            else:
                os.kill(int(seen.split(b"PID ")[1].split()[0]), getattr(signal, "SIG" + now))
            at = time.time() + 0.01
    os.kill(leader, signal.SIGKILL)
    os.close(tty)  # first: macOS ends no process whose last words nobody has read
    os.waitpid(leader, 0)
    if b"\nEND " not in seen:
        return "left with %s: it does not end: %r" % (way, seen[-300:])
    off = seen.split(b"\nEND ")[1].split(b"\n")[0].decode()
    if off != "-":
        return "left with %s: the terminal has no %s afterwards" % (way, off)
    if seen.count(b"\x1b[?1049l") < 1:
        return "left with %s: its screen stays" % way
    return ""


def main():
    script, bash = os.path.abspath(sys.argv[1]), sys.argv[2]
    jobs = [(script, bash, way, wait) for way in WAYS for wait in (0.05, 0.31, 0.47)]
    with ThreadPoolExecutor(5) as pool:
        for why in sorted(set(pool.map(leave, jobs)) - {""}):
            print(why)


if __name__ == "__main__":
    main()
