#!/usr/bin/env python3
"""xref.py ADDR [ADDR...] -- find code in rbp-pi that materialises an address:
literal-pool words, and movw/movt pairs on the same register within 6 instructions.
Prints the referencing vaddr and the enclosing function (from nm)."""
import sys, struct, subprocess, bisect
BIN='rbp-pi-bin'; BASE=0x8000; TEXT_END=0x512000
d=open(BIN,'rb').read()
syms=[]
for l in subprocess.run(['nm','-n',BIN],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)==3 and p[1] in 'tT' and not p[2].startswith('$'): syms.append((int(p[0],16),p[2]))
keys=[s[0] for s in syms]
def fn(a):
    i=bisect.bisect_right(keys,a)-1
    return '%s+0x%x'%(syms[i][1],a-syms[i][0]) if i>=0 else '?'
def movw_imm(w): return ((w>>4)&0xf000)|(w&0xfff)
targets=[int(x,16) for x in sys.argv[1:]]
n=(TEXT_END-BASE)//4
words=struct.unpack_from('<%dI'%n,d,0)
for t in targets:
    print('== 0x%x'%t)
    lo,hi=t&0xffff,t>>16
    for i,w in enumerate(words):
        a=BASE+i*4
        if w==t: print('  lit   %08x  %s'%(a,fn(a)))
        if (w&0x0ff00000)==0x03000000 and (w>>28)==0xe and movw_imm(w)==lo:
            rd=(w>>12)&0xf
            for j in range(1,7):
                if i+j>=n: break
                v=words[i+j]
                if (v&0x0ff00000)==0x03400000 and ((v>>12)&0xf)==rd:
                    if movw_imm(v)==hi: print('  movw  %08x  %s'%(a,fn(a)))
                    break
