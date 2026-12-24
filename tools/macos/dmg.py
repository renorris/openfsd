#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""A compressed disk image (.dmg) from a raw one, where there is no hdiutil.

    tools/macos/dmg.py RAW OUT.dmg

The raw image becomes one run of zlib blocks, followed by a property list that
says where each is, and a trailer (Apple's UDIF, "UDZO"). `hdiutil verify` checks it.
"""
import plistlib
import struct
import sys
import zlib

SECTOR = 512
CHUNK = 2048 * SECTOR


def checksum(crc):
    return struct.pack(">III", 2, 32, crc) + bytes(124)  # CRC-32, in the first of 32 words


def main(raw, out):
    data = open(raw, "rb").read()
    data += bytes(-len(data) % SECTOR)
    body, runs = bytearray(), []
    for at in range(0, len(data), CHUNK):
        part = data[at:at + CHUNK]
        packed = zlib.compress(part, 9)
        runs.append((0x80000005, at // SECTOR, len(part) // SECTOR, len(body), len(packed)))
        body += packed
    sectors = len(data) // SECTOR
    runs.append((0xFFFFFFFF, sectors, 0, len(body), 0))
    crc = zlib.crc32(data)
    table = struct.pack(">4sIQQQII24x", b"mish", 1, 0, sectors, 0, CHUNK // SECTOR + 8, 0) + checksum(crc)
    table += struct.pack(">I", len(runs)) + b"".join(struct.pack(">IIQQQQ", t, 0, s, n, o, z) for t, s, n, o, z in runs)
    plist = plistlib.dumps({"resource-fork": {"blkx": [
        {"Attributes": "0x0050", "CFName": "openfsd client", "Data": table, "ID": "0", "Name": "openfsd client"}]}})
    trailer = struct.pack(">4sIIIQQQQQII16s", b"koly", 4, 512, 1, 0, 0, len(body), 0, 0, 1, 1, zlib.crc32(body).to_bytes(16, "big"))
    trailer += checksum(zlib.crc32(body)) + struct.pack(">QQ120x", len(body), len(plist))
    trailer += checksum(zlib.crc32(struct.pack(">I", crc))) + struct.pack(">IQ12x", 2, sectors)  # 2: a volume, not a disk with partitions
    assert len(trailer) == 512
    with open(out, "wb") as f:
        f.write(bytes(body) + plist + trailer)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
