#!/usr/bin/env python3
"""Run the patched firmware's fx_display in Unicorn, capture LCD SPI traffic, write PNG frames.
usage: emu_screen.py IMAGE ELF OUTDIR"""
import struct, subprocess, sys
sys.path.insert(0, '/home/erdem/aula-f75max/tools')
from emu_fx import Emu
from unicorn import UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR
from PIL import Image

img = open(sys.argv[1], 'rb').read(); outdir = sys.argv[3]
syms = {l.split()[2]: int(l.split()[0], 16) & ~1 for l in subprocess.run(['arm-none-eabi-nm', sys.argv[2]], capture_output=True, text=True).stdout.splitlines() if len(l.split()) == 3}
e = Emu(img); e.boot()
fb = Image.new('RGB', (128, 128), (255, 0, 255))
st = dict(dc=1, cmd=None, args=[], win=[0, 127, 0, 127], x=0, y=0, hi=None, bytes=0)
RTC = [0x00, 0x47, 0x21, 0x08, 0x01, 0x12, 0x26]

def on_write(cpu, access, addr, size, value, _):
    if addr == 0x4004a028 and value & 0x4000: st['dc'] = 0
    elif addr == 0x4004a024 and value & 0x4000: st['dc'] = 1
    elif addr == 0x4001c01c:
        v = value & 0xff; st['bytes'] += 1
        if st['dc'] == 0:
            st['cmd'] = v; st['args'] = []
            if v == 0x2c: st['x'], st['y'], st['hi'] = st['win'][0], st['win'][2], None
        elif st['cmd'] in (0x2a, 0x2b):
            st['args'].append(v)
            if len(st['args']) == 4:
                a = st['args']; lo, hi = a[0] << 8 | a[1], a[2] << 8 | a[3]
                ox, oy = e.b(0x200001d6), e.b(0x200001d7)
                if st['cmd'] == 0x2a: st['win'][0:2] = [lo - ox, hi - ox]
                else: st['win'][2:4] = [lo - oy, hi - oy]
        elif st['cmd'] == 0x2c:
            if st['hi'] is None: st['hi'] = v; return
            p = st['hi'] << 8 | v; st['hi'] = None
            if 0 <= st['x'] < 128 and 0 <= st['y'] < 128:
                fb.putpixel((st['x'], st['y']), (((p >> 11) & 31) * 255 // 31, ((p >> 5) & 63) * 255 // 63, (p & 31) * 255 // 31))
            st['x'] += 1
            if st['x'] > st['win'][1]: st['x'] = st['win'][0]; st['y'] += 1

FLASHW = []
def on_code(cpu, addr, size, _):
    if addr == 0x1eda:                                # stock flash page write: record, do not run
        from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3
        r = [cpu.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
        FLASHW.append((hex(r[0]), bytes(cpu.mem_read(r[1], r[3])).hex(), r[2], r[3])); print('flash write', FLASHW[-1])
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR)); return
    if addr == 0x134d6:                               # RTC read: fake PCF8563 registers
        cpu.mem_write(0x200025fc, bytes(RTC))
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

e.cpu.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=0x40000000, end=0x4007ffff)
e.cpu.hook_add(UC_HOOK_CODE, on_code, begin=0x134d6, end=0x134d8)
e.cpu.hook_add(UC_HOOK_CODE, on_code, begin=0x1eda, end=0x1edc)
UI = 0x20006000
def ms(v=None):
    if v is not None: e.cpu.mem_write(UI + 4, struct.pack('<I', v))
    return struct.unpack('<I', bytes(e.cpu.mem_read(UI + 4, 4)))[0]

e.b(0x20000274, 1); e.b(0x200000b9, 0); e.b(0x200001f9, 0x0c); e.b(0x200001fa, int(sys.argv[4]) if len(sys.argv) > 4 else 1)
e.b(0x2000004d, 0); e.b(0x200000e6, 0); e.b(0x200000f5, 78); e.b(0x20000059, 0); e.b(0x2000017c, 0)
e.b(0x20000152, 9)
from unicorn.arm_const import UC_ARM_REG_R0
shots = []
MENUTASK = syms.get('fx_menutask', 0x107d6)
def disp():
    for _ in range(18):                          # one 8-row strip per call
        e.b(0x20000274, 1); e.call(syms['fx_display'], count=30_000_000)
def ev(x):
    e.cpu.reg_write(UC_ARM_REG_R0, x); e.call(0x107a8)
    for _ in range(3):
        e.call(MENUTASK, count=3_000_000); ms(ms() + 20); disp()
def shot(name):
    disp(); shots.append((name, fb.copy()))
    print('%-16s page %x menu+6..d %s S2 %d OS %d' % (name, e.b(0x200001f9), bytes(e.cpu.mem_read(0x200001fa, 8)).hex(), e.b(0x20000152), e.b(0x2000004d)))
shot('ana ekran'); ms(ms() + 3000)
ev(9); shot('ayarlar-dil')
ev(9); ev(9); ev(9); ev(9); ev(9); ev(9); shot('ayarlar-isik')
ev(12); shot('isik modu'); ev(8); shot('isik +1'); ev(12)
ev(8); ev(12); shot('renk'); ev(8); ev(8); shot('renk +2'); ev(12)
ev(8); ev(12); shot('parlaklik'); ev(8); shot('parlaklik +1'); ev(12)
ev(8); ev(12); shot('hiz'); ev(12)
ev(8); ev(12); shot('ses'); ev(12)
ev(9); ev(9); ev(9); ev(9); ev(9); shot('ayarlar-sistem'); ev(12); shot('sistem'); ev(8); shot('sistem +1'); ev(8); shot('sistem +2'); ev(12); shot('after system')
ev(9); ev(12); ev(9); ev(9); ev(9); ev(9); ev(9); ev(9); shot('ayarlar-dil2'); ev(12); shot('dil'); ev(8); shot('dil +1')
e.b(0x200001f9, 8); e.b(0x20000200, 2); ms(ms()+10); shot('baglanti')
e.b(0x200001f9, 2); e.b(0x200001fb, 7); ms(ms()+10); shot('ayarlar-dil3'); ev(12); shot('dil'); ev(8); shot('dil +1 (EN)'); ev(12); shot('settings EN'); ev(8); ev(12); shot('home EN') if False else None
e.b(0x200001f9, 0x0c); ms(ms()+3000); shot('home EN')
e.b(0x200001fa, 1); e.b(0x20000052, 2)
e.b(0x200001f9, 2); e.b(0x200001fb, 6); e.b(UI + 49, 0); ms(ms()+10); shot('ayarlar-ses'); print('ring', bytes(e.cpu.mem_read(0x200001f4, 16)).hex())
ev(8); shot('ayarlar-dil4'); ev(8); shot('ayarlar-debounce')
e.cpu.mem_write(UI + 82, struct.pack('<H', 1000)); ms(ms()+10); shot('debounce (ms)')
ev(12); shot('debounce duzenle'); ev(9); ev(9); shot('debounce -2'); print('raw 0x20000052 = %#x' % e.b(0x20000052))
ev(9); ev(9); ev(9); shot('debounce aninda')
ev(12); shot('kaydedildi'); ev(9); shot('geri dil'); ev(8); ev(8); shot('socd satiri'); ev(12); shot('socd acik')
ev(8); shot('hizli tetik satiri'); ev(12); shot('hizli tetik acik'); ev(12); shot('hizli tetik kapali')
ev(8); shot('gecikme satiri'); ev(12); shot('test bos')
for o, v in ((144, 812 * 640), (148, 640), (152, 270), (156, 3490)): e.cpu.mem_write(UI + o, struct.pack('<I', v))
for i, v in enumerate((520, 100, 12, 6, 2, 0, 0, 0)): e.cpu.mem_write(UI + 160 + i * 2, struct.pack('<H', v))
e.cpu.mem_write(UI + 82, struct.pack('<H', 610)); ms(ms() + 600); shot('test dolu')
ev(12); shot('test sifirla'); ev(9); shot('test cikis'); ev(8); shot('sag: ana'); ev(9); shot('sol: gecikme')
cols = 6; W_ = 128 * 2 + 8
sheet = Image.new('RGB', (cols * W_, ((len(shots) + cols - 1) // cols) * (128 * 2 + 24)), (40, 40, 44))
from PIL import ImageDraw, ImageFont
dr = ImageDraw.Draw(sheet); fnt = ImageFont.truetype('/usr/share/fonts/apple-fonts/SF-Pro-Text-Regular.otf', 13)
for i, (n, im) in enumerate(shots):
    x, y = (i % cols) * W_ + 4, (i // cols) * (128 * 2 + 24)
    dr.text((x, y + 3), n, font=fnt, fill=(230, 230, 230)); sheet.paste(im.resize((256, 256), Image.NEAREST), (x, y + 20))
sheet.save(outdir + '/menu_sheet.png')
# v19: clock page (strip drawing) + minute change + mode popup
shots.clear(); e.b(0x200001f9, 1); ms(ms() + 10); shot('saat'); RTC[1] = 0x48; ms(ms() + 61000); shot('dakika')
e.b(0x20000152, 3); ms(ms() + 10); shot('mod popup'); ms(ms() + 2000); shot('popup bitti')
row = Image.new('RGB', (len(shots) * 264, 280), (40, 40, 44)); dr = ImageDraw.Draw(row)
for i, (n, im) in enumerate(shots):
    dr.text((i * 264 + 4, 3), n, font=fnt, fill=(230, 230, 230)); row.paste(im.resize((256, 256), Image.NEAREST), (i * 264 + 4, 20))
row.save(outdir + '/clock_sheet.png')
