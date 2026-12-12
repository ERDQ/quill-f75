#!/usr/bin/env python3
"""For each user mode, collect the internal effect ids (settings+1) the stock init can select,
trying flash defaults and variations of every settings byte 0x04..0x13. No device access."""
import sys, os, json
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
from emu_fx import Emu, SET, INIT, FW
stock = open(FW, 'rb').read()
e = Emu(stock); e.boot()
e.cpu.mem_write(SET, stock[0x7000:0x7030])
ram0 = bytes(e.cpu.mem_read(0x20000000, 0x10000))
out = {}
for mode in range(20):
    ids = set()
    variants = [None] + [(o, v) for o in range(4, 0x14) if o not in (2, 3) for v in (0, 1, 2, 3, 4, 7, 8, 0xff)]
    for var in variants:
        e.cpu.mem_write(0x20000000, ram0)
        if var: e.b(SET + var[0], var[1])
        e.b(SET + 2, mode)
        try:
            e.call(INIT, count=500000); ids.add(e.b(SET + 1))
        except Exception:
            pass
    out[mode] = sorted(ids)
    print(mode, out[mode])
json.dump(out, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mode_ids.json'), 'w'))
