"""One PNG card per mode from the preview GIFs: title, big keyboard frame, 4 small frames."""
import os, re, sys, glob
from PIL import Image, ImageDraw, ImageFont, ImageSequence
d = sys.argv[1]; out = os.path.join(d, 'resimler')
FB = ImageFont.truetype('/usr/share/fonts/noto/NotoSans-Bold.ttf', 34)
FR = ImageFont.truetype('/usr/share/fonts/noto/NotoSans-Regular.ttf', 18)
names = re.findall(r'"([^"]+)"', open(sys.argv[2]).read().split('static const char *const MODE_NAME[] = {')[1].split('};')[0])
for g in sorted(glob.glob(os.path.join(d, '[0-9][0-9]_*.gif'))):
    m = int(os.path.basename(g)[:2]); fr = [f.convert('RGB') for f in ImageSequence.Iterator(Image.open(g))]
    big = fr[len(fr) // 2].resize((fr[0].width * 3, fr[0].height * 3), Image.NEAREST)
    W = big.width + 80; small = [fr[k].resize((fr[0].width * 3 // 4 * 1, fr[0].height * 3 // 4), Image.NEAREST) for k in (0, len(fr) // 4, len(fr) // 2, len(fr) * 3 // 4)]
    H = 110 + big.height + 40 + small[0].height + 50
    card = Image.new('RGB', (W, H), (18, 18, 22)); dr = ImageDraw.Draw(card)
    dr.text((40, 28), '%d  %s' % (m, names[m] if m < len(names) else ''), font=FB, fill=(240, 240, 240))
    dr.text((40, 74), 'Fn ile mod %d · önizleme (emülatör)' % m, font=FR, fill=(140, 140, 150))
    card.paste(big, (40, 110))
    y = 110 + big.height + 30; dr.text((40, y - 4), 'zaman içinde:', font=FR, fill=(140, 140, 150)); y += 26
    gap = (big.width - 4 * small[0].width) // 3
    for k, s in enumerate(small): card.paste(s, (40 + k * (s.width + gap), y))
    card.save(os.path.join(out, os.path.basename(g)[:-4] + '.png'))
print(len(os.listdir(out)))
