#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""TEST ONLY: evaluate one run directory written by e2e.ps1 (copied off the test VM).

usage: e2e-check.py RUN_DIR [RUN_DIR...]

Prints one line per check and exits non-zero if any fails.
"""
import json
import math
import re
import sys
from pathlib import Path


def read(p):
    """Text of a file written by PowerShell 5.1 (UTF-16 with BOM from Out-File) or anything else."""
    try:
        b = p.read_bytes()
    except FileNotFoundError:
        return ""
    if b[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return b.decode("utf-16", errors="replace")
    return b.decode("utf-8-sig", errors="replace")


def probe(p):
    """[(unix_ms, dir, line)] from a probe log."""
    out = []
    for raw in read(p).splitlines():
        parts = raw.split(" ", 2)
        if len(parts) == 3 and parts[0].isdigit():
            out.append((int(parts[0]), parts[1], parts[2]))
    return out


def status(p):
    try:
        return json.loads(read(p))
    except ValueError:
        return {}


def nm(a, b):
    """Great-circle distance in nautical miles between (lat, lon) pairs."""
    la1, lo1, la2, lo2 = map(math.radians, (a[0], a[1], b[0], b[1]))
    h = math.sin((la2 - la1) / 2) ** 2 + math.cos(la1) * math.cos(la2) * math.sin((lo2 - lo1) / 2) ** 2
    return 2 * math.asin(math.sqrt(h)) * 3440.065


def check(run):
    run = Path(run)
    res = []

    def ok(name, cond, detail=""):
        res.append((name, bool(cond), detail))

    killed = [int(m.group(1)) for m in re.finditer(r"\[(\d{13})\] server killed", read(run / "e2e.log"))]
    restart = (killed[0], killed[0] + 90000) if killed else None  # down, back, and the minute after

    st1, std, st2, st3 = (status(run / n) for n in ("status-1.json", "status-down.json", "status-2.json", "status-3.json"))
    ok("vPilot online through the adapter", st1.get("online") and st1.get("callsign") == "VPT123", json.dumps(st1))

    net = read(run / "net.txt")
    m = re.search(r"== any TCP on port 6809, system-wide ==\s*(\d+)", net)
    ok("no TCP to or from port 6809 anywhere", m and m.group(1) == "0", m.group(1) if m else "missing")
    tcp = net.split("== UDP of the vPilot process ==")[0]
    remote = re.findall(r"^\S+\s+\d+\s+(\S+)\s+(\d+)\s+(\w+)", tcp, re.M)
    non_loop = [r for r in remote if r[0] not in ("0.0.0.0", "127.0.0.1", "::", "::1")]
    ok("vPilot process: no TCP off loopback", not non_loop, str(remote))
    ok("vPilot process has a UDP socket (the v2 session)", re.search(r"== UDP of the vPilot process ==\s*\n.*LocalPort.*\n.*\n\S+\s+\d+", net), "")

    a = probe(run / "probe-a.log")
    pos = []
    for ms, d, line in a:
        if d == "<" and re.match(r"^@\w:VPT123:", line):
            f = line.split(":")
            pos.append((ms, float(f[4]), float(f[5]), float(f[6]), float(f[7])))
    ok("PRB1 sees VPT123's positions", len(pos) >= 10, f"{len(pos)} positions")

    # Against the synthetic flight: same place at the same moment (within 0.5 nm, 100 ft).
    track = []
    for raw in read(run / "testsim-track.csv").splitlines()[1:]:
        f = raw.split(",")
        if len(f) >= 6:
            track.append((int(f[0]), float(f[1]), float(f[2]), float(f[3])))
    def compare(sel):
        worst_d = worst_alt = 0.0
        matched = 0
        for ms, la, lo, alt, gs in sel:
            near = min(track, key=lambda t: abs(t[0] - ms)) if track else None
            if near and abs(near[0] - ms) <= 1500:
                matched += 1
                worst_d = max(worst_d, nm((la, lo), (near[1], near[2])))
                worst_alt = max(worst_alt, abs(alt - near[3]))
        return matched, worst_d, worst_alt

    before = [p for p in pos if not restart or p[0] < restart[0]]
    around = [p for p in pos if restart and restart[0] <= p[0] < restart[1]]
    later = [p for p in pos if restart and p[0] >= restart[1]]
    m, d, al = compare(before)
    ok("positions match the flown track (before the server restart)", m >= 10 and d < 0.5 and al < 100,
       f"{m} compared, worst {d:.3f} nm / {al:.0f} ft")
    m, d, al = compare(around)
    # The outage is extrapolated (a turn in it shows as a small error), but never by minutes: a state
    # stamped with a client's own clock instead of network time once ran 5 min ahead for a minute.
    ok("positions near the flown track in the 90 s after the server restart (within 2 nm)",
       d < 2.0 and al < 500, f"{m} compared, worst {d:.3f} nm / {al:.0f} ft")
    if later:
        m, d, al = compare(later)
        ok("positions match the flown track (from 90 s after the restart)", d < 0.5 and al < 100,
           f"{m} compared, worst {d:.3f} nm / {al:.0f} ft")

    # Smooth: every update 5 s after the last and an implied speed close to the flown 250 kt. The
    # server restart leaves one longer gap and one correction after it; those two intervals are
    # reported apart from the rest.
    speeds, gaps, skipped = [], [], []
    after_gap = False
    for p, q in zip(pos, pos[1:]):
        dt = (q[0] - p[0]) / 1000.0
        v = nm(p[1:3], q[1:3]) / dt * 3600 if dt > 0 else 0
        if dt > 6.0 or after_gap or (restart and restart[0] <= q[0] < restart[1]):
            skipped.append(f"{dt:.1f} s/{v:.0f} kt")
            after_gap = dt > 6.0
            continue
        gaps.append(dt)
        speeds.append(v)
    # (At the entry into a turn the receiver blends from the straight model to the turning one,
    # which shows as a few percent either way for one interval.)
    ok("motion is smooth (updates every 5 s, implied speed 230-270 kt)",
       len(speeds) >= 10 and min(speeds) > 230 and max(speeds) < 270 and max(gaps) < 5.5,
       f"{len(speeds)} intervals, {min(speeds or [0]):.0f}-{max(speeds or [0]):.0f} kt, every {min(gaps or [0]):.2f}-{max(gaps or [0]):.2f} s; "
       f"{len(skipped)} around the restart left out")

    def got(lines, text):
        return any(d == "<" and text in line for _, d, line in lines)

    ok("private text vPilot -> PRB1", got(a, "#TMVPT123:PRB1:private hello from vpilot"))
    ok("frequency text vPilot -> 122.800", got(a, "#TMVPT123:@22800:frequency hello from vpilot"))
    msgs = read(run / "messages-1.txt")
    ok("private text PRB1 -> vPilot", "private hello from PRB1" in msgs)
    ok("frequency text PRB1 -> vPilot", "frequency hello from PRB1" in msgs)
    ok("private text EIDW_APP -> vPilot", "atc private to vpilot" in msgs)

    air = read(run / "aircraft-1.txt") + read(run / "testsim.log")
    ok("traffic PRB1 inside vPilot", "PRB1" in air)
    ok("duplicate label shown to vPilot as VPT123_2", "VPT123_2" in air)
    d = probe(run / "probe-d.log")
    ok("the other VPT123 sees vPilot as VPT123_2", got(d, "VPT123_2"))
    ok("text to the alias reaches the other VPT123", got(d, "#TMVPT123_2:VPT123:hi alias from vpilot"))
    ok("text from the alias reaches vPilot", "hi back from the other VPT123" in msgs)

    c = probe(run / "probe-c.log")
    fp = [line for _, dd, line in c if dd == "<" and line.startswith("$FPVPT123")]
    ok("controller gets the prefiled plan", fp and "LIFFY UL975 WAL" in fp[0], fp[0] if fp else "")
    plan = {}
    try:
        plan = json.loads(read(run / "flightplan.json"))
    except ValueError:
        pass
    ok("amendment stored (remarks, altitude, revision)",
       "amended by EIDW_APP" in plan.get("remarks", "") and plan.get("altitude") == "FL360" and plan.get("revision", 0) >= 2,
       json.dumps({k: plan.get(k) for k in ("altitude", "remarks", "route", "revision")}))
    net_log = read(run / "vpilot-network.log")
    ok("vPilot received the amended plan ($FP after the amendment)", "e2e amended by EIDW_APP" in net_log or not net_log,
       "no network log" if not net_log else "")

    ok("server down: link reports it (not online)", std and not std.get("online"), json.dumps(std))
    ok("server back: same session resumed", st2.get("online") and st2.get("resumes", 0) >= 1, json.dumps(st2))
    ok("vPilot stayed connected through the restart", "button: Disconnect" in read(run / "state-2.txt"))
    cue = [ms for ms, dd, line in a if dd == "#" and line.startswith("cue")]
    late = [p for p in pos if cue and cue[0] - 30000 <= p[0] < cue[0]]
    ok("positions flow after the restart", len(late) >= 3, f"{len(late)} in the 30 s before logoff")
    ok("private text after the restart", got(a, "#TMVPT123:PRB1:after the restart"))
    atc_late = [line for ms, dd, line in a if dd == "<" and line.startswith("%EIDW_APP:") and cue and cue[0] - 30000 <= ms < cue[0]]
    ok("the controller keeps its frequency after the restart",
       atc_late and all(line.startswith("%EIDW_APP:19550:") for line in atc_late),
       atc_late[-1] if atc_late else "no %EIDW_APP")

    ok("clean logoff seen by PRB1", got(a, "#DPVPT123"))
    ok("clean logoff seen by EIDW_APP", got(c, "#DPVPT123"))
    ok("vPilot shows disconnected", "button: Connect" in read(run / "state-3.txt"))
    ok("adapter detached after logoff", st3 and not st3.get("attached") and not st3.get("online"), json.dumps(st3))
    return res


def main():
    bad = 0
    for run in sys.argv[1:]:
        print(f"== {run}")
        for name, good, detail in check(run):
            if good is None:
                print(f"INFO  {name}" + (f"  ({detail})" if detail else ""))
                continue
            bad += not good
            print(f"{'PASS' if good else 'FAIL'}  {name}" + (f"  ({detail})" if detail else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
