#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Winds aloft as GRIB edition 2, for the tests of src/sweatbox/windgrib.c.

An invented atmosphere on a coarse grid, packed in each of the ways that are read, and
some files that have to be refused. This encoder knows nothing of the C code; it follows
the WMO's manual on codes (FM 92 GRIB edition 2). grib.tsv has

    file  NAME  BASE64                       a file
    at    NAME  HPA  LAT  LON  U  V  T       what the wind (m/s) and temperature (C) are there
    why   NAME  REASON                       it is refused, for this reason (SBX_GRIB_...)

    python3 tests/fixtures/sweatbox/wind/gen.py          # write it
    python3 tests/fixtures/sweatbox/wind/gen.py --check  # fail if anything would change
"""
import base64
import math
import os
import struct
import sys

PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "grib.tsv")
STEP = 15  # degrees between the points
NI, NJ = 360 // STEP, 180 // STEP + 1
U, V, T = "u", "v", "t"
LEVELS = (1000, 500, 200)


def air(what, hpa, lat, lon):
    """The invented atmosphere at a point of the grid."""
    a, o, k = math.radians(lat), math.radians(lon), (1100 - hpa) / 100
    if what == U:
        return round(4 * k * math.cos(a) + 6 * math.sin(3 * o) * math.cos(a), 1)
    if what == V:
        return round(-3 * k * math.sin(2 * o) * math.cos(a) - 2.5, 1)
    return round(288.0 - 6.1 * k - 20 * math.sin(a) ** 2 + math.cos(o), 1)


# ---- bits --------------------------------------------------------------------------------


class Bits:
    def __init__(self):
        self.s = []

    def put(self, v, n):
        assert 0 <= v < (1 << n) or (n == 0 and v == 0), (v, n)
        self.s.append(format(v, "0%db" % n) if n else "")

    def fill(self):
        n = sum(map(len, self.s)) % 8
        self.s.append("0" * (-n % 8))

    def bytes(self):
        self.fill()
        s = "".join(self.s)
        return bytes(int(s[i:i + 8], 2) for i in range(0, len(s), 8))


def signed(v, octets):
    return (abs(v) | ((1 << (8 * octets - 1)) if v < 0 else 0)).to_bytes(octets, "big")


def width(v):
    return v.bit_length()


# ---- packing: numbers with one decimal ---------------------------------------------------


def scaled(values, e=0):
    """Reference and whole numbers: value * 10 = reference + number * 2^e."""
    tens = [round(v * 10) for v in values]
    low = min(tens)
    assert all((t - low) % (1 << e) == 0 for t in tens)
    return float(low), [(t - low) >> e for t in tens]


def simple(values, e=0):
    ref, x = scaled(values, e)
    n = width(max(x))
    b = Bits()
    for v in x:
        b.put(v, n)
    return struct.pack(">IHf", len(x), 0, ref) + signed(e, 2) + signed(1, 2) + bytes([n, 0]), b.bytes()


def groups(values, order=0, octets=2, missing=0):
    """Templates 5.2 (order 0) and 5.3."""
    ref, x = scaled(values)
    first, least = x[:order], 0
    if order:
        d = x
        for _ in range(order):
            d = [b - a for a, b in zip(d, d[1:])]
        least = min(d)
        x = [0] * order + [v - least for v in d]
    sizes, at = [], 0
    while at < len(x):  # of changing length, as a real encoder makes them
        sizes.append(min(5 + 3 * (len(sizes) * 7 % 4), len(x) - at))
        at += sizes[-1]
    cut, at = [], 0
    for n in sizes:
        cut.append(x[at:at + n])
        at += n
    low = [min(g) for g in cut]
    wide = [width(max(g) - m) for g, m in zip(cut, low)]
    ref_bits, wide_low, len_low, step = width(max(low)), min(wide), min(sizes[:-1]), 3
    wide_bits = width(max(wide) - wide_low)
    len_bits = width(max((n - len_low) // step for n in sizes[:-1]))
    b = Bits()
    for v in first:
        b.put(v, 8 * octets)
    if order:
        b.put(int.from_bytes(signed(least, octets), "big"), 8 * octets)
    for v in low:
        b.put(v, ref_bits)
    b.fill()
    for v in wide:
        b.put(v - wide_low, wide_bits)
    b.fill()
    for n in sizes[:-1]:
        b.put((n - len_low) // step, len_bits)
    b.put(0, len_bits)  # the true length of the last one is in section 5
    b.fill()
    for g, m, w in zip(cut, low, wide):
        for v in g:
            b.put(v - m, w)
    head = struct.pack(">IHf", len(x), 3 if order else 2, ref) + signed(0, 2) + signed(1, 2) + bytes([ref_bits, 0])
    head += bytes([1, missing]) + b"\xff" * 8 + struct.pack(">IBBIBIB", len(cut), wide_low, wide_bits, len_low, step, sizes[-1], len_bits)
    return head + (bytes([order, octets]) if order else b""), b.bytes()


# ---- sections ------------------------------------------------------------------------------


def section(no, body):
    return struct.pack(">IB", len(body) + 5, no) + body


def grid(north_first=True, lon0=0, ni=NI, template=0):
    lat = 90 if north_first else -90
    m = 1000000
    return section(3, struct.pack(">BIBBH", 0, ni * NJ, 0, 0, template) + bytes([6]) + b"\0" * 15 + struct.pack(">IIII", ni, NJ, 0, 0xffffffff) +
                   signed(lat * m, 4) + struct.pack(">I", lon0 * m) + bytes([0x30]) + signed(-lat * m, 4) +
                   struct.pack(">I", (lon0 + (ni - 1) * STEP) % 360 * m) + struct.pack(">II", STEP * m, STEP * m) + bytes([0 if north_first else 0x40]))


def product(what, hpa, hours=12, surface=100, scale=0):
    cat, no = {U: (2, 2), V: (2, 3), T: (0, 0)}[what]
    value = hpa * 100 // 10 ** -scale if scale < 0 else hpa * 100 * 10 ** scale
    return section(4, struct.pack(">HHBBBBBHBBIB", 0, 0, cat, no, 2, 0, 96, 0, 0, 1, hours, surface) + signed(scale, 1) + struct.pack(">I", value) + b"\xff" * 6)


def data(packed, bitmap=255):
    return section(5, packed[0]) + section(6, bytes([bitmap])) + section(7, packed[1])


def message(body, discipline=0, day=(2026, 1, 1, 0)):
    y, mo, d, h = day
    one = section(1, struct.pack(">HHBBBHBBBBBBB", 7, 0, 2, 1, 1, y, mo, d, h, 0, 0, 0, 1))
    whole = one + body + b"7777"
    return b"GRIB\0\0" + bytes([discipline, 2]) + struct.pack(">Q", len(whole) + 16) + whole


def points(what, hpa, north_first=True, lon0=0, ni=NI):
    rows = range(90, -91, -STEP) if north_first else range(-90, 91, STEP)
    return [air(what, hpa, la, (lon0 + i * STEP) % 360) for la in rows for i in range(ni)]


def each(pack, levels=LEVELS, whats=(U, V, T)):
    return b"".join(message(grid() + product(w, l) + data(pack(points(w, l)))) for l in levels for w in whats)


# ---- the files -------------------------------------------------------------------------------


def files():
    good = {
        "second": each(lambda v: groups(v, 2)),
        "first": each(lambda v: groups(v, 1, 3)),
        "groups": each(groups),
        "simple": each(simple),
        # one message with all of it, the grid said once; from south to north, beginning in the west
        "one": message(grid(False, 180) + b"".join(product(w, l, scale=-2) + data(simple(points(w, l, False, 180))) for l in LEVELS for w in (U, V, T))),
        # and among other things: another discipline, another kind of level, a level that nobody asked for
        "others": message(grid() + product(U, 500) + data(simple(points(T, 500))), discipline=10) +
        message(grid() + product(U, 500, surface=103) + data(simple(points(T, 500)))) + each(simple, (1000, 975, 500, 200)),
        "no_temperature": each(simple, whats=(U, V)),
    }
    two = each(simple, (1000, 500))
    other = grid() + product(U, 200, 18) + data(simple(points(U, 200)))
    bad = {
        "nothing": (b"", "NOT"),
        "text": (b"<html>There is no such file here.</html>", "NOT"),
        "cut": (good["second"][:-100], "NOT"),
        "one_level": (each(simple, (500,)), "NO_WIND"),
        "only_temperature": (each(simple, whats=(T,)), "NO_WIND"),
        "bitmap": (message(grid() + product(U, 500) + data(simple(points(U, 500)), 0)), "PACKING"),
        "missing": (message(grid() + product(U, 500) + data(groups(points(U, 500), 2, missing=1))), "PACKING"),
        "jpeg": (message(grid() + product(U, 500) + data((struct.pack(">IHf", NI * NJ, 40, 0.0) + b"\0\0\0\1\x08\0\0\xff", b"\xff\x4f"))), "PACKING"),
        "region": (message(grid(ni=6) + product(U, 500) + data(simple(points(U, 500, ni=6)))), "REGION"),
        "lambert": (message(grid(template=30) + product(U, 500) + data(simple(points(U, 500)))), "REGION"),
        "two_times": (two + message(other), "TIMES"),
        "few_points": (message(grid() + product(U, 500) + data(simple(points(U, 500)[:-1]))), "DAMAGED"),
        "short": (message(grid() + product(U, 500) + data((simple(points(U, 500))[0], simple(points(U, 500))[1][:-9]))), "DAMAGED"),
        "no_time": (message(grid() + product(U, 500) + data(simple(points(U, 500))), day=(2026, 13, 1, 0)), "DAMAGED"),
    }
    return good, bad


def between(what, hpa, lat, lon):
    """Bilinear, on the grid of the file."""
    i, j = min(math.floor((lat + 90) / STEP), NJ - 2), math.floor(lon / STEP)
    y, x = (lat + 90) / STEP - i, lon / STEP - j
    c = [air(what, hpa, (i + a) * STEP - 90, (j + b) % NI * STEP) for a in (0, 1) for b in (0, 1)]
    return (c[0] * (1 - x) + c[1] * x) * (1 - y) + (c[2] * (1 - x) + c[3] * x) * y


def text():
    good, bad = files()
    out = ["# Written by gen.py."]
    for name, f in list(good.items()) + [(n, b[0]) for n, b in bad.items()]:
        out.append("file\t%s\t%s" % (name, base64.b64encode(f).decode()))
    for name in good:
        for hpa in LEVELS:
            for lat, lon in ((0, 0), (90, 0), (-90, 358), (54, 354), (-34, 152), (40, 286), (16, 180), (-2, 358)):
                t = "-" if name == "no_temperature" else "%.3f" % (between(T, hpa, lat, lon) - 273.15)
                out.append("at\t%s\t%d\t%d\t%d\t%.3f\t%.3f\t%s" % (name, hpa, lat, lon, between(U, hpa, lat, lon), between(V, hpa, lat, lon), t))
    for name, (_, why) in bad.items():
        out.append("why\t%s\t%s" % (name, why))
    return "\n".join(out) + "\n"


def main():
    new = text().encode("ascii")
    old = open(PATH, "rb").read() if os.path.exists(PATH) else None
    if old == new:
        return 0
    if "--check" in sys.argv:
        print("would change: " + PATH)
        return 1
    with open(PATH, "wb") as f:
        f.write(new)
    return 0


if __name__ == "__main__":
    sys.exit(main())
