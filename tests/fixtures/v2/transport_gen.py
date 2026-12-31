#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The golden bytes of the v2 transport, written from
# docs/protocol-v2-transport.md, not from src/v2/packet.c. Writes
# transport.tsv next to this file; --check compares instead (exit 1 on a
# difference).
import hashlib
import os
import sys

HEAD = """\
# v2 transport golden fixtures: name<TAB>hex<TAB>description.
# Bytes produced by an independent Python encoder (see README.md); the C codec must match.
"""


def varint(x):
    """QUIC varint: the top two bits say 1, 2, 4 or 8 bytes."""
    for k, limit in enumerate((1 << 6, 1 << 14, 1 << 30, 1 << 62)):
        if x < limit:
            return (x | k << (8 * (1 << k) - 2)).to_bytes(1 << k, 'big')
    raise ValueError(x)


def counted(b):
    return varint(len(b)) + b


# ---- packets ---------------------------------------------------------------------

def long_header(kind, version, dcid, scid):
    return bytes([0x80 | kind]) + version.to_bytes(4, 'big') + dcid + scid


def short_header(dcid, pn, n):
    return bytes([0x40 | n - 1]) + dcid + pn.to_bytes(8, 'big')[-n:]


def initial(scid, token, msg1):
    p = long_header(0, 1, bytes(8), scid) + bytes([len(token)]) + token + len(msg1).to_bytes(2, 'big') + msg1
    return p + bytes(1200 - len(p))


def knock(server_pub, header, later=b''):
    """The token of a first INITIAL: kind 1, MAC, and what a later release may add."""
    key = hashlib.blake2b(b'openfsd-v2 knock' + server_pub, digest_size=32).digest()
    return b'\x01' + hashlib.blake2b(header + b'\x01' + later, key=key, digest_size=16).digest() + later


# ---- frames ------------------------------------------------------------------------

def ack(delay_us, *ranges):
    """ranges: (smallest, largest), the newest first."""
    lo, hi = ranges[0]
    out = b'\x02' + varint(hi) + varint(delay_us // 8) + varint(len(ranges) - 1) + varint(hi - lo)
    for a, b in ranges[1:]:
        out += varint(lo - b - 2) + varint(b - a)
        lo = a
    return out


def stream(offset, data):
    return b'\x03' + varint(offset) + counted(data)


def datagram(kind, body):
    return bytes([0x04, kind]) + counted(body)


def voice(kind, body):
    return bytes([0x0c, kind]) + counted(body)


def items():
    for x in (0, 37, 63, 64, 15293, 16383, 16384, 494878333, 1073741823, 1073741824, 151288809941952652,
              (1 << 62) - 1):
        yield f'varint-{x}', varint(x), f'varint {x}'
    cid, token = bytes(range(1, 9)), bytes(range(0xa0, 0xb5))
    yield 'retry', long_header(1, 1, cid, bytes(8)) + bytes([len(token)]) + token, \
        'RETRY dcid=0102030405060708 scid=0 token=a0..b4 (21 bytes)'
    yield 'version', long_header(3, 0, b'\x11' * 8, b'\x22' * 8) + bytes([2]) + bytes.fromhex('000000010a0a0a0a'), \
        'VERSION dcid=1111.. scid=2222.. versions=00000001,0a0a0a0a'
    yield 'handshake', long_header(2, 1, cid, b'\x55' * 8) + (56).to_bytes(2, 'big') + b'\xbb' * 56, \
        'HANDSHAKE dcid=0102030405060708 scid=5555.. msg2=56 x bb'
    yield 'initial-no-token', initial(cid, b'', b''), \
        'first INITIAL: dcid=0 scid=0102030405060708, no token, no msg1, zero padding to 1200'
    pub = bytes(range(0x20, 0x40))
    yield 'initial-knock', initial(cid, knock(pub, long_header(0, 1, bytes(8), cid)), b''), \
        'first INITIAL to the server with the public key 20..3f: scid=0102030405060708, a knock, no msg1'
    yield 'initial-knock-later', initial(cid, knock(pub, long_header(0, 1, bytes(8), cid), b'later'), b''), \
        'the same with 5 bytes after the MAC, which a server that does not know them accepts'
    yield 'initial-token', initial(cid, token, b'\xcc' * 105), \
        'INITIAL scid=0102030405060708 with the RETRY token and msg1=105 x cc, zero padding to 1200'
    dcid = bytes(range(0x0a, 0x12))
    yield 'short-header', short_header(dcid, 0x1234, 2), 'SHORT header dcid=0a0b0c0d0e0f1011 pn=0x1234 (2 bytes)'
    yield 'short-header-pn1', short_header(dcid, 7, 1), 'SHORT header pn=7 (1 byte)'
    yield 'unknown', b'\xc0' + dcid, 'UNKNOWN cid=0a0b0c0d0e0f1011'

    yield 'frame-padding', bytes(3), 'PADDING x3'
    yield 'frame-ping', b'\x01', 'PING'
    yield 'frame-ack', ack(800, (95, 100)), 'ACK largest=100 delay=800us ranges=[95..100]'
    yield 'frame-ack-ranges', ack(25000, (1000, 1010), (990, 995), (500, 500)), \
        'ACK largest=1010 delay=25000us ranges=[1000..1010],[990..995],[500..500]'
    yield 'frame-stream', stream(0, b'\x05hell'), 'STREAM offset=0 data=05 68 65 6c 6c (first bytes of message "hello")'
    yield 'frame-stream-offset', stream(70000, b'abc'), 'STREAM offset=70000 data="abc"'
    yield 'frame-datagram', datagram(7, b'pos'), 'DATAGRAM type=7 body="pos"'
    yield 'frame-time-request', b'\x05' + varint(1000000123), 'TIME_REQUEST t1=1000000123'
    yield 'frame-time-response', b'\x06' + b''.join(map(varint, (1000000123, 5000000000, 5000000150))), \
        'TIME_RESPONSE t1=1000000123 t2=5000000000 t3=5000000150'
    yield 'frame-close', b'\x07' + varint(0x100) + counted(b'bye'), 'CLOSE code=0x100 reason="bye"'
    yield 'frame-resume-token', b'\x08' + counted(b'tok'), 'RESUME_TOKEN "tok"'
    yield 'frame-path-challenge', b'\x09' + cid, 'PATH_CHALLENGE 0102030405060708'
    yield 'frame-path-response', b'\x0a' + cid, 'PATH_RESPONSE 0102030405060708'
    yield 'frame-ack-frequency', b'\x0b' + varint(300) + varint(16), 'ACK_FREQUENCY seq=300 threshold=16'
    yield 'frame-voice', voice(3, b'opus'), 'VOICE type=3 body="opus"'
    yield 'frame-voice-long', voice(3, bytes(range(80))), 'VOICE type=3 body=00..4f (80 bytes, a two-byte length)'


def main():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'transport.tsv')
    text = HEAD + ''.join(f'{name}\t{b.hex()}\t{what}\n' for name, b, what in items())
    if '--check' in sys.argv[1:]:
        with open(path) as f:
            if f.read() != text:
                sys.exit('transport.tsv is not what transport_gen.py writes')
        return
    with open(path, 'w') as f:
        f.write(text)


main()
