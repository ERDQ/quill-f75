"""Where does the main loop sit while a finished key scan waits > 1 ms? (04 EF, firmware v35+)
usage: python3 -I tools/peaks.py SECONDS ELF [THRESHOLD_US, v42+]"""
import sys, time, struct, subprocess, collections, bisect, importlib.util, importlib.machinery
ld = importlib.machinery.SourceFileLoader('ar', '/home/erdem/.local/bin/aula-rgb')
spec = importlib.util.spec_from_loader('ar', ld); ar = importlib.util.module_from_spec(spec); ld.exec_module(ar)
w = ar.Wired(ar.wired_node())
THR = int(sys.argv[3]) // 10 if len(sys.argv) > 3 else 0
syms = sorted((int(l.split()[0], 16) & ~1, l.split()[2]) for l in subprocess.run(['arm-none-eabi-nm', sys.argv[2]], capture_output=True, text=True).stdout.splitlines() if len(l.split()) == 3 and l.split()[1] in 'tTW')
addrs = [a for a, _ in syms]
def name(a):
    a &= ~1
    if a >= 0x1a000:
        i = bisect.bisect_right(addrs, a) - 1; return '%s+%#x' % (syms[i][1], a - syms[i][0])
    return 'stock:%#x' % a
def read():
    for _ in range(40):
        try:
            w.set([0x04, 0xEF, 0, 0, 0, THR] + [0] * 58); r = w.get()
        except OSError:
            time.sleep(0.05); continue
        if r[1] == 0xEF and r[3] == 1 and r[8:10] == b'PK':
            o = bytes(r[8:]); n = struct.unpack('<I', o[4:8])[0]
            return n, [struct.unpack('<II', o[8 + i * 8:16 + i * 8]) for i in range(5)]
    return None
pcs = collections.Counter(); lrs = collections.Counter(); last = None; got = 0; t_end = time.time() + float(sys.argv[1])
while time.time() < t_end:
    r = read()
    if r:
        n, s = r
        new = 5 if last is None else min(5, (n - last) & 0xffffffff)
        for pc, lr in s[:new]: pcs[pc & ~0xf] += 1; lrs[name(lr)] += 1; got += 1
        last = n
    time.sleep(0.02)
print('samples seen', got)
for a, c in pcs.most_common(20): print('  PC %4d %s' % (c, name(a)))
for a, c in lrs.most_common(12): print('  LR %4d %s' % (c, a))
