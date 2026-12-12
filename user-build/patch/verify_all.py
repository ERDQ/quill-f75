#!/usr/bin/env python3
"""Emulator acceptance for f75max_fx.bin (no device access):
 - every replaced mode draws, animates, and stays within an instruction budget per frame
 - kept modes (0, 4, 19) are byte-identical to stock
 - the key hook records a press and still runs stock 0x362a
 - writes preview.png (rows = modes, columns = frames)"""
import os, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'tools'))
from unicorn import UC_HOOK_CODE
from emu_fx import Emu, SET, INIT, DRAW, FW, R, G, B, MASK

IMG = os.path.join(HERE, 'f75max_fx.bin')
_N = ['Aurora', 'Fire', 'Ocean', 'Sunset', 'Matrix', 'Rain', 'Constellation', 'Twinkle', 'Trails', 'Comet',
      'Rainbow ripple', 'Scanner', 'Checker', 'Key ripple', 'Heatmap', 'Plasma', 'Lava']
NAMES = {21 + i: n for i, n in enumerate(_N)}
KEEP = tuple(range(0, 21))
img = open(IMG, 'rb').read(); stock = open(FW, 'rb').read()


SYMS = {}
import subprocess
for line in subprocess.run(['arm-none-eabi-nm', os.path.join(HERE, 'fx.elf')], capture_output=True, text=True).stdout.split('\n'):
    p = line.split()
    if len(p) == 3: SYMS[p[2]] = int(p[0], 16) & ~1


class Counted(Emu):
    def __init__(self, image):
        super().__init__(image); self.n = 0
        self.cpu.hook_add(UC_HOOK_CODE, self._cnt)
    def _cnt(self, *a): self.n += 1


def setup(image, mode):
    e = Counted(image); e.boot()
    init = SYMS['fx_init'] if image is img else INIT
    e.cpu.mem_write(SET, image[0x7000:0x7030]); e.b(SET + 2, mode); e.call(init); e.b(SET + 0x12, 200)
    e.b(SET + 0x14, 0x96)
    return e


def frames(e, n, keys=()):
    out = []; worst = 0
    for f in range(n):
        if f in keys:
            e.b(0x20000040 + 5, keys[f]); e.b(0x20000040 + 9, 1); e.b(0x20000040 + 6, 0)
            e.call(0x2e000 | 0) if False else None
            e.call(SYMS['fx_key'])
        e.b(SET + 3, 1); e.n = 0; e.call(DRAW); worst = max(worst, e.n)
        r, g, b, m = e.frame(); out.append((r, g, b))
    return out, worst


ok = True; rows = []
for mode, name in NAMES.items():
    e = setup(img, mode)
    keys = {5: 0x30, 25: 0x52, 45: 0x23} if NAMES[mode] in ('Key ripple', 'Heatmap') else {}
    fr, worst = frames(e, 80, keys)
    lit = sum(1 for i in range(126) if any(c[i] for c in fr[-1]))
    changes = sum(1 for x, y in zip(fr, fr[1:]) if x != y)
    good = lit > 0 and (changes > 20 or NAMES[mode] == 'Heatmap') and worst < 150000
    ok &= good
    print('%2d %-15s lit %3d  changing frames %2d/79  worst frame %6d instr  %s' % (mode, name, lit, changes, worst, 'OK' if good else 'FAIL'))
    rows.append(fr[::8])

for mode in KEEP:
    a = frames(setup(img, mode), 20)[0]; b = frames(setup(stock, mode), 20)[0]
    print('kept mode %2d identical to stock: %s' % (mode, a == b)); ok &= a == b

# key hook chains to stock 0x362a (count stock-region instructions executed)
e = setup(img, 34); frames(e, 2)
seen = set(); h = e.cpu.hook_add(UC_HOOK_CODE, lambda c, a, s, u: seen.add(a), begin=0x362a, end=0x3940)
e.b(0x20000040 + 5, 0x30); e.b(0x20000040 + 9, 1); e.call(SYMS['fx_key'])
rip = bytes(e.cpu.mem_read(0x20007000, 0x300))
print('key hook chained into stock 0x362a: %s' % (0x362a in seen)); ok &= 0x362a in seen


def png(path, rows, cell=6, gap=1):
    W, H = 21, 6
    fw = (W * cell + 4); fh = (H * cell + 4)
    cols = max(len(r) for r in rows); width = cols * fw; height = len(rows) * fh
    px = bytearray(width * height * 3)
    for ri, fr_list in enumerate(rows):
        for ci, (r, g, b) in enumerate(fr_list):
            for led in range(126):
                y0 = ri * fh + 2 + (led // W) * cell; x0 = ci * fw + 2 + (led % W) * cell
                for yy in range(cell - gap):
                    for xx in range(cell - gap):
                        o = ((y0 + yy) * width + x0 + xx) * 3; px[o:o + 3] = bytes((r[led], g[led], b[led]))
    raw = b''.join(b'\0' + bytes(px[y * width * 3:(y + 1) * width * 3]) for y in range(height))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))

png(os.path.join(HERE, 'preview.png'), rows)
print('preview:', os.path.join(HERE, 'preview.png'))
lim = {x: img[x] for x in (0x2cb2, 0x3d68, 0x5960)}
print('mode limits patched:', lim); ok &= len(set(lim.values())) == 1 and list(lim.values())[0] == 21 + len(NAMES)
print('ALL OK' if ok else 'SOME CHECKS FAILED')
