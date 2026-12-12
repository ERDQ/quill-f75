"""Render every user mode of the mods image (emulator) into GIFs + one contact sheet.
usage: venv/bin/python -I tools/mods_preview.py mods_build mods_preview"""
import os, sys
src = os.path.abspath(sys.argv[1]); outd = os.path.abspath(sys.argv[2])
code = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'patch', 'verify_all.py')).read()
head = code.split("ok = True; rows = []")[0].replace("os.path.dirname(os.path.abspath(__file__))", repr(src))
head = head.replace("os.path.join(HERE, 'f75max_fx.bin')", "os.path.join(HERE, 'f75max_fx_mods.bin')")
head = head.replace("self.cpu.hook_add(UC_HOOK_CODE, self._cnt)", "pass")
g = {'__name__': 'mp'}; exec(head, g)
from PIL import Image, ImageDraw
names_src = open(os.path.join(src, 'ui.c')).read()
import re
blk = names_src.split('static const char *const MODE_NAME[] = {')[1].split('};')[0]
names = re.findall(r'"([^"]+)"', blk)
N, CELL = 60, 14
sheet_rows = []
for mode in range(1, 80):
    e = g['setup'](g['img'], mode); e.b(g['SET'] + 0, 8)      # colour 8 = rainbow / own colours
    keys = {f: k for f, k in zip(range(4, N, 7), [0x30, 0x52, 0x23, 0x11, 0x40, 0x15, 0x33, 0x2a])}
    fr, _ = g['frames'](e, N, keys)
    imgs = []
    for r, gg, b in fr:
        im = Image.new('RGB', (21 * CELL + 2, 6 * CELL + 2), (12, 12, 14)); d = ImageDraw.Draw(im)
        for i in range(126):
            y, x = divmod(i, 21)
            d.rounded_rectangle((1 + x * CELL + 1, 1 + y * CELL + 1, x * CELL + CELL - 1, y * CELL + CELL - 1), 2,
                                fill=(r[i], gg[i], b[i]))
        imgs.append(im)
    nm = names[mode] if mode < len(names) else str(mode)
    safe = re.sub(r'[^A-Za-z0-9]+', '_', nm.encode('ascii', 'ignore').decode()) or 'mode'
    imgs[0].save(os.path.join(outd, '%02d_%s.gif' % (mode, safe)), save_all=True, append_images=imgs[1:], duration=40, loop=0)
    sheet_rows.append((mode, nm, [imgs[k] for k in (0, 15, 30, 45)]))
    print(mode, nm, flush=True)
w = sheet_rows[0][2][0].width; h = sheet_rows[0][2][0].height
sheet = Image.new('RGB', (180 + 4 * (w + 6), len(sheet_rows) * (h + 6)), (30, 30, 34)); d = ImageDraw.Draw(sheet)
for j, (m, nm, ims) in enumerate(sheet_rows):
    d.text((6, j * (h + 6) + h // 2 - 6), '%2d %s' % (m, nm), fill=(230, 230, 230))
    for k, im in enumerate(ims): sheet.paste(im, (180 + k * (w + 6), j * (h + 6)))
sheet.save(os.path.join(outd, 'sheet.png'))
