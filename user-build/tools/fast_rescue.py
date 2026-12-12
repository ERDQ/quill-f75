#!/usr/bin/env python3
"""Rescue a firmware that enumerates for ~1 s and then crashes.
Polls every 5 ms for the F75 app interface; the moment its hidraw node opens, sends the ROM-entry magic
(stock USB ISR handles it) again and again until the node disappears, then waits for the ROM and programs IMAGE.
usage: venv/bin/python tools/fast_rescue.py IMAGE [--wait SECONDS]"""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flash as F


def log(*a): print(time.strftime('%H:%M:%S'), *a, flush=True)


def burst(node, until):
    """Send the magic as fast as possible until it is accepted or the node goes away."""
    sent = 0
    while time.monotonic() < until:
        try:
            h = F.Hid(node)
        except OSError:
            if not os.path.exists(node): return sent
            time.sleep(0.002); continue
        try:
            h.set(F.BOOT_MAGIC + bytes(56)); sent += 1
            h.close(); return sent
        except OSError:
            try: h.close()
            except Exception: pass
            time.sleep(0.002)
    return sent


def find_rom(seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        for pid in F.ROM_PIDS:
            for node in F.hidraw_nodes(pid, 0):
                try:
                    rom = F.Rom(F.Hid(node)); ident = rom.identify()
                    log('ROM answers on', node, ident); return rom
                except Exception:
                    try: rom.h.close()
                    except Exception: pass
        time.sleep(0.05)
    return None


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('image'); ap.add_argument('--wait', type=int, default=3600)
    a = ap.parse_args()
    img = open(a.image, 'rb').read(); errs = F.validate(img)
    if errs: sys.exit('image rejected: ' + '; '.join(errs))
    want = F.checksum(img)
    end = time.monotonic() + a.wait
    log('watching for the keyboard; replug it now')
    seen = set()
    while time.monotonic() < end:
        nodes = F.hidraw_nodes(F.APP_PID, 0)
        new = [n for n in nodes if n not in seen]
        seen = set(nodes)
        rom = None
        if new:
            log('app node', new[0], 'appeared; sending ROM magic')
            n = burst(new[0], time.monotonic() + 2.0)
            log('magic sent', n, 'time(s)')
            if n:
                rom = find_rom(8)
        if rom is None and not new:
            # a ROM that is already up (BOOT pads, or a previous burst) also counts
            for pid in (0x7140,):
                if F.hidraw_nodes(pid, 0): rom = find_rom(3)
        if rom is not None:
            log('installed checksum %04x' % rom.sum())
            for attempt in range(1, 6):
                try:
                    if attempt > 1: time.sleep(2); rom = F.reopen_rom()
                    F.erase_program_verify(rom, img, want)
                    log('verified checksum %04x; returning to application' % want)
                    rom.cmd(7); return
                except Exception as e:
                    log('attempt %d failed: %s' % (attempt, e))
            sys.exit('all attempts failed; keyboard waits in ROM (safe)')
        elif new:
            log('no ROM after the burst; waiting for the next plug-in')
        time.sleep(0.005)
    sys.exit('keyboard did not appear')


if __name__ == '__main__':
    main()
