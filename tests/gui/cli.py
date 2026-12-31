#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The sweatbox terminal (openfsd-client --sweatbox-cli) against a real server with a new database: make clients-check.

usage: python3 tests/gui/cli.py build/sbxcli|./openfsd-client ./openfsd [-v]

As a script would use it (-c, a pipe, a file, --json, exit codes), and as a person does: on a terminal of its own, whose
screen is kept here, so that what is checked is what stands there and not which bytes were sent.
"""
import fcntl, json, os, pty, re, select, signal, socket, sqlite3, struct, subprocess, sys, tempfile, termios, threading, time

CLIENT, SERVER = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
VERBOSE = "-v" in sys.argv
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FIX = os.path.join(ROOT, "tests/fixtures/sweatbox")
T = tempfile.mkdtemp(prefix="sbxcli")
sys.path.insert(0, os.path.join(ROOT, "tests/locale"))
from texts import pattern, text  # what the terminal says is looked for as locale/ has it; what the server says, as it comes
checks = failures = 0


def ok(what, good, more=""):
    global checks, failures
    checks += 1
    if not good:
        failures += 1
    if VERBOSE or not good:
        print(("ok   " if good else "FAIL ") + what + (f"\n     {more}" if more and not good else ""), flush=True)
    return good


# ---- the server


def port(kind):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Server:
    def __init__(self):
        self.logins = "0"  # no limit: every line of this test is a login
        self.db, self.log = os.path.join(T, "openfsd.db"), os.path.join(T, "log")
        self.http, self.udp, self.p = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM), None
        self.start()
        text = open(self.log).read()
        self.link = re.search(r"v2 join link: (\S+)", text).group(1)
        self.password = re.search(r"created administrator: CID 1, password (\S+)", text).group(1).rstrip(",.")

    def start(self):
        with open(self.log, "ab") as log:
            at = log.tell()
            self.p = subprocess.Popen([SERVER, "--db", self.db, "--http", f"127.0.0.1:{self.http}", "--v2-listen",
                                       f"127.0.0.1:{self.udp}", "--v2-public-host", "127.0.0.1", "--fsd-legacy", "off", "--winds-url", "off",
                                       "--v2-logins-per-min", self.logins],
                                      stdout=log, stderr=log, stdin=subprocess.DEVNULL)
        for _ in range(100):
            if b"v2 join link: " in open(self.log, "rb").read()[at:]:
                return
            time.sleep(0.1)
        raise SystemExit("cli.py: the server did not start:\n" + open(self.log).read())

    def stop(self, how=signal.SIGTERM):
        self.p.send_signal(how)
        self.p.wait()


S = Server()
CONF = os.path.join(T, "conf")
ENV = dict(os.environ, SBX_PW=S.password, TERM="xterm-256color", HOME=T, OPENFSD_CLIENT_KEYSTORE="off")
ENV.pop("NO_COLOR", None)


def line(*args, conf=CONF, link=None):
    return [CLIENT, "--sweatbox-cli", "--config", conf, "--link", link or S.link, "--cid", "1", *args]


def run(*args, text="", env=ENV, cwd=T, timeout=60, **how):
    p = subprocess.run(line(*args, **how), input=text, capture_output=True, text=True, env=env, cwd=cwd, timeout=timeout)
    if VERBOSE:
        print("     $", *args, "\n     " + (p.stdout + p.stderr).replace("\n", "\n     "), f"[{p.returncode}]")
    return p


def bare(*args, cwd=T):
    return subprocess.run([CLIENT, "--sweatbox-cli", *args], input="", capture_output=True, text=True, env=ENV, cwd=cwd, timeout=60)


# ---- a terminal


class Screen:
    """As much of a terminal as the client uses."""

    def __init__(self, w=100, h=30):
        self.w, self.h, self.x, self.y, self.odd, self.left = w, h, 0, 0, [], b""
        self.rows, self.other, self.alt, self.gone = [[" "] * w for _ in range(h)], None, False, []

    def feed(self, data):
        text = (self.left + data).decode("utf-8", "surrogateescape")
        self.left = b""
        i = 0
        while i < len(text):
            c = text[i]
            if c == "\x1b":
                m = re.compile(r"\x1b\[([?0-9;]*)([A-Za-z])").match(text, i)
                if not m:
                    if len(text) - i < 12:
                        self.left = text[i:].encode("utf-8", "surrogateescape")
                        return
                    self.odd.append(repr(text[i:i + 8]))
                    i += 1
                    continue
                self.csi(m.group(1), m.group(2))
                i = m.end()
                continue
            if c == "\r":
                self.x = 0
            elif c == "\n":
                self.down()
            elif c == "\b":
                self.x = max(0, self.x - 1)
            elif ord(c) < 32:
                self.odd.append(repr(c))
            else:
                if self.x >= self.w:
                    self.x = 0
                    self.down()
                self.rows[self.y][self.x] = c
                self.x += 1
            i += 1

    def down(self):
        if self.y < self.h - 1:
            self.y += 1
        else:
            if not self.alt:
                self.gone.append("".join(self.rows[0]).rstrip())
            self.rows = self.rows[1:] + [[" "] * self.w]

    def csi(self, a, k):
        n = int(a) if a.isdigit() else 1
        if k == "K":
            self.rows[self.y][self.x:] = [" "] * (self.w - self.x)
        elif k == "C":
            self.x = min(self.w - 1, self.x + n)
        elif k == "H" and a == "":
            self.x = self.y = 0
        elif k == "J" and a == "2":
            self.rows = [[" "] * self.w for _ in range(self.h)]
        elif k in "hl" and a == "?1049":
            if k == "h":
                self.other, self.alt = (self.rows, self.x, self.y), True
                self.rows, self.x, self.y = [[" "] * self.w for _ in range(self.h)], 0, 0
            else:
                (self.rows, self.x, self.y), self.alt = self.other, False
        elif k == "m" or (k in "hl" and a == "?25"):
            pass
        else:
            self.odd.append(f"CSI {a}{k}")

    def text(self):
        return "\n".join(self.gone + ["".join(r).rstrip() for r in self.rows]).rstrip()

    def here(self):
        return "".join(self.rows[self.y]).rstrip()


class Person:
    def __init__(self, *args, w=100, h=30, conf=CONF, env=ENV):
        self.s, self.raw = Screen(w, h), b""
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(T)
            os.execve(CLIENT, line(*args, conf=conf), env)
        self.size(w, h)

    def size(self, w, h):
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", h, w, 0, 0))

    def look(self, seconds=0.0):
        end = time.monotonic() + seconds
        while True:
            left = end - time.monotonic()
            if not select.select([self.fd], [], [], max(0.0, min(left, 0.05)))[0]:
                if left <= 0:
                    return
                continue
            try:
                b = os.read(self.fd, 65536)
            except OSError:
                return
            if not b:
                return
            self.raw += b
            self.s.feed(b)

    def until(self, what, seconds=15.0):
        end = time.monotonic() + seconds
        good = what if callable(what) else (lambda: what in self.s.text())
        while time.monotonic() < end:
            self.look(0.05)
            if good():
                return True
        return False

    def type(self, z):
        os.write(self.fd, z.encode())

    def do(self, z, want, seconds=15.0):
        """Type a line; what comes after it on the screen has `want`."""
        n = len(self.s.gone)
        self.type(z + "\r")
        good = self.until(lambda: want in "\n".join(self.s.text().split("\n")[max(0, n - 1):]), seconds)
        return ok(f"typed {z!r}: {want!r}", good, self.s.text())

    def end(self, seconds=10.0):
        """Its exit code, or None: it goes on."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.look(0.05)
            pid, st = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                os.close(self.fd)
                return os.waitstatus_to_exitcode(st) if hasattr(os, "waitstatus_to_exitcode") else st >> 8
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)
        return None


# ---- files alone


def files():
    p = bare("check", f"{FIX}/EIDW.airport.json", f"{FIX}/EIDW.scenario.json", f"{FIX}/EIDW.apt", f"{FIX}/EIDW.air")
    ok("check: all good", p.returncode == 0 and f"EIDW.air: {text('gui.terminal.file.scenario', 6, count=6, airport='EIDW')} "
       f"{text('gui.terminal.file.errors', 0, count=0)}" in p.stdout, p.stdout + p.stderr)
    bad = os.path.join(T, "bad.air")
    good = open(f"{FIX}/EIDW.air", encoding="latin-1", newline="").read()
    with open(bad, "w", encoding="latin-1", newline="") as f:
        f.write(good + "NOT:AN:AIRCRAFT\r\n")
    p = bare("check", bad)
    ok("check: a bad line has its number, and the code is 1",
       p.returncode == 1 and re.search(rf"bad\.air:\d+: {pattern('gui.terminal.file.error')}: ", p.stderr) is not None, p.stdout + p.stderr)
    p = bare("--json", "check", bad)
    ev = [json.loads(x) for x in p.stdout.splitlines()]
    ok("check --json", p.returncode == 1 and any(e["event"] == "issue" and e["severity"] == "error" and e["line"] > 0 for e in ev), p.stdout)
    p = bare("check", os.path.join(T, "nothing.apt"))
    ok("check: a file that is not there", p.returncode == 1 and re.search(pattern("gui.sweatbox.file.unreadable"), p.stderr) is not None, p.stderr)

    for a, b in (("EIDW.airport.json", "x.apt"), ("EIDW.apt", "y.airport.json"), ("EIDW.scenario.json", "x.air"), ("EIDW.air", "y.scenario.json")):
        p = bare("convert", f"{FIX}/{a}", b)
        ok(f"convert {a} {b}", p.returncode == 0 and os.path.getsize(os.path.join(T, b)) > 200, p.stdout + p.stderr)
    p = bare("check", "x.apt", "y.airport.json", "x.air", "y.scenario.json")
    ok("what was converted is good", p.returncode == 0, p.stdout + p.stderr)
    p = bare("convert", f"{FIX}/EIDW.airport.json", "z.air")
    ok("convert: not an airport into a scenario", p.returncode == 1 and text("gui.terminal.file.ending_airport") in p.stderr and not os.path.exists(os.path.join(T, "z.air")), p.stderr)

    p = bare("route", f"{FIX}/EIDW.airport.json", "101", "f", "b4", "28l")
    ok("route", p.returncode == 0 and re.search(pattern("gui.terminal.file.route_hold", point="28L"), p.stdout) is not None, p.stdout + p.stderr)
    p = bare("route", f"{FIX}/EIDW.airport.json", "101", "m k 16")
    ok("route: a way it found by itself, with the note", p.returncode == 0 and re.search(pattern("sweatbox.route.gap", one="M", next="K"), p.stdout) is not None,
       p.stdout + p.stderr)
    p = bare("route", f"{FIX}/EIDW.airport.json", "101", "zz 16")
    ok("route: why not, as the planner says it", p.returncode == 1 and text("sweatbox.route.no_taxiway", taxiway="ZZ") in p.stderr, p.stderr)
    p = bare("--json", "route", f"{FIX}/EIDW.airport.json", "@101", "f b4 28l")
    ok("route --json", p.returncode == 0 and json.loads(p.stdout)["holds"] == ["28L"] and len(json.loads(p.stdout)["points"]) > 3, p.stdout)

    data = f"{FIX}/made-up.apt.dat"
    code = re.search(r"^1\s+\S+\s+\d\s+\d\s+(\S+)", open(data, encoding="utf-8", errors="replace").read(), re.M).group(1)
    for out in ("made.airport.json", "made.apt"):
        p = bare("airport", code.lower(), "--aptdat", data, "-o", out)
        ok(f"airport {code} -o {out}", p.returncode == 0 and text("gui.terminal.file.written") in p.stdout, p.stdout + p.stderr)
    p = bare("check", "made.airport.json", "made.apt")
    ok("what was made is good", p.returncode == 0, p.stdout + p.stderr)
    p = bare("airport", "ZZZZ", "--aptdat", data, "-o", "no.apt")
    ok("airport: one that is not in it", p.returncode == 1 and text("gui.terminal.file.data_no_airport", code="ZZZZ") in p.stderr, p.stderr)
    for wrong in (["check"], ["route", "x"], ["airport", "EIDW"], ["--nonsense"], ["--password", "x"], ["--cid", "x"], ["-c"]):
        ok(f"usage: {wrong}", bare(*wrong).returncode == 2)
    p = bare("--help")
    ok("--help", p.returncode == 0 and text("gui.terminal.usage.help") in p.stdout)


# ---- scripts


def scripts():
    p = run("-c", "list")
    ok("without a password: 2, and what to do", p.returncode == 2 and "--password-stdin" in p.stderr, p.stderr)
    p = run("-c", "list", "--password-stdin", text="wrong\n", conf=os.path.join(T, "other"))
    ok("a wrong password: 3", p.returncode == 3, f"{p.returncode} {p.stderr}")
    p = run("--password-stdin", "-", text=S.password + "\nlist\n")
    ok("off: 3, and what to do", p.returncode == 3 and "sweatbox on" in p.stderr, f"{p.returncode} {p.stderr}")
    # a server that takes its time to write the key down (its database is being written to), and a command that does not
    slow, conf = sqlite3.connect(S.db, isolation_level=None, check_same_thread=False), os.path.join(T, "slow")
    slow.execute("BEGIN IMMEDIATE")
    done = threading.Timer(0.7, slow.execute, ["ROLLBACK"])
    done.start()
    p = run("--password-stdin", "-", text=S.password + "\nlist\n", conf=conf)
    done.join()
    slow.close()
    q = run("-c", "list", conf=conf)
    ok("the key is known also after a command that was done first", p.returncode == 3 and q.returncode == 3 and "sweatbox on" in q.stderr,
       f"{p.returncode} {p.stderr} {q.returncode} {q.stderr}")
    p = run("-c", "sweatbox on; sessions")
    ok("the key signs in from now on; it is switched on", p.returncode == 0 and text("server.sweatbox.session.none_running") in p.stdout, p.stdout + p.stderr)
    ok("only answers in the output", p.stderr == "", p.stderr)
    p = run("-c", f"use {FIX}/EIDW.airport.json", "-c", "add i l j @101; rename EIN12; taxi f b4 28l; info")
    ok("a file is sent and used, an aircraft added and told", p.returncode == 0 and "EIN12" in p.stdout and "28L" in p.stdout, p.stdout + p.stderr)

    lesson = os.path.join(T, "lesson one.txt")
    with open(lesson, "w", newline="") as f:
        f.write("\ufeff# A lesson, as Windows writes files\r\n\r\nEIN12, hold\r\n  info\r\nput \"" + FIX + "/EIDW.scenario.json\" as morning\r\nfiles\r\n")
    p = run(lesson)
    ok("a script from a file", p.returncode == 0 and "morning" in p.stdout, p.stdout + p.stderr)
    p = run(text="EIN12, info\n# not this\ntaxi zz\nlist\n")
    ok("a pipe ends at the first refusal, and says where",
       p.returncode == 1 and re.search(rf"^stdin:3: {pattern('gui.terminal.error')}.*ZZ.*\(taxi zz\)$", p.stderr, re.M) is not None and "Taxiing" not in p.stdout.split("Route:")[-1],
       p.stdout + p.stderr)
    p = run("-k", text="EIN12, taxi zz\nEIN99, hold\nlist")
    ok("-k goes on, and the code is 1", p.returncode == 1 and len(re.findall(pattern("gui.terminal.error"), p.stderr)) == 2 and "EIN12" in p.stdout, p.stdout + p.stderr)
    p = run("-c", "wait 0.2; wait 1 for EIN12 airborne")
    ok("wait for what does not come: 1", p.returncode == 1 and text("gui.terminal.wait_none", words="EIN12 airborne") in p.stderr, p.stderr)
    p = run("-c", "wait 5 for EIN12; wait 5 for no EIN99; EIN12, del; wait 5 for no EIN12")
    ok("wait for what is there, and for what goes", p.returncode == 0, p.stdout + p.stderr)
    p = run("-c", "add i l j @104; rename EIN44; add v s p @105; EIN44, wait 0.1; taxi m; info")
    ok("a callsign holds for what follows, also behind the terminal's own words", p.returncode == 0 and re.search(r"^EIN44 \w+: Taxiing", p.stdout, re.M) is not None, p.stdout + p.stderr)
    p = run("-c", "EIN44, say 118.600 " + "x" * 1100)
    ok("what is too long is refused, not cut", p.returncode == 1 and text("gui.sweatbox.line.too_long") in p.stderr, p.stderr[:300])
    ok("all of them go", run("-c", "delall; wait 5 for no EIN44").returncode == 0)
    p = run("-c", "nonsense")
    ok("no such command", p.returncode == 1 and "nonsense" in p.stderr, p.stderr)
    with open(os.path.join(T, "loop.txt"), "w") as f:
        f.write("run loop.txt\n")
    p = run("loop.txt")
    ok("a file that runs itself ends", p.returncode == 1 and text("gui.terminal.too_deep") in p.stderr, p.stderr)

    p = run("-c", "get scenario morning as back.air; get airport EIDW")
    ok("files come back, also in the older format",
       p.returncode == 0 and os.path.getsize(os.path.join(T, "back.air")) > 100 and os.path.exists(os.path.join(T, "EIDW.airport.json")), p.stdout + p.stderr)
    p = run("-c", "get airport EIDW")
    ok("get: takes no file's place by itself", p.returncode == 1 and text("gui.terminal.file.exists", file="EIDW.airport.json") in p.stderr, p.stderr)
    p = run("-c", "get airport NOWHERE")
    ok("get: what is not there", p.returncode == 1 and text("server.sweatbox.file.no_airport", name="NOWHERE") in p.stderr, p.stderr)
    # the list of files here is younger than the answer to what changed it: many times, since it is a race
    p = run("-c", "; ".join(f"save lesson {i}; get saved lesson {i} as s{i}.json; rm saved lesson {i}" for i in range(12)))
    ok("what was just saved can be fetched, and removed", p.returncode == 0 and os.path.getsize(os.path.join(T, "s11.json")) > 50, p.stdout + p.stderr)
    p = run("-c", f"put {FIX}/EIDW.airport.json as fresh; get airport fresh; airport fresh; airport EIDW; rm airport fresh; put {FIX}/EIDW.airport.json as fresh; rm airport fresh")
    ok("and what was just sent", p.returncode == 0 and os.path.exists(os.path.join(T, "fresh.airport.json")), p.stdout + p.stderr)
    # navigation data as other programs have it: read, made one file of, and sent. There is one of it for the whole server
    nav = os.path.join(FIX, "nav")
    here = json.load(open(f"{FIX}/EIDW.airport.json", encoding="utf-8"))
    here["icao"] = "XXDB"
    with open(os.path.join(T, "XXDB.airport.json"), "w", encoding="utf-8") as f:
        json.dump(here, f)
    p = run("-c", "use XXDB.airport.json", "-c", f"use {nav}/xplane; navdata")
    ok("use: X-Plane's folder becomes navigation data for the session",
       p.returncode == 0 and re.search(pattern("gui.terminal.file.navdata_cycle", cycle="2601"), p.stdout + p.stderr) is not None
       and "AIRAC 2601" in p.stdout, p.stdout + p.stderr)
    p = run("-c", "add i l j NOLDA 8000 A320", "-c", "navdata")
    ok("and aircraft can be put at its fixes", p.returncode == 0, p.stdout + p.stderr)
    p = run("-c", f"put {nav}/arinc424.txt as mine; files navdata")
    ok("put: an ARINC 424 file, under another name, in the place of the one before", p.returncode == 0 and "mine" in p.stdout and "AIRAC" not in p.stdout, p.stdout + p.stderr)
    p = run("-c", f"put {nav}/gen.py")
    ok("put: what is none", p.returncode == 1 and p.stderr != "", p.stdout + p.stderr)
    p = run("-c", "delall; airport EIDW", "-c", f"put {nav}/xplane as other")
    ok("put: wherever the session's airport is", p.returncode == 0, p.stdout + p.stderr)
    p = run("-c", "rm navdata other; rm airport XXDB; delall")
    ok("and all of it goes again", p.returncode == 0, p.stdout + p.stderr)
    p = run("-c", "get airport fresh as z.json")
    ok("what was removed is not there", p.returncode == 1 and text("server.sweatbox.file.no_airport", name="fresh") in p.stderr, p.stderr)
    p = run("-c", f"upload {FIX}/EIDW.airport.json as x; send {FIX}/EIDW.airport.json as x; Load {FIX}/EIDW.airport.json as x; download airport x as x.json; airport EIDW; rm airport x")
    said = p.stderr
    ok("other words for put, use and get, and which it is", p.returncode == 0 and text("gui.terminal.words.is_put", word="upload") not in p.stdout and said.count(text("gui.terminal.words.is_put", word="upload")) == 1
       and text("gui.terminal.words.is_put", word="send") not in said and text("gui.terminal.words.is_use", word="load") in said
       and text("gui.terminal.words.is_get", word="download") in said, said)
    ok("the password is in no file of the client's", S.password not in "".join(
        open(os.path.join(d, n), errors="replace").read() for d, _, ns in os.walk(CONF) for n in ns))


def programs():
    p = run("--json", text="watch\nadd v s p @102\nrename EIABC\nwait 5 for EIABC\nEIABC, taxi zz\n")
    ev = []
    for x in p.stdout.splitlines():
        try:
            ev.append(json.loads(x))
        except ValueError:
            ok("--json: every line is JSON", False, x)
    kinds = {e["event"] for e in ev}
    ok("--json: every line is JSON", len(ev) > 5)
    ok("--json: what there is", {"ready", "session", "sessions", "files", "sent", "done", "aircraft", "error"} <= kinds, str(kinds))
    a = [e for e in ev if e["event"] == "aircraft" and e["aircraft"] == "EIABC"]
    ok("--json: an aircraft", bool(a) and a[-1]["rules"] == "V" and abs(a[-1]["lat"] - 53.42) < 0.1 and a[-1]["on_ground"] is True, str(a[-1:]))
    e = [e for e in ev if e["event"] == "error"]
    ok("--json: where a refusal is from", p.returncode == 1 and bool(e) and e[-1]["line"] == 5 and e[-1]["source"] == "stdin" and "ZZ" in e[-1]["text"], str(e))
    ids = {e["id"] for e in ev if e["event"] == "sent"}
    ok("--json: answers have the number of what they answer", {e["id"] for e in ev if e["event"] == "done"} <= ids)
    p = run("-c", "watch; EIABC, del; wait 5 for no EIABC; wait 1.5")
    ok("watch in a pipe: a line for each change", p.returncode == 0 and "EIABC: " in p.stdout and f"EIABC: {text('gui.terminal.gone')}" in p.stdout, p.stdout + p.stderr)
    p = subprocess.Popen(line("-c", "wait 30"), env=ENV, cwd=T, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    time.sleep(1.5)
    p.send_signal(signal.SIGINT)
    t = time.monotonic()
    ok("interrupted: 130, soon", p.wait(10) == 130 and time.monotonic() - t < 3)


# ---- two airports


def shifted(east, code, name):
    """The invented airport of the fixtures, so many degrees farther east, as an apt.dat of its own."""
    rows = open(os.path.join(FIX, "made-up.apt.dat"), encoding="utf-8").read()
    rows = rows[:rows.index("\n1 45 ")].replace("ZZMA", code).replace("Merrow Field", name)
    return re.sub(r"(?<![\d.])8[78]\.\d{6,7}\b", lambda m: f"{float(m.group(0)) + east:.7f}", rows) + "\n\n99\n"


def airports():
    for east, code, name in ((0.0, "ZZMA", "Merrow Field"), (1.0, "ZZWB", "Withy Bank")):
        with open(os.path.join(T, code + ".dat"), "w", encoding="utf-8") as f:
            f.write(shifted(east, code, name))
        p = bare("airport", code, "--aptdat", code + ".dat", "-o", code + ".airport.json")
        ok(f"{code} is made", p.returncode == 0, p.stdout + p.stderr)
    run("-c", "close")  # that of the parts before: who comes back is in it again
    p = run("-c", "open two airports; put ZZMA.airport.json; put ZZWB.airport.json; airport zzma; wind zzma 280/12; airports")
    ok("a session at one airport", p.returncode == 0 and "ZZMA, Merrow Field" in p.stdout and "ZZWB, " not in p.stdout, p.stdout + p.stderr)
    p = run("-c", "add i l j -090 12 6000 a320; rename EIN77; tl 090", "-c", "EIN77, fp a320 60 zzma dct zzwb", "-c", "airports; skip 300")
    ok("an aircraft that flies to another one", p.returncode == 0 and "ZZWB, " not in p.stdout, p.stdout + p.stderr)
    for _ in range(60):
        p = run("-c", "wait 0.5; airports")
        if "ZZWB, " in p.stdout:
            break
    ok("which comes by itself", p.returncode == 0 and re.search(rf"^ZZWB, Withy Bank: [01] aircraft, {pattern('server.sweatbox.airport.by_itself')}$", p.stdout, re.M) is not None, p.stdout + p.stderr)
    p = run("-c", "airport zzwb; wind zzwb 070/8; EIN77, visual zzwb/09; cl; add i l j 27 14 b738; rename EIN78; add i l j zzma/27 14 a319; rename EIN79; list; wind zzma; wind zzwb")
    ok("commands at both, and both winds", p.returncode == 0 and re.search(r"^EIN77 A320, ZZWB: ", p.stdout, re.M) is not None
       and re.search(r"^EIN78 B738, ZZWB: ", p.stdout, re.M) is not None and re.search(r"^EIN79 A319, ZZMA: ", p.stdout, re.M) is not None
       and "280/12" in p.stdout and "070/8" in p.stdout, p.stdout + p.stderr)
    p = run("-c", "EIN79, del; EIN78, del; skip 1200; wait 40 for EIN77 ground; EIN77, info; airports")
    ok("it lands there", p.returncode == 0 and re.search(r"^ZZWB, Withy Bank: 1 aircraft$", p.stdout, re.M) is not None, p.stdout + p.stderr)
    p = run("-c", "save both; close; resume both; airports; EIN77, info; close; rm saved both; rm airport ZZMA; rm airport ZZWB")
    ok("saved with both, and back", p.returncode == 0 and len(re.findall(r"^ZZWB, Withy Bank: 1 aircraft", p.stdout, re.M)) == 1, p.stdout + p.stderr)


# ---- a person


def person():
    p = Person("--password-stdin", conf=os.path.join(T, "new"))
    ok("asked for the password", p.until(text("gui.terminal.password", cid=1)), p.s.text())
    p.type(S.password + "\r")
    ok("signed in", p.until(text("gui.terminal.ready", callsign="SBT1")), p.s.text())
    ok("the password was not shown", S.password.encode() not in p.raw and S.password not in p.s.text())
    ok("a prompt", p.until(lambda: p.s.here() == "EIDW>"), p.s.here())  # where the account was last
    p.do("sessions", "EIDW")
    p.type("\x04")
    ok("Ctrl+D: 0", p.end() == 0)

    p = Person()
    ok("the key signs in", p.until(text("gui.terminal.ready", callsign="SBT1")), p.s.text())
    p.until(lambda: p.s.here().endswith(">"))
    if not p.s.here().startswith("EIDW"):
        p.do("airport EIDW", "21 stands")
        p.until(lambda: p.s.here().startswith("EIDW"))
    p.do("add i l j @103", "Aircraft added")
    ok("the new one is chosen: the prompt says so", p.until(lambda: re.fullmatch(r"EIDW \w+>", p.s.here()) is not None), p.s.here())
    p.do("rename EIN77", "EIN77")
    ok("its new name in the prompt", p.until(lambda: p.s.here() == "EIDW EIN77>"), p.s.here())

    p.type("tax\t")
    ok("Tab: a command", p.until(lambda: p.s.here() == "EIDW EIN77> taxi"), p.s.here())
    p.type("\t")
    ok("Tab: what comes next, and what it does", p.until(" ".join(text("sweatbox.cmd.taxi").split()[:4])), p.s.text())
    p.type(" f b4 28l\r")  # taxispeed begins so too: the blank is typed
    ok("the line stays above its answer", p.until("EIDW EIN77> taxi f b4 28l"), p.s.text())
    p.type("\x1b[A")
    ok("Up: the last line again", p.until(lambda: p.s.here() == "EIDW EIN77> taxi f b4 28l"), p.s.here())
    p.type("\x15ei\t")
    ok("Tab: a callsign", p.until(lambda: "EIN77, " in p.s.here() + " "), p.s.here())
    p.type("hodl\x1b[D\x1b[D\x1b[3~\x1b[Fd\x7f")
    ok("the cursor, Delete, End, Backspace", p.until(lambda: p.s.here().endswith("EIN77, hol")), p.s.here())
    p.type("d\r")
    p.until(lambda: p.s.here() == "EIDW EIN77>")
    p.do("taxi zz", text("gui.terminal.error", message=""))
    ok("the prompt is there again after a refusal", p.until(lambda: p.s.here() == "EIDW EIN77>"), p.s.here())
    p.type("put " + FIX + "/EIDW.sc\t")
    ok("Tab: a file", p.until(lambda: "EIDW.scenario.json" in p.s.here()), p.s.here())
    p.type("\x03")
    ok("Ctrl+C: the line goes, the terminal stays", p.until(lambda: p.s.here() == "EIDW EIN77>"), p.s.here())
    p.type("wait 30\r")
    p.look(0.4)
    p.type("\x03")
    ok("Ctrl+C: what is being done stops", p.until(text("gui.terminal.stopped")), p.s.text())
    p.type("list; list; wai")
    p.look(0.5)
    ok("what is typed stays whole while lines come", p.s.here().endswith("list; list; wai"), p.s.here())
    p.type("\x15")

    long = "say 118.600 " + "abcdefghi " * 12
    p.type(long)
    ok("a line longer than the window stays one line", p.until(lambda: p.s.here().endswith("abcdefghi")) and p.s.here().startswith("EIDW EIN77>") and len(p.s.here()) <= 99, p.s.here())
    p.type("\x01")
    ok("and its beginning can be seen", p.until(lambda: p.s.here().startswith("EIDW EIN77> say 118.600")), p.s.here())
    p.size(60, 20)
    p.s.w, p.s.h = 60, 20
    p.look(0.4)
    p.type("\x05\x15")
    p.size(100, 30)
    p.s = Screen(100, 30)
    p.type("\x0c")
    ok("Ctrl+L", p.until(lambda: p.s.here() == "EIDW EIN77>" and p.s.y == 0), p.s.text())

    p.type("watch\r")
    ok("the live list", p.until(lambda: p.s.alt and text("gui.terminal.list.callsign") in p.s.text() and "EIN77" in p.s.text()), p.s.text())
    first = p.s.text()
    p.look(2.5)
    ok("it stays in place", len(p.s.text().split("\n")) == len(first.split("\n")) and p.s.gone == [], p.s.text())
    ok("it says of what", p.s.text().startswith("EIDW"), p.s.text())
    p.type("l")
    ok("a key is the way back, and begins the next command", p.until(lambda: not p.s.alt and p.s.here() == "EIDW EIN77> l"), p.s.here())
    p.type("\x15")
    p.do("p", "")
    ok("paused: the prompt says so", p.until(lambda: p.s.here() == text("gui.terminal.prompt_paused", place="EIDW") + " EIN77>"), p.s.here())
    p.do("un", "")
    p.do("help", text("gui.terminal.words.title"))
    p.do("help put", text("gui.terminal.words.put"))

    p.type("lis")
    p.until(lambda: p.s.here().endswith("> lis"))
    seen = p.s.text()
    S.stop()
    p.look(3)
    S.start()
    p.look(4)
    ok("a planned restart: not a word of it", p.s.text() == seen, p.s.text())
    p.type("t\r")
    ok("and the line is given", p.until(lambda: re.search(r"^EIN77 \w+(, \w+)?: ", p.s.text(), re.M) is not None, 20), p.s.text())

    p.type("\x0clis")
    S.stop(signal.SIGKILL)
    ok("the connection goes: said once", p.until(text("gui.terminal.connection_retry"), 40), p.s.text())
    ok("what was typed is still there", p.until(lambda: p.s.here().endswith("> lis")), p.s.here())
    S.start()
    ok("it comes back by itself", p.until(text("gui.terminal.ready", callsign="SBT1"), 60), p.s.text())
    p.type("t\r")
    ok("and the line is given", p.until(lambda: re.search(r"^EIN77 \w+(, \w+)?: ", p.s.text(), re.M) is not None, 20), p.s.text())
    ok("nothing odd was written", p.s.odd == [], str(p.s.odd))
    p.do("EIN77, del", "")
    # the session's first airport, after the server began anew: XXDB, or EIDW if nobody else was still there when that was loaded
    ok("deleted: none is chosen", p.until(lambda: p.s.here() in [z + ">" for c in ("XXDB", "EIDW") for z in (c, text("gui.terminal.prompt_paused", place=c))]), p.s.here())
    p.type("quit\r")
    ok("quit: 0", p.end() == 0)

    p = Person(env=dict(ENV, TERM="dumb"))
    ok("a terminal that can nothing", p.until(text("gui.terminal.ready", callsign="SBT1")), p.s.text())
    p.type("list\n")
    ok("answers there too, without a sequence", p.until(text("server.sweatbox.aircraft.none"), 10), p.s.text())
    ok("no escape sequence", b"\x1b" not in p.raw, repr(p.raw[-200:]))
    p.type("quit\n")
    ok("quit there: 0", p.end() == 0)


def gone():
    S.stop()
    S.logins = "1"
    S.start()
    new = os.path.join(T, "guess")  # no device key there yet: only passwords count, and only wrong ones
    for _ in range(4):  # an account's first one from an address is not the address's: it is refused at the third
        p = run("-c", "sessions", "--password-stdin", text="wrong\n", conf=new)
        if p.returncode != 3:
            break
    ok("too many wrong passwords: 4, later it goes", p.returncode == 4 and text("server.v2.login.too_many_attempts") in p.stderr, f"{p.returncode} {p.stderr}")
    S.stop()
    p = NOBODY
    err = p.communicate(timeout=40)[1]
    ok("no server: 4", p.returncode == 4 and re.search(f"{pattern('gui.terminal.no_answer')}|{pattern('gui.terminal.no_answer_because')}", err) is not None, f"{p.returncode} {err}")


t0 = time.monotonic()
# it takes its time to give up: beside all the others
NOBODY = subprocess.Popen(line("-c", "list", "--password-env", "SBX_PW", conf=os.path.join(T, "nobody"),
                               link=re.sub(r":\d+#", f":{port(socket.SOCK_DGRAM)}#", S.link)), env=ENV, cwd=T,
                          stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
try:
    for f in (files, scripts, programs, person, airports, gone):
        t1 = time.monotonic()
        f()
        if VERBOSE:
            print(f"---- {f.__name__}: {time.monotonic() - t1:.1f} s")
finally:
    if S.p.poll() is None:
        S.stop(signal.SIGKILL)
    subprocess.run(["rm", "-rf", T])
print(f"sweatbox terminal: {checks} checks, {failures} failures, {time.monotonic() - t0:.0f} s")
sys.exit(1 if failures else 0)
