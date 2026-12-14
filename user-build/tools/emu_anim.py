#!/usr/bin/env python3
"""v108 anim test: runs fx_display / fx_menutask in Unicorn with a model of the LCD (ST7735S: 162-line memory,
window offsets, VSCRDEF/VSCSAD scroll, NORON) and of SPI0 (8/16-bit frames, 8-deep RX FIFO, loopback).
Every scroll register write is a frame: each screen row must show the old page, the gap or a new-page row that is
already drawn, exactly as the slide geometry says. Ends with a full redraw that must match the slide's last frame.
usage: emu_anim.py IMAGE ELF [OUTDIR]   (no device access)"""
import struct, subprocess, sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__))))
from emu_fx import Emu
from unicorn import UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0

img = open(sys.argv[1], 'rb').read()
syms = {l.split()[2]: int(l.split()[0], 16) & ~1 for l in subprocess.run(['arm-none-eabi-nm', sys.argv[2]], capture_output=True, text=True).stdout.splitlines() if len(l.split()) == 3}
outdir = sys.argv[3] if len(sys.argv) > 3 else None
e = Emu(img); e.boot()
UI, AN = 0x20006000, 0x20004500
LINES = 162
gram = [[0] * 132 for _ in range(LINES)]            # raw controller memory: 132 columns x 162 lines (screen = cols 2..129)
lcd = dict(dc=1, cmd=None, args=[], win=[0, 127, 0, 127], x=0, y=0, hi=None, ssa=0, scroll=False, vscrdef=None)
spi = dict(rx=[], ovf=0, words16=0, bytes8=0, loop=0)
frames = []                                         # (ssa, screen rows)
FAIL = []
NI = [0]

def screen():
    rows = []
    for y in range(128):
        a = ((y + 1 - lcd['ssa']) % LINES) if lcd['scroll'] else y + 1
        rows.append(tuple(gram[a][2:130]))
    return rows

def lcd_byte(v):
    if lcd['dc'] == 0:
        lcd['cmd'] = v; lcd['args'] = []
        if v == 0x2c: lcd['x'], lcd['y'], lcd['hi'] = lcd['win'][0], lcd['win'][2], None
        if v == 0x13: lcd['scroll'] = False; lcd['ssa'] = 0
        return
    c = lcd['cmd']
    if c in (0x2a, 0x2b):
        lcd['args'].append(v)
        if len(lcd['args']) == 4:
            a = lcd['args']; lo, hi = a[0] << 8 | a[1], a[2] << 8 | a[3]
            if c == 0x2a: lcd['win'][0:2] = [lo, hi]
            else: lcd['win'][2:4] = [lo, hi]                     # address rows (logical + 1)
    elif c == 0x33:
        lcd['args'].append(v)
        if len(lcd['args']) == 6:
            a = lcd['args']; lcd['vscrdef'] = (a[0] << 8 | a[1], a[2] << 8 | a[3], a[4] << 8 | a[5])
            if lcd['vscrdef'] != (0, LINES, 0): FAIL.append('VSCRDEF %s' % (lcd['vscrdef'],))
    elif c == 0x37:
        lcd['args'].append(v)
        if len(lcd['args']) == 2:
            lcd['ssa'] = lcd['args'][0] << 8 | lcd['args'][1]; lcd['scroll'] = True
            if lcd['vscrdef'] is None: FAIL.append('VSCSAD before VSCRDEF')
            frames.append((lcd['ssa'], screen(), NI[0]))
    elif c == 0x2c:
        if lcd['hi'] is None: lcd['hi'] = v; return
        p = lcd['hi'] << 8 | v; lcd['hi'] = None
        if 0 <= lcd['x'] < 132 and 0 <= lcd['y'] < LINES: gram[lcd['y']][lcd['x']] = p
        elif 'pixel outside memory' not in FAIL: FAIL.append('pixel outside memory')
        lcd['x'] += 1
        if lcd['x'] > lcd['win'][1]: lcd['x'] = lcd['win'][0]; lcd['y'] += 1

def ctrl0(): return struct.unpack('<I', bytes(e.cpu.mem_read(0x4001c000, 4)))[0]
def on_write(cpu, acc, addr, size, value, _):
    if addr == 0x4004a028 and value & 0x4000: lcd['dc'] = 0
    elif addr == 0x4004a024 and value & 0x4000: lcd['dc'] = 1
    elif addr == 0x4001c01c:
        c = ctrl0(); dl = ((c >> 8) & 15) + 1
        v = value & ((1 << dl) - 1)
        if c & 2: spi['loop'] += 1; echo = v
        else:
            if dl == 16: lcd_byte(v >> 8); lcd_byte(v & 0xff); spi['words16'] += 1
            elif dl == 8: lcd_byte(v); spi['bytes8'] += 1
            else:
                if 'SPI data length %d' % dl not in FAIL: FAIL.append('SPI data length %d' % dl)
            echo = 0
        if len(spi['rx']) >= 8: spi['ovf'] += 1
        else: spi['rx'].append(echo)
def on_read(cpu, acc, addr, size, value, _):
    if addr == 0x4001c01c:
        v = spi['rx'].pop(0) if spi['rx'] else 0
        cpu.mem_write(0x4001c01c, struct.pack('<I', v))
    elif addr == 0x4001c00c:
        busy = 0x10 if BUSY16 and ((ctrl0() >> 8) & 15) == 15 else 0   # what-if: BUSY never clears in 16-bit mode
        cpu.mem_write(0x4001c00c, struct.pack('<I', 1 | busy | (4 if not spi['rx'] else 0) | (8 if len(spi['rx']) >= 8 else 0)))
def on_code(cpu, addr, size, _):
    NI[0] += 1
    if NI[0] % 20000 == 0:                          # ~0.5 ms of a 48 MHz M0: one SysTick
        m = struct.unpack('<I', bytes(cpu.mem_read(UI + 4, 4)))[0]; cpu.mem_write(UI + 4, struct.pack('<I', m + 1))
    if addr in (0x134d6, 0x1eda):                   # RTC read / flash page write: skip
        if addr == 0x1eda: FLASHW.append(cpu.reg_read(UC_ARM_REG_R0))
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
FLASHW = []
BUSY16 = os.environ.get('EMU_BUSY16') == '1'
e.cpu.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=0x40000000, end=0x4007ffff)
e.cpu.hook_add(UC_HOOK_MEM_READ, on_read, begin=0x4001c000, end=0x4001c040)
e.cpu.hook_add(UC_HOOK_CODE, on_code)
POOLW = []                                          # v108c: writes to the strip pack's RAM (0x20003000..0x200044ff)
def on_pool(cpu, acc, addr, size, value, _):        # and below it, up to the stock stack top 0x20002d60
    if addr < 0x20003000 or not (an(4) and an(13)):
        if len(POOLW) < 5: POOLW.append('%#x by pc %#x' % (addr, cpu.reg_read(UC_ARM_REG_PC)))
e.cpu.hook_add(UC_HOOK_MEM_WRITE, on_pool, begin=0x20002d60, end=0x200044ff)
e.cpu.mem_write(0xe000e014, struct.pack('<I', 23999))
e.cpu.mem_write(0x4001c000, struct.pack('<I', 0x701))   # SPI0 as stock init leaves it: on, 8-bit frames

def ms(v=None):
    if v is not None: e.cpu.mem_write(UI + 4, struct.pack('<I', v))
    return struct.unpack('<I', bytes(e.cpu.mem_read(UI + 4, 4)))[0]
def an(off, n=1, fmt='B'): return struct.unpack_from('<' + fmt, bytes(e.cpu.mem_read(AN + off, struct.calcsize(fmt))))[0]
e.b(0x20000274, 1); e.b(0x200000b9, 0); e.b(0x200001f9, 0x0c); e.b(0x200001fa, 1)
e.b(0x200001d6, 2); e.b(0x200001d7, 1)               # window offsets as the stock LCD init sets them on this panel
e.b(0x2000004d, 0); e.b(0x200000e6, 0); e.b(0x200000f5, 78); e.b(0x20000059, 0); e.b(0x2000017c, 0); e.b(0x20000152, 9)

ST = UI + 0x64                                      # UI->strips
HF = [0]
def disp(n=1):
    for _ in range(n):
        e.b(0x20000274, 1); e.call(syms['fx_display'], count=80_000_000)
        f = an(36, fmt='I')
        if an(13) and f != HF[0]: frames.append((('h', an(16, fmt='h')), screen(), NI[0]))   # a sideways frame
        HF[0] = f
        ms(ms() + 4)                                # ~2 ms of other main-loop work between calls
def ev(x):
    e.cpu.reg_write(UC_ARM_REG_R0, x); e.call(0x107a8)
    for _ in range(3):
        e.call(syms['fx_menutask'], count=5_000_000); ms(ms() + 20); disp()
def idle():
    for _ in range(600):
        disp()
        if not an(4) and struct.unpack('<H', bytes(e.cpu.mem_read(ST, 2)))[0] == 0: return
    FAIL.append('screen never settled')

def check(name, want_dir, action):
    """do action (page change), run until the slide ends, check every frame"""
    idle(); del frames[:]
    old = screen(); t0 = ms(); n_before = an(28, fmt='I')
    action(); idle(); disp(3)
    new = screen()
    if an(28, fmt='I') == n_before or not frames: FAIL.append('%s: no slide' % name); return new
    d = an(5)
    if d != want_dir: FAIL.append('%s: direction %d, want %d' % (name, d, want_dir))
    bad = 0; ks = []
    if isinstance(frames[0][0], tuple):            # sideways: new page covers s columns at the right (1) / left (2)
        for (_, k), rows, _ in frames:
            ks.append(k)
            for y in range(128):
                want = old[y][:128 - k] + new[y][:k] if d == 1 else new[y][128 - k:] + old[y][k:]
                if rows[y] != want: bad += 1
        LAST = 128
    else: LAST = LINES
    for ssa, rows, _ in (frames if LAST == LINES else ()):
        k = (LINES - ssa) % LINES if d == 1 else ssa
        if ssa == 0: k = LINES if ks else 0
        ks.append(k)
        for y in range(128):
            if d == 1:
                L = y + k
                want = old[L] if L < 128 else None if L < LINES else new[L - LINES]
            else:
                if y >= k: want = old[y - k]
                else:
                    L = y - k + LINES
                    want = None if L >= 128 else new[L]
            if want is None:
                if len(set(rows[y])) != 1: bad += 1
            elif rows[y] != want: bad += 1
    if bad: FAIL.append('%s: %d wrong rows over %d frames' % (name, bad, len(frames)))
    if new == old: FAIL.append('%s: page did not change' % name)
    if any(b < a for a, b in zip(ks, ks[1:])): FAIL.append('%s: k went backwards' % name)
    if ks[-1] != LAST: FAIL.append('%s: ended at k %d' % (name, ks[-1]))
    print('%-34s dir %d  frames %3d  slide %4.0f ms  draw work %5d us  longest slice %5d us  16-bit %d%s'
          % (name, d, len(frames), (ms() - t0) / 2, an(52, fmt='I'), an(44, fmt='I'), an(7),
             '  pack: %d B, strips unpacked %d, composed %d' % (an(128, fmt='H'), an(132, fmt='H'), an(134, fmt='H')) if isinstance(frames[0][0], tuple) else ''))
    if isinstance(frames[0][0], tuple) and an(7) != 1 and an(132, fmt='H') < 16 * (len(frames) - 2):
        FAIL.append('%s: frames did not come from the packed page' % name)
    if outdir:
        from PIL import Image
        pick = [frames[int(i * (len(frames) - 1) / 7)][1] for i in range(8)]
        im = Image.new('RGB', (8 * 132, 128), (255, 0, 255))
        for j, rows in enumerate(pick):
            for y, r in enumerate(rows):
                for x, p in enumerate(r):
                    im.putpixel((j * 132 + x, y), (((p >> 11) & 31) * 255 // 31, ((p >> 5) & 63) * 255 // 63, (p & 31) * 255 // 31))
        im.resize((im.width * 2, 256), Image.NEAREST).save(os.path.join(outdir, name.replace(' ', '_') + '.png'))
    return new

def redraw():                                       # what the page looks like drawn the plain way
    e.cpu.mem_write(ST, struct.pack('<H', 0xffff)); idle(); return screen()

def go(page, code):                                 # page change as the stock menu makes it, after knob event code
    pos = e.b(UI + 0x6e); e.b(UI + 0x66 + ((pos - 1) & 7), code); e.b(0x200001f9, page); ms(ms() + 10)

for STYLE, cfg in (('sideways', 0xff), ('up-down', 0xb0)):
    e.cpu.mem_write(0x906c, bytes([cfg]))
    print('--- ' + STYLE); del frames[:]
    for _ in range(40): disp()
    if frames: FAIL.append('slide on the first draw')
    ms(ms() + 3000)
    w0, l0 = spi['words16'], spi['loop']
    check(STYLE + ' ' + 'home -> settings', 2, lambda: ev(9))
    if os.environ.get('EMU_QUICK'):
        e.cpu.mem_write(AN + 10, b'\x00'); n = check(STYLE + ' ' + 'settings -> effect (16-bit)', 1, lambda: go(3, 12))
        print('frames (k, emu ms):', [(f[0][1], round(f[2] / 40000, 1)) for f in frames]); break
    if STYLE == 'sideways':                         # v108b: byte path and no loopback test unless asked for
        if an(7) != 0 or spi['words16'] != w0 or spi['loop'] != l0: FAIL.append('16-bit path or self-test ran by default')
        e.cpu.mem_write(AN + 10, b'\x00')             # anim.py 8bit off: try 16-bit from the next page change
    del frames[:]
    for _ in range(3): ev(9)
    idle()
    if frames: FAIL.append('moving between rows slid')
    n = check(STYLE + ' ' + 'settings -> effect', 1, lambda: go(3, 12))
    print('16-bit self-test %d (1 = ok), loopback words %d' % (an(7), spi['loop']))
    if an(7) != 1: FAIL.append('16-bit self-test did not pass in the model')
    if redraw() != n: FAIL.append('effect: picture after the slide differs from a plain redraw')
    del frames[:]; e.cpu.mem_write(ST, struct.pack('<H', 0x0003)); idle()
    if frames: FAIL.append('a partial redraw on the same page slid')
    n = check(STYLE + ' ' + 'effect -> settings', 2, lambda: go(2, 12))
    if redraw() != n: FAIL.append('settings: picture after the slide differs from a plain redraw')
    check(STYLE + ' ' + 'knob right -> bright', 1, lambda: go(5, 8))
    check(STYLE + ' ' + 'knob left -> settings', 2, lambda: go(2, 9))
    e.cpu.mem_write(AN + 10, b'\x01')                   # no16: byte path
    w0 = spi['words16']; s0 = an(88, fmt='I'); f0 = len(FAIL)
    n = check(STYLE + ' ' + '8-bit SPI -> colour', 1, lambda: go(4, 12))
    if spi['words16'] != w0: FAIL.append('no16 set but 16-bit frames were sent')
    if STYLE == 'sideways' and an(88, fmt='I') != s0: FAIL.append('v108c: sideways colour slide given up (60 ms)')
    if an(88, fmt='I') != s0:                       # v108b: a frame ran past 60 ms here: given up, plain draw finishes
        del FAIL[f0:]
        print('  (frame over the 60 ms budget: slide given up, page drawn the plain way)')
        if STYLE != 'sideways': FAIL.append('up-down slide given up')
        if n != redraw(): FAIL.append('given-up slide: picture differs from a plain redraw')
        idle(); n0 = an(28, fmt='I'); go(2, 12); idle(); go(4, 12); idle()
        if an(28, fmt='I') != n0: FAIL.append('sideways slide started inside the 20 s pause')
        e.cpu.mem_write(AN + 92, struct.pack('<I', 0))   # pause over
    e.cpu.mem_write(AN + 10, b'\x00')
    check(STYLE + ' ' + '16-bit -> settings', 2, lambda: go(2, 12))
    check(STYLE + ' ' + 'slide to clock', 2, lambda: go(1, 12))
    # tools/anim.py demo: the same page slides in again (1.6 s)
    for d in (1, 2):
        idle(); del frames[:]; n0 = an(28, fmt='I'); t0 = ms()
        e.cpu.mem_write(AN + 9, bytes([d])); e.b(UI + 0x11, 0x80); idle(); disp(3)
        print('demo %s %s: frames %d, %.0f ms' % (STYLE, 'up' if d == 1 else 'down', len(frames), (ms() - t0) / 2))
        if an(28, fmt='I') != n0 + 1 or len(frames) < (10 if STYLE == 'sideways' else 50) or frames[-1][0] not in (0, ('h', 128)): FAIL.append('demo %d did not slide to the end' % d)
        if screen() != redraw(): FAIL.append('demo %d: final picture differs from a plain redraw' % d)
    # page change while a slide runs: the second change must win and the screen must end clean
    idle(); a0 = an(32, fmt='I'); go(3, 12); disp(4); k_mid = an(16, fmt='h'); go(2, 12); idle(); disp(5)
    print('page change mid-slide (at k %d): slides started %d, aborts %d' % (k_mid, an(28, fmt='I'), an(32, fmt='I') - a0))
    fin = screen()
    if fin != redraw(): FAIL.append('mid-slide change: final picture differs from a plain redraw')
    if lcd['scroll'] and lcd['ssa'] != 0: FAIL.append('screen left scrolled')
    # stock screen (GIF on home) takes over in the middle of a slide
    go(3, 12); disp(3); go(0x0c, 9); idle(); disp(10)
    print('stock screen mid-slide: scroll %s, start line %d, aborts %d' % (lcd['scroll'], lcd['ssa'], an(32, fmt='I') - a0))
    if lcd['scroll'] and lcd['ssa'] != 0: FAIL.append('stock screen came back on a scrolled display')
# v108b: a reset (watchdog, fault) in the middle of a slide: noted at boot, slides stop until turned on again
idle(); n0 = an(28, fmt='I'); go(3, 12); disp(3)
if not an(4): FAIL.append('reset test: no slide running')
e.call(syms['fx_rs_boot']); lcd['scroll'] = False; lcd['ssa'] = 0   # the stock boot sets the LCD up again
mid, st_at, on_at, stop = an(76, fmt='I'), an(80), an(83), an(15)
print('reset mid-slide: noted %d, stage %#x, slide was on %d, slides stopped %d, 16-bit off %d' % (mid, st_at, on_at, stop, an(10)))
if mid != 1 or on_at != 1 or stop != 1 or an(10) != 1 or an(4) or an(14): FAIL.append('reset mid-slide not noted / not stopped')
e.b(0x20000274, 1); e.cpu.mem_write(ST, struct.pack('<H', 0xffff)); idle()
n1 = an(28, fmt='I'); go(2, 12); idle(); go(5, 8); idle()
if an(28, fmt='I') != n1: FAIL.append('slides ran although stopped after a reset')
e.cpu.mem_write(AN + 15, b'\x00')                 # anim.py on
check('after reset, turned on again: -> settings', 2, lambda: go(2, 9))
e.call(syms['fx_rs_boot'])
if an(76, fmt='I') != 1: FAIL.append('a reset between slides was counted as mid-slide')
print('writes to the pack RAM outside a sideways slide: %d' % len(POOLW), *POOLW)
if POOLW: FAIL.append('pack RAM written outside a slide')
if an(96 + 40, fmt='B'): FAIL.append('fast pixel output switched itself off')
print('SPI RX overflows: %d, 16-bit words %d, 8-bit bytes %d' % (spi['ovf'], spi['words16'], spi['bytes8']))
if spi['ovf']: FAIL.append('SPI RX FIFO overflow')
print('OK' if not FAIL else 'FAIL', *FAIL, sep='\n  ')
sys.exit(1 if FAIL else 0)
