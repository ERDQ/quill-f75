"""04 DE C3: v105f three-endpoint poll probe. EP1 (0x81, 8 B), EP4 (0x84, 64 B) and EP6 (0x86, 8 B) answer every
host poll for ~1 s; prints ACKs/s per endpoint and, in 8 us bins, when 0x84 and 0x86 are ACKed after 0x81.

Needs: v105f on the keyboard, f75_poll loaded with eps=0x81,0x84,0x86 exp=0, aulad stopped, scan mode 4K or 8K
(not 16K). The question: does 0x86 come ~60 us after 0x81 (after the 64 B packet on 0x84: two keyboards could
then give two reports per 125 us), or right after 0x81 (no spacing)?"""
import os, time, struct
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb")); A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
w = A.Wired(A.wired_node())


def tx(op, page=0):
    for _ in range(400):
        w.set([4, 0xDE, 0, 0, op, page] + [0] * 58); r = bytes(w.get())
        if r[1] == 0xDE and r[8:10] == b'P3' and r[11] == page: return r[8:]
        time.sleep(0.02)
    raise SystemExit('no reply (is v105f on the keyboard?)')


tx(0xC3); t_start = time.time()
while True:                                       # the probe stops itself after 24000 ACKs; wait up to 12 s
    time.sleep(0.5)
    o = tx(0xCB, 0)
    if not o[2] or time.time() - t_start > 12: break
n1, n4, n6, t0, tend, bits, busy, size = struct.unpack_from('<8I', o, 4)
dt = (tend - t0) / 1e6 if tend else time.time() - t_start
print('done' if not o[2] else 'still running after 12 s (rates are rough)',
      '| window %.3f s | arm busy %d | USB INSTS bits 0x%08x' % (dt, busy, bits))
print('EP 0x81: %d ACKs (%.0f /s)   0x84: %d (%.0f /s)   0x86: %d (%.0f /s)' % (n1, n1 / dt, n4, n4 / dt, n6, n6 / dt))
names = ['0x84 ACK after 0x81', '0x86 ACK after 0x81', '0x86 ACK after 0x84']
H = []
for p in (1, 2, 3):
    h = struct.unpack_from('<16H', tx(0xCB, p), 4); H.append(h)
    tot = sum(h) or 1
    print('\n%s (us):' % names[p - 1])
    for i, g in enumerate(h):
        if g: print('  %3d-%3d: %6d  %s' % (i * 8, i * 8 + 7, g, '#' * int(40 * g / tot)))
h6 = H[1]; tot = sum(h6) or 1
late = sum(h6[6:]) / tot; early = sum(h6[:4]) / tot
print()
if late > 0.8: print('0x86 comes %.0f %% of the time 48+ us after 0x81: the 64 B packet spaces it out.' % (100 * late))
elif early > 0.8: print('0x86 comes %.0f %% of the time within 32 us of 0x81: no spacing in this order.' % (100 * early))
else: print('mixed: %.0f %% within 32 us, %.0f %% after 48 us' % (100 * early, 100 * late))
