"""buildhot.py PATCHDIR IMAGE : hot.c -> hot.bin linked at 0x20003000; prints size and entry
s13 on: the 16 kHz tick is a block of its own, t16.c -> t16.bin, linked at the same place
s14 on: with it t16l.S (the tick with lights), its section .led linked at 0x20004800 -> t16l.bin"""
import sys, os, struct, subprocess
D, IMG = os.path.abspath(sys.argv[1]), sys.argv[2]
img = open(IMG, 'rb').read(); st = open(os.path.join(D, '..', 'stock-v1.10.bin'), 'rb').read()
CHK = [0x40, 0x80, 0x1000, 0x2f40, 0x6200, 0xd9c0, 0x13c90, 0x1a040]
pages = [(0x7000, 0x7400), (0x8000, 0x8800), (0x9000, 0xb000)]
assert not any(lo <= a < hi for a in CHK for lo, hi in pages)
W = lambda b, a: struct.unpack_from('<I', b, a)[0]
with open(D + '/hot_tab.h', 'w') as f:
    f.write('static const uint8_t HK[120] = {%s};\n' % ','.join(str(v) for v in st[0x13c88:0x13c88 + 120]))
    fx = {p[2]: int(p[0], 16) for p in (l.split() for l in subprocess.run(['arm-none-eabi-nm', D + '/fx.elf'], capture_output=True, text=True).stdout.splitlines()) if len(p) == 3}
    f.write('#define HCOLBIT %#xu   /* flash: read as the settle delay, keeps flash awake during the scan */\n' % fx['COLBIT'])
    f.write('#define H4964 %#xu\n' % W(st, 0x4964))
    # s13: four flash words 32 bytes apart whose xor the 16 kHz tick checks before it returns
    FL = 0x2f40; assert not any(lo <= FL + o < hi for o in (0, 32, 64, 96) for lo, hi in pages)
    w4 = [W(img, FL + o) for o in (0, 32, 64, 96)]; x4 = w4[0] ^ w4[1] ^ w4[2] ^ w4[3]; assert len(set(w4)) == 4 and x4 not in (0, 0xffffffff)
    open(D + '/t16_fl.h', 'w').write('#define T16_FL %#x\n#define T16_FLX %#x\n' % (FL, x4))   # for t16.S
    f.write('static const uint32_t HCHK[8][2] = {%s};\n' % ','.join('{%#xu,%#xu}' % (a, W(img, a)) for a in CHK))
def build(src, elf, out, ents, limit, led=None):
    """one RAM block linked at 0x20003000, checked: no interrupt mask change, no call through a register"""
    subprocess.run(['arm-none-eabi-gcc', '-mcpu=cortex-m0', '-mthumb', '-Os', '-ffreestanding', '-nostdlib', '-fno-pic', '-w',
        '-ffunction-sections', '-fdata-sections', '-fno-jump-tables', '-Wl,--gc-sections', '-Wl,-Ttext=0x20003000', '-Wl,-e,' + ents[0], '-Wl,-u,' + ents[1],
        *(['-Wl,--section-start=.led=%#x' % led[1], '-Wl,-u,' + led[2]] if led else []),
        '-o', D + '/' + elf, *src.split(), '-lgcc'], cwd=D, check=True)
    subprocess.run(['arm-none-eabi-objcopy', '-O', 'binary', *(['-R', '.led'] if led else []), D + '/' + elf, D + '/' + out], check=True)
    if led:
        subprocess.run(['arm-none-eabi-objcopy', '-O', 'binary', '-j', '.led', D + '/' + elf, D + '/' + led[0]], check=True)
        n = len(open(D + '/' + led[0], 'rb').read()); assert 0 < n <= led[3], '%s: %d of %d' % (led[0], n, led[3]); print('%s %d B at %#x' % (led[0], n, led[1]))
    sy = {p[2]: int(p[0], 16) for p in (l.split() for l in subprocess.run(['arm-none-eabi-nm', D + '/' + elf], capture_output=True, text=True).stdout.splitlines()) if len(p) == 3}
    dis = subprocess.run(['arm-none-eabi-objdump', '-d', D + '/' + elf], capture_output=True, text=True).stdout
    assert 'cpsie' not in dis and 'cpsid' not in dis and 'msr' not in dis, 'interrupt mask touched in the RAM block'
    blx = [l for l in dis.splitlines() if 'blx' in l]; assert not blx, blx
    b = open(D + '/' + out, 'rb').read(); assert len(b) <= limit, '%s too big: %d of %d' % (out, len(b), limit)
    print('%s %d B, entry %#x tick %#x, symbols: %s' % (out, len(b), sy[ents[0]] & ~1, sy[ents[1]] & ~1, sorted(n for n in sy if not n.startswith('__'))))
build('hot.c', 'hot.elf', 'hot.bin', ('hot_scan', 'hot_tick'), 0x1200)
L = os.path.exists(D + '/t16l.S')                        # s14: lights at 16 kHz
if os.path.exists(D + '/t16.c'): build('t16.c' + (' t16.S' if os.path.exists(D + '/t16.S') else '') + (' t16l.S' if L else ''), 't16.elf', 't16.bin', ('t16_main', 't16_tick'), 0x1200,
    ('t16l.bin', 0x20004800, 't16_ltick', 0x700) if L else None)      # s13: the 16 kHz block
