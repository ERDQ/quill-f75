#!/usr/bin/env python3
"""Emulate stock routines with a model of the SN32F29x flash controller (0x40062000),
so runtime erase/program of the data pages lands in an image copy. No device access.
Model (from stock 0x12aec/0x12b6e and elibosley settings.c):
  +0x08 CTRL: bit0 PG, bit1 PER, bit6 START   +0x0c DATA   +0x10 ADDR   +0x04 STATUS (reads 0 = idle)
"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unicorn import UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR
from emu_fx import Emu, FW

FC = 0x40062000
PAGE = 0x400


class FlashEmu(Emu):
    def __init__(self, image=None, stubs=()):
        super().__init__(image)
        self.flash = bytearray(image or open(FW, 'rb').read())
        self.ctrl = 0; self.addr = 0; self.ptr = 0
        self.erased = []; self.programmed = set()
        self.stubs = set(stubs)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self._fw, begin=FC, end=FC + 0x20)
        self.cpu.hook_add(UC_HOOK_CODE, self._stub)

    def _stub(self, cpu, address, size, _):
        if address in self.stubs:
            if address == 0x12f68 and self.ctrl & 2:      # stock 'start + wait' helper
                a = self.addr & ~(PAGE - 1)
                self.flash[a:a + PAGE] = b'\xff' * PAGE; self.erased.append(a)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def _fw(self, cpu, access, address, size, value, _):
        off = address - FC
        if off == 0x10:
            self.addr = value; self.ptr = value
        elif off == 0x08:
            self.ctrl = value
            if value & 0x40 and value & 2:
                a = self.addr & ~(PAGE - 1)
                self.flash[a:a + PAGE] = b'\xff' * PAGE; self.erased.append(a)
        elif off == 0x0c and self.ctrl & 1:
            a = self.ptr
            old = struct.unpack_from('<I', self.flash, a)[0]
            struct.pack_into('<I', self.flash, a, old & value)   # NOR: can only clear bits
            self.programmed.add(a & ~(PAGE - 1)); self.ptr += 4

    def sync(self):
        """make code-visible flash match the modelled flash (data pages are read back by the firmware)"""
        self.cpu.mem_write(0, bytes(self.flash))


def checksum(b):
    return sum(struct.unpack('<%dH' % (len(b) // 2), b)) & 0xffff
