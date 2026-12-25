# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""sig.py ADDRESS...: a byte pattern for each function of VRC.exe that matches there and nowhere else."""
import os,sys,re,struct
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
from xd import d,off,md
import pefile
pe=pefile.PE(data=d,fast_load=False)
base=pe.OPTIONAL_HEADER.ImageBase; end=base+pe.OPTIONAL_HEADER.SizeOfImage
ex=[(base+s.VirtualAddress,s.PointerToRawData,min(s.SizeOfRawData,s.Misc_VirtualSize)) for s in pe.sections if s.Characteristics&0x20000000]
rel=set()
for b in getattr(pe,'DIRECTORY_ENTRY_BASERELOC',[]):
    for e in b.entries:
        if e.type==3: rel.add(base+e.rva)
def pat(va,maxn):
    out=[]; 
    for i in md.disasm(d[off(va):off(va)+maxn+16],va):
        b=list(i.bytes); m=[1]*len(b)
        for k in range(len(b)):
            if i.address+k in rel:
                for q in range(k,min(k+4,len(m))): m[q]=0
        if (b[0] in(0xe8,0xe9) and len(b)==5) : m[1:5]=[0]*4
        if b[0]==0x0f and 0x80<=b[1]<=0x8f and len(b)==6: m[2:6]=[0]*4
        out+=list(zip(b,m))
        if i.mnemonic=='int3' or len(out)>=maxn: break
    return out[:maxn]
def count(p):
    rx=re.compile(b''.join(re.escape(bytes([b])) if m else b'.' for b,m in p),re.S); n=0; at=[]
    for v,o,s in ex:
        seg=d[o:o+s]; pos=0
        while True:
            q=rx.search(seg,pos)
            if not q: break
            at.append(v+q.start()); pos=q.start()+1
            if len(at)>3: return at
    return at
def sig(va):
    full=pat(va,200)
    for n in range(12,len(full)+1,4):
        a=count(full[:n])
        if a==[va]:
            n=min(len(full),n+4); p=full[:n]
            while p and not p[-1][1]: p.pop()
            return p
    return None
if __name__=='__main__':
    for a in sys.argv[1:]:
        va=int(a,16); p=sig(va)
        print(a, 'NONE' if p is None else len(p), '' if p is None else ' '.join('%02X'%b if m else '??' for b,m in p))
