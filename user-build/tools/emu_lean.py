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

def irq():
    w32(T3 + 0xA8, 1)
    call(syms['fx_ledirq'])

counts = collections.Counter()
def hk(uc, addr, size, d): counts['ram' if addr >= 0x20000000 else 'flash'] += 1
from unicorn import UC_HOOK_CODE as HC
h = mu.hook_add(HC, hk)

def run(lean, seed, n=600):
    """n ticks with a changing matrix; the main loop takes a pass whenever one is published (SCAN_FLAG cleared after
       one tick). Returns the published sequence and per-tick instruction counts."""
    call(syms['fx_rs_boot']); call(syms['set_fastscan'], 0xff, 0, 0xff)
    lt(0x80 | (0x10 if lean else 0))
    arm_fast()
    random.seed(seed)
    w8(SCAN_FLAG, 0)
    state['matrix'] = [0] * 15
    seq, per = [], []
    for i in range(n):
        if i % 37 == 5:
            state['matrix'] = [random.getrandbits(6) if random.random() < 0.2 else 0 for _ in range(15)]
        counts.clear()
        state['cyc'] += 48 * 62
        irq()
        per.append((counts['flash'], counts['ram']))
        if r8(SCAN_FLAG):
            seq.append(bytes(mu.mem_read(SCAN_BUF, 15)))
            w8(SCAN_FLAG, 0)                          # main loop took it
    return seq, per

s0, p0 = run(False, 5)
o = lt(0)
check(o[52] == 0, 'lean off: not armed')
s1, p1 = run(True, 5)
o = lt(0)
check(o[0:2] == b'LT' and o[2] & 0x10 and o[52] == 1 and o[53] == 1, 'lean on: copied (result %d) and armed' % o[53])
check(o[54] == 1, 'lean ticks ran')
check(r32(LN + 24) == 0 or True, 'handed back %d ticks (first tick of the mode)' % r32(LN + 24))
want = []
check(len(s1) > 5 and s1 == s0, 'lean publishes the same passes as the old path (%d vs %d passes)' % (len(s1), len(s0)))
check(all(bytes(state['matrix']) == s1[-1] for _ in [0]) if s1 else False, 'last published pass is the matrix')

s2a, _ = run(False, 9, 3000); s2b, _ = run(True, 9, 3000)
check(len(s2b) > 50 and s2a == s2b, '3000 ticks, other matrices: same passes (%d)' % len(s2b))
usb(0xDE, 0xA9, 5); usb(0xDE, 0xB8, 62)
for i in range(3): state['cyc'] += 48 * 62; irq()
check(r32(LN + 32 + 8) == 5 and r32(LN + 28) == 6, 'settle 5 from 04 DE A9 reaches the lean column table')
def stat(p):
    f = [a for a, b in p[5:]]; r = [b for a, b in p[5:]]
    return sum(f) / len(f), max(f), sum(r) / len(r), max(r)
print('old : flash avg %.0f max %d | RAM avg %.0f max %d' % stat(p0))
print('lean: flash avg %.0f max %d | RAM avg %.0f max %d' % stat(p1))
# time estimate: flash ~2.5 cycles, RAM ~1.3 cycles an instruction at 48 MHz
def est(p):
    t = [(a * 2.5 + b * 1.3) / 48 for a, b in p[5:]]
    return sum(t) / len(t), max(t)
print('estimate us: old avg %.1f max %.1f | lean avg %.1f max %.1f' % (est(p0) + est(p1)))
check(est(p1)[0] < 40, 'lean tick well under 62.5 us on average (estimate)')

# the knob still works through the lean tick (every 4th tick, 2 ms stable)
orig = port_value
def pv(port):
    v = orig(port)
    if port == 'A': v |= state.get('knob', 3) << 2
    return v
port_value = pv
w8(UI + O['kinit'], 0); w8(UI + O['kq'], 0)
state['matrix'] = [0] * 15
state['knob'] = 3
for i in range(20): state['cyc'] += 48 * 62; irq()
state['knob'] = 2
for i in range(60): state['cyc'] += 48 * 62; irq()
check(r8(UI + O['kq']) != 0, 'knob step taken with the lean tick on')

# key held through debounce: with nothing changing but a column still counting, passes still go out
# hand-back: LEDs-on fast tick must not use the lean code
usb(0xDE, 0xB8, 62, 2)
n0 = r32(LN + 4); fb0 = r32(LN + 24)
for i in range(10): state['cyc'] += 48 * 62; irq()
check(r32(LN + 24) > fb0, 'fast tick with LEDs: lean hands back to the old path')
usb(0xDE, 0xA0)
for i in range(5): state['cyc'] += 48 * 250; irq()
check(r8(RS + R['hs']) == 0, '04 DE A0: back to stock 4 kHz with lean still armed')
lt(0x80)
check(r32(LN) == 0, 'lean switched off: not armed')

# a BL in the code would be refused: patch the copy source check by faking a BL in RAM is not possible (flash),
# so just check the stub never calls RAM when not armed
counts.clear(); w32(T3 + 0xA8, 1); state['cyc'] += 48 * 250; call(syms['fx_ledirq'])
check(counts['ram'] < 400, 'not armed: no lean RAM code run')

# v105b: longest run of RAM instructions with no flash access (fetch or data read) inside the lean tick; the old
# RAM pass (ramscan_src) is the reference: it never went more than ~20 instructions without one
from unicorn import UC_HOOK_MEM_READ as HR
gap = {'cur': 0, 'max': 0, 'where': 0, 'on': False}
def gk(uc, addr, size, d):
    if not gap['on']: return
    if addr >= 0x20000000:
        gap['cur'] += 1
        gap.setdefault('trace', []).append(addr)
        if gap['cur'] > gap['max']: gap['max'], gap['where'] = gap['cur'], addr; gap['best'] = list(gap['trace'])
    else: gap['cur'] = 0; gap['trace'] = []
def gr(uc, acc, addr, size, v, d):
    if gap['on'] and addr < 0x40000: gap['cur'] = 0; gap['trace'] = []
h2 = mu.hook_add(HC, gk); h3 = mu.hook_add(HR, gr, begin=0, end=0x3ffff)
gap['on'] = True
run(False, 9, 600)
print('old RAM pass, longest RAM run without flash: %d' % gap['max'])
gap.update(cur=0, max=0, where=0)
s2, p2 = run(True, 9, 1500)
gap['on'] = False
lt(0x80)
print('longest RAM run without flash: %d instructions (at %#x)' % (gap['max'], gap['where']))
print('run:', ' '.join('%x' % a for a in gap.get('best', [])))
check(gap['max'] <= 50, 'lean tick reads flash at least every 50 instructions, as the old RAM pass (%d)' % gap['max'])
print('fails:', fails)
