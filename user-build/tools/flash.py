#!/usr/bin/env python3
"""Linux flasher for the AULA F75 Max (SN32F29x ROM ISP), via hidraw feature reports.

Protocol = elibosley/aula-f75-max scripts/flash_keyboard.py (hardware-exercised):
  app -> ROM : 64-byte feature report  aa 42 89 5a ff 71 62 cc 00..  on interface 0
               (stock v1.10 USB ISR 0x18aa checks this magic, then jumps to ROM)
  ROM cmds   : 64-byte feature report, word0 = 0x55aa00|op ; ACK = same word + 0xfafafafa
               1 identify, 6 checksum, 4 erase(start page, 256 pages), 5 program(addr, n*64B),
               3 set code options (never used here), 7 return to application.

Sub-commands (nothing touches the keyboard unless a sub-command says so):
  check  IMAGE          offline validation only
  probe                 enter ROM, identify + read checksum, return to app. Erases nothing.
  program IMAGE --expect-current XXXX --yes
                        erase + program + verify. Use only after a successful probe.
"""
import argparse, fcntl, glob, hashlib, os, struct, sys, time

VID = 0x0c45
APP_PID = 0x800a
ROM_PIDS = (0x7140, 0x800a)       # ROM may re-enumerate with its own PID or keep the cached one
BOOT_MAGIC = bytes.fromhex('aa42895aff7162cc')
STOCK_SHA = 'a7d458754f3cc3aed7c8956f854148e081bc63f524da230a8ea8d3b3b3a4b5e9'
STOCK_SUM = 0xb9d0


def IOC(d, t, nr, size):
    return (d << 30) | (size << 16) | (t << 8) | nr
def SFEAT(n): return IOC(3, ord('H'), 0x06, n)
def GFEAT(n): return IOC(3, ord('H'), 0x07, n)


def checksum(data):
    return sum(struct.unpack('<%dH' % (len(data) // 2), data)) & 0xffff


def validate(img):
    errs = []
    if len(img) != 0x40000: errs.append('length %d != 262144' % len(img))
    sp, rst = struct.unpack_from('<II', img)
    if not (0x20000000 < sp <= 0x20008000 and sp % 8 == 0): errs.append('bad SP %#x' % sp)
    if not (rst & 1 and rst < len(img)): errs.append('bad reset %#x' % rst)
    if struct.unpack_from('<I', img, len(img) - 4)[0] != 0xaaaa5555: errs.append('missing 0xaaaa5555 validity word')
    if img[0x1a88:0x1a90] != BOOT_MAGIC: errs.append('software ROM-entry magic missing (0x1a88): no cable-only way back')
    return errs


def hidraw_nodes(pid, iface):
    """hidraw nodes of VID:pid on the given USB interface number."""
    out = []
    for n in sorted(glob.glob('/sys/class/hidraw/hidraw*')):
        dev = os.path.realpath(os.path.join(n, 'device'))
        # .../1-2:1.0/0003:0C45:800A.0001
        name = os.path.basename(dev)
        try:
            _, v, p = name.split('.')[0].split(':')
        except ValueError:
            continue
        if int(v, 16) != VID or int(p, 16) != pid: continue
        intf = os.path.basename(os.path.dirname(dev))          # 1-2:1.0
        if intf.rsplit('.', 1)[-1] != str(iface): continue
        out.append('/dev/' + os.path.basename(n))
    return out


class Hid:
    def __init__(self, path):
        self.path = path; self.fd = os.open(path, os.O_RDWR)
    def close(self): os.close(self.fd)
    def set(self, data64):
        assert len(data64) == 64
        buf = bytearray(b'\0' + data64)
        fcntl.ioctl(self.fd, SFEAT(65), buf)
    def get(self):
        buf = bytearray(65)
        fcntl.ioctl(self.fd, GFEAT(65), buf)
        return bytes(buf[1:])


class Rom:
    def __init__(self, hid): self.h = hid
    def cmd(self, op, fields=(), wait=0.02, timeout=15.0):
        p = bytearray(64); struct.pack_into('<I', p, 0, 0x55aa00 | op)
        for off, fmt, v in fields: struct.pack_into(fmt, p, off, v)
        self.h.set(bytes(p))
        if op == 7: return None
        time.sleep(wait)
        return self.reply(op, timeout)
    def reply(self, op, timeout=15.0):
        end = time.monotonic() + timeout
        while True:
            try:
                r = self.h.get()
            except OSError as e:          # usbhid control timeout while ROM is busy
                r = b'busy:' + str(e).encode()
            if struct.unpack_from('<II', r) == (0x55aa00 | op, 0xfafafafa): return r
            if time.monotonic() > end: raise RuntimeError('no ROM ACK for op %d: %s' % (op, r.hex()))
            time.sleep(0.05)
    def identify(self):
        r = self.cmd(1)
        ident = dict(family=r[8], chip=r[9], revision=r[11],
                     code_option=struct.unpack_from('<H', r, 12)[0], security=struct.unpack_from('<H', r, 14)[0])
        if (ident['family'], ident['chip']) != (32, 5): raise RuntimeError('not SN32F29x: %s' % ident)
        if ident['code_option'] & 5 != 5: raise RuntimeError('ROM/boot-pin code options not enabled: %s' % ident)
        return ident
    def sum(self): return struct.unpack_from('<H', self.cmd(6), 8)[0]


def enter_rom():
    app = hidraw_nodes(APP_PID, 0)
    end = time.monotonic() + 12          # v58+: the app waits ~2.5 s for the knob before USB comes up
    while len(app) != 1 and time.monotonic() < end:
        time.sleep(0.25); app = hidraw_nodes(APP_PID, 0)
    if len(app) != 1: sys.exit('need exactly one F75 Max on USB cable (iface 0 hidraw), found %s' % app)
    while True:                          # a fresh node may not have its udev permissions yet
        try:
            h = Hid(app[0]); break
        except PermissionError:
            if time.monotonic() > end: raise
            time.sleep(0.25)
    print('app interface 0:', app[0])
    h.set(BOOT_MAGIC + bytes(56)); h.close()
    print('ROM entry requested; waiting for ROM device...')
    end = time.monotonic() + 10
    while time.monotonic() < end:
        time.sleep(0.3)
        for pid in ROM_PIDS:
            for node in hidraw_nodes(pid, 0):
                try:
                    rom = Rom(Hid(node)); ident = rom.identify()
                    print('ROM on %s (pid %04x): %s' % (node, pid, ident)); return rom
                except Exception:
                    try: rom.h.close()
                    except Exception: pass
    sys.exit('ROM did not answer within 10 s. Unplug/replug the cable; if the keyboard stays dark, use BOOT/GND recovery.')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    c = sp.add_parser('check'); c.add_argument('image')
    sp.add_parser('probe')
    p = sp.add_parser('program'); p.add_argument('image')
    p.add_argument('--expect-current', required=True, type=lambda s: int(s, 16),
                   help='checksum the ROM must report before erase (stock = b9d0)')
    p.add_argument('--yes', action='store_true', required=True)
    a = ap.parse_args()

    if a.cmd == 'check':
        img = open(a.image, 'rb').read(); errs = validate(img)
        sha = hashlib.sha256(img).hexdigest()
        print('sha256 %s%s\nchecksum %04x\n%s' % (sha, '  (= stock v1.10)' if sha == STOCK_SHA else '',
              checksum(img), 'OK' if not errs else 'ERRORS: ' + '; '.join(errs)))
        sys.exit(1 if errs else 0)

    if a.cmd == 'probe':
        rom = enter_rom()
        cs = rom.sum()
        print('installed checksum %04x %s' % (cs, '(matches stock v1.10)' if cs == STOCK_SUM else '(NOT stock v1.10)'))
        rom.cmd(7); print('return to application requested.')
        return

    img = open(a.image, 'rb').read(); errs = validate(img)
    if errs: sys.exit('image rejected: ' + '; '.join(errs))
    want = checksum(img)
    rom = enter_rom()
    cur = rom.sum(); print('installed checksum %04x' % cur)
    if cur != a.expect_current:
        rom.cmd(7); sys.exit('installed checksum %04x != expected %04x; nothing erased, returned to app' % (cur, a.expect_current))
    # From here on the keyboard stays in ROM until an image verifies; retry on any error.
    for attempt in range(1, 6):
        try:
            if attempt > 1:
                time.sleep(2)
                rom = reopen_rom()
            erase_program_verify(rom, img, want)
            print('verified checksum %04x; returning to application' % want)
            rom.cmd(7)
            return
        except Exception as e:
            print('attempt %d failed: %s' % (attempt, e), flush=True)
    sys.exit('all attempts failed; keyboard waits in ROM (safe). Replug cable and run program again with --expect-current 0000')


def erase_program_verify(rom, img, want):
    print('erasing...', flush=True)
    r = rom.cmd(4, [(4, '<H', 0), (8, '<H', 256)])
    if struct.unpack_from('<H', r, 8)[0] != 0 or rom.sum() != 0:
        raise RuntimeError('erase not verified')
    print('programming...', flush=True)
    rom.cmd(5, [(4, '<I', 0), (8, '<I', len(img) // 64)])
    for off in range(0, len(img), 64):
        rom.h.set(img[off:off + 64])
        if (off + 64) % 0x8000 == 0: print('  %d/%d' % (off + 64, len(img)), flush=True)
    done = rom.reply(5)
    if struct.unpack_from('<I', done, 60)[0] != struct.unpack_from('<I', img, len(img) - 4)[0]:
        raise RuntimeError('last-word verify failed')
    got = rom.sum()
    if struct.unpack_from('<H', done, 8)[0] != want or got != want:
        raise RuntimeError('checksum %04x != %04x' % (got, want))
    print('identity after:', rom.identify(), flush=True)


def reopen_rom():
    """Find the ROM again without sending the app magic (keyboard is already in ROM)."""
    end = time.monotonic() + 15
    while time.monotonic() < end:
        for pid in ROM_PIDS:
            for node in hidraw_nodes(pid, 0):
                try:
                    rom = Rom(Hid(node)); rom.identify(); print('ROM reopened on', node); return rom
                except Exception:
                    pass
        time.sleep(0.5)
    raise RuntimeError('ROM not found for retry')


if __name__ == '__main__':
    main()
