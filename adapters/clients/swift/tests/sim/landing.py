#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""landing.py DIR [LOWER]: how high swift shows a landing aircraft whose scenery has the runway LOWER m (18) lower than ours; -18: higher."""
import csv, sys
rows = [[float(x) for x in r] for r in csv.reader(open(sys.argv[1] + '/written.csv')) if len(r) == 7]
L = float(sys.argv[2]) if len(sys.argv) > 2 else 18.0
t0 = float(open(sys.argv[1] + '/t0.txt').read())
def ramp(t, a, b):
    return min(1, max(0, (t - a) / (b - a)))
H = [366.9]
def make():
    for i in range(1, 30000):
        t = i / 100; H.append(H[-1] - 3.669 * (ramp(t, 60, 63) - ramp(t, 160, 163)) / 100)
make()
def height(t): return max(0, H[min(len(H) - 1, max(0, int(t * 100)))])   # of the wheels above its runway, m
worst = (0, 0); last = None; touch = None; nxt = -1; seen = []; asked = None
for r in rows:
    t = r[0] - t0; h = height(t)
    # written: its true altitude (its runway is L m below ours) + r[3], so above our runway:
    above = h - L + r[3]; want = h - L + L * max(0, 1 - (h + 2.5) / 152.4)
    if t > 45:
        seen.append((t, h, above, want))
        if last and r[0] - last[0] < .1: worst = max(worst, (abs(r[3] - last[3]), t))
        if asked is None and above + 2.5 < 76.2: asked = t   # MSFS and P3D say our ground from 250 ft down
    last = r
    if t >= nxt:
        nxt = t + 8; print(f'{t:6.1f} s  wheels {h:6.1f} m above its runway; swift puts them {above:7.2f} m above ours (wanted {want:7.2f})')
    if t >= 163 and touch is None: touch = above
print(f'its runway is {L:+.0f} m below ours. At touchdown the wheels are {touch:+.2f} m from our runway; afterwards at most {max(abs(x[2]) for x in seen if x[0] > 170):.2f} m')
big = max((abs(x[2] - x[3]), x[0]) for x in seen); low = min((x[2], x[0]) for x in seen); late = min((x[2], x[0]) for x in seen if x[0] >= asked)
print(f'largest difference from what was wanted: {big[0]:.2f} m at {big[1]:.0f} s; largest step of the correction between two writes: {worst[0]:.3f} m at {worst[1]:.0f} s')
print(f'lower than 250 ft above our ground from {asked:.0f} s on; lowest wheels after that: {late[0]:+.2f} m from our runway at {late[1]:.0f} s')
print('PASS' if late[0] > -.1 and worst[0] < 1 else 'FAIL', '(wanted: never below our runway after the first answer, no step over 1 m)')
