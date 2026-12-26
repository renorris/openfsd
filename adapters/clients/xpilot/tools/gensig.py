# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Writes ../native/targets_302.inc: for each function the glue calls or hooks, a byte pattern that
matches exactly once in the code of the official program, checked here with the same rules as the
adapter's scanner (executable sections, "??" wildcards, at most 256 bytes).
Operands that hold addresses (rel32 of calls and jumps, rip-relative displacements) are wildcards.
Functions too alike to tell apart (signals) are found through the call in the class's meta-call table.
Run here, as xpe.py says."""
from targets import T
from sig import *
out=['/* Written by tools/gensig.py from the official xPilot 3.0.2 (Windows x64), sha256','   c8f0e07b09003011fbd6d76fc49351547874b901bff6300b275882a26dcd0596. Do not edit. */']
bad=0
for name,rva,via in T:
    end=func_end(rva); ln=min(256,end-rva)
    if via=='raw': # its addresses are what tells it from its many twins; the build is fixed by its hash
        b,m=bytes(im.d[rva:end]),b'\xff'*(end-rva); assert count(b,m)==[rva]
        out.append('#define SIG_%s {OAN_S_CODE, "%s", 0}, {OAN_S_END, NULL, 0}'%(name,text(b,m)))
        exp=text(b,m)
    elif via is None:
        u=unique(rva,ln)
        if u is None: print('NOT UNIQUE',name,hex(rva),ln); bad+=1; continue
        out.append('#define SIG_%s {OAN_S_CODE, "%s", 0}, {OAN_S_END, NULL, 0}'%(name,text(*u)))
        exp=text(*u)
    else:
        # via: rva of a call (E8) to it, inside a unique stretch of code
        assert im.d[via]==0xe8 and via+5+struct.unpack_from('<i',im.d,via+1)[0]==rva,(name,hex(via))
        got=None
        for back in (0,16,32,48,64,96,128,160,192):
            # start at an instruction boundary: walk the function
            f=im.func(via); addrs=[i.address for i in im.dis(f[0],via+5)]
            st=[a for a in addrs if a>=via-back and a<=via]
            if not st: continue
            s=st[0]
            for n in (32,64,96,128,192,256):
                b,m=pat(s,n)
                if via+5-s<=n and count(b,m)==[s]: got=(s,b,m); break
            if got: break
        if got is None: print('NO CALL SITE',name); bad+=1; continue
        s,b,m=got
        out.append('#define SIG_%s {OAN_S_CODE, "%s", 0}, {OAN_S_ADD, NULL, %d}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}'%(name,text(b,m),via+1-s))
        exp=text(*pat(rva,min(16,ln)))
    out.append('#define EXP_%s "%s"'%(name,exp))
    print('ok %-18s %x %s'%(name,rva,'via call' if via else ''))
print('bad',bad)
if not bad:
    open('../native/targets_302.inc','w').write('\n'.join(out)+'\n')
