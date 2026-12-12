#!/usr/bin/env python3
"""List byte/half/word loads+stores at [reg,#off] where reg was loaded (LDR literal) with BASE.
Simple linear tracking inside each function region; good enough for Keil -O code.
usage: fieldrefs.py image BASE [offset ...]"""
import sys, struct, capstone
from capstone import arm_const as A
d = open(sys.argv[1], 'rb').read()
BASE = int(sys.argv[2], 16)
want = {int(x, 16) for x in sys.argv[3:]}
md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB | capstone.CS_MODE_MCLASS)
md.detail = True
CODE_END = 0x19c00

def fstart(a):
    for b in range(a, max(0, a - 0x2000), -2):
        if (struct.unpack_from('<H', d, b)[0] & 0xff00) == 0xb500:
            return b
    return None

hits = {}
a = 0
while a < CODE_END:
    regs = {}
    for i in md.disasm(d[a:CODE_END], a):
        a = i.address + i.size
        m = i.mnemonic
        if m == 'ldr' and len(i.operands) == 2 and i.operands[1].type == A.ARM_OP_MEM and i.operands[1].mem.base == A.ARM_REG_PC:
            lit = ((i.address + 4) & ~3) + i.operands[1].mem.disp
            if lit + 4 <= len(d):
                regs[i.operands[0].reg] = struct.unpack_from('<I', d, lit)[0]
            continue
        if m in ('ldrb', 'strb', 'ldrh', 'strh', 'ldr', 'str') and len(i.operands) == 2 and i.operands[1].type == A.ARM_OP_MEM:
            mem = i.operands[1].mem
            if regs.get(mem.base) == BASE and mem.index == 0:
                off = mem.disp
                if not want or off in want:
                    hits.setdefault(off, []).append((i.address, m, i.op_str))
        # destination register clobbered -> forget
        if i.operands and i.operands[0].type == A.ARM_OP_REG and m not in ('str', 'strb', 'strh', 'cmp', 'tst', 'cmn', 'push', 'stm'):
            regs.pop(i.operands[0].reg, None)
        if m in ('bl', 'blx', 'bx', 'pop', 'b') or m.startswith('b') and m not in ('bic', 'bics'):
            regs = {}
    else:
        a += 2

for off in sorted(hits):
    sites = hits[off]
    print('+%#04x: %d refs' % (off, len(sites)))
    for addr, m, ops in sites[:40]:
        print('    %#07x f@%-8s %s %s' % (addr, hex(fstart(addr) or 0), m, ops))
