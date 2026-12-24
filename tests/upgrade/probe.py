#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The user's side of the upgrade drills (tests/upgrade/): what must be the same before and after.

    probe.py seed  STATE HTTP_BASE ADMIN_PASSWORD [N]   make accounts and settings on an old server, note them
    probe.py add   STATE HTTP_BASE CID PASSWORD         one more account, in the last moment before an upgrade
    probe.py check STATE HTTP_BASE FSD_HOST:PORT|-      every account and setting is there and works
                   [KEY=VALUE...]                       settings the upgrade was told to change
    probe.py seed01  STATE HTTP_BASE CID PASSWORD FSD_PASSWORD [N]   the same on version 0.1, which has two
    probe.py check01 STATE HTTP_BASE FSD_HOST:PORT                   passwords an account, and its website
    probe.py closed HOST:PORT                           nothing answers as an FSD server there

`check` logs every account in the way its owner does: on the website, as a classic FSD client with the
password, and as one that asks for a token over HTTP first. Python standard library only.
"""

import json
import socket
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


def call(method, base, path, body=None, token=None):
    """One request; logins per address are rate limited, and a person would wait too."""
    for _ in range(30):
        status, raw = call_once(method, base, path, body, token)
        if status != 429:
            break
        time.sleep(5)
    return status, raw


def call_once(method, base, path, body=None, token=None):
    req = urllib.request.Request(base + path, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    data = json.dumps(body).encode() if body is not None else None
    try:
        with urllib.request.urlopen(req, data, timeout=15) as r:
            raw = r.read()
            return r.status, raw
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def data(method, base, path, body=None, token=None):
    status, raw = call(method, base, path, body, token)
    assert status in (200, 201), f"{method} {path}: HTTP {status} {raw[:200]!r}"
    return json.loads(raw).get("data")


def login(base, cid, password):
    return data("POST", base, "/api/v1/auth/login", {"cid": cid, "password": password})


def fsd_login(where, callsign, cid, secret, more="", rev=100):
    """Log in as a pilot. The server's answer up to the message of the day, or its error line."""
    host, port = where.rsplit(":", 1)
    with socket.create_connection((host, int(port)), timeout=15) as s:
        s.settimeout(15)
        f = s.makefile("rb")
        hello = f.readline()
        assert hello.startswith(b"$DI"), f"{where}: not an FSD server: {hello!r}"
        s.sendall(f"$ID{callsign}:SERVER:de1e:Upgrade drill:1:0:{cid}:1{more}\r\n"
                  f"#AP{callsign}:SERVER:{cid}:{secret}:1:{rev}:1:Upgrade Drill\r\n".encode())
        while True:
            line = f.readline()
            if not line or line.startswith(b"$ER") or line.startswith(b"#TM"):
                return line.decode(errors="replace").strip()


def fsd_ok(where, callsign, cid, secret, more="", rev=100):
    for _ in range(30):
        line = fsd_login(where, callsign, cid, secret, more, rev)
        if line.startswith("#TM"):
            return True
        if "too many" not in line.lower() and line:
            break
        time.sleep(5)
    print(f"FSD server's answer to {callsign}: {line!r}")
    return False


def seed(path, base, admin_pw, n="8"):
    tok = login(base, 1, admin_pw)
    access = tok["access_token"]
    users = [{"cid": 1, "password": admin_pw, "rating": 12, "first": None}]
    for i in range(int(n)):
        pw, rating = f"old-Pass-{i}!", [1, 1, 2, 3, 4, 5, 8, 11][i % 8]
        first = ["Aoife", "Jos\u00e9", "Zo\u00eb", "Bj\u00f6rn"][i % 4]
        u = data("POST", base, "/api/v1/user/create",
                 {"password": pw, "first_name": first, "last_name": f"Drill{i}", "network_rating": rating}, access)
        users.append({"cid": u["cid"], "password": pw, "rating": rating, "first": first})
    settings = {"FSD_SERVER_IDENT": "OLDNET", "FSD_SERVER_HOSTNAME": "fsd.example.org",
                "FSD_SERVER_LOCATION": "Dublin", "API_SERVER_BASE_URL": "https://fsd.example.org",
                "WELCOME_MESSAGE": "Welcome to the old network"}
    data("POST", base, "/api/v1/config/update",
         {"key_value_pairs": [{"key": k, "value": v} for k, v in settings.items()]}, access)
    json.dump({"users": users, "settings": settings, "access": access, "refresh": tok["refresh_token"], "at": time.time()},
              open(path, "w"))
    print(f"seeded {len(users)} accounts")


def login01(base, cid, password):
    """Version 0.1's sign-in page: the token is its cookie."""
    class Stay(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *a):
            return None
    form = urllib.parse.urlencode({"cid": cid, "password": password}).encode()
    try:
        r = urllib.request.build_opener(Stay).open(base + "/login", form, timeout=15)
    except urllib.error.HTTPError as e:
        r = e
    cookie = r.headers.get("Set-Cookie") or ""
    assert cookie.startswith("token=") and len(cookie) > 60, f"CID {cid}: no sign-in: HTTP {r.status}"
    return cookie[6:].split(";")[0]


def seed01(path, base, cid, admin_pw, admin_fsd_pw, n="6"):
    token = login01(base, cid, admin_pw)
    users = [{"cid": int(cid), "password": admin_fsd_pw, "web01": admin_pw, "rating": 12, "first": None}]
    for i in range(int(n)):
        u = {"password": f"web-Pass-{i}!", "fsd_password": f"fsd-Pass-{i}", "first_name": "Zo\u00eb", "last_name": f"Drill{i}",
             "email": f"zoe{i}@example.org", "network_rating": [1, 2, 5, 8, 11, 1][i % 6], "pilot_rating": 0}
        status, raw = call("POST", base, "/api/v1/users", {"user": u}, token)
        assert status == 200, f"create on version 0.1: HTTP {status} {raw[:200]!r}"
        users.append({"cid": json.loads(raw)["user"]["cid"], "password": u["fsd_password"], "web01": u["password"],
                      "rating": u["network_rating"], "first": u["first_name"]})
    json.dump({"users": users, "settings": {}}, open(path, "w"))
    print(f"seeded {len(users)} accounts")


def check01(path, base, fsd):
    st = json.load(open(path))
    for i, u in enumerate(st["users"]):
        login01(base, u["cid"], u["web01"])
        # it wants the client's challenge too, and the newest revision
        assert fsd_ok(fsd, f"PWD{i}", u["cid"], u["password"], ":0123456789abcdef", 101), f"CID {u['cid']}: FSD login with the password"
    print(f"ok: {len(st['users'])} accounts on version 0.1")


def add(path, base, cid, admin_pw):
    st = json.load(open(path))
    access = login(base, int(cid), admin_pw)["access_token"]
    n = len(st["users"])
    u = data("POST", base, "/api/v1/user/create",
             {"password": f"late-Pass-{n}", "first_name": "Late", "last_name": "Comer", "network_rating": 1}, access)
    st["users"].append({"cid": u["cid"], "password": f"late-Pass-{n}", "rating": 1, "first": "Late"})
    json.dump(st, open(path, "w"))
    print(f"added CID {u['cid']}")


def check(path, base, fsd, *changed):
    st = json.load(open(path))
    settings = dict(st["settings"], **dict(kv.split("=", 1) for kv in changed))
    admin = st["users"][0]
    access = login(base, admin["cid"], admin.get("web_password", admin["password"]))["access_token"]
    for i, u in enumerate(st["users"]):
        login(base, u["cid"], u.get("web_password", u["password"]))
        got = data("POST", base, "/api/v1/user/load", {"cid": u["cid"]}, access)
        assert got["network_rating"] == u["rating"], f"CID {u['cid']}: rating {got['network_rating']}"
        assert u["first"] is None or got["first_name"] == u["first"], f"CID {u['cid']}: name {got['first_name']!r}"
        if i % 5 == 0 or u["first"] == "Late":  # logins per address are rate limited
            status, raw = call("POST", base, "/api/v1/fsd-jwt", {"cid": str(u["cid"]), "password": u["password"]})
            token = json.loads(raw).get("token")
            assert status == 200 and token, f"CID {u['cid']}: no FSD token: HTTP {status} {raw[:200]!r}"
            if fsd != "-":
                assert fsd_ok(fsd, f"TOK{i}", u["cid"], token), f"CID {u['cid']}: FSD login with a token"
                assert fsd_ok(fsd, f"PWD{i}", u["cid"], u["password"]), f"CID {u['cid']}: FSD login with the password"
    if fsd != "-":
        assert fsd_login(fsd, "BAD1", st["users"][-1]["cid"], "wrong-password").startswith("$ER"), "wrong password"
    # signed in before the upgrade, still signed in: the token secret came along
    if st.get("access"):
        if time.time() - st["at"] < 14 * 60:  # it is valid for 15 minutes, the refresh token for a day
            data("POST", base, "/api/v1/user/load", {"cid": admin["cid"]}, st["access"])
        data("POST", base, "/api/v1/auth/refresh", {"refresh_token": st["refresh"]})
    kv = data("GET", base, "/api/v1/config/load", token=access)["key_value_pairs"]
    now = {p["key"]: p["value"] for p in kv}
    for k, v in settings.items():
        assert now.get(k) == v, f"setting {k}: {now.get(k)!r}, not {v!r}"
    status, raw = call("GET", base, "/api/v1/data/status.txt")
    assert status == 200 and b"json3" in raw or b"url" in raw, f"status.txt: HTTP {status} {raw[:200]!r}"
    print(f"ok: {len(st['users'])} accounts, {len(settings)} settings, sessions"
          + ("" if fsd == "-" else ", classic FSD logins"))


def closed(where):
    try:
        host, port = where.rsplit(":", 1)
        with socket.create_connection((host, int(port)), timeout=5) as s:
            s.settimeout(5)
            got = s.recv(64)
    except OSError:
        got = b""
    assert not got, f"{where} answers: {got!r}"
    print(f"ok: nothing answers on {where}")


if __name__ == "__main__":
    cmds = {"seed": seed, "add": add, "check": check, "seed01": seed01, "check01": check01, "closed": closed}
    if len(sys.argv) < 3 or sys.argv[1] not in cmds:
        sys.exit(__doc__)
    try:
        cmds[sys.argv[1]](*sys.argv[2:])
    except AssertionError as e:
        sys.exit(f"probe {sys.argv[1]}: FAILED: {e}")
