#!/usr/bin/env python3
"""Wait for the F75 Max to show up on USB (app or ROM / BOOT mode) and program IMAGE.
usage: venv/bin/python tools/rescue.py IMAGE [--wait SECONDS]
- ROM answers directly (BOOT/GND recovery, or a ROM that stayed active): erase + program + verify.
- only the application answers: enter ROM the normal way, then the same.
Writes a log line per step. Never erases unless the ROM identified itself."""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flash as F


def try_rom():
    for pid in F.ROM_PIDS:
        for node in F.hidraw_nodes(pid, 0):
            try:
                rom = F.Rom(F.Hid(node)); ident = rom.identify()
                print('ROM answers on', node, ident, flush=True); return rom
            except Exception:
                try: rom.h.close()
                except Exception: pass
    return None


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('image'); ap.add_argument('--wait', type=int, default=1800)
    a = ap.parse_args()
    img = open(a.image, 'rb').read(); errs = F.validate(img)
    if errs: sys.exit('image rejected: ' + '; '.join(errs))
    want = F.checksum(img)
    end = time.monotonic() + a.wait
    print('waiting for the keyboard (app or ROM)...', flush=True)
    while time.monotonic() < end:
        rom = try_rom()
        if rom is None and F.hidraw_nodes(F.APP_PID, 0):
            time.sleep(1.5)
            rom = try_rom()                        # the ROM keeps pid 800a: identify failed -> it is the app
            if rom is None:
                print('application is up; entering ROM', flush=True)
                try: rom = F.enter_rom()
                except SystemExit as e: print(e, flush=True); rom = None
        if rom is not None:
            print('installed checksum %04x' % rom.sum(), flush=True)
            for attempt in range(1, 6):
                try:
                    if attempt > 1: time.sleep(2); rom = F.reopen_rom()
                    F.erase_program_verify(rom, img, want)
                    print('verified checksum %04x; returning to application' % want, flush=True)
                    rom.cmd(7); return
                except Exception as e:
                    print('attempt %d failed: %s' % (attempt, e), flush=True)
            sys.exit('all attempts failed; keyboard waits in ROM')
        time.sleep(0.5)
    sys.exit('keyboard did not appear')


if __name__ == '__main__':
    main()
