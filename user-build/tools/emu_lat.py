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

call(syms['fx_rs_boot'])
call(syms['set_fastscan'], 0xff, 0, 0xff)

# ---------------- v104 lat ----------------
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC
LT = 0x20006f00
L = dict(magic=0, on=4, busy=5, qn=6, ver=7, t_key=8, t_q=12, ack1=16, ack2=20, ack_skip=24, defer=28, flush=32, merge=36, patch=40, q=44)
calls = {'a70': [], '1eda': []}
a70_ret = [0]
def hook_a70(uc, addr, size, data):
    calls['a70'].append((uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2)))
    uc.reg_write(UC_ARM_REG_R0, a70_ret[0]); uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
def hook_1eda(uc, addr, size, data):
    r0, r1, r2 = (uc.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
    from unicorn.arm_const import UC_ARM_REG_R3
    r3 = uc.reg_read(UC_ARM_REG_R3)
    calls['1eda'].append((r0, bytes(uc.mem_read(r1, r3)), r2, r3))
    uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
def hook_ret(uc, addr, size, data):
    uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
mu.hook_add(UC_HOOK_CODE, hook_a70, begin=0xa70, end=0xa70)
mu.hook_add(UC_HOOK_CODE, hook_1eda, begin=0x1eda, end=0x1eda)
mu.hook_add(UC_HOOK_CODE, hook_ret, begin=0xf00, end=0xf00)

def call_from(site_ret, fn, *args):
    """call fn as if from the stock bl whose return address is site_ret (a 'b .' trap is put there)"""
    old = bytes(mu.mem_read(site_ret, 2)); mu.mem_write(site_ret, b'\xfe\xe7')
    for r, a in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, __import__('unicorn').arm_const.UC_ARM_REG_R3), args): mu.reg_write(r, a)
    mu.reg_write(UC_ARM_REG_SP, 0x20002d60); mu.reg_write(UC_ARM_REG_LR, site_ret | 1)
    mu.emu_start(fn | 1, site_ret, count=4_000_000)
    mu.mem_write(site_ret, old)

def lt(): return {k: (r32(LT + o) if o % 4 == 0 and k not in ('q',) else r8(LT + o)) for k, o in L.items()}
def lat(ctl):
    usb(0xDE, 0xD5, ctl)
    return bytes(mu.mem_read(USBPKT, 64))

EP1F, EP2F, CONNA, FASTUSB = 0x2000005f, 0x20000063, 0x200000e6, UI + 776
check(all(b == 0 for b in mu.mem_read(LT, 64)), 'boot: every latency switch off (LT cleared by fx_rs_boot)')
w8(LT + 4, 7); call(syms['fx_rs_boot']); check(r8(LT + 4) == 0, 'a reset turns the switches off again')

rep = lat(0x00)
check(rep[8:10] == b'LT' and rep[10] == 0 and rep[4] == 0xD5, '04 DE D5 00: reads, all off')

def irq(insts):
    w32(0x4005c004, insts); calls['a70'].clear(); call(syms['fx_usbirq'])

w8(FASTUSB, 1); w8(CONNA, 0)
w8(EP1F, 1); irq(0x100)
check(calls['a70'] == [] and r8(EP1F) == 1, 'switch off: the USB interrupt sends nothing (as v102)')

rep = lat(0x81)
check(rep[10] == 1 and r32(LT) == 0x4C543034, '04 DE D5 81: ACK resend on')
w8(EP1F, 1); irq(0x100)
check(calls['a70'] == [(1, 0x200000a1, 8)] and r8(EP1F) == 0 and r32(LT + 16) == 1, 'EP1 ACK with a report waiting: sent from the interrupt, flag cleared')
w8(EP1F, 0); irq(0x100)
check(calls['a70'] == [], 'EP1 ACK, nothing waiting: nothing sent')
w8(EP2F, 1); irq(0x200)
check(calls['a70'] == [(2, 0x2000139c, 16)] and r8(EP2F) == 0 and r32(LT + 20) == 1, 'EP2 ACK: EP2 report sent')
w8(EP1F, 1); w8(LT + 5, 1); irq(0x100)
check(calls['a70'] == [] and r8(EP1F) == 1 and r32(LT + 24) == 1, 'main loop busy with the reports: the interrupt keeps out (counted)')
w8(LT + 5, 0)
a70_ret[0] = 1; irq(0x100)
check(calls['a70'] == [(1, 0x200000a1, 8)] and r8(EP1F) == 1, 'endpoint still busy (a70 = 1): flag kept for the main loop')
a70_ret[0] = 0
w8(CONNA, 2); irq(0x100); check(calls['a70'] == [], 'wireless (CONN 2): left alone'); w8(CONNA, 0)
w8(EP1F, 1); irq(0x400)
check(calls['a70'] == [], 'other USB interrupt (no ACK bit): nothing sent')
w8(EP1F, 0)

# busy counter balanced by the main-loop paths
calls['a70'].clear(); call(syms['fx_ep_send'], 1, 0x200000a1, 8)
check(r8(LT + 5) == 0 and len(calls['a70']) == 1, 'fx_ep_send (stock 0x2e2 path): busy counter back to 0')
w8(EP1F, 1); call(syms['usb_flush']) if 'usb_flush' in syms else None
check(r8(LT + 5) == 0, 'usb_flush: busy counter back to 0')

# 4: priorities, through the main-loop task
ipr = lambda: [r32(0xe000e400 + 4 * i) for i in range(8)] + [r32(0xe000ed20) >> 24]
def menutask():
    try: call(syms['fx_menutask'])
    except Exception as e: print('info fx_menutask stopped:', e)
lat(0x81); menutask(); p_off = ipr()
check(p_off[:8] == [0x40404040, 0x40404040, 0x40404000] + [0x40404040] * 5 and p_off[8] == 0x40, 'prio off: v72 table (UART 0, rest 0x40)')
lat(0x83); menutask(); p1 = ipr()
check(p1[0] == 0x40408040 and p1[2] == 0x40404000 and p1[4] == 0x40404040 and p1[8] == 0x40, 'bit 1: USB 0x80 under the scan (0x40), rest unchanged')
lat(0x8b); menutask(); p2 = ipr()
check(p2[0] == 0xC0C080C0 and p2[2] == 0xC0C0C000 and p2[4] == 0x40C0C0C0 and p2[1] == 0xC0C0C0C0 and p2[8] == 0xC0,
      'bits 1+3: scan 0x40 > USB 0x80 > rest and SysTick 0xc0, UART 0')
lat(0x80); menutask(); check(ipr() == p_off, 'off again: v72 table back')
# IRQ19 held out of non-endpoint USB work only while prio is on
writes = []
def wr(uc, access, addr, size, value, data): writes.append((addr, value))
h = mu.hook_add(__import__('unicorn').UC_HOOK_MEM_WRITE, wr, begin=0xe000e100, end=0xe000e1ff)
w32(0xe000e100, 1 << 19)
lat(0x82); writes.clear(); irq(0x1); check((0xe000e180, 1 << 19) in writes and (0xe000e100, 1 << 19) in writes, 'prio on, control request: IRQ19 off during the stock handler, then on')
writes.clear(); irq(0x100); check(writes == [], 'prio on, plain ACK: IRQ19 untouched')
lat(0x80); writes.clear(); irq(0x1); check(writes == [], 'prio off: IRQ19 untouched')
w32(0xe000e100, 0); lat(0x82); writes.clear(); irq(0x1); check(writes == [], 'IRQ19 disabled (sleep): not turned on by the USB interrupt')
mu.hook_del(h)

# 5: lighting save held while typing
lat(0x84)
SRC = 0x200017b6
def ms(): return r32(UI + 4)
cur = bytes(mu.mem_read(0x8000, 20))
new = bytearray(cur); new[1] ^= 0x01; new[2] = (new[2] + 1) & 0xff
mu.mem_write(SRC, bytes(new))
calls['1eda'].clear()
w32(LT + 8, (ms() - 50) & 0xffffffff)                                # a key event 50 ms ago
call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
check(calls['1eda'] == [] and r8(LT + 6) == 1 and r32(LT + 28) == 1, 'lighting save 50 ms after a key: held, nothing written')
new2 = bytearray(new); new2[3] ^= 0x10; mu.mem_write(SRC, bytes(new2))
call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
check(calls['1eda'] == [] and r32(LT + 36) == 1 and bytes(mu.mem_read(LT + 44, 20)) == bytes(new2), 'second save while typing: merged into the waiting one')
mu.mem_write(SRC, bytes(new))
call_from(0x5936 + 4, syms['fx_flashw'], 0x9000, SRC, 0, 4)
check(len(calls['1eda']) == 1 and calls['1eda'][0][0] == 0x9000 and r8(LT + 6) == 1, 'other page (0x9000, radio report): written at once, save still waiting')
calls['1eda'].clear()
w32(LT + 8, (ms() - 100) & 0xffffffff); menutask()
check(calls['1eda'] == [] and r8(LT + 6) == 1, 'main loop 100 ms after the key: still waiting')
w32(LT + 8, (ms() - 400) & 0xffffffff); menutask()
check([c[0] for c in calls['1eda']] == [0x8000] and calls['1eda'][0][1] == bytes(new2) and r8(LT + 6) == 0 and r32(LT + 32) == 1,
      'no key for 300 ms: the newest save is written once')
# 2 s cap while typing goes on
calls['1eda'].clear(); mu.mem_write(SRC, bytes(new))
w32(LT + 8, (ms() - 10) & 0xffffffff); call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
w32(LT + 12, (ms() - 2100) & 0xffffffff); w32(LT + 8, (ms() - 10) & 0xffffffff); menutask()
check(len(calls['1eda']) == 1 and r8(LT + 6) == 0, 'typing for 2 s: written anyway')
# not typing: written at once
calls['1eda'].clear(); mu.mem_write(SRC, bytes(new2))
w32(LT + 8, (ms() - 5000) & 0xffffffff); call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
check(len(calls['1eda']) == 1 and r8(LT + 6) == 0, 'no recent key: written at once (as v102)')
# connection byte changes: at once
calls['1eda'].clear(); c2 = bytearray(new); c2[10] ^= 1; mu.mem_write(SRC, bytes(c2))
w32(LT + 8, (ms() - 10) & 0xffffffff); call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
check(len(calls['1eda']) == 1, 'save that changes the connection mode: written at once')
# other writer of page 0x8000 while one waits: waiting one first, flash-read bytes patched
calls['1eda'].clear(); mu.mem_write(SRC, bytes(new2))
w32(LT + 8, (ms() - 10) & 0xffffffff); call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
stale = bytearray(cur); stale[0] = 0xa5; stale[10] = new2[10]; mu.mem_write(SRC, bytes(stale))
call_from(0xb71a, syms['fx_flashw'], 0x8000, SRC, 0, 20)
w = [c[1] for c in calls['1eda']]
exp = bytearray(stale)
for i in (1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 16, 17): exp[i] = new2[i]
check(len(w) == 2 and w[0] == bytes(new2) and w[1] == bytes(exp) and r32(LT + 40) == 1,
      'led_save_page_8000 while a save waits: waiting one written first, its flash-read bytes get the new values')
calls['1eda'].clear(); w32(LT + 8, (ms() - 10) & 0xffffffff)
lat(0x80); mu.mem_write(SRC, bytes(new)); call_from(0xdfc2, syms['fx_flashw'], 0x8000, SRC, 0, 20)
check(len(calls['1eda']) == 1, 'switch off: lighting save written at once')

# mode-screen dots: rrect never writes outside the strip
if 'sy0' in syms:
    w32(syms['sy0'], 104)
    bad = []
    hh = mu.hook_add(__import__('unicorn').UC_HOOK_MEM_WRITE, lambda uc, a, s, addr, sz, v, d=None: None, begin=0, end=0)
    def wr2(uc, access, addr, size, value, data):
        if 0x20004000 <= addr < 0x20005000: bad.append(addr)
    hh = mu.hook_add(__import__('unicorn').UC_HOOK_MEM_WRITE, wr2, begin=0x20004000, end=0x20004fff)
    mu.reg_write(__import__('unicorn').arm_const.UC_ARM_REG_R3, 108)
    sp = 0x20002d60 - 8; w32(sp, 2); w32(sp + 4, 0xffff)
    mu.reg_write(UC_ARM_REG_SP, sp); mu.reg_write(UC_ARM_REG_LR, RET | 1)
    for r, a in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), ((-46) & 0xffffffff, 104, (-40) & 0xffffffff)): mu.reg_write(r, a)
    mu.emu_start(syms['rrect'] | 1, RET, count=400000)
    check(bad == [], 'mode dot at x = -46: nothing written below the screen buffer')
    mu.hook_del(hh)

# typing time from the key hook
w32(LT + 8, 0); w8(0x20000000 + 0, r8(0x20000000))
print('\n%d failure(s)' % fails)
sys.exit(1 if fails else 0)
