# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""xd.py ADDRESS LENGTH: disassembles VRC.exe ($VRC_EXE), read as data. Needs capstone; sig.py pefile too."""
import os,sys,struct
import capstone
d=open(os.environ['VRC_EXE'],'rb').read()
pe=struct.unpack_from('<I',d,0x3c)[0]; ns=struct.unpack_from('<H',d,pe+6)[0]; so=struct.unpack_from('<H',d,pe+20)[0]
S=[struct.unpack_from('<IIII',d,pe+24+so+i*40+8) for i in range(ns)]
def off(va):
    r=va-0x400000
    for vs,v,rs,ro in S:
        if v<=r<v+rs: return r-v+ro
def tgt(va):
    o=off(va)
    return va+5+struct.unpack_from('<i',d,o+1)[0] if o and d[o]==0xE9 else va
def s(va):
    o=off(va)
    if o is None: return ''
    b=d[o:o+40].split(b'\0')[0]
    return repr(b.decode()) if len(b)>2 and all(32<=c<127 for c in b) else ''
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_32)
if __name__=='__main__':
    va=int(sys.argv[1],16); n=int(sys.argv[2],0)
    for i in md.disasm(d[off(va):off(va)+n],va):
        x=''
        if i.mnemonic in('call','jmp') and i.op_str.startswith('0x'): x='-> %08x'%tgt(int(i.op_str,16))
        elif '0x' in i.op_str:
            try: x=s(int(i.op_str.split('0x')[-1].rstrip(']'),16))
            except Exception: x=''
        print('%08x %-7s %-40s %s'%(i.address,i.mnemonic,i.op_str,x))
