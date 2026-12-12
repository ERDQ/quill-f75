#!/usr/bin/env python3
"""Stock v1.10 + measurement hooks only (st.c at 0x1a000). Settings page untouched (stock debounce etc.).
Writes nothing to any device.  usage: make_stocktest.py [--out file]"""
import argparse, hashlib, os, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
from blrefs_lib import bl
from make_image import enc_bl, STOCK_SHA, BLOB_AT, KEY_SITE, KEY_ORIG, USB_SITE, SCAN_SITE, SCANBLK, SYSTICK_VEC, DATA_PAGES

FW = os.path.join(HERE, '..', '..', 'firmware', 'f75max_stock_v110_reverted.bin')


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--out', default=os.path.join(HERE, 'f75max_stocktest.bin'))
    a = ap.parse_args()
    stock = open(FW, 'rb').read()
    assert hashlib.sha256(stock).hexdigest() == STOCK_SHA
    assert bl(stock, KEY_SITE) == KEY_ORIG and bl(stock, USB_SITE) == 0x3fe0 and bl(stock, SCAN_SITE) == 0x390c
    assert stock[SCANBLK:0x616a].hex() == '1b4f387800280dd1fdf7d5fc0a4b184a59785054491cc8b258700f2802d3002058703c70'
    assert struct.unpack_from('<I', stock, SYSTICK_VEC)[0] == 0x7e01
    elf = os.path.join(HERE, 'st.elf')
    subprocess.run(['arm-none-eabi-gcc', '-mcpu=cortex-m0', '-mthumb', '-Os', '-ffreestanding', '-nostdlib', '-fno-pic',
                    '-Wall', '-Wextra', '-Wl,-Ttext=0x%x' % BLOB_AT, '-Wl,-e,st_scan', '-Wl,--no-undefined',
                    '-o', elf, 'st.c', '-lgcc'], cwd=HERE, check=True)
    subprocess.run(['arm-none-eabi-objcopy', '-O', 'binary', elf, os.path.join(HERE, 'st.bin')], check=True)
    sec = subprocess.run(['arm-none-eabi-objdump', '-h', elf], capture_output=True, text=True).stdout
    assert '.data' not in sec and '.bss' not in sec, sec
    syms = {}
    for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.split('\n'):
        p = line.split()
        if len(p) == 3: syms[p[2]] = int(p[0], 16)
    blob = open(os.path.join(HERE, 'st.bin'), 'rb').read()
    img = bytearray(stock)
    assert img[BLOB_AT:BLOB_AT + len(blob)] == b'\xff' * len(blob)
    img[BLOB_AT:BLOB_AT + len(blob)] = blob
    img[KEY_SITE:KEY_SITE + 4] = enc_bl(KEY_SITE, syms['st_key'] & ~1)
    img[USB_SITE:USB_SITE + 4] = enc_bl(USB_SITE, syms['st_usbcmd'] & ~1)
    img[SCAN_SITE:SCAN_SITE + 4] = enc_bl(SCAN_SITE, syms['st_scan'] & ~1)
    img[SCANBLK:SCANBLK + 4] = enc_bl(SCANBLK, syms['st_scantick'] & ~1)
    img[SCANBLK + 4:SCANBLK + 6] = struct.pack('<H', 0xe000 | ((0x616a - (SCANBLK + 8)) >> 1))   # b 0x616a
    struct.pack_into('<I', img, SYSTICK_VEC, syms['st_systick'] | 1)
    diff = [i for i in range(len(img)) if img[i] != stock[i]]
    for lo, hi in DATA_PAGES:
        assert not any(lo <= i < hi for i in diff)
    allowed = [KEY_SITE, USB_SITE, SCAN_SITE, SCANBLK, SCANBLK + 2, SYSTICK_VEC]
    assert all(any(x <= i < x + 4 for x in allowed) or BLOB_AT <= i < BLOB_AT + len(blob) for i in diff)
    assert struct.unpack_from('<I', img, len(img) - 4)[0] == 0xaaaa5555
    open(a.out, 'wb').write(img)
    cs = sum(struct.unpack('<%dH' % (len(img) // 2), img)) & 0xffff
    print('blob %#x..%#x (%d B), changed bytes %d, checksum %04x, wrote %s' % (BLOB_AT, BLOB_AT + len(blob), len(blob), len(diff), cs, a.out))


if __name__ == '__main__':
    main()
