#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Independent reference for VHF radio paths (src/radio/path.h): free space, the
# diffraction of ITU-R P.526-16 sections 3.2, 4.1 and 4.5 (delta-Bullington),
# and the link budget, written from the Recommendation and the header, not from
# src/radio/*.c. Writes path.tsv next to this file; --check compares instead
# (exit 1 on a difference). Python 3 standard library only.
import math
import os
import sys

R = 6371000.0                    # the sphere of v2/motion.h
AE = R * 4 / 3                   # effective earth radius
C = 299792458.0
LAND, SEA = (22.0, 0.003), (80.0, 5.0)
# (66) of P.526 is Lba + max(Lsph - Lbs, 0). Here it is without the max, so that a smooth
# earth costs what 3.2 says: with it, the empirical term of (57), made for paths between
# masts, adds up to 18 dB at the horizon of two high aircraft, where the exact residue
# series of the sphere agrees with 3.2. True: the Recommendation to the letter.
ITU_MAX = False

# The budget: power dBm, antenna and line dB, noise figure dB, bandwidth Hz.
AIR, GROUND = (44.0, 0.0, 2.0), (47.0, 0.0, 0.0)
NF, BW = 10.0, 6000.0
DEPTH = 0.30       # the tone with the power of average speech that peaks at 85 % (21 % RMS)

def db(x): return 10 * math.log10(x)
def undb(x): return 10 ** (x / 10)

# ---- ITU-R P.526-16 ----
def J(v): return 6.9 + 20 * math.log10(math.sqrt((v - 0.1) ** 2 + 1) + v - 0.1) if v > -0.78 else 0.0        # (31)

def bullington(p, d, ht, hr, lam):
    """4.5.1; p: inner profile points (distance, height), metres"""
    if not p: return 0.0
    b = [(s, h + s * (d - s) / (2 * AE)) for s, h in p]
    stim = max((h - ht) / s for s, h in b)                                                                    # (49)
    if stim < (hr - ht) / d:
        v = max((h - (ht * (d - s) + hr * s) / d) * math.sqrt(2 * d / (lam * s * (d - s))) for s, h in b)     # (51)
    else:
        srim = max((h - hr) / (d - s) for s, h in b)                                                          # (53)
        x = min(max((hr - ht + srim * d) / (stim + srim), d * 1e-6), d * (1 - 1e-6))                          # (54)
        v = (ht + stim * x - (ht * (d - x) + hr * x) / d) * math.sqrt(2 * d / (lam * x * (d - x)))            # (55)
    luc = J(v)
    return luc + (1 - math.exp(-luc / 6)) * (10 + 0.02 * d / 1000)                                            # (57)

def first_term(ae, d, h1, h2, f, ground):
    eps, sigma = ground; a, k, m = ae / 1000, d / 1000, f / 1e6; s = 18000 * sigma / m
    K = 0.36 * (a * m) ** (-1 / 3) * ((eps - 1) ** 2 + s * s) ** -0.25 * math.sqrt(eps * eps + s * s)         # (11a)(12a)
    beta = (1 + 1.6 * K ** 2 + 0.67 * K ** 4) / (1 + 4.5 * K ** 2 + 1.53 * K ** 4)                            # (16)
    x = 2.188 * beta * m ** (1 / 3) * a ** (-2 / 3) * k                                                       # (14a)
    F = 11 + 10 * math.log10(x) - 17.6 * x if x >= 1.6 else -20 * math.log10(x) - 5.6488 * x ** 1.425         # (17)
    def G(h):
        B = beta * beta * 9.575e-3 * m ** (2 / 3) * a ** (-1 / 3) * h                                         # (15a)(18b)
        g = 17.6 * math.sqrt(B - 1.1) - 5 * math.log10(B - 1.1) - 8 if B > 2 else 20 * math.log10(B + 0.1 * B ** 3)
        return max(g, 2 + 20 * math.log10(K))
    return -(F + G(h1) + G(h2))                                                                               # (13)

def sphere(d, h1, h2, f, ground):
    """3.2; heights are at least 1 m, at 0 the formulas divide by zero"""
    h1, h2, lam = max(h1, 1.0), max(h2, 1.0), C / f; q = math.sqrt(h1) + math.sqrt(h2)
    if d >= math.sqrt(2 * AE) * q: return first_term(AE, d, h1, h2, f, ground)                                # (21)
    c = (h1 - h2) / (h1 + h2); m = d * d / (4 * AE * (h1 + h2))
    w = 1.5 * c * math.sqrt(3 * m / (m + 1) ** 3)
    b = 2 * math.sqrt((m + 1) / (3 * m)) * math.cos(math.pi / 3 + math.acos(min(max(w, -1), 1)) / 3)          # (22c)
    d1 = d / 2 * (1 + b); d2 = d - d1
    h = ((h1 - d1 * d1 / (2 * AE)) * d2 + (h2 - d2 * d2 / (2 * AE)) * d1) / d                                 # (22)
    need = 0.552 * math.sqrt(d1 * d2 * lam / d)                                                               # (23)
    if h > need: return 0.0
    a = first_term(0.5 * (d / q) ** 2, d, h1, h2, f, ground)                                                  # (24)
    return (1 - h / need) * a if a > 0 else 0.0                                                               # (25)

def diffraction(p, d, ht, hr, f, ground, skip=0.0):
    """4.5.2; p: the whole profile, the ground under both ends included. skip: metres next to each end that
    the edge search leaves out."""
    lam = C / f; q = [(s, h) for s, h in p[1:-1] if s >= skip and d - s >= skip]
    lba = bullington(q, d, ht, hr, lam); v1 = v2 = 0.0
    for (s0, h0), (s1, h1) in zip(p, p[1:]):
        v1 += (s1 - s0) * (h1 + h0); v2 += (s1 - s0) * (h1 * (2 * s1 + s0) + h0 * (s1 + 2 * s0))              # (58)(59)
    a, b = (2 * v1 * d - v2) / d ** 2, (v2 - v1 * d) / d ** 2                                                 # (60)
    ob = [(h - (ht * (d - s) + hr * s) / d, s) for s, h in q]; top = max(o for o, s in ob) if ob else 0.0      # (61)
    if top > 0:
        at, ar = max(o / s for o, s in ob), max(o / (d - s) for o, s in ob)
        a -= top * at / (at + ar); b -= top * ar / (at + ar)                                                  # (62)
    te, re = ht - min(a, p[0][1]), hr - min(b, p[-1][1])                                                      # (63)(64)
    lbs = bullington([(s, 0.0) for s, h in p[1:-1]], d, te, re, lam); lsph = sphere(d, te, re, f, ground)
    return max(lba + (max(lsph - lbs, 0.0) if ITU_MAX else lsph - lbs), 0.0)                                  # (66)

# ---- the budget ----
def snr(loss, tx, rx, height, f):
    """height: the receiver's above the ground below it, metres"""
    m = f / 1e6; man, galaxy = undb(67.2 - 27.7 * math.log10(m)), undb(52 - 23 * math.log10(m))               # P.372 table 1
    if rx is AIR and height > 10: man *= math.log(1 + (1e4 / height) ** 2) / math.log(1 + 1e6)
    noise = -173.98 + db(BW) + db(man + galaxy - 1 + undb(rx[2] + NF))
    return tx[0] + tx[1] - tx[2] - loss + rx[1] - noise + 20 * math.log10(DEPTH)

# ---- places: 32-bit binary angles, exact cells ----
def ang(lat, lon): return round((lat + 90) * 2 ** 32 / 360), round(lon * 2 ** 32 / 360) % 2 ** 32
def vec(p): a, o = p[0] * 2 * math.pi / 2 ** 32 - math.pi / 2, p[1] * 2 * math.pi / 2 ** 32; return math.cos(a) * math.cos(o), math.cos(a) * math.sin(o), math.sin(a)
def angle(p, q):
    a, b = vec(p), vec(q); x = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    return math.atan2(math.sqrt(sum(i * i for i in x)), sum(i * j for i, j in zip(a, b)))
def slant(w, h1, h2): r1, r2 = R + h1, R + h2; return math.sqrt((r1 - r2) ** 2 + 4 * r1 * r2 * math.sin(w / 2) ** 2)

def boxes_height(boxes, row, col): return max([h for r0, r1, c0, c1, h in boxes if r0 <= row <= r1 and (c0 <= col <= c1 if c0 <= c1 else col >= c0 or col <= c1)] or [0])

def profile(p, q, w, bits, boxes, how):
    """The cells the great circle crosses, as points: the 'mid', 'near' or 'far' end of each crossing, or 'edges'
    (a cell is flat-topped: both of its ends and points between)."""
    d = R * w; a, b = vec(p), vec(q); n = max(int(d / 25), 200); runs = []; sh = 32 - bits
    for i in range(n + 1):
        t = i / n; u, v = math.sin((1 - t) * w) / math.sin(w), math.sin(t * w) / math.sin(w)
        x, y, z = (u * a[k] + v * b[k] for k in range(3))
        la = int((math.atan2(z, math.hypot(x, y)) + math.pi / 2) / (2 * math.pi) * 2 ** 32); lo = int(math.atan2(y, x) / (2 * math.pi) * 2 ** 32) % 2 ** 32
        c = (la >> sh, lo >> sh)
        if runs and runs[-1][0] == c: runs[-1][2] = t * d
        else: runs.append([c, t * d, t * d])
    out = [(0.0, boxes_height(boxes, *runs[0][0]))]
    for c, s0, s1 in runs:
        h = boxes_height(boxes, *c)
        for s in ([{'mid': (s0 + s1) / 2, 'near': s0, 'far': s1}[how]] if how != 'edges' else [s0, (3 * s0 + s1) / 4, (s0 + s1) / 2, (s0 + 3 * s1) / 4, s1]):
            if out[-1][0] < s < d: out.append((s, h))
    return out + [(d, boxes_height(boxes, *runs[-1][0]))]

def flat(d): n = 3000; return [(d * i / n, 0.0) for i in range(n + 1)]

NM, FT = 1852.0, 0.3048
ROWS = []
def case(name, p, h1, k1, q, h2, k2, f=125000000, bits=0, boxes=()):
    p, q = ang(*p), ang(*q); a1, a2 = round(h1 * 100), round(h2 * 100); h1, h2 = a1 / 100, a2 / 100
    w = angle(p, q); d = R * w; fs = 20 * math.log10(4 * math.pi * max(slant(w, h1, h2), 1.0) * f / C)
    if d < 1: smooth = {0.0}
    else: smooth = {diffraction(flat(d), d, h1, h2, f, g) for g in (LAND, SEA)}
    s0 = diffraction(flat(d), d, h1, h2, f, LAND) if d >= 1 else 0.0; g1 = g2 = 0.0
    if bits:
        ways = [(how, skip, g) for how in ('mid', 'near', 'far', 'edges') for skip in (0.0, 1300.0, 2600.0) for g in (LAND, SEA)]
        ps = {how: profile(p, q, w, bits, boxes, how) for how in ('mid', 'near', 'far', 'edges')}; g1, g2 = ps['mid'][0][1], ps['mid'][-1][1]
        L = [diffraction(ps[how], d, h1, h2, f, g, skip) for how, skip, g in ways]
        T = [max(l - s0, 0) for l in L]
    else: L, T = sorted(smooth), [0.0]
    loss, terr = (min(L) + max(L)) / 2, (min(T) + max(T)) / 2
    tol, ttol = (max(L) - min(L)) / 2 + 0.5, (max(T) - min(T)) / 2 + (0.8 if bits else 0.05)
    kinds = {'g': GROUND, 'a': AIR}; o = []
    for t, r, hr in ((k1, k2, h2 - g2), (k2, k1, h1 - g1)):
        s = snr(fs + loss, kinds[t], kinds[r], hr, f); base = snr(fs + s0, kinds[t], kinds[r], hr, f); e = tol + 0.3
        q_ = lambda x: 0 if x < 6 else min(255, round(26 + (x - 6) * 229 / 34))
        why = 'heard' if s - e >= 6 else 'any' if s + e >= 6 else 'terrain' if base - e >= 6 else 'far' if base + e < 6 else 'any'
        o.append((f'{s:.2f}', q_(s - e), q_(s + e), why))
    ROWS.append([name, p[0], p[1], a1, k1, q[0], q[1], a2, k2, f, bits, ';'.join(','.join(map(str, b)) for b in boxes) or '-', round(d * 100), f'{fs + loss:.2f}', f'{tol:.2f}',
                 f'{terr:.2f}', f'{ttol:.2f}', *o[0][:1], *o[1][:1], f'{tol + 0.3:.2f}', *o[0][1:], *o[1][1:]])

def north(p, m): return p[0] + math.degrees(m / R), p[1]
def east(p, m): return p[0], p[1] + math.degrees(m / R)          # along the equator only

DUB = (53.42, -6.27)
# a smooth earth
case('overhead', DUB, 95, 'g', DUB, 3048, 'a')
case('same-field-1km', DUB, 95, 'g', north(DUB, 1000), 90, 'a')
for n in (5, 60, 110, 130, 150, 170): case(f'mast10-fl100-{n}nm', DUB, 10, 'g', north(DUB, n * NM), 10000 * FT, 'a')
for n in (100, 200, 230, 250, 270, 300): case(f'mast30-fl350-{n}nm', DUB, 30, 'g', north(DUB, n * NM), 35000 * FT, 'a')
for n in (200, 400, 440, 455, 465, 480, 520): case(f'fl350-fl350-{n}nm', DUB, 35000 * FT, 'a', north(DUB, n * NM), 35000 * FT, 'a')
for n in (20, 80, 110): case(f'1000ft-1000ft-{n}nm', DUB, 1000 * FT, 'a', north(DUB, n * NM), 1000 * FT, 'a')
for n in (5, 12, 30): case(f'mast15-mast15-{n}nm', DUB, 15, 'g', north(DUB, n * NM), 15, 'g')
case('over-the-pole', (88.5, 30.0), 9000, 'a', (88.5, -150.0), 11000, 'a')
case('antimeridian', (0.0, 179.0), 30, 'g', (0.0, -179.5), 8000, 'a')
case('southern', (-33.95, 151.18), 60, 'g', (-35.4, 149.2), 6000, 'a')
for f in (118000000, 136975000, 243000000): case(f'mast20-fl200-185nm-{f // 1000}khz', DUB, 20, 'g', north(DUB, 185 * NM), 20000 * FT, 'a', f)

# analytic terrain, in cells of a grid of 2^15 columns; everything not named is 0 m
B = 15; ALL = (0, 2 ** B - 1)
def row(p, m): return ang(*north(p, m))[0] >> (32 - B)
def col(p, m): return ang(*east(p, m))[1] >> (32 - B)
def ridge(p, m, h, cells=1): r = row(p, m); return (r, r + cells - 1, *ALL, h)
S0 = (46.0, 11.0); E0 = (0.0, 20.0)
case('ridge-below-sight', S0, 1500, 'a', north(S0, 100e3), 1500, 'a', bits=B, boxes=[ridge(S0, 50e3, 600)])
case('ridge-grazing', S0, 1000, 'a', north(S0, 100e3), 1000, 'a', bits=B, boxes=[ridge(S0, 50e3, 850)])
case('ridge-1000m-over', S0, 500, 'a', north(S0, 100e3), 500, 'a', bits=B, boxes=[ridge(S0, 50e3, 1500)])
case('ridge-near-ground-end', S0, 30, 'g', north(S0, 80e3), 3000, 'a', bits=B, boxes=[ridge(S0, 8e3, 900)])
case('ridge-same-from-fl350', S0, 30, 'g', north(S0, 80e3), 35000 * FT, 'a', bits=B, boxes=[ridge(S0, 8e3, 900)])
case('ridge-3000m-ground-ground', S0, 30, 'g', north(S0, 40e3), 30, 'g', bits=B, boxes=[ridge(S0, 20e3, 3000)])
case('two-ridges', S0, 60, 'g', north(S0, 120e3), 1500, 'a', bits=B, boxes=[ridge(S0, 30e3, 1200), ridge(S0, 80e3, 1800)])
case('two-ridges-one-hidden', S0, 60, 'g', north(S0, 120e3), 1500, 'a', bits=B, boxes=[ridge(S0, 30e3, 1800), ridge(S0, 60e3, 700)])
case('massif-30km', S0, 60, 'g', north(S0, 150e3), 4000, 'a', bits=B, boxes=[ridge(S0, 50e3, 2000, 25)])
P1 = [(row(S0, -60e3), row(S0, 200e3), *ALL, 1500)]
case('plateau-masts-15km', S0, 1530, 'g', north(S0, 15e3), 1530, 'g', bits=B, boxes=P1)
case('plateau-masts-60km', S0, 1530, 'g', north(S0, 60e3), 1530, 'g', bits=B, boxes=P1)
case('plateau-mast-aircraft', S0, 1530, 'g', north(S0, 140e3), 4000, 'a', bits=B, boxes=P1)
case('plateau-edge', S0, 1530, 'g', north(S0, 90e3), 300, 'a', bits=B, boxes=[(row(S0, -60e3), row(S0, 20e3), *ALL, 1500)])
c = col(E0, 45e3); case('ridge-eastward', E0, 40, 'g', east(E0, 90e3), 2500, 'a', bits=B, boxes=[(*ALL, c, c, 1400)])
W0 = (0.0, 179.6); c = col(W0, 44.48e3 + 9e3); case('ridge-past-antimeridian', W0, 40, 'g', east(W0, 90e3), 2500, 'a', bits=B, boxes=[(*ALL, c, c, 1400)])

HEAD = '''# VHF radio paths (src/radio/path.h): free space, ITU-R P.526-16 delta-Bullington, the link budget.
# Written by gen.py, an independent reference, not by src/radio/*.c. Tab separated.
#  1 name
#  2-5 first end: lat, lon (32-bit binary angles of v2/motion.h, decimal), altitude cm, g (ground station) or a (aircraft)
#  6-9 second end, the same
#  10 frequency, Hz
#  11 bits of the terrain grid; 0: no terrain (NULL), a smooth earth
#  12 terrain: boxes "row0,row1,col0,col1,metres" separated by ";", rows from the south pole and columns from
#     longitude 0 of a grid of 2^bits columns, ends included. Every other cell is 0 m; "-": none
#  13 distance along the ground, cm (tolerance: 1 m and 1e-6 of it)
#  14-15 loss_db of the path either way, and its tolerance
#  16-17 terrain_db, and its tolerance
#  18-19 snr_db at the second end from the first, and at the first from the second
#  20 the tolerance of both
#  21-23 the quality byte at the second end, least and most, and why: heard, far, terrain, or any (within the
#     tolerance of the edge); 24-26 the same at the first end. Quality is for a closed squelch.
# The tolerances span what the header leaves open: a cell counted at one point of its crossing, wherever, or as
# flat-topped from edge to edge, up to two cells ignored next to each end, the ground constants of land or of sea; and 0.5 dB
# (0.8 for the SNR) besides. The SNR is of average speech, a 30 % tone, and linear in dB below the carrier's.
# A detector that models its threshold differs below 0 dB, where nothing is heard: compare only the sign there. Masts are 10 m or more above the ground everywhere.
'''
text = HEAD + ''.join('\t'.join(map(str, r)) + '\n' for r in ROWS)
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'path.tsv')
if '--check' in sys.argv[1:]:
    with open(path, encoding='ascii') as f: same = f.read() == text
    if not same: print('path.tsv differs from what gen.py writes', file=sys.stderr)
    sys.exit(0 if same else 1)
with open(path, 'w', encoding='ascii', newline='\n') as f: f.write(text)
print(len(ROWS), 'paths')
