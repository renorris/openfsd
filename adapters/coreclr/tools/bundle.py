#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""The libraries inside a .NET program that is one file, for tools/members and the like:

    python3 -I adapters/coreclr/tools/bundle.py PROGRAM DIR

writes them to DIR/arm64 and DIR/x86_64, for each kind of processor that PROGRAM is for. It reads the file and runs
nothing of it. The files are the client's: they stay outside the repository, and are never shipped.
"""
import os
import struct
import sys
import zlib

MARK = bytes.fromhex("8b1202b96a612038727b930214d7a03213f5b9e6efae3318ee3b2dce24b36aae")  # SHA-256 of ".net core bundle"
CPUS = {0x0100000C: "arm64", 0x01000007: "x86_64"}


class Reader:
    def __init__(self, data, at):
        self.data, self.at = data, at

    def take(self, form):
        v = struct.unpack_from("<" + form, self.data, self.at)
        self.at += struct.calcsize("<" + form)
        return v if len(v) > 1 else v[0]

    def text(self):
        n = shift = 0
        while True:
            c = self.take("B")
            n |= (c & 127) << shift
            shift += 7
            if c < 128:
                break
        self.at += n
        return self.data[self.at - n:self.at].decode()


def programs(data):
    """(processor, its program)"""
    magic, n = struct.unpack_from(">II", data, 0)
    if magic != 0xCAFEBABE:
        return [(CPUS.get(struct.unpack_from("<I", data, 4)[0], "other"), data)]
    parts = [struct.unpack_from(">IIIII", data, 8 + 20 * i) for i in range(n)]
    return [(CPUS.get(cpu, hex(cpu)), data[at:at + size]) for cpu, _, at, size, _ in parts]


def unpack(data, out):
    i = data.find(MARK)
    at = struct.unpack_from("<q", data, i - 8)[0] if i >= 8 else 0
    if not 0 < at < len(data):
        sys.exit("bundle: not a .NET program that is one file")
    r = Reader(data, at)
    major, _, count = r.take("IIi")
    r.text()  # the bundle's own name
    if major >= 2:
        r.take("qqqqQ")  # where two of the files are, and flags
    root = os.path.abspath(out)
    for _ in range(count):
        at, size = r.take("qq")
        packed = r.take("q") if major >= 6 else 0
        r.take("B")  # which kind of file
        path = os.path.abspath(os.path.join(root, r.text()))
        if not path.startswith(root + os.sep):
            sys.exit("bundle: a file with a path that leads elsewhere")
        body = data[at:at + (packed or size)]
        if packed:
            body = zlib.decompress(body, -15)
        if len(body) != size:
            sys.exit("bundle: a file that is damaged")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(body)
    return count


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as program:
        whole = program.read()
    for name, part in programs(whole):
        print(f"bundle: {name}: {unpack(part, os.path.join(sys.argv[2], name))} files")
