#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Independent encoder for the v2 STATE / DEMAND golden bodies, written from
# docs/protocol-v2-motion.md ("STATE body", "DEMAND body"), not from
# src/v2/state.c. Writes bodies.tsv next to this file; --check compares
# instead (exit 1 on a difference).
import os
import struct
import sys
TREF = 1000000
LAT, LON = 1564137712, 3414534965

def vint(v):
    assert 0 <= v < 2**32
    out = b''
    while v >= 0x80:
        out += bytes([(v & 0x7f) | 0x80]); v >>= 7
    return out + bytes([v])
def zz(v):
    assert -2**31 <= v < 2**31
    return vint((v << 1) if v >= 0 else ((-v - 1) << 1) | 1)
def u16(v): return struct.pack('<H', v & 0xffff)
def u32(v): return struct.pack('<I', v & 0xffffffff)
def i24(v): return struct.pack('<I', v & 0xffffff)[:3]

KIND = dict(STATIC=0, LINEAR=1, TURN=2, FULL=3)
def hdr(kind, delta=False, disc=False, ground=False, paused=False, teleport=False):
    return bytes([KIND[kind] | delta << 2 | disc << 3 | ground << 4 | paused << 5 | teleport << 6])
def disc_block(lights, config, flaps, engines, code, mode):
    return bytes([lights, config, flaps, engines]) + u16(code | mode << 12)

def full(handle, kind, seq, t0, alt, hdg, pitch, bank, vn=0, ve=0, vu=0, yaw=0, aa=0, av=0, rr=0, pr=0,
         ground=False, paused=False, teleport=False, disc=None, lat=LAT, lon=LON):
    b = vint(handle) + hdr(kind, False, disc is not None, ground, paused, teleport) + u16(seq)
    b += zz(t0 - TREF) + u32(lat) + u32(lon) + i24(alt) + u16(hdg) + zz(pitch) + zz(bank)
    k = KIND[kind]
    if k >= 1:
        b += zz(vn) + zz(ve) + (b'' if ground else zz(vu))
    if k >= 2:
        b += zz(yaw)
    if k == 3:
        b += zz(aa) + (b'' if ground else zz(av)) + zz(rr) + zz(pr)
    if disc is not None:
        b += disc_block(*disc)
    return b

ORDER = ['lat','lon','alt','hdg','pitch','bank','vn','ve','vu','yaw','acc_along','acc_vert','roll','pitch_rate']
def delta(handle, kind, seq, back, t0, res, ground=False, paused=False, teleport=False, disc=None):
    mask = 0
    for k in res: mask |= 1 << ORDER.index(k)
    b = vint(handle) + hdr(kind, True, disc is not None, ground, paused, teleport) + u16(seq) + bytes([back])
    b += zz(t0 - TREF) + vint(mask)
    for k in ORDER:
        if k in res: assert res[k] != 0; b += zz(res[k])
    if disc is not None: b += disc_block(*disc)
    return b

def body(*recs): return u32(TREF) + bytes([len(recs)]) + b''.join(recs)

R = {}
R['parked-full'] = full(1, 'STATIC', 1, TREF - 20, 1200, 16384, 0, 0, ground=True)
R['parked-full-discrete'] = full(1, 'STATIC', 1, TREF - 20, 1200, 16384, 0, 0, ground=True,
                                 disc=(0x03, 0x01, 0, 0, 0o1200, 0))
R['parked-delta'] = delta(1, 'STATIC', 2, 1, TREF, {}, ground=True)
R['taxi-full'] = full(300, 'TURN', 7, TREF - 33, 1200, 30000, -50, 20, vn=500, ve=-300, yaw=2913, ground=True,
                      disc=(0x13, 0x01, 20, 0x03, 0o4521, 1))
R['cruise-full'] = full(2, 'LINEAR', 1000, TREF - 50, 1097280, 45000, 455, -10, vn=15000, ve=-20000, vu=0)
R['maneuver-full'] = full(3, 'FULL', 65535, TREF - 100, 150000, 12000, 1500, -4000, vn=8000, ve=6000, vu=500,
                          yaw=-2500, aa=150, av=-80, rr=-14563, pr=2000)
R['cruise-delta'] = delta(2, 'LINEAR', 1003, 3, TREF - 50, {'lat': 7, 'lon': -3, 'hdg': 12, 'vn': -40})
R['maneuver-delta'] = delta(3, 'FULL', 2, 3, TREF - 100, {'bank': 900, 'roll': 7281})
R['teleport-full'] = full(4, 'LINEAR', 10, TREF, 50000, 0, 0, 0, vn=-5000, ve=0, vu=-300, teleport=True)
R['paused-full'] = full(5, 'STATIC', 11, TREF - 2, 250000, 65535, -32768, 32767, paused=True)

lines = ['# v2 STATE and DEMAND golden bodies (docs/protocol-v2-motion.md).',
         '# name<TAB>body (state|demand)<TAB>hex bytes',
         '# Produced by an independent encoder written from the spec, not by src/v2/state.c;',
         '# tests/unit/test_v2_state.c holds the field values and checks the C encoder and',
         '# decoder against these bytes in both directions.']
for k, v in R.items():
    lines.append('%s\tstate\t%s' % (k, body(v).hex()))
lines.append('%s\tstate\t%s' % ('three-records', body(R['parked-delta'], R['cruise-delta'], R['maneuver-full']).hex()))

def demand(handle, seq, tier, flags, ceil, pos, att, onr, ona, refresh):
    return vint(handle) + u16(seq) + bytes([tier, flags]) + vint(ceil) + vint(pos) + vint(att) + vint(onr) + vint(ona) + vint(refresh)
D1 = demand(1, 1, 0, 0, 30000, 40, 417, 1456, 30, 15000)
D2a = demand(1, 2, 3, 1, 1000, 2500, 1820, 11651, 250, 30000)
D2b = demand(300, 9, 6, 0, 1000, 1000, 0, 0, 0, 5000)
lines.append('demand-tier-a\tdemand\t%s' % (bytes([1]) + D1).hex())
lines.append('demand-two\tdemand\t%s' % (bytes([2]) + D2a + D2b).hex())
out = '\n'.join(lines) + '\n'
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bodies.tsv')
if '--check' in sys.argv[1:]:
    with open(path) as f:
        if f.read() != out:
            sys.exit('bodies.tsv differs from gen.py')
else:
    with open(path, 'w') as f:
        f.write(out)
    for k, v in R.items():
        print('%-22s record %d bytes' % (k, len(v)))
