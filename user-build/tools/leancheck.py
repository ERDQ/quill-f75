#!/usr/bin/env python3
"""Read-only check after a lean crash (no flashing, nothing written): reads keyboard memory over USB (04 E8, as
tools/mem.py) and compares the lean tick's RAM copy (0x20004800) with lean_src in flash, then prints the lean state
(LN at 0x20004700), the crash record stage and the flash setting register LPCTRL.
RAM keeps its contents across the reset a crash does, so run it right after replugging, before anything else.
usage: python3 -I tools/leancheck.py [patch/fx.elf]"""
import os, struct, subprocess, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader('ar', os.path.expanduser('~/.local/bin/aula-rgb'))
A = module_from_spec(spec_from_loader('ar', ld)); ld.exec_module(A)
elf = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'patch', 'fx.elf')
sym = {}
for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3: sym[p[2]] = int(p[0], 16)
s, e = sym['lean_src'] & ~1, sym['lean_end'] & ~1
w = A.Wired(A.wired_node())


def rd(a):
    for _ in range(40):
        w.set([0x04, 0xE8, 0, 0, a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24 & 255] + [0] * 56); r = w.get()
        if r[1] == 0xE8 and r[3] == 1 and r[4] == 0: return bytes(r[8:56])
        time.sleep(0.005)
    raise SystemExit('no answer to 04 E8 at %#x' % a)


def block(a, n):
    out = b''
    while len(out) < n: out += rd(a + len(out))
    return out[:n]


n = e - s
fl, ram = block(s, n), block(0x20004800, n)
diff = [i for i in range(n) if fl[i] != ram[i]]
print('fx.elf: lean_src %#x, %d bytes' % (s, n))
if not diff: print('RAM copy at 0x20004800: identical to flash (%d bytes)' % n)
else:
    print('RAM copy at 0x20004800: %d bytes DIFFER, first at +%#x (RAM %#x), last at +%#x'
          % (len(diff), diff[0], 0x20004800 + diff[0], diff[-1]))
    for i in diff[:12]: print('   +%#05x  flash %02x  RAM %02x' % (i, fl[i], ram[i]))
ln = struct.unpack_from('<8I', block(0x20004700, 32))
lpw = struct.unpack_from('<I', block(0x20004700 + 212, 4))[0]
print('LN: go %#x n %d slow %d t1 %d d %d copied %d fb %d tset %d lpw %d' % (ln + (lpw,)))
f = struct.unpack_from('<14I', block(0x20007f40, 56))
print('crash record: count %d stage %#x pc %#x lr %#x' % (f[1], f[12], f[10], f[9]))
lp = struct.unpack_from('<I', rd(0x40062000))[0]
print('LPCTRL now %#010x' % lp)
