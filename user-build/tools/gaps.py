"""Longest instruction stretches between key-scan hand-off points in one LED frame (emulator).
usage: venv/bin/python -I tools/gaps.py patch MODE [colour]"""
import sys, os, collections, bisect, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unicorn import UC_HOOK_CODE
d = os.path.abspath(sys.argv[1]); mode = int(sys.argv[2]); col = int(sys.argv[3]) if len(sys.argv) > 3 else 1
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'patch', 'verify_all.py')).read()
head = src.split("ok = True; rows = []")[0].replace("os.path.dirname(os.path.abspath(__file__))", repr(d))
g = {}; exec(head, g)
syms = sorted((int(l.split()[0], 16) & ~1, l.split()[2]) for l in subprocess.run(['arm-none-eabi-nm', d + '/fx.elf'], capture_output=True, text=True).stdout.splitlines() if len(l.split()) == 3 and l.split()[1] in 'tTW')
addrs = [a for a, _ in syms]
def name(a):
    if a >= 0x1a000 and a < 0x3f000:
        i = bisect.bisect_right(addrs, a) - 1; return '%s+%#x' % (syms[i][1], a - syms[i][0])
    return 'stock:%#x' % a
e = g['setup'](g['img'], mode); e.b(g['SET'] + 0, col)
for f in range(30): e.b(g['SET'] + 3, 1); e.call(0xdb8e, count=60_000_000)
S = dict((n, a) for a, n in syms)
points = {S[n] for n in ('fx_scan_now', 'scan_only', 'fx_scan', 'fx_div_poll_c', 'fx_ledloop_c', 'fx_i2c_delay_c', 'fx_draw') if n in S}
cnt = [0]; last = [0]; gaps = []; cur = collections.Counter(); big = []
def h(c, a, sz, _):
    cnt[0] += 1; cur[a & ~0x3f] += 1
    if a in points:
        n = cnt[0] - last[0]; gaps.append((n, 0, a)); last[0] = cnt[0]
        if n > 4000: big.append((n, cur.most_common(6)))
        cur.clear()
last_pc = [0]
# a hand-off only helps when a pass is waiting: make one always wait
e.cpu.hook_add(UC_HOOK_CODE, h)
for f in range(5):
    e.b(0x20000042, 1); e.b(g['SET'] + 3, 1); e.call(0xdb8e, count=60_000_000)
gaps.append((cnt[0] - last[0], last_pc[0], 0))
print('instructions per frame %d, hand-off checks %d' % (cnt[0] // 5, len(gaps) // 5))
seen = set()
for n, top in sorted(big, key=lambda x: -x[0]):
    k = tuple(a for a, _ in top)
    if k in seen: continue
    seen.add(k); print('%6d instr:' % n, ', '.join('%s %d' % (name(a), c) for a, c in top))
