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

# ---- v105f three-endpoint poll probe (04 DE C3 / CB) ----
EPCTL = {1: 0x4005c01c, 4: 0x4005c028, 6: 0x4005c030}
INSTS = 0x4005c004
SRAMW = []
def usb_sram(uc, access, addr, size, value, data):     # USB SRAM writes finish at once; keep what was written
    if addr == 0x4005c08c and value & 1:
        SRAMW.append((r32(0x4005c084), r32(0x4005c088)))
        uc.mem_write(0x4005c08c, struct.pack('<I', 0))
def usb_sram_rd(uc, access, addr, size, value, data):
    if addr == 0x4005c08c: uc.mem_write(addr, struct.pack('<I', 0))
mu.hook_add(UC_HOOK_MEM_WRITE, usb_sram, begin=0x4005c08c, end=0x4005c08c)
mu.hook_add(UC_HOOK_MEM_READ, usb_sram_rd, begin=0x4005c08c, end=0x4005c08c)
BIT = {1: 0x100, 4: 0x800, 6: 0x2000}
for a in range(0x20000298, 0x200002b4): w8(a, 0x40)          # endpoint sizes
for e in range(7): w8(0x20000010 + e, 0)                       # no stall
for e, a in EPCTL.items(): w32(a, 0x80000000)                  # enabled, NAK (ready to arm)
call(syms['fx_rs_boot'])
usb(0xDE, 0xC3)
o = bytes(mu.mem_read(USBPKT + 8, 40))
check(o[:4] == b'P3\x01\x00', '04 DE C3 starts the probe (reply %s)' % o[:4])
check(all(r32(a) != 0x80000000 for a in EPCTL.values()), 'C3 arms EP1, EP4 and EP6 (%s)' % [hex(r32(a)) for a in EPCTL.values()])
check(r32(0x20004400) == 0x50503033, 'probe state at 0x20004400')
check(r32(EPCTL[4]) == 0xa0000040 and r32(EPCTL[6]) == 0xa0000008 and r32(EPCTL[1]) == 0xa0000008, 'EP4 armed with 64 B, EP6 and EP1 with 8 B')

def ack(ep, t_us):
    state['cyc'] = int(t_us * 48)
    w32(EPCTL[ep], 0x80000000)                                  # hardware: sent, back to NAK
    w32(INSTS, BIT[ep])
    call(syms['fx_usbirq'])
    w32(INSTS, 0)
    return r32(EPCTL[ep]) != 0x80000000                         # armed again

base = 1000.0
NF = int(sys.argv[3]) if len(sys.argv) > 3 else 40
rearm = True
for k in range(NF):                                            # order 1, 4 (64 B), 6: 6 lands ~62 us after 1
    t = base + k * 125
    rearm &= ack(1, t); rearm &= ack(4, t + 51); rearm &= ack(6, t + 62)
check(rearm, 'every ACK re-arms its endpoint')

def page(p):
    usb(0xDE, 0xCB, p)
    return bytes(mu.mem_read(USBPKT + 8, 40))
p0 = page(0)
n1, n4, n6, t0, tend, bits, busy, size = struct.unpack_from('<8I', p0, 4)
check(p0[:4] == b'P3\x01\x00' and (n1, n4, n6) == (NF, NF, NF), 'page 0 counts one per ACK (%d %d %d), busy %d, size %d' % (n1, n4, n6, busy, size))
hist = [struct.unpack_from('<16H', page(p), 4) for p in (1, 2, 3)]
for name, h in zip(('1->4', '1->6', '4->6'), hist): print('     %s' % name, list(h))
pk = lambda h: max(range(16), key=lambda i: h[i])
check(pk(hist[0]) == 6 and pk(hist[1]) in (7, 8) and pk(hist[2]) == 1, 'gaps land in the right 8 us bins (1->4 48-55, 1->6 56-71 with the emulated ISR time, 4->6 8-15)')
check(sum(hist[1]) >= NF - 1, 'every EP6 ACK counted against the EP1 ACK before it (%d)' % sum(hist[1]))

w32(0x20004404, 23999)                                          # n1 near the limit: stops by itself
ack(1, base + NF * 125)
check(r32(0x20004400) == 0, 'stops after 24000 ACKs')
w32(EPCTL[1], 0x80000000)
ack(1, base + (NF + 1) * 125)
check(r32(EPCTL[1]) == 0x80000000, 'no re-arm once stopped')
# the other order (6 before the 64 B packet): the probe must show EP6 right after EP1
for e, a in EPCTL.items(): w32(a, 0x80000000)
usb(0xDE, 0xC3)
b2 = base + 10000
for k in range(NF):
    t = b2 + k * 125
    ack(1, t); ack(6, t + 12); ack(4, t + 63)
h = [struct.unpack_from('<16H', page(p), 4) for p in (1, 2)]
print('     order 1,6,4: 1->4', list(h[0]), '1->6', list(h[1]))
check(pk(h[1]) in (1, 2) and pk(h[0]) in (7, 8), 'order 1, 6, 4 shows EP6 12-23 us after EP1 (no spacing)')
print('\n%d failure(s)' % fails)
