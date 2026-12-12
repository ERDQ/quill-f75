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

call(syms['fx_rs_boot'])
call(syms['set_fastscan'], 0xff, 0, 0xff)
check(r32(UI) == 0x5549494C and r8(UI + O['fast']) == 1 and r8(UI + O['scan_k']) == 15, 'ui_init with the new magic: own reader on, whole passes')

# RAM scanner live (04 DE A9), as the menu arms it
usb(0xDE, 0xA9)
check(r32(RS) == 0x52533738 and r8(RS + R['mode']) == 2 and r8(RS + R['copied']) == 1, '04 DE A9: RAM scanner copied and live')

random.seed(11)
ok = True
for trial in range(150):
    state['matrix'] = [random.getrandbits(6) if random.random() < 0.3 else 0 for _ in range(15)]
    state['matrix'][trial % 15] ^= 1                  # always a change, so the pass is published
    w8(SCAN_FLAG, 0); state['cyc'] += 48 * 300
    call(syms['fx_scantick'])
    got = list(mu.mem_read(SCAN_BUF, 15))
    if got != state['matrix'] or r8(SCAN_FLAG) != 1:
        check(False, 'RAM pass %d: published %s want %s' % (trial, got, state['matrix'])); ok = False; break
if ok: check(True, '150 RAM-scanner passes published exactly the simulated matrix')

# menu modes
call(syms['scan_mode_set'], 1)
check(r8(UI + O['scan8']) == 1 and r8(RS + R['hs']) == 0 and pres() == [11] * 5 and call(syms['scan_mode']) == 1,
      '8 kHz: no fast tick, prescaler 11 on all five LED timers, menu shows 8 kHz')
call(syms['scan_mode_set'], 2)
check(r8(UI + O['scan8']) == 0 and pres() == [23] * 5 and r8(RS + R['hs']) == 1 and r16(RS + R['hs_mr0']) == 153
      and r8(RS + R['hs_led']) == 0 and call(syms['scan_mode']) == 2, '12 kHz: timers back to 23, fast tick 77 us, LEDs off, menu shows 12 kHz')
call(syms['scan_mode_set'], 0)
check(r8(UI + O['scan8']) == 0 and r8(RS + R['hs']) == 0 and r8(RS + R['mode']) == 0 and pres() == [23] * 5
      and call(syms['scan_mode']) == 0, '4 kHz: stock again')
call(syms['scan_mode_set'], 1); call(syms['scan_mode_set'], 0)
check(r8(UI + O['scan8']) == 0 and pres() == [23] * 5 and call(syms['scan_mode']) == 0, '8 kHz -> 4 kHz: timers back to 23')
# 04 DE B8 (fast tick) after B4 must drop double speed
usb(0xDE, 0xA9); usb(0xDE, 0xB4)
check(r8(UI + O['scan8']) == 1 and pres() == [11] * 5, '04 DE B4: all five timers at 11')
usb(0xDE, 0xB8)
check(r8(UI + O['scan8']) == 0 and pres() == [23] * 5 and r8(RS + R['hs']) == 1, '04 DE B8 after B4: timers back to 23 before the fast tick')
usb(0xDE, 0xA0)

# 04 E1 A8 / A4 (aulad): five timers
usb(0xE1, 0, 0, 0xA8); check(pres() == [11] * 5, '04 E1 A8: prescaler 11 on all five (0x40000000 too)')
usb(0xE1, 0, 0, 0xA4); check(pres() == [23] * 5, '04 E1 A4: back to 23')
w32(0x40000000 + 8, 0); usb(0xE1, 0, 0, 0xA8)
check(r32(0x40000008) == 0 and r32(0x40006008) == 11, 'a timer that is not set up (prescaler 0) is left alone')
usb(0xE1, 0, 0, 0xA4); w32(0x40000008, 23)

# skip while the main loop has not taken the last pass
usb(0xDE, 0xA9)
state['matrix'] = [0] * 15; state['matrix'][2] = 4
w8(SCAN_FLAG, 0); state['cyc'] += 48 * 300; call(syms['fx_scantick'])
w8(SCAN_FLAG, 1)                                      # published, main loop busy
state['matrix'][2] = 0x24
sk = r32(UI + O['sh_skips']); state['cyc'] += 48 * 60; call(syms['fx_scantick'])
check(r32(UI + O['sh_skips']) == sk and r8(UI + O['sh'] + 2) == 0x24, '4 kHz: never skips (the pass ran)')
call(syms['scan_mode_set'], 1)
w8(SCAN_FLAG, 1); w8(UI + O['sh_full'], 0)
state['matrix'][2] = 0x20
w32(UI + O['t_sh'], int(us()) | 1)                   # last pass just finished (the harness clock runs slow per call)
sk = r32(UI + O['sh_skips']); state['cyc'] += 48 * 60; call(syms['fx_scantick'])
check(r32(UI + O['sh_skips']) == sk + 1 and r8(UI + O['sh'] + 2) == 0x24, '8 kHz: tick 60 us after a pass skips while the main loop is busy')
state['cyc'] += 48 * 200; call(syms['fx_scantick'])
check(r8(UI + O['sh'] + 2) == 0x20 and r32(UI + O['sh_skips']) == sk + 1, '8 kHz: 220 us after the last pass it reads again')
w8(SCAN_FLAG, 0); state['cyc'] += 48 * 40; call(syms['fx_scantick'])
check(mu.mem_read(SCAN_BUF, 15)[2] == 0x20, 'the waiting pass is published once the main loop took the old one')
w8(SCAN_FLAG, 0); state['cyc'] += 48 * 40; sk = r32(UI + O['sh_skips']); call(syms['fx_scantick'])
check(r32(UI + O['sh_skips']) == sk, 'idle main loop: no skip')

# 12 kHz through the real IRQ entry
call(syms['scan_mode_set'], 2)
for t in TMR[1:]: w32(t, 1)                          # PWM timers running
w32(0x400060a8, 1)                                     # MR0 flag
state['matrix'] = [0] * 15; state['matrix'][9] = 2
w8(SCAN_FLAG, 0); state['cyc'] += 48 * 100
c0 = state['cyc']; call(syms['fx_ledirq']); pass_cost = (state['cyc'] - c0) // 3
check(mu.mem_read(SCAN_BUF, 15)[9] == 2 and r8(RS + R['hs_was']) == 1, '12 kHz IRQ: pass published')
check(all(r32(t) == 0 for t in TMR[1:]), '12 kHz: all four PWM timers stopped (0x40000000 too)')
check((r32(0x40006020) & 0xffff) == 153, '12 kHz: MR0 = 153 (77 us)')
w8(SCAN_FLAG, 1); state['matrix'][9] = 0; w32(0x400060a8, 1); w32(UI + O['t_sh'], int(us()) | 1); state['cyc'] += 48 * 80
sk = r32(UI + O['sh_skips']); c0 = state['cyc']; call(syms['fx_ledirq']); skip_cost = (state['cyc'] - c0) // 3
check(r32(UI + O['sh_skips']) == sk + 1, '12 kHz IRQ: skips while the main loop is busy')
print('info 12 kHz IRQ: ~%d instructions with a pass, ~%d when skipped' % (pass_cost, skip_cost))
call(syms['scan_mode_set'], 0)
w32(0x400060a8, 1); w8(SCAN_FLAG, 0); call(syms['fx_ledirq'])
check((r32(0x40006020) & 0xff) == 0xff and r8(RS + R['hs_was']) == 0, 'leaving 12 kHz: stock MR0 back')

# knob: 2 ms of real time at any tick rate
w8(UI + O['kinit'], 0); w8(UI + O['kq'], 0)
orig = port_value
def pv(port):
    v = orig(port)
    if port == 'A': v |= state.get('knob', 3) << 2
    return v
port_value = pv
def tick(dt):
    state['cyc'] += int(48 * dt); w8(SCAN_FLAG, 0); call(syms['fx_scantick'])
state['matrix'] = [0] * 15
state['knob'] = 3; tick(80)
state['knob'] = 2; t0 = us(); tick(1)                   # change seen at this tick
taken_early = False
while us() - t0 < 1900:
    if r8(UI + O['kstab']) == 2: taken_early = True
    tick(20)
check(not taken_early and r8(UI + O['kq']) == 0, 'knob change not taken within 1.9 ms (emulated) of ticks')
while us() - t0 < 2600: tick(20)
check(r8(UI + O['kq']) != 0 and r8(UI + O['kstab']) == 2, 'knob change taken once 2 ms passed')
kq0 = r8(UI + O['kq']); state['knob'] = 3; t1 = us(); tick(1); state['knob'] = 2
while us() - t1 < 2600: tick(20)
check(r8(UI + O['kstab']) == 2 and r8(UI + O['kq']) == kq0, 'a 1-tick glitch that comes back does not count as a step')

# 04 DF: skipped ticks are the 7th word
w32(UI + O['sh_skips'], 5)
usb(0xDF)
out = mu.mem_read(USBPKT, 64)
words = [struct.unpack_from('<I', out, 8 + 4 + 4 * i)[0] for i in range(7)] if out[8:10] == b'CP' else None
if words is None:
    for base in range(0, 40):
        if out[base:base + 2] == b'CP': words = [struct.unpack_from('<I', out, base + 4 + 4 * i)[0] for i in range(7)]; break
check(words is not None and words[6] == 5, '04 DF: skipped ticks reported (%s)' % (words,))

print('\n%d failure(s)' % fails)
sys.exit(1 if fails else 0)
