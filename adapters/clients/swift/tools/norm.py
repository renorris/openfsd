# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Short form of undecorated names, shared by the tools: python3 -I norm.py TXT REGEX lists matches."""
import re,sys
def norm(s):
    s=re.sub(r'\b(class|struct|enum) ','',s)
    s=s.replace('swift::misc::','').replace('swift::core::','').replace('swift::gui::','').replace('__cdecl ','')
    s=re.sub(r'^(public|private|protected): ','',s).replace('virtual ','')
    return s.strip()
def load(txt):
    out={}
    for l in open(txt):
        a,_,b=l.rstrip('\n').partition('\t')
        out.setdefault(norm(b),[]).append(a)
    return out
if __name__=='__main__':
    r=re.compile(sys.argv[2])
    for k in sorted(load(sys.argv[1])):
        if r.search(k): print(k)
