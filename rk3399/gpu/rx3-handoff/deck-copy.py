#!/usr/bin/env python3
"""deck-copy.py -- load into deck 3 whatever deck 1 is holding, and say what actually happened.

Uses the shim's side door (/root/pdj/rx3-load.txt, "c 1 3"), then reads the evidence off the live
process instead of trusting the return code: the StTrackInfo the player should have copied to
player+0x7c4, the track id at player+0xadc, and the peak of the player's Float2 buffer while it is
asked to play.

Status 2026-12-03: DjEngineIF::load returns 1 (the request is accepted) and the deck then dies --
the player restarted twice within a minute of running this with a track loaded. So the load path for
the new channels is not merely inert, it is fatal, and the reason is in Player::load's message: it
builds its request from [player+0xf20] (the reader owner), and that field's state differs from the
real decks' (f20[8] = 1 on decks 1/2, 0x804000 and 0 on decks 3/4). Do not run this against a deck
you care about until that is understood.

Needs a track loaded on deck 1 by the operator: it reads the path out of the engine, never a
directory.
"""
import os,struct,re,time,subprocess
LOG='/root/rx3-rootfs/tmp/rx3-deck34.txt'; LOAD='/root/rx3-rootfs/root/pdj/rx3-load.txt'
pid=int(subprocess.run(['pgrep','-x','rbp-pi'],capture_output=True,text=True).stdout.split()[0])
fd=os.open('/proc/%d/mem'%pid,os.O_RDONLY)
def rd(a,n=4):
    try:
        b=os.pread(fd,n,a)
        return b if len(b)==n else None
    except OSError: return None
def u32(a):
    b=rd(a); return struct.unpack('<I',b)[0] if b else None
def txt(a,n):
    b=rd(a,n)
    return re.sub(rb'[^\x20-\x7e]',b'.',b).decode() if b else None
def peak(addr,secs=1.5):
    if not addr: return None
    mx=0.0;t=time.time()
    while time.time()-t<secs:
        b=rd(addr,512)
        if b:
            for x in struct.unpack('<128f',b):
                if abs(x)>mx: mx=abs(x)
        time.sleep(0.003)
    return mx
log=open(LOG).read()
m=re.search(r'p3=([0-9a-f]{8}) p4=([0-9a-f]{8})',log)
if not m: print('no p3/p4 in log'); raise SystemExit
p3,p4=int(m.group(1),16),int(m.group(2),16)
print('pid=%d p3=%08x p4=%08x'%(pid,p3,p4))
print('  p3: vtable=%s channel=%s Float2=%08x'%(txt(p3,4),u32(p3+4),u32(p3+8)))
print('  expect vtable bytes = b8b84100 (0x0041b8b8 little-endian)')
print('  deck1: vtable=%s'%(txt(u32(u32(0x011497d0)and struct.unpack('<I',os.pread(fd,4,u32(0x011497d0)+0x0c))[0]),4)))
open(LOAD,'w').write('c 1 3 %d\n'%int(time.time())); time.sleep(2.0)
print('after c 1 3:')
print('  p3+0x7c4 (StTrackInfo copy) = %s'%(txt(p3+0x7c4,64) or 'READ FAIL'))
print('  p3+0xadc (track id) = %s   Float2=%08x'%(u32(p3+0xadc),u32(p3+8)))
fifo=os.open('/root/rx3-rootfs/dev/rx3-control',os.O_RDWR|os.O_NONBLOCK)
os.write(fifo,struct.pack('<iiiifi',0xFFF9,4,3,0,0.0,0)); time.sleep(1.0)
print('  peak(p3 Float2) over 1.5s = %s'%peak(u32(p3+8)))
print('  peak(deck1 Float2) = %s'%peak(u32(u32(0x011497d0)and struct.unpack('<I',os.pread(fd,4,u32(0x011497d0)+0x0c))[0]+8)))
print('--- log tail'); print(subprocess.run(['tail','-3',LOG],capture_output=True,text=True).stdout)
