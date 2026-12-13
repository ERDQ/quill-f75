#!/usr/bin/env python3
"""Connection setting and the slide switch pins, read-only (04 D2 with nothing to change).
  python3 tools/conn.py            what the keyboard uses: saved choice, connection now, switch pins
  python3 tools/conn.py watch 60   reads the switch pins ~100 times a second for 60 s and counts every time they are
                                   not 'cable' (a broken or loose lever can flick them; with the choice on 'Switch'
                                   that drops USB for a moment, and the keyboard comes back on its own)"""
import os, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node: raise SystemExit('no wired F75 found')
w = A.Wired(node)
CHOICE = ['Switch (the slide switch decides)', 'Cable', 'Bluetooth', '2.4G']
NOW = {0: 'cable', 1: 'Bluetooth', 2: '2.4G'}
PINS = {0: 'cable', 1: '2.4G', 2: 'Bluetooth', 3: 'both (?)'}


def d2():
    pk = [4, 0xD2, 0, 0, 0, 0, 0] + [0] * 57
    for _ in range(3):
        w.set(pk)
        end = time.monotonic() + 0.6
        while time.monotonic() < end:
            r = bytes(w.get())
            if r[1] == 0xD2 and r[8:10] == b'ST': return r[8:]
            time.sleep(0.005)
    raise SystemExit('no reply to 04 D2')


args = sys.argv[1:]
try:
    o = d2()
    print('saved choice : %s' % (CHOICE[o[12]] if o[12] < 4 else o[12]))
    print('connection   : %s' % NOW.get(o[13], o[13]))
    print('switch pins  : %s' % PINS.get(o[14] & 3, o[14]))
    if args[:1] == ['watch']:
        secs = int(args[1]) if len(args) > 1 else 60
        n = bad = 0; seen = {}
        end = time.monotonic() + secs
        while time.monotonic() < end:
            p = d2()[14] & 3; n += 1
            if p: bad += 1; seen[p] = seen.get(p, 0) + 1; print('  %.2f s: switch pins read %s' % (secs - (end - time.monotonic()), PINS[p]))
            time.sleep(0.01)
        print('%d reads in %d s, %d not cable %s' % (n, secs, bad, seen or ''))
except OSError as e:
    raise SystemExit('keyboard dropped off (%s)' % e)
