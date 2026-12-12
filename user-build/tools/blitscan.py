#!/usr/bin/env python3
"""List stock display blits: calls to 0x6ce0(x, y, w, h, [sp]=ext-flash address).
Tracks movs/mov/ldr-literal into r0-r4 and the str rN,[sp] before each BL (linear, per basic run)."""
import struct, sys, capstone
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from blrefs_lib import bl
d = open(sys.argv[1], 'rb').read()
md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB | capstone.CS_MODE_MCLASS)
BLIT = 0x6ce0
rows = []
for site in range(0, 0x19c00, 2):
    if bl(d, site) != BLIT: continue
    regs = {}; sp0 = None
    start = site - 40
    for i in md.disasm(d[start:site], start):
        ops = i.op_str.replace(' ', '').split(',')
        m = i.mnemonic
        try:
            if m in ('movs', 'mov') and ops[1].startswith('#'): regs[ops[0]] = int(ops[1][1:], 0)
            elif m in ('movs', 'mov') and ops[1] in regs: regs[ops[0]] = regs[ops[1]]
            elif m in ('movs', 'mov'): regs.pop(ops[0], None)
            elif m == 'ldr' and 'pc' in i.op_str:
                imm = int(i.op_str.split('#')[1].rstrip(']'), 0); la = ((i.address + 4) & ~3) + imm
                regs[ops[0]] = struct.unpack_from('<I', d, la)[0]
            elif m == 'str' and ops[1] == '[sp]': sp0 = regs.get(ops[0], '?' + ops[0])
            elif m in ('adds', 'subs', 'lsls', 'ldrb', 'ldrh', 'ldr', 'add', 'muls', 'uxtb', 'uxth'): regs.pop(ops[0], None)
            elif m in ('bl', 'b', 'pop', 'push', 'bx') or m.startswith('b'): regs = {}; sp0 = sp0 if m.startswith('str') else sp0
        except (IndexError, ValueError):
            regs.pop(ops[0], None)
    g = lambda r: regs.get(r, '?')
    rows.append((site, g('r0'), g('r1'), g('r2'), g('r3'), sp0))
for site, x, y, w, h, a in rows:
    f = lambda v: ('%d' % v) if isinstance(v, int) else str(v)
    fa = ('%#x' % a) if isinstance(a, int) else str(a)
    size = (w * h * 2) if isinstance(w, int) and isinstance(h, int) else '?'
    print('%#07x  x=%-4s y=%-4s w=%-4s h=%-4s addr=%-10s bytes=%s' % (site, f(x), f(y), f(w), f(h), fa, size))
print(len(rows), 'blit calls')
