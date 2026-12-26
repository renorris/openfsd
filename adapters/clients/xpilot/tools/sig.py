# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Byte patterns over the official exe, by the rules of the adapter's scanner: for gensig.py and voicesig.py."""
import re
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
