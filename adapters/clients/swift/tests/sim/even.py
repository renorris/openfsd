#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""even.py DIR: even flight, what the other pilot sees of swift (seen.csv) and what swift writes of the other (written.csv), against the true track:
between two updates an aircraft must neither run ahead, nor drift sideways, nor climb. Ends of the parts: the lines "the axes" in events.txt."""
import csv, os, statistics as st, sys
d = sys.argv[1]; t0 = float(open(d + '/t0.txt').read())
cuts, names = [0], ['whole flight']
if 'the axes belong' in open(d + '/events.txt').read():
    cuts, names = [40, 100, 150, 182, 232], ['axes here, west', '1 deg east, west', '1 deg east, turn', '1 deg east, north', '0.5 deg north, north']
for name in ('seen', 'simc-written', 'written'):
    if not os.path.exists(f'{d}/{name}.csv'): continue
    rows = [[float(x) for x in r] for r in csv.reader(open(f'{d}/{name}.csv')) if len(r) == 7]
    print('==', name, len(rows))
    for i, c in enumerate(cuts if name == 'seen' else cuts[:1]):
        end = (cuts + [285])[i + 1] if name == 'seen' else 1e9
        rs = [r for r in rows if max(c, rows[0][0] - t0) + 6 < r[0] - t0 < end]
        if len(rs) < 50: continue
        q = lambda k: sorted(r[k] for r in rs)
        def span(k): v = q(k); return f'{v[len(v) // 50]:+.2f} to {v[-len(v) // 50 - 1]:+.2f} m'
        step = sorted(abs(b[1] - a[1]) + abs(b[2] - a[2]) + abs(b[3] - a[3]) for a, b in zip(rs, rs[1:]) if b[0] - a[0] < .06)
        print(f'  {names[i] if name == "seen" else "whole flight":20} {len(rs):5} looks, 96 % within: along {span(1)}, sideways {span(2)}, height {span(3)}; steps: 99 % below {step[-len(step) // 100 - 1]:.2f} m, largest {step[-1]:.2f} m')
