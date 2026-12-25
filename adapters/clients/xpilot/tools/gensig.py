# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Writes ../native/targets_302.inc: for each function the glue calls or hooks, a byte pattern that
matches exactly once in the code of the official program, checked here with the same rules as the
adapter's scanner (executable sections, "??" wildcards, at most 256 bytes).
Operands that hold addresses (rel32 of calls and jumps, rip-relative displacements) are wildcards.
Functions too alike to tell apart (signals) are found through the call in the class's meta-call table.
Run here, as xpe.py says."""
import sys,re
from targets import T
from xpe import *
im=Img()
SECS=[(x.VirtualAddress,x.Misc_VirtualSize) for x in im.pe.sections if x.Characteristics&0x20000000]
def pat(at,want):
    b=bytearray(im.d[at:at+want]); m=bytearray(b'\xff'*want)
    f=im.func(at); end=at+want
    for i in im.dis(at,at+want+16):
        if i.address>=end: break
        for off,size,rel in ((i.disp_offset,4,any(o.type==X86_OP_MEM and o.mem.base==X86_REG_RIP for o in i.operands)),
                             (i.imm_offset,4,i.group(capstone.CS_GRP_CALL) or i.group(capstone.CS_GRP_JUMP))):
            if rel and off and i.size-off>=4:
                for k in range(4):
                    p=i.address-at+off+k
                    if p<want: m[p]=0
    return bytes(b),bytes(m)
def count(b,m,stop=2):
    rx=re.compile(b''.join(b'.' if x==0 else re.escape(bytes([c])) for c,x in zip(b,m)),re.S)
    n=0; hits=[]
    for a,s in SECS:
        d=bytes(im.d[a:a+s]); pos=0
        while True:
            h=rx.search(d,pos)
            if not h: break
            hits.append(a+h.start()); pos=h.start()+1
            if len(hits)>=stop: return hits
    return hits
def text(b,m):
    while m and m[-1]==0: b,m=b[:-1],m[:-1]
    return ' '.join('??' if x==0 else '%02X'%c for c,x in zip(b,m))
def func_end(at):
    f=im.func(at); return f[1] if f and f[0]==at else at+64
def unique(at,maxlen):
    for n in (16,24,32,48,64,96,128,192,256):
        n=min(n,maxlen)
        b,m=pat(at,n)
        if count(b,m)==[at]: return b,m
        if n==maxlen: break
    return None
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
