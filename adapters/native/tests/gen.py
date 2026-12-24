#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The sample client's signatures and hashes for its glue (tests/sample/native/).

    gen.py NM CLIENT_DIR > sample_gen.h

A signature is the first bytes of a function, with the bytes that Windows
changes when it loads the program at another address (the base relocations)
as wildcards: what a private part for a real client is written from.
"""
import hashlib
import struct
import subprocess
import sys

nm, folder = sys.argv[1:3]
exe = folder + "/sample.exe"
data = open(exe, "rb").read()


def u16(o):
    return struct.unpack_from("<H", data, o)[0]


def u32(o):
    return struct.unpack_from("<I", data, o)[0]


pe = u32(0x3C)
opt = pe + 24
plus = u16(opt) == 0x20B
base = struct.unpack_from("<Q", data, opt + 24)[0] if plus else u32(opt + 28)
dirs = opt + (112 if plus else 96)
sections = []
for i in range(u16(pe + 6)):
    h = opt + u16(pe + 20) + 40 * i
    sections.append((u32(h + 12), u32(h + 16), u32(h + 20), u32(h + 36)))


def offset(rva):
    for va, size, raw, _ in sections:
        if va <= rva < va + size:
            return rva - va + raw
    raise SystemExit("gen.py: rva %x is in no section" % rva)


moved = set()
at, left = u32(dirs + 40), u32(dirs + 44)
at = offset(at) if left else 0
while left > 8:
    page, size = u32(at), u32(at + 4)
    for k in range(at + 8, at + size, 2):
        kind, low = u16(k) >> 12, u16(k) & 0xFFF
        if kind:
            moved.update(range(page + low, page + low + (8 if kind == 10 else 4)))
    at, left = at + size, left - size

symbols = {}
for line in subprocess.check_output([nm, exe], text=True).splitlines():
    f = line.split()
    if len(f) == 3 and f[1] in "TtRrDd":
        name = f[2] if plus else f[2].removeprefix("_")
        symbols[name.lstrip("@").split("@")[0]] = int(f[0], 16) - base
code = sorted(symbols.values())


def signature(name, most=40):
    rva = symbols[name]
    end = min([r for r in code if r > rva] + [rva + most])
    o = offset(rva)
    pat = [None if rva + i in moved else data[o + i] for i in range(min(most, end - rva))]
    hits = 0
    for va, size, raw, flags in sections:
        if flags & 0x20000000:
            text = data[raw:raw + size]
            hits += sum(all(b is None or text[i + k] == b for k, b in enumerate(pat))
                        for i in range(len(text) - len(pat) + 1) if text[i] == pat[0])
    if hits != 1:
        raise SystemExit("gen.py: the signature of %s is there %d times" % (name, hits))
    return " ".join("??" if b is None else "%02X" % b for b in pat)


def sha(name):
    return hashlib.sha256(open(folder + "/" + name, "rb").read()).hexdigest()


print("/* made by adapters/native/tests/gen.py */")
for f in "add std fast receive connected fragile dial setting hangup".split():
    print('#define SIG_sample_%s "%s"' % (f, signature("sample_" + f)))
print('#define SIG_RADIO_TUNE "%s"' % signature("_ZN5Radio4tuneEi"))
print('#define SIG_RADIO_SAY "%s"' % signature("_ZN5Radio3sayEPKc"))
print('#define SIG_RADIO_FETCH "%s"' % signature("_ZN5Radio5fetchEi"))
print("#define OFF_sample_fast (%d)" % (symbols["sample_fast"] - symbols["sample_add"]))
print('#define SAMPLE_RADIO_VTABLE "_ZTV5Radio"')
print('#define SAMPLE_SCALE_SYMBOL "_ZN6Scaler5scaleEd"')
print('#define SAMPLE_SHA256 "%s"' % sha("sample.exe"))
print('#define SAMPLE_LIB_SHA256 "%s"' % sha("sample-lib.dll"))
for tail, name in (b"2", "MISSING"), (b"4", "TWICE"), (b"8", "BYTES"):
    print('#define SAMPLE_%s_SHA256 "%s"' % (name, hashlib.sha256(data + tail).hexdigest()))
