#!/usr/bin/env python3
"""16K trial on the firmware you already have (v102 or later, no flashing): the 12 kHz mode's fast tick
(04 DE B8, LEDs off, RAM scan with settle 2 like the menu's 12 kHz) at shorter waits, 3 s each, then
back to the stock 4 kHz scan. For every wait it prints what the keyboard measured itself (04 DF):
  tick/s   LED-row IRQs per second (the timer rate)
  pass/s   ticks that really read the matrix (the rest were skipped: main loop still busy with the last pass)
  IRQ %    CPU share of that IRQ, avg / max IRQ time in us
Nothing is saved: a replug also brings back 4 kHz. If the keyboard stops answering at some wait, replug it.
usage: python3 tools/hz16.py [--flash] [--settle N] [wait_us ...]     (default: 77 70 66 62 58 = ~12 to 17 kHz)
  --flash     scan from flash with the flash accelerator on (04 DE A9 byte 6 = 4, v95) instead of from RAM with it
              off: everything in the IRQ and the main loop runs faster. Default settle 4 here (else 2).
  --settle N  column settle loop count
  --lean      v105b: run the fast tick from RAM (04 DE D5 bit 4, switch 7) for this test; switched back after.
              Starts slow (250 us = ~4 kHz) and steps down: 250 160 121 100 90 83 77 70 66 62 58.
              Default settle 8 here (v106b: as the 16 kHz menu speed; at 2 a key can also show its neighbour).
If the keyboard drops off at some wait: replug it, then run  python3 tools/fltread.py  first and send both outputs.
It stops before a shorter wait once the IRQ took more than 90 % of the CPU (at 62 us that starved USB and the
keyboard dropped off; a replug brings it back at 4 kHz)."""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node:
    raise SystemExit('no wired F75 found (aula-rgb wired_node() = None): run  python3 tools/f75diag.py  and send its output')
w = A.Wired(node)


def tx(cmd, b4=0, b5=0, b6=0, tag=None, tries=3):
    pk = [4, cmd, 0, 0, b4, b5, b6] + [0] * 57
    for _ in range(tries):
        w.set(pk)
        end = time.monotonic() + 0.6
        while time.monotonic() < end:
            r = bytes(w.get())
            if r[1] == cmd and (tag is None or r[8:10] == tag): return r[8:]
            time.sleep(0.005)
    raise SystemExit('no reply to 04 %02X (keyboard busy or older firmware): replug it, it boots at 4 kHz' % cmd)


def cpu(reset):
    o = tx(0xDF, 0xA5 if reset else 0, tag=b'CP')
    return struct.unpack_from('<7I', o, 4)        # elapsed us, isr n, isr sum, isr max, scan n, scan sum, skips


args = sys.argv[1:]
flash = '--flash' in args
if flash: args.remove('--flash')
lean = '--lean' in args
if lean: args.remove('--lean')
settle = 4 if flash else 8 if lean else 2           # v106b: lean at settle 8 like the 16 kHz menu speed
if '--settle' in args:
    i = args.index('--settle'); settle = int(args[i + 1]); del args[i:i + 2]
waits = [int(a) for a in args] or ([250, 160, 121, 100, 90, 83, 77, 70, 66, 62, 58] if lean else [77, 70, 66, 62, 58])
if any(not 20 <= x <= 255 for x in waits): raise SystemExit('waits must be 20..255 us')
lean_was = None
if lean:
    o = tx(0xDE, 0xD5, 0, tag=b'LT')
    if o[6] < 3: raise SystemExit('--lean needs v105b firmware (this one reports lat version %d)' % o[6])
    lean_was = o[2]
    o = tx(0xDE, 0xD5, 0x80 | lean_was | 0x10, tag=b'LT'); o = tx(0xDE, 0xD5, 0, tag=b'LT')
    if not o[52]: raise SystemExit('lean did not arm (copy result %d): run tools/lat.py lean for details' % o[53])
    print('lean on (RAM fast tick)')
tx(0xDE, 0xA9, settle, 4 if flash else 0, tag=b'RS')   # scan live: RAM (as the menu's 12 kHz) or flash + accelerator
print('scan from %s, settle %d' % ('flash, accelerator on' if flash else 'RAM, accelerator off', settle))
print(' wait   tick/s   pass/s  skipped   IRQ %  avg us  max us' + ('  lean' if lean else ''))
wt = None
try:
    for wt in waits:
        tx(0xDE, 0xB8, wt, 0, tag=b'RS')           # fast tick: wait wt us, LEDs off
        time.sleep(0.3); cpu(True); time.sleep(3.0)
        el, n, s, mx, sn, ss, sk = cpu(False)
        if not el: continue
        load = 100.0 * s / el
        ls = ''
        if lean:
            o = tx(0xDE, 0xD5, 0, tag=b'LT')
            ls = '  %s' % ('yes' if o[54] and o[52] else 'NO (old path)')
        print('%4d  %7.0f  %7.0f  %7.0f  %5.1f  %6.1f  %6d%s' % (wt, n * 1e6 / el, (n - sk) * 1e6 / el, sk * 1e6 / el,
              load, s / n if n else 0, mx, ls))
        if load > 90:
            print('IRQ over 90 %: stopping here, shorter waits would starve USB')
            break
except OSError as e:
    print('keyboard dropped off at wait %s us (%s)' % (wt, e))
    print('replug it, then run  python3 tools/fltread.py  first and send both outputs')
    sys.exit(1)
finally:
    try:
        tx(0xDE, 0xA0, tag=b'RS')                  # fast tick and RAM scan off: stock 4 kHz
        print('back to 4 kHz')
        if lean_was is not None:
            tx(0xDE, 0xD5, 0x80 | lean_was, tag=b'LT'); print('lean switch back as it was')
    except (SystemExit, OSError) as e:
        print(e)
