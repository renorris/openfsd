#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Independent encoder for the v2 VOICE golden bodies and the framing of a LOOP_PUT
# recording, written from docs/protocol-v2-voice.md, not from src/v2/voice.c.
# Writes bodies.tsv next to this file; --check compares instead (exit 1 on a
# difference).
import os
import struct
import sys

END, TWO, COUPLED = 0x01, 0x02, 0x20


def vint(v):
    out = b''
    while v >= 0x80:
        out += bytes([(v & 0x7f) | 0x80])
        v >>= 7
    return out + bytes([v])


def u16(v):
    return struct.pack('<H', v)


def opus(n, salt=0):
    """n bytes in the shape of one 20 ms mono Opus packet: a table of contents byte, then any bytes."""
    return bytes([0x78]) + bytes((0x11 * (i + 1) + salt) & 0xff for i in range(n - 1))


def tail(seq, frames):
    """seq and frames: what a client's body and every listener's body end in."""
    assert len(frames) <= 2
    b = u16(seq)
    if len(frames) == 2:
        b += vint(len(frames[0]))
    return b + b''.join(frames)


def flags(frames):
    return [END, 0, TWO][len(frames)]


def client(gen, radios, seq, *frames):
    mask = 0
    for r in radios:
        mask |= 1 << r
    return bytes([flags(frames), gen]) + vint(mask) + tail(seq, frames)


def server(tx, heard, seq, *frames, coupled=False):
    f = flags(frames) | (len(heard) - 1) << 2 | (COUPLED if coupled else 0)
    return bytes([f]) + b''.join(bytes([r, q]) for r, q in heard) + u16(tx) + tail(seq, frames)


def recording(*frames):
    return b''.join(vint(len(f)) + f for f in frames)


A, B = opus(12), opus(9, 5)
SHORT = opus(1)

GOOD = [
    ('client-one', 'client', client(5, [1], 1000, A)),
    ('client-two-radios', 'client', client(5, [0, 1], 1001, SHORT)),
    ('client-radio-31', 'client', client(255, [31], 65535, SHORT)),
    ('client-copy', 'client', client(5, [1], 1000, A, B)),
    ('client-longest', 'client', client(0, [0, 7, 31], 0, opus(160), opus(160, 9))),
    ('client-end', 'client', client(5, [1], 1004)),
    ('server-one', 'server', server(300, [(0, 188)], 1000, A)),
    ('server-two-radios', 'server', server(300, [(2, 255), (0, 26)], 1001, SHORT)),
    ('server-coupled', 'server', server(1, [(3, 87)], 1001, SHORT, coupled=True)),
    ('server-copy', 'server', server(300, [(0, 188)], 1000, A, B)),
    ('server-longest', 'server', server(65535, [(24 + i, 255 - i) for i in range(8)], 65535, opus(160), opus(160, 9),
                                        coupled=True)),
    ('server-end', 'server', server(300, [(0, 188)], 1004)),
    ('recording', 'recording', recording(A, SHORT, opus(130), B)),
]

c, s = client(5, [1], 1000, A), server(300, [(0, 188)], 1000, A)
AT = len(c) - len(A)   # of the frame in c
BAD = [
    ('client: empty', 'client', b''),
    ('client: flag bit 2, a server\'s', 'client', bytes([0x04]) + c[1:]),
    ('client: coupled, a server\'s', 'client', bytes([COUPLED]) + c[1:]),
    ('client: flag bit 6', 'client', bytes([0x40]) + c[1:]),
    ('client: flag bit 7', 'client', bytes([0x80]) + c[1:]),
    ('client: no radio', 'client', c[:2] + b'\x00' + c[3:]),
    ('client: radio mask not minimal', 'client', c[:2] + b'\x82\x00' + c[3:]),
    ('client: radio mask over 32 bits', 'client', c[:2] + vint(1 << 32) + c[3:]),
    ('client: no frame and no END', 'client', c[:AT]),
    ('client: half a seq', 'client', c[:AT - 1]),
    ('client: END with a frame', 'client', bytes([END]) + c[1:]),
    ('client: END and TWO', 'client', bytes([END | TWO]) + c[1:AT]),
    ('client: frame of 161 bytes', 'client', c[:AT] + opus(161)),
    ('client: first of two frames empty', 'client', bytes([TWO]) + c[1:AT] + b'\x00' + B),
    ('client: second of two frames empty', 'client', bytes([TWO]) + c[1:AT] + vint(len(A)) + A),
    ('client: first of two frames past the end', 'client', bytes([TWO]) + c[1:AT] + vint(len(A) + 1) + A),
    ('client: first of two frames of 161 bytes', 'client', bytes([TWO]) + c[1:AT] + vint(161) + opus(161) + B),
    ('client: second of two frames of 161 bytes', 'client', bytes([TWO]) + c[1:AT] + vint(len(A)) + A + opus(161)),
    ('client: length of a frame not minimal', 'client', bytes([TWO]) + c[1:AT] + bytes([0x80 | len(A), 0]) + A + B),
    ('server: empty', 'server', b''),
    ('server: flag bit 6', 'server', bytes([0x40]) + s[1:]),
    ('server: flag bit 7', 'server', bytes([0x80]) + s[1:]),
    ('server: quality 25', 'server', s[:2] + bytes([25]) + s[3:]),
    ('server: quality 0', 'server', s[:2] + bytes([0]) + s[3:]),
    ('server: radio 32', 'server', s[:1] + bytes([32]) + s[2:]),
    ('server: a radio twice', 'server', server(300, [(2, 255), (2, 26)], 1001, SHORT)),
    ('server: tx 0', 'server', server(0, [(0, 188)], 1000, A)),
    ('server: ends in the pairs', 'server', bytes([0x1c]) + bytes([0, 188, 1, 187])),
    ('server: no frame and no END', 'server', s[:len(s) - len(A)]),
    ('server: END with a frame', 'server', bytes([END]) + s[1:]),
    ('server: END and TWO', 'server', bytes([END | TWO]) + s[1:len(s) - len(A)]),
    ('server: frame of 161 bytes', 'server', s[:len(s) - len(A)] + opus(161)),
    ('recording: length past the end', 'recording', recording(A, B)[:-1]),
    ('recording: empty packet', 'recording', recording(A) + b'\x00' + recording(B)),
    ('recording: packet of 161 bytes', 'recording', vint(161) + opus(161)),
]

lines = ['# v2 VOICE golden bodies and LOOP_PUT recordings (docs/protocol-v2-voice.md).',
         '# name<TAB>client | server | recording, with "bad-" in front for one to refuse<TAB>hex bytes',
         '# Produced by an independent encoder (gen.py) written from the spec, not by src/v2/voice.c;',
         '# tests/unit/test_v2_voice.c holds the field values and checks the C code against these',
         '# bytes in both directions.']
lines += ['%s\t%s\t%s' % (name, kind, b.hex()) for name, kind, b in GOOD]
lines += ['%s\tbad-%s\t%s' % (name, kind, b.hex()) for name, kind, b in BAD]
out = '\n'.join(lines) + '\n'
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bodies.tsv')
if '--check' in sys.argv[1:]:
    with open(path) as f:
        if f.read() != out:
            sys.exit('bodies.tsv differs from gen.py')
else:
    with open(path, 'w') as f:
        f.write(out)
    for name, kind, b in GOOD:
        print('%-20s %3d bytes  %s' % (name, len(b), b.hex(' ') if len(b) < 60 else '...'))
