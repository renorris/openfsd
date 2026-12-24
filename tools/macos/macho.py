#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""The macOS client's program file, looked at without macOS.

    tools/macos/macho.py sdk FILE 15.5         say that FILE (one processor) was made for macOS 15.5
    tools/macos/macho.py check FILE VERSION    is it what a release needs?

macOS treats a program differently depending on the system version it was made
for. The cross-compiler writes its own newest; build.sh writes the one that the
client was tried with. That comes before signing.
"""
import struct
import sys
from pathlib import Path

CPUS = {0x0100000C: "arm64", 0x01000007: "x86_64"}
BUILD_VERSION, CODE_SIGNATURE, LOAD_DYLIB = 0x32, 0x1D, 0x0C


def commands(data, base):
    """(command, where it is, its size) of the program that starts at base"""
    magic, _, _, _, n = struct.unpack_from("<IIIII", data, base)
    if magic != 0xFEEDFACF:
        sys.exit("macho: not a 64-bit macOS program")
    at = base + 32
    for _ in range(n):
        cmd, size = struct.unpack_from("<II", data, at)
        yield cmd & 0x7FFFFFFF, at, size
        at += size


def number(text):
    major, minor = (int(p) for p in text.split("."))
    return major << 16 | minor << 8


def set_sdk(path, version):
    data = bytearray(path.read_bytes())
    found = [at for cmd, at, _ in commands(data, 0) if cmd == BUILD_VERSION]
    if len(found) != 1:
        sys.exit("macho: no single build version in it")
    struct.pack_into("<I", data, found[0] + 16, number(version))
    path.write_bytes(data)


def check(path, version):
    data = path.read_bytes()
    magic, n = struct.unpack_from(">II", data, 0)
    if magic != 0xCAFEBABE:
        sys.exit("macho: not one program for both processors")
    wrong, seen = [], []
    libs = {line.split()[1] for line in (Path(__file__).parent / "stubs.txt").read_text().splitlines()
            if line and line[0] not in " #"} | {"/usr/lib/libSystem.B.dylib"}
    for i in range(n):
        cpu, _, offset, size, _ = struct.unpack_from(">IIIII", data, 8 + 20 * i)
        name = CPUS.get(cpu, hex(cpu))
        seen.append(name)
        signed = False
        for cmd, at, _ in commands(data, offset):
            if cmd == BUILD_VERSION:
                platform, minos, _ = struct.unpack_from("<III", data, at + 8)
                if platform != 1 or minos != number("11.0"):
                    wrong.append(f"{name}: not for macOS 11.0 and newer")
            elif cmd == CODE_SIGNATURE:
                signed = True
            elif cmd == LOAD_DYLIB:
                start = at + struct.unpack_from("<I", data, at + 8)[0]
                lib = data[start:data.index(b"\0", start)].decode()
                if lib not in libs:
                    wrong.append(f"{name}: needs {lib}")
        if not signed:
            wrong.append(f"{name}: not signed, Apple silicon would not start it")
        if version.encode() + b"\0" not in data[offset:offset + size]:
            wrong.append(f"{name}: is not {version}")
    if sorted(seen) != ["arm64", "x86_64"]:
        wrong.append(f"for {', '.join(seen)} only")
    for w in wrong:
        print("macho:", w)
    print(f"macho: {path.name}: {', '.join(seen)}, {version}: {'NOT ok' if wrong else 'ok'}")
    return bool(wrong)


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] not in ("sdk", "check"):
        sys.exit(__doc__)
    if sys.argv[1] == "sdk":
        set_sdk(Path(sys.argv[2]), sys.argv[3])
    else:
        sys.exit(check(Path(sys.argv[2]), sys.argv[3]))
