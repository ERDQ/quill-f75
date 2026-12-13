#!/usr/bin/env python3
"""Read the crash record the firmware keeps in RAM (v79, 04 DE AB): when the keyboard hits a HardFault it saves the
registers there and resets itself. RAM survives that reset and a replug while the battery holds, so run this right
after the keyboard comes back, before anything else.
usage: python3 tools/fltread.py [--clear]      (--clear: read, then wipe the record, 04 DE AC)"""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node:
    raise SystemExit('no wired F75 found (aula-rgb wired_node() = None): run  python3 tools/f75diag.py  and send its output')
w = A.Wired(node)
op = 0xAC if '--clear' in sys.argv[1:] else 0xAB
pk = [4, 0xDE, 0, 0, op, 0, 0] + [0] * 57
o = None
for _ in range(3):
    # The reply buffer may still hold an older 04 DE reply (k16.py, aulad), which this used to take for the record
    # and print "no crash record". So first fill it with a harmless 04 E8 memory read, then any 04 DE reply is ours.
    w.set([4, 0xE8, 0, 0, 0x40, 0x7f, 0, 0x20] + [0] * 56); time.sleep(0.03); w.get()
    w.set(pk)
    end = time.monotonic() + 0.6
    while time.monotonic() < end:
        r = bytes(w.get())
        if r[1] == 0xDE:
            time.sleep(0.02)                          # at 16 kHz the reply may still be being written: two reads must agree
            if bytes(w.get()) == r: o = r[8:]; break
            continue
        time.sleep(0.005)
    if o: break
if not o: raise SystemExit('no reply to 04 DE %02X: replug and try again' % op)
f = struct.unpack_from('<14I', o, 0)
names = 'magic count exc_lr sp r0 r1 r2 r3 r12 lr pc psr stage sp_call'.split()
d = dict(zip(names, f))
if d['magic'] != 0x464c5437:
    print('no crash record (magic %08x): no HardFault since it was last cleared, or the battery ran out' % d['magic'])
    sys.exit(0)


def where(a):
    a &= ~1
    if 0x20004800 <= a < 0x20005000: return 'v105 lean tick, RAM (offset %#x)' % (a - 0x20004800)
    if 0x20007d00 <= a < 0x20007e00: return 'old RAM scan pass (offset %#x)' % (a - 0x20007d00)
    if 0x1a000 <= a < 0x40000: return 'Quill code, flash'
    if a < 0x1a000: return 'stock code, flash'
    if 0x20000000 <= a < 0x20008000: return 'RAM'
    return '?'


stages = {0xC01: 'lean tick started', 0xC02: 'lean tick: columns read', 0xC03: 'lean tick: at its end',
          0xC04: 'back in flash after the lean tick', 0xC05: 'knob done, second lean call',
          0xC06: 'second lean call returned'}
print('crashes recorded: %d%s' % (d['count'], '  (record wiped)' if op == 0xAC else ''))
print('pc  %08x  %s' % (d['pc'], where(d['pc'])))
print('lr  %08x  %s' % (d['lr'], where(d['lr'])))
st = d['stage']
print('stage %#x  %s' % (st, stages.get(st, '')))
print('exc_lr %08x  sp %08x  psr %08x  r0 %08x  r1 %08x  r2 %08x  r3 %08x  r12 %08x' %
      (d['exc_lr'], d['sp'], d['psr'], d['r0'], d['r1'], d['r2'], d['r3'], d['r12']))
