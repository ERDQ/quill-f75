#!/usr/bin/env python3
"""Robust Thumb disassembly with literal values. usage: rdis.py image start end"""
import struct,sys,capstone
d=open(sys.argv[1],'rb').read(); a=int(sys.argv[2],16); e=int(sys.argv[3],16)
md=capstone.Cs(capstone.CS_ARCH_ARM,capstone.CS_MODE_THUMB|capstone.CS_MODE_MCLASS)
while a<e:
    got=False
    for i in md.disasm(d[a:a+4],a):
        s='%s %s'%(i.mnemonic,i.op_str)
        if i.mnemonic=='ldr' and 'pc' in i.op_str:
            imm=int(i.op_str.split('#')[1].rstrip(']'),0); la=((i.address+4)&~3)+imm; s+='   =%#x'%struct.unpack_from('<I',d,la)[0]
        print('%x: %s'%(i.address,s)); a+=i.size; got=True; break
    if not got: print('%x: .hword %#x'%(a,struct.unpack_from('<H',d,a)[0])); a+=2
