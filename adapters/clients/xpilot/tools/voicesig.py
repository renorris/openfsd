# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Writes ../native/voice_302.inc: where the client's voice is, each place found in two ways that do not depend on
each other (../native/match.c compares them, and the names of the object's methods). A first way begins at the voice
object's Qt description, which has the names of its methods: from the name to the method, and from the method to the
call in it. A second way is a byte pattern, a text that only this function uses, or a call elsewhere.
Here every way is followed too, and has to end where the list says. Run here, as xpe.py says."""
from sig import *

CLASS='xpilot::AudioForVatsim'
META=0x12ee70; NAME=0x1f00258; STRINGS=0x1f00110
# methods of the object: number and name in its description, and the call to the method's code
METHOD={
 'connected':(6,'OnNetworkConnected',0x12eff1),'disconnected':(7,'OnNetworkDisconnected',0x12f00b),
 'refresh':(8,'OnTransceiverTimer',0x12f025),
 'm_input':(10,'setInputDevice',0x12f080),'m_speaker':(11,'setSpeakerDevice',0x12f0c1),'m_headset':(12,'setHeadsetDevice',0x12f102),
 'm_split':(13,'setSplitAudioChannels',0x12f123),'m_com1':(14,'setCom1Volume',0x12f145),'m_com2':(15,'setCom2Volume',0x12f167),
 'm_effects':(16,'disableAudioEffects',0x12f188),'m_squelch':(17,'enableHfSquelch',0x12f1a9),
 'm_micvol':(18,'setMicrophoneVolume',0x12f1c9),'m_onheadset':(19,'setOnHeadset',0x12f1f1),
 'opened':(20,'settingsWindowOpened',0x12f20b),'closed':(21,'settingsWindowClosed',0x12f225)}

# ---- ways, as (step, text, number)
RVA={}
PLAIN={}
def go(steps):
    """what the adapter's resolver does with the steps, on this file"""
    cur=None
    for op,s,n in steps:
        if op=='ANCHOR': cur={RVA[{v:k for k,v in PLAIN.items()}[s]]}
        elif op=='CODE':
            t=s.split(); cur=set(count(bytes(0 if x=='??' else int(x,16) for x in t),bytes(0 if x=='??' else 255 for x in t),99))
        elif op=='STRING': cur=set(im.find(s.encode()+b'\0'))
        elif op=='ADD': cur={x+n for x in cur}
        elif op=='REL32': cur={x+4+struct.unpack_from('<i',im.d,x)[0] for x in cur}
        elif op=='DREF': cur={p for x in cur for p in im.ptrs_to(x) if p%8==0}
        elif op=='PTR': cur={im.u64(x)-im.base for x in cur}
        elif op=='XREF': cur={p for x in cur for p in im.xrefs(x)}
        elif op=='FUNC': cur={im.func(x)[0] for x in cur if im.func(x)}
        elif op=='BACK':
            t=s.split(); out=set()
            for x in cur:
                for k in range(n+1):
                    if all(c=='??' or im.d[x-k+i]==int(c,16) for i,c in enumerate(t)): out.add(x-k); break
            cur=out
        else: raise ValueError(op)
    return cur
def inside(anchor,site,op=1):
    """the call (or jump) at site, by its place in a function found before"""
    return [('ANCHOR',PLAIN[anchor],0),('ADD',None,site+op-RVA[anchor]),('REL32',None,0)]
def body(rva,limit=256):
    f=im.func(rva); u=unique(rva,min(limit,(f[1]-rva) if f and f[0]==rva else limit))
    if u: return [('CODE',text(*u),0)]
    # its addresses are what tells it from its twins; they are relative, and the build is fixed by its hash
    n=min(limit,f[1]-rva if f and f[0]==rva else 64); b=bytes(im.d[rva:rva+n])
    while n>16 and count(b[:n//8*4],b'\xff'*(n//8*4))==[rva]: n=n//8*4
    b=b[:n]; assert count(b,b'\xff'*n)==[rva],hex(rva)
    return [('CODE',text(b,b'\xff'*n),0)]
def call(site,begin=None):
    """the call at site, in a stretch of code that is there once; begin: where its function does, if it is too small to be listed"""
    addrs=[i.address for i in im.dis(begin or im.func(site)[0],site+5)]
    assert im.d[site] in (0xe8,0xe9),hex(site)
    for back in (0,16,32,48,64,96,128,160,192):
        st=[a for a in addrs if site-back<=a<=site]
        for n in (32,64,96,128,192,256):
            b,m=pat(st[0],n)
            if site+5-st[0]<=n and count(b,m)==[st[0]]:
                return [('CODE',text(b,m),0),('ADD',None,site+1-st[0]),('REL32',None,0)]
    raise SystemExit('no pattern around %x'%site)
def string(s,*more): return [('STRING',s,0),('XREF',None,0),('FUNC',None,0),*more]
def small(target,back): # a few bytes that end in a jump: from what they jump to, which is not small
    return body(target)+[('XREF',None,0),('ADD',None,-back)]

PLACES=[]
def place(key,plain,rva,first,second):
    PLAIN[key]=plain; RVA[key]=rva
    for way,steps in (('first',first),('second',second)):
        assert steps,(key,way,'none')
        got=go(steps)
        assert got=={rva},(key,way,[hex(x) for x in got])
    e=min(24,(im.func(rva)[1]-rva) if im.func(rva) and im.func(rva)[0]==rva else 16)
    PLACES.append((key,plain,first,second,text(*pat(rva,e))))
    print('ok %-13s %6x  %s / %s'%(key,rva,first[0][0],second[0][0]))

place('object','voice object',META,
      [('STRING',CLASS,0),('ADD',None,STRINGS-NAME),('DREF',None,0),('ADD',None,16),('PTR',None,0)],body(META))
for k,(n,name,site) in METHOD.items():
    rva=site+5+struct.unpack_from('<i',im.d,site+1)[0]
    if k=='connected': # the adapter's own gate has found it already, by a pattern
        PLAIN['base']='voice'; RVA['base']=rva
        second=[('ANCHOR','voice',0)]
    elif k=='refresh': rva=0x32520 # a jump to it
    first=inside('object',site)
    if k=='refresh': first+=[('ADD',None,3+1),('REL32',None,0)] if im.d[0x2dcc0]!=0xe9 else [('ADD',None,1),('REL32',None,0)]
    if k in('opened','closed'): # a few bytes each: they start and stop a timer, side by side
        second=[('ANCHOR',PLAIN['m_split'],0),('ADD',None,rva-RVA['m_split'])]
    elif k!='connected': second=body(rva)
    place(k,{'connected':'voice begins','disconnected':'voice ends','refresh':'radios told again','opened':'sound page opened',
             'closed':'sound page closed'}.get(k,'voice setting '+k[2:]),rva,first,second)
# what the object asks of its voice library
place('connect','voice login',0x11d720,inside('connected',0x2dbd3),body(0x11d720))
place('account','voice account',0x11de60,inside('connected',0x2db46),body(0x11de60))
place('start','sound on',0x11e260,inside('m_split',0x32209),body(0x11e260))
place('start_mic','microphone on',0x11e590,inside('m_input',0x31f78),inside('start',0x11e287))
place('start_headset','headset on',0x11e2f0,inside('m_headset',0x31df8),inside('start',0x11e28f))
place('start_speaker','speaker on',0x11e840,inside('m_speaker',0x32178),inside('start',0x11e29c))
place('mic','microphone chosen',0x11df40,inside('m_input',0x31f32),call(0x2ef97))
place('headset','headset chosen',0x11dee0,inside('m_headset',0x31db2),call(0x2f06b))
place('speaker','speaker chosen',0x11e1d0,inside('m_speaker',0x32132),call(0x2f002))
place('gain','radio volume',0x11e150,inside('m_com1',0x31bfe),inside('m_com2',0x31ca1))
place('effects','radio effects',0x11ded0,inside('m_effects',0x2f280),call(0x2af3e))
place('squelch','HF squelch',0x11deb0,inside('m_squelch',0x2f2bd),call(0x2af56))
place('micvol','microphone volume',0x11dfa0,inside('m_micvol',0x31feb),call(0x2af77))
place('onheadset','headset or speaker',0x11e000,inside('m_onheadset',0x3200c),call(0x2f0d4))
place('tune','radio tuned',0x11e160,inside('refresh',0x325e1),body(0x11e160))
place('transmit','radio that transmits',0x11e250,call(0x30317),body(0xb2da0)+[('XREF',None,0),('BACK','48 8B 89 88 0F 00 00 E9',8)])
place('key','voice key',0x11e010,string('Opened PTT'),call(0x305de,0x305c0))
place('level','microphone level',0x11d7e0,
      string('xpilot/audio/vu',('XREF',None,0),('BACK','E8 ?? ?? ?? ?? 48 8B 4B 10 0F 57 F6',64),('ADD',None,1),('REL32',None,0)),small(0xb14d0,12))
place('heard','radio heard',0x11d800,
      string('xpilot/audio/com1_rx',('XREF',None,0),('BACK','E8 ?? ?? ?? ?? 44 0F B6 C0',32),('ADD',None,1),('REL32',None,0)),small(0xb1570,12))
assert len({RVA[p[0]] for p in PLACES})==len(PLACES)

# ---- the names, as the adapter reads them
desc=[p for p in im.ptrs_to(STRINGS) if p%8==0]
assert len(desc)==1
data=im.u64(desc[0]+8)-im.base
text_of=lambda i:im.cstr(STRINGS+im.u32(STRINGS+8*i),im.u32(STRINGS+8*i+4))
assert text_of(im.u32(data+4))==CLASS
jumps=0x12f380
for k,(n,name,site) in METHOD.items():
    e=data+4*(im.u32(data+20)+6*n)
    assert text_of(im.u32(e))==name,(k,name)
    a=im.u32(jumps+4*n); assert a<=site<a+0x48 and im.d[site]==0xe8,(k,hex(a)) # and its number leads to that call
print('ok names of %d methods'%len(METHOD))

def c(steps):
    return ', '.join('{OAN_S_%s, %s, %d}'%(op,'NULL' if s is None else '"%s"'%s,n) for op,s,n in steps)+', {OAN_S_END, NULL, 0}'
out=['/* Written by tools/voicesig.py from the official xPilot 3.0.2 (Windows x64), sha256',
     '   c8f0e07b09003011fbd6d76fc49351547874b901bff6300b275882a26dcd0596. Do not edit. */']
for k,plain,a,b,e in PLACES:
    out.append('static const oan_step A_%s[] = {%s};'%(k,c(a)))
    out.append('static const oan_step B_%s[] = {%s};'%(k,c(b)))
    out.append('static const oan_step P_%s[] = {%s}; /* where the first way led */'%(k,c([('ANCHOR',plain,0)])))
    out.append('#define E_%s "%s"'%(k,e))
out.append('#define VOICE_PLACES(X) \\\n    '+' \\\n    '.join('X(%s, "%s")'%(k,p) for k,p,*_ in PLACES))
out.append('#define VOICE_NAMES(X) \\\n    '+' \\\n    '.join('X(%d, "%s")'%(n,name) for n,name,_ in METHOD.values()))
cell=desc[0] # the pointer to the names, in the object's description
assert go([('STRING',CLASS,0),('ADD',None,STRINGS-NAME),('DREF',None,0)])=={cell}
out.append('static const oan_step A_names[] = {%s};'%c([('STRING',CLASS,0),('ADD',None,STRINGS-NAME),('DREF',None,0)]))
out.append('#define E_names "%02X %02X ?? ?? ?? ?? ?? ??"'%(STRINGS&255,STRINGS>>8&255)) # modules are loaded at multiples of 64 KB
open('../native/voice_302.inc','w').write('\n'.join(out)+'\n')
