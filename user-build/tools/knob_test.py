"""v41 knob: steps turned while the main loop is busy are queued in the scan interrupt and replayed to the stock
decoder 0x21f0 later, one per main-loop ms. usage: venv/bin/python -I tools/knob_test.py patch"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from regress import mk
from unicorn import UC_HOOK_CODE
d = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else 'patch')
e, syms, ev = mk(d)
acts = []
e.cpu.hook_add(UC_HOOK_CODE, lambda c, a, s, _: acts.append(+1), begin=0x2248, end=0x2248)
e.cpu.hook_add(UC_HOOK_CODE, lambda c, a, s, _: acts.append(-1), begin=0x22ae, end=0x22ae)
UI = 0x20006000
def pins(v): e.cpu.mem_write(0x40044000, struct.pack('<I', (v & 1) << 2 | (v >> 1 & 1) << 3))
def ticks(n):
    for _ in range(n): e.call(syms['fx_scantick'] & ~1, count=2_000_000)
def ms():
    return struct.unpack('<I', bytes(e.cpu.mem_read(UI + 4, 4)))[0]
def loop(n):
    for _ in range(n):
        e.cpu.mem_write(UI + 4, struct.pack('<I', ms() + 1)); e.call(syms['fx_menutask'] & ~1, count=30_000_000)
def turn(steps, d, hold=5, bounce=False):
    state = 3
    for _ in range(steps):
        seq = ([2, 0] if d > 0 else [1, 0]) if state == 3 else ([1, 3] if d > 0 else [2, 3])
        for v in seq:
            if bounce: pins(state); ticks(1); pins(v); ticks(1); pins(state); ticks(1)
            pins(v); ticks(hold)
        state = seq[-1]
    return state
ok = True
pins(3); ticks(10); loop(8); acts.clear()
st = turn(10, +1)                 # fast: 10 detents, ~2.5 ms per edge, main loop not running at all
loop(15)
print('order', acts)
print('10 steps right while busy ->', acts.count(1), 'right', acts.count(-1), 'left'); ok &= acts == [1] * 10
acts.clear(); turn(7, -1, bounce=True); loop(12)
print('7 steps left with contact bounce ->', acts.count(1), 'right', acts.count(-1), 'left'); ok &= acts == [-1] * 7
acts.clear(); pins(3); ticks(5); pins(2); ticks(1); pins(3); ticks(8); loop(4)
print('1-tick glitch ->', len(acts), 'steps'); ok &= acts == []
print('ALL PASS' if ok else 'SOME FAILED'); sys.exit(0 if ok else 1)
