"""04 DE C1: firmware v100 poll probe. Both key endpoints answer every host poll for ~1 s; prints ACKs/s per
endpoint and when EP2 (0x82) is ACKed after EP1 (0x81) within the same 125 us window."""
import os, time, struct
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb")); A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
w = A.Wired(A.wired_node())
def tx(op):
    for _ in range(400):
        w.set([4, 0xDE, 0, 0, op] + [0] * 59); r = bytes(w.get())
        if r[1] == 0xDE and r[8:10] == b'PP': return r[8:]
        time.sleep(0.02)
    raise SystemExit('no reply (firmware older than v100?)')
tx(0xC1); time.sleep(2.5)
o = tx(0xCA)
n1, n2, t1, t0, tend, g0, g1, g2, g3, r_ok, r_busy, r_other, bits = struct.unpack_from('<13I', o, 4)
gap = [g0, g1, g2, g3]
dt = (tend - t0) / 1e6 if tend else 0
print('running' if o[2] else 'done', '| window %.3f s' % dt)
if dt: print('EP 0x81: %d ACKs (%.0f /s)   EP 0x82: %d ACKs (%.0f /s)' % (n1, n1 / dt, n2, n2 / dt))
tot = sum(gap) or 1
for i, g in enumerate(gap): print('  0x82 ACK %3d-%3d us after 0x81: %6d  %s' % (i * 32, i * 32 + 31, g, '#' * int(40 * g / tot)))
print('EP 0x82 arm results: ok %d, busy %d, other %d | USB INSTS bits seen: 0x%08x' % (r_ok, r_busy, r_other, bits))
