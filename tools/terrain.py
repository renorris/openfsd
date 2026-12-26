#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Pack GMTED2010 ground heights into the grid the server's radio paths use.

    uv run --with numpy --with rasterio python -I tools/terrain.py \\
        --bits 15 mn30_grd.zip sd30_grd.zip mx30_grd.zip terrain.bin
    uv run --with numpy python -I tools/terrain.py --check terrain.bin [OLD.bin]
    uv run --with numpy python -I tools/terrain.py --fixture tests/fixtures/radio

The three zip files are the 30 arc-second mean, standard deviation and maximum
of USGS GMTED2010; their SHA-256 is checked (SOURCES) so the output is
reproducible. Nothing is unpacked to disk. See third_party/gmted2010/README.md
for where to get them. The second form reads a packed file back, with nothing
of the code that writes it, and checks all of it; with a file of version 1, also
that every cell is the same in both. The third writes the unit tests' small
grid, made from a formula.

A cell's height is the mean plus one standard deviation of all the ground in
it, at most the highest point: the highest point alone would block far more
radio paths than real terrain does. A cell overlaps several of the source's,
whose shares are their areas in it:

    mean = the source cells' means, weighted by area
    variance = the weighted mean of their variances + the variance of their means
    height = min(mean + sqrt(variance), the highest of their maxima), at least 0

The sea is 0, and ground below it becomes 0, after the sum. Where the source
has gaps:

  - Greenland and Antarctica have a mean and nothing else (the others are 0
    there, or end at 56 S). A source cell's deviation is 0 then and its maximum
    is its mean, so what is left is the variance between source cells.
  - From 26 to 30 S and 63 to 70 W the maximum is a cell too far west (the mean
    and the deviation are not). There a source cell's maximum is the higher of
    its own and its western neighbour's.
  - A maximum below the mean is raised to it, anywhere.
  - North of 84 N there is no data, and only sea.

Output, version 2 (read by src/radio/terrain.c), little-endian. The circle is
2^bits columns from longitude 0 eastwards, the half circle from the south pole
2^(bits-1) rows. A block is 16 x 16 cells, a tile 16 x 16 blocks; what a radio
path needs of a place lies together in its tile, so that the server can leave
the rest on disk. Rows go from the south, columns from the west, everywhere:

    0   8   "OFSDTERR"
    8   2   version, 2
    10  1   bits
    11  1   block bits, 4
    12  1   tile bits, 8
    13  3   zero
    16  8   length of the whole file
    24  8   zero
    32  32  SHA-256 of everything after byte 64
    64      per tile 16 bytes: u32 where it begins and u32 its length, in units
            of 32 bytes from the start of the file (both 0 for a flat tile,
            whose cells all have one height); i16 that height, else 0; i16 its
            highest cell; i16 its mean; u16 zero
    then    the tiles that are not flat, in the same order, without gaps:
      0     i16 highest cell, i16 mean: of each block, then of each 2 x 2, 4 x 4
            and 8 x 8 blocks, 340 pairs; then zeros
      1376  per block: i16 base (metres), u8 step (metres per unit), u8 width
            (bits per cell: 0, 1, 2, 4 or 8), u16 first 32-byte unit of its
            cells after this index, u16 zero; step and unit are 0 when width is 0
      3424  cells: a block's 256 values of width bits, the first in the low bits
            of each byte; blocks of a tile with the same bytes share them

A block's mean is that of its packed heights, that of four blocks (or of four
such squares, up to the tile) the mean of their four; each is rounded up.

A cell's height is base + value * step, rounded to the nearest: off by half a
step at most, and a step is 20 m or less. A block has the smallest width that
can do that; 8 bits cannot where a block has more than 5,110 m of relief (a few
in the Himalaya and the Karakoram), and its step is larger. Blocks of width 0
are those whose cells are all within half a metre of one height. A block with
sea in it has base 0, so the sea is exactly 0.
"""
import argparse
import hashlib
import math
import os
import struct
import sys

import numpy as np

MAGIC = b"OFSDTERR"
VERSION = 2
HDR = 64
BB = 4                # block bits
SIDE = 1 << BB        # cells on a block's side
AREA = SIDE * SIDE
TB = 8                # tile bits
TSIDE = 1 << (TB - BB)  # blocks on a tile's side
TBLOCKS = TSIDE * TSIDE
NODES = 1376          # bytes of a tile's maxima and means, with the zeros after them
UNIT = 32             # bytes
WIDTHS = (1, 2, 4, 8)

# Angles in half arc-seconds: every edge of the source's cells is a whole
# number of them. The source's lattice is half an arc-second south and west of
# the whole degrees.
CIRCLE = 360 * 7200
SRC_CELL = 60
SRC_COLS = 43200
SRC_WEST = -180 * 7200 - 1
SRC_SOUTH = -1        # from the south pole
SOURCES = [
    # (grid in the zip, sha256 of the zip, rows, first row from the south pole)
    ("mn30_grd", "dfd0d6c6486f4da22109be6107c93a70ef9917a5b6f954cd82d87cf8b920149d", 20880, 0),
    ("sd30_grd", "953b05060a44a35adc2e7834a2498f5c1283b9243cdbbce6aa5b2e8f20375bd4", 16800, 34 * 120),
    ("mx30_grd", "b38b007f8a547433b65f3a525e19d4dc4130ab056a0e97241f6e7dbc2837d533", 16800, 34 * 120),
]
# Where the maximum is a cell too far west: rows from the south pole, columns.
SHIFTED_ROWS = (60 * 120, 64 * 120)
SHIFTED_COLS = (110 * 120, 117 * 120)


class Failed(Exception):
    pass


class Spans:
    """The source cells that each of n target cells overlaps, for source cells
    that start at origin, and their shares of it. Integers only: exact at the
    edges."""

    def __init__(self, bits, n, origin):
        i = np.arange(n, dtype=np.int64)
        lo, hi = i * CIRCLE, (i + 1) * CIRCLE  # in 2^-bits half arc-seconds
        org, cell = origin << bits, SRC_CELL << bits
        self.first = (lo - org) // cell
        self.last = (hi - org - 1) // cell
        unit = math.gcd(CIRCLE, cell, org)
        self.share = []
        for k in range(int((self.last - self.first).max()) + 1):
            at = org + (self.first + k) * cell
            self.share.append(np.maximum(np.minimum(hi, at + cell) - np.maximum(lo, at), 0) // unit)
        self.whole = CIRCLE // unit

    def part(self, a, b):
        """The same for target cells a..b-1, source cells from the first of theirs."""
        s = object.__new__(Spans)
        s.first, s.last = self.first[a:b] - self.first[a], self.last[a:b] - self.first[a]
        s.share, s.whole = [w[a:b] for w in self.share], self.whole
        return s

    def each(self, a, axis, wrap):
        for k, w in enumerate(self.share):
            i = np.minimum(self.first + k, self.last)
            yield np.take(a, i % wrap if wrap else i, axis=axis), w.reshape((-1, 1) if axis == 0 else (1, -1))

    def max(self, a, axis, wrap=None):
        out = None
        for v, _ in self.each(a, axis, wrap):
            out = v if out is None else np.maximum(out, v, out=out)
        return out

    def mean(self, a, axis, wrap=None):
        out = 0.0
        for v, w in self.each(a, axis, wrap):
            out = out + v * w.astype(np.float64)
        return out / self.whole


class Source:
    """The three grids, rows from the south pole."""

    def __init__(self, zips):
        os.environ["GDAL_CACHEMAX"] = "64"  # MB; the default is a share of the machine's memory
        import rasterio
        self.grids = []
        for path, (name, digest, rows, south) in zip(zips, SOURCES):
            with open(path, "rb") as f:
                if hashlib.file_digest(f, "sha256").hexdigest() != digest:
                    raise Failed("%s: not GMTED2010's %s.zip (SHA-256 differs)" % (path, name))
            g = rasterio.open("/vsizip/%s/%s" % (os.path.abspath(path), name))
            t = g.transform
            west, top = t.c * 7200, (t.f + 90) * 7200
            if (g.width, g.height, g.dtypes[0]) != (SRC_COLS, rows, "int16") or \
                    abs(west - SRC_WEST) > 0.01 or \
                    abs(top - (SRC_SOUTH + (south + rows) * SRC_CELL)) > 0.01:
                raise Failed("%s: not the grid this script knows" % path)
            self.grids.append((g, rows, south))

    def rows(self, lo, hi):
        """Mean, deviation and maximum of rows lo..hi-1; 0 where there is no data."""
        out = []
        for g, rows, south in self.grids:
            v = np.zeros((hi - lo, SRC_COLS), np.int16)
            a, b = max(lo, south), min(hi, south + rows)
            if a < b:
                top = south + rows - b
                v[a - lo:b - lo] = g.read(1, window=((top, top + b - a), (0, SRC_COLS)))[::-1]
                v[v == -32768] = 0
            out.append(v)
        mean, dev, most = out
        a, b = max(lo, SHIFTED_ROWS[0]) - lo, min(hi, SHIFTED_ROWS[1]) - lo
        if a < b:
            c, d = SHIFTED_COLS
            most[a:b, c:d] = np.maximum(most[a:b, c:d], most[a:b, c - 1:d - 1])
        return mean, dev, np.maximum(most, mean)


def ground(source, rows, cols):
    """The heights of whole rows of cells, metres, not rounded."""
    mean, dev, most = source
    m = mean.astype(np.float64)
    square = cols.mean(rows.mean(m * m + dev.astype(np.float64) ** 2, 0), 1, SRC_COLS)
    m = cols.mean(rows.mean(m, 0), 1, SRC_COLS)
    h = m + np.sqrt(np.maximum(square - m * m, 0))
    return np.maximum(np.minimum(h, cols.max(rows.max(most, 0), 1, SRC_COLS)), 0)


class Nearest:
    """Heights to the nearest step."""
    MAX_STEP = 20     # metres
    FLAT = 0.5        # metres: a block this close to one height has no cell data

    @classmethod
    def levels(cls, h):
        low, high = h.min(axis=1), h.max(axis=1)
        base = np.rint((low + high) / 2)
        base[low == 0] = 0
        flat = np.maximum(high - base, base - low) <= cls.FLAT
        width, step = np.zeros(len(h), np.int64), np.zeros(len(h), np.int64)
        for w in reversed(WIDTHS):
            # The highest level reaches half a step above itself, the lowest,
            # but for the sea's, half a step below.
            reach = (1 << w) - 0.5
            s = np.maximum(np.ceil((high - low) / (1 << w)), 1)
            for _ in range(2):  # a whole base may need a step more
                b = np.maximum(np.rint(low), np.ceil(high - reach * s))
                s += b > low + s / 2
            sea = low == 0
            b[sea], s[sea] = 0, np.maximum(np.ceil(high[sea] / reach), 1)
            fits = ~flat & ((s <= cls.MAX_STEP) | (w == 8))
            width[fits], step[fits], base[fits] = w, s[fits], b[fits]
        value = np.rint((h - base[:, None]) / np.maximum(step, 1)[:, None])
        # Just half a step above the highest level is that level, not the next.
        value = np.clip(value, 0, ((1 << width) - 1)[:, None])
        return base.astype(np.int64), step, width, value.astype(np.int64)

    @classmethod
    def wrong(cls, got, h, step):
        most = np.where(step > 0, step / 2, cls.FLAT)[:, None]
        return (np.abs(got - h) > most) | ((h == 0) & (got != 0))


def quarters(a):
    """The four squares below each square of the next level, along the last axis."""
    n = a.shape[0] // 2
    return a.reshape(n, 2, n, 2).transpose(0, 2, 1, 3).reshape(n, n, 4)


class Packer:
    def __init__(self, bits, rounding):
        self.bits = bits
        self.rounding = rounding
        self.tiles = 1 << (2 * (bits - TB) - 1)
        self.dir = bytearray()
        self.data = bytearray()
        self.lengths = []
        self.blocks = dict.fromkeys((0,) + WIDTHS, 0)
        self.shared = self.land = self.cells = self.max_step = 0
        self.error = self.max_error = 0.0

    def add(self, cells):
        """Append a row of tiles: heights, rows from the south."""
        nc = cells.shape[1] >> BB
        h = cells.reshape(TSIDE, SIDE, nc, SIDE).transpose(0, 2, 1, 3).reshape(-1, AREA)
        base, step, width, value = self.rounding.levels(h)
        if step.max() > 255 or value.min() < 0 or (value >= (1 << width)[:, None]).any():
            raise Failed("a block's heights do not fit its width")
        got = base[:, None] + value * step[:, None]
        if got.min() < 0 or got.max() > 32767:
            raise Failed("a height out of range")
        if self.rounding.wrong(got, h, step).any():
            raise Failed("a packed height is not the source's, rounded")
        for t in range(nc // TSIDE):
            i = (np.arange(TSIDE)[:, None] * nc + np.arange(TSIDE) + t * TSIDE).ravel()
            self.tile(base[i], step[i], width[i], value[i], got[i])
        error = np.abs(got - h)
        self.error += float(error.sum())
        self.max_error = max(self.max_error, float(error.max()))
        self.max_step = max(self.max_step, int(step.max()))
        self.land += int((h > 0).sum())
        self.cells += h.size

    def tile(self, base, step, width, value, heights):
        """One tile, from its blocks row by row."""
        high = heights.max(axis=1).reshape(TSIDE, TSIDE)
        mean = (base + (step * value.sum(axis=1) + AREA - 1) // AREA).reshape(TSIDE, TSIDE)
        nodes = bytearray()
        while len(high) > 1:
            nodes += np.stack([high, mean], axis=-1).astype("<i2").tobytes()
            high, mean = quarters(high).max(axis=-1), (quarters(mean).sum(axis=-1) + 3) // 4
        if heights.min() == heights.max():
            self.dir += struct.pack("<IIhhhH", 0, 0, high[0, 0], high[0, 0], mean[0, 0], 0)
            return
        index, cells, seen = bytearray(), bytearray(), {}
        for b, s, w, v in zip(base.tolist(), step.tolist(), width.tolist(), value):
            at = 0
            if w:
                raw = (v.reshape(-1, 8 // w) << (np.arange(8 // w) * w)).sum(axis=1).astype(np.uint8).tobytes()
                at = seen.get(raw)
                if at is None:
                    at = seen[raw] = len(cells) // UNIT
                    cells += raw
                else:
                    self.shared += 1
            index += struct.pack("<hBBHH", b, s, w, at, 0)
            self.blocks[w] += 1
        whole = nodes + bytes(NODES - len(nodes)) + index + cells
        at = (HDR + 16 * self.tiles + len(self.data)) // UNIT
        self.dir += struct.pack("<IIhhhH", at, len(whole) // UNIT, 0, high[0, 0], mean[0, 0], 0)
        self.data += whole
        self.lengths.append(len(whole))

    def file(self):
        if len(self.dir) != 16 * self.tiles:
            raise Failed("the tiles do not cover the globe")
        body = bytes(self.dir) + bytes(self.data)
        head = MAGIC + struct.pack("<HBBBxxxQQ", VERSION, self.bits, BB, TB, HDR + len(body), 0)
        return head + hashlib.sha256(body).digest() + body


def write(path, packer):
    out = packer.file()
    # Beside it, then renamed: whoever has the old file open keeps all of it.
    with open(path + ".new", "wb") as f:
        f.write(out)
    os.replace(path + ".new", path)
    say = sys.stderr.write
    say("%s: %d bytes; SHA-256 %s\n" % (path, len(out), hashlib.sha256(out).hexdigest()))
    say("tiles: %d, %d of them flat; the others %.0f bytes on average, %d at most\n" % (
        packer.tiles, packer.tiles - len(packer.lengths), np.mean(packer.lengths), max(packer.lengths)))
    say("their blocks: %s; %d share another's cells\n" % (", ".join(
        "%d bits %d" % (w, k) for w, k in packer.blocks.items()), packer.shared))
    say("cells above 0 m: %.2f%%; steps to %d m; rounding %.3f m on average there, %.2f m at most\n" % (
        100 * packer.land / packer.cells, packer.max_step, packer.error / max(packer.land, 1), packer.max_error))


def globe(bits, zips):
    """Rows of whole tiles from the south pole: heights not rounded."""
    src = Source(zips)
    rows = Spans(bits, 1 << (bits - 1), SRC_SOUTH)
    cols = Spans(bits, 1 << bits, SRC_WEST)
    n = TSIDE * SIDE
    for r in range(0, 1 << (bits - 1), n):
        yield ground(src.rows(int(rows.first[r]), int(rows.last[r + n - 1]) + 1), rows.part(r, r + n), cols)


def pack_globe(bits, zips, path):
    packer = Packer(bits, Nearest)
    for cells in globe(bits, zips):
        packer.add(cells)
    write(path, packer)


# ---- reading it back --------------------------------------------------------
# Written from the docstring, not from the code above: other arithmetic where
# there is a choice, and nothing shared but the names of the format's numbers.

def need(ok, what):
    if not ok:
        raise Failed(what)


def bit_cells(units, width):
    """Blocks' cells from their bytes, by way of single bits."""
    bit = np.unpackbits(units, axis=1, bitorder="little").reshape(len(units), AREA, width)
    return (bit * (1 << np.arange(width))).sum(axis=2)


def decode_tile(raw, name):
    """A tile's 256 x 256 heights, after all that can be wrong with its bytes."""
    need(len(raw) >= 3424 and len(raw) % UNIT == 0, name + "its length")
    need(not raw[1360:1376].any(), name + "bytes after the maxima and means are not zero")
    e = raw[1376:3424].view("<u2").reshape(256, 4).astype(np.int64)
    base, step, width, off = e[:, 0], e[:, 1] & 255, e[:, 1] >> 8, e[:, 2]
    need(not e[:, 3].any(), name + "bytes of the index are not zero")
    need((base < 32768).all() and np.isin(width, (0, 1, 2, 4, 8)).all(), name + "a base or a width")
    need((off[width == 0] == 0).all() and ((step == 0) == (width == 0)).all(), name + "a flat block with cells")
    # Every unit of cells is some block's, and only blocks alike share them.
    cells = raw[3424:].reshape(-1, UNIT)
    need(int((off + width).max()) == len(cells), name + "cells beyond the blocks', or blocks beyond the cells")
    begins = {}
    for o, w in zip(off[width > 0].tolist(), width[width > 0].tolist()):
        need(begins.setdefault(o, w) == w, name + "blocks of two widths share cells")
    at = 0
    for o in sorted(begins):
        need(o == at, name + "cells overlap, or lie between blocks")
        at += begins[o]
    out = np.repeat(base[:, None], AREA, axis=1)
    for w in (1, 2, 4, 8):
        which = np.nonzero(width == w)[0]
        if len(which):
            units = cells[off[which][:, None] + np.arange(w)].reshape(len(which), -1)
            out[which] += bit_cells(units, w) * step[which][:, None]
    need(out.max() < 32768, name + "a height out of range")
    return out.reshape(16, 16, 16, 16).swapaxes(1, 2).reshape(256, 256)


def decode(data):
    """Bits, and a function for the heights of a row of tiles, checked."""
    need(len(data) > 64 and data[:8].tobytes() == b"OFSDTERR", "not a terrain file")
    version, bits, bb, tb = struct.unpack("<HBBB", data[8:13])
    need((version, bb, tb) == (2, 4, 8) and 10 <= bits <= 16, "not a version 2 this script knows")
    need(not data[13:16].any() and not data[24:32].any(), "reserved bytes are not zero")
    need(int.from_bytes(data[16:24].tobytes(), "little") == len(data), "the length in the header")
    need(hashlib.sha256(data[64:]).digest() == data[32:64].tobytes(), "the checksum")
    across, down = 1 << (bits - 8), 1 << (bits - 9)
    entries = list(struct.iter_unpack("<IIhhhH", data[64:64 + 16 * across * down].tobytes()))
    at = 64 + 16 * len(entries)
    for off, n, *_ in entries:
        need((off == 0) == (n == 0) and (off == 0 or off * 32 == at), "the tiles do not follow each other")
        at += n * 32
    need(at == len(data), "bytes after the last tile")

    def row(r):
        out = np.empty((256, 256 * across), np.int16)
        for c in range(across):
            off, n, base, high, mean, zero = entries[r * across + c]
            name = "tile %d, %d: " % (r, c)
            need(zero == 0 and base >= 0, name + "its entry")
            if off == 0:
                need(high == base and mean == base, name + "a flat tile of two heights")
                out[:, 256 * c:256 * c + 256] = base
                continue
            raw = data[off * 32:(off + n) * 32]
            h = decode_tile(raw, name)
            need(base == 0 and h.min() < h.max(), name + "flat, but with cells")
            # Maxima straight from the cells; a block's mean from the sum of its heights.
            pairs = raw[:1360].view("<i2").reshape(340, 2)
            means = -(-h.reshape(16, 16, 16, 16).sum(axis=(1, 3)) // 256)
            first, side = 0, 16
            while side:
                want = np.stack([h.reshape(side, 256 // side, side, 256 // side).max(axis=(1, 3)), means], axis=2)
                have = pairs[first:first + side * side] if side > 1 else np.array([[high, mean]])
                need((have.reshape(want.shape) == want).all(), name + "a maximum or a mean of %d x %d" % (side, side))
                first, side = first + side * side, side // 2
                if side:
                    means = -(-(means[::2, ::2] + means[::2, 1::2] + means[1::2, ::2] + means[1::2, 1::2]) // 4)
            out[:, 256 * c:256 * c + 256] = h
        return out

    return bits, entries, row


def decode_v1(data, bits):
    """The same rows from a file of version 1: header, index of the globe's
    blocks (i16 base, u8 step, u8 width, u32 first unit), cells."""
    need(data[:8].tobytes() == b"OFSDTERR" and data[8:12].tolist() == [1, 0, bits, 4], "not version 1 with these bits")
    need(hashlib.sha256(data[64:]).digest() == data[32:64].tobytes(), "the old file's checksum")
    across = 1 << (bits - 4)
    index = data[64:64 + 4 * across * across].view([("base", "<i2"), ("step", "u1"), ("width", "u1"), ("off", "<u4")])
    cells = data[64 + 4 * across * across:].reshape(-1, UNIT)

    def row(r):
        e = index[r * 16 * across:(r + 1) * 16 * across]
        out = np.repeat(e["base"].astype(np.int64)[:, None], AREA, axis=1)
        for w in (1, 2, 4, 8):
            which = np.nonzero(e["width"] == w)[0]
            if len(which):
                units = cells[e["off"][which].astype(np.int64)[:, None] + np.arange(w)].reshape(len(which), -1)
                out[which] += bit_cells(units, w) * e["step"][which].astype(np.int64)[:, None]
        return out.reshape(16, across, 16, 16).swapaxes(1, 2).reshape(256, 16 * across)

    return row


def check(path, old=None):
    bits, entries, row = decode(np.fromfile(path, np.uint8))
    before = decode_v1(np.fromfile(old, np.uint8), bits) if old else None
    differ = cells = 0
    for r in range(1 << (bits - 9)):
        h = row(r)
        cells += h.size
        if before:
            differ += int((before(r) != h).sum())
    flat = sum(e[0] == 0 for e in entries)
    sys.stderr.write("%s: sound; %d tiles, %d flat; every maximum and mean is right\n" % (path, len(entries), flat))
    if old:
        sys.stderr.write("%d of %d cells differ from %s\n" % (differ, cells, old))
        need(differ == 0, "the two files differ")


# ---- the unit tests' grid ---------------------------------------------------
# Its heights are rounded up, by less than a step of at most 10 m but in blocks
# with more than 2,550 m of relief: every value the reader may meet, whatever
# the globe's grid does. Its lookups are worked out one cell at a time, from the
# formula and that rule, with nothing of the packer above. Its 8 tiles: four with
# blocks of every width, some of which share cells; two flat, one of them above
# the sea; one with blocks of several heights but no cells; one as large as a
# tile can be, 256 blocks of 8 bits that share nothing.

class Up:
    """Whole heights, rounded up to a step."""
    MAX_STEP = 10     # metres, for the choice of width

    @classmethod
    def levels(cls, h):
        base = h.min(axis=1)
        reach = h.max(axis=1) - base
        width, step = np.zeros(len(h), np.int64), np.zeros(len(h), np.int64)
        for w in reversed(WIDTHS):
            s = -(-reach // ((1 << w) - 1))
            fits = (reach > 0) & ((s <= cls.MAX_STEP) | (w == 8))
            width[fits], step[fits] = w, s[fits]
        return base, step, width, -(-(h - base[:, None]) // np.maximum(step, 1)[:, None])

    @staticmethod
    def wrong(got, h, step):
        return (got < h) | (got - h >= np.maximum(step, 1)[:, None])


FIX_BITS = 10
FIX_ROWS, FIX_COLS = 512, 1024
# (lowest, highest - lowest) of a block: both sides of every change of width
# and of step.
FIX_KINDS = [(0, 1), (3, 10), (0, 11), (120, 30), (0, 31), (640, 150), (0, 151), (90, 2550), (7, 2551), (0, 8848),
             (2835, 0)]


def fixture_block(br, bc):
    """Lowest height and range of a block; most are sea."""
    tile = (br >> (TB - BB), bc >> (TB - BB))
    if tile == (0, 1):
        return (2835, 0)
    if tile == (1, 1):
        return (0, 0)
    if tile == (0, 2):
        return (200 * (br % 4) + 35 * (bc % 3), 0)
    if tile == (1, 2):
        return FIX_KINDS[6 + (br * 3 + bc) % 4]
    if br == 0:
        return (2835, 0) if bc < 32 else FIX_KINDS[bc % 11]
    if br == 31 or (br % 2 == 0 and bc in (0, 63)) or (br * 5 + bc * 3) % 4 == 0:
        return FIX_KINDS[(br * 3 + bc) % 11]
    return (0, 0)


def fixture_height(r, c):
    br, bc, y, x = r >> BB, c >> BB, r & (SIDE - 1), c & (SIDE - 1)
    low, reach = fixture_block(br, bc)
    if (y, x) == (0, 0):
        return low + reach
    if (y, x) == (SIDE - 1, SIDE - 1):
        return low
    if (br + bc) % 5 == 0 and not (br >= 16 and 32 <= bc < 48):  # the same cells in many blocks
        r, c = y, x
    return low + (r * r * 31 + c * c * 17 + r * c * 7 + r + 3 * c) % (reach + 1)


def fixture_expected(r, c):
    """The packed height of a cell and its block's width."""
    r0, c0 = r & -SIDE, c & -SIDE
    block = [fixture_height(r0 + y, c0 + x) for y in range(SIDE) for x in range(SIDE)]
    low, reach, h = min(block), max(block) - min(block), fixture_height(r, c)
    if reach == 0:
        return low, 0
    for width, most in ((1, 1), (2, 3), (4, 15), (8, 255)):
        step = (reach + most - 1) // most
        if step <= Up.MAX_STEP:
            break
    up = low
    while up < h:
        up += step
    return up, width


def fixture_read(data, r, c):
    off, _, flat = struct.unpack_from("<IIh", data, HDR + 16 * ((r >> TB) * (FIX_COLS >> TB) + (c >> TB)))
    if off == 0:
        return flat
    index = off * UNIT + NODES
    base, step, width, first = struct.unpack_from("<hBBH", data, index + 8 * ((r >> BB) % TSIDE * TSIDE + (c >> BB) % TSIDE))
    bit = ((r % SIDE) * SIDE + c % SIDE) * width
    at = index + 8 * TBLOCKS + first * UNIT + bit // 8
    return base + ((data[at] >> (bit % 8)) & ((1 << width) - 1)) * step if width else base


def fixture_lookups():
    """(lat, lon) in 32-bit binary angles, latitude from the south pole."""
    cell = 1 << (32 - FIX_BITS)
    turn, pole = 1 << 32, 1 << 31
    # The poles, the first and last angles of their rows, and the way round.
    for lat in (0, 1, cell - 1, cell, pole - cell - 1, pole - cell, pole - 1, pole):
        for lon in (0, 1, cell - 1, cell, 16 * cell - 1, 16 * cell, pole - 1, pole, 0x12345678,
                    turn - 16 * cell - 1, turn - 16 * cell, turn - cell - 1, turn - cell, turn - 1):
            yield lat, lon
    for r in (32, 47, 200, 255, 256, 271, 480, 495):
        for lon in (turn - cell - 1, turn - cell, turn - 1, 0, cell - 1, cell):
            yield r * cell + cell // 3, lon
    # The corners of the tiles, and just outside them.
    for t in range(8):
        s, w = (t >> 2) * 256 * cell, (t & 3) * 256 * cell
        n1, e1 = s + 256 * cell - 1, w + 256 * cell - 1
        yield from ((s, w), (s, e1), (n1, w), (n1, e1), (s + 77 * cell, w + 133 * cell), (n1, (w - 1) % turn),
                    (n1, (e1 + 1) % turn))
    # The corners of blocks of every kind, at the outer angle of the corner
    # cell, and just outside them.
    left = {k: 3 for k in FIX_KINDS + [(0, 0)]}
    for n in range(1 << 11):
        br, bc = (n * 37 % 2048) >> 6, (n * 37 % 2048) & 63
        k = fixture_block(br, bc)
        if br in (0, 31) or bc in (0, 63) or left.setdefault(k, 1) == 0:
            continue
        left[k] -= 1
        s, w = br * 16 * cell, bc * 16 * cell
        n1, e1 = s + 16 * cell - 1, w + 16 * cell - 1
        yield from ((s, w), (s, e1), (n1, w), (n1, e1), (s - 1, w), (s, w - 1), (n1 + 1, e1), (n1, e1 + 1))
        yield s + 3 * cell + 5, w + 10 * cell + 7
    x = 20260101
    for _ in range(200):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFFFFFF
        lat = (x >> 16) & (pole - 1)
        x = (x * 1103515245 + 12345) & 0xFFFFFFFFFFFF
        yield lat, x >> 16


def fixture(where):
    grid = np.array([[fixture_height(r, c) for c in range(FIX_COLS)] for r in range(FIX_ROWS)], np.int64)
    packer = Packer(FIX_BITS, Up)
    for r in range(0, FIX_ROWS, TSIDE * SIDE):
        packer.add(grid[r:r + TSIDE * SIDE])
    os.makedirs(where, exist_ok=True)
    write(os.path.join(where, "terrain-10.bin"), packer)
    check(os.path.join(where, "terrain-10.bin"))
    if max(packer.lengths) != NODES + 8 * TBLOCKS + TBLOCKS * AREA or len(packer.lengths) != 6:
        raise Failed("the fixture lacks a tile of full size, or its flat ones")
    data = packer.file()
    lines, seen, widths = [], set(), {}
    for lat, lon in fixture_lookups():
        if (lat, lon) in seen:
            continue
        seen.add((lat, lon))
        # The north pole itself, 2^31, belongs to the last row.
        r, c = min(lat >> (32 - FIX_BITS), FIX_ROWS - 1), lon >> (32 - FIX_BITS)
        want, width = fixture_expected(r, c)
        if fixture_read(data, r, c) != want:
            raise Failed("the packed fixture differs from its formula at row %d column %d" % (r, c))
        widths[width] = widths.get(width, 0) + 1
        lines.append("%d\t%d\t%d\n" % (lat, lon, want))
    with open(os.path.join(where, "terrain-10.tsv"), "w", newline="\n") as f:
        f.write("# Heights in terrain-10.bin: lat<TAB>lon<TAB>metres. Angles are 32-bit binary angles in\n"
                "# decimal, latitude from the south pole (2147483648 is the north pole, in the last row).\n"
                "# Both files are written by tools/terrain.py --fixture; the heights are worked out from\n"
                "# the formula the grid is made from, not read from the packed file.\n")
        f.writelines(lines)
    sys.stderr.write("%d lookups; by width %s\n" % (len(lines), dict(sorted(widths.items()))))


def main(argv):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bits", type=int, choices=(14, 15), help="columns around the globe, as a power of two")
    p.add_argument("--fixture", metavar="DIR", help="write terrain-10.bin and terrain-10.tsv for the unit tests")
    p.add_argument("files", nargs="*", metavar="mn30_grd.zip sd30_grd.zip mx30_grd.zip terrain.bin")
    p.add_argument("--check", nargs="+", metavar="FILE", help="check a packed file, and compare it with one of version 1")
    a = p.parse_args(argv[1:])
    pack = a.bits is not None and len(a.files) == 4
    if [pack, a.fixture is not None, a.check is not None].count(True) != 1 or \
            (not pack and (a.files or a.bits)) or len(a.check or ()) > 2:
        p.error("give --bits, the three zip files and the output, or --check FILE [OLD], or --fixture DIR alone")
    try:
        if a.fixture:
            fixture(a.fixture)
        elif a.check:
            check(*a.check)
        else:
            pack_globe(a.bits, a.files[:3], a.files[3])
    except (Failed, OSError) as e:
        sys.stderr.write("%s\n" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
