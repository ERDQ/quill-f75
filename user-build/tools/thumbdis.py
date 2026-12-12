#!/usr/bin/env python3
import sys,capstone
d=open(sys.argv[1],'rb').read(); a=int(sys.argv[2],16); n=int(sys.argv[3]) if len(sys.argv)>3 else 40
md=capstone.Cs(capstone.CS_ARCH_ARM,capstone.CS_MODE_THUMB|capstone.CS_MODE_MCLASS)
for i in md.disasm(d[a:a+n*4],a):
    print('%#07x: %-8s %s'%(i.address,i.mnemonic,i.op_str)); n-=1
    if n<=0: break
