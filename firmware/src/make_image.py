#!/usr/bin/env python3
"""Build the patched F75 Max image: stock v1.10 + fx.c (all custom effects) at 0x2e000.
 - every stock draw-dispatcher case whose internal effect id is used by a replaced mode is
   redirected to a generated hook_<site>() that runs fx_draw() or the original effect;
 - the key-event call at 0x38ea is redirected to fx_key() (which chains to stock 0x362a).
Writes nothing to any device.  usage: make_image.py [--out file]"""
import argparse, hashlib, json, os, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from blrefs_lib import bl

FW = os.path.join(HERE, '..', 'stock-v1.10.bin')     # stock v1.10, the image every patch is applied to

BLOB_AT, SWITCH_BL, KEY_SITE, KEY_ORIG = 0x1a000, 0xdbba, 0x38ea, 0x362a
INIT_FN = 0xd9a2
STOCK_HOOK_ID = 7                             # must match fx.c
FIRST_MODE, MAX_MODES = 1, 100                # must match fx.c
DISP_SITE = 0x7dc                             # main loop bl 0xeef6 (display consumer) -> fx_display
SYSTICK_VEC = 0x3c                            # SysTick vector -> fx_systick (counts ms, then stock 0x7e00)
USB_SITE = 0x41ec                             # bl 0x3fe0 (USB 04-xx command dispatcher) -> fx_usbcmd
MENU_SITES = {0x11028: 'fx_menu_next', 0x1106c: 'fx_menu_prev'}   # screen menu +1 / -1 -> 0x106d2
SCAN_SITE = 0x7ca                             # main loop bl 0x390c (key matrix consumer + debounce) -> fx_scan
MENUTASK_SITE = 0x7d8                         # main loop bl 0x107d6 (screen menu task) -> fx_menutask
SCANBLK = 0x6146                              # LED timer IRQ scan block 0x6146..0x6169 -> bl fx_scantick; b 0x616a
LOOP_SITES = {0x7c0: (0x44c, 'fx_loop_44c'), 0x7d4: (0xdb8e, 'fx_loop_db8e'), 0x7e0: (0x45e4, 'fx_loop_45e4'),
              0x7ec: (0x194, 'fx_loop_194'), 0x7f2: (0x2e2, 'fx_loop_2e2'),
              0x45a: (0x21f0, 'fx_knob44c')}   # p9o: the knob call inside 0x44c   # main-loop calls -> timed wrappers
I2C_DELAYS = [0x1328e, 0x1329c, 0x132a8, 0x132c6, 0x132d6, 0x13322, 0x1332e, 0x13356, 0x1336a, 0x13376,
              0x13464, 0x13472, 0x13484, 0x134aa, 0x134b6, 0x13546, 0x13554, 0x1355a]   # v37: bl 0x7dca in I2C code
KNOB_SITE = 0x21f2                            # v41: movs r0,#0; ldr r1,=GPIO; ldr r2,[r1] -> bl fx_knob_pins; b 0x2208
LOOP_HEAD = 0xb384                            # v36: ldr r0,=0x8f7d; ldrb r0,[r0] -> bl fx_ledloop
DIV_SITE = 0xb3a2                             # v33: bl __aeabi_uidiv in the LED output loop -> fx_div_poll
KNOB_STABLE = 0x2212                          # 'movs r0,#5': knob state must be stable for 5 samples -> 3
COL_SITE = 0x391c                            # v28: per-column consumer body -> movs r0,r4; bl fx_col; b 0x39c8
DB_SITE = 0x398c                              # 'ldrb r0,[r6,#0x12]' + table -> bl fx_dbthr; b 0x39a0 (debounce threshold)
# v105e-p8e: the stock Fn mode key (code 0xD3, 0x2cb8) and the knob/menu mode steps (0x11030, 0x11074) load brightness and
# speed from the factory page 0x7004 / 0x7005 (4, 3) after every mode change; the user's are in page 0x8000. Those six
# stores become 'mov r8, r8', so the RAM values stay; the stock code after them recomputes and saves as before.
KEEP_LEVEL = {0x2cbe: 0x7031, 0x2cc4: 0x7001, 0x11038: 0x700a, 0x1103e: 0x7008, 0x1107c: 0x700a, 0x11082: 0x7008}
LIMIT_SITES = {0x2cb2: 0x28, 0x3d68: 0x29, 0x5960: 0x28}   # 'cmp rN,#0x14' (Fn wrap, saved-mode load, host set)
FLASHW_SITES = (0x2a44, 0x2a50, 0x2a5c, 0x2a68, 0x2a74, 0x2d52, 0x2d74, 0x2d82, 0x2d90, 0x2d9e, 0x2daa, 0x2db6, 0x52da, 0x5730, 0x5936, 0x5944, 0x5954, 0x5a12, 0x5b3c, 0x5b4a, 0xb716, 0xdfbe, 0xdfec)   # v64: bl 0x1eda -> fx_flashw
BOOTCHK_SITE = 0x78a                          # v57/58: main() bl 0x7df0 -> fx_bootcheck (knob pressed within ~2 s of plug-in -> ROM)
SW_BOOT = 0x2038                              # v67: switch pins at boot -> bl fx_sw; movs r4,r0; b 0x204c
SW_POLL = 0x20a6                              # v67: switch poll -> bl fx_sw; b 0x20be
RXLEN_SITE = 0x4aea                           # v71: cmp r0,#0x22; beq 0x4b50; b 0x4b58 -> bl fx_rxlen; b 0x4b50
RF_SITE = 0x4b62                              # v66: bl 0x5862 (2.4G receiver frame) -> fx_rf (tunnel E0/E1)
AFTERKEY_SITE = 0x38ee                        # v53: bl 0x3388 (builds the key report) -> fx_after_key
REMAP_SITES = (0x325a, 0x32ee)                # p9e: bl 0x3226 (linear search of the 35-entry key translation table for EV[6]) -> fx_remap_find
SRAND_SITE = 0xbb3e                           # p9c: bl 0x7fc0 (re-seeds the 55-word RNG on every key press, ~620 instr) -> fx_srand
EP_SITES = (0x39c, 0x3b4)                     # v52: 0x2e2 bl 0xa70 (EP1 / EP2 report to the endpoint) -> fx_ep_send
LEDIRQ_VEC = 0x8c                             # v55: IRQ19 LED row + key scan 0x60f4 -> fx_ledirq (timed)
USBIRQ_VEC = 0x44                             # v52: IRQ1 (USB) 0xf00 -> fx_usbirq (times the host ACK)
STOCK_SHA = 'a7d458754f3cc3aed7c8956f854148e081bc63f524da230a8ea8d3b3b3a4b5e9'
DATA_PAGES = [(0x7000, 0x7400), (0x8000, 0x8800), (0x9000, 0xb000)]  # stock runtime-written pages


def enc_bl(at, target):
    off = target - (at + 4)
    assert -(1 << 24) <= off < (1 << 24) and off % 2 == 0
    s = (off >> 24) & 1; i1 = (off >> 23) & 1; i2 = (off >> 22) & 1
    j1 = (1 - i1) ^ s; j2 = (1 - i2) ^ s
    return struct.pack('<HH', 0xf000 | (s << 10) | ((off >> 12) & 0x3ff),
                       0xd000 | (j1 << 13) | (j2 << 11) | ((off >> 1) & 0x7ff))


def case_site(stock, eid):
    t = SWITCH_BL + 4; n = stock[t]
    assert eid < n
    site = t + stock[t + 1 + eid] * 2
    assert bl(stock, site) is not None and stock[site + 5] & 0xf8 == 0xe0, 'unexpected case body %d' % eid
    return site


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--out', default=os.path.join(HERE, 'f75max_fx.bin'))
    ap.add_argument('--no-speed-defaults', action='store_true', help='leave the settings page as stock')
    a = ap.parse_args()
    stock = open(FW, 'rb').read()
    assert hashlib.sha256(stock).hexdigest() == STOCK_SHA, 'stock image changed'
    s = case_site(stock, STOCK_HOOK_ID); sites = {s: bl(stock, s)}
    init_sites = [x for x in range(0, 0x19c00, 2) if bl(stock, x) == INIT_FN]
    assert len(init_sites) == 11, init_sites
    assert bl(stock, KEY_SITE) == KEY_ORIG
    assert all(bl(stock, x) == 0x106d2 for x in MENU_SITES)
    assert bl(stock, USB_SITE) == 0x3fe0
    assert bl(stock, DISP_SITE) == 0xeef6
    assert bl(stock, BOOTCHK_SITE) == 0x7df0
    assert hashlib.sha256(stock[SCANBLK:0x616a]).hexdigest()[:16] == 'c523574ed9671a2c'
    assert all(bl(stock, x) == t for x, (t, _) in LOOP_SITES.items())
    assert bl(stock, SCAN_SITE) == 0x390c and bl(stock, MENUTASK_SITE) == 0x107d6
    assert stock[KNOB_STABLE:KNOB_STABLE + 2] == bytes.fromhex('0520')
    assert bl(stock, DIV_SITE) == 0x13670
    assert all(bl(stock, x) == 0x7dca for x in I2C_DELAYS)
    assert stock[KNOB_SITE:KNOB_SITE + 6].hex() == '0020' + '8c49' + '0a68', stock[KNOB_SITE:KNOB_SITE + 6].hex()
    assert stock[LOOP_HEAD:LOOP_HEAD + 4] == bytes.fromhex('31480078'), stock[LOOP_HEAD:LOOP_HEAD + 4].hex()
    assert stock[COL_SITE:COL_SITE + 8] == bytes.fromhex('1a481a4a0f301e32')
    assert stock[DB_SITE:DB_SITE + 6] == bytes.fromhex('b07c012829d0'), stock[DB_SITE:DB_SITE + 6].hex()
    assert struct.unpack_from('<I', stock, SYSTICK_VEC)[0] == 0x7e01
    assert bl(stock, AFTERKEY_SITE) == 0x3388
    assert bl(stock, SRAND_SITE) == 0x7fc0
    assert all(bl(stock, x) == 0x3226 for x in REMAP_SITES)
    assert all(bl(stock, x) == 0xa70 for x in EP_SITES) and struct.unpack_from('<I', stock, USBIRQ_VEC)[0] == 0xf01
    assert struct.unpack_from('<I', stock, LEDIRQ_VEC)[0] == 0x60f5
    for x, op in LIMIT_SITES.items():
        assert stock[x:x + 2] == bytes((0x14, op)), 'unexpected limit instruction at %#x' % x
    for x, op in KEEP_LEVEL.items():
        assert struct.unpack_from('<H', stock, x)[0] == op, 'p8e: unexpected store at %#x' % x

    with open(os.path.join(HERE, 'hooks.c'), 'w') as f:
        f.write('/* generated by make_image.py */\nint fx_draw(void);\n')
        # p9e: stock 0x3226 returns the first i < *(u16 *)0x7ffe with table[2 * i] == EV[6] (table 0x13d30), else 0xff.
        # Both are constant flash (not a runtime data page), so the answer per code is computed here.
        rn = struct.unpack_from('<H', stock, 0x7ffe)[0]
        assert 0 < rn < 255 and not any(lo <= 0x7ffe < hi or lo <= 0x13d30 < hi for lo, hi in DATA_PAGES)
        idx = [0xff] * 256
        for i in range(rn):
            c = stock[0x13d30 + 2 * i]
            if idx[c] == 0xff: idx[c] = i
        f.write('const unsigned char fx_remap_idx[256] = {%s};\n' % ','.join(str(v) for v in idx))
        # v107: the USB configuration with a fifth interface (bulk mirror): interfaces 0-3 are read from the stock image
        # here, so that no AULA byte is in these sources; only the length, the interface count and the tail are ours
        cfg = bytes(stock[0x13a6e:0x13a6e + 0x74])
        assert cfg[:5] == b'\x09\x02\x74\x00\x04', 'v107: stock configuration not found'
        cfg = cfg[:2] + b'\x84\x00\x05' + cfg[5:] + bytes.fromhex('0904040001ff00000007058502400000')
        f.write('const unsigned char q5_cfg[132] = {%s};\n' % ','.join(str(v) for v in cfg))
        for s, orig in sorted(sites.items()):
            f.write('void hook_%05x(void){ if(!fx_draw()) ((void(*)(void))(0x%x|1))(); }\n' % (s, orig))
    elf = os.path.join(HERE, 'fx.elf')
    subprocess.run(['arm-none-eabi-gcc', '-mcpu=cortex-m0', '-mthumb', '-Os', '-ffreestanding', '-nostdlib',
                    '-fno-pic', '-Wall', '-Wextra', '-Wl,-Ttext=0x%x' % BLOB_AT, '-Wl,-e,fx_draw',
                    '-Wl,--no-undefined', '-o', elf, 'fx.c', 'hooks.c', '-lgcc'], cwd=HERE, check=True)
    subprocess.run(['arm-none-eabi-objcopy', '-O', 'binary', elf, os.path.join(HERE, 'fx.bin')], check=True)
    sec = subprocess.run(['arm-none-eabi-objdump', '-h', elf], capture_output=True, text=True).stdout
    assert '.data' not in sec and '.bss' not in sec, 'blob must not need .data/.bss:\n' + sec
    syms = {}
    for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.split('\n'):
        p = line.split()
        if len(p) == 3: syms[p[2]] = int(p[0], 16)
    blob = open(os.path.join(HERE, 'fx.bin'), 'rb').read()

    img = bytearray(stock)
    assert img[BLOB_AT:BLOB_AT + len(blob)] == b'\xff' * len(blob) and BLOB_AT + len(blob) <= 0x3e000   # 0x3e000: custom mode store page
    img[BLOB_AT:BLOB_AT + len(blob)] = blob
    for s in sites:
        img[s:s + 4] = enc_bl(s, syms['hook_%05x' % s] & ~1)
        assert bl(img, s) == syms['hook_%05x' % s] & ~1
    img[KEY_SITE:KEY_SITE + 4] = enc_bl(KEY_SITE, syms['fx_key'] & ~1)
    for x in init_sites:
        img[x:x + 4] = enc_bl(x, syms['fx_init'] & ~1)
    for x, f in MENU_SITES.items():
        img[x:x + 4] = enc_bl(x, syms[f] & ~1)
    for x in FLASHW_SITES:
        assert bl(stock, x) == 0x1eda, hex(x)
        img[x:x + 4] = enc_bl(x, syms['fx_flashw'] & ~1)
    img[USB_SITE:USB_SITE + 4] = enc_bl(USB_SITE, syms['fx_usbcmd'] & ~1)
    if 'fx_getdesc' in syms:                                        # v107: bulk probe (add_bulk.py)
        GETDESC_SITE, CFG_AT, CFG_LEN = 0x17f6, 0x13a6e, 0x74
        assert bl(img, GETDESC_SITE) == 0x156a, 'v107: get_descriptor call site moved'
        img[GETDESC_SITE:GETDESC_SITE + 4] = enc_bl(GETDESC_SITE, syms['fx_getdesc'] & ~1)
        q5a = syms['q5_cfg']
        q5n, q5o = bytes(img[q5a:q5a + 0x84]), bytes(img[CFG_AT:CFG_AT + CFG_LEN])
        assert q5o[:2] == b'\x09\x02' and q5o[2] == CFG_LEN and q5o[4] == 4, 'v107: stock configuration not found'
        assert q5n[2] == 0x84 and q5n[4] == 5, 'v107: new configuration header'
        assert q5n[:2] + q5n[3:4] + q5n[5:CFG_LEN] == q5o[:2] + q5o[3:4] + q5o[5:], 'v107: interfaces 0-3 differ'
        assert q5n[CFG_LEN:] == bytes.fromhex('0904040001ff00000007058502400000'), 'v107: tail'
        print('v107: configuration request redirected at %#x -> fx_getdesc, 5-interface descriptor at %#x' % (GETDESC_SITE, q5a))
    assert bl(stock, RF_SITE) == 0x5862
    assert hashlib.sha256(stock[SW_BOOT:SW_BOOT + 20]).hexdigest()[:16] == '20c79488d4e59762'
    assert hashlib.sha256(stock[SW_POLL:SW_POLL + 24]).hexdigest()[:16] == 'bd1d8fab12723b1b'
    img[SW_BOOT:SW_BOOT + 4] = enc_bl(SW_BOOT, syms['fx_sw'] & ~1)
    img[SW_BOOT + 4:SW_BOOT + 8] = struct.pack('<HH', 0x0004, 0xe000 | ((0x204c - (SW_BOOT + 6 + 4)) >> 1))
    img[SW_POLL:SW_POLL + 4] = enc_bl(SW_POLL, syms['fx_sw'] & ~1)
    img[SW_POLL + 4:SW_POLL + 6] = struct.pack('<H', 0xe000 | ((0x20be - (SW_POLL + 4 + 4)) >> 1))
    img[RF_SITE:RF_SITE + 4] = enc_bl(RF_SITE, syms['fx_rf'] & ~1)
    assert stock[RXLEN_SITE:RXLEN_SITE + 6].hex() == '222830d033e0', stock[RXLEN_SITE:RXLEN_SITE + 6].hex()
    img[RXLEN_SITE:RXLEN_SITE + 4] = enc_bl(RXLEN_SITE, syms['fx_rxlen'] & ~1)
    img[RXLEN_SITE + 4:RXLEN_SITE + 6] = struct.pack('<H', 0xe000 | (((0x4b50 - (RXLEN_SITE + 4 + 4)) >> 1) & 0x7ff))
    img[DISP_SITE:DISP_SITE + 4] = enc_bl(DISP_SITE, syms['fx_display'] & ~1)
    img[SCAN_SITE:SCAN_SITE + 4] = enc_bl(SCAN_SITE, syms['fx_scan'] & ~1)
    img[MENUTASK_SITE:MENUTASK_SITE + 4] = enc_bl(MENUTASK_SITE, syms['fx_menutask'] & ~1)
    img[KNOB_STABLE] = 3
    img[DIV_SITE:DIV_SITE + 4] = enc_bl(DIV_SITE, syms['fx_div_poll'] & ~1)
    img[LOOP_HEAD:LOOP_HEAD + 4] = enc_bl(LOOP_HEAD, syms['fx_ledloop'] & ~1)
    for x in I2C_DELAYS: img[x:x + 4] = enc_bl(x, syms['fx_i2c_delay'] & ~1)
    img[KNOB_SITE:KNOB_SITE + 4] = enc_bl(KNOB_SITE, syms['fx_knob_pins'] & ~1)
    img[KNOB_SITE + 4:KNOB_SITE + 6] = struct.pack('<H', 0xe000 | ((0x2208 - (KNOB_SITE + 4 + 4)) >> 1))
    img[COL_SITE:COL_SITE + 2] = bytes.fromhex('2000')
    img[COL_SITE + 2:COL_SITE + 6] = enc_bl(COL_SITE + 2, syms['fx_col'] & ~1)
    br = 0x39c8 - (COL_SITE + 6 + 4)
    img[COL_SITE + 6:COL_SITE + 8] = (0xe000 | ((br >> 1) & 0x7ff)).to_bytes(2, 'little')
    for x, (_, f) in LOOP_SITES.items():
        img[x:x + 4] = enc_bl(x, syms[f] & ~1)
    img[SCANBLK:SCANBLK + 4] = enc_bl(SCANBLK, syms['fx_scantick'] & ~1)
    img[SCANBLK + 4:SCANBLK + 6] = struct.pack('<H', 0xe000 | ((0x616a - (SCANBLK + 8)) >> 1))   # b 0x616a
    img[DB_SITE:DB_SITE + 4] = enc_bl(DB_SITE, syms['fx_dbthr'] & ~1)
    img[DB_SITE + 4:DB_SITE + 6] = struct.pack('<H', 0xe000 | ((0x39a0 - (DB_SITE + 8)) >> 1))   # b 0x39a0
    struct.pack_into('<I', img, SYSTICK_VEC, syms['fx_systick'] | 1)
    struct.pack_into('<I', img, 0x0c, syms['fx_hardfault'] | 1)   # v79: HardFault -> record, then stock reset 0x968
    struct.pack_into('<I', img, USBIRQ_VEC, syms['fx_usbirq'] | 1)
    struct.pack_into('<I', img, LEDIRQ_VEC, syms['fx_ledirq'] | 1)
    for x in EP_SITES: img[x:x + 4] = enc_bl(x, syms['fx_ep_send'] & ~1)
    img[AFTERKEY_SITE:AFTERKEY_SITE + 4] = enc_bl(AFTERKEY_SITE, syms['fx_after_key'] & ~1)
    img[SRAND_SITE:SRAND_SITE + 4] = enc_bl(SRAND_SITE, syms['fx_srand'] & ~1)
    for x in REMAP_SITES:
        img[x:x + 4] = enc_bl(x, syms['fx_remap_find'] & ~1)
    img[BOOTCHK_SITE:BOOTCHK_SITE + 4] = enc_bl(BOOTCHK_SITE, syms['fx_bootcheck'] & ~1)
    off = syms['fx_count'] - BLOB_AT
    nfx = blob[off]
    limit = FIRST_MODE + nfx
    assert 0 <= nfx and limit <= MAX_MODES and limit < 0x80
    for x in LIMIT_SITES:            # Fn wrap compares the 0-based mode; saved/host paths compare it 1-based (mode+1)
        img[x] = limit if x == 0x2cb2 else limit + 1
    for x in KEEP_LEVEL:
        struct.pack_into('<H', img, x, 0x46c0)                     # mov r8, r8 (nop)
    print('p8e: brightness / speed kept on Fn and knob mode changes (%d stores)' % len(KEEP_LEVEL))
    assert struct.unpack_from('<I', img, len(img) - 4)[0] == 0xaaaa5555
    diff = [i for i in range(len(img)) if img[i] != stock[i]]
    for lo, hi in DATA_PAGES:
        assert not any(lo <= i < hi for i in diff), 'patch touches runtime data page %#x' % lo
    allowed = ([0x17f6] if 'fx_getdesc' in syms else []) + list(sites) + [KEY_SITE] + init_sites + list(MENU_SITES) + [USB_SITE, DISP_SITE, SYSTICK_VEC, 0x0c,
                                                                                  SCAN_SITE, MENUTASK_SITE, DB_SITE, DB_SITE + 2, SCANBLK, SCANBLK + 2, USBIRQ_VEC, LEDIRQ_VEC] + list(LOOP_SITES) + list(EP_SITES) + [AFTERKEY_SITE, SRAND_SITE] + list(REMAP_SITES) + [BOOTCHK_SITE, RF_SITE, RXLEN_SITE, RXLEN_SITE + 2, SW_BOOT, SW_BOOT + 4, SW_POLL, SW_POLL + 2] + list(FLASHW_SITES)
    assert all(any(x <= i < x + 4 for x in allowed) or i in LIMIT_SITES or any(x <= i < x + 2 for x in KEEP_LEVEL) or i == KNOB_STABLE or DIV_SITE <= i < DIV_SITE + 4 or LOOP_HEAD <= i < LOOP_HEAD + 4 or any(x <= i < x + 4 for x in I2C_DELAYS) or KNOB_SITE <= i < KNOB_SITE + 6 or COL_SITE <= i < COL_SITE + 8 or BLOB_AT <= i < BLOB_AT + len(blob)
               for i in diff)
    # v45: speed settings on out of the box. The stock settings page 0x9000 is part of the image, so every flash put
    # them back to factory values; these are read at boot as if the user had saved them (menu can still turn them off).
    SPEED_DEFAULTS = {0x9008: (0x02, 0x81),      # debounce: stock level 2 -> 0x80|1 "Anında" (eager)
                      0x9067: (0x00, 0xB1),      # SOCD on
                      0x9068: (0x00, 0xC2)}      # fake rapid trigger on, v61: release lock 0.1 ms
    if not a.no_speed_defaults:
        for addr, (old, new) in SPEED_DEFAULTS.items():
            assert img[addr] == old, 'settings byte %#x is %#x, expected %#x' % (addr, img[addr], old)
            img[addr] = new
        print('speed defaults: eager debounce, SOCD, rapid trigger on')
    open(a.out, 'wb').write(img)
    cs = sum(struct.unpack('<%dH' % (len(img) // 2), img)) & 0xffff
    print('user modes %d..%d (%d effects), Fn wrap limit %d; wrapped case %#x, %d init calls, key hook; blob %#x..%#x (%d B)'
          % (FIRST_MODE, limit - 1, nfx, limit, list(sites)[0], len(init_sites), BLOB_AT, BLOB_AT + len(blob), len(blob)))
    print('wrote %s  changed bytes %d  checksum %04x  sha256 %s' % (a.out, len(diff), cs, hashlib.sha256(img).hexdigest()))


if __name__ == '__main__':
    main()
