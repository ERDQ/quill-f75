#!/usr/bin/env python3
"""Emulate the stock display-message consumer (0xeef6) for each message id and list what it draws.
Every function the consumer calls (except the switch helper) is stubbed: its arguments are recorded."""
import struct, sys
sys.path.insert(0, '/home/erdem/aula-f75max/tools')
from emu_fx import Emu, FW
from blrefs_lib import bl
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *
d = open(FW, 'rb').read()
LO, HI = 0xeef6, 0xfc86
targets = sorted({bl(d, a) for a in range(LO, HI, 2) if bl(d, a)} - {0x13872, None})
targets = [t for t in targets if not (LO <= t < HI)]
NAMES = {0x6ce0: 'BLIT'}

def trace(msg, extra=None):
    e = Emu(); e.boot()
    log = []
    def hook(cpu, addr, size, _):
        if addr in targets:
            r = [cpu.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
            sp = cpu.reg_read(UC_ARM_REG_SP); st = struct.unpack('<3I', bytes(cpu.mem_read(sp, 12)))
            log.append((addr, r, st))
            cpu.reg_write(UC_ARM_REG_R0, 0)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
    e.cpu.hook_add(UC_HOOK_CODE, hook)
    e.b(0x200001f9, 0); e.b(0x200000b9, 0); e.b(0x20000274, 1)
    e.b(0x200001de, 1); e.b(0x200001df, 0); e.b(0x20002041, msg)
    for a, v in (extra or {}).items(): e.b(a, v)
    try: e.call(LO, count=200000)
    except Exception as ex: log.append(('ERR', str(ex)))
    return log

if __name__ == '__main__':
    for m in range(256):
        log = trace(m)
        if not log: continue
        parts = []
        for it in log:
            if it[0] == 'ERR': parts.append('ERR'); continue
            a, r, st = it
            if a == 0x6ce0: parts.append('BLIT(%d,%d %dx%d @%#x)' % (r[0], r[1], r[2], r[3], st[0]))
            else: parts.append('f%x(%s)' % (a, ','.join('%#x' % v for v in r)))
        print('%#04x: %s' % (m, '  '.join(parts)))
