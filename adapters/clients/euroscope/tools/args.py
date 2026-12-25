#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""args.py EuroScope.exe: every thiscall detour in native/glue.h pops what the real function pops.
Follows no jumps: takes the last `ret imm16` before the next function's int3 padding."""
import re, struct, subprocess, sys, os
here = os.path.dirname(os.path.abspath(__file__))
glue = open(here + '/../native/glue.h').read()
addr = dict(l.split() for l in open(here + '/targets-3.2.14.txt') if l.strip())
dis = sys.argv[2]
rets, cur = {}, None
want = {int(v, 16): k for k, v in addr.items()}
prev_int3 = True
for l in open(dis):
    m = re.match(r'\s*([0-9a-f]+):\s+(\w+)\s*(.*)', l)
    if not m:
        continue
    a, op, arg = int(m.group(1), 16), m.group(2), m.group(3)
    if prev_int3 and op != 'int3':
        cur = want.get(a)
    if a in want:
        cur = want[a]
    if cur and op == 'retl':
        r = re.match(r'\$0x([0-9a-f]+)', arg)
        rets.setdefault(cur, set()).add(int(r.group(1), 16) if r else 0)
    prev_int3 = op == 'int3'
size = {'double': 8, 'es_coord': 24, 'es_shared': 8}
bad = 0
for ret, name, args in re.findall(r'^D\(([^,]+), (\w+), \(void \*\w+((?:,[^)]*)?)\)\)', glue, re.M):
    if name not in addr:
        continue
    n = sum(size.get(a.split()[0], 4) for a in args.split(',') if a.strip())
    r = rets.get(name, set())
    ok = n in r and all(x in (0, n) for x in r)
    if r == {0} and n == 0:
        ok = True
    print('%-20s detour %2d  function %s%s' % (name, n, sorted(r), '' if ok else '   <-- LOOK'))
    bad += not ok
print('to look at:', bad)
sys.exit(bad != 0)
