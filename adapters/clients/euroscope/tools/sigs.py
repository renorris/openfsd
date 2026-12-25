#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Byte signatures for functions of EuroScope.exe: python3 -I sigs.py EXE LIST > targets.inc

LIST: "name hexva" per line. Absolute addresses (from .reloc) and rel32 operands are wildcards. The
pattern grows from the function's first byte until it occurs exactly once in the executable sections;
a function that never gets there is an error. Reads the program, never runs it.
"""
import struct, sys, re, subprocess

exe, lst = sys.argv[1], sys.argv[2]
b = open(exe, 'rb').read()
pe = struct.unpack_from('<I', b, 0x3c)[0]
nsec, optsz = struct.unpack_from('<H', b, pe + 6)[0], struct.unpack_from('<H', b, pe + 20)[0]
base = struct.unpack_from('<I', b, pe + 24 + 28)[0]
relrva, relsz = struct.unpack_from('<II', b, pe + 24 + 96 + 5 * 8)
secs = []
for i in range(nsec):
    o = pe + 24 + optsz + 40 * i
    vs, va, rs, ro = struct.unpack_from('<IIII', b, o + 8)
    secs.append((va, vs, ro, rs, struct.unpack_from('<I', b, o + 36)[0]))
def off(rva):
    for va, vs, ro, rs, _ in secs:
        if va <= rva < va + rs: return ro + rva - va
    raise SystemExit('rva %x is not in the file' % rva)
rel, p = set(), 0
ro = off(relrva)
while p < relsz:
    page, size = struct.unpack_from('<II', b, ro + p)
    if size < 8: break
    for i in range((size - 8) // 2):
        e = struct.unpack_from('<H', b, ro + p + 8 + 2 * i)[0]
        if e >> 12 == 3: rel.add(page + (e & 0xfff))
    p += size
code = [(va, b[ro:ro + min(rs, vs)]) for va, vs, ro, rs, ch in secs if ch & 0x20000000]

def insns(va, n):
    t = subprocess.run(['objdump', '-d', '--start-address=0x%x' % va, '--stop-address=0x%x' % (va + n), exe],
                       capture_output=True, text=True).stdout
    for l in t.splitlines():
        m = re.match(r'\s*([0-9a-f]+): ((?:[0-9a-f]{2} )+)', l)
        if m: yield int(m.group(1), 16), bytes.fromhex(m.group(2).replace(' ', ''))

def sig(va):
    pat = []
    for a, raw in insns(va, 260):
        if len(pat) + len(raw) > 250: break
        w = [False] * len(raw)
        for i in range(len(raw)):
            if a - base + i in rel:
                for k in range(i, min(i + 4, len(raw))): w[k] = True
        if raw[0] in (0xe8, 0xe9) and len(raw) == 5 or raw[0] == 0x0f and 0x80 <= raw[1] < 0x90 and len(raw) == 6:
            for k in range(len(raw) - 4, len(raw)): w[k] = True
        pat += [None if x else c for c, x in zip(raw, w)]
        if len(pat) < 24: continue
        rx = re.compile(b''.join(b'.' if c is None else re.escape(bytes([c])) for c in pat), re.S)
        hits = []
        for sva, data in code:
            i = 0
            while len(hits) < 2:
                m = rx.search(data, i)
                if not m: break
                hits.append(sva + base + m.start()); i = m.start() + 1
        if hits == [va]: return ' '.join('??' if c is None else '%02X' % c for c in pat)
        if va not in hits and len(hits) < 2: raise SystemExit('%x does not match itself' % va)
    return None

bad = 0
for l in open(lst):
    l = l.split('#')[0].split()
    if not l: continue
    s = sig(int(l[1], 16))
    if not s: print('// %s %s: NOT UNIQUE' % (l[0], l[1])); bad += 1
    else: print('#define SIG_%s "%s"' % (l[0], s))
sys.stderr.write('%d not unique\n' % bad)
sys.exit(1 if bad else 0)
