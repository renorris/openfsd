#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Pack an apt.dat of X-Plane's, so that a server can read one airport of it.

    python3 -I tools/airports.py --pack apt.dat COPYING airports.bin \\
        --title "Global Airports of X-Plane 12.4.4-r2" --date 2026-09-02
    python3 -I tools/airports.py --check airports.bin [apt.dat]
    python3 -I tools/airports.py --unpack airports.bin apt.dat [COPYING]
    python3 -I tools/airports.py --fixture tests/fixtures/sweatbox

The first makes the pack. The second reads one back, with nothing of the code
that writes it, and checks all of it; with an apt.dat, also that this very file
comes out of it. The third writes the apt.dat out of a pack again, byte for
byte, and the licence that is in it. The fourth writes the unit tests' small
pack from their apt.dat about airports that do not exist; with --check it only
looks whether the one that is there is still right. Python 3.8 or newer and
nothing else.

An airport's rows are word for word as they are in the apt.dat, with who made
them (rows "1302 gw_credits"), and so is what is before the first airport and
after the last. So a pack is the whole source of the data. Each airport is
compressed by itself: together in blocks of 64 KB they would be 2.6 % smaller,
with a dictionary for all 3.4 %, and neither is worth what the reader would
have to do for it.

Layout, version 1 (read by src/sweatbox/aptpack.c), little-endian:

    0    8   "OFSDAPTS"
    8    4   version, 1
    12   4   how many airports
    16   8   length of the whole file
    24   8   length of the apt.dat
    32   32  SHA-256 of the apt.dat
    64   4   length of the text about the data (below)
    68   4   length of the apt.dat's rows before its first airport
    72   4   length of what comes after its last airport
    76   4   CRC-32 of these three texts together
    80   12  the licence: length here, length unpacked, CRC-32 unpacked
    92   12  the list: length here, length unpacked, CRC-32 unpacked
    104  20  zero
    124  4   CRC-32 of the first 124 bytes
    128      the three texts, one after another. The first is lines "name=value"
             in UTF-8: title, date (of the data, YYYY-MM-DD), source, licence
    then     the licence's text, deflated (RFC 1951, without a zlib header)
    then     the list, deflated: for each airport, in the order of the apt.dat,
                 u32 length here, u32 length unpacked, u32 CRC-32 unpacked,
                 f32 latitude, f32 longitude, f32 elevation in feet,
                 u16 runways, u16 taxi edges, u16 stands (65535: or more),
                 u8 kind (1 land, 16 sea, 17 helicopters), u8 has a tower,
                 then id, ICAO code, FAA code and name, each a u8 length and
                 so many bytes as they are in the apt.dat
    then     the airports, each deflated by itself, in the same order, without
             gaps, to the end of the file
"""
import argparse
import hashlib
import os
import re
import struct
import sys
import zlib

MAGIC, VERSION, HEAD = b"OFSDAPTS", 1, 128
FIXED = struct.Struct("<8sIIQQ32s4I3I3I20x")
ENTRY = struct.Struct("<3I3f3H2B")
MAX_AIRPORTS, MAX_TEXT, MAX_AIRPORT = 200000, 64 << 10, 16 << 20  # as in aptpack.c
SOURCE = "X-Plane 12, Global Scenery/Global Airports/Earth nav data/apt.dat (Laminar Research and the authors of the airports)"
LICENCE = "GNU General Public License, version 2: its text is in this file"


class Failed(Exception):
    pass


def deflate(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    return c.compress(data) + c.flush()


# ---- packing ---------------------------------------------------------------------

BLANKS = b" \t"
ROW = re.compile(rb"[^\r\n]+")
CODE = re.compile(rb"[ \t]*([0-9]{1,5})(?![^ \t])")
NUMBER = re.compile(rb"[-+]?[0-9]+(\.[0-9]*)?\Z|[-+]?\.[0-9]+\Z")


def words(rest, most):
    return rest.split(None, most) if rest else []


def number(w):
    return float(w) if NUMBER.match(w) else None


def place(lat, lon):
    lat, lon = number(lat), number(lon)
    if lat is None or lon is None or abs(lat) > 90 or abs(lon) > 180:
        return None
    return lat, lon


def header(code, rest):
    """An airport's first row: its elevation, id and name; None if it is not one."""
    w = words(rest, 4)
    if len(w) < 4:
        return None
    elevation = number(w[0])
    if elevation is None or abs(elevation) > 30000:
        return None
    return elevation, w[3], w[4].strip() if len(w) > 4 else b""


def describe(text):
    """What the list says about an airport: the same as aptdat_index_feed (src/sweatbox/aptindex.c) finds in its rows."""
    icao = faa = lat_text = b""
    where, rank, tower, count = (0.0, 0.0), 0, 0, {"runway": 0, "edge": 0, "ramp": 0}
    first = None
    for m in ROW.finditer(text):
        row = m.group()
        c = CODE.match(row)
        if c is None:
            continue
        code, rest = int(c.group(1)), row[c.end():]
        at = None
        if first is None:
            first = (code,) + header(code, rest)
        elif code in (54, 1054):
            tower = 1
        elif code == 100:
            count["runway"] += 1
            w = words(rest, 10)
            at = place(w[8], w[9]) if len(w) >= 10 else None
        elif code == 101:
            count["runway"] += 1
            w = words(rest, 5)
            at = place(w[3], w[4]) if len(w) >= 5 else None
        elif code == 102:
            w = words(rest, 3)
            at = place(w[1], w[2]) if len(w) >= 3 else None
        elif code in (15, 1300):
            count["ramp"] += 1
        elif code == 1202:
            count["edge"] += 1
        elif code == 1302:
            w = words(rest, 2)
            if len(w) < 2:
                continue
            if w[0] == b"icao_code":
                icao = w[1]
            elif w[0] == b"faa_code" or (w[0] == b"local_code" and not faa):
                faa = w[1]
            elif w[0] == b"datum_lat":
                lat_text = w[1]
            elif w[0] == b"datum_lon" and rank < 2:
                at = place(lat_text, w[1])
                if at:
                    where, rank = at, 2
                continue
        if at and rank < 1:
            where, rank = at, 1
    kind, elevation, ident, name = first
    return (where[0], where[1], elevation, min(count["runway"], 65535), min(count["edge"], 65535),
            min(count["ramp"], 65535), kind, tower), (ident, icao, faa, name)


def split(data):
    """Where each airport begins, and where the last one ends."""
    starts, end = [], None
    for m in re.finditer(rb"(?:\A|(?<=[\r\n]))[ \t]*(1|16|17|99)(?=[ \t\r\n]|\Z)[^\r\n]*", data):
        code = int(m.group(1))
        if end is not None:
            raise Failed("there are airports, or a second row 99, after the row 99 at byte %d" % end)
        if code == 99:
            end = m.start()
        elif header(code, m.group()[m.end(1) - m.start():]):
            starts.append(m.start())
    if not starts:
        raise Failed("there is no airport in it")
    return starts, len(data) if end is None else end


def pack(data, licence, title, date):
    if not re.fullmatch(r"\d{4}-\d\d-\d\d", date) or not title or len(title.encode()) > 95 or "\n" in title:
        raise Failed("--title is at most 95 bytes and --date is YYYY-MM-DD")
    starts, end = split(data)
    if len(starts) > MAX_AIRPORTS:
        raise Failed("more than %d airports" % MAX_AIRPORTS)
    rows, body = [], []
    for a, b in zip(starts, starts[1:] + [end]):
        text = data[a:b]
        small = deflate(text)
        if len(text) > MAX_AIRPORT:
            raise Failed("the airport at byte %d has more than %d bytes" % (a, MAX_AIRPORT))
        numbers, names = describe(text)
        rows.append(ENTRY.pack(len(small), len(text), zlib.crc32(text), *numbers) +
                    b"".join(bytes([len(n[:255])]) + n[:255] for n in names))
        body.append(small)
    info = ("title=%s\ndate=%s\nsource=%s\nlicence=%s\n" % (title, date, SOURCE, LICENCE)).encode()
    head, tail = data[:starts[0]], data[end:]
    if max(len(info), len(head), len(tail)) > MAX_TEXT:
        raise Failed("too much before the first airport, or after the last")
    listed = b"".join(rows)
    small_licence, small_list = deflate(licence), deflate(listed)
    size = HEAD + len(info) + len(head) + len(tail) + len(small_licence) + len(small_list) + sum(map(len, body))
    first = FIXED.pack(MAGIC, VERSION, len(rows), size, len(data), hashlib.sha256(data).digest(),
                       len(info), len(head), len(tail), zlib.crc32(info + head + tail),
                       len(small_licence), len(licence), zlib.crc32(licence),
                       len(small_list), len(listed), zlib.crc32(listed))
    out = b"".join([first, struct.pack("<I", zlib.crc32(first)), info, head, tail, small_licence, small_list] + body)
    assert len(first) == HEAD - 4 and len(out) == size
    return out


# ---- reading it back -------------------------------------------------------------

def inflate(b, length, crc, what):
    d = zlib.decompressobj(-15)
    try:
        text = d.decompress(b, length + 1)
    except zlib.error as e:
        raise Failed("%s is damaged: %s" % (what, e))
    if len(text) != length or not d.eof or d.unused_data or zlib.crc32(text) != crc:
        raise Failed("%s is damaged" % what)
    return text


def read(b):
    """(facts, licence, pieces): the pieces are the apt.dat's, in order. Every checksum and length is checked."""
    def u(at, n=4):
        return int.from_bytes(b[at:at + n], "little")
    if b[:8] != MAGIC or u(8) != VERSION or len(b) < HEAD or u(124) != zlib.crc32(b[:124]):
        raise Failed("this is not a pack of airports of version %d" % VERSION)
    if u(16, 8) != len(b):
        raise Failed("the file has %d bytes and says %d" % (len(b), u(16, 8)))
    at = HEAD
    texts = b[at:at + u(64) + u(68) + u(72)]
    if len(texts) != u(64) + u(68) + u(72) or zlib.crc32(texts) != u(76):
        raise Failed("the texts at the beginning are damaged")
    info, head, tail = texts[:u(64)], texts[u(64):u(64) + u(68)], texts[u(64) + u(68):]
    at += len(texts)
    licence = inflate(b[at:at + u(80)], u(84), u(88), "the licence")
    at += u(80)
    listed = inflate(b[at:at + u(92)], u(96), u(100), "the list")
    at += u(92)
    pieces, k = [head], 0
    for i in range(u(12)):
        here, length, crc = struct.unpack_from("<3I", listed, k)
        what = struct.unpack_from("<3f3H2B", listed, k + 12)
        k += 32
        names = []
        for _ in range(4):
            names.append(listed[k + 1:k + 1 + listed[k]])
            k += 1 + listed[k]
        text = inflate(b[at:at + here], length, crc, "airport %d (%s)" % (i + 1, names[0].decode("utf-8", "replace")))
        at += here
        if describe(text)[1] != tuple(names) and max(map(len, names)) < 255:
            raise Failed("the list does not say what airport %d is" % (i + 1))
        if what[6] not in (1, 16, 17):
            raise Failed("airport %d is of no kind" % (i + 1))
        pieces.append(text)
    pieces.append(tail)
    if k != len(listed) or at != len(b):
        raise Failed("there is something in the file that belongs to nothing")
    whole = hashlib.sha256()
    for p in pieces:
        whole.update(p)
    if whole.digest() != b[32:64] or sum(map(len, pieces)) != u(24, 8):
        raise Failed("what comes out of it is not the apt.dat that it was made from")
    facts = dict(line.split("=", 1) for line in info.decode().splitlines())
    facts.update(airports=u(12), size=u(24, 8), sha256=whole.hexdigest())
    return facts, licence, pieces


def slurp(path):
    with open(path, "rb") as f:
        return f.read()


def spill(path, *pieces):
    with open(path + ".part", "wb") as f:
        f.writelines(pieces)
    os.replace(path + ".part", path)


def fixture(where, check):
    """made-up.airports.bin, from made-up.apt.dat beside it. Other versions of zlib give other bytes: the content counts."""
    data = slurp(os.path.join(where, "made-up.apt.dat"))
    licence = b"The licence of airports that do not exist: do with them what you like.\n"
    path = os.path.join(where, "made-up.airports.bin")
    if not check:
        spill(path, pack(data, licence, "Airports that do not exist", "2026-12-29"))
    facts, found, pieces = read(slurp(path))
    if b"".join(pieces) != data or found != licence:
        raise Failed("%s is not made from made-up.apt.dat: run tools/airports.py --fixture %s" % (path, where))


def main(argv):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--pack", nargs=3, metavar=("APT.DAT", "COPYING", "PACK"))
    p.add_argument("--title", help="what the data is, with X-Plane's version")
    p.add_argument("--date", help="the data's date, YYYY-MM-DD")
    p.add_argument("--unpack", nargs="+", metavar="FILE", help="PACK APT.DAT [COPYING]")
    p.add_argument("--fixture", metavar="DIR")
    p.add_argument("--check", nargs="*", metavar="FILE", help="PACK [APT.DAT]; or with --fixture, nothing")
    a = p.parse_args(argv[1:])
    if [a.pack is not None, a.unpack is not None, a.fixture is not None,
            a.check is not None and a.fixture is None].count(True) != 1 or \
            (a.pack and not (a.title and a.date)) or (a.unpack and len(a.unpack) not in (2, 3)) or \
            (a.check is not None and len(a.check) not in ((0,) if a.fixture else (1, 2))):
        p.error("give --pack with --title and --date, or --check, or --unpack, or --fixture")
    try:
        if a.pack:
            out = pack(slurp(a.pack[0]), slurp(a.pack[1]), a.title, a.date)
            spill(a.pack[2], out)
            print("%s: %d bytes, SHA-256 %s" % (a.pack[2], len(out), hashlib.sha256(out).hexdigest()))
        elif a.fixture:
            fixture(a.fixture, a.check is not None)
        else:
            b = slurp((a.unpack or a.check)[0])
            facts, licence, pieces = read(b)
            print("%(title)s, %(date)s: %(airports)d airports, an apt.dat of %(size)d bytes, SHA-256 %(sha256)s" % facts)
            if a.unpack:
                spill(a.unpack[1], *pieces)
                if len(a.unpack) > 2:
                    spill(a.unpack[2], licence)
            elif len(a.check) > 1:
                if slurp(a.check[1]) != b"".join(pieces):
                    raise Failed("%s is another file" % a.check[1])
                print("%s is the same, byte for byte" % a.check[1])
    except (Failed, OSError) as e:
        sys.stderr.write("airports.py: %s\n" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
