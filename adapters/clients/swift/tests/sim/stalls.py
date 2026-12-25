#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""stalls.py DIR: DIR/stalls.txt (stall FROM TO, ms) and DIR/jump: what the other pilot sees of swift's aircraft around each stall, and every step over 5 m."""
import csv, sys
b = sys.argv[1]; d = b + '/jump'; t0 = float(open(d + '/t0.txt').read())
load = lambda f: [[float(x) for x in r] for r in csv.reader(open(d + '/' + f)) if len(r) == 7]
R, W = load('seen.csv'), load('written.csv'); ts = [r[0] - t0 for r in W]
print('swift held up (writes more than 60 ms apart):', [(round(a, 2), round(1000 * (c - a))) for a, c in zip(ts, ts[1:]) if c - a > .06])
print('steps over 5 m along:', [(round(x[0] - t0, 2), round(a[1], 1), round(x[1], 1)) for a, x in zip(R, R[1:]) if abs(x[1] - a[1]) > 5])
for l in open(b + '/stalls.txt'):
    _, a, c = l.split(); a = int(a) / 1000 - t0; c = int(c) / 1000 - t0; xs = [r[1] for r in R if a - .5 < r[0] - t0 < c + 1.5]
    print(f'stall at {a:.2f} s for {1000 * (c - a):.0f} ms: along {min(xs):.2f} to {max(xs):.2f} m' if xs else f'stall at {a:.2f} s: nothing seen')
