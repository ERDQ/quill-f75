#!/usr/bin/env python3
"""v104: latency switches (04 DE D5). RAM only: every replug / reset turns them all off again.
usage:  python3 tools/lat.py            read the switches and counters
        python3 tools/lat.py ack prio   turn on exactly these (others off); names: ack prio prio2 save, or: all, off
        python3 tools/lat.py reset      zero the counters
  ack    3: a report that found the endpoint busy goes out the moment the host takes the previous one
  prio   4: key scan interrupt above USB
  prio2  4: and every other interrupt + SysTick below USB (with prio)
  save   5: lighting save (brightness, speed, mode...) waits until 300 ms without a key (2 s at most)
  lean   7 (v105): the 12 kHz / fast-tick scan interrupt runs from RAM (~half the time): needed for 16 kHz"""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
BITS = {'ack': 1, 'prio': 2, 'save': 4, 'prio2': 8 | 2, 'lean': 16}
node = A.wired_node()
if not node:
    raise SystemExit('no wired F75 found (aula-rgb wired_node() = None): run  python3 tools/f75diag.py  and send its output')
w = A.Wired(node)


def tx(ctl):
    for _ in range(400):
        w.set([4, 0xDE, 0, 0, 0xD5, ctl] + [0] * 58); r = bytes(w.get())
        if r[1] == 0xDE and r[8:10] == b'LT': return r[8:]
        time.sleep(0.02)
    raise SystemExit('no reply (firmware without v104 lat?)')


args = sys.argv[1:]
ctl = 0
if args == ['reset']: ctl = 0x40
elif args:
    on = 0
    for a in args:
        if a == 'all': on |= 31
        elif a == 'off': pass
        elif a in BITS: on |= BITS[a]
        else: raise SystemExit(__doc__)
    ctl = 0x80 | on
o = tx(ctl)
if ctl: o = tx(0)                     # read back what the keyboard now holds
on = o[2]
names = [n for n, b in (('ack', 1), ('prio', 2), ('prio2', 8), ('save', 4), ('lean', 16)) if on & b]
print('on:', ' '.join(names) or 'none', '| fastusb', o[5], '| save waiting', o[4])
ack1, ack2, skip, held, wrote, merged, patched, i0, i2, i4, shpr3 = struct.unpack_from('<11I', o, 8)
print('ACK resends: EP1 %d  EP2 %d  (skipped, main loop busy: %d)' % (ack1, ack2, skip))
print('lighting saves held %d, written later %d, merged %d, patched %d' % (held, wrote, merged, patched))
print('priorities: USB %#04x  scan %#04x  UART %#04x  other %#04x  SysTick %#04x'
      % ((i0 >> 8) & 0xff, i4 >> 24, i2 & 0xff, i0 & 0xff, shpr3 >> 24))
if o[6] >= 2:
    res = {0: 'not tried', 1: 'ok', 2: 'code too big', 3: 'build has a call in it', 4: 'RAM copy differs', 5: 'SysTick not 2 kHz'}
    print('lean: %s (copy: %s) | lean ticks ran: %s | handed back to the old path: %s'
          % ('armed' if o[52] else 'off', res.get(o[53], o[53]), 'yes' if o[54] else 'no', 'yes' if o[55] else 'no'))
    print('LPCTRL writes by the lean tick since armed: %d%s (v106c; 0 = flash setting never changed)' % (o[7], '+' if o[7] == 255 else ''))
elif on & 16 or 'lean' in args:
    print('lean: this firmware has no v105 lean (flash v105 first)')
