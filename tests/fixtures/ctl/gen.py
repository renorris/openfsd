#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Independent encoder for what servers say to each other about voice, written from the
# comments in src/ctl/wire.h and src/ctl/vwire.h, not from the C code. Writes voice.tsv
# next to this file; --check compares instead (exit 1 on a difference).
import os
import struct
import sys

END, ONE, TWO, INFO = range(4)
RX, TX, GROUND = 1, 2, 4
RECORDING = 1
PILOT, ATC = 1, 2


def hello(role, link, num, inc, caps=None):
    b = b'OFCT' + struct.pack('>BBBHQ', 1, role, link, num, inc)
    return b if caps is None else b + struct.pack('>I', caps)


def cell(khz, lat, lon, height):
    return khz.to_bytes(3, 'big') + bytes([lat, lon, height])


def mute(cid, version, by, left, keep):
    return struct.pack('>IIHII', cid, version, by, left, keep)


def radios(rs, table=None, nplaces=None, nradios=None):
    """rs: (khz, flags, group, [place, ...]); the table in the order in which places first appear."""
    if table is None:
        table = []
        for r in rs:
            table += [p for p in r[3] if p not in table]
    b = bytes([len(table) if nplaces is None else nplaces])
    for lat, lon, alt in table:
        b += struct.pack('>IIi', lat, lon, alt)
    b += bytes([len(rs) if nradios is None else nradios])
    for khz, flags, group, at in rs:
        mask = sum(1 << table.index(p) for p in at)
        b += khz.to_bytes(3, 'big') + bytes([flags, group]) + mask.to_bytes(8, 'big')
    return b


def info(session, flags, kind, label, body):
    return struct.pack('>QBBB', session, flags, kind, len(label)) + label + body


def record(kind, tx, body):
    return struct.pack('>HH', kind << 14 | len(body), tx) + body


def voice(inc, number, *records):
    return struct.pack('>IH', inc, number) + b''.join(records)


def tail(seq, *frames):
    """docs/protocol-v2-voice.md: little endian, unlike everything between servers."""
    b = struct.pack('<H', seq)
    if len(frames) == 2:
        b += bytes([len(frames[0])])
    return b + b''.join(frames)


def site(i):
    return (0x66000000 + i * 0x10000, 0xfb000000 + i * 0x20000, 5000 + i)


DUB = (0x65FA0000, 0xFB8AB000, 304800)
F1, F2 = bytes([0x78, 1, 2, 3]), bytes([0x78, 4, 5])
SID = 0x0002123456789abc
air = radios([(122800, 0, 0, [DUB])])
pilot = info(SID, 0, PILOT, b'EIN1', air)
# three radios with 40 sites each: two have the same, the third 24 others and 16 of theirs
wide = radios([(124650, GROUND, 0, [site(i) for i in range(40)]),
               (132150, GROUND, 0, [site(i) for i in range(40)]),
               (121500, GROUND, 0, [site(i) for i in range(24, 64)])])
full = radios([(118000 + 25 * r, GROUND | RX | TX, 1 + r % 32, [site(i) for i in range(64)]) for r in range(32)])

GOOD = [
    ('hello of a server without caps', 'hello', hello(1, 2, 7, 0x0102030405060708)),
    ('hello', 'hello', hello(1, 2, 7, 0x0102030405060708, 1)),
    ('caps', 'caps', struct.pack('>I', 1)),
    ('cell', 'cell', cell(122800, 0x65, 0xfb, 8)),
    ('cell of all channels', 'cell', cell(0, 255, 255, 255)),
    ('mute', 'mute', mute(1005, 0xfffffff1, 0x0203, 900, 3600)),
    ('mute lifted', 'mute', mute(1005, 2, 3, 0, 3600)),
    ('an aircraft', 'radios', air),
    ('two coupled radios of a controller', 'radios',
     radios([(124650, GROUND | RX | TX, 1, [site(0)]), (132150, GROUND | RX | TX, 1, [site(1), site(0)])])),
    ('three radios with 40 sites each', 'radios', wide),
    ('32 radios with 64 sites each', 'radios', full),
    ('no radio', 'radios', radios([])),
    ('radio without a place', 'radios', radios([(8891, TX, 0, [])])),
    ('pilot', 'info', pilot),
    ('recording', 'info', info(SID, RECORDING, ATC, b'EIDW_ATIS', radios([(124525, GROUND, 0, [site(3)])]))),
    ('without a name', 'info', info(SID, 0, PILOT, b'', air)),
    ('info of a later version', 'info', pilot + b'more'),
    ('one datagram', 'voice', voice(0xa1b2c3d5, 65535, record(INFO, 513, pilot), record(ONE, 513, tail(1000, F1)),
                                    record(TWO, 514, tail(7, F1, F2)), record(END, 515, tail(9)))),
    ('empty datagram', 'voice', voice(1, 2)),
]
BAD = [
    ('hello too short', 'hello', hello(1, 2, 7, 1)[:16]),
    ('65 places', 'radios', radios([], [site(i) for i in range(65)])),
    ('33 radios', 'radios', radios([(118000, 0, 0, [DUB])] * 33)),
    ('a place past the table', 'radios', air[:-8] + (2).to_bytes(8, 'big')),
    ('the 64th place of 63', 'radios', radios([(118000, 0, 0, [])], [site(i) for i in range(63)])[:-8]
     + (1 << 63).to_bytes(8, 'big')),
    ('frequency 0', 'radios', radios([(0, 0, 0, [DUB])])),
    ('more places than bytes', 'radios', radios([(122800, 0, 0, [DUB])], nplaces=64)),
    ('more radios than bytes', 'radios', radios([(122800, 0, 0, [DUB])], nradios=32)),
    ('255 places', 'radios', b'\xff' * 1200),
    ('no session', 'info', info(0, 0, PILOT, b'EIN1', air)),
    ('no radio', 'info', info(SID, 0, PILOT, b'EIN1', radios([]))),
    ('name of 11 bytes', 'info', info(SID, 0, PILOT, b'EIN12345678', air)),
    ('name with a NUL', 'info', info(SID, 0, PILOT, b'EI\x001', air)),
    ('name past the end', 'info', info(SID, 0, PILOT, b'', b'')[:-1] + b'\x04EI'),
    ('datagram without a number', 'voice', voice(1, 2)[:5]),
    ('half a record head', 'voice', voice(1, 2) + b'\x40\x05\x00'),
    ('record past the end', 'voice', voice(1, 2, record(ONE, 1, tail(1, F1)))[:-1]),
    ('record of 16383 bytes', 'voice', voice(1, 2) + b'\x7f\xff\x00\x01' + F1),
]

lines = ['# What servers say to each other about voice (src/ctl/wire.h, src/ctl/vwire.h).',
         '# name<TAB>hello | caps | cell | mute | radios | info | voice, with "bad-" in front for one to refuse<TAB>hex bytes',
         '# Produced by an independent encoder (gen.py), not by src/ctl/vwire.c; tests/unit/test_ctl_voice.c',
         '# holds the field values and checks the C code against these bytes in both directions.']
lines += ['%s\t%s\t%s' % (name, kind, b.hex()) for name, kind, b in GOOD]
lines += ['%s\tbad-%s\t%s' % (name, kind, b.hex()) for name, kind, b in BAD]
out = '\n'.join(lines) + '\n'
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'voice.tsv')
if '--check' in sys.argv[1:]:
    with open(path) as f:
        if f.read() != out:
            sys.exit('voice.tsv differs from gen.py')
else:
    with open(path, 'w') as f:
        f.write(out)
    for name, kind, b in GOOD:
        print('%-36s %5d bytes' % (name, len(b)))
