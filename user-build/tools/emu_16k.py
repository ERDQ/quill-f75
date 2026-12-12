#!/usr/bin/env python3
"""Run the built Quill image's own Thumb code (fx_scantick, fx_usbcmd 0xE1) in Unicorn with a simulated key matrix,
GPIO ports, SysTick and LED timers. Usage: emu_scan.py IMAGE.bin FX.elf"""
import random, struct, subprocess, sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

img, elf = sys.argv[1], sys.argv[2]
syms = {}
for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3: syms[p[2]] = int(p[0], 16)

UI = 0x20006000
O = dict(sh=260, sh_col=276, sh_full=277, scan_k=111, fast=288, settle=289, rawk=780, t_sh=912, sh_skips=916, kt=908,
         kraw=664, kcnt=665, kstab=666, kq=668, kinit=669, scan8=777, ms=4, magic=0, ramok=844)
RS = 0x20007e00
R = dict(magic=0, mode=4, settle=5, copied=6, variant=148, hs=149, hs_was=150, hs_mr0=160, hs_led=162)
SCAN_FLAG, SCAN_BUF, USBPKT = 0x20000042, 0x2000136f, 0x2000131c
GPA, GPB, GPC, GPD = 0x40044000, 0x40046000, 0x40048000, 0x4004a000
COLS = [('A', 4), ('A', 5), ('C', 0), ('C', 1), ('C', 2), ('C', 3), ('A', 6), ('A', 7), ('C', 4), ('C', 5),
        ('C', 6), ('C', 7), ('C', 14), ('C', 8), ('C', 9)]
ROWS = [('B', 14), ('B', 15), ('B', 19), ('D', 19), ('A', 19), ('A', 18)]
PORT = {GPA: 'A', GPB: 'B', GPC: 'C', GPD: 'D'}

mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.mem_map(0, 0x40000)
mu.mem_write(0, open(img, 'rb').read())
mu.mem_map(0x20000000, 0x8000)
mu.mem_map(0x40000000, 0x80000)
mu.mem_map(0xe000e000, 0x1000)

state = {'cyc': 0, 'latch': {'A': 0, 'C': 0}, 'matrix': [0] * 15}
RVR = 23999


def cvr():
    return RVR - (state['cyc'] % (RVR + 1))


def port_value(port):
    on = [i for i, (p, b) in enumerate(COLS) if (state['latch'][p] >> b) & 1]
    v = 0
    for c in on:
        for r, (p, b) in enumerate(ROWS):
            if p == port and (state['matrix'][c] >> r) & 1: v |= 1 << b
    return v


def on_read(uc, access, addr, size, value, data):
    base = addr & ~0xfff
    if base in PORT and addr == base:
        uc.mem_write(addr, struct.pack('<I', port_value(PORT[base])))
    elif addr == 0xe000e018:
        uc.mem_write(UI + 4, struct.pack('<I', state['cyc'] // (RVR + 1)))   # SysTick handler keeps UI->ms in step
        uc.mem_write(addr, struct.pack('<I', cvr()))
    elif addr == 0xe000e014:
        uc.mem_write(addr, struct.pack('<I', RVR))


def on_write(uc, access, addr, size, value, data):
    base = addr & ~0xfff
    if base in (GPA, GPC):
        p = PORT[base]
        if addr == base + 0x24: state['latch'][p] |= value
        elif addr == base + 0x28: state['latch'][p] &= ~value


def on_code(uc, addr, size, data):
    state['cyc'] += 3            # rough: ~3 cycles an instruction from flash


mu.hook_add(UC_HOOK_MEM_READ, on_read, begin=0x40000000, end=0x4007ffff)
mu.hook_add(UC_HOOK_MEM_READ, on_read, begin=0xe000e000, end=0xe000efff)
mu.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=0x40000000, end=0x4007ffff)
mu.hook_add(UC_HOOK_CODE, on_code)
RET = 0x3fff0                                         # a 'b .' trap in flash as return address
mu.mem_write(RET, b'\xfe\xe7')
mu.mem_write(0x1eda, b'\x70\x47')                    # stock flash page writer -> bx lr (no flash writes in the test)


def call(fn, *args):
    mu.mem_write(UI + 4, struct.pack('<I', state['cyc'] // (RVR + 1)))
    for r, a in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), args): mu.reg_write(r, a)
    mu.reg_write(UC_ARM_REG_SP, 0x20002d60)            # stock stack top (0x20007e00.. holds RS)
    mu.reg_write(UC_ARM_REG_LR, RET | 1)
    mu.emu_start(fn | 1, RET, count=4_000_000)
    return mu.reg_read(UC_ARM_REG_R0)


def r8(a): return mu.mem_read(a, 1)[0]
def r32(a): return struct.unpack('<I', mu.mem_read(a, 4))[0]
def w8(a, v): mu.mem_write(a, bytes([v]))
def w32(a, v): mu.mem_write(a, struct.pack('<I', v))
def us(): return state['cyc'] / 48.0


def r16(a): return struct.unpack('<H', mu.mem_read(a, 2))[0]
fails = 0
def check(cond, msg):
    global fails
    print(('ok   ' if cond else 'FAIL ') + msg)
    if not cond: fails += 1

TMR = [0x40006000, 0x40000000, 0x40002000, 0x40004000, 0x4000a000]
for t in TMR: w32(t + 8, 23)
def usb(cmd, b4=0, b5=0, b6=0):
    mu.mem_write(USBPKT, bytes(64)); w8(USBPKT + 4, b4); w8(USBPKT + 5, b5); w8(USBPKT + 6, b6)
    call(syms['fx_usbcmd'], cmd, 0)
def pres(): return [r32(t + 8) for t in TMR]


# ---------------------------------------------------------------- v105 lean fast tick
import collections
call(syms['fx_rs_boot'])
call(syms['set_fastscan'], 0xff, 0, 0xff)
UIo = dict(cp_isr_n=None)
LN = 0x20004700
LEAN_AT = 0x20004800
T3 = 0x40006000
mu.mem_write(0x20004000, b'\xa5' * 0x1000)          # junk where the lean code goes: it must come from the copy

def lt(ctl):
    usb(0xDE, 0xD5, ctl)
    o = mu.mem_read(USBPKT + 8, 56)
    return o

# random RAM must not turn it on
w32(LN, 0x12345678)
call(syms['fx_rs_boot'])
check(r32(LN) == 0, 'reset clears the lean switch (LN->go)')

def arm_fast(wait=62):
    usb(0xDE, 0xA9, 2)                                # RAM scan live, settle 2
    usb(0xDE, 0xB8, wait)                             # fast tick, LEDs off


# ---------------------------------------------------------------- v106 16 kHz scan mode (04 D2 / Settings menu)
def d2(m):
    mu.mem_write(USBPKT, bytes(64)); w8(USBPKT, 4); w8(USBPKT + 1, 0xD2); w8(USBPKT + 5, 1); w8(USBPKT + 16, m)
    call(syms['fx_usbcmd'], 0xD2, 0)
    return mu.mem_read(USBPKT + 8, 24)
call(syms['fx_rs_boot']); call(syms['set_fastscan'], 0xff, 0, 0xff)
o = d2(3)
check(o[0:2] == b'ST' and o[15] == 3, '04 D2 scan 3: reports 16 kHz (%d)' % o[15])
check(r32(LN) == 0x4C4E3035 and r32(LN + 20) == 1, 'lean tick armed and copied (go %#x copied %d)' % (r32(LN), r32(LN + 20)))
check(r8(RS + 5) == 8, 'v106b: 16 kHz uses settle 8 (%d)' % r8(RS + 5))
RSA = 0x20007e00
mr0 = struct.unpack('<H', mu.mem_read(RSA + 0x6c, 2))[0] if False else None
o = lt(0)
check(o[2] & 0x10, 'lat switch 7 (lean) shows on')
# ticks: first one switches the LEDs off (old path), then lean
counts = collections.Counter()
def hk(uc, addr, size, d): counts['ram' if 0x20004800 <= addr < 0x20005000 else 'x'] += 1
h = mu.hook_add(UC_HOOK_CODE, hk)
seen = 0
w8(SCAN_FLAG, 0)
state['matrix'] = [0] * 15
for n in range(200):
    if n == 50: state['matrix'][3] = 0x4
    state['cyc'] += 48 * 62
    w32(T3 + 0xA8, 1); call(syms['fx_ledirq'])
    if r8(SCAN_FLAG):
        seen = max(seen, mu.mem_read(SCAN_BUF, 15)[3]); w8(SCAN_FLAG, 0)
check(counts['ram'] > 1000, 'ticks ran the lean code (%d RAM instructions)' % counts['ram'])
check(seen != 0, 'key seen through the 16 kHz mode')
check(r32(LN + 212) == 0 and r32(0x40062000) & 0xffff == 0x31, 'v106c: no LPCTRL write in steady ticks (%d writes, LPCTRL %#x)' % (r32(LN + 212), r32(0x40062000)))
w32(0x40062000, 0x5AFA0039)                              # as if stock 0x1361e turned the accelerator back on
state['cyc'] += 48 * 62; w32(T3 + 0xA8, 1); call(syms['fx_ledirq']); w8(SCAN_FLAG, 0)
check(r32(0x40062000) == 0x5AFA0031 and r32(LN + 212) >= 1, 'v106c: an accelerator turned on meanwhile is turned off again (%#x, %d writes)' % (r32(0x40062000), r32(LN + 212)))
mr = r32(T3 + 0x20) & 0xffff
check(mr == 113, 'timer MR0 = 113 (wait 57 us): %d' % mr)
o = d2(0)
check(o[15] == 0 and r32(LN) == 0, 'back to 4 kHz: lean off (go %#x)' % r32(LN))
check(not (lt(0)[2] & 0x10), 'lat switch 7 off again')
d2(2); o = d2(3); check(o[15] == 3 and r8(RS + 5) == 8, '12 -> 16 kHz, settle 8'); o = d2(2)
check(o[15] == 2 and r32(LN) == 0 and r8(RS + 5) == 2, '16 -> 12 kHz: lean off, settle 2 again (%d)' % r8(RS + 5))
mu.hook_del(h)
print('fails:', fails)
d2(3); lt(0x80 | 1)
check(r32(LN) == 0x4C4E3035 and lt(0)[2] & 0x10, 'at 16 kHz a lat switch change keeps the lean tick on')
d2(0)
print('fails:', fails)
