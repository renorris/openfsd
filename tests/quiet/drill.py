#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""A server that is started again, or moves, while people are online: nobody is to notice (docs/v2-server.md, "Restarts").

usage: python3 tests/quiet/drill.py ./openfsd build/adapter-probe     (make quiet-check)

Real programs on loopback. Two pilots who fly side by side and a controller are online on the adapter library, and one
of them asks all the time where the other one is. Side by side, each with servers of its own:

  * restart: SIGTERM, a second and a half without a server, and the same one again.
  * twice: the same two times, one soon after the other.
  * move: another server takes over (--take-over), at another address, and the first one ends.
  * stop: SIGUSR1 and SIGTERM, which is what `openfsdctl stop` sends: there people have to be told.

But for the last: no event but messages comes out of the library (nobody disconnects, reconnects, leaves or appears), what
was written while no server was there arrives, once and in order, and the other aircraft flies on without a jump.
Standard library only.
"""
import json, math, os, queue, re, shutil, signal, socket, subprocess, sys, tempfile, threading, time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../locale"))
import texts

PASSWORD = texts.pattern("server.log.created_administrator", password="@").replace("@", r"(\S+)")
JOIN = texts.pattern("server.log.join_link", link="@").replace("@", r"(\S+)")
KT = 0.514444
SPEED_KT = 240
EVERY_S = 0.05  # so often it is looked where the other one is
JUMP_M = 60.0   # most that a step may differ from what they fly in that time; nobody sees less on a map
taken, lock = set(), threading.Lock()
failures = 0


def ok(part, what, good, more=""):
    global failures
    with lock:
        failures += not good
        print(("ok   " if good else "FAIL ") + f"{part}: {what}" + (f" ({more})" if more else ""), flush=True)
    return good


def port(kind):
    with lock:
        while True:
            with socket.socket(socket.AF_INET, kind) as s:
                s.bind(("127.0.0.1", 0))
                p = s.getsockname()[1]
            if p not in taken:
                taken.add(p)
                return p


class Server:
    def __init__(self, exe, tmp, name, *more):
        self.exe, self.dir, self.more = exe, os.path.join(tmp, name), list(more)
        os.mkdir(self.dir)
        self.http, self.v2, self.log = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM), os.path.join(self.dir, "log")
        self.p = None

    def start(self):
        with open(self.log, "a") as f:
            self.p = subprocess.Popen([self.exe, "--db", os.path.join(self.dir, "t.db"), "--fsd-legacy", "off", "--http",
                                       f"127.0.0.1:{self.http}", "--v2-listen", f"127.0.0.1:{self.v2}", "--v2-public-host",
                                       "127.0.0.1", *self.more], cwd=self.dir, stdout=f, stderr=f)

    def wait_ready(self):
        end = time.monotonic() + 20
        while time.monotonic() < end:
            try:
                if self.call("GET", "/readyz")["ready"]:
                    return
            except (OSError, ValueError):
                pass
            time.sleep(0.02)
        raise RuntimeError("the server is not ready: " + self.said()[-1500:])

    def said(self, what=None):
        with open(self.log, errors="replace") as f:
            s = f.read()
        return re.search(what, s).group(1) if what else s

    def call(self, method, path, body=None, token=None):
        h = {"Content-Type": "application/json"}
        if token:
            h["Authorization"] = "Bearer " + token
        req = urllib.request.Request(f"http://127.0.0.1:{self.http}{path}", method=method, headers=h,
                                     data=json.dumps(body).encode() if body is not None else None)
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.load(r)

    def end(self, *signals):
        t = time.monotonic()
        for s in signals or (signal.SIGTERM,):
            self.p.send_signal(s)
        code = self.p.wait(20)
        return code, time.monotonic() - t


class Client:
    def __init__(self, probe, join, tmp, name):
        self.name, self.log, self.said, self.lock = name, open(os.path.join(tmp, name + ".log"), "w"), [], threading.Lock()
        self.p = subprocess.Popen([probe, "--join", join, "--state", os.path.join(tmp, name), "--p2p", "off", "--hz", "30",
                                   "--position-ms", "1000"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log,
                                  text=True, bufsize=1)
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        for line in self.p.stdout:
            try:
                e = json.loads(line)
            except ValueError:
                continue
            e["at"] = time.monotonic()
            with self.lock:
                self.said.append(e)

    def do(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()

    def seen(self, since=0.0, ev=None):
        with self.lock:
            return [e for e in self.said if e["at"] >= since and (ev is None or e.get("ev") == ev)]

    def wait(self, ev, seconds=15, **more):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if any(all(e.get(k) == v for k, v in more.items()) for e in self.seen(0.0, ev)):
                return True
            time.sleep(0.02)
        return False

    def quit(self):
        try:
            self.do("quit")
            self.p.wait(10)
        except (OSError, subprocess.TimeoutExpired):
            self.p.kill()
            self.p.wait()
        self.log.close()


def metres(a, b):
    k = math.cos(math.radians(a["lat"]))
    return math.hypot((b["lat"] - a["lat"]) * 111320.0, (b["lon"] - a["lon"]) * 111320.0 * k)


def flies_on(part, c, since):
    """The other aircraft as this client draws it: the longest and the shortest step against its speed."""
    p = [e for e in c.seen(since, "pose") if "lat" in e]
    worst, stood = 0.0, 0.0
    for a, b in zip(p, p[1:]):
        dt = b["at"] - a["at"]
        d = metres(a, b)
        worst = max(worst, abs(d - SPEED_KT * KT * dt))
        if d < 0.3 * SPEED_KT * KT * dt:
            stood += dt
    ok(part, "the other aircraft flies on without a jump", len(p) > 60 and worst < JUMP_M and stood < 0.5,
       f"{len(p)} looks, {worst:.0f} m off at worst, stood {stood:.1f} s")


def run(exe, probe, part):
    tmp = tempfile.mkdtemp(prefix="openfsd-quiet-")
    a = Server(exe, tmp, "a", "--handoff", "on")
    b = None
    people, stop = [], threading.Event()
    before = failures
    try:
        a.start()
        a.wait_ready()
        token = a.call("POST", "/api/v1/auth/login", {"cid": 1, "password": a.said(PASSWORD)})["data"]["access_token"]
        cid = [a.call("POST", "/api/v1/user/create", {"password": "password123", "first_name": "Q", "network_rating": 5},
                      token)["data"]["cid"] for _ in range(3)]
        join = a.said(JOIN)
        ein, baw, twr = people = [Client(probe, join, tmp, n) for n in ("EIN1", "BAW1", "EIDW_TWR")]
        ein.do(f"connect pilot EIN1 {cid[0]} password123 One")
        ein.do(f"pos 53.40 -6.80 5000 90 {SPEED_KT}")
        baw.do(f"connect pilot BAW1 {cid[1]} password123 Two")
        baw.do(f"pos 53.42 -6.80 5000 90 {SPEED_KT}")
        twr.do(f"connect atc:4 EIDW_TWR {cid[2]} password123 Three")
        twr.do("controller 4 50 118600 53.42 -6.27")
        ready = all(c.wait("online") for c in people) and ein.wait("appear", callsign="BAW1") and \
            ein.wait("appear", callsign="EIDW_TWR") and twr.wait("appear", callsign="EIN1") and baw.wait("appear", callsign="EIN1")
        if not ok(part, "everybody is online and sees each other", ready):
            return
        for c, k in ((ein, "118600"), (baw, "118600")):
            c.do(f"text @{k} radio check from {c.name}")
        time.sleep(4.0)

        def look():
            while not stop.is_set():
                ein.do("pose BAW1")
                time.sleep(EVERY_S)

        looker = threading.Thread(target=look)
        looker.start()
        time.sleep(1.0)
        since = time.monotonic()
        want = []
        if part == "move":
            shutil.copy(os.path.join(a.dir, "openfsd-v2.key"), os.path.join(tmp))
            b = Server(exe, tmp, "b", "--handoff", "on", "--take-over", f"127.0.0.1:{a.v2}")
            b.more += ["--take-over-as", f"127.0.0.1:{b.v2}"]
            shutil.copy(os.path.join(tmp, "openfsd-v2.key"), b.dir)
            b.start()
            t = time.monotonic()
            while time.monotonic() - t < 3.0:  # somebody talks all the time
                want.append(f"word {len(want)}")
                ein.do(f"text BAW1 {want[-1]}")
                time.sleep(0.15)
            b.wait_ready()
            time.sleep(4.0)
            code, took = a.end()
            ok(part, "the first server ends", code == 0, f"exit status {code} after {took:.1f} s")
            server = b
        else:
            for _ in range(2 if part == "twice" else 1):
                code, took = a.end(*((signal.SIGUSR1, signal.SIGTERM) if part == "stop" else ()))
                ok(part, "the server ends", code == 0 and took < 4.0, f"exit status {code} after {took:.1f} s")
                for _ in range(3):
                    want.append(f"word {len(want)}")
                    ein.do(f"text BAW1 {want[-1]}")
                if part == "stop":
                    ok(part, "people are told", all(c.wait("reconnecting", 5) for c in people))
                    return
                time.sleep(1.5)
                a.start()
                a.wait_ready()
                time.sleep(2.0 if part == "twice" else 0.5)
                want.append(f"word {len(want)}")
                ein.do(f"text BAW1 {want[-1]}")
            server = a
        time.sleep(7.0)
        for c in people:
            told = [e for e in c.seen(since) if e.get("ev") not in ("pose", "position", "message", "status")]
            told += [e for e in c.seen(since, "message") if not e.get("text", "").startswith("word ")]
            ok(part, f"{c.name} is told nothing", not told, json.dumps(told[:4]) if told else "")
        got = [e["text"] for e in baw.seen(since, "message") if e.get("text", "").startswith("word ")]
        ok(part, "every text arrives, once and in order", got == want, f"{len(got)} of {len(want)}" + ("" if got == want else f": {got}"))
        flies_on(part, ein, since)
        ok(part, "the sessions waited for their clients", re.search(texts.pattern("server.v2.log.held", n="3", seconds="20"),
                                                                    server.said()) is not None)
        baw.do("text EIN1 all well")  # and it goes on as before
        ok(part, "and they can write to each other as before", ein.wait("message", text="all well"))
    except Exception as e:
        ok(part, "the drill itself", False, repr(e))
    finally:
        stop.set()
        time.sleep(2 * EVERY_S)
        for c in people:
            c.quit()
        for s in (a, b):
            if s is not None and s.p is not None and s.p.poll() is None:
                s.p.kill()
                s.p.wait()
        if failures == before:
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"     {part}: the logs are in {tmp}", flush=True)


def main():
    exe, probe = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    parts = sys.argv[3:] or ["restart", "twice", "move", "stop"]
    t = [threading.Thread(target=run, args=(exe, probe, p)) for p in parts]
    for x in t:
        x.start()
    for x in t:
        x.join()
    print("quiet drill:", "FAILED" if failures else "ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
