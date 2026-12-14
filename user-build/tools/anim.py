#!/usr/bin/env python3
"""v108: page slides on the screen (04 DE E5). Settings are saved in flash (byte 0x906c), the rest is RAM only.
v108c: a sideways slide composes each strip of the new page once, keeps it packed in RAM and unpacks it each frame.
usage:  python3 tools/anim.py              read the state and counters
        python3 tools/anim.py on | off     slides on / off (also: Settings > Geçiş efekti: Yana / Dikey / Kapalı);
                                           "on" also lifts the stop that a reset during a slide sets (v108b)
        python3 tools/anim.py side | updown  slide sideways (default) or up / down (the panel's own scroll)
        python3 tools/anim.py flip         up / down only: swap the scroll direction (if pages come in from the wrong side
                                           or look torn)
        python3 tools/anim.py speed N      0 normal (260 ms), 1 fast (170 ms), 2 slow (420 ms), 3 very slow (1.6 s)
        python3 tools/anim.py demo up|down slide the current page in again, slowly (1.6 s), to look at it
        python3 tools/anim.py 8bit on|off  send pixels byte by byte (default since v108b) / try 16 bits at a time
        python3 tools/anim.py reset        zero the counters"""
import os, struct, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
node = A.wired_node()
if not node:
    raise SystemExit('no wired F75 found (aula-rgb wired_node() = None): run  python3 tools/f75diag.py  and send its output')
w = A.Wired(node)


def tx(ctl=0, arg=0):
    for _ in range(400):
        w.set([4, 0xDE, 0, 0, 0xE5, ctl, arg] + [0] * 57); r = bytes(w.get())
        if r[1] == 0xDE and r[8:10] == b'AN': return r[8:]
        time.sleep(0.02)
    raise SystemExit('no reply (firmware without v108 anim?)')


def cfg(o): return o[3] & 1, (o[3] >> 1) & 1, (o[3] >> 2) & 3, (o[3] >> 4) & 1


args = sys.argv[1:]
o = tx()
on, flip, speed, vert = cfg(o)
if args:
    a = args[0]
    if a in ('on', 'off', 'flip', 'speed', 'side', 'updown'):
        if a == 'on': on = 1
        elif a == 'off': on = 0
        elif a == 'flip': flip ^= 1
        elif a == 'side': on, vert = 1, 0
        elif a == 'updown': on, vert = 1, 1
        else:
            if len(args) != 2 or args[1] not in '0123' or len(args[1]) != 1: raise SystemExit(__doc__)
            speed = int(args[1])
        tx(1, (0 if on else 1) | flip << 1 | speed << 2 | vert << 4)
        time.sleep(0.3)                              # saved by the main loop
    elif a == 'demo' and len(args) == 2 and args[1] in ('up', 'down'):
        tx(2, 1 if args[1] == 'up' else 2)
    elif a == '8bit' and len(args) == 2 and args[1] in ('on', 'off'):
        tx(3, 1 if args[1] == 'on' else 0)
    elif a == 'reset':
        tx(4)
    else:
        raise SystemExit(__doc__)
    o = tx()
on, flip, speed, vert = cfg(o)
n_anim, n_abort, frames, slices, max_slice, work, dur, fail16, lag, t16, page, flush = struct.unpack_from('<12I', o, 8)
ver = o[2]
if ver >= 3:                                         # v108b: reset record, slow slides, sub step
    at, mid = page, flush
    n_slow, sub_at = (lag >> 16) & 0xff, lag >> 24; lag &= 0xffff
    page, flush = (mid >> 16) * 100, None
cache = None
slowtx = 0
if ver >= 4:
    slowtx = o[4] >> 4; o = o[:4] + bytes([o[4] & 15]) + o[5:]                                         # v108c: strip pack (last slide)
    cache = ((fail16 >> 8) & 0xff) * 32, (fail16 >> 16) & 0xff, fail16 >> 24
    fail16 &= 0xff
print('slides: %s | %s | scroll direction %s | speed %d (%s) | saved in flash: %s'
      % ('on' if on else 'off', 'up / down' if vert else 'sideways', 'flipped' if flip else 'normal', speed, ('260 ms', '170 ms', '420 ms', '1.6 s')[speed],
         'yes' if o[3] & 0x80 else 'no (defaults)'))
print('16-bit pixels: %s%s' % ({0: 'not tested yet', 1: 'ok', 2: 'self-test failed, byte path used'}.get(o[4], o[4]),
                               ' (turned off: 8bit on)' if o[5] else ''))
if o[4] == 2: print('  self-test read back %04x %04x (want a55a 0ff0)' % (t16 & 0xffff, t16 >> 16))
print('slides %d, cut short %d, frames %d, last: %d ms long, %d ms of drawing, longest step %.1f ms, held back %d lines'
      % (n_anim, n_abort, frames, dur // 1000, work // 1000, max_slice / 1000, lag))
if flush is None:
    print('last plain page draw: %.1f ms' % (page / 1000))
    print('sideways slides given up (a frame took over 60 ms): %d' % n_slow)
    if slowtx: print('fast pixel output switched off (an SPI echo byte never came): slides use the checked path')
    if cache:
        print('last sideways slide: %d strips sent from the packed page, %d composed again; pack up to %.1f KB of 4.8'
              % (cache[2], cache[1], cache[0] / 1024))
    if mid & 0xff:
        print('RESETS DURING A SLIDE: %d (last: stage %#x, step %d, sideways %d, 16-bit %d, slide running %d)%s'
              % (mid & 0xff, at & 0xff, sub_at, (at >> 8) & 0xff, (at >> 16) & 0xff, at >> 24,
                 ' -> slides stopped until: anim.py on' if (mid >> 8) & 1 else ''))
else:
    print('last plain page draw: %.1f ms (%.1f ms sending)' % (page / 1000, flush / 1000))
