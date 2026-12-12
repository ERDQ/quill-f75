#!/usr/bin/env python3
"""Find Thumb LDR-literal loads of given 32-bit constants; report load site and nearest PUSH{..lr} before it."""
import struct,sys
d=open(sys.argv[1],'rb').read(); code_end=0x19c00
targets=[int(x,16) for x in sys.argv[2:]]
pools={}
for t in targets:
    p=bytes(struct.pack('<I',t)); i=d.find(p)
    while i!=-1:
        if i<code_end: pools.setdefault(i,t)
        i=d.find(p,i+1)
def fstart(a):
    for b in range(a&~1,max(0,a-0x1000),-2):
        h=struct.unpack_from('<H',d,b)[0]
        if (h&0xff00)==0xb500: return b
    return None
res={}
for a in range(0,code_end,2):
    h=struct.unpack_from('<H',d,a)[0]
    if (h&0xf800)==0x4800:
        tgt=((a+4)&~3)+(h&0xff)*4
        if tgt in pools:
            res.setdefault(fstart(a),[]).append((a,(h>>8)&7,pools[tgt]))
for f in sorted(k for k in res if k is not None):
    print('func@%#x:'%f, ' '.join('%#x:r%d=%#x'%x for x in res[f]))
