# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Read-only helpers over the official exe: PE map, Qt meta-objects, disassembly.
Run with: XPILOT_EXE=.../xPilot.exe uv run --no-project --with capstone --with pefile python SCRIPT"""
import os, struct, bisect, pefile, capstone
from capstone.x86 import *
EXE=os.environ['XPILOT_EXE'] # the official xPilot.exe, read as data
class Img:
    def __init__(s, path=EXE):
        s.pe=pefile.PE(path, fast_load=True); s.base=s.pe.OPTIONAL_HEADER.ImageBase
        s.d=s.pe.get_memory_mapped_image()
        s.sec={x.Name.rstrip(b'\0').decode():(x.VirtualAddress,x.Misc_VirtualSize) for x in s.pe.sections}
        a,n=s.sec['.pdata']; f=[]
        for o in range(a,a+n-11,12):
            b,e,u=struct.unpack_from('<III',s.d,o)
            if b: f.append((b,e,u))
        f.sort(); s.fn=f; s.fb=[x[0] for x in f]
        s.md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_64); s.md.detail=True
    def u32(s,r): return struct.unpack_from('<I',s.d,r)[0]
    def u64(s,r): return struct.unpack_from('<Q',s.d,r)[0]
    def cstr(s,r,n=None):
        if n is not None: return s.d[r:r+n].decode('latin1')
        e=s.d.index(b'\0',r); return s.d[r:e].decode('latin1')
    def func(s,r):
        """primary function (chained unwind followed) containing rva r: (begin,end)"""
        i=bisect.bisect_right(s.fb,r)-1
        if i<0 or r>=s.fn[i][1]: return None
        b,e,u=s.fn[i]
        while s.d[u]>>3 & 4:
            n=s.d[u+2]; n=(n+1)&~1
            b,e,u=struct.unpack_from('<III',s.d,u+4+2*n)
        return b,e
    def dis(s,b,e): return list(s.md.disasm(bytes(s.d[b:e]),b))
    def find(s,pat,sec=None):
        out=[]
        rs=[s.sec[sec]] if sec else [(0,len(s.d))]
        for a,n in rs:
            i=s.d.find(pat,a,a+n)
            while i>=0: out.append(i); i=s.d.find(pat,i+1,a+n)
        return out
    def ptrs_to(s,r):
        return s.find(struct.pack('<Q',s.base+r))
    _xr=None
    def xrefs(s,r):
        """code addresses with a rip-relative or rel32 operand that resolves to r (byte scan, unverified alignment)"""
        import numpy as np
        if s._xr is None:
            a,n=s.sec['.text']; b=np.frombuffer(bytes(s.d[a:a+n]),dtype=np.uint8)
            v=(b[:-3].astype(np.uint32)|(b[1:-2].astype(np.uint32)<<8)|(b[2:-1].astype(np.uint32)<<16)|(b[3:].astype(np.uint32)<<24)).astype(np.int32).astype(np.int64)
            s._xr=v+np.arange(a,a+len(v),dtype=np.int64)+4
        import numpy as np
        a=s.sec['.text'][0]
        return [int(i)+a for i in np.nonzero(s._xr==r)[0]]
