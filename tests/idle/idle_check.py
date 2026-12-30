#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""A server with nobody on it sleeps (docs/operations.md, "With nobody on the server").

usage: python3 tests/idle/idle_check.py ./openfsd build/adapter-probe build/idle-silent     (make idle-check)

Four servers at the same time, each with its own part:

  * empty: over ten seconds no wakeups and practically no processor time; then HTTP answers at once and /readyz says
    ready; a connection to /metrics that stays open does not bring the tick back, and neither does somebody who
    connects to the v2 port and never logs in; SIGTERM ends it while it sleeps.
  * a pilot on the adapter library logs in after the sleep; then there are 30 ticks a second; when they have left the
    server sleeps again.
  * demo traffic: it sleeps although aircraft are there. Somebody who watches the website's map wakes it, and a
    plaintext client does; without them it sleeps again.
  * the sweatbox, with airport data to load: it sleeps although a session with an aircraft is open, which
    goes on when its operator comes back and can load a second airport.

Wakeups are those of all threads, as the system counts them: on Linux context switches from /proc, on macOS
proc_pid_rusage. Standard library only.
"""
import ctypes, glob, json, os, queue, re, shutil, signal, socket, subprocess, sys, tempfile, threading, time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../locale"))
import texts

AIRPORTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../fixtures/sweatbox/made-up.airports.bin")
QUIET_S = 10.0
WAKEUPS = 3  # in that time: none is meant, the system may have its own reasons for one
CPU_MS = 5.0
STRANGER = 60  # wakeups for one who connects and is sent away: about a tenth of what the ticks alone would be
PASSWORD = texts.pattern("server.log.created_administrator", password="@").replace("@", r"(\S+)")
JOIN = texts.pattern("server.log.join_link", link="@").replace("@", r"(\S+)")
failures = 0
lock = threading.Lock()


def ok(part, what, good, more=""):
    global failures
    with lock:
        failures += not good
        print(("ok   " if good else "FAIL ") + f"{part}: {what}" + (f" ({more})" if more else ""), flush=True)
    return good


if sys.platform == "darwin":
    class Rusage(ctypes.Structure):  # struct rusage_info_v0
        _fields_ = [("uuid", ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in (
            "user", "system", "idle_wakeups", "interrupt_wakeups", "pageins", "wired", "resident", "footprint",
            "start", "exit")]

    libproc = ctypes.CDLL("/usr/lib/libproc.dylib")
    timebase = (ctypes.c_uint32 * 2)()
    ctypes.CDLL(None).mach_timebase_info(timebase)

    def used(pid):
        """Wakeups and milliseconds of processor time since the start."""
        r = Rusage()
        if libproc.proc_pid_rusage(pid, 0, ctypes.byref(r)) != 0:
            raise OSError("proc_pid_rusage")
        return r.idle_wakeups + r.interrupt_wakeups, (r.user + r.system) * timebase[0] / timebase[1] / 1e6
else:
    def used(pid):
        """Context switches and milliseconds of processor time of the threads there are."""
        switches, ns = 0, 0
        for t in glob.glob(f"/proc/{pid}/task/*"):
            with open(t + "/status") as f:
                switches += sum(int(n) for n in re.findall(r"^\w*voluntary_ctxt_switches:\s*(\d+)", f.read(), re.M))
            with open(t + "/schedstat") as f:
                ns += int(f.read().split()[0])
        return switches, ns / 1e6


def port(kind):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Server:
    def __init__(self, exe, part, *more):
        self.part, self.tmp = part, tempfile.mkdtemp(prefix="openfsd-idle-")
        self.fsd, self.http = port(socket.SOCK_STREAM), port(socket.SOCK_STREAM)
        self.log = os.path.join(self.tmp, "log")
        with open(self.log, "w") as f:
            self.p = subprocess.Popen([exe, "--db", os.path.join(self.tmp, "t.db"), "--fsd", f"127.0.0.1:{self.fsd}",
                                       "--http", f"127.0.0.1:{self.http}", "--v2-listen",
                                       f"127.0.0.1:{port(socket.SOCK_DGRAM)}", "--v2-public-host", "127.0.0.1", *more],
                                      stdout=f, stderr=f)
        end = time.monotonic() + 20
        while True:
            try:
                if json.loads(self.get("/readyz"))["ready"]:
                    return
            except (OSError, ValueError):
                pass
            if self.p.poll() is not None or time.monotonic() > end:
                raise RuntimeError(f"{part}: the server does not start: {self.said()[-2000:]}")
            time.sleep(0.05)

    def said(self, what=None):
        with open(self.log, errors="replace") as f:
            s = f.read()
        return re.search(what, s).group(1) if what else s

    def get(self, path):
        with urllib.request.urlopen(f"http://127.0.0.1:{self.http}{path}", timeout=5) as r:
            return r.read().decode()

    def ticks(self):
        return int(re.search(r"^openfsd_v2_tick_duration_seconds_count (\d+)$", self.get("/metrics"), re.M).group(1))

    def goes_to_sleep(self, what, seconds=20):
        """Waits, without asking the server anything, until there is a second without a wakeup."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            a = used(self.p.pid)[0]
            time.sleep(1.0)
            if used(self.p.pid)[0] - a <= 1:
                return True
        return ok(self.part, what, False, f"still awake after {seconds} s")

    def is_quiet(self, what):
        w, ms = used(self.p.pid)
        time.sleep(QUIET_S)
        w1, ms1 = used(self.p.pid)
        ok(self.part, what, w1 - w <= WAKEUPS and ms1 - ms <= CPU_MS,
           f"{w1 - w} wakeups and {ms1 - ms:.1f} ms of processor time in {QUIET_S:.0f} s")

    def has_ticks(self, what):
        n, t = self.ticks(), time.monotonic()
        time.sleep(3.0)
        rate = (self.ticks() - n) / (time.monotonic() - t)
        ok(self.part, what, 25 < rate < 33, f"{rate:.1f} ticks a second")

    def ends(self):
        t = time.monotonic()
        self.p.send_signal(signal.SIGTERM)
        try:
            code = self.p.wait(15)
        except subprocess.TimeoutExpired:
            code = None
        s = time.monotonic() - t
        ok(self.part, "SIGTERM ends it while it sleeps", code == 0 and s < 2.0, f"exit status {code} after {s:.2f} s")

    def clear(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()
        shutil.rmtree(self.tmp, ignore_errors=True)


def stranger(s, silent):
    """One connects to the v2 port, says nothing, and is sent away when their time is over."""
    n, w = s.ticks(), used(s.p.pid)[0]
    t = time.monotonic()
    p = subprocess.run([silent, s.said(JOIN)], stdout=subprocess.PIPE, text=True, timeout=60)
    took, w = time.monotonic() - t, used(s.p.pid)[0] - w
    ok(s.part, "somebody who does not log in is sent away", p.returncode == 0 and p.stdout.split() == ["up", "closed"],
       f"{took:.1f} s")
    ok(s.part, "they cost it a few wakeups", w <= STRANGER, str(w))
    ok(s.part, "and brought no ticks", s.ticks() == n, str(s.ticks() - n))


def part_empty(s, _probe, silent):
    if s.goes_to_sleep("goes to sleep after the start"):
        s.is_quiet("asleep with nobody there")
    for path, want in (("/healthz", None), ("/readyz", '"ready":true'), ("/", None)):
        t = time.monotonic()
        body = s.get(path)
        ms = (time.monotonic() - t) * 1000
        ok(s.part, f"{path} answers at once after the sleep", ms < 500 and (want is None or want in body.replace(" ", "")),
           f"{ms:.0f} ms")
    n = s.ticks()
    with socket.create_connection(("127.0.0.1", s.http), timeout=5) as c:
        c.sendall(b"GET /metrics HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        got = c.recv(65536)
        ok(s.part, "/metrics is served on a connection that stays open", got.startswith(b"HTTP/1.1 200"))
        c.settimeout(0.5)
        try:
            while c.recv(65536):
                pass
        except socket.timeout:
            pass
        s.is_quiet("asleep while that connection is open")
        c.settimeout(5)
        c.sendall(b"GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        ok(s.part, "and it still answers there", c.recv(65536).startswith(b"HTTP/1.1 200"))
    ok(s.part, "none of that brought ticks", s.ticks() == n, f"{s.ticks() - n}")
    s.goes_to_sleep("goes to sleep again")
    stranger(s, silent)
    s.goes_to_sleep("goes to sleep after them")
    s.ends()


def part_pilot(s, probe, _silent):
    s.goes_to_sleep("goes to sleep after the start")
    time.sleep(3.0)
    p = subprocess.Popen([probe, "--join", s.said(JOIN), "--state", os.path.join(s.tmp, "pilot")],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
    said = queue.Queue()
    threading.Thread(target=lambda: [said.put(x) for x in p.stdout], daemon=True).start()
    try:
        t = time.monotonic()
        p.stdin.write(f"connect pilot EIN1 1 {s.said(PASSWORD)} Test Person\npos 53.42 -6.27 3000 280 200\n")
        online = False
        while not online and time.monotonic() < t + 15:
            try:
                online = json.loads(said.get(timeout=0.2)).get("ev") == "online"
            except (queue.Empty, ValueError):
                pass
        ok(s.part, "a pilot logs in after the sleep", online, f"{time.monotonic() - t:.1f} s")
        s.has_ticks("ticks while a pilot is there")
        skipped = re.search(r"^openfsd_v2_ticks_skipped_total (\d+)$", s.get("/metrics"), re.M).group(1)
        ok(s.part, "the sleep is not counted as ticks that were left out", int(skipped) < 30, skipped)
        p.stdin.write("quit\n")
        p.stdin.flush()
        p.wait(10)
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
    if s.goes_to_sleep("goes to sleep when the pilot has left"):
        s.is_quiet("asleep when the pilot has left")
    s.ends()


def part_traffic(s, _probe, _silent):
    if s.goes_to_sleep("goes to sleep with demo traffic"):
        s.is_quiet("asleep with demo traffic")
    with urllib.request.urlopen(f"http://127.0.0.1:{s.http}/api/v1/live", timeout=10) as r:
        r.readline()
        time.sleep(0.5)
        s.has_ticks("ticks while somebody watches the website")
    s.goes_to_sleep("goes to sleep when they stopped watching")
    with socket.create_connection(("127.0.0.1", s.fsd), timeout=10) as c:
        c.sendall(f"$IDEIN2:SERVER:de1e:Test:1:0:1:1\r\n#APEIN2:SERVER:1:{s.said(PASSWORD)}:1:101:1:Test\r\n".encode())
        time.sleep(1.0)
        s.has_ticks("ticks while a plaintext client is there")
    s.goes_to_sleep("goes to sleep when it has gone")
    s.ends()


class Operator:
    """A controller on the adapter library who runs the sweatbox."""

    def __init__(self, s, probe, callsign):
        self.p = subprocess.Popen([probe, "--join", s.said(JOIN), "--state", os.path.join(s.tmp, "operator")],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.said = queue.Queue()
        threading.Thread(target=lambda: [self.said.put(x) for x in self.p.stdout], daemon=True).start()
        self.p.stdin.write(f"sbx enable 1\ncontroller 3 100 121900 53.4264 -6.2499\n"
                           f"connect atc:12 {callsign} 1 {s.said(PASSWORD)} Test Person\nwait sweatbox ready\n")

    def hears(self, what, seconds=15):
        """All that came until a line with these words, or None."""
        end, got = time.monotonic() + seconds, ""
        while time.monotonic() < end:
            try:
                got += self.said.get(timeout=0.2)
            except queue.Empty:
                continue
            if what in got:
                return got
        return None

    def does(self, line, seconds=15):
        self.p.stdin.write(f"sbx do {line}\nsbx end {seconds}\n")
        got = self.hears('"sweatbox-done"', seconds + 1)
        return got is not None and '"error"' not in got

    def leaves(self):
        if self.p.poll() is None:
            try:
                self.p.stdin.write("quit\n")
                self.p.stdin.flush()
                self.p.wait(10)
            except (OSError, subprocess.TimeoutExpired):
                self.p.kill()
                self.p.wait()


def part_sweatbox(s, probe, _silent):
    s.goes_to_sleep("goes to sleep after the start")
    o = Operator(s, probe, "ZZMA_I_TWR")
    try:
        ok(s.part, "the sweatbox is ready", o.hears('"ready"') is not None)
        for line in ("airport zzma", "add i l j 27 9 a320"):
            ok(s.part, line, o.does(line))
        s.has_ticks("ticks while its operator is there")
    finally:
        o.leaves()
    if s.goes_to_sleep("goes to sleep with an open session"):
        s.is_quiet("asleep with that session")
    o = Operator(s, probe, "ZZMA_I_GND")
    try:
        o.hears('"ready"')
        ok(s.part, "the operator is back in the session", o.does("join 1"))
        ok(s.part, "a second airport is loaded after the sleep", o.does("airport zzsm") and o.does("add v s p zzma/27 5"))
        s.has_ticks("ticks again")
    finally:
        o.leaves()
    s.goes_to_sleep("goes to sleep again")
    s.ends()


def run(exe, probe, silent, part, fn, *more):
    s = None
    try:
        s = Server(exe, part, *more)
        fn(s, probe, silent)
    except Exception as e:  # one part must not hide what the others found
        ok(part, "runs to its end", False, f"{type(e).__name__}: {e}")
    finally:
        if s is not None:
            s.clear()


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    programs = [os.path.abspath(a) for a in sys.argv[1:]]
    parts = [threading.Thread(target=run, args=(*programs, *a)) for a in (
        ("empty", part_empty),
        ("pilot", part_pilot),
        ("traffic", part_traffic, "--demo-pilots", "20"),
        ("sweatbox", part_sweatbox, "--sweatbox", "on", "--airports-file", AIRPORTS, "--airports", "accept-gpl-2.0"))]
    for t in parts:
        t.start()
    for t in parts:
        t.join()
    print("idle-check: " + ("ok" if failures == 0 else f"{failures} failed"))
    sys.exit(failures != 0)


if __name__ == "__main__":
    main()
