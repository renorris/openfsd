#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Opus packets for tests/unit/test_opus.c, written from RFC 6716 section 3, not
# from src/v2/opus.c. Each packet is put together from its parts, so what it is
# (or which rule it breaks) is known from how it was made; read() below, a
# second reading of the RFC, has to agree, and says what is left of a packet
# that is cut short. Writes opus.tsv next to this file; --check compares
# instead (exit 1 on a difference).
import os
import sys

MS = {'silk': (10, 20, 40, 60), 'hybrid': (10, 20), 'celt': (2.5, 5, 10, 20)}
US = [int(ms * 1000) for mode, bandwidths in (('silk', 3), ('hybrid', 2), ('celt', 4))
      for _ in range(bandwidths) for ms in MS[mode]]
assert len(US) == 32


# ---- putting packets together ------------------------------------------------

def toc(config, code, stereo=0):
    return bytes([config * 8 + stereo * 4 + code])

def length(n):
    """Section 3.2.1."""
    if n < 252:
        return bytes([n])
    first = 252 + n % 4
    return bytes([first, (n - first) // 4])

def frames(*sizes):
    """Contents that show in the file where a frame begins and ends."""
    return b''.join(bytes([0xa1 + i % 15]) * n for i, n in enumerate(sizes))

def counted(config, sizes, vbr, stereo=0, pad=None, fill=0, m=None):
    """Code 3. pad: the counting bytes; the padding they call for is added."""
    m = len(sizes) if m is None else m
    out = toc(config, 3, stereo) + bytes([vbr * 128 + (pad is not None) * 64 + m]) + bytes(pad or [])
    if vbr:
        out += b''.join(length(n) for n in sizes[:-1])
    return out + frames(*sizes) + bytes([fill]) * sum(254 if c == 255 else c for c in pad or [])

def shortest(config, stereo, parts):
    """The shortest packet with these frames."""
    even = len({len(f) for f in parts}) == 1
    if len(parts) <= 2:
        head = toc(config, 0 if len(parts) == 1 else 1 if even else 2, stereo)
    else:
        head = toc(config, 3, stereo) + bytes([128 * (not even) + len(parts)])
    return head + b''.join(length(len(f)) for f in parts[:-1] if not even) + b''.join(parts)


# ---- the second reading ------------------------------------------------------

def read(pkt, parts=None):
    """The seven columns of a well-formed packet, or the rule that is broken.
    parts, a list, gets the frames."""
    if not pkt:
        return 'R1'
    config, stereo, code = pkt[0] // 8, pkt[0] // 4 % 2, pkt[0] % 4
    body, m, vbr, added = pkt[1:], (1, 2, 2, 0)[code], 0, 0
    if code == 3:
        if not body:
            return 'R6'
        vbr, padded, m = body[0] // 128, body[0] // 64 % 2, body[0] % 64
        rule = 'R7' if vbr else 'R6'
        body = body[1:]
        if m == 0 or m * US[config] > 120000:
            return 'R5'
        if padded:
            chain = len(body) - len(body.lstrip(b'\xff')) + 1
            added = chain + 254 * (chain - 1) + (body[chain - 1] if chain <= len(body) else 0)
            if chain > len(body) or added > len(pkt) - 2:
                return rule
            body = body[chain:len(body) - (added - chain)]
    if code == 2 or vbr:
        sizes = []
        for _ in range(m - 1):
            need = 2 if body[:1] >= b'\xfc' else 1
            if len(body) < need:
                return 'R4' if code == 2 else 'R7'
            sizes.append(sum(a * b for a, b in zip(body[:need], (1, 4))))
            body = body[need:]
        sizes.append(len(body) - sum(sizes))
        if sizes[-1] < 0:
            return 'R4' if code == 2 else 'R7'
    else:
        if len(body) % m:
            return 'R3' if code == 1 else 'R6'
        sizes = [len(body) // m] * m
    if max(sizes) > 1275:
        return 'R2'
    if parts is not None:
        parts += [body[sum(sizes[:i]):sum(sizes[:i + 1])] for i in range(m)]
    return (config, stereo, m, vbr, m * US[config], min(added, 65535), max(sizes))


# ---- the file ----------------------------------------------------------------

def packed(data):
    """Hex, with a run of 8 or more of the same byte as XX*N."""
    out, i = [], 0
    while i < len(data):
        n = 1
        while i + n < len(data) and data[i + n] == data[i]:
            n += 1
        if n >= 8:
            out.append('%02x*%d' % (data[i], n))
        elif out and '*' not in out[-1]:
            out[-1] += data[i:i + n].hex()
        else:
            out.append(data[i:i + n].hex())
        i += n
    return ' '.join(out) or '-'

LINES = ['# Opus packets and what the framing of RFC 6716 section 3 makes of them.',
         '# name<TAB>packet<TAB>ok<TAB>config stereo frames vbr us padding largest (v2_opus_info)',
         '# name<TAB>packet<TAB>bad<TAB>the rule of section 3.4 it breaks',
         '# name<TAB>packet<TAB>bare<TAB>the shortest packet with the same frames, for ok ones that are longer',
         '# name<TAB>packet<TAB>cut<TAB>how many frames its first 0, 1, 2... bytes hold as a packet, 0: malformed',
         '# Bytes are hex; XX*N is the byte XX N times, - is nothing. Written by opus_gen.py.']
NAMES = set()

def row(name, pkt, kind, value):
    assert (name, kind) not in NAMES, name
    NAMES.add((name, kind))
    LINES.append('\t'.join((name, packed(pkt), kind, value)))

def ok(name, pkt, config, m, largest, stereo=0, vbr=0, padding=0):
    want = (config, stereo, m, vbr, m * US[config], padding, largest)
    parts, again = [], []
    assert read(pkt, parts) == want, (name, read(pkt), want)
    row(name, pkt, 'ok', ' '.join(map(str, want)))
    bare = shortest(config, stereo, parts)
    if bare != pkt:
        assert len(bare) < len(pkt), name
        read(bare, again)
        assert again == parts, name
        row(name, pkt, 'bare', packed(bare))

def bad(name, pkt, rule):
    assert read(pkt) == rule, (name, read(pkt), rule)
    row(name, pkt, 'bad', rule)

def cut(name, pkt):
    got = [read(pkt[:n]) for n in range(len(pkt) + 1)]
    row(name, pkt, 'cut', packed(bytes(0 if isinstance(g, str) else g[2] for g in got)))

# the examples of section 3.3
ok('rfc-figure-8', toc(1, 0) + frames(40), 1, 1, 40)
ok('rfc-figure-9', toc(29, 1) + frames(15, 15), 29, 2, 15)
ok('rfc-figure-10', counted(15, (50, 60), 1), 15, 2, 60, vbr=1)
ok('rfc-figure-11', counted(31, (70,) * 4, 0, stereo=1), 31, 4, 70, stereo=1)

# every configuration with every code, and as many frames as 120 ms hold
for c in range(32):
    most = 120000 // US[c]
    ok('config-%d-code-0' % c, toc(c, 0) + frames(9), c, 1, 9)
    ok('config-%d-code-0-stereo' % c, toc(c, 0, 1) + frames(9), c, 1, 9, stereo=1)
    ok('config-%d-code-1' % c, toc(c, 1) + frames(4, 4), c, 2, 4)
    ok('config-%d-code-2' % c, toc(c, 2) + length(3) + frames(3, 5), c, 2, 5)
    ok('config-%d-code-3' % c, counted(c, (3, 3), 0), c, 2, 3)
    ok('config-%d-code-3-vbr' % c, counted(c, (6, 2), 1), c, 2, 6, vbr=1)
    ok('config-%d-120ms' % c, counted(c, (1,) * most, 0), c, most, 1)
    ok('config-%d-120ms-vbr' % c, counted(c, (1,) * most, 1), c, most, 1, vbr=1)
    bad('config-%d-too-long' % c, counted(c, (1,) * (most + 1), 0), 'R5')
    bad('config-%d-too-long-vbr' % c, counted(c, (1,) * (most + 1), 1), 'R5')

# frame lengths: both forms, and where one becomes the other
for n in (0, 1, 2, 250, 251, 252, 253, 254, 255, 256, 259, 260, 1023, 1024, 1271, 1272, 1274, 1275):
    ok('length-%d-code-0' % n, toc(9, 0) + frames(n), 9, 1, n)
    ok('length-%d-code-1' % n, toc(8, 1) + frames(n, n), 8, 2, n)
    ok('length-%d-code-2' % n, toc(8, 2) + length(n) + frames(n, 1), 8, 2, max(n, 1))
    ok('length-%d-code-3' % n, counted(8, (n,) * 3, 0), 8, 3, n)
    ok('length-%d-code-3-vbr' % n, counted(8, (2, n, 1), 1), 8, 3, max(n, 2), vbr=1)
ok('largest-is-last', counted(24, (1, 300, 2, 1275), 1), 24, 4, 1275, vbr=1)
ok('one-frame-code-3', counted(9, (45,), 0), 9, 1, 45)
ok('one-frame-code-3-vbr', counted(9, (45,), 1), 9, 1, 45, vbr=1)
ok('largest-packet', counted(16, (1275,) * 48, 0), 16, 48, 1275)
ok('largest-packet-vbr', counted(16, (1275,) * 48, 1), 16, 48, 1275, vbr=1)

# frames of nothing (DTX, or lost on the way)
ok('empty-code-2', toc(8, 2) + length(0), 8, 2, 0)
ok('empty-first', toc(8, 2) + length(0) + frames(0, 30), 8, 2, 30)
ok('empty-last', toc(8, 2) + length(30) + frames(30, 0), 8, 2, 30)
ok('empty-48', counted(28, (0,) * 48, 0), 28, 48, 0)
ok('empty-48-vbr', counted(28, (0,) * 48, 1), 28, 48, 0, vbr=1)

# padding: the byte 255 is 254 bytes and one more counting byte
for pad in ((0,), (1,), (254,), (255, 0), (255, 1), (255, 254), (255, 255, 0), (255, 255, 255, 7)):
    p = '-'.join(map(str, pad))
    total = len(pad) + sum(min(c, 254) for c in pad)
    ok('padding-' + p, counted(9, (30,), 0, pad=pad), 9, 1, 30, padding=total)
    ok('padding-%s-vbr' % p, counted(8, (7, 300, 30), 1, pad=pad), 8, 3, 300, vbr=1, padding=total)
ok('padding-not-zero', counted(9, (30,), 0, pad=(20,), fill=0x5a), 9, 1, 30, padding=21)
ok('padding-only', counted(8, (0, 0), 0, pad=(20,)), 8, 2, 0, padding=21)
ok('padding-more-than-16-bits', counted(9, (30,), 0, pad=(255,) * 300 + (3,)), 9, 1, 30, padding=65535)

# every rule broken
bad('nothing', b'', 'R1')
bad('frame-1276-code-0', toc(9, 0) + frames(1276), 'R2')
bad('frame-1276-code-1', toc(8, 1) + frames(1276, 1276), 'R2')
bad('frame-1276-code-2', toc(8, 2) + length(5) + frames(5, 1276), 'R2')
bad('frame-1276-code-3', counted(8, (1276,) * 3, 0), 'R2')
bad('frame-1276-code-3-vbr', counted(8, (5, 5, 1276), 1), 'R2')
bad('frame-1276-padded', counted(9, (1276,), 0, pad=(4,)), 'R2')
bad('frame-65536-code-0', toc(9, 0) + frames(65536), 'R2')  # 0 in 16 bits
bad('odd-body-code-1', toc(8, 1) + frames(4, 5), 'R3')
bad('one-byte-code-1', toc(8, 1) + frames(1), 'R3')
bad('no-length-code-2', toc(8, 2), 'R4')
bad('half-a-length-code-2', toc(8, 2) + b'\xfc', 'R4')
bad('first-frame-missing-code-2', toc(8, 2) + length(1), 'R4')
bad('first-frame-short-code-2', toc(8, 2) + length(31) + frames(30), 'R4')
bad('first-frame-short-code-2-long', toc(8, 2) + length(1275) + frames(1274), 'R4')
bad('no-frames', counted(9, (), 0), 'R5')
bad('no-frames-body', counted(9, (30,), 0, m=0), 'R5')
bad('no-frames-vbr', counted(9, (30,), 1, m=0), 'R5')
bad('63-frames', counted(28, (1,) * 63, 0), 'R5')
bad('no-count', toc(9, 3), 'R6')
bad('uneven', counted(8, (4, 4, 5), 0), 'R6')
bad('uneven-less-than-one-each', counted(8, (1, 1), 0, m=3), 'R6')
bad('uneven-by-padding', counted(8, (4, 4), 0, pad=(3,))[:-1], 'R6')
bad('padding-not-counted', toc(9, 3) + b'\x41', 'R6')
bad('padding-missing', toc(9, 3) + b'\x41\x01', 'R6')
bad('padding-one-short', toc(9, 3) + b'\x41\x14' + bytes(19), 'R6')
bad('padding-chain-ends', toc(9, 3) + b'\x41\xff' + bytes(253), 'R6')
bad('padding-chain-no-next', toc(9, 3) + b'\x41' + b'\xff' * 9, 'R6')
bad('padding-chain-next-is-padding', toc(9, 3) + b'\x41\xff\x01' + bytes(254), 'R6')
bad('no-lengths-vbr', counted(8, (0, 0, 0), 1)[:2], 'R7')
bad('a-length-missing-vbr', counted(8, (0, 0, 0), 1)[:3], 'R7')
bad('half-a-length-vbr', toc(8, 3) + b'\x83\x00\xfc', 'R7')
bad('a-frame-short-vbr', counted(8, (9, 9, 0), 1)[:-1], 'R7')
bad('padding-takes-a-length', toc(8, 3) + b'\xc3\x02' + length(0) * 2, 'R7')
bad('padding-takes-half-a-length', toc(8, 3) + b'\xc2\x01' + length(252), 'R7')
bad('padding-takes-a-frame', toc(8, 3) + b'\xc2\x02' + length(9) + frames(9) + b'\x00', 'R7')
bad('padding-not-counted-vbr', toc(8, 3) + b'\xc2', 'R7')

# cut short after every byte
cut('cut-code-0', toc(9, 0) + frames(20))
cut('cut-code-1', toc(8, 1) + frames(10, 10))
cut('cut-code-2', toc(8, 2) + length(8) + frames(8, 12))
cut('cut-code-2-long', toc(8, 2) + length(300) + frames(300, 9))
cut('cut-code-2-last-too-large', toc(8, 2) + length(2) + frames(2, 1290))
cut('cut-code-3', counted(28, (5,) * 5, 0))
cut('cut-code-3-vbr', counted(28, (5, 0, 260, 3, 8), 1))
cut('cut-padding', counted(8, (6, 6, 6), 0, pad=(9,)))
cut('cut-padding-vbr', counted(8, (6, 2, 7), 1, pad=(9,)))
cut('cut-padding-chain', counted(8, (6, 6), 0, pad=(255, 255, 3)))
cut('cut-padding-chain-vbr', counted(8, (6, 260, 4), 1, pad=(255, 255, 3)))

out = '\n'.join(LINES) + '\n'
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'opus.tsv')
if '--check' in sys.argv[1:]:
    with open(path) as f:
        if f.read() != out:
            sys.exit('opus.tsv differs from opus_gen.py')
else:
    with open(path, 'w') as f:
        f.write(out)
    print('%d rows, %d bytes' % (len(NAMES), len(out)))
