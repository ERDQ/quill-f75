"""embedhot.py PATCHDIR IMAGE : puts the RAM blocks (built for this image by buildhot.py) at HOT_SRC (ui.c) of IMAGE: hot.bin and, s13 on,
right behind it t16.bin, s14 on t16l.bin (16 kHz with lights), each with a header (magic, length, entry, tick, sum)"""
import sys, os, re, struct, subprocess, hashlib
D, I = sys.argv[1:3]; img = bytearray(open(I, 'rb').read())
AT = int(re.search(r'#define HOT_SRC (0x[0-9a-f]+)u', open(D + '/ui.c').read()).group(1), 16)
def block(elf, binf, entry, tick):
    b = open(D + '/' + binf, 'rb').read(); b += bytes(-len(b) % 4); assert len(b) <= 0x1200
    sy = {p[2]: int(p[0], 16) for p in (l.split() for l in subprocess.run(['arm-none-eabi-nm', D + '/' + elf], capture_output=True, text=True).stdout.splitlines()) if len(p) == 3}
    return struct.pack('<8I', 0x484f5432, len(b), sy[entry] & ~1, sy[tick] & ~1, sum(struct.unpack('<%dI' % (len(b) // 4), b)) & 0xffffffff, 0, 0, 0) + b
b = block('hot.elf', 'hot.bin', 'hot_scan', 'hot_tick')
if os.path.exists(D + '/t16.c'): b += block('t16.elf', 't16.bin', 't16_main', 't16_tick')
if os.path.exists(D + '/t16l.S'): b += block('t16.elf', 't16l.bin', 't16_lst', 't16_ltick')
assert AT + len(b) <= 0x3e000 and img[AT:AT + len(b)] == b'\xff' * len(b), 'space at %#x not free (%d B)' % (AT, len(b))
img[AT:AT + len(b)] = b; open(I, 'wb').write(img); open(D + '/f75max_fx.bin', 'wb').write(img)
print('embedded %d B (%#x..%#x), sha256 %s' % (len(b), AT, AT + len(b), hashlib.sha256(img).hexdigest()[:16]))
