#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The sweatbox end to end, over loopback with the real programs (docs/sweatbox.md).

usage: python3 tests/sweatbox/e2e.py ./openfsd build/adapter-probe     (make sweatbox-check)

An administrator switches it on by text. An instructor on the adapter library sends an airport and a scenario,
lets the aircraft taxi and saves. A student on a plaintext client sees them move and may not steer them. Another
instructor has nothing but the chat of a plaintext client: each line is answered. The server stops in the middle
and starts again: the session is still there, paused. Then the times: 1 MB sent, 200 aircraft, and 3200 slow
commands at once, while the server has to go on answering others.
"""
import json, os, queue, re, signal, socket, subprocess, sys, tempfile, threading, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FIX = os.path.join(ROOT, "tests/fixtures/sweatbox")
sys.path.insert(0, os.path.join(ROOT, "tests/locale"))
from texts import pattern, text
failures = 0


def ok(what, good, more=""):
    global failures
    if not good:
        failures += 1
    print(("ok   " if good else "FAIL ") + what + (f": {more}" if more and not good else ""), flush=True)
    return good


def port(kind):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


FSD, HTTP, V2 = port(socket.SOCK_STREAM), port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM)
BASE = f"http://127.0.0.1:{HTTP}"


def call(method, path, body=None, token=None):
    r = urllib.request.Request(BASE + path, data=json.dumps(body).encode() if body is not None else None, method=method,
                               headers={"Content-Type": "application/json"})
    if token:
        r.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(r, timeout=10) as a:
        return json.load(a)


def metrics():
    with urllib.request.urlopen(BASE + "/metrics", timeout=10) as a:
        return {k: float(v) for k, v in re.findall(r"^(openfsd_sweatbox\S+) (\S+)$", a.read().decode(), re.M)}


def until(what, f, seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            r = f()
        except OSError:
            r = None
        if r:
            return r
        time.sleep(0.05)
    ok(what, False, f"not after {seconds} s")
    return None


class Server:
    def __init__(self, exe, tmp, *more):
        self.log = os.path.join(tmp, "log")
        self.f = open(self.log, "a")
        self.at = os.path.getsize(self.log)
        self.p = subprocess.Popen([exe, "--db", os.path.join(tmp, "t.db"), "--fsd", f"127.0.0.1:{FSD}", "--http",
                                   f"127.0.0.1:{HTTP}", "--v2-listen", f"127.0.0.1:{V2}", "--v2-public-host",
                                   "127.0.0.1", "--shutdown-grace-ms", "1500", *more], stdout=self.f, stderr=self.f)
        until("the server is ready", lambda: call("GET", "/readyz")["ready"])

    def text(self):
        with open(self.log) as f:
            f.seek(self.at)
            return f.read()

    def stop(self):
        self.p.send_signal(signal.SIGTERM)
        try:
            return self.p.wait(20)
        finally:
            self.f.close()


class Fsd:
    """A controller on a plaintext client."""

    def __init__(self, cs, cid, pw, rating, khz):
        self.cs, self.lines = cs, []
        self.s = socket.create_connection(("127.0.0.1", FSD), timeout=10)
        self.send(f"$ID{cs}:SERVER:de1e:Test:1:0:{cid}:1", f"#AA{cs}:SERVER:Test:{cid}:{pw}:{rating}:100",
                  f"%{cs}:{khz}:3:100:{rating}:53.42640:-6.24990:0")
        threading.Thread(target=self.read, daemon=True).start()

    def send(self, *lines):
        self.s.sendall("".join(x + "\r\n" for x in lines).encode())

    def read(self):
        try:
            for x in self.s.makefile("rb"):
                self.lines.append(x.decode(errors="replace").strip())
        except OSError:
            pass

    def heard(self, what, seconds=10):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            for x in list(self.lines):
                if what in x:
                    return x
            time.sleep(0.02)
        return None

    def tell(self, to, text, answer, seconds=10):
        self.lines.clear()
        self.send(f"#TM{self.cs}:{to}:{text}")
        return self.heard(answer, seconds)

    def chat(self, to, text, wait=0.5):
        """What comes back to a line of the sweatbox's: "EIN123: Taxiing ..." """
        self.lines.clear()
        self.send(f"#TM{self.cs}:{to}:{text}")
        time.sleep(wait)
        mine = f":{to if to[0] == '@' else self.cs}:"
        return [x[3:].split(":", 1)[0] + ": " + x.split(":", 2)[2] for x in list(self.lines)
                if x.startswith("#TM") and mine in x]


class Probe:
    """An instructor or a student on the adapter library."""

    def __init__(self, exe, link, tmp, cs, cid, pw, rating):
        self.p = subprocess.Popen([exe, "--join", link, "--state", os.path.join(tmp, cs)], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, text=True, bufsize=1)
        self.q = queue.Queue()
        threading.Thread(target=self.read, daemon=True).start()
        self.say("sbx enable 1", "controller 3 100 121900 53.4264 -6.2499",
                 f"connect atc:{rating} {cs} {cid} {pw} Test Person")

    def say(self, *lines):
        self.p.stdin.write("".join(x + "\n" for x in lines))
        self.p.stdin.flush()

    def read(self):
        for x in self.p.stdout:
            try:
                self.q.put(json.loads(x))
            except ValueError:
                pass
        self.q.put(None)

    def until(self, ev, seconds=15, **want):
        """The next event of this kind, and the lines before it."""
        end, lines = time.monotonic() + seconds, []
        while time.monotonic() < end:
            try:
                e = self.q.get(timeout=0.2)
            except queue.Empty:
                continue
            if e is None:
                break
            if e.get("ev") == "sweatbox-line":
                lines.append(e["text"])
            if e.get("ev") == ev and all(e.get(k) == v for k, v in want.items()):
                return e, lines
        return None, lines

    def do(self, line, seconds=15):
        """A command: whether it was done, and what was said."""
        self.say(("sbx " if line.startswith(("upload ", "download ")) else "sbx do ") + line, f"sbx end {seconds}")
        e, lines = self.until("sweatbox-done", seconds + 5)
        return e is not None and e.get("state") == "done", " | ".join(lines)

    def list(self, what, ev):
        self.say("sbx " + what, "sbx status")
        out, end = [], time.monotonic() + 5
        while time.monotonic() < end:
            try:
                e = self.q.get(timeout=0.2)
            except queue.Empty:
                continue
            if e is None or e.get("ev") == "sweatbox-status":
                break
            if e.get("ev") == ev:
                out.append(e)
        return out

    def quit(self):
        try:
            self.say("quit")
            self.p.wait(10)
        except (OSError, subprocess.TimeoutExpired):
            self.p.kill()


def big_airport(path):
    """The fixture with notes up to just under 1 MB."""
    with open(os.path.join(FIX, "EIDW.airport.json"), encoding="utf-8") as f:
        a = f.read()
    note = "      \"" + "Note " + "123456789 " * 7 + "1234\",\n"
    n = (1048576 - len(a) - 200) // len(note)
    a = a.replace('  "elevation"', '  "notes": [\n' + note * n + '      "end"\n  ],\n  "elevation"', 1)
    with open(path, "w", encoding="utf-8") as f:
        f.write(a)
    return len(a)


def many_aircraft(path, n):
    """On the finals of all runways, one behind the other."""
    rw = ["28L", "28R", "10L", "10R", "16", "34"]
    ac = [{"callsign": f"TST{i}", "type": "A320", "at": {"final": rw[i % 6], "distance": 4 + i // 6}} for i in range(n)]
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"format": "openfsd scenario", "version": 1, "title": "Many", "airport": "EIDW", "aircraft": ac}, f)


def slow_commands(apt, scenario, n):
    """Taxiways A and B all over each other, and n aircraft that each begin with 16 long routes on them."""
    x, a = 7, "icao=ZZZZ\nfield elevation=0\n[RUNWAY 09/27]\n1 1.1\n1 1.13\n[PARKING P]\n1.001 1.001\n"
    for i in range(4):
        a += f"[TAXIWAY {'AB'[i % 2]}]\n"
        for _ in range(40):
            x = (x * 1103515245 + 12345) & 0xFFFFFFFF
            a += f"1.{(x >> 8) % 2500:05d} 1.{(x >> 18) % 2500:05d}\n"
    with open(apt, "w", encoding="utf-8") as f:
        f.write(a)
    ac = [{"callsign": f"SLW{i}", "type": "A320", "at": {"stand": "P"}, "do": ["taxi A B A B A"] * 16} for i in range(n)]
    with open(scenario, "w", encoding="utf-8") as f:
        json.dump({"format": "openfsd scenario", "version": 1, "airport": "ZZZZ", "aircraft": ac}, f)


def slowest_answer(seconds, done):
    """The longest that /readyz took, until done() or the time is over."""
    worst, end = 0.0, time.monotonic() + seconds
    while time.monotonic() < end:
        t = time.monotonic()
        call("GET", "/readyz")
        worst = max(worst, time.monotonic() - t)
        if done():
            return worst
        time.sleep(0.02)
    return None


def lesson(txt, gnd):
    """An instructor who has only a chat, and a student on 121.800."""
    def same(what, got, *want):
        ok("chat: " + what, len(got) == len(want) and all(w in g for g, w in zip(got, want)), got)

    def says(key, number=None, **values):
        return text("server.sweatbox." + key, number, **values)

    def unknown(word, hint, **values):
        return says("answer.unknown_command", word=word) + " " + says("hint." + hint, **values)

    ok("chat: a session with an airport and aircraft",
       any(says("airport.runways", airport="EIDW") + " 10L/28R" in x
           for x in txt.chat("SWEATBOX", "scenario morning; un", 1.5)), txt.lines)
    f = "@" + "".join(re.search(pattern("server.sweatbox.session.frequency", khz="KHZ").replace("KHZ", r"1(\d\d)\.(\d{3})"),
                                " ".join(txt.chat("SWEATBOX", "freq"))).groups())
    # What the aircraft does are the simulation's words.
    same("taxi on the frequency", txt.chat(f, "EIN123, taxi f b4 28l"), "EIN123: " + says("answer.sentences", line=text("sweatbox.status.taxiing"),
                                                                                   next=text("sweatbox.todo.taxi_to_via", place="28L", path="F B4")))
    same("a clearance", txt.chat(f, "EIN123, cto"), text("sweatbox.remark.cleared"))
    same("two at once, one answer", txt.chat("EIN123", "sq 4321; id"), says("aircraft.ident", code=4321))
    same("forward", txt.chat("SWEATBOX", "skip 60", 1.5), says("answer.clock_running", time=""))
    same("another callsign", txt.chat("RYR45P", "rename RYR9"), says("aircraft.renamed", callsign="RYR9"))
    same("say: which of two controllers", txt.chat("EIN123", "say hello"), says("notice.which_frequency"))
    gnd.send(f"#TM{gnd.cs}:@21800:EIN123, good morning")
    time.sleep(0.3)
    same("say: the one who called", txt.chat("EIN123", "say hello"), "EIN123: " + says("aircraft.said", khz="121.800"))
    ok("chat: and the student reads it", gnd.heard("#TMEIN123:@21800:hello"), gnd.lines)
    same("what is no command", txt.chat("EIN123", "status"), unknown("status", "info"))
    same("a slip", txt.chat("EIN123", "tixi f"), unknown("tixi", "nearest", command="taxi"))
    same("saved", txt.chat("SWEATBOX", "save lesson", 1.0), says("file.saved_as", name="lesson"))
    same("closed", txt.chat("SWEATBOX", "close"), says("session.closed"))
    ok("chat: and resumed", any("lesson" in x for x in txt.chat("SWEATBOX", "resume lesson", 1.5)), txt.lines)
    same("as it was", [x for x in txt.chat("SWEATBOX", "list") if "EIN123" in x], "28L")
    same("deleted", txt.chat("EIN123", "del"), says("aircraft.deleted"))
    same("closed again", txt.chat("SWEATBOX", "rm saved lesson; close", 1.0), "", says("session.closed"))


def main():
    exe, probe = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    tmp = tempfile.mkdtemp()
    sv = Server(exe, tmp)
    people = []
    try:
        pw = until("the first password", lambda: re.search(r"password (\S+) ", sv.text())).group(1)
        link = until("the join link", lambda: re.search(r"v2 join link: (\S+)", sv.text())).group(1)
        at = call("POST", "/api/v1/auth/login", {"cid": 1, "password": pw})["data"]["access_token"]

        def account(rating):
            return call("POST", "/api/v1/user/create", {"password": "password123", "first_name": "T", "last_name": "P",
                                                        "network_rating": rating}, at)["data"]["cid"]

        ins_cid, stu_cid, txt_cid = account(8), account(3), account(8)
        ok("readyz: there is one, and it is off", call("GET", "/readyz").get("sweatbox") ==
           {"enabled": False, "sessions": 0, "aircraft": 0}, call("GET", "/readyz"))

        adm = Fsd("ADMIN", 1, pw, 12, 99998)
        stu = Fsd("EIDW_GND", stu_cid, "password123", 3, 21800)
        people = [adm, stu]
        ok("a student cannot switch it on", stu.tell("SWEATBOX", "sweatbox on", "$ER"), stu.lines)
        ok("an administrator can, by text", adm.tell("SWEATBOX", "sweatbox on", "#TMSWEATBOX:ADMIN:"), adm.lines)
        ok("it is on", until("on", lambda: call("GET", "/readyz")["sweatbox"]["enabled"]))
        ok("a student is told why not",
           stu.tell("SWEATBOX", "list", text("server.sweatbox.power.rating_low", rating="8 (I1)")), stu.lines)

        ins = Probe(probe, link, tmp, "EIDW_I_TWR", ins_cid, "password123", 5)
        ok("the instructor is an operator", ins.until("sweatbox", state="ready")[0])
        good, say = ins.do(f"upload airport EIDW.apt {FIX}/EIDW.apt")
        ok("an .apt is taken", good and text("server.sweatbox.upload.read_apt") in say, say)
        good, say = ins.do(f"upload scenario morning.air {FIX}/EIDW.air")
        ok("an .air is taken", good and re.search(pattern("server.sweatbox.upload.read_air") + "|" +
                                                  pattern("server.sweatbox.upload.read_air_named", 2), say), say)
        good, say = ins.do(f"upload scenario wrong {FIX}/EIDW.apt")
        ok("an airport is no scenario", not good and text("server.sweatbox.upload.is_airport") in say, say)
        txt = Fsd("EIDW_X_OBS", txt_cid, "password123", 8, 99998)
        time.sleep(0.5)
        lesson(txt, stu)
        txt.s.close()
        good, say = ins.do("scenario morning")
        ok("a scenario brings its airport", good, say)
        good, say = ins.do("un; EIN123, taxi f b4 28l")
        ok("an aircraft taxies", good, say)

        x = stu.heard("@N:EIN123:") or stu.heard("@S:EIN123:")
        ok("the student sees it", x)
        stu.lines.clear()
        first = stu.heard("EIN123:2000:")
        time.sleep(6)
        stu.lines.clear()
        ok("and that it moves", first and stu.heard("EIN123:2000:", 8).split(":")[4:6] != first.split(":")[4:6])
        ok("and its flight plan", stu.tell("EIN123", "hello", "$ER", 1) is None)
        stu.lines.clear()
        stu.send("$CQEIDW_GND:SERVER:FP:EIN123")
        ok("a plan for whoever asks", (stu.heard("$FPEIN123:") or "").find(":EIDW:") > 0, stu.lines)
        ok("a student's words are a notice for the instructor", ins.until(
            "sweatbox-line", text=text("server.sweatbox.notice.message", who="EIDW_GND", callsign="EIN123", text="hello"))[0])

        acs = ins.list("aircraft", "sweatbox-aircraft")
        ok("the instructor's list has it on its way", any(a["callsign"] == "EIN123" and a["gs_kt"] > 0 for a in acs), acs)
        good, say = ins.do("save day one")
        ok("saved", good, say)
        good, say = ins.do(f"download saved \"day one\" {tmp}/saved")
        ok("and sent back", good and os.path.getsize(tmp + "/saved") > 3000, say)

        n = big_airport(tmp + "/big.airport.json")
        t = time.monotonic()
        good, say = ins.do(f"upload airport big {tmp}/big.airport.json", 30)
        ok(f"{n} bytes sent in {time.monotonic() - t:.1f} s", good, say)

        m = metrics()
        ok("metrics", m.get("openfsd_sweatbox_on") == 1 and m.get("openfsd_sweatbox_sessions") == 1 and
           m.get("openfsd_sweatbox_files") == 4 and m.get('openfsd_sweatbox_uploads_total{result="refused"}') == 1, m)

        before = {a["callsign"]: a for a in ins.list("aircraft", "sweatbox-aircraft")}
        t = time.monotonic()
        rc = sv.stop()
        ok(f"stopped in {time.monotonic() - t:.1f} s", rc == 0, rc)
        ins.quit()
        for p in people:
            p.s.close()
        people = []
        sv = Server(exe, tmp)
        ins = Probe(probe, link, tmp, "EIDW_I_TWR", ins_cid, "password123", 5)
        ok("it is on again", ins.until("sweatbox", state="ready")[0])
        ss = until("the session is back", lambda: ins.list("sessions", "sweatbox-session"))
        ok("one session, that goes on running", ss and len(ss) == 1 and not ss[0]["paused"] and ss[0]["owner"] == "EIDW_I_TWR", ss)
        after = until("its aircraft too", lambda: {a["callsign"]: a for a in ins.list("aircraft", "sweatbox-aircraft")}) or {}
        ok("with the aircraft where they were", after.keys() == before.keys() and
           all(abs(after[k]["lat"] - before[k]["lat"]) < 0.01 for k in after), (list(before), list(after)))

        # What it costs: 200 aircraft that all move, seen by the instructor and a student.
        stu = Fsd("EIDW_GND", stu_cid, "password123", 3, 21800)
        people = [stu]
        many_aircraft(tmp + "/many.scenario.json", 200)
        good, say = ins.do(f"upload scenario many {tmp}/many.scenario.json")
        good, say = ins.do("delall; scenario many; un") if good else (good, say)
        ok("200 aircraft", good and until("all", lambda: call("GET", "/readyz")["sweatbox"]["aircraft"] == 200), say)
        time.sleep(5)
        a, t = metrics(), time.monotonic()
        time.sleep(10)
        b, t = metrics(), time.monotonic() - t
        n = b["openfsd_sweatbox_aircraft"]
        busy = (b["openfsd_sweatbox_busy_seconds_total"] - a["openfsd_sweatbox_busy_seconds_total"]) / t
        ok(f"{n:.0f} aircraft: the simulation takes {busy * 100:.2f} % of the loop, longest tick {b['openfsd_sweatbox_step_max_seconds'] * 1e3:.2f} ms",
           busy < 0.2 and b["openfsd_sweatbox_dropped_seconds_total"] == a["openfsd_sweatbox_dropped_seconds_total"])

        # One command that brings 3200 others, each slow.
        slow_commands(tmp + "/slow.apt", tmp + "/slow.scenario.json", 200)
        good, say = ins.do(f"upload airport slow {tmp}/slow.apt")
        good, say = ins.do(f"upload scenario slow {tmp}/slow.scenario.json") if good else (good, say)
        good, say = ins.do("close") if good else (good, say)
        good, say = ins.do("airport slow; scenario slow") if good else (good, say)
        ok("a scenario with 3200 commands is answered at once", good and text("server.sweatbox.scenario.commands_follow") in say, say)
        m, seen = [], metrics()["openfsd_sweatbox_due"]

        def done():
            m.append(metrics())
            return m[-1]["openfsd_sweatbox_due"] == 0
        worst = slowest_answer(60, done)
        longest = max([x["openfsd_sweatbox_step_max_seconds"] for x in m] or [1])
        ok(f"meanwhile the server answers others in {(worst or 0) * 1e3:.0f} ms at most, longest tick {longest * 1e3:.1f} ms",
           seen > 0 and worst is not None and worst < 0.25 and longest < 0.05, (seen, worst, longest))
        ins.quit()
    finally:
        for p in people:
            p.s.close()
        if sv.p.poll() is None:
            sv.stop()
        if failures:
            print("--- the server's log:\n" + sv.text()[-6000:])
    print(f"sweatbox: {'ok' if not failures else 'FAILED'} ({failures} failures)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
