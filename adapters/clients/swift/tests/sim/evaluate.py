#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""evaluate.py DIR: written.csv and seen.csv of simtest, by phase of the flight. Is the lag along the track constant?"""
import csv, math, statistics as st, sys
GS = 128.6  # m/s
def phase(t):
    c = t % 120
    for a, b, n in ((0, 20, 'straight'), (20, 54, 'turn 3 deg/s'), (54, 58, 'straight'), (58, 79, 'climb 2000 ft/min'),
                    (79, 84, 'straight'), (84, 104, 'rolling +-25 deg'), (104, 120, 'straight')):
        if a <= c < b: return n
events = [l.split(' ', 1) for l in open(sys.argv[1] + '/events.txt')]
import os
for name in ('written', 'shown', 'seen', 'simc-written', 'simc-shown'):
    if not os.path.exists(f'{sys.argv[1]}/{name}.csv'): continue
    rows = [[float(x) for x in r] for r in csv.reader(open(f'{sys.argv[1]}/{name}.csv')) if len(r) == 7]
    t0 = float(sys.argv[2]) if len(sys.argv) > 2 else rows[0][0]
    print(f'== {name}: {len(rows)} rows, {len(rows) / (rows[-1][0] - rows[0][0]):.1f} a second')
    gaps = [b[0] - a[0] for a, b in zip(rows, rows[1:])]
    print('  time between two: ' + ', '.join(f'{lo}-{hi} ms: {sum(lo <= g * 1000 < hi for g in gaps) * 100 / len(gaps):.0f} %' for lo, hi in ((0, 15), (15, 25), (25, 35), (35, 45), (45, 65), (65, 9999))))
    by = {}
    for r in rows: by.setdefault(phase(r[0] - t0), []).append(r)
    for p, rs in by.items():
        lag = [-r[1] / GS * 1000 for r in rs]
        q = sorted(lag)
        step = [abs(b[1] - a[1]) for a, b in zip(rs, rs[1:]) if b[0] - a[0] < 0.1]
        print(f'  {p:18} {len(rs):5}  lag ms: median {st.median(lag):5.1f}, 5 % {q[len(q) // 20]:5.1f}, 95 % {q[-len(q) // 20]:5.1f}; '
              f'across max {max(abs(r[2]) for r in rs):.2f} m; alt {st.mean(r[3] for r in rs):+.2f} m, spread {max(r[3] for r in rs) - min(r[3] for r in rs):.2f}; '
              f'hdg max {max(abs(r[4]) for r in rs):.2f}, bank max {max(abs(r[6]) for r in rs):.2f} deg; step max {max(step):.2f} m')
