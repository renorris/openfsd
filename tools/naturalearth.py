#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Pack Natural Earth coastlines and land borders for the GUI client's map.

    python3 tools/naturalearth.py DIR third_party/naturalearth/geo.bin

DIR holds the six shapefiles (.shp only) of Natural Earth v5.1.2 listed in
SOURCES; their SHA-256 is checked so the output is reproducible. See
third_party/naturalearth/README.md for where to get them.

Output (read by src/gui/geo.c; every integer a LEB128 varint):

    magic    8 bytes "OFGEO1\\n\\0"
    quant    units per degree (100000)
    nsets
    per set: level (0 = 1:110m, 1 = 1:50m, 2 = 1:10m), kind (0 coastline,
             1 land border), nlines
    per line: npts, then per point zigzag(lat - prev lat), zigzag(lon - prev
             lon) in units, the first relative to (0, 0)

Segments longer than MAX_STEP_DEG are split with points along the straight
line in latitude and longitude, so a long border along a parallel stays on
it when the map draws chords on a globe.
"""
import hashlib
import math
import os
import struct
import sys

QUANT = 100000
MAX_STEP_DEG = 0.25
SOURCES = [
    # (level, kind, file, sha256)
    (0, 0, "ne_110m_coastline.shp", "a1f8285d0e0a4858392cd78fc74fa3ee4cd9088947cf6e3693729dc852d70b60"),
    (0, 1, "ne_110m_admin_0_boundary_lines_land.shp", "d19f784f92626816c064f878571f61bc43ec7bfc407666ce6a450d6e757afff0"),
    (1, 0, "ne_50m_coastline.shp", "797d675af9613f80b51ab6049fa32e589974d7a97c6497ca56772965f179ed26"),
    (1, 1, "ne_50m_admin_0_boundary_lines_land.shp", "16950c1695e39b2721f0c19ecd3b4be6a13565c6c8cbe61b2b834694984a9c40"),
    (2, 0, "ne_10m_coastline.shp", "459a4a97c09db19aadf5244026612de9d43748be27f83a360242b99f7fabb3c1"),
    (2, 1, "ne_10m_admin_0_boundary_lines_land.shp", "b6811b9e2f6ed40b31622e6d261210c5e6afded9b7ad71977d3658293f56373f"),
]


def read_lines(data):
    """Polylines of a shapefile as lists of (lat, lon) degrees."""
    if len(data) < 100 or struct.unpack(">i", data[0:4])[0] != 9994:
        raise ValueError("not a shapefile")
    off, lines = 100, []
    while off + 8 <= len(data):
        _, clen = struct.unpack(">ii", data[off:off + 8])
        off += 8
        rec = data[off:off + clen * 2]
        off += clen * 2
        shape = struct.unpack("<i", rec[0:4])[0]
        if shape == 0:
            continue
        if shape not in (3, 13, 23):
            raise ValueError("shape type %d is not a polyline" % shape)
        nparts, npts = struct.unpack("<ii", rec[36:44])
        parts = list(struct.unpack("<%di" % nparts, rec[44:44 + 4 * nparts])) + [npts]
        p0 = 44 + 4 * nparts
        xy = struct.unpack("<%dd" % (2 * npts), rec[p0:p0 + 16 * npts])
        for a, b in zip(parts, parts[1:]):
            if b - a >= 2:
                lines.append([(xy[2 * i + 1], xy[2 * i]) for i in range(a, b)])
    return lines


def densify(line):
    out = [line[0]]
    for (la0, lo0), (la1, lo1) in zip(line, line[1:]):
        n = int(math.ceil(max(abs(la1 - la0), abs(lo1 - lo0)) / MAX_STEP_DEG))
        for k in range(1, n):
            t = k / n
            out.append((la0 + (la1 - la0) * t, lo0 + (lo1 - lo0) * t))
        out.append((la1, lo1))
    return out


def varint(v, out):
    while v >= 0x80:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)


def zigzag(v):
    return (v << 1) if v >= 0 else ((-v) << 1) - 1


def main(argv):
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    src, dst = argv[1], argv[2]
    out = bytearray(b"OFGEO1\n\0")
    varint(QUANT, out)
    varint(len(SOURCES), out)
    for level, kind, name, digest in SOURCES:
        data = open(os.path.join(src, name), "rb").read()
        if hashlib.sha256(data).hexdigest() != digest:
            sys.stderr.write("%s: not the Natural Earth v5.1.2 file (SHA-256 differs)\n" % name)
            return 1
        lines = []
        for line in read_lines(data):
            q = []
            for lat, lon in densify(line):
                p = (round(lat * QUANT), round(lon * QUANT))
                if not q or q[-1] != p:
                    q.append(p)
            if len(q) >= 2:
                lines.append(q)
        out.append(level)
        out.append(kind)
        varint(len(lines), out)
        npts = 0
        for q in lines:
            varint(len(q), out)
            pa = po = 0
            for a, o in q:
                varint(zigzag(a - pa), out)
                varint(zigzag(o - po), out)
                pa, po = a, o
            npts += len(q)
        sys.stderr.write("%-42s %5d lines %7d points\n" % (name, len(lines), npts))
    with open(dst, "wb") as f:
        f.write(out)
    sys.stderr.write("%s: %d bytes\n" % (dst, len(out)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
