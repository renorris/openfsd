#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""steps.py DIR: what the other pilot sees of swift's aircraft (seen.csv) between two events of a run: jumps, pause, twice the rate."""
import csv, re, sys
d = sys.argv[1]; t0 = float(open(d + '/t0.txt').read()); ev = [(0.0, 'start')]
for line in open(d + '/events.txt', errors='replace'):
    m = re.match(r"([\d.]+) (swift's (?:aircraft is put|simulator:).*|the other pilot's aircraft is put.*|.* is shown at its new place.*|pilot loses.*)", line)
    if m: ev.append((float(m[1]), m[2].strip()))
rows = [[float(x) for x in r] for r in csv.reader(open(d + '/seen.csv')) if len(r) == 7]
for i, (t, what) in enumerate(ev):
    end = ev[i + 1][0] if i + 1 < len(ev) else 1e9
    if 'is shown' in what or 'loses' in what: print(f'{t:7.2f}   {what}'); continue
    end = next((e[0] for e in ev[i + 1:] if 'is shown' not in e[1]), 1e9)
    rs = [(r[0] - t0 - t, max(abs(r[1]), abs(r[2]), abs(r[3])), r) for r in rows if t <= r[0] - t0 < end]
    if not rs: print(f'{t:7.2f} {what}: nothing seen'); continue
    bad = [x for x in rs if x[1] > 5]; late = [x for x in rs if x[0] > 3] or rs
    q = lambda k: sorted(x[2][k] for x in late)
    span = lambda k: (lambda v: f'{v[len(v) // 50]:+.2f} to {v[-len(v) // 50 - 1]:+.2f}')(q(k))
    print(f'{t:7.2f} {what}: more than 5 m wrong until {bad[-1][0]:.2f} s after it, at most {max(x[1] for x in rs):.1f} m; from 3 s on, 96 % within: along {span(1)}, sideways {span(2)}, height {span(3)} m' if bad else
          f'{t:7.2f} {what}: never more than {max(x[1] for x in rs):.2f} m wrong; from 3 s on, 96 % within: along {span(1)}, sideways {span(2)}, height {span(3)} m')
