#!/usr/bin/env python3
"""Program IMAGE into an SN32F29x that sits in ROM/BOOT mode as 0c45:7140 without a hidraw node
(usbhid refuses it: no interrupt IN endpoint). Talks HID feature reports as raw control transfers.
usage: venv/bin/python tools/usb_rescue.py IMAGE"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import usb.core, usb.util
import flash as F


class UsbHid:
    def __init__(self, dev): self.d = dev
    def close(self): pass
    def set(self, data64):
        assert len(data64) == 64
        self.d.ctrl_transfer(0x21, 0x09, 0x0300, 0, bytes(data64), timeout=5000)
    def get(self):
        try:
            return bytes(self.d.ctrl_transfer(0xA1, 0x01, 0x0300, 0, 64, timeout=5000))
        except usb.core.USBError as e:
            raise OSError(str(e))


def main():
    img = open(sys.argv[1], 'rb').read(); errs = F.validate(img)
    if errs: sys.exit('image rejected: ' + '; '.join(errs))
    want = F.checksum(img)
    dev = usb.core.find(idVendor=0x0c45, idProduct=0x7140)
    if dev is None: sys.exit('no 0c45:7140 device')
    try:
        if dev.is_kernel_driver_active(0): dev.detach_kernel_driver(0)
    except Exception as e: print('detach:', e)
    rom = F.Rom(UsbHid(dev))
    print('identify:', rom.identify(), flush=True)
    print('installed checksum %04x' % rom.sum(), flush=True)
    for attempt in range(1, 6):
        try:
            F.erase_program_verify(rom, img, want)
            print('verified checksum %04x; returning to application' % want, flush=True)
            rom.cmd(7); return
        except Exception as e:
            print('attempt %d failed: %s' % (attempt, e), flush=True); time.sleep(2)
    sys.exit('all attempts failed; keyboard waits in ROM (safe)')


if __name__ == '__main__': main()
