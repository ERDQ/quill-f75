"""v107 bulk probe: can the host ask the keyboard more often than every 125 us over a bulk endpoint?

No kernel module. The keyboard serves a fifth interface (vendor class, bulk IN 0x85) only for 30 s after 04 DE C5,
so a normal plug-in always gets the stock 4-interface keyboard. Steps: C5, USB reset (keyboard enumerates with 5
interfaces), usbq5 keeps 32 bulk requests queued on 0x85 while the firmware counts EP5 packets (C7), then C6 and a
second reset bring the stock configuration back. If anything goes wrong: wait 30 s, unplug and replug.

Usage: pollbulk.py [delay_us ...]  e.g. 0 20 40 60. Run as your user (not with sudo); it asks for sudo once for the usbfs part. aulad stopped, f75_poll unloaded."""
import os, glob, gc, fcntl, signal, struct, subprocess, sys, time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader

HERE = os.path.dirname(os.path.abspath(__file__))
Q5 = os.path.join(HERE, 'usbq5')
ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb")); A = module_from_spec(spec_from_loader("aula_rgb", ld)); ld.exec_module(A)
w = None
T0 = time.time()
_flock = fcntl.flock


def flock_timeout(f, op):
    """aula-rgb takes an exclusive lock per Wired object; never wait on it for ever."""
    if op & fcntl.LOCK_UN or op & fcntl.LOCK_NB: return _flock(f, op)
    for _ in range(50):
        try: return _flock(f, op | fcntl.LOCK_NB)
        except BlockingIOError:
            gc.collect(); time.sleep(0.1)
    fd = f if isinstance(f, int) else f.fileno()
    try: path = os.readlink('/proc/self/fd/%d' % fd)
    except OSError: path = '?'
    raise SystemExit('aula-rgb lock %s is held by another program (aulad or aula-rgb still running?): '
                     'see  fuser -v %s' % (path, path))


fcntl.flock = flock_timeout


def say(*a):
    print('[%4.1f s]' % (time.time() - T0), *a, flush=True)


def drop():
    """close the old keyboard handle (and its lock) before the keyboard goes away"""
    global w
    if w is not None:
        for name in ('close', 'release', 'unlock'):
            f = getattr(w, name, None)
            if callable(f):
                try: f()
                except Exception: pass
    w = None
    gc.collect()


def dev():
    for d in glob.glob('/sys/bus/usb/devices/*/idVendor'):
        p = os.path.dirname(d)
        try:
            if open(d).read().strip() == '0c45' and open(p + '/idProduct').read().strip() == '800a':
                rd = lambda n: open(p + '/' + n).read().strip()
                return int(rd('busnum')), int(rd('devnum')), int(rd('bNumInterfaces') or 0)
        except OSError: pass
    return None


def tx(op, page=0, arg=0):
    global w
    for _ in range(300):
        try:
            if w is None: w = A.Wired(A.wired_node())
            w.set([4, 0xDE, 0, 0, op, page, arg] + [0] * 57); r = bytes(w.get())
            if r[1] == 0xDE and r[8:10] == b'Q5' and r[11] == page: return r[8:]
        except SystemExit: raise
        except Exception: drop()
        time.sleep(0.03)
    raise SystemExit('no Q5 reply (is v107 on the keyboard?)')


def reset_and_wait(want):
    b, d, n = dev()
    drop()
    subprocess.run(['sudo', Q5, 'reset', str(b), str(d)])
    for _ in range(100):
        time.sleep(0.1)
        x = dev()
        if x and x[2] == want: time.sleep(0.5); return x
    return dev()


def timeout(*_):
    print('\nstopped: no result after 60 s. Closing the window; if typing stops, wait 30 s, unplug and replug.')
    try: tx(0xC6)
    except BaseException: pass
    os._exit(1)


if not os.path.exists(Q5):
    subprocess.run(['gcc', '-O2', '-Wall', '-o', Q5, Q5 + '.c'], check=True)
subprocess.run(['sudo', '-v'], check=True)
signal.signal(signal.SIGALRM, timeout); signal.alarm(60)
say('start (about 10 s plus 6 s per delay; the keyboard drops off USB twice for a moment)')
x = dev()
if not x: sys.exit('keyboard not found')
if x[2] != 4: print('note: keyboard has %d interfaces now' % x[2])
o = tx(0xC5)
say('window open:', struct.unpack_from('<8I', o, 4)[6] == 1)
x = reset_and_wait(5)
if not x or x[2] != 5:
    tx(0xC6)
    sys.exit('the keyboard did not come back with 5 interfaces (%s); window closed, replug if typing stops' % (x,))
say('keyboard back with 5 interfaces (bus %d dev %d)' % (x[0], x[1]))
DELAYS = [int(a) for a in sys.argv[1:]] or [0]


def run(d):
    rd = subprocess.Popen(['sudo', Q5, 'read', str(x[0]), str(x[1]), '4' if d else '6'])
    time.sleep(0.7)
    tx(0xC7, 0, d); t_start = time.time()
    say('probe running with re-arm delay %d us' % d)
    rd.wait()
    o = tx(0xCD, 0)
    n5, t0, tend, over, busy, served, win, ctl = struct.unpack_from('<8I', o, 4)
    h = struct.unpack_from('<16H', tx(0xCD, 1), 4) + struct.unpack_from('<16H', tx(0xCD, 2), 4)
    dt = (tend - t0) / 1e6 if tend else time.time() - t_start
    return d, n5, dt, tend, over, busy, served, h


signal.alarm(30 + 8 * len(DELAYS))
R = [run(d) for d in DELAYS]
tx(0xC6)
say('restoring the stock configuration')
y = reset_and_wait(4)
signal.alarm(0)
say('stock configuration back:', bool(y and y[2] == 4), '' if y and y[2] == 4 else '(unplug and replug)')

for d, n5, dt, tend, over, busy, served, h in R:
    rate = n5 / dt if dt else 0
    tot = sum(h) + over or 1
    print('\n=== re-arm delay %d us: %d EP5 packets in %.3f s = %.0f /s%s | arm busy %d' %
          (d, n5, dt, rate, '' if tend else ' (still running)', busy))
    print('time between two EP5 packets (us):')
    for i, g in enumerate(h):
        if g: print('  %3d-%3d: %6d  %s' % (i * 4, i * 4 + 3, g, '#' * int(40 * g / tot)))
    if over: print('  128+   : %6d  %s' % (over, '#' * int(40 * over / tot)))
    known = sum((i * 4 + 2) * g for i, g in enumerate(h))
    ov = (dt * 1e6 - known) / over if over and tend else 130.0      # mean of the 128+ gaps
    S = known + ov * over
    S2 = sum((i * 4 + 2) ** 2 * g for i, g in enumerate(h)) + ov * ov * over
    print('average wait for a key: %.0f us (8K interrupt: 62.5, 16K: 31)' % (S2 / (2 * S) if S else 0))
