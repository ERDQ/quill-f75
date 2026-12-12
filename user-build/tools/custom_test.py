"""v41: USB mode list / select and custom slots in the emulator (flash page writer 0x1eda is emulated).
usage: venv/bin/python -I tools/custom_test.py patch"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from regress import mk
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_PC, UC_ARM_REG_LR
d = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else 'patch')
e, syms, ev = mk(d)
writes = []
def pagew(c, a, s, _):
    base, src, off, n = (c.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3))
    c.mem_write(base + off, bytes(c.mem_read(src, n))); writes.append((hex(base), off, n))
    c.reg_write(UC_ARM_REG_PC, c.reg_read(UC_ARM_REG_LR))
e.cpu.hook_add(UC_HOOK_CODE, pagew, begin=0x1eda, end=0x1eda)
PKT = 0x2000131c
def usb(cmd, b4=0, b5=0, b6=0, data=b''):
    p = bytearray(64); p[0] = 4; p[1] = cmd; p[4] = b4; p[5] = b5; p[6] = b6; p[8:8 + len(data)] = data
    e.cpu.mem_write(PKT, bytes(p)); e.cpu.reg_write(UC_ARM_REG_R0, cmd); e.cpu.reg_write(UC_ARM_REG_R1, 0)
    e.call(syms['fx_usbcmd'] & ~1, count=5_000_000); return bytes(e.cpu.mem_read(PKT, 64))
UI = 0x20006000
def loop(n=1):
    for _ in range(n):
        ms = struct.unpack('<I', bytes(e.cpu.mem_read(UI + 4, 4)))[0]
        e.cpu.mem_write(UI + 4, struct.pack('<I', ms + 1)); e.call(syms['fx_menutask'] & ~1, count=50_000_000)
ok = True
def check(name, c):
    global ok; ok &= bool(c); print(('PASS ' if c else 'FAIL ') + name)
r = usb(0xE4, 0); check('info %s' % list(r[8:15]), r[8] == ord('M') and r[9] == 1 and r[10] >= 26)
names = {}
for m in range(0, r[9] + r[10]):
    q = usb(0xE4, 1, m, 0); names[m] = (q[9], q[12:60].split(b'\0')[0].decode())
print(names)
check('mode 1 name', names[1][1] == 'Yağmur + Şimşek' and names[10] == (2, 'Boş yuva'))
slot = bytearray(48); slot[0] = 0xC5; slot[1] = 4; slot[2] = 0; slot[3] = 64; slot[4] = 64; slot[7] = 2
slot[8:20] = bytes([255, 0, 80, 255, 140, 0, 0, 200, 255, 120, 0, 255]); nm = 'Benim Spiral'.encode(); slot[24:24 + len(nm)] = nm
r = usb(0xE3, 0, 1, 0, bytes(slot)); loop(2)
check('slot written once %s' % writes, writes == [('0x3e000', 0, 48)])
r = usb(0xE3, 0, 0); check('slot read back', r[8:56] == bytes(slot))
q = usb(0xE4, 1, 10, 1); check('mode 10 is the custom one: %s' % q[12:40].split(b'\0')[0], q[9] == 1 and q[12:24] == b'Benim Spiral')
usb(0xE4, 2, 10); loop(3)
check('selected mode 10, S[2] = %d' % e.b(0x20000152), e.b(0x20000152) == 10)
lit = 0
for f in range(40):
    e.b(0x20000153, 1); e.call(0xdb8e, count=30_000_000)
lit = sum(1 for i in range(126) if e.b(0x20001b3c + i) or e.b(0x20001bba + i) or e.b(0x20001c38 + i))
check('custom effect draws (%d LEDs lit)' % lit, lit > 80)
usb(0xE4, 2, 11); loop(3); check('empty slot refused, still 10', e.b(0x20000152) == 10)
usb(0xE3, 0, 1, 0, bytes(slot)); loop(2); check('same data not rewritten %s' % writes, [w for w in writes if w[0] == '0x3e000'] == [('0x3e000', 0, 48)])
print('ALL PASS' if ok else 'SOME FAILED'); sys.exit(0 if ok else 1)
