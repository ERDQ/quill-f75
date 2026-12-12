#!/usr/bin/env python3
"""Emulator check of a patched image vs stock: target mode shows the custom effect,
every other mode is byte-identical to stock over N frames. No device access."""
import sys, os, struct
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
from emu_fx import Emu, SET, INIT, DRAW, FW
PR = 0x200017ca

def run(img, mode, frames=30):
    e = Emu(img); e.boot()
    e.cpu.mem_write(SET, img[0x7000:0x7030]); e.b(SET + 2, mode); e.call(INIT); e.b(SET + 0x12, 200)
    out = []
    for _ in range(frames):
        e.b(SET + 3, 1); e.call(DRAW)
        out.append(e.frame() + (bytes(e.cpu.mem_read(PR, 252)),))
    return out

img = open(sys.argv[1], 'rb').read(); target = int(sys.argv[2]); stock = open(FW, 'rb').read()
fr = run(img, target)
r, g, b, m, pwm = fr[-1]
print('target mode %d: Esc..F5 RGB %s' % (target, [(r[i], g[i], b[i]) for i in range(1, 7)]))
print('  frames differ from each other:', sum(1 for x, y in zip(fr, fr[1:]) if x != y), '/', len(fr) - 1,
      '| PWM nonzero LEDs:', sum(1 for i in range(126) if struct.unpack_from('<H', pwm, 2 * i)[0]))
bad = [md for md in range(21) if md != target and run(img, md, 12) != run(stock, md, 12)]
print('other modes identical to stock:', 'YES' if not bad else 'NO -> %s' % bad)
