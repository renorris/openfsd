#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Contract test: run a real openfsd and validate its responses against docs/api/openapi.yaml.

usage: python3 tests/contract/openapi_check.py ./openfsd      (needs: pip install jsonschema pyyaml)

CONTRACT_DB=URL runs the server on that database instead of a new SQLite file (a PG=1 build and
an empty database or schema, e.g. postgres://...?options=-csearch_path%3Dmy_schema).
"""
import json, os, re, socket, subprocess, sys, tempfile, time, urllib.error, urllib.request

import jsonschema, yaml

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SPEC = yaml.safe_load(open(os.path.join(ROOT, "docs/api/openapi.yaml")))


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


# Free ports, so parallel runs (and other local servers) do not collide.
FSD, HTTP = (int(os.environ[k]) if os.environ.get(k) else free_port()
             for k in ("CONTRACT_FSD_PORT", "CONTRACT_HTTP_PORT"))
def free_udp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


V2 = int(os.environ["CONTRACT_V2_PORT"]) if os.environ.get("CONTRACT_V2_PORT") else free_udp_port()
B = f"http://127.0.0.1:{HTTP}"
failures = 0


def schema_for(path, method, status):
    op = SPEC["paths"][path][method]
    resp = op["responses"][str(status)]
    if "$ref" in resp:
        resp = SPEC["components"]["responses"][resp["$ref"].split("/")[-1]]
    return resp["content"]["application/json"]["schema"]


def check(label, path, method, status, got_status, body):
    global failures
    if got_status != status:
        print(f"FAIL {label}: status {got_status}, want {status}: {body}")
        failures += 1
        return
    schema = dict(schema_for(path, method, status))
    schema["components"] = SPEC["components"]
    try:
        jsonschema.validate(body, schema, cls=jsonschema.Draft202012Validator)
        print(f"ok   {label}")
    except jsonschema.ValidationError as e:
        print(f"FAIL {label}: {e.message} at {list(e.absolute_path)}")
        failures += 1


def call(method, path, body=None, token=None, form=False):
    data, headers = None, {}
    if body is not None:
        if form:
            data = "&".join(f"{k}={v}" for k, v in body.items()).encode()
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        else:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = "Bearer " + token
    req = urllib.request.Request(B + path, data=data, method=method, headers=headers)
    try:
        r = urllib.request.urlopen(req)
        return r.status, json.load(r)
    except urllib.error.HTTPError as e:
        return e.code, json.load(e)


def until(what, f, seconds=30):
    """The first answer of f that is not empty; a slow machine gets its time."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        r = f()
        if r:
            return r
        time.sleep(0.05)
    raise SystemExit(f"FAIL no {what} after {seconds} s")


def is_ready():
    try:
        return call("GET", "/readyz")[0] == 200
    except (urllib.error.URLError, ConnectionError):
        return False


def online_now():
    with urllib.request.urlopen(B + "/api/v1/online") as r:
        return {c["callsign"]: c for c in json.load(r)["clients"]}


def main():
    tmp = tempfile.mkdtemp()
    log = open(os.path.join(tmp, "log"), "w")
    db = os.environ.get("CONTRACT_DB") or os.path.join(tmp, "t.db")
    proc = subprocess.Popen([sys.argv[1], "--db", db, "--fsd", f"127.0.0.1:{FSD}",
                             "--http", f"127.0.0.1:{HTTP}", "--v2-listen", f"127.0.0.1:{V2}",
                             "--airports-url", "http://127.0.0.1:1/airports.bin"],  # nobody is there
                            stdout=log, stderr=log)
    try:
        def first_password():
            ended = proc.poll()
            with open(log.name) as f:  # not through log: the server writes where that one stands
                text = f.read()
            if ended is not None:
                raise SystemExit(f"FAIL the server ended with {ended}:\n{text}")
            return re.search(r"password (\S+) ", text)

        pw = until("first password in the log", first_password).group(1)
        until("server that is ready", is_ready)

        s, b = call("GET", "/healthz")
        check("healthz", "/healthz", "get", 200, s, b)
        s, b = call("GET", "/readyz")
        check("readyz", "/readyz", "get", 200, s, b)
        r = urllib.request.urlopen(B + "/metrics")
        text = r.read().decode()
        if r.status != 200 or not r.headers.get("Content-Type", "").startswith("text/plain; version=0.0.4") \
                or "\nopenfsd_ready 1\n" not in text or "# TYPE openfsd_loop_lag_seconds histogram" not in text:
            print("FAIL metrics: unexpected response"); failures_add()
        else:
            print("ok   metrics")
        try:
            urllib.request.urlopen(urllib.request.Request(B + "/metrics", headers={"X-Forwarded-For": "203.0.113.1"}))
            print("FAIL metrics through a proxy: served"); failures_add()
        except urllib.error.HTTPError as e:
            if e.code != 403:
                print("FAIL metrics through a proxy:", e.code); failures_add()
            else:
                print("ok   metrics through a proxy: 403")

        def ticks(after):
            with urllib.request.urlopen(f"{B}/metrics/live?after={after}") as live:
                body = live.read().decode()
            return body, [line.split() for line in body.splitlines() if line.startswith("tick ")]

        text, seen = until("ticks in the live metrics", lambda: (lambda t: t if len(t[1]) > 2 else None)(ticks(0)))
        parts = re.search(r"^tick_parts (.+)$", text, re.M)
        if "#" in text or "\nopenfsd_ready 1\n" not in text or not parts \
                or any(len(t) != 9 + len(parts.group(1).split()) for t in seen) \
                or [int(t[1]) for t in seen] != list(range(int(seen[0][1]), int(seen[0][1]) + len(seen))):
            print("FAIL live metrics: unexpected response"); failures_add()
        elif int(until("another tick", lambda: ticks(seen[-1][1])[1])[0][1]) != int(seen[-1][1]) + 1:
            print("FAIL live metrics: ?after= does not go on where it was"); failures_add()
        else:
            print("ok   live metrics")

        s, b = call("POST", "/api/v1/fsd-jwt", {"cid": "1", "password": "nope"}, form=True)
        check("fsd-jwt 401", "/api/v1/fsd-jwt", "post", 401, s, b)
        s, b = call("POST", "/api/v1/auth/login", {"cid": 1, "password": pw})
        check("login", "/api/v1/auth/login", "post", 200, s, b)
        at, rt = b["data"]["access_token"], b["data"]["refresh_token"]
        s, b = call("POST", "/api/v1/auth/refresh", {"refresh_token": rt})
        check("refresh", "/api/v1/auth/refresh", "post", 200, s, b)
        s, b = call("POST", "/api/v1/user/create", {"password": "password123", "first_name": "Ada",
                                                    "last_name": "Lovelace", "network_rating": 5}, at)
        check("user create", "/api/v1/user/create", "post", 201, s, b)
        cid = b["data"]["cid"]
        s, b = call("POST", "/api/v1/user/load", {"cid": cid}, at)
        check("user load", "/api/v1/user/load", "post", 200, s, b)
        s, b = call("PATCH", "/api/v1/user/update", {"cid": cid, "email": "ada@example.org"}, at)
        check("user update", "/api/v1/user/update", "patch", 200, s, b)
        s, b = call("GET", "/api/v1/users?query=ada", token=at)
        check("users list", "/api/v1/users", "get", 200, s, b)
        s, b = call("GET", "/api/v1/users")
        check("users no bearer", "/api/v1/users", "get", 400, s, b)
        s, b = call("GET", "/api/v1/config/load", token=at)
        check("config load", "/api/v1/config/load", "get", 200, s, b)
        s, b = call("POST", "/api/v1/config/update", {"key_value_pairs": [{"key": "FSD_SERVER_IDENT", "value": "CT"}]}, at)
        check("config update", "/api/v1/config/update", "post", 200, s, b)
        s, b = call("POST", "/api/v1/config/update", {"key_value_pairs": [{"key": "JWT_SECRET_KEY", "value": "x" * 40}]}, at)
        check("config update refuses the JWT secret", "/api/v1/config/update", "post", 400, s, b)
        s, b = call("POST", "/api/v1/user/create", {"password": "p" * 73, "network_rating": 1}, at)
        check("user create, password over 72 bytes", "/api/v1/user/create", "post", 400, s, b)
        s, b = call("GET", "/api/v1/account/language", token=at)
        check("language", "/api/v1/account/language", "get", 200, s, b)
        s, b = call("PUT", "/api/v1/account/language", {"language": "en"}, at)
        check("language choice", "/api/v1/account/language", "put", 200, s, b)
        s, b = call("PUT", "/api/v1/account/language", {"language": "no such"}, at)
        check("language choice, not one of them", "/api/v1/account/language", "put", 400, s, b)
        s, b = call("GET", "/api/v1/account/language")
        check("language, no bearer", "/api/v1/account/language", "get", 400, s, b)
        s, b = call("POST", "/api/v1/tokens", {"name": "ct", "expires_in_days": 2}, at)
        check("token create", "/api/v1/tokens", "post", 201, s, b)
        tok, tid = b["data"]["token"], b["data"]["id"]
        s, b = call("GET", "/api/v1/tokens", token=tok)
        check("token list (via API token)", "/api/v1/tokens", "get", 200, s, b)
        plan = {"callsign": "ctp1", "flight_rules": "I", "aircraft": "B738/L", "cruise_tas": "450",
                "departure": "EIDW", "deptime": "1800", "altitude": "FL350", "arrival": "KJFK", "route": "DCT"}
        s, b = call("POST", "/api/v1/flightplans", plan, at)
        check("flight plan prefile", "/api/v1/flightplans", "post", 201, s, b)
        s, b = call("POST", "/api/v1/flightplans", dict(plan, route="LIFFY UL975"), at)
        check("flight plan replace", "/api/v1/flightplans", "post", 200, s, b)
        s, b = call("POST", "/api/v1/flightplans", dict(plan, remarks="a:b"), at)
        check("flight plan bad field", "/api/v1/flightplans", "post", 400, s, b)
        s, b = call("GET", "/api/v1/flightplans", token=tok)
        check("flight plan list", "/api/v1/flightplans", "get", 200, s, b)
        s, b = call("GET", "/api/v1/flightplans/CTP1", token=at)
        check("flight plan get", "/api/v1/flightplans/{callsign}", "get", 200, s, b)
        if b.get("data", {}).get("route") != "LIFFY UL975":
            print("FAIL flight plan get: route", b); failures_add()
        s, b = call("DELETE", "/api/v1/flightplans/CTP1", token=at)
        check("flight plan delete", "/api/v1/flightplans/{callsign}", "delete", 200, s, b)
        s, b = call("GET", "/api/v1/flightplans/CTP1", token=at)
        check("flight plan gone", "/api/v1/flightplans/{callsign}", "get", 404, s, b)
        apts = "/api/v1/airports"
        s, b = call("GET", apts, token=at)
        check("airports before the licence", apts, "get", 200, s, b)
        s, b = call("GET", apts)
        check("airports without a token", apts, "get", 400, s, b)
        s, b = call("POST", apts + "/accept", {"licence": "MIT"}, at)
        check("airports with another licence", apts + "/accept", "post", 400, s, b)
        s, b = call("POST", apts + "/accept", {"licence": "GPL-2.0"}, at)
        check("airports accepted", apts + "/accept", "post", 200, s, b)
        s, b = call("DELETE", apts, token=at)
        check("airports deleted", apts, "delete", 200, s, b)
        s, b = call("POST", "/api/v1/config/createtoken", {"expiry_date_time": "2031-01-01T00:00:00.000Z"}, at)
        check("createtoken (legacy)", "/api/v1/config/createtoken", "post", 200, s, b)

        # An FSD pilot with a flight plan and an ATC so the feeds carry both shapes.
        s, b = call("POST", "/api/v1/fsd-jwt", {"cid": str(cid), "password": "password123"})
        check("fsd-jwt", "/api/v1/fsd-jwt", "post", 200, s, b)
        socks = []
        for cs, add in ((f"ADA1", f"#APADA1:SERVER:{cid}:{b['token']}:1:101:2:Ada Lovelace"),
                        ("EIDW_TWR", f"#AAEIDW_TWR:SERVER:Admin:1:{pw}:5:100")):
            c = socket.create_connection(("127.0.0.1", FSD)); c.settimeout(5); f = c.makefile("rb"); f.readline()
            c.sendall(f"$ID{cs}:SERVER:de1e:Test:1:0:1:1\r\n{add}\r\n".encode())
            socks.append((c, f))
        until("ADA1 and EIDW_TWR online", lambda: {"ADA1", "EIDW_TWR"} <= online_now().keys())
        socks[0][0].sendall(b"@N:ADA1:2000:1:53.42140:-6.27000:400:0:0:0\r\n"
                            b"$FPADA1:*A:I:H/B744/L:480:EIDW:1800:0:FL350:KJFK:5:5:7:0:EINN:/v/:DCT ROUTE\r\n")
        socks[1][0].sendall(b"%EIDW_TWR:18600:4:50:5:53.42140:-6.27000:0\r\n")

        def told():
            now = online_now()
            return now["ADA1"].get("flight_plan") and now["ADA1"].get("altitude") and now["EIDW_TWR"].get("latitude")

        until("position and flight plan in the online list", told)

        r = urllib.request.urlopen(B + "/api/v1/online")
        online = json.load(r)
        check("online", "/api/v1/online", "get", 200, r.status, online)
        twr = [c["id"] for c in online["clients"] if c["callsign"] == "EIDW_TWR"]
        s, b = call("POST", "/api/v1/fsdconn/message", {"id": twr[0] if twr else "0", "text": "by id"}, at)
        check("message by id", "/api/v1/fsdconn/message", "post", 200, s, b)
        s, b = call("POST", "/api/v1/fsdconn/message", {"id": "00000000000000ff", "text": "x"}, at)
        check("message unknown id", "/api/v1/fsdconn/message", "post", 404, s, b)
        time.sleep(5.2)  # let the datafeed cache expire
        r = urllib.request.urlopen(B + "/api/v1/data/openfsd-data.json")
        feed = json.load(r)
        check("datafeed", "/api/v1/data/openfsd-data.json", "get", 200, r.status, feed)
        fp = feed["pilots"][0].get("flight_plan", {})
        if fp.get("aircraft_short") != "B744" or fp.get("enroute_time") != "0505" or fp.get("route") != "DCT ROUTE":
            print("FAIL datafeed flight plan fields:", fp); failures_add()
        for p in ("/api/v1/data/openfsd-servers.json", "/api/v1/data/sweatbox-servers.json",
                  "/api/v1/data/all-servers.json"):
            r = urllib.request.urlopen(B + p)
            check(p, p, "get", 200, r.status, json.load(r))
        s, b = call("POST", "/api/v1/fsdconn/message", {"callsign": "ADA1", "text": "hello"}, at)
        check("message", "/api/v1/fsdconn/message", "post", 200, s, b)
        s, b = call("POST", "/api/v1/fsdconn/kickuser", {"callsign": "ADA1", "reason": "contract"}, at)
        check("kick", "/api/v1/fsdconn/kickuser", "post", 200, s, b)
        s, b = call("POST", "/api/v1/fsdconn/kickuser", {"callsign": "NOPE"}, at)
        check("kick unknown", "/api/v1/fsdconn/kickuser", "post", 404, s, b)
        s, b = call("DELETE", f"/api/v1/tokens/{tid}", token=at)
        check("token revoke", "/api/v1/tokens/{id}", "delete", 200, s, b)
        s, b = call("DELETE", f"/api/v1/user/{cid}", token=at)
        check("user delete", "/api/v1/user/{cid}", "delete", 200, s, b)
        s, b = call("POST", "/api/v1/config/resetsecretkey", token=at)
        check("rotate", "/api/v1/config/resetsecretkey", "post", 200, s, b)
        s, b = call("GET", "/api/v1/users", token=at)
        check("old access token after rotate", "/api/v1/users", "get", 401, s, b)
        # Graceful shutdown: SIGTERM drains (readyz 503 "draining") and exits 0.
        proc.terminate()
        try:
            rc = proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            rc = None
        if rc != 0:
            print("FAIL shutdown on SIGTERM: exit", rc); failures_add()
        else:
            print("ok   shutdown on SIGTERM")
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
    print("contract:", "FAILED" if failures else "ok", f"({failures} failures)")
    return 1 if failures else 0


def failures_add():
    global failures
    failures += 1


if __name__ == "__main__":
    sys.exit(main())
