#!/usr/bin/env python3
"""Flash a new image, then roll back automatically unless the user proves the keyboard works.

usage: flash_guard.py NEW_IMAGE FALLBACK_IMAGE [--timeout 180]

1. probe the installed checksum, program NEW_IMAGE (tools/flash.py, with its own verify/retries)
2. wait up to --timeout seconds for any key press coming from the F75 itself (evdev, VID 0c45 PID 800a)
3. no key press in time -> program FALLBACK_IMAGE (a known-good image)
Everything is logged to ~/aula-f75max/guard-log-*.txt.
"""
import argparse, glob, os, select, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = os.path.join(ROOT, 'venv', 'bin', 'python')
FLASH = os.path.join(HERE, 'flash.py')
LOG = os.path.join(ROOT, time.strftime('guard-log-%Y%m%d-%H%M%S.txt'))
# while this file exists aula-rgb (and the Quickshell watcher that keeps restarting it) leaves the keyboard alone:
# a status poll during the app -> ROM switch made the ROM handshake fail (2026-12-09)
LOCK = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/run/user/%d' % os.getuid(), 'aula-flash.lock')
EV_FMT = 'llHHi'; EV_SIZE = struct.calcsize(EV_FMT); EV_KEY = 1


def log(*a):
    line = time.strftime('%H:%M:%S ') + ' '.join(str(x) for x in a)
    print(line, flush=True)
    with open(LOG, 'a') as f: f.write(line + '\n')


def run(args, timeout):
    p = subprocess.run([PY, '-I', '-u', FLASH] + args, capture_output=True, text=True, timeout=timeout)
    out = (p.stdout + p.stderr).strip()
    for l in out.splitlines():
        if 'RuntimeWarning' not in l: log('   ', l)
    return p.returncode, out


def current_checksum():
    for attempt in range(3):
        rc, out = run(['probe'], 90)
        for l in out.splitlines():
            if l.startswith('installed checksum'): return l.split()[2]
        time.sleep(5)
    return None


def program(image):
    cs = current_checksum()
    if cs is None:
        log('cannot reach the keyboard (no app interface / ROM did not answer)'); return False
    time.sleep(3)
    rc, _ = run(['program', image, '--expect-current', cs, '--yes'], 600)
    return rc == 0


def f75_event_nodes():
    nodes = []
    for e in glob.glob('/sys/class/input/event*'):
        try:
            v = open(e + '/device/id/vendor').read().strip(); p = open(e + '/device/id/product').read().strip()
        except OSError:
            continue
        if (v, p) == ('0c45', '800a'): nodes.append('/dev/input/' + os.path.basename(e))
    return nodes


def wait_for_keypress(timeout):
    end = time.monotonic() + timeout; fds = {}
    while time.monotonic() < end:
        for n in f75_event_nodes():                    # pick up nodes as they (re)appear
            if n not in fds.values():
                try: fds[os.open(n, os.O_RDONLY | os.O_NONBLOCK)] = n
                except OSError: pass
        if not fds:
            time.sleep(1); continue
        r, _, _ = select.select(list(fds), [], [], 1.0)
        for fd in r:
            try: data = os.read(fd, EV_SIZE * 64)
            except OSError:
                os.close(fd); fds.pop(fd, None); continue
            for o in range(0, len(data) - EV_SIZE + 1, EV_SIZE):
                _, _, typ, code, val = struct.unpack_from(EV_FMT, data, o)
                if typ == EV_KEY and val == 1:
                    log('key press from F75 (%s, code %d): keyboard works' % (fds[fd], code))
                    for f in fds: os.close(f)
                    return True
    for f in fds: os.close(f)
    return False


def usb_alive(timeout, min_hz=200):
    """custom firmware answers 04 E9 and 04 EA with a running key scan, several times over 20 s"""
    tool = os.path.expanduser('~/.local/bin/aula-rgb')
    end = time.monotonic() + timeout; good = 0
    while time.monotonic() < end:
        try:
            st = subprocess.run([tool, '--status'], capture_output=True, text=True, timeout=15).stdout
            pf = subprocess.run([tool, '--perf'], capture_output=True, text=True, timeout=15).stdout
            ok = '"connected": true' in st and '"scan_hz"' in pf and \
                int(pf.split('"scan_hz":')[1].split(',')[0]) > min_hz
        except Exception as e:
            ok = False
        good = good + 1 if ok else 0
        log('usb check', 'ok' if ok else 'not yet', good)
        if good >= 4: return True
        time.sleep(5)
    return False


def lock():
    with open(LOCK, 'w') as f: f.write(str(os.getpid()))
    subprocess.run(['pkill', '-f', 'aula-rg[b] --watch'])   # restarted watchers see the lock and stay closed
    time.sleep(1.5)


def unlock():
    try: os.unlink(LOCK)
    except OSError: pass


def restore_custom():
    """a flash wipes the custom-mode slots (MCU flash page 0x3e000): write the copy kept by aula-rgb back"""
    try:
        out = subprocess.run([os.path.expanduser('~/.local/bin/aula-rgb'), '--custom-restore'],
                             capture_output=True, text=True, timeout=60).stdout.strip()
        log('custom modes restored:', out or '(none saved)')
    except Exception as e:
        log('custom mode restore failed:', e)


def main():
    try:
        guarded()
    finally:
        unlock()


def guarded():
    ap = argparse.ArgumentParser(); ap.add_argument('new'); ap.add_argument('fallback')
    ap.add_argument('--timeout', type=int, default=180)
    ap.add_argument('--usb-confirm', action='store_true',
                    help='keep NEW if, instead of a key press, the custom firmware answers 04 E9 status and its key '
                         'scan runs (04 EA scan_hz > 200) for 20 s; for unattended flashing with the user\'s OK')
    ap.add_argument('--min-scan-hz', type=int, default=200, help='usb confirm threshold (stock test image scans ~150 Hz)')
    a = ap.parse_args()
    for img in (a.new, a.fallback):
        rc, _ = run(['check', img], 30)
        if rc: sys.exit('image check failed: ' + img)
    log('programming NEW', a.new)
    lock(); okp = program(a.new); unlock()      # the lock only while the flash is written: the checks below use aula-rgb
    if not okp:
        log('NEW image did not program cleanly; trying FALLBACK now')
    else:
        log('NEW image verified. Waiting %d s for any key press on the F75...' % a.timeout)
        time.sleep(6)
        if a.usb_confirm:
            if usb_alive(a.timeout, a.min_scan_hz):
                log('RESULT: kept NEW image (USB confirm: status answers, key scan running)'); restore_custom(); return
        elif wait_for_keypress(a.timeout):
            log('RESULT: kept NEW image'); restore_custom(); return
        log('no key press within %d s -> rolling back' % a.timeout)
    for attempt in range(1, 4):
        log('programming FALLBACK', a.fallback, 'attempt', attempt)
        lock(); okp = program(a.fallback); unlock()
        if okp:
            log('RESULT: FALLBACK image restored'); restore_custom(); return
        time.sleep(10)
    log('RESULT: FALLBACK FAILED - keyboard needs BOOT/GND recovery (unplug, hold BOOT, replug, flash.py program ... --expect-current 0000)')
    sys.exit(2)


if __name__ == '__main__':
    main()
