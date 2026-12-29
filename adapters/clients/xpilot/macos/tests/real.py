#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The adapter with the real xPilot, on a Mac where it is installed.

    real.py ADAPTER_DIR [--part main|edges|many|launcher] [--intel] [--keep] [--shots DIR]

main: a session from beginning to end. edges: what goes wrong, and observers. many: 60 aircraft. launcher: from the
button in the openfsd client, which takes the adapter from a release's signed list; --openfsd-client names a build
of it with a release's version (make VERSION=v0.0.1-test.1 client). About a minute each.

ADAPTER_DIR: built by adapters/coreclr/build.sh with --driver Driver.cs. The client runs in a sandbox (sandbox.sb) in
which it reaches only this computer, and with sound from files. Here are an openfsd server with a new database, the
simulator (sim.py) and two other people (build/adapter-probe). Needs: make openfsd adapter-probe, and a display that is on.
"""
import argparse, hashlib, json, math, os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, time, urllib.request, wave

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "../../../../.."))
APP = "/Applications/xPilot.app"
failed = []


def free(kind=socket.SOCK_STREAM):
    with socket.socket(type=kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def until(what, seconds=5.0, every=0.05):
    end = time.monotonic() + seconds
    while True:
        r = what()
        if r or time.monotonic() > end:
            return r
        time.sleep(every)


def check(name, ok, detail=""):
    print(("ok      " if ok else "FAILED  ") + name + ("" if ok or not detail else ": " + str(detail)[:600]), flush=True)
    if not ok:
        failed.append(name)
    return ok


class Lines:
    """A file of JSON lines that grows."""
    def __init__(self, path):
        self.path, self.at, self.all = path, 0, []

    def read(self):
        try:
            with open(self.path, "rb") as f:
                f.seek(self.at)
                data = f.read()
        except OSError:
            return self.all
        end = data.rfind(b"\n") + 1
        self.at += end
        for line in data[:end].splitlines():
            try:
                self.all.append(json.loads(line))
            except ValueError:
                pass
        return self.all

    def mark(self):
        return len(self.read())

    def find(self, test, since=0, seconds=5.0):
        return until(lambda: next((x for x in self.read()[since:] if test(x)), None), seconds)


class Bench:
    def __init__(self, a):
        self.a, self.kids, self.starts = a, [], []
        self.dir = tempfile.mkdtemp(prefix="xpilot-", dir=os.environ.get("BENCH_TMP"))
        self.http, self.udp, self.www = free(), free(socket.SOCK_DGRAM), free()
        self.start_server_files()
        self.server()
        self.accounts()

    def path(self, *p):
        return os.path.join(self.dir, *p)

    def spawn(self, args, **kw):
        p = subprocess.Popen(args, cwd=ROOT, **kw)
        self.kids.append(p)
        return p

    def start_server_files(self):
        os.makedirs(self.path("www"))
        with open(self.path("www", "EIDW.txt"), "w") as f:
            f.write("EIDW 281730Z 24012KT 9999 FEW020 11/07 Q1016 NOSIG\n")
        with open(self.path("www", "configuration.json"), "w") as f:
            json.dump({"VersionUrl": "", "AircraftTypesUrl": "", "AircraftTypesSerial": 0}, f)
        self.spawn([sys.executable, "-m", "http.server", "--bind", "127.0.0.1", "--directory", self.path("www"), str(self.www)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def server(self):
        self.log = open(self.path("server.log"), "a")
        self.srv = self.spawn([os.path.join(ROOT, "openfsd"), "--db", self.path("openfsd.db"), "--http", "127.0.0.1:%d" % self.http,
                               "--v2-listen", "127.0.0.1:%d" % self.udp, "--v2-public-host", "127.0.0.1", "--fsd-legacy", "off",
                               "--metar-url", "http://127.0.0.1:%d/{station}.txt" % self.www,
                               *(["--demo-pilots", "60", "--demo-center", "53.42,-6.27"] if self.a.part == "many" else [])], stdout=self.log, stderr=subprocess.STDOUT)

        def ready():
            try:
                return urllib.request.urlopen("http://127.0.0.1:%d/readyz" % self.http, timeout=1).status == 200
            except OSError:
                return False
        if not until(ready, 15):
            sys.exit("the server did not start: " + open(self.path("server.log")).read())

    def post(self, path, body, token=None):
        r = urllib.request.Request("http://127.0.0.1:%d%s" % (self.http, path), json.dumps(body).encode(), {"Content-Type": "application/json"})
        if token:
            r.add_header("Authorization", "Bearer " + token)
        return json.load(urllib.request.urlopen(r))["data"]

    def accounts(self):
        text = open(self.path("server.log")).read()
        self.link = re.search(r"v2 join link: (\S+)", text).group(1)
        admin = re.search(r"created administrator: CID 1, password (\S+)", text).group(1)
        self.token = self.post("/api/v1/auth/login", {"cid": 1, "password": admin})["access_token"]
        self.who = {}
        for name, last, rating in (("me", "One", 1), ("pilot", "Two", 1), ("tower", "Three", 11)):
            u = self.post("/api/v1/user/create", {"password": "secret-pw-" + last, "first_name": name.title(), "last_name": last,
                                                  "network_rating": rating}, self.token)
            self.who[name] = (u["cid"], "secret-pw-" + last)

    def other(self, name, script):
        cid, pw = self.who[name]
        out = open(self.path(name + ".out"), "w")
        p = self.spawn([os.path.join(ROOT, "build/adapter-probe"), "--join", self.link, "--state", self.path(name), "--hz", "20"],
                       stdin=subprocess.PIPE, stdout=out, stderr=subprocess.STDOUT, env=dict(os.environ, OPENFSD_VOICE_TEST="1"), text=True, bufsize=1)
        p.events = Lines(self.path(name + ".out"))
        p.say = lambda s: p.stdin.write(s + "\n")
        for line in script.format(cid=cid, pw=pw).splitlines():
            p.say(line)
        if not p.events.find(lambda e: e.get("ev") == "online", seconds=8):
            sys.exit(name + " did not get online: " + open(self.path(name + ".out")).read())
        return p

    def sim(self):
        p = self.spawn([sys.executable, "-I", os.path.join(HERE, "sim.py"), "--log", self.path("sim.log")], stdin=subprocess.PIPE, text=True, bufsize=1)
        p.got = Lines(self.path("sim.log"))
        p.say = lambda s: p.stdin.write(s + "\n")
        return p

    # ---- the client ----

    def sandboxed(self, state, args, more=(), **kw):
        """args, reaching nothing but this computer: they or what they start are the client. True once it has its window."""
        self.state = state
        self.pipe = self.path("windows")
        for f in (self.pipe, self.pipe + ".out"):
            if os.path.exists(f):
                os.unlink(f)
        os.mkfifo(self.pipe)
        env = {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "TMPDIR": os.environ.get("TMPDIR", "/tmp"), "USER": os.environ["USER"],
               "OPENFSD_XPILOT_DRIVER": self.pipe, "OPENFSD_VOICE_TEST": "1",
               "XPILOT_CONFIGURATION_URL": "http://127.0.0.1:%d/configuration.json" % self.www, **dict(more)}
        self.starts.append(time.time())
        p = self.spawn([*(["arch", "-x86_64"] if self.a.intel else []), "sandbox-exec", "-D", "HOME=" + os.environ["HOME"], "-f", os.path.join(HERE, "sandbox.sb"), *args],
                       env=env, stdout=open(self.path("launch.out"), "a"), stderr=subprocess.STDOUT, **kw)
        self.app = p
        if p.stdin:
            p.stdin.write(self.first_line)
            p.stdin.close()
        ok = until(lambda: p.poll() is None and "MainWindow" in self.do("tree"), 15, 0.2)
        if not ok:
            print(open(self.path("launch.out")).read(), self.text("client.log")[:3000])
        return ok

    def client(self, password=None, more=()):
        cid, pw = self.who["me"]
        state = self.path("state")
        os.makedirs(state, exist_ok=True)
        self.first_line = ((password or pw) + "\n").encode()
        return self.sandboxed(state, [
            os.path.join(self.a.adapter, "openfsd-xpilot"), "--join", self.link, "--cid", str(cid), "--name", "Pilot One",
            "--network", "Test Network", "--password-stdin", "--headless", "--no-dialogs", "--state", state,
            "--voice", self.path("voice.conf"), "--client", APP], more, stdin=subprocess.PIPE)

    def text(self, name):
        try:
            return open(os.path.join(self.state, name), errors="replace").read()
        except OSError:
            return ""

    def do(self, command):
        out = self.pipe + ".out"
        n = os.path.getsize(out) if os.path.exists(out) else 0
        try:
            fd = os.open(self.pipe, os.O_WRONLY | os.O_NONBLOCK)
        except OSError:
            return ""
        os.write(fd, (command + "\n").encode())
        os.close(fd)

        def answer():
            if not os.path.exists(out):
                return None
            s = open(out, "rb").read()[n:].decode("utf-8", "replace")
            return s if s.endswith("\n\n") or s.count("\n") > 1 else None
        return until(answer, 4, 0.02) or ""

    def shot(self, name):
        if self.a.shots:
            self.do("shot " + os.path.join(os.path.abspath(self.a.shots), name + ".png"))

    def app_pid(self):
        r = subprocess.run(["pgrep", "-f", APP + "/Contents/MacOS/xPilot"], capture_output=True, text=True).stdout.split()
        return int(r[0]) if r else None

    def close(self):
        for p in reversed(self.kids):
            if p.poll() is None:
                p.terminate()
        for p in self.kids:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
        if self.a.keep or failed:
            print("files:", self.dir)
        else:
            shutil.rmtree(self.dir)


def tone(path, hz=1000, seconds=20):
    with wave.open(path, "wb") as w:
        w.setparams((1, 2, 48000, 0, "NONE", ""))
        w.writeframes(b"".join(struct.pack("<h", int(12000 * math.sin(2 * math.pi * hz * i / 48000))) for i in range(48000)) * seconds)


def mp(sim, words, since=0, seconds=5.0):
    """A line that the client also shows in the simulator."""
    return sim.got.find(lambda m: m["type"] == "MP" and words in m["body"][0], since, seconds)


def state(b):
    return re.findall(r'"Test Network: .*', b.do("tree"))


def connect(b):
    """Again, with what was entered before. The button is off while the client has no simulator."""
    until(lambda: "ok" in b.do("click CONNECT").split(), 15, 0.3)
    b.do("click #ConnectButton")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("adapter")
    p.add_argument("--part", choices=("main", "edges", "start", "many", "launcher"), default="main")
    p.add_argument("--intel", action="store_true", help="the client's program for Intel, on Apple silicon")
    p.add_argument("--openfsd-client", default=os.path.join(ROOT, "openfsd-client"))
    p.add_argument("--seconds", type=int, default=10, help="how long the many are measured")
    p.add_argument("--keep", action="store_true")
    p.add_argument("--shots")
    a = p.parse_args()
    if subprocess.run(["pgrep", "-f", APP + "/Contents/MacOS/xPilot"], capture_output=True).stdout:
        sys.exit("xPilot is running: close it first")
    if a.shots:
        os.makedirs(a.shots, exist_ok=True)
    awake = subprocess.Popen(["caffeinate", "-u", "-d", "-t", "300"])
    theirs = os.path.join(os.environ["HOME"], "Library/Application Support/org.vatsim.xpilot")
    before = [(e.name, e.stat().st_mtime_ns, e.stat().st_size) for e in os.scandir(theirs)] if os.path.isdir(theirs) else None
    b = Bench(a)
    try:
        with open(b.path("voice.conf"), "w") as f:
            f.write("input file:%s Tone\nheadset file:%s Heard\nmicrophone-auto off\n" % (b.path("tone.wav"), b.path("heard.wav")))
        tone(b.path("tone.wav"))
        {"main": run, "edges": edges, "start": start, "many": many, "launcher": launcher}[a.part](b)
    finally:
        if b.app_pid():
            os.kill(b.app_pid(), signal.SIGTERM)
            until(lambda: b.app_pid() is None, 5)
        b.close()
        awake.terminate()
    after = [(e.name, e.stat().st_mtime_ns, e.stat().st_size) for e in os.scandir(theirs)] if os.path.isdir(theirs) else None
    check("the user's own xPilot folder is as it was", before == after)
    denied = subprocess.run(["/usr/bin/log", "show", "--style", "compact", "--start", time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(b.starts[0] - 1)),
                             "--predicate", 'eventMessage CONTAINS "xPilot" AND eventMessage CONTAINS "deny" AND '
                             '(eventMessage CONTAINS "network" OR eventMessage CONTAINS "dnssd")'], capture_output=True, text=True).stdout
    # At a start the client looks up where its public configuration file is. After that nobody's address is wanted.
    tried = []
    for line in denied.splitlines():
        m = re.match(r"(\S+ \S+)\.\d+ .*deny\(\d+\) (.*)", line)
        if not m:
            continue
        at = time.mktime(time.strptime(m[1], "%Y-%m-%d %H:%M:%S"))
        lookup = "mDNSResponder" in m[2] or m[2].strip() == "network-outbound"
        if not (lookup and any(s - 1 <= at < s + (15 if b.a.intel else 5) for s in b.starts)):
            tried.append(m[0][:300])
    check("the client tried to reach nothing outside this computer", not tried, tried)
    print("%d failed" % len(failed) if failed else "all passed")
    sys.exit(1 if failed else 0)


def run(b):
    pilot = b.other("pilot", 'connect pilot EIN456 {cid} {pw} "Pilot Two"\npressure 0\nterrain 242\nlights 15\nengines 3\n'
                    "pos 53.43 -6.25 1200 100 150 0\nturn 1.5\nvoice on pcm\nradio 0 118605 rxtx")
    tower = b.other("tower", 'controller 4 50 118605 53.42 -6.27\nconnect atc:11 EIDW_TWR {cid} {pw} "Tower Three"\nvoice on pcm\nradio 0 118605 rxtx')
    sim = b.sim()

    # ---- start ----
    if not check("the client starts", b.client()):
        return
    tree = b.do("tree")
    check("the window has the network's name", 'window "xPilot - Test Network"' in tree and '"Test Network: Not connected"' in tree, tree[:300])
    check("the client reaches the simulator", mp(sim, "", 0) and sim.got.find(lambda m: m["type"] == "SA"))
    check("unreadable settings are said", mp(sim, "settings could not be read"))
    b.do("click CONNECT")
    tree = b.do("tree")
    check("nothing names VATSIM", "VATSIM" not in tree and '"Connect"' in tree, [x for x in tree.splitlines() if "VATSIM" in x])
    b.shot("1-dialog")

    # ---- connect ----
    m0, p0 = sim.got.mark(), pilot.events.mark()
    b.do("type 1 EIN123")
    b.do("type #TypeCodeTextBox B738")
    b.do("type 3 ABCD")
    b.do("click #ConnectButton")
    check("online", sim.got.find(lambda m: m["type"] == "CN" and m["body"][0] == "EIN123", m0), b.text("adapter.log")[-1500:])
    me = pilot.events.find(lambda e: e.get("ev") == "appear" and e["label"] == "EIN123", p0)
    check("others see the user, with the name and the place", me and me["real_name"] == "Pilot One" and abs(me["lat"] - 53.42) < 0.2 and
          abs(me["alt_ft"] - 900) < 5 and me["squawk"] == 2000 and me["sim_type"] == 16, me)
    q = pilot.events.find(lambda e: e.get("type") == "plane-request", p0)
    check("the client asks for the type", q)
    pilot.say("plane-info EIN123 EQUIPMENT A320 AIRLINE EIN")
    ap = sim.got.find(lambda m: m["type"] == "AP" and m["body"][0] == "EIN456", m0)
    check("the other aircraft is made, with its type", ap and ap["body"][1:3] == ["A320", "EIN"], ap)
    ac = sim.got.find(lambda m: m["type"] == "AC" and m["body"][0] == "EIN456", m0)
    check("with its configuration", ac and ac["body"][1] is True and ac["body"][3] is True, ac)
    at = sim.got.find(lambda m: m["type"] == "AT" and any(s[0] == "EIDW_TWR" and "Three" in s[1] for s in m["body"][2]), m0)
    check("the controller is listed, with name and frequency", at and at["body"][2][0][2] == "118.605", at)
    pilot.say("plane-request EIN123")
    r = pilot.events.find(lambda e: e.get("type") == "plane-info", p0)
    check("the user's type is told", r and "B738" in json.dumps(r), r)
    check("the state is shown", until(lambda: "Test Network: Online" in b.do("tree"), 3))
    b.shot("2-online")

    # ---- motion ----
    m0 = sim.got.mark()
    time.sleep(3)
    fp = [m for m in sim.got.read()[m0:] if m["type"] == "FP" and m["body"][0] == "EIN456"]
    check("its motion comes about 30 times a second", 75 <= len(fp) <= 110, len(fp))
    worst = 0.0
    for x, y in zip(fp, fp[1:]):
        dt = y["t"] - x["t"]
        n = (y["body"][1] - x["body"][1]) * 111194.93
        e = (y["body"][2] - x["body"][2]) * 111194.93 * math.cos(math.radians(53.4))
        v = 150 * 0.514444
        worst = max(worst, abs(math.hypot(n, e) - v * dt))
    check("it moves evenly", fp and worst < 2.5, "%.2f m off" % worst)
    check("with its altitude", fp and all(abs(m["body"][3] - 1200) < 5 for m in fp), fp and fp[-1])
    m0 = sim.got.mark()
    pilot.say("lights 0")
    check("lights that go out go out", sim.got.find(lambda m: m["type"] == "AC" and m["body"][0] == "EIN456" and m["body"][12] is False, m0))
    p0 = pilot.events.mark()
    sim.say("set squawk 4321")
    time.sleep(0.4)
    pilot.say("pose EIN123")
    r = pilot.events.find(lambda e: e.get("ev") == "pose" and e.get("squawk") == 4321, p0, 3)
    check("the user's squawk code arrives", r, pilot.events.read()[-1])

    # ---- near the ground: the plug-in draws it as high above the ground here as it is told ----
    fast = lambda m: m["type"] == "FP" and m["body"][0] == "EIN456"
    check("high up it is told to be high above the ground", fp and fp[-1]["body"][4] == 1000, fp and fp[-1])
    m0 = sim.got.mark()
    pilot.say("pos 53.43 -6.25 342 100 150 0")
    low = sim.got.find(lambda m: fast(m) and abs(m["body"][3] - 342) < 5 and m["body"][4] < 200, m0, 8)
    check("100 ft above the ground there it is told so, less its reference point", low and 80 <= low["body"][4] <= 100, low)
    check("and is still in the air", not sim.got.find(lambda m: m["type"] == "AC" and m["body"][0] == "EIN456" and m["body"][2] is True, m0, 0.5))
    m0 = sim.got.mark()
    pilot.say("ground 1")
    check("on the ground it is told so", sim.got.find(lambda m: m["type"] == "AC" and m["body"][0] == "EIN456" and m["body"][2] is True, m0) and
          sim.got.find(lambda m: fast(m) and m["body"][4] == 0, m0))
    m0 = sim.got.mark()
    pilot.say("ground 0\npos 53.43 -6.25 1200 100 150 0")
    check("and high up again", sim.got.find(lambda m: fast(m) and abs(m["body"][3] - 1200) < 5 and m["body"][4] == 1000, m0, 8))

    # ---- text ----
    m0, p0, t0 = sim.got.mark(), pilot.events.mark(), tower.events.mark()
    b.do("enter Dublin Tower, EIN123, hello")
    r = tower.events.find(lambda e: e.get("type") == "text" and "hello" in e["text"], t0)
    check("a radio message goes out", r and r.get("khz") and 118605 in r["khz"], r)
    tower.say("text @118605 EIN123, wind 240 at 12")
    check("one comes in, addressed to the user", sim.got.find(lambda m: m["type"] == "MP" and "wind 240" in m["body"][0] and m["body"][1] == 3, m0),
          [m for m in sim.got.read()[m0:] if m["type"] == "MP"])
    tower.say("text @121500 nobody listens here")
    b.do("enter .msg EIN456 are you there")
    check("a private message goes out", pilot.events.find(lambda e: e.get("type") == "text" and "are you there" in e["text"], p0))
    pilot.say("text EIN123 yes I am")
    check("one comes in", sim.got.find(lambda m: m["type"] == "PR" and m["body"] == ["EIN456", "yes I am"], m0))
    b.do("click Messages")
    b.do("enter .msg NOBODY hello")
    check("one to nobody is said not to arrive", mp(sim, "Nobody with the callsign NOBODY", m0))
    b.do("click Messages")
    b.do("enter .metar EIDW")
    check("a weather report", mp(sim, "24012KT", m0), [m["body"] for m in sim.got.read()[m0:] if m["type"] == "MP"])
    b.do("enter .atis EIDW_TWR")
    r = tower.events.find(lambda e: e.get("type") == "query" and e.get("op") == 6, t0, 3)
    check("ATIS is asked for", r, [e for e in tower.events.read()[t0:]])
    for op, s in ((2, "Information A"), (2, "Runway 28L"), (5, "3")):
        tower.say('atis EIN123 %d "%s"' % (op, s))
    check("and shown", mp(sim, "Runway 28L", m0), [m["body"] for m in sim.got.read()[m0:] if m["type"] == "MP"])
    b.do("enter .wallop help please")
    check("supervisors are written to", tower.events.find(lambda e: e.get("type") == "text" and "help please" in e["text"], t0))
    tower.say("text all The server restarts at 20:00")
    check("a broadcast comes in", mp(sim, "Broadcast from EIDW_TWR", m0))
    tower.say("text @118605 SELCAL AB-CD")
    check("SELCAL", sim.got.find(lambda m: m["type"] in ("SQ", "SE", "SL"), m0, 3), sorted({m["type"] for m in sim.got.read()[m0:]}))
    tower.say("squawk EIN123 1234")
    check("a squawk code is told", mp(sim, "squawk 1234", m0))
    check("what is not on the user's frequency is not shown", not mp(sim, "nobody listens", m0, 0))
    b.shot("3-messages")

    # ---- voice ----
    m0, t0 = sim.got.mark(), tower.events.mark()
    sim.say("set ptt 1")
    r = tower.events.find(lambda e: e.get("ev") == "talk-name" and "EIN123" in json.dumps(e) or e.get("ev") == "talk" and "EIN123" in json.dumps(e), t0)
    check("the user is heard", r, tower.events.read()[t0:][-3:])
    time.sleep(1.2)
    tower.say("voice status 1000")
    r = tower.events.find(lambda e: e.get("ev") == "voice-status" or "rms" in e, t0)
    check("with the sound of the microphone", r and r.get("rms", 0) > 0.01, r)
    sim.say("set ptt 0")
    check("until the key is released", tower.events.find(lambda e: e.get("ev") == "talk-end", t0), tower.events.read()[t0:][-3:])
    tower.say("tone 700")
    tower.say("ptt 1")
    check("the light of the radio that hears", sim.got.find(lambda m: m["type"] == "RS" and m["body"] == [True, "1"], m0),
          [m["body"] for m in sim.got.read()[m0:] if m["type"] in ("RS", "SC")])
    check("and who it is", until(lambda: "EIDW_TWR" in str(state(b)), 3), state(b))
    b.shot("4-voice")
    tower.say("ptt 0")
    check("which goes out", sim.got.find(lambda m: m["type"] == "RS" and m["body"] == [False, "1"], sim.got.mark() - 1, 4))

    # ---- settings ----
    b.do("click SETTINGS")
    time.sleep(0.6)
    tree = b.do("tree")
    check("the settings have the account, and nothing of VATSIM", '"Test Network"' in tree and '"Pilot One"' in tree and "VATSIM" not in tree and "Password" not in tree,
          tree[:1500])
    b.shot("5-settings")
    b.do("click Audio")
    check("the sound page has the devices", until(lambda: "Default device" in b.do("tree"), 3), b.do("tree")[-2500:])
    time.sleep(0.5)
    b.shot("6-audio")
    b.do("click Cancel")
    check("the settings close", until(lambda: b.do("tree").count('window "') == 1, 2))

    # ---- the ends ----
    m0, p0 = sim.got.mark(), pilot.events.mark()
    b.srv.kill()
    b.srv.wait()
    check("reconnecting is shown", until(lambda: "Reconnecting" in b.do("tree"), 20), state(b))
    b.server()
    check("and online again", until(lambda: '"Test Network: Online' in b.do("tree"), 20), state(b))
    check("the client was not told", not [m for m in sim.got.read()[m0:] if m["type"] == "DC"])
    m0 = sim.got.mark()
    b.do("click DISCONNECT")
    check("disconnect", sim.got.find(lambda m: m["type"] == "DC", m0) and "Not connected" in b.do("tree"))
    check("others see the user leave", pilot.events.find(lambda e: e.get("ev") == "leave" and e["callsign"].startswith("EIN123"), p0, 10))
    m0, p0 = sim.got.mark(), pilot.events.mark()
    connect(b)
    check("connect again, with what was entered before", sim.got.find(lambda m: m["type"] == "CN", m0, 6), b.do("tree")[-1500:])
    pilot.events.find(lambda e: e.get("ev") == "appear" and e["label"] == "EIN123", p0)
    m0, p0 = sim.got.mark(), pilot.events.mark()
    sim.say("drop")
    check("without the simulator the session ends", until(lambda: "connection to X-Plane was lost" in b.do("tree"), 5), state(b))
    connect(b)
    check("and goes on when it is back", sim.got.find(lambda m: m["type"] == "CN", m0, 8), b.do("tree")[-1500:])
    m0 = sim.got.mark()
    # Who comes back at once has another name for the others' library.
    tower.say("kill %s Behave" % [e for e in tower.events.read() if e.get("ev") == "appear" and e.get("label") == "EIN123"][-1]["callsign"])
    check("removed by a supervisor", mp(sim, "Behave", m0) and "Disconnected by the network's staff" in b.do("tree"), state(b))
    b.shot("7-removed")
    p0 = pilot.events.mark()
    connect(b)
    check("online for the end", pilot.events.find(lambda e: e.get("ev") == "appear" and e["label"] == "EIN123", p0, 8))
    p0, at = pilot.events.mark(), time.monotonic()
    b.do("close")
    until(lambda: "ok" in b.do("click Yes").split() or "ok" in b.do("click YES").split(), 2)  # the client asks first
    check("the client that is closed logs off", pilot.events.find(lambda e: e.get("ev") == "leave" and e["callsign"].startswith("EIN123"), p0, 3))
    check("and the launcher ends", until(lambda: b.app.poll() is not None, 8) and b.app.returncode == 0, (b.app.poll(), open(b.path("launch.out")).read()))
    check("the state file says so", json.loads(b.text("status.json") or "{}").get("stopped") is True, b.text("status.json"))
    check("the client starts again, with the settings from before", b.client() and "settings could not be read" not in b.text("adapter.log")[-400:])
    os.kill(b.app_pid(), signal.SIGTERM)
    check("ended from outside, the launcher ends too", until(lambda: b.app.poll() is not None, 8) and b.app.returncode == 0, b.app.poll())
    log = b.text("adapter.log")
    check("no fault in the adapter's log", "a fault in the adapter" not in log, log[log.find("a fault in the adapter"):][:900])
    check("no password in any file", not any(b.who["me"][1].encode() in open(os.path.join(d, f), "rb").read() for d, _, fs in os.walk(b.state) for f in fs))


def first(b, callsign, kind="B738", observer=False):
    """The connect window, filled in."""
    until(lambda: "ok" in b.do("click CONNECT").split(), 15, 0.3)
    b.do("type 1 " + callsign)
    if kind:
        b.do("type #TypeCodeTextBox " + kind)
    if observer:
        b.do("check #ObserverMode")
    b.do("click #ConnectButton")


def edges(b):
    sim = b.sim()
    pilot = b.other("pilot", 'connect pilot EIN456 {cid} {pw} "Pilot Two"\npos 53.43 -6.25 1200 100 150 0\nturn 1.5')
    b.other("tower", 'connect pilot EIN789 {cid} {pw} "Pilot Three"\npos 53.45 -6.20 2200 200 150 0\nturn 1.5')
    if not check("the client starts", b.client(password="not the password")):
        return
    first(b, "EIN123")
    check("a wrong password is said", mp(sim, "refused the login") and "login refused" in str(state(b)), state(b))
    check("and one can connect again", until(lambda: "ok" in b.do("click CONNECT").split(), 3))
    b.do("click #CancelButton")
    again = subprocess.run([os.path.join(b.a.adapter, "openfsd-xpilot"), "--join", b.link, "--cid", "1", "--headless", "--no-dialogs", "--password-stdin",
                            "--state", b.path("state2"), "--client", APP], input=b"x\n", capture_output=True)
    check("it cannot be started a second time", again.returncode == 2 and b"open already" in again.stderr, (again.returncode, again.stderr))
    b.do("close")
    check("it closes", until(lambda: b.app.poll() is not None, 8), b.app.poll())
    check("and starts with the right one", b.client())

    first(b, "EIN456A", None, True)
    check("an observer", until(lambda: re.search(r"EIN456A logged in .*observer", open(b.path("server.log")).read()), 5), state(b))
    time.sleep(2.5)
    check("sees the aircraft around", sim.got.find(lambda m: m["type"] == "AP" and m["body"][0] == "EIN789"))
    check("does not see the aircraft they sit in", not [m for m in sim.got.read() if m["type"] == "AP" and m["body"][0] == "EIN456"])
    check("the client is told so", sim.got.find(lambda m: m["type"] == "CN" and m["body"][2] is True))
    b.do("click DISCONNECT")
    b.srv.kill()
    b.srv.wait()
    m0 = sim.got.mark()
    first(b, "EIN123")
    check("while it connects, the button stops that", until(lambda: '"CANCEL"' in b.do("tree"), 3), state(b))
    b.do("click CANCEL")
    check("cancelled", mp(sim, "Connecting was cancelled", m0) and '"Test Network: Not connected"' in b.do("tree"), state(b))
    check("the button is itself again", '"CONNECT"' in b.do("tree"))
    connect(b)
    check("no answer is said", mp(sim, "did not answer", m0, 40) and "no answer" in str(state(b)), state(b))
    b.server()
    connect(b)
    check("connected once the server is there", until(lambda: "Online" in str(state(b)), 8), state(b))
    check("no fault in the adapter's log", "a fault in the adapter" not in b.text("adapter.log"))


# What a user of xPilot has: invented, and nothing but this test reads it.
THEIRS = {
    "name": "Invented Person", "userId": "7654321", "password": "SECRETxyz==", "homeAirport": "EIDW",
    "recentConnection": {"callsign": "INV123", "typeCode": "A320", "selCalCode": "AB-CD"},
    "automaticModeC": False, "com1Volume": 37, "com2Volume": 62, "messagesFontSize": 17, "infoMessageColor": "#12AB34",
    "audioBackend": "Core Audio", "captureDeviceId": "a-microphone-of-before", "headsetDeviceId": "", "speakerDeviceId": "",
    "xplaneAddress": "127.0.0.1", "portNumber": 53100, "releaseChannel": "Beta",
}


def start(b):
    """The first start of somebody who has used the client before, tower view, and the lists of devices."""
    home = b.path("home")
    theirs = os.path.join(home, "Library/Application Support/org.vatsim.xpilot")
    os.makedirs(theirs)
    with open(os.path.join(theirs, "XpilotConfig.json"), "w") as f:
        json.dump(THEIRS, f, indent=2)
    was = open(os.path.join(theirs, "XpilotConfig.json"), "rb").read()
    sim = b.sim()
    pilot = b.other("pilot", 'connect pilot EIN456 {cid} {pw} "Pilot Two"\npos 53.43 -6.25 1200 100 150 0\nturn 1.5')
    if not check("the client starts", b.client(more={"HOME": home})):
        return
    ours = os.path.join(b.state, "client", "XpilotConfig.json")
    check("their settings could be read", "settings could not be read" not in b.text("adapter.log"))
    until(lambda: "ok" in b.do("click CONNECT").split(), 15, 0.3)
    tree = b.do("tree")
    check("the last callsign and aircraft are there", "INV123" in tree and "A320" in tree, tree[:3000])
    b.shot("8-first-start")
    b.do("click #CancelButton")

    m0 = sim.got.mark()
    b.do("enter .towerview")
    check("tower view", until(lambda: "TOWER VIEW" in b.do("tree"), 5), state(b))
    check("it says so", mp(sim, "for tower view", m0))
    check("the aircraft around the airport are shown", sim.got.find(lambda m: m["type"] == "AP" and "EIN456" in str(m["body"]), m0, 8),
          [m for m in sim.got.read()[m0:]][:5])
    check("nobody sees the one who looks", not pilot.events.find(lambda e: e.get("ev") == "aircraft" and "TV" in str(e), 0, 1))
    b.shot("9-tower-view")
    b.do("enter hello")
    check("no messages from there", mp(sim, "cannot send messages in tower view", m0))
    b.do("click DISCONNECT")
    check("and it ends", until(lambda: "TOWER VIEW" not in b.do("tree"), 5), state(b))

    b.do("click SETTINGS")
    b.do("click Audio")
    time.sleep(0.5)
    lists = re.findall(r"^\d: ?(.*)$", b.do("lists"), re.M)
    check("each list of devices has the default and what there is", len(lists) == 4 and all("*[" in x for x in lists) and
          all("openfsd-default" in x and "Id = null" in x for x in lists[1:]), lists)
    b.do("choose 2 Id = null")
    check("another headset is taken", until(lambda: "The headset is: No sound" in b.text("adapter.log"), 5), b.text("adapter.log")[-800:])
    b.do("click OK")
    check("and kept", until(lambda: json.load(open(ours)).get("headsetDeviceId") == "null", 3), json.load(open(ours)).get("headsetDeviceId"))
    b.shot("10-devices")
    now = json.load(open(ours))
    kept = {k: now.get(k) for k in ("com1Volume", "com2Volume", "messagesFontSize", "infoMessageColor", "automaticModeC")}
    check("volumes, fonts and colours are theirs", kept == {k: THEIRS[k] for k in kept}, kept)
    check("their account is nowhere", not [f for d, _, fs in os.walk(b.state) for f in fs
                                           if re.search(rb"7654321|SECRET|Invented", open(os.path.join(d, f), "rb").read())])
    b.do("close")
    check("their file is as it was", open(os.path.join(theirs, "XpilotConfig.json"), "rb").read() == was and os.listdir(theirs) == ["XpilotConfig.json"],
          os.listdir(theirs))
    check("no fault in the adapter's log", "a fault in the adapter" not in b.text("adapter.log"))


def launcher(b):
    """A made-up release with this adapter, the openfsd client, its button, and the client online."""
    b.sim()
    gui, sign = b.a.openfsd_client, os.path.join(ROOT, "build/release-sign")
    v = re.search(r" (v\d\S*)", subprocess.run([gui, "--version"], capture_output=True, text=True).stdout)
    if not v:
        sys.exit(gui + " has no release's version: make VERSION=v0.0.1-test.1 client")
    v = v[1]
    www, cfg = b.path("www", "download", v), b.path("cfg")
    os.makedirs(www)
    os.makedirs(cfg)
    shutil.copy(b.path("voice.conf"), cfg)
    keys = dict(x.split() for x in subprocess.run([sign, "keygen"], capture_output=True, text=True).stdout.splitlines() if len(x.split()) == 2)
    z = "openfsd-adapter-xpilot-macos.zip"
    subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools/adapter-check.py"), "pack", b.a.adapter, os.path.join(www, z)], check=True)
    data = open(os.path.join(www, z), "rb").read()
    with open(b.path("lines"), "w") as f:
        f.write("adapter xpilot macos %s %s %s %d\nsupports xpilot macos %s\n" % (
            v[1:], z, hashlib.sha256(data).hexdigest(), len(data), open(os.path.join(HERE, "../supports")).read().strip()))
    m = os.path.join(www, "openfsd-adapters.manifest")
    with open(m, "w") as f:
        subprocess.run([sign, "adapters", v, b.path("lines")], stdout=f, check=True)
    with open(m + ".sig", "w") as f:
        subprocess.run([sign, "sign", m], stdout=f, check=True, env=dict(os.environ, OPENFSD_RELEASE_SIGNING_KEY=keys["secret"]))
    with open(b.path("www", "releases"), "w") as f:
        f.write("[]")
    cid, pw = b.who["me"]
    shot = os.path.join(os.path.abspath(b.a.shots), "openfsd-client.png") if b.a.shots else b.path("openfsd-client.png")
    if not check("the button opens the client", b.sandboxed(os.path.join(cfg, "xpilot"), [
            gui, "--config", cfg, "--link", b.link, "--cid", str(cid), "--name", "Pilot One", "--password-env", "PW", "--launch", "xpilot",
            "--screenshot", shot, "--exit-after", "20"], {
            "PW": pw, "OPENFSD_CLIENT_UPDATE_URL": "http://127.0.0.1:%d" % b.www, "OPENFSD_CLIENT_UPDATE_KEY": keys["public"],
            "OPENFSD_CLIENT_KEYSTORE": "off", "OPENFSD_CLIENT_AUDIO": "test", "OPENFSD_CLIENT_ADAPTERS": b.path("adapters")})):
        print(open(b.path("launch.out")).read())
        return
    check("with the adapter of its release", os.access(b.path("adapters", "xpilot", v[1:], "openfsd-xpilot"), os.X_OK))
    first(b, "EIN123")
    check("online", until(lambda: "Online" in str(re.findall(r'"[^"]*: Online.*', b.do("tree"))), 10), b.do("tree")[:400])
    check("the openfsd client ends", until(lambda: b.app.poll() is not None, 25), b.app.poll())
    print("        its window: " + shot)
    time.sleep(1)
    check("and the client stays open and online", json.loads(b.text("status.json") or "{}").get("online") is True, b.text("status.json"))
    b.do("close")
    until(lambda: "ok" in b.do("click Yes").split() or "ok" in b.do("click YES").split(), 2)
    check("until it is closed", until(lambda: b.app_pid() is None, 8))
    check("no password in its files", pw not in "".join(b.text(n) for n in ("adapter.log", "client.log", "launcher.log", "status.json")))


def many(b):
    sim = b.sim()
    if not check("the client starts", b.client()):
        return
    if b.a.intel:
        out = subprocess.run(["vmmap", "--summary", str(b.app_pid())], capture_output=True, text=True).stdout
        check("it is the program for Intel", "X86" in out.upper(), out[:300])
    first(b, "EIN123")
    n = until(lambda: len({m["body"][0] for m in sim.got.read() if m["type"] == "AP"}) >= 30, 20)
    time.sleep(3)
    made = {m["body"][0] for m in sim.got.read() if m["type"] == "AP"}
    check("the others are made", n, len(made))

    def cpu():
        s = subprocess.run(["ps", "-o", "time=", "-p", str(b.app_pid())], capture_output=True, text=True).stdout.strip()
        m, sec = s.split(":")[-2:]
        return int(m) * 60 + float(sec)
    m0, c0, t0 = sim.got.mark(), cpu(), time.monotonic()
    time.sleep(b.a.seconds)
    c, t = cpu() - c0, time.monotonic() - t0
    fp = [m for m in sim.got.read()[m0:] if m["type"] == "FP"]
    gaps = sorted(y["t"] - x["t"] for name in {m["body"][0] for m in fp} for r in [[m for m in fp if m["body"][0] == name]] if len(r) > 200 for x, y in zip(r, r[1:]))
    print("        %d aircraft, %.0f updates a second, %.0f %% of a processor; near ones: %s" % (
        len(made), len(fp) / t, 100 * c / t, "none" if not gaps else "every %.0f ms, 99 of 100 within %.0f ms, the longest %.0f ms" % (
            1000 * gaps[len(gaps) // 2], 1000 * gaps[len(gaps) * 99 // 100], 1000 * gaps[-1])))
    check("without much work", c / t < 0.6, c / t)
    check("no fault in the adapter's log", "a fault in the adapter" not in b.text("adapter.log"))


if __name__ == "__main__":
    main()
