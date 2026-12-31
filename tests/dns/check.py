#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The name that follows the server (docs/v2-server.md): deploy/dns/route53 against a stand-in for AWS (fake_aws.py), and
then real servers that use it. Nothing here talks to AWS.

usage: python3 tests/dns/check.py [./openfsd build/adapter-probe]     (make dns-check)

Without the two programs only deploy/dns/route53 is checked. The program runs with a PATH in which curl and jq first
write down their arguments and then run, so that a secret on a command line is found, and in which sleep takes no time.
Standard library only.
"""
import json, os, queue, re, shutil, signal, socket, subprocess, sys, tempfile, threading, time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "../locale"))
import fake_aws
import texts
from fake_aws import Fake, Zone

PROGRAM = os.path.join(HERE, "../../deploy/dns/route53")
NAME = "fsd.example.org"
SRV = "_openfsd._udp." + NAME + "."
SECRETS = (fake_aws.KEY, fake_aws.SESSION, "FAKE-metadata_TOKEN", "own+Secret/Key")
failures = checks = 0
lock = threading.Lock()


def ok(what, good, more=""):
    global failures, checks
    with lock:
        checks += 1
        failures += not good
        if not good or "-v" in sys.argv:
            print(("ok   " if good else "FAIL ") + what + (f" ({more})" if more != "" else ""), flush=True)
    return good


def same(what, got, want):
    return ok(what, got == want, "" if got == want else f"{got!r}, want {want!r}")


class Run:
    """How the program is run: a PATH of its own, and what was seen of it."""

    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="openfsd-dns-")
        self.args = os.path.join(self.dir, "arguments")
        self.slept = os.path.join(self.dir, "slept")
        bin_ = os.path.join(self.dir, "bin")
        os.mkdir(bin_)
        for tool in ("curl", "jq"):
            self.script(os.path.join(bin_, tool), f'printf "%s\\n" "$@" >>"{self.args}"\nexec "{shutil.which(tool)}" "$@"\n')
        self.script(os.path.join(bin_, "sleep"), f'echo "$1" >>"{self.slept}"\n')
        self.path = bin_ + ":" + os.path.dirname(shutil.which("bash")) + ":/usr/bin:/bin"

    @staticmethod
    def script(path, text):
        with open(path, "w") as f:
            f.write("#!/usr/bin/env bash\n" + text)
        os.chmod(path, 0o755)

    def __call__(self, fake, *args, **env):
        """Its exit code and the lines it printed. Nothing may come on standard error, and no secret anywhere."""
        e = {"PATH": self.path, "OPENFSD_ROUTE53_TEST": f"{fake.url} {fake.url}", **env}
        for f in (self.args, self.slept):
            open(f, "w").close()
        p = subprocess.run([PROGRAM, *args], env=e, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=120)
        with open(self.args) as f:
            seen = f.read()
        where = " ".join(args)
        ok(f"no secret in an argument: {where}", not any(s in seen for s in SECRETS), seen[:300])
        ok(f"no secret in what it prints: {where}", not any(s in p.stdout + p.stderr for s in SECRETS), p.stdout)
        same(f"nothing on standard error: {where}", p.stderr, "")
        return p.returncode, p.stdout.splitlines()

    def waited(self):
        with open(self.slept) as f:
            return [int(x) for x in f.read().split()]


run = Run()


def records(fake, zone=0):
    return {k: (v["ttl"], *v["values"]) if "values" in v else v for k, v in fake.zones[zone].records.items()}


def posts(fake):
    return [e for e in fake.log if e[1] == "POST"]


def fails(what, got, words):
    code, lines = got
    ok(what, code == 1 and len(lines) == 1 and re.search(words, lines[0]) is not None, f"{code} {lines}")


def check_addresses():
    f = Fake()
    same("addresses: IPv4", run(f, "addresses"), (0, ["203.0.113.7"]))
    ok("addresses: the token first, by PUT", f.metadata_log[0] == ("PUT", "/latest/api/token"), f.metadata_log)
    f.ipv6 = "2001:db8::7"
    same("addresses: both", run(f, "addresses"), (0, ["203.0.113.7", "2001:db8::7"]))
    f.ipv4 = None
    same("addresses: IPv6 only", run(f, "addresses"), (0, ["2001:db8::7"]))
    f.ipv6 = None
    fails("addresses: none", run(f, "addresses"), "no public IPv4 address and no IPv6 address")
    f.ipv4 = "203.0.113.7"
    f.fail.extend([("PUT", 503, ""), ("public-ipv4", 500, "oops"), ("public-ipv4", 0, "")])
    same("addresses: after a few failures", run(f, "addresses"), (0, ["203.0.113.7"]))
    same("addresses: waits longer each time", run.waited(), [1, 1, 2])
    f.fail.extend([("public-ipv4", 500, "")] * 4)
    fails("addresses: it goes on failing", run(f, "addresses"), r"no answer about public-ipv4 \(HTTP status 500\)")
    for wrong in ("<html>hello</html>", "203.0.113.777", "203.0.113.7 -K/etc/passwd", ""):
        f.ipv4 = wrong
        fails(f"addresses: nonsense {wrong!r}", run(f, "addresses"), "not a public IPv4 address")
    f.ipv4, f.ipv6 = "203.0.113.7", "fsd.example.org"
    fails("addresses: nonsense for IPv6", run(f, "addresses"), "not an IPv6 address")
    f.metadata_up = False
    fails("addresses: the metadata service is turned off", run(f, "addresses"), "turned off")
    f.close()
    fails("addresses: no metadata service", run(f, "addresses"), "is this an EC2 instance")
    same("addresses: it is patient", run.waited(), [1, 2, 4])


def check_point():
    f = Fake()
    same("point: a new name", run(f, "point", NAME, "6810", "30", "203.0.113.7"), (0, []))
    same("point: the record", records(f), {(NAME + ".", "A"): (30, "203.0.113.7")})
    same("point: one change", len(posts(f)), 1)
    ok("point: waited until it was everywhere", f.log[-1][2].startswith("/2013-04-01/change/C"), f.log[-1])
    same("point: again", run(f, "point", NAME, "6810", "30", "203.0.113.7"), (0, []))
    same("point: again changes nothing", len(posts(f)), 1)
    same("point: another address, in capitals", run(f, "point", NAME.upper(), "6810", "30", "198.51.100.9"), (0, []))
    same("point: the record follows", records(f), {(NAME + ".", "A"): (30, "198.51.100.9")})
    same("point: another TTL", run(f, "point", NAME, "6810", "60", "198.51.100.9"), (0, []))
    same("point: the TTL follows", records(f), {(NAME + ".", "A"): (60, "198.51.100.9")})
    same("point: IPv6 comes", run(f, "point", NAME, "6810", "30", "198.51.100.9", "2001:db8::9"), (0, []))
    same("point: both records", records(f), {(NAME + ".", "A"): (30, "198.51.100.9"), (NAME + ".", "AAAA"): (30, "2001:db8::9")})
    same("point: IPv4 goes", run(f, "point", NAME, "6810", "30", "2001:db8::9"), (0, []))
    same("point: only IPv6 is left", records(f), {(NAME + ".", "AAAA"): (30, "2001:db8::9")})
    same("point: another port", run(f, "point", NAME, "7000", "30", "203.0.113.7"), (0, []))
    same("point: the port's record", records(f), {(NAME + ".", "A"): (30, "203.0.113.7"), (SRV, "SRV"): (30, f"0 0 7000 {NAME}.")})
    n = len(posts(f))
    same("point: the port again", run(f, "point", NAME, "7000", "30", "203.0.113.7"), (0, []))
    same("point: the port again changes nothing", len(posts(f)), n)
    same("point: the port changes", run(f, "point", NAME, "7001", "30", "203.0.113.7"), (0, []))
    same("point: its record too", records(f)[SRV, "SRV"], (30, f"0 0 7001 {NAME}."))
    same("point: the usual port", run(f, "point", NAME, "6810", "30", "203.0.113.7"), (0, []))
    same("point: which needs no record", records(f), {(NAME + ".", "A"): (30, "203.0.113.7")})

    f.zones[0].records.update({(NAME + ".", "A"): {"ttl": 300, "values": ["192.0.2.1", "192.0.2.2"]},
                               (NAME + ".", "TXT"): {"ttl": 300, "values": ["&quot;hello&quot;"]},
                               ("a." + NAME + ".", "A"): {"ttl": 300, "values": ["192.0.2.3"]},
                               ("example.org.", "A"): {"ttl": 300, "values": ["192.0.2.4"]}})
    same("point: old records of others", run(f, "point", NAME, "6810", "30", "2001:db8::7"), (0, []))
    same("point: only its own are changed", records(f), {(NAME + ".", "AAAA"): (30, "2001:db8::7"), (NAME + ".", "TXT"): (300, "&quot;hello&quot;"),
         ("a." + NAME + ".", "A"): (300, "192.0.2.3"), ("example.org.", "A"): (300, "192.0.2.4")})
    same("point: no complaint about a signature", f.wrong, [])
    f.close()


def check_credentials():
    f = Fake()
    f.role = None
    fails("credentials: no role", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "no IAM role")
    f.role = fake_aws.ROLE
    f.fail.append(("security-credentials/openfsd-dns", 200, '{"Code": "AssumeRoleUnauthorizedAccess"}'))
    fails("credentials: a role that cannot be used", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "no credentials for the IAM role openfsd-dns")
    f.fail.append(("security-credentials/openfsd-dns", 200, "<html>"))
    fails("credentials: nonsense", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "no credentials for the IAM role openfsd-dns")
    f.keys["AKIAOWN"] = ("own+Secret/Key", None)
    before = len(f.metadata_log)
    same("credentials: from the environment", run(f, "point", NAME, "6810", "30", "203.0.113.7", AWS_ACCESS_KEY_ID="AKIAOWN",
                                                    AWS_SECRET_ACCESS_KEY="own+Secret/Key"), (0, []))
    same("credentials: then the instance is not asked", len(f.metadata_log), before)
    same("credentials: with a session", run(f, "point", NAME, "6810", "30", "203.0.113.8", AWS_ACCESS_KEY_ID=fake_aws.KEY_ID,
                                             AWS_SECRET_ACCESS_KEY=fake_aws.KEY, AWS_SESSION_TOKEN=fake_aws.SESSION), (0, []))
    same("credentials: the signatures are right", f.wrong, [])
    fails("credentials: a wrong key", run(f, "point", NAME, "6810", "30", "203.0.113.9", AWS_ACCESS_KEY_ID="AKIAOWN", AWS_SECRET_ACCESS_KEY="x"),
          "SignatureDoesNotMatch: The request signature we calculated does not match")
    f.allowed = {("other.example.org.", "A")}
    fails("credentials: not allowed", run(f, "point", NAME, "6810", "30", "203.0.113.9"), "HTTP status 403, AccessDenied: User: .* is not authorized")
    f.close()


def check_old_curl():
    """What is on this machine may be too old itself; then only this and the addresses can be checked."""
    f = Fake()
    old = tempfile.mkdtemp(dir=run.dir)
    Run.script(os.path.join(old, "curl"), f'[ "$2" = --version ] && {{ echo "curl 7.81.0 (x86_64-pc-linux-gnu) libcurl/7.81.0"; exit; }}\nexec "{shutil.which("curl")}" "$@"\n')
    fails("old curl", run(f, "point", NAME, "6810", "30", "203.0.113.7", PATH=old + ":" + run.path),
          "curl 7.81 is too old: this needs 7.86.0 or newer")
    same("old curl: asked for nothing", f.log + f.wrong + f.metadata_log, [])
    f.close()


def check_zones():
    f = Fake()
    f.zones = [Zone("Z1ORG", "example.org."), Zone("Z2FSD", "fsd.example.org."), Zone("Z3PRIV", "eu.fsd.example.org.", True),
               Zone("Z4COM", "example.com."), Zone("Z5PRIV", "example.net.", True), Zone("Z6NET", "example.net."),
               Zone("Z7TWO", "two.org."), Zone("Z8TWO", "two.org.")]

    def goes_to(name, zone, **env):
        code, lines = run(f, "point", name, "6810", "30", "203.0.113.7", **env)
        got = [z.id for z in f.zones if (name + ".", "A") in z.records]
        ok(f"zones: {name} is in {zone}", code == 0 and got == [zone], f"{code} {lines} {got}")

    goes_to("a.example.org", "Z1ORG")
    goes_to("fsd.example.org", "Z2FSD")
    goes_to("deep.down.fsd.example.org", "Z2FSD")
    goes_to("eu.fsd.example.org", "Z2FSD")   # a private one does not count
    goes_to("x.example.net", "Z6NET")
    goes_to("x.two.org", "Z8TWO", OPENFSD_ROUTE53_ZONE="Z8TWO")
    goes_to("y.two.org", "Z7TWO", OPENFSD_ROUTE53_ZONE="/hostedzone/Z7TWO")
    n = sum("hostedzonesbyname" in e[2] for e in f.log)
    goes_to("z.two.org", "Z7TWO", OPENFSD_ROUTE53_ZONE="Z7TWO")
    same("zones: with an ID nothing is looked for", sum("hostedzonesbyname" in e[2] for e in f.log), n)
    fails("zones: two with the name", run(f, "point", "q.two.org", "6810", "30", "203.0.113.7"), "several public hosted zones two.org: set OPENFSD_ROUTE53_ZONE")
    fails("zones: none", run(f, "point", "fsd.example.invalid", "6810", "30", "203.0.113.7"), "no public hosted zone for fsd.example.invalid")
    fails("zones: not one of its names", run(f, "point", NAME, "6810", "30", "203.0.113.7", OPENFSD_ROUTE53_ZONE="Z4COM"),
          "InvalidChangeBatch: .*is not permitted in zone example.com")
    fails("zones: an ID that is not there", run(f, "point", NAME, "6810", "30", "203.0.113.7", OPENFSD_ROUTE53_ZONE="Z9"), "NoSuchHostedZone: No hosted zone found")
    fails("zones: an ID that is none", run(f, "point", NAME, "6810", "30", "203.0.113.7", OPENFSD_ROUTE53_ZONE="../x?y"), "not the ID of a hosted zone")
    f.close()


def check_trouble():
    f = Fake()
    throttled = Fake.error(400, "Throttling", "Rate exceeded")
    f.fail.extend([("GET .*byname", *throttled), ("GET .*rrset", 503, "<html>"), ("POST", *throttled),
                   ("POST", *Fake.error(400, "PriorRequestNotComplete", "The request was rejected because Route 53 was still processing a prior request.")),
                   ("GET .*change", 0, "")])
    same("trouble: throttled and worse, and then it works", run(f, "point", NAME, "6810", "30", "203.0.113.7"), (0, []))
    same("trouble: the record is there", records(f), {(NAME + ".", "A"): (30, "203.0.113.7")})
    f.fail.extend([("POST", *throttled)] * 9)
    fails("trouble: throttled for ever", run(f, "point", NAME, "6810", "30", "203.0.113.8"), "could not be asked: HTTP status 400, Throttling: Rate exceeded")
    same("trouble: it waits longer each time", run.waited(), [1, 2, 4, 8])
    f.fail.clear()
    f.polls = 1000
    fails("trouble: never everywhere", run(f, "point", NAME, "6810", "30", "203.0.113.9"), "not all its servers had it after a minute")
    same("trouble: a minute", run.waited(), [3] * 20)
    same("trouble: but it was changed", records(f), {(NAME + ".", "A"): (30, "203.0.113.9")})
    same("trouble: so the next time it is right", run(f, "point", NAME, "6810", "30", "203.0.113.9"), (0, []))
    f.polls = 0
    z = f.zones[0]
    z.records = {(NAME + ".", "CNAME"): {"ttl": 30, "values": ["example.org."]}}
    fails("trouble: a CNAME is there", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "conflicting RRSet of type CNAME")
    z.records = {(NAME + ".", "A"): {"set": 1, "ttl": 30, "values": ["192.0.2.1"]}}
    fails("trouble: one of several records", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "other RRSets exist")
    z.records = {(NAME + ".", "AAAA"): {"alias": 1}}
    fails("trouble: an alias of the other kind", run(f, "point", NAME, "6810", "30", "203.0.113.7"), "has a AAAA record that leads elsewhere")
    z.records = {(NAME + ".", "A"): {"alias": 1}}
    same("trouble: an alias of the same kind", run(f, "point", NAME, "6810", "30", "203.0.113.7"), (0, []))
    same("trouble: becomes a plain record", records(f), {(NAME + ".", "A"): (30, "203.0.113.7")})

    # Somebody else changes a record between the look and the change.
    z.records[NAME + ".", "AAAA"] = {"ttl": 30, "values": ["2001:db8::1"]}
    stale = f.list_records(z, {"name": NAME + ".", "type": "AAAA", "maxitems": "1"})
    del z.records[NAME + ".", "AAAA"]
    f.fail.append(("GET .*type=AAAA", *stale))
    same("trouble: a record that has gone meanwhile", run(f, "point", NAME, "6810", "30", "203.0.113.5"), (0, []))
    same("trouble: is no trouble", records(f), {(NAME + ".", "A"): (30, "203.0.113.5")})

    nonsense = 200, "<html>\"Hello\" & 'you' \\ $(id)</html>"
    f.fail.append(("GET .*byname", *nonsense))
    fails("trouble: nonsense instead of the zones", run(f, "point", NAME, "6810", "30", "203.0.113.6"), "not understood")
    f.fail.append(("POST", *nonsense))
    fails("trouble: nonsense instead of the change", run(f, "point", NAME, "6810", "30", "203.0.113.6"), "not understood")
    f.fail.append(("GET .*change", *nonsense))
    f.polls = 1
    fails("trouble: nonsense instead of its state", run(f, "point", NAME, "6810", "30", "203.0.113.4"), "not understood")
    f.fail.append(("POST", 400, "<E><Code>Odd</Code><Message>a &quot;b&quot; &amp; c\n &lt;d&gt;</Message></E>"))
    fails("trouble: the reason is one line", run(f, "point", NAME, "6810", "30", "203.0.113.3"), r'Odd: a "b" & c  <d>$')
    same("trouble: the signatures were right", f.wrong, [])

    for args in ((), ("x",), ("addresses", "now"), ("point", NAME, "6810", "30")):
        fails(f"trouble: used wrongly: {args}", run(f, *args), "usage: ")
    for args, words in (((NAME, "0", "30", "203.0.113.7"), "not a port"), ((NAME, "65536", "30", "203.0.113.7"), "not a port"),
                        ((NAME, "6810", "x", "203.0.113.7"), "not a number"), (("a b.org", "6810", "30", "203.0.113.7"), "cannot be a name"),
                        (("<x>.org", "6810", "30", "203.0.113.7"), "cannot be a name"), (("org", "6810", "30", "203.0.113.7"), "cannot be a name"),
                        ((NAME, "6810", "30", "203.0.113.7", "203.0.113.8"), "one address of each kind"), ((NAME, "6810", "30", "x"), "one address of each kind")):
        n = len(f.log)
        fails(f"trouble: {args}", run(f, "point", *args), words)
        same("trouble: asks nobody", len(f.log), n)
    f.close()
    fails("trouble: nobody there", run(f, "point", NAME, "6810", "30", "203.0.113.7", AWS_ACCESS_KEY_ID="AKIAOWN", AWS_SECRET_ACCESS_KEY="own+Secret/Key"),
          "Route 53 could not be asked: there was no connection to it")
    bare = tempfile.mkdtemp(dir=run.dir)
    for t in ("bash", "env"):
        os.symlink(shutil.which(t), os.path.join(bare, t))
    fails("trouble: no curl", run(f, "addresses", PATH=bare), "curl is missing")


# ---- real servers ------------------------------------------------------------------------------

PASSWORD = texts.pattern("server.log.created_administrator", password="@").replace("@", r"(\S+)")
JOIN = texts.pattern("server.log.join_link", link="@").replace("@", r"(\S+)")
taken = set()


def port(kind):
    while True:
        with socket.socket(socket.AF_INET, kind) as s:
            s.bind(("127.0.0.1", 0))
            p = s.getsockname()[1]
        if p not in taken:
            taken.add(p)
            return p


class Server:
    """An openfsd on an instance of its own. All of them have the name NAME."""

    def __init__(self, exe, name, fake, *more, key=None):
        self.name, self.fake, self.exe, self.more = name, fake, exe, more
        self.dir = os.path.join(run.dir, name)
        os.mkdir(self.dir)
        if key:
            shutil.copy(key, self.dir)
        self.http, self.v2 = port(socket.SOCK_STREAM), port(socket.SOCK_DGRAM)
        self.log, self.calls = os.path.join(self.dir, "log"), os.path.join(self.dir, "calls")
        self.program = os.path.join(self.dir, "dns")
        Run.script(self.program, f'echo "$*" >>"{self.calls}"\nexport OPENFSD_ROUTE53_TEST="{fake.url} {fake.url}"\nexec "{PROGRAM}" "$@"\n')

    def start(self, *more):
        with open(self.log, "a") as f:
            self.p = subprocess.Popen([self.exe, "--db", os.path.join(self.dir, "openfsd.db"), "--fsd-legacy", "off", "--http",
                                       f"127.0.0.1:{self.http}", "--v2-listen", f"127.0.0.1:{self.v2}", "--v2-public-host", NAME,
                                       "--dns", self.program, "--handoff", "on", *self.more, *more], cwd=self.dir, stdout=f, stderr=f)
        return self

    def said(self):
        with open(self.log, errors="replace") as f:
            return f.read()

    def called(self):
        try:
            with open(self.calls) as f:
                return f.read().splitlines()
        except FileNotFoundError:
            return []

    def ready(self):
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{self.http}/readyz", timeout=2) as r:
                return json.load(r)["ready"]
        except (OSError, ValueError):
            return False

    def end(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()


def until(what, test, seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test():
            return ok(what, True)
        time.sleep(0.05)
    return ok(what, False, f"not after {seconds} s")


def log_text(key, **values):
    return re.compile(texts.pattern("server." + key, **values))


def leads_to(f):
    return records(f).get((NAME + ".", "A"), (0, "nowhere"))[1]


def check_server(exe, probe):
    """Its address changes while somebody is there: they fall silent, and the name follows."""
    f = Fake()
    s = Server(exe, "one", f, "--dns-ttl", "1m").start()
    p = None
    try:
        until("server: the name leads to it", lambda: leads_to(f) == "203.0.113.7")
        same("server: with its TTL and port", records(f), {(NAME + ".", "A"): (60, "203.0.113.7"), (SRV, "SRV"): (60, f"0 0 {s.v2} {NAME}.")})
        until("server: its log says so", lambda: log_text("dns.log.leads_here", name=NAME, addresses="203.0.113.7", port=s.v2).search(s.said()))
        same("server: called twice", s.called(), ["addresses", f"point {NAME} {s.v2} 60 203.0.113.7"])
        link = re.search(JOIN, s.said()).group(1).replace(NAME, "127.0.0.1")
        p = subprocess.Popen([probe, "--join", link, "--state", os.path.join(s.dir, "pilot")], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, text=True, bufsize=1)
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(x) for x in p.stdout], daemon=True).start()
        p.stdin.write(f"connect pilot EIN1 1 {re.search(PASSWORD, s.said()).group(1)} Test Person\npos 53.42 -6.27 3000 280 200\n")
        got = ""

        def online():
            nonlocal got
            while not lines.empty():
                got += lines.get()
            return '"online"' in got
        until("server: a pilot is there", online)
        f.ipv4 = "198.51.100.9"
        p.kill()  # as good as an address that is not this machine's any more
        until("server: the name follows when they fell silent", lambda: leads_to(f) == "198.51.100.9", 45)
        same("server: asked once more", s.called()[2:], ["addresses", f"point {NAME} {s.v2} 60 198.51.100.9"])
        same("server: no complaint", f.wrong, [])
        s.p.send_signal(signal.SIGTERM)
        same("server: ends well", s.p.wait(20), 0)
    finally:
        if p is not None and p.poll() is None:
            p.kill()
        s.end()
        f.close()


def check_handoff(exe):
    """Another machine takes over: it finds out its own address, and the name is its own from then on, never the old one's."""
    f = Fake()
    g = Fake(share=f)
    g.ipv4 = None  # it has no address at first
    a = Server(exe, "old", f)
    a.start()
    b = None
    try:
        until("handoff: the name leads to the old server", lambda: leads_to(f) == "203.0.113.7")
        until("handoff: the old server is ready", a.ready)
        b = Server(exe, "new", g, "--take-over", f"127.0.0.1:{a.v2}", "--take-over-as", "auto", key=os.path.join(a.dir, "openfsd-v2.key"))
        b.start()
        waits = log_text("handoff.log.no_own_address", why="this instance has no public IPv4 address and no IPv6 address")
        until("handoff: the new server waits for an address", lambda: waits.search(b.said()))
        ok("handoff: and leaves the old one alone", a.ready())
        g.ipv4 = "198.51.100.9"
        until("handoff: the name leads to the new server", lambda: leads_to(f) == "198.51.100.9", 45)
        until("handoff: which is ready", b.ready)
        ok("handoff: it says as whom it took over", log_text("handoff.log.own_address", addresses=f"198.51.100.9:{b.v2}").search(b.said()) is not None)
        leads = log_text("dns.log.leads_here", name=NAME, addresses="198.51.100.9", port=b.v2)
        until("handoff: its log says so", lambda: leads.search(b.said()))
        point = [i for i, x in enumerate(b.said().splitlines()) if leads.search(x)]
        took = [i for i, x in enumerate(b.said().splitlines()) if log_text("handoff.log.taken_over", **{"from": f"127.0.0.1:{a.v2}"}).search(x)]
        ok("handoff: first it took over, then it changed the name", len(point) == 1 and len(took) == 1 and took[0] < point[0], f"{took} {point}")
        n = a.called()
        until("handoff: the old one only sends clients on", lambda: log_text("handoff.log.redirecting", to=f"198.51.100.9:{b.v2}").search(a.said()))
        a.end()
        a.start()  # as systemd would
        until("handoff: also after it was started again", lambda: len(log_text("handoff.log.redirecting", to=f"198.51.100.9:{b.v2}").findall(a.said())) == 2)
        time.sleep(1.5)
        same("handoff: the old one never touches the name again", a.called(), n)
        same("handoff: the name still leads to the new server", leads_to(f), "198.51.100.9")
        same("handoff: no complaint", f.wrong + g.wrong, [])
        # The new one starts again with the options it had: there is nothing to take over any more.
        b.end()
        g.ipv4 = "198.51.100.10"
        b.start()
        until("handoff: the new server starts again with a new address", lambda: leads_to(f) == "198.51.100.10", 30)
    finally:
        a.end()
        if b is not None:
            b.end()
        f.close()
        g.close()


def main():
    args = [a for a in sys.argv[1:] if a != "-v"]
    if len(args) not in (0, 2):
        sys.exit(__doc__)
    try:
        parts = [check_addresses, check_old_curl, check_point, check_credentials, check_zones, check_trouble]
        version = subprocess.run(["curl", "--version"], capture_output=True, text=True).stdout.split()[1]
        if [int(x) for x in version.split(".")[:2]] < [7, 86]:
            print(f"curl {version} is too old for the rest")
            parts, args = parts[:2], []
        for part in parts:
            part()
        n = checks
        print(f"deploy/dns/route53: {n} checks, {failures} failed", flush=True)
        if args:
            exe, probe = (os.path.abspath(a) for a in args)
            check_server(exe, probe)
            check_handoff(exe)
            print(f"with real servers: {checks - n} checks", flush=True)
    finally:
        shutil.rmtree(run.dir, ignore_errors=True)
    print(f"{checks} checks, {failures} failures")
    sys.exit(failures != 0)


if __name__ == "__main__":
    main()
