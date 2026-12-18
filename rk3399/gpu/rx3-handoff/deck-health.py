#!/usr/bin/env python3
"""deck-health.py -- are the players and the render list still sane?

Read-only over /proc/<pid>/mem, like the other probes. It answers the question a crash leaves
behind: did createPlayer hand back real Players (vtable 0x0041b8b8, channel 0..3, a Float2 buffer in
the heap) and is every entry of PlayEngine's render vector still mapped? A Player whose vtable is a
float bit pattern is a corrupted allocation, and PlayEngine::update will call through it every audio
block -- which is how "the deck died on its own" actually starts.

Measured 2026-12-03: creating players from the running deck (the flag appearing mid-set) produced
exactly that, and the player died within a minute. Building them at start-up is fine; the shim now
refuses to do it live.
"""
import os,struct,re,subprocess
pid=int(subprocess.run(['pgrep','-x','rbp-pi'],capture_output=True,text=True).stdout.split()[0])
fd=os.open('/proc/%d/mem'%pid,os.O_RDONLY)
maps=open('/proc/%d/maps'%pid).read()
def mapped(a):
    for ln in maps.splitlines():
        try: lo,hi=ln.split()[0].split('-')
        except ValueError: continue
        if int(lo,16)<=a<int(hi,16): return ln.split()[-1] if len(ln.split())>5 else '[anon]'
    return None
def u32(a):
    try:
        b=os.pread(fd,4,a)
        return struct.unpack('<I',b)[0] if len(b)==4 else None
    except OSError: return None
pe=u32(0x011497d0)
begin,end=u32(pe+0x0c),u32(pe+0x10)
n=(end-begin)//4
print('pid=%d  players vector: %d entries'%(pid,n))
for i in range(n):
    p=u32(begin+4*i)
    vt=u32(p) if p else None
    print('  [%d] obj=%s vtable=%s %s  channel=%s Float2=%s'%(i,p and '%08x'%p,vt and '%08x'%vt,
          'OK Player' if vt==0x0041b8b8 else 'NOT A PLAYER',u32(p+4) if p else None,
          p and '%08x'%(u32(p+8) or 0)))
rb,ue=u32(pe),u32(pe+4)
print('render list: %d entries'%((ue-rb)//4))
for i in range((ue-rb)//4):
    o=u32(rb+4*i); vt=u32(o) if o else None
    ok = 'player' if vt==0x0041b8b8 else ('preview' if vt==0x0041c1c0 else ('PlayerChannel' if vt==0x00423c08 else 'other/!?'))
    print('  [%2d] %s vt=%s -> %s %s'%(i,o and '%08x'%o,vt and '%08x'%vt,ok, '' if mapped(o or 0) else '  *** UNMAPPED'))
