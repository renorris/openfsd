#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""X-Plane with xPilot's plug-in, as far as the client can tell: for tests of the adapter without a simulator.

    sim.py [--port 53100] [--log FILE] [--version 4.0.0-beta.9]

It flies an aircraft in circles near Dublin and tells the client about it. Everything that the client sends goes to
FILE, one JSON object for each message, with the time. Commands on standard input, one per line:

    set FIELD VALUE     a field of FIELDS below: "set com1 118605", "set ptt 1", "set squawk 4321"
    place LAT LON FT    the aircraft jumps there
    speed KT | still    how fast it flies, in circles; still: it stands
    send TYPE JSON      any message, its fields as a JSON list
    drop                the simulator ends, and comes back 3 s later
    quit
"""
import argparse, json, math, socket, struct, sys, threading, time

# The order is that of the message.
FIELDS = ("power tx rx1 rx2 com1 com2 volume1 volume2 xpdr ident squawk beacon landing taxi nav strobe lat lon elevation agl "
          "pressure_alt baro temperature_error pitch heading bank vx vy vz q r p gs engines run1 run2 run3 run4 "
          "rev1 rev2 rev3 rev4 rpm1 rpm2 rpm3 rpm4 ground gear flaps speedbrake nosewheel ptt replay paused "
          "version name icao selcal_mute").split()
REAL = set("volume1 volume2 elevation agl pressure_alt baro temperature_error pitch heading bank vx vy vz q r p gs "
           "flaps speedbrake nosewheel lat lon rpm1 rpm2 rpm3 rpm4".split())
BOOL = set("power rx1 rx2 ident beacon landing taxi nav strobe run1 run2 run3 run4 rev1 rev2 rev3 rev4 ground gear ptt "
           "replay paused selcal_mute".split())


def pack(v):
    if v is None:
        return b"\xc0"
    if v is True or v is False:
        return b"\xc3" if v else b"\xc2"
    if isinstance(v, int):
        return struct.pack("B", v) if 0 <= v < 128 else b"\xd3" + struct.pack(">q", v)
    if isinstance(v, float):
        return b"\xcb" + struct.pack(">d", v)
    if isinstance(v, str):
        b = v.encode()
        return b"\xdb" + struct.pack(">I", len(b)) + b
    return b"\xdc" + struct.pack(">H", len(v)) + b"".join(pack(x) for x in v)


def unpack(b, i=0):
    c = b[i]
    i += 1
    if c < 0x80:
        return c, i
    if c >= 0xE0:
        return c - 256, i
    if c < 0xC0:
        kind, n = c & 0xF0, c & 0x0F
        if c >= 0xA0:
            n = c & 0x1F
            return b[i:i + n].decode("utf-8", "replace"), i + n
    elif c in (0xC0, 0xC2, 0xC3):
        return {0xC0: None, 0xC2: False, 0xC3: True}[c], i
    elif c in (0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF, 0xD0, 0xD1, 0xD2, 0xD3):
        f = {0xCA: ">f", 0xCB: ">d", 0xCC: ">B", 0xCD: ">H", 0xCE: ">I", 0xCF: ">Q", 0xD0: ">b", 0xD1: ">h", 0xD2: ">i", 0xD3: ">q"}[c]
        return struct.unpack_from(f, b, i)[0], i + struct.calcsize(f)
    else:
        f = {0xD9: ">B", 0xDA: ">H", 0xDB: ">I", 0xDC: ">H", 0xDD: ">I", 0xDE: ">H", 0xDF: ">I", 0xC4: ">B", 0xC5: ">H", 0xC6: ">I"}[c]
        n = struct.unpack_from(f, b, i)[0]
        i += struct.calcsize(f)
        if c in (0xD9, 0xDA, 0xDB):
            return b[i:i + n].decode("utf-8", "replace"), i + n
        if c in (0xC4, 0xC5, 0xC6):
            return b[i:i + n].hex(), i + n
        kind = 0x80 if c in (0xDE, 0xDF) else 0x90
    out = []
    for _ in range(n * (2 if kind == 0x80 else 1)):
        v, i = unpack(b, i)
        out.append(v)
    return out, i


class Sim:
    def __init__(self, a):
        self.a, self.mu, self.conn, self.down = a, threading.Lock(), None, False
        self.log = open(a.log, "w", buffering=1) if a.log else None
        self.knots, self.last = 140.0, time.monotonic()
        self.s = dict.fromkeys(FIELDS, 0)
        self.s.update(power=1, tx=6, rx1=1, rx2=0, com1=118605, com2=121500, volume1=1, volume2=1, xpdr=2, squawk=2000, beacon=1,
                      nav=1, strobe=1, lat=53.42, lon=-6.27, elevation=900 / 3.28084, baro=1013.25, heading=100, engines=2, run1=1,
                      run2=1, rpm1=80, rpm2=80, gear=0, version=121400, name="Boeing 737-800", icao="B738")

    def note(self, way, kind, body):
        if self.log:
            self.log.write(json.dumps({"t": round(time.monotonic(), 4), "way": way, "type": kind, "body": body}) + "\n")

    def send(self, kind, body):
        with self.mu:
            c = self.conn
            if not c:
                return
            f = kind.encode() + b"\0" + pack(body)
            try:
                c.sendall(struct.pack(">I", len(f)) + f)
            except OSError:
                self.conn = None

    def step(self):
        s, now = self.s, time.monotonic()
        dt, self.last = now - self.last, now
        turn = 1.5 if self.knots else 0  # degrees a second
        s["heading"] = (s["heading"] + turn * dt) % 360
        v, h = self.knots * 0.514444, math.radians(s["heading"])
        n, e = v * math.cos(h), v * math.sin(h)
        s["lat"] += n * dt / 111194.93
        s["lon"] += e * dt / (111194.93 * math.cos(math.radians(s["lat"])))
        s.update(vx=e, vz=-n, r=math.radians(turn), gs=v, bank=turn * 8, pitch=2.0 if v else 0, ground=0 if v else 1,
                 agl=s["elevation"] - 74 if v else 0, pressure_alt=s["elevation"] * 3.28084)
        self.send("SD", [float(s[f]) if f in REAL else bool(s[f]) if f in BOOL else s[f] for f in FIELDS])

    def fly(self):
        while True:
            time.sleep(1 / 40)
            if self.conn and not self.down:
                self.step()
            else:
                self.last = time.monotonic()

    def serve(self):
        while True:
            if self.down:
                time.sleep(0.1)
                continue
            srv = socket.socket()
            srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            srv.bind(("127.0.0.1", self.a.port))
            srv.listen(1)
            c, _ = srv.accept()
            srv.close()
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.note("--", "connected", [])
            data = b""
            with c:
                while True:
                    try:
                        more = c.recv(65536)
                    except OSError:
                        break
                    if not more:
                        break
                    data += more
                    while len(data) >= 4 and len(data) >= 4 + struct.unpack(">I", data[:4])[0]:
                        n = struct.unpack(">I", data[:4])[0]
                        kind, _, body = data[4:4 + n].partition(b"\0")
                        data = data[4 + n:]
                        self.got(c, kind.decode(), unpack(body)[0] if body else None)
            self.conn = None
            self.note("--", "gone", [])

    def got(self, c, kind, body):
        self.note("in", kind, body)
        if kind == "PV":
            self.conn = c
            self.send("PV", [self.a.version, 420, False, None, None, None])
            self.send("VC", [True])
        elif kind == "TH":
            self.send("TA", [])
        elif kind == "AP":
            self.send("PA", [body[0]])
        elif kind == "DP":
            self.send("PD", [body[0]])
        elif kind == "CF":
            self.s["com%d" % body[0]] = body[1]
        elif kind == "RX":
            self.s["rx%d" % body[0]] = int(body[1])
        elif kind == "TX" and body[1]:
            self.s["tx"] = 5 + body[0]
        elif kind == "TC":
            self.s["squawk"] = body[0]
        elif kind == "TM":
            self.s["xpdr"] = body[0]

    def command(self, line):
        w = line.split(None, 2)
        if w[0] == "set":
            v = w[2]
            self.s[w[1]] = v if w[1] in ("name", "icao") else float(v) if "." in v else int(v)
        elif w[0] == "place":
            lat, lon, ft = map(float, line.split()[1:4])
            self.s.update(lat=lat, lon=lon, elevation=ft / 3.28084)
        elif w[0] == "speed":
            self.knots = float(w[1])
        elif w[0] == "still":
            self.knots = 0.0
        elif w[0] == "send":
            self.send(w[1], json.loads(w[2]))
        elif w[0] == "drop":
            self.down = True
            with self.mu:
                if self.conn:
                    self.conn.shutdown(socket.SHUT_RDWR)
            time.sleep(3)
            self.down = False


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--port", type=int, default=53100)
    p.add_argument("--log")
    p.add_argument("--version", default="4.0.0-beta.9")
    s = Sim(p.parse_args())
    threading.Thread(target=s.serve, daemon=True).start()
    threading.Thread(target=s.fly, daemon=True).start()
    for line in sys.stdin:
        if line.strip() == "quit":
            break
        if line.strip() and not line.startswith("#"):
            s.command(line.strip())


main()
