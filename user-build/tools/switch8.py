#!/usr/bin/env python3
"""Decode Keil __ARM_common_switch8 tables inside [lo,hi) and show, per case, first BL target in the case body."""
import struct,sys
sys.path.insert(0,__import__('os').path.dirname(__file__))
d=open(sys.argv[1],'rb').read(); lo=int(sys.argv[2],16); hi=int(sys.argv[3],16); SW=0x13872
from blrefs_lib import bl
for a in range(lo,hi,2):
    if bl(d,a)==SW:
        t=a+4; n=d[t]
        print('switch @%#x: %d cases (+default)'%(a,n))
        for i in range(n+1):
            tgt=t+d[t+1+i]*2
            # first BL in case body (scan 24 bytes)
            c=None
            for b in range(tgt,tgt+24,2):
                c=bl(d,b)
                if c is not None: break
            print('  case %-3s -> %#x  first call %s'%(i if i<n else 'def',tgt,hex(c) if c else '-'))
