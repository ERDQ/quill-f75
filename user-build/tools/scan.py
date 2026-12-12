#!/usr/bin/env python3
"""Scan speed without the menu (same as Settings > Scan), then 3 s of what the keyboard measures (04 DF).
usage: python3 tools/scan.py [0|1|2|3]      0 = 4 kHz, 1 = 8 kHz with LEDs, 2 = 12 kHz LEDs off,
                                            3 = 16 kHz LEDs off (v106, lean tick from RAM); no argument: only measure
Not saved: a replug brings back 4 kHz. 16 kHz needs v106; older firmware stays where it was."""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node:
    raise SystemExit('no wired F75 found (aula-rgb wired_node() = None): run  python3 tools/f75diag.py  and send its output')
w = A.Wired(node)
NAMES = ['4 kHz', '8 kHz', '12 kHz', '16 kHz']


def txp(pk, cmd, tag):
    for _ in range(3):
        w.set(pk)
        end = time.monotonic() + 0.6
        while time.monotonic() < end:
            r = bytes(w.get())
            if r[1] == cmd and r[8:10] == tag: return r[8:]
            time.sleep(0.005)
    raise SystemExit('no reply to 04 %02X: replug it, it boots at 4 kHz' % cmd)


def d2(mode=None):
    pk = [4, 0xD2, 0, 0, 0, 0, 0] + [0] * 57
    if mode is not None: pk[5] = 1; pk[16] = mode
    return txp(pk, 0xD2, b'ST')


def cpu(reset):
    pk = [4, 0xDF, 0, 0, 0xA5 if reset else 0, 0, 0] + [0] * 57
    return struct.unpack_from('<7I', txp(pk, 0xDF, b'CP'), 4)


args = sys.argv[1:]
if args:
    m = int(args[0])
    if not 0 <= m <= 3: raise SystemExit('mode 0..3')
    o = d2(m); time.sleep(0.3); o = d2()
    if o[15] != m:
        raise SystemExit('the keyboard reports %s, not %s%s' % (NAMES[o[15]] if o[15] < 4 else o[15], NAMES[m],
                         ' (16 kHz needs v106)' if m == 3 else ''))
o = d2()
print('scan speed: %s' % (NAMES[o[15]] if o[15] < 4 else o[15]))
cpu(True); time.sleep(3.0)
el, n, s, mx, sn, ss, sk = cpu(False)
if el and n:
    print('tick/s %.0f   pass/s %.0f   skipped/s %.0f   IRQ %.1f %%   avg %.1f us   max %d us' %
          (n * 1e6 / el, (n - sk) * 1e6 / el, sk * 1e6 / el, 100.0 * s / el, s / n, mx))
