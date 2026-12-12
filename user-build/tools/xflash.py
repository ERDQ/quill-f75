#!/usr/bin/env python3
"""Read-only access to the patched F75 Max over the cable (needs firmware with fx_usbcmd: 04 E7 / 04 E8).

  xflash.py ext  START LENGTH OUT.bin     read the display SPI flash
  xflash.py mem  START LENGTH OUT.bin     read MCU flash / RAM
  xflash.py blits OUTDIR                  read every image the stock UI blits and save PNGs
Nothing is written to the keyboard.
"""
import os, struct, sys, time, zlib
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from aula import Aula

CHUNK = 48


class Reader:
    def __init__(self):
        self.k = Aula(); self.k.DELAY = 0.0005

    def read48(self, cmd, addr):
        for attempt in range(200):
            pkt = [0x04, cmd, 0, 0] + list(struct.pack('<I', addr)) + [0] * 56
            try:
                self.k.set(pkt)
                r = self.k.get()
            except OSError:                                         # USB hiccup: reopen and retry
                time.sleep(0.5)
                try: self.k = Aula(); self.k.DELAY = 0.0005
                except Exception: time.sleep(2)
                continue
            if r is None: time.sleep(0.01); continue
            if r[1] != cmd or r[3] != 1:                            # stock state machine skipped it: resend
                time.sleep(0.003); continue
            if r[4] == 0xEE: time.sleep(0.005); continue          # display DMA busy
            if r[4] == 0xEA: raise RuntimeError('address refused %#x' % addr)
            if r[4] != 0: raise RuntimeError('status %#x' % r[4])
            return r[8:8 + CHUNK]
        raise RuntimeError('display stayed busy at %#x' % addr)

    def read(self, cmd, start, length, progress=True):
        out = bytearray(); a = start; t0 = time.time()
        while a < start + length:
            out += self.read48(cmd, a); a += CHUNK
            if progress and len(out) % (CHUNK * 1000) == 0:
                print('  %#x  %d KB  %.0f KB/s' % (a, len(out) // 1024, len(out) / 1024 / (time.time() - t0)), flush=True)
        return bytes(out[:length])


def png(path, w, h, rgb565, big_endian=True):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            o = (y * w + x) * 2
            v = (rgb565[o] << 8 | rgb565[o + 1]) if big_endian else (rgb565[o + 1] << 8 | rgb565[o])
            raw += bytes((((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def main():
    mode = sys.argv[1]
    r = Reader()
    if mode in ('ext', 'mem'):
        start, length, out = int(sys.argv[2], 0), int(sys.argv[3], 0), sys.argv[4]
        cmd = 0xE7 if mode == 'ext' else 0xE8
        done = os.path.getsize(out) if os.path.exists(out) else 0       # resume a partial dump
        done -= done % 0xC000
        with open(out, 'r+b' if done else 'wb') as f:
            f.seek(done); f.truncate()
            for a in range(start + done, start + length, 0xC000):
                n = min(0xC000, start + length - a)
                f.write(r.read(cmd, a, n, progress=False)); f.flush()
                if length > 0x40000: print('  %#x / %#x' % (a + n - start, length), flush=True)
        print('wrote', out, os.path.getsize(out))
    elif mode == 'blits':
        outdir = sys.argv[2]; os.makedirs(outdir, exist_ok=True)
        import subprocess
        here = os.path.dirname(os.path.abspath(__file__))
        fw = os.path.join(os.path.dirname(here), 'firmware', 'f75max_stock_v110_reverted.bin')
        lines = subprocess.run([sys.executable, os.path.join(here, 'blitscan.py'), fw], capture_output=True, text=True).stdout
        seen = set()
        for l in lines.splitlines():
            f = dict(p.split('=') for p in l.split()[1:] if '=' in p)
            if not f or not f.get('addr', '?').startswith('0x') or '?' in (f['w'] + f['h']): continue
            addr, w, h = int(f['addr'], 16), int(f['w']), int(f['h'])
            if addr in seen: continue
            seen.add(addr)
            data = r.read(0xE7, addr, w * h * 2, progress=False)
            open(os.path.join(outdir, '%06x_%dx%d.raw' % (addr, w, h)), 'wb').write(data)
            png(os.path.join(outdir, '%06x_%dx%d.png' % (addr, w, h)), w, h, data)
            print('  %#08x %dx%d' % (addr, w, h), flush=True)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
