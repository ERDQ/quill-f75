#!/usr/bin/env python3
"""16 kHz scan from the computer, on the firmware already on the keyboard (v105b or later, nothing is flashed).
It stays on until you turn it off or replug the keyboard (a replug always starts at 4 kHz, the stock scan).
  python3 tools/k16.py on [--settle N] [--wait W]   lean fast tick from RAM, LEDs off, wait W us (default 57 = ~16 kHz),
                                                    settle N (default 8); then 2 s of what the keyboard measures
  python3 tools/k16.py off                          back to 4 kHz, lean switch off
  python3 tools/k16.py                              only measure (tick/s, IRQ %, avg / max us)
Settle = how long each column is driven before its row lines are read. Too short and a key can also show up in the
next column (Alt+1 gives 1 then 2); every extra step costs ~3 us a pass (settle 8 = ~55 us, IRQ ~84 % at 16 kHz)."""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node: raise SystemExit('no wired F75 found')
w = A.Wired(node)


def tx(cmd, b4=0, b5=0, b6=0, tag=None):
    pk = [4, cmd, 0, 0, b4, b5, b6] + [0] * 57
    for _ in range(3):
        w.set(pk)
        end = time.monotonic() + 0.6
        while time.monotonic() < end:
            r = bytes(w.get())
            if r[1] == cmd and (tag is None or r[8:10] == tag):
                # at 16 kHz the keyboard may still be writing its reply when we read it: take it only once
                # two reads 20 ms apart agree
                time.sleep(0.02); r2 = bytes(w.get())
                if r2 == r: return r[8:]
                continue
            time.sleep(0.005)
    raise SystemExit('no reply to 04 %02X: replug the keyboard (it starts at 4 kHz)' % cmd)


def measure():
    tx(0xDF, 0xA5, tag=b'CP'); time.sleep(2.0)
    el, n, s, mx, sn, ss, sk = struct.unpack_from('<7I', tx(0xDF, 0, tag=b'CP'), 4)
    if not el or not n: print('nothing measured'); return
    print('tick/s %.0f  pass/s %.0f  IRQ %.1f %%  avg %.1f us  max %d us'
          % (n * 1e6 / el, (n - sk) * 1e6 / el, 100.0 * s / el, s / n, mx))


args = sys.argv[1:]
def opt(name, dflt, lo, hi):
    if name in args:
        i = args.index(name); v = int(args[i + 1]); del args[i:i + 2]
    else: v = dflt
    if not lo <= v <= hi: raise SystemExit('%s must be %d..%d' % (name, lo, hi))
    return v
settle, wait = opt('--settle', 8, 1, 40), opt('--wait', 57, 50, 255)
cmd = args[0] if args else ''
try:
    if cmd == 'on':
        o = tx(0xDE, 0xD5, 0, tag=b'LT')
        if o[6] < 3: raise SystemExit('needs v105b or later (lat version %d)' % o[6])
        o = tx(0xDE, 0xD5, 0x80 | o[2] | 0x10, tag=b'LT'); o = tx(0xDE, 0xD5, 0, tag=b'LT')
        if not o[52]: raise SystemExit('lean did not arm (copy result %d)' % o[53])
        tx(0xDE, 0xA9, settle, 0, tag=b'RS')
        tx(0xDE, 0xB8, wait, 0, tag=b'RS')
        time.sleep(0.3)
        print('on: wait %d us, settle %d, lean' % (wait, settle)); measure()
    elif cmd == 'off':
        tx(0xDE, 0xA0, tag=b'RS')
        o = tx(0xDE, 0xD5, 0, tag=b'LT'); tx(0xDE, 0xD5, 0x80 | (o[2] & ~0x10), tag=b'LT')
        print('off: 4 kHz, lean off')
    elif cmd == '': measure()
    else: raise SystemExit(__doc__)
except OSError as e:
    raise SystemExit('keyboard dropped off (%s): replug it, then run  python3 tools/fltread.py' % e)
