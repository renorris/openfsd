#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""tests/targets_check.py DIR...: are the files in DIR (searched with what is below) those of the build in
native/product.c, and does each target of native/sw_targets.h have its export there? Reads the files, runs nothing.
What is hooked must be code that no other export shares: else the hook would catch that one's calls too. Needs
nothing but python3; run it with -I, since DIR is not ours."""
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
NATIVE = os.path.join(HERE, "..", "native")


def exports(path):
    """name -> address, and the ranges of code"""
    with open(path, "rb") as f:
        d = f.read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[:2] != b"MZ" or d[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a program file")
    machine, nsect = struct.unpack_from("<HH", d, pe + 4)
    opt = pe + 24
    if machine != 0x8664 or struct.unpack_from("<H", d, opt)[0] != 0x20B:
        raise ValueError("not for x64")
    sect = opt + struct.unpack_from("<H", d, pe + 20)[0]
    maps, code = [], []
    for i in range(nsect):
        vsize, va, rsize, raw = struct.unpack_from("<IIII", d, sect + 40 * i + 8)
        maps.append((va, max(vsize, rsize), raw))
        if struct.unpack_from("<I", d, sect + 40 * i + 36)[0] & 0x20000000:
            code.append((va, va + vsize))

    def at(rva):
        for va, size, raw in maps:
            if va <= rva < va + size:
                return raw + rva - va
        raise ValueError("bad address %x" % rva)

    base, size = struct.unpack_from("<II", d, opt + 112)
    if base == 0:
        return {}, code
    t = at(base)
    nnames, funcs, names, ords = struct.unpack_from("<I", d, t + 24) + struct.unpack_from("<III", d, t + 28)
    out = {}
    for i in range(nnames):
        n = at(struct.unpack_from("<I", d, at(names) + 4 * i)[0])
        o = struct.unpack_from("<H", d, at(ords) + 2 * i)[0]
        rva = struct.unpack_from("<I", d, at(funcs) + 4 * o)[0]
        if not base <= rva < base + size:  # else it is another library's
            out[d[n:d.index(b"\0", n)].decode("ascii")] = rva
    return out, code


def main(dirs):
    if not dirs:
        sys.exit(__doc__)
    with open(os.path.join(NATIVE, "sw_targets.h"), encoding="ascii") as f:
        targets = re.findall(r'X\((\w), (\w+)\s*, (\w+)\s*, "([^"]+)"\)', f.read())
    with open(os.path.join(NATIVE, "product.c"), encoding="utf-8") as f:
        hashes = {p.split("\\\\")[-1].lower(): h
                  for p, h in re.findall(r'\{"([^"]+)", "([0-9a-f]{64})"\}', f.read())}
    found = {}
    for d in dirs:
        for root, _, files in os.walk(d):
            for name in files:
                found.setdefault(name.lower(), []).append(os.path.join(root, name))
    bad = 0
    for module in sorted({t[2] for t in targets}):
        name = module.lower() + ".dll"
        mine = [t for t in targets if t[2] == module]
        right = None
        for path in found.get(name, []):
            with open(path, "rb") as f:
                if hashlib.sha256(f.read()).hexdigest() == hashes.get(name):
                    right = path
        if name not in hashes:
            print("FAIL %s: not listed in product.c" % name)
            bad += 1
            continue
        if right is None:
            print("FAIL %s: %s" % (name, "not the listed build" if found.get(name) else "not there"))
            bad += 1
            continue
        names, code = exports(right)
        shared = {}
        for rva in names.values():
            shared[rva] = shared.get(rva, 0) + 1
        wrong = 0
        for kind, ident, _, symbol in mine:
            why = None
            if symbol not in names:
                why = "no such export"
            elif kind != "C" and shared[names[symbol]] > 1:
                why = "hooked, but shares its code with another export"
            elif kind != "C" and not any(a <= names[symbol] < b for a, b in code):
                why = "hooked, but not code"
            if why:
                print("FAIL %s %s: %s" % (name, ident, why))
                wrong += 1
        bad += wrong
        print("%-4s %-16s %3d targets, %2d hooked" % ("FAIL" if wrong else "ok", name, len(mine),
                                                       sum(t[0] != "C" for t in mine)))
    print("%d targets, %d wrong" % (len(targets), bad))
    return bad != 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
