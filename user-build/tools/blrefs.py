#!/usr/bin/env python3
"""List Thumb BL call sites whose target lies in [lo,hi); group by caller (nearest PUSH{..lr})."""
import struct,sys
d=open(sys.argv[1],'rb').read(); lo=int(sys.argv[2],16); hi=int(sys.argv[3],16)
def fstart(a):
    for b in range(a,max(0,a-0x2000),-2):
        if (struct.unpack_from('<H',d,b)[0]&0xff00)==0xb500: return b
def bl(a):
    h1,h2=struct.unpack_from('<HH',d,a)
    if (h1&0xf800)!=0xf000 or (h2&0xd000)!=0xd000: return None
    s=(h1>>10)&1; j1=(h2>>13)&1; j2=(h2>>11)&1
    i1=1-(j1^s); i2=1-(j2^s)
    off=(s<<24)|(i1<<23)|(i2<<22)|((h1&0x3ff)<<12)|((h2&0x7ff)<<1)
    if s: off-=1<<25
    return a+4+off
calls={}
for a in range(0,0x19c00,2):
    t=bl(a)
    if t is not None and lo<=t<hi:
        calls.setdefault(fstart(a),[]).append((a,t))
for f in sorted(calls,key=lambda k:-len(calls[k])):
    c=calls[f]; print('caller %#x  %d calls -> %s'%(f or 0,len(c),' '.join('%x'%t for a,t in c)[:300]))
