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


# ---- v106a bulk probe ----
INSTS = 0x4005c004
EP0CTL, EP5CTL = 0x4005c018, 0x4005c02c
SRAMW = []
def sram_w(uc, access, addr, size, value, data):
    if addr == 0x4005c08c and value & 1: uc.mem_write(0x4005c08c, struct.pack('<I', 0))
    if addr == 0x4005c080 and value & 1:
        SRAMW.append((r32(0x4005c078), r32(0x4005c07c))); uc.mem_write(0x4005c080, struct.pack('<I', 0))
def sram_r(uc, access, addr, size, value, data):
    if addr in (0x4005c08c, 0x4005c080): uc.mem_write(addr, struct.pack('<I', 0))
mu.hook_add(UC_HOOK_MEM_WRITE, sram_w, begin=0x4005c070, end=0x4005c090)
mu.hook_add(UC_HOOK_MEM_READ, sram_r, begin=0x4005c070, end=0x4005c090)
for a in range(0x20000298, 0x200002b4): w8(a, 0x40)
for e in range(7): w8(0x20000010 + e, 0)
for e in range(1, 7): w32(EP0CTL + 4 * e, 0x80000000)
call(syms['fx_rs_boot'])
d = open(img, 'rb').read()
STOCK_CFG = d[0x13a6e:0x13a6e + 0x74]
q5 = syms['q5_cfg']

def get_desc(typ, idx=0, windex=0, wlen=255):
    global SRAMW
    SRAMW = []
    w8(0x200012f5, 6); w8(0x200012f6, idx); w8(0x200012f7, typ); w8(0x200012f8, windex); w8(0x200012f9, 0)
    mu.mem_write(0x200012fa, struct.pack('<H', wlen))
    w32(EP0CTL, 0x80000000)
    call(0x17c4)                                          # stock usb_standard_request (bl at 0x17f6 patched)
    sent = b''.join(struct.pack('<I', v) for a, v in sorted(SRAMW))[:r32(EP0CTL) & 0x7f]
    return r32(0x20000018), r32(0x2000001c), r32(EP0CTL), sent

def cont():                                               # host took the packet: next IN on EP0
    global SRAMW
    SRAMW = []
    call(0x14da)
    return b''.join(struct.pack('<I', v) for a, v in sorted(SRAMW))[:r32(EP0CTL) & 0x7f]

def full(typ, wlen=255):
    p, n, c, s = get_desc(typ, wlen=wlen)
    out = s
    while r32(0x2000001c): out += cont()
    return out

base = full(2)
check(base == STOCK_CFG, 'no window: configuration request gets the stock 116 B descriptor (%d B)' % len(base))
check(full(1)[:4] == bytes.fromhex('12010002'), 'device descriptor unchanged')
check(len(full(2, wlen=9)) == 9 and full(2, wlen=9) == STOCK_CFG[:9], 'wLength 9 gets the 9 B header')

usb(0xDE, 0xC5)
o = bytes(mu.mem_read(USBPKT + 8, 40))
check(o[:2] == b'Q5', '04 DE C5 answers Q5 (%s)' % o[:4])
v = struct.unpack_from('<8I', o, 4)
check(v[6] == 1, 'window open after C5')
new = full(2)
check(len(new) == 0x84 and new[:0x74][5:] == STOCK_CFG[5:] and new[:2] == STOCK_CFG[:2] and new[3] == STOCK_CFG[3],
      'window: 132 B descriptor, interfaces 0-3 byte for byte the stock ones')
check(new[2] == 0x84 and new[4] == 5 and new[0x74:] == bytes.fromhex('0904040001ff00000007058502400000'),
      'window: wTotalLength 132, 5 interfaces, interface 4 vendor class, bulk IN 0x85 64 B')
check(full(2, wlen=9) == new[:9], 'window: the 9 B header says 132 / 5 interfaces')
check(full(1)[:4] == bytes.fromhex('12010002'), 'window: device descriptor unchanged')
p, n, c, s = get_desc(2, windex=1)
check(p == 0 or (p != q5 and p != q5 + 0x40), 'window: request with another wIndex goes to the stock handler')
p, n, c, s = get_desc(0x22, idx=0, windex=0)
check(s[:2] == bytes.fromhex('0501'), 'window: HID report descriptor still the stock one')

state['cyc'] += int(31e6 * 48)                            # 31 s later
check(full(2) == STOCK_CFG, 'after 30 s the stock descriptor comes back')
usb(0xDE, 0xC5); check(len(full(2)) == 0x84, 'C5 again opens it')
usb(0xDE, 0xC6); check(full(2) == STOCK_CFG, 'C6 ends the window at once')

# probe on EP5
w32(EP5CTL, 0x80000000)
usb(0xDE, 0xC7)
o = bytes(mu.mem_read(USBPKT + 8, 40))
check(o[:4] == b'Q5\x01\x00', 'C7 starts the probe (%s)' % o[:4])
check(r32(EP5CTL) == 0xa0000008, 'EP5 armed with 8 B (%#x)' % r32(EP5CTL))
def ack(bit, ctl, t_us):
    state['cyc'] = int(t_us * 48)
    if ctl: w32(ctl, 0x80000000)
    w32(INSTS, bit); call(syms['fx_usbirq']); w32(INSTS, 0)
NF = int(sys.argv[3]) if len(sys.argv) > 3 else 40
t = 5e7
ok = True
for k in range(NF):
    t += 20; ack(0x1000, EP5CTL, t); ok &= r32(EP5CTL) == 0xa0000008
check(ok, 'every EP5 ACK re-arms EP5 with 8 B')
ack(0x100, 0x4005c01c, t + 5)
def page(p):
    usb(0xDE, 0xCD, p); return bytes(mu.mem_read(USBPKT + 8, 48))
v = struct.unpack_from('<8I', page(0), 4)
check(v[0] == NF, 'n5 counts EP5 ACKs only (%d)' % v[0])
h = list(struct.unpack_from('<16H', page(1), 4)) + list(struct.unpack_from('<16H', page(2), 4))
print('     gaps', h)
pkb = max(range(32), key=lambda i: h[i])
check(pkb in (5, 6) and sum(h) == NF - 1, '20 us gaps land in the 20-27 us bins (%d), %d gaps' % (pkb, sum(h)))
for k in range(NF):
    t += 300; ack(0x1000, EP5CTL, t)
v = struct.unpack_from('<8I', page(0), 4)
check(v[3] == NF, 'gaps of 128 us and more counted as over (%d)' % v[3])
w32(0x20004500 + 12, 19999)  # n5
ack(0x1000, EP5CTL, t + 20)
check(r32(0x20004500) == 0, 'stops after 20000 ACKs')
w32(EP5CTL, 0x80000000); ack(0x1000, EP5CTL, t + 40)
check(r32(EP5CTL) == 0x80000000, 'no re-arm once stopped')
check(r32(0x20004400) == 0, 'v105f probe untouched')

# ---- v107b: delayed re-arm ----
if 'dly' in open(sys.argv[2].replace('fx.elf', 'ui.c')).read():
    w32(EP5CTL, 0x80000000)
    usb(0xDE, 0xC7, 0, 60)
    v = struct.unpack_from('<10I', bytes(mu.mem_read(USBPKT + 8, 48)), 4)
    check(v[8] == 60 and v[9] == 8000, 'C7 0 60: delay 60 us, stops after 8000 (%d, %d)' % (v[8], v[9]))
    tt = 9e7; okd = True; spent = []
    for k in range(20):
        tt += 150
        state['cyc'] = int(tt * 48); w32(EP5CTL, 0x80000000)
        w32(INSTS, 0x1000); call(syms['fx_usbirq']); w32(INSTS, 0)
        spent.append(us() - tt); okd &= r32(EP5CTL) == 0xa0000008
    check(okd, 'delayed: EP5 re-armed before the interrupt returns')
    check(min(spent) >= 60 and max(spent) < 75, 'delayed: re-arm 60..75 us after the ACK (%.1f..%.1f)' % (min(spent), max(spent)))
    v = struct.unpack_from('<10I', page(0), 4)
    check(v[0] == 20, 'delayed: 20 ACKs counted (%d)' % v[0])
    usb(0xDE, 0xC7, 0, 200)
    v = struct.unpack_from('<10I', bytes(mu.mem_read(USBPKT + 8, 48)), 4)
    check(v[8] == 100, 'delay capped at 100 us (%d)' % v[8])
    w32(0x20004500 + 12, 7999); tt += 300; state['cyc'] = int(tt * 48); w32(EP5CTL, 0x80000000)
    w32(INSTS, 0x1000); call(syms['fx_usbirq']); w32(INSTS, 0)
    check(r32(0x20004500) == 0 and r32(EP5CTL) == 0x80000000 and us() - tt < 20, 'delayed: stops at 8000, no wait, no re-arm')
    usb(0xDE, 0xC7, 0, 0)
    v = struct.unpack_from('<10I', bytes(mu.mem_read(USBPKT + 8, 48)), 4)
    check(v[8] == 0 and v[9] == 20000, 'C7 0 0: no delay, 20000 (%d, %d)' % (v[8], v[9]))
    usb(0xDE, 0xC6)
print('\n%d failure(s)' % fails)
