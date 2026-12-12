#!/usr/bin/env python3
"""Emulate stock F75 Max lighting engine (no device access).
boot(): run Keil scatter-load from 0xc8 until main (0x77a) so RAM holds real initial values.
Then per mode: settings[+2]=mode, call init dispatcher 0xd9a2, then N frames of draw dispatcher 0xdb8e.
"""
import struct, sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_MCLASS, UC_MODE_THUMB, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0

FW = '/home/erdem/aula-f75max/firmware/f75max_stock_v110_reverted.bin'
SET = 0x20000150
R, G, B, MASK = 0x20001b3c, 0x20001bba, 0x20001c38, 0x20001cb6
STOP, MAIN = 0x3F000, 0x77a
INIT, DRAW = 0xd9a2, 0xdb8e

class Emu:
    def __init__(self, image=None):
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.cpu.mem_map(0, 0x40000)
        self.cpu.mem_write(0, image or open(FW, 'rb').read())
        self.cpu.mem_map(0x20000000, 0x10000)
        self.cpu.mem_map(0x40000000, 0x80000)
        self.cpu.mem_map(0xE000E000, 0x2000)
        self.stop_at = None
        self.cpu.hook_add(UC_HOOK_CODE, self._code)

    def _code(self, cpu, address, size, _):
        if address == STOP or address == self.stop_at:
            cpu.emu_stop()

    def b(self, a, v=None):
        if v is not None: self.cpu.mem_write(a, bytes([v & 0xff]))
        return self.cpu.mem_read(a, 1)[0]

    def call(self, addr, count=2_000_000):
        self.cpu.reg_write(UC_ARM_REG_SP, 0x2000F000)
        self.cpu.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.cpu.emu_start(addr | 1, STOP + 2, count=count)
        if self.cpu.reg_read(UC_ARM_REG_PC) & ~1 != STOP:
            raise RuntimeError('%#x did not return (pc=%#x)' % (addr, self.cpu.reg_read(UC_ARM_REG_PC)))

    def boot(self):
        self.stop_at = MAIN
        self.cpu.reg_write(UC_ARM_REG_SP, 0x20002d60)
        self.cpu.emu_start(0xc8 | 1, 0, count=5_000_000)
        pc = self.cpu.reg_read(UC_ARM_REG_PC) & ~1
        self.stop_at = None
        assert pc == MAIN, 'boot stopped at %#x' % pc

    def frame(self):
        r = self.cpu.mem_read(R, 126); g = self.cpu.mem_read(G, 126)
        bb = self.cpu.mem_read(B, 126); m = self.cpu.mem_read(MASK, 126)
        return bytes(r), bytes(g), bytes(bb), bytes(m)

def run_mode(mode, frames=40, brightness=5, speed=3):
    e = Emu(); e.boot()
    e.b(SET + 2, mode)
    e.b(SET + 0x12, 0xff)  # brightness scale used by compositor (unknown units)
    e.call(INIT)
    out = []
    for i in range(frames):
        e.b(SET + 3, 1)
        e.call(DRAW)
        out.append(e.frame())
    return e, out

if __name__ == '__main__':
    e = Emu(); e.boot()
    print('boot ok; settings[0..0x30]:', bytes(e.cpu.mem_read(SET, 0x30)).hex(' '))
    for mode in range(int(sys.argv[1]) if len(sys.argv) > 1 else 21):
        try:
            e, fr = run_mode(mode)
            lit = [sum(1 for i in range(126) if (f[0][i] or f[1][i] or f[2][i]) and f[3][i]) for f in fr]
            changes = sum(1 for a, b2 in zip(fr, fr[1:]) if a != b2)
            print('mode %2d: +1=%-3d lit/frame %s.. changes=%d' % (mode, e.b(SET + 1), lit[:8], changes))
        except (UcError, RuntimeError, AssertionError) as x:
            print('mode %2d: ERROR %s' % (mode, x))
