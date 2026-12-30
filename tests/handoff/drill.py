#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Handoff drill: one server moves to another place while people write to it, and either of the two may be killed
at any moment (docs/handoff.md).

Each round starts server A, writes accounts through the API without a pause, starts server B with --take-over, and
then, by the round's kind,
  plain  does nothing more;
  new    kills B (SIGKILL) at a random moment, and starts it again;
  old    kills A, and starts it again;
  both   kills both;
  back   has A take over from B again, and then kills B, which starts with the options it had: --take-over A.
In the end B (after "back": A) has to be the server and the other may only send clients on. The round fails if
  * an account that either of them confirmed (201) is not in that server's database, or that is damaged;
  * A ever said it was ready after B had (after "back": both were ready at once);
  * the server is not ready 30 s after the last kill.
For a plain round it also says for how long nothing could be written. Rounds run side by side. Standard library only.

usage: python3 tests/handoff/drill.py ./openfsd [rounds of each kind] [seed]
"""
import concurrent.futures, json, os, random, re, shutil, signal, socket, sqlite3, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../locale"))
import texts

PASSWORD = texts.pattern("server.log.created_administrator", password="@").replace("@", r"(\S+)")
SIDE_BY_SIDE = 4
KILL_WITHIN = 0.9  # s; "new server ready after" below says how long the whole thing takes
FILLER_MB = 8  # so that the copy takes a while, and a kill can come in the middle of it
taken, taken_lock = set(), threading.Lock()


def free_port(kind):
    with taken_lock:
        while True:
            with socket.socket(socket.AF_INET, kind) as s:
                s.bind(("127.0.0.1", 0))
                p = s.getsockname()[1]
            if p not in taken:
                taken.add(p)
                return p


class Server:
    def __init__(self, binary, tmp, name):
        self.dir = os.path.join(tmp, name)
        os.mkdir(self.dir)
        self.name, self.binary, self.proc, self.starts = name, binary, None, 0
        self.db, self.log = os.path.join(self.dir, "openfsd.db"), os.path.join(self.dir, "log")
        self.http, self.v2 = free_port(socket.SOCK_STREAM), free_port(socket.SOCK_DGRAM)
        self.more = ["--handoff", "on"]
        self.lock = threading.Lock()

    def start(self):
        with open(self.log, "a") as f:
            self.starts += 1
            self.proc = subprocess.Popen([self.binary, "--db", self.db, "--fsd-legacy", "off", "--http", f"127.0.0.1:{self.http}",
                                          "--v2-listen", f"127.0.0.1:{self.v2}", "--workers", "2", *self.more],
                                         cwd=self.dir, stdout=f, stderr=f)

    def kill(self):
        with self.lock:
            self.proc.kill()
            self.proc.wait()

    def keep_alive(self):
        """What systemd does: a server that ended is started again."""
        with self.lock:
            if self.proc is not None and self.proc.poll() is not None:
                self.start()

    def call(self, method, path, body=None, token=None, timeout=15):
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = "Bearer " + token
        req = urllib.request.Request(f"http://127.0.0.1:{self.http}{path}", method=method, headers=headers,
                                     data=json.dumps(body).encode() if body is not None else None)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.status, json.load(r)
        except urllib.error.HTTPError as e:
            return e.code, None

    def ready(self):
        try:
            s, b = self.call("GET", "/readyz", timeout=2)
            return s == 200 and b["ready"]
        except (OSError, ValueError):
            return False


def run(binary, kind, seed):
    rnd = random.Random(seed)
    tmp = tempfile.mkdtemp(prefix="openfsd-handoff-")
    a, b = Server(binary, tmp, "a"), Server(binary, tmp, "b")
    acked, stop, wrong = [], threading.Event(), []
    ready_since, began = {}, 0  # b: when it was first seen ready
    a_ready_last = [0.0]
    server, other = b, a  # in the end
    threads = []

    def write(tag):
        at, i = a, 0
        while not stop.is_set():
            i += 1
            name = f"{tag}-{i}"
            try:
                s, r = at.call("POST", "/api/v1/user/create",
                               {"password": "password123", "first_name": name, "network_rating": 1}, token)
            except (OSError, ValueError):
                s, r = 0, None
            if s == 201:
                acked.append((r["data"]["cid"], name, at.name, time.monotonic()))
            else:
                at = b if at is a else a
                time.sleep(0.002)

    def watch():
        while not stop.is_set():
            asked = time.monotonic()
            if kind == "back":
                if a.ready() and b.ready() and a.ready():
                    wrong.append("both were ready")
                    return
            elif a.ready():
                a_ready_last[0] = asked
                if "b" in ready_since and asked > ready_since["b"]:
                    wrong.append("both were ready")
                    return
            if "b" not in ready_since and b.proc is not None and b.ready():
                ready_since["b"] = time.monotonic()
            time.sleep(0.003)

    def supervise():
        while not stop.is_set():
            a.keep_alive()
            b.keep_alive()
            time.sleep(0.2)

    kills = []
    try:
        for again in (False, True):
            a.start()
            limit = time.monotonic() + 20
            while not a.ready():
                if time.monotonic() > limit:
                    raise RuntimeError("the first server did not start")
                time.sleep(0.02)
            if not again:
                a.proc.send_signal(signal.SIGTERM)
                a.proc.wait(timeout=15)
                con = sqlite3.connect(a.db)
                con.execute("CREATE TABLE drill_filler (b BLOB)")
                con.executemany("INSERT INTO drill_filler VALUES (?)", ((os.urandom(1 << 20),) for _ in range(FILLER_MB)))
                con.commit()
                con.close()
        with open(a.log) as f:
            pw = re.search(PASSWORD, f.read()).group(1)
        token = a.call("POST", "/api/v1/auth/login", {"cid": 1, "password": pw})[1]["data"]["access_token"]
        shutil.copy(os.path.join(a.dir, "openfsd-v2.key"), b.dir)
        b.more += ["--take-over", f"127.0.0.1:{a.v2}", "--take-over-as", f"127.0.0.1:{b.v2}"]
        threads = [threading.Thread(target=write, args=(f"w{k}",)) for k in range(3)] + [threading.Thread(target=watch)]
        for t in threads:
            t.start()
        time.sleep(0.3)
        began = time.monotonic()
        b.start()
        sup = threading.Thread(target=supervise)
        sup.start()
        threads.append(sup)
        for who in {"plain": [], "new": [b], "old": [a], "both": [a, b], "back": []}[kind]:
            wait = rnd.uniform(0.0, KILL_WITHIN)
            time.sleep(wait)
            who.kill()
            kills.append(f"{who.name} after {wait * 1000:.0f} ms")
        def wait_ready(s):
            limit = time.monotonic() + 30
            while not s.ready() and time.monotonic() < limit:
                time.sleep(0.02)
            if not s.ready():
                wrong.append(f"{s.name} is not ready")

        wait_ready(b)
        time.sleep(0.5)  # a few more writes, on the new one
        if kind == "back":
            a.more += ["--take-over", f"127.0.0.1:{b.v2}", "--take-over-as", f"127.0.0.1:{a.v2}"]
            a.kill()
            wait_ready(a)
            time.sleep(rnd.uniform(0.0, 4.0))  # B leaves, or only sends clients on by now
            b.kill()
            time.sleep(2.0)
            wait_ready(a)
            server, other = a, b
        if not wrong and other.ready():
            wrong.append(f"{other.name} is still ready")
    except Exception as e:  # the round counts as failed, the others go on
        wrong.append(repr(e))
    finally:
        stop.set()
        for t in threads:
            t.join()
        for s in (a, b):
            if s.proc is not None and s.proc.poll() is None:
                s.proc.send_signal(signal.SIGTERM)
        for s in (a, b):
            try:
                rc = s.proc.wait(timeout=15) if s.proc is not None else 0
            except subprocess.TimeoutExpired:
                s.proc.kill()
                rc = s.proc.wait()
            if rc != 0:
                wrong.append(f"{s.name} ended with {rc}")
    if os.path.exists(server.db):
        con = sqlite3.connect(server.db)
        have = dict(con.execute("SELECT cid, first_name FROM users"))
        if con.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
            wrong.append("the database is damaged")
        con.close()
        lost = [x for x in acked if have.get(x[0]) != x[1]]
        if lost:
            wrong.append(f"{len(lost)} confirmed accounts are lost, the first: {lost[0]}")
    times = sorted(x[3] for x in acked)
    gap = max((y - x for x, y in zip(times, times[1:])), default=0) * 1000
    on_b = sum(1 for x in acked if x[2] == "b")
    if not wrong and on_b == 0:
        wrong.append("nothing was written on the new server")
    line = (f"{kind:5} seed {seed}: {len(acked) - on_b} + {on_b} accounts, no write for {gap:.0f} ms, "
            f"new server ready after {(ready_since.get('b', 0) - began) * 1000:.0f} ms"
            + (f"; killed {', '.join(kills)}" if kills else ""))
    if wrong:
        line += f"  <-- FAIL: {'; '.join(wrong)} (kept: {tmp})"
    else:
        shutil.rmtree(tmp, ignore_errors=True)
    return line, not wrong, kind, gap


def main():
    binary = os.path.abspath(sys.argv[1])
    each = int(sys.argv[2]) if len(sys.argv) > 2 else 6
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else int(time.time())
    rounds = [(k, seed + 5 * i + j) for i in range(each) for j, k in enumerate(("plain", "new", "old", "both", "back"))]
    bad, gaps = 0, []
    with concurrent.futures.ThreadPoolExecutor(SIDE_BY_SIDE) as pool:
        for line, ok, kind, gap in pool.map(lambda r: run(binary, *r), rounds):
            print(line, flush=True)
            bad += not ok
            if kind == "plain":
                gaps.append(gap)
    print(f"plain rounds: no write for {min(gaps):.0f} to {max(gaps):.0f} ms")
    print("handoff drill:", "FAILED" if bad else "ok", f"({bad} of {len(rounds)} rounds failed)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
