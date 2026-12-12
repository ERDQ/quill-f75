#!/usr/bin/env python3
"""Explore the stock screen menu in the emulator: post menu events (0x107a8), run the menu task (0x107d6) and the
display consumer (0xeef6, draw calls stubbed), record page / image pointer / drawn marks per state."""
import struct, sys
sys.path.insert(0, '/home/erdem/aula-f75max/tools')
from emu_fx import Emu, FW
from blrefs_lib import bl
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *
d = open(FW, 'rb').read()
STUBS = {0x6ce0, 0x12918, 0x12768, 0x1295c, 0x6994, 0x134d6, 0x1016e, 0x6c42, 0x69f6, 0x6c2e}

class M:
    def __init__(self):
        self.e = Emu(); self.e.boot(); self.log = []
        self.e.cpu.hook_add(UC_HOOK_CODE, self.hook)
        e = self.e
        e.b(0x20000274, 1); e.b(0x200000b9, 0)
    def hook(self, cpu, addr, size, _):
        if addr in STUBS:
            r = [cpu.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
            sp = cpu.reg_read(UC_ARM_REG_SP); st = struct.unpack('<I', bytes(cpu.mem_read(sp, 4)))[0]
            if addr == 0x6ce0: self.log.append(('B', r[0], r[1], r[2], r[3], st))
            elif addr in (0x12918, 0x12768, 0x1295c): self.log.append(('T', hex(addr), r[0], r[1], r[2]))
            cpu.reg_write(UC_ARM_REG_R0, 0); cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
    def regs(self, a, v=None):
        if v is not None: self.e.cpu.mem_write(a, bytes([v]))
        return self.e.b(a)
    def snap(self): return bytes(self.e.cpu.mem_read(0x20000000, 0x8000))
    def load(self, s): self.e.cpu.mem_write(0x20000000, s)
    def event(self, ev):
        self.log = []
        e = self.e
        e.cpu.reg_write(UC_ARM_REG_R0, ev); e.call(0x107a8)
        for _ in range(3):
            e.call(0x107d6, count=3_000_000)
        for _ in range(60):
            if e.b(0x200001de) == e.b(0x200001df): break
            e.b(0x20000274, 1); e.call(0xeef6, count=3_000_000)
        return self.state()
    def state(self):
        e = self.e
        ptr = struct.unpack('<I', bytes(e.cpu.mem_read(0x200001e0, 4)))[0]
        menu = bytes(e.cpu.mem_read(0x200001f4, 0x20))
        return dict(page=menu[5], ptr=ptr, menu=menu, S2=e.b(0x20000152), os=e.b(0x2000004d), log=list(self.log))

def fmt(s):
    marks = [x for x in s['log'] if x[0] == 'B' and x[3] < 128 or x[0] == 'T']
    full = [x for x in s['log'] if x[0] == 'B' and x[3] == 128]
    return 'page %2x ptr %06x m6..f %s S2 %d os %d | full %d | %s' % (s['page'], s['ptr'], s['menu'][6:16].hex(), s['S2'], s['os'], len(full),
        ' '.join('B(%d,%d %dx%d %x)' % x[1:] if x[0] == 'B' else 'T%s(%d,%d)' % (x[1][-4:], x[2], x[3]) for x in marks)[:300])

if __name__ == '__main__':
    m = M()
    m.regs(0x200001f9, 0x0c)
    base = m.snap()
    print('start', fmt(m.state()))
    for ev in range(0, 16):
        m.load(base)
        try: print('ev %2d ->' % ev, fmt(m.event(ev)))
        except Exception as ex: print('ev %2d ERR %s' % (ev, ex))
