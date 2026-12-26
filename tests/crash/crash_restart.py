#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Crash-restart test.

Starts openfsd, creates accounts through the API from two threads, kills the
server with SIGKILL in the middle of those writes, restarts it, and checks:

  * the database opens (the server comes back) and passes PRAGMA integrity_check;
  * every account the API acknowledged (201) before the kill is there;
  * /readyz answers 200 again, and how long that took (target: < 5 s).

Repeats for a few rounds on the same database. Standard library only.

usage: python3 tests/crash/crash_restart.py ./openfsd [rounds]
"""
import json, os, re, shutil, signal, socket, sqlite3, subprocess, sys, tempfile, threading, time
import urllib.error, urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../locale"))
import texts

TARGET_S = 5.0
PASSWORD = texts.pattern("server.log.created_administrator", password="@").replace("@", r"(\S+)")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def free_udp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Server:
    def __init__(self, binary, tmp):
        self.binary, self.tmp = binary, tmp
        self.db = os.path.join(tmp, "crash.db")
        self.fsd, self.http = free_port(), free_port()
        self.v2 = free_udp_port()  # not the default: another server may run here
        self.base = f"http://127.0.0.1:{self.http}"
        self.proc = None
        self.log = os.path.join(tmp, "log")

    def start(self):
        logf = open(self.log, "a")
        self.started = time.monotonic()
        self.proc = subprocess.Popen([self.binary, "--db", self.db, "--fsd", f"127.0.0.1:{self.fsd}",
                                      "--http", f"127.0.0.1:{self.http}",
                                      "--v2-listen", f"127.0.0.1:{self.v2}", "--workers", "4"],
                                     stdout=logf, stderr=logf)
        logf.close()

    def wait_ready(self, timeout=30.0):
        """Seconds from process start to /readyz 200 and to the FSD port accepting."""
        ready = fsd = None
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and (ready is None or fsd is None):
            if self.proc.poll() is not None:
                raise RuntimeError(f"server exited with {self.proc.returncode}; see {self.log}")
            if ready is None:
                try:
                    with urllib.request.urlopen(self.base + "/readyz", timeout=1) as r:
                        if r.status == 200 and json.load(r)["ready"]:
                            ready = time.monotonic() - self.started
                except (urllib.error.URLError, ConnectionError, socket.timeout):
                    pass
            if fsd is None:
                try:
                    with socket.create_connection(("127.0.0.1", self.fsd), timeout=1):
                        fsd = time.monotonic() - self.started
                except OSError:
                    pass
            time.sleep(0.005)
        if ready is None or fsd is None:
            raise RuntimeError("server did not become ready")
        return ready, fsd

    def call(self, method, path, body=None, token=None, timeout=10):
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = "Bearer " + token
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(self.base + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.status, json.load(r)
        except urllib.error.HTTPError as e:
            return e.code, json.load(e)


def writer(srv, token, tag, acked, stop):
    i = 0
    while not stop.is_set():
        i += 1
        try:
            s, b = srv.call("POST", "/api/v1/user/create",
                            {"password": "password123", "first_name": f"{tag}-{i}", "network_rating": 1}, token)
        except Exception:
            return  # the server is gone
        if s == 201:
            acked.append((b["data"]["cid"], f"{tag}-{i}"))


def main():
    binary = os.path.abspath(sys.argv[1])
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 3
    tmp = tempfile.mkdtemp(prefix="openfsd-crash-")
    srv = Server(binary, tmp)
    failures = 0
    acked_all = []
    try:
        srv.start()
        ready, fsd = srv.wait_ready()
        print(f"first start: ready in {ready * 1000:.0f} ms (FSD accepting in {fsd * 1000:.0f} ms)")
        with open(srv.log) as f:
            pw = re.search(PASSWORD, f.read()).group(1)
        s, b = srv.call("POST", "/api/v1/auth/login", {"cid": 1, "password": pw})
        token = b["data"]["access_token"]

        for rnd in range(1, rounds + 1):
            acked, stop = [], threading.Event()
            threads = [threading.Thread(target=writer, args=(srv, token, f"r{rnd}w{k}", acked, stop))
                       for k in range(2)]
            for t in threads:
                t.start()
            deadline = time.monotonic() + 10
            while len(acked) < 10 and time.monotonic() < deadline:
                time.sleep(0.01)
            time.sleep(0.05)  # mid-write: the writers keep going until the kill
            os.kill(srv.proc.pid, signal.SIGKILL)
            srv.proc.wait()
            stop.set()
            for t in threads:
                t.join()
            wal = os.path.exists(srv.db + "-wal")
            acked_all.extend(acked)

            srv.start()
            ready, fsd = srv.wait_ready()
            missing = []
            for cid, name in acked_all:
                s, b = srv.call("POST", "/api/v1/user/load", {"cid": cid}, token)
                if s != 200 or b["data"]["first_name"] != name:
                    missing.append(cid)
            ok = not missing and ready < TARGET_S
            failures += 0 if ok else 1
            print(f"round {rnd}: killed after {len(acked)} acknowledged writes (wal present: {wal}); "
                  f"restart ready in {ready * 1000:.0f} ms, FSD accepting in {fsd * 1000:.0f} ms; "
                  f"{len(acked_all)} acknowledged accounts checked, {len(missing)} missing"
                  + ("" if ok else "  <-- FAIL"))

        srv.proc.send_signal(signal.SIGTERM)
        rc = srv.proc.wait(timeout=15)
        if rc != 0:
            print("FAIL: exit code", rc, "after SIGTERM")
            failures += 1
        con = sqlite3.connect(srv.db)
        check = con.execute("PRAGMA integrity_check").fetchone()[0]
        users = con.execute("SELECT count(*) FROM users").fetchone()[0]
        con.close()
        print(f"integrity_check: {check}; {users} accounts on disk")
        if check != "ok" or users < len(acked_all) + 1:
            failures += 1
    finally:
        if srv.proc and srv.proc.poll() is None:
            srv.proc.kill()
            srv.proc.wait()
        if failures:
            print("log kept in", srv.log)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    print("crash-restart:", "FAILED" if failures else "ok", f"({failures} failures)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
