#!/usr/bin/env python3
"""aula_music: now playing on the Aula F75 Max (custom firmware v61+, cable).

Reads one JSON line per change on stdin (Quickshell's Navidrome player writes them):
    {"active": true, "title": "...", "artist": "...", "pos": 12.3, "len": 215, "paused": false,
     "cover": "http://.../getCoverArt?...", "bar": true, "color": true}
and keeps the keyboard in step:
  - screen: cover (64x64, 16 colours), title, artist, progress, time left (04 E5 11..14)
  - F1..F12: progress bar in the cover's colour (flag 2)
  - backlight colour = the cover's main colour (04 E2), once per track, when "color" is true
{"active": false} (or EOF) clears it. The firmware counts the position on by itself, so a refresh every few
seconds is enough. Needs Pillow: run it with ~/aula-f75max/venv/bin/python."""
import io, json, os, select, sys, time, urllib.request
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader

_ld = SourceFileLoader("aula_rgb", os.path.expanduser("~/.local/bin/aula-rgb"))
A = module_from_spec(spec_from_loader("aula_rgb", _ld)); _ld.exec_module(A)
from PIL import Image

REFRESH = 3.0
log = lambda *a: print(*a, file=sys.stderr, flush=True)


def rgb565(r, g, b):
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def cover_data(url):
    """64x64 4-bit image + RGB565 palette + accent colour, or None"""
    try:
        with urllib.request.urlopen(url, timeout=8) as f:
            im = Image.open(io.BytesIO(f.read())).convert("RGB")
    except Exception as e:
        log("cover:", e); return None
    small = im.resize((64, 64), Image.LANCZOS)
    q = small.quantize(colors=16, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG)
    pal = (q.getpalette() or [])[:48]
    pal += [0] * (48 - len(pal))
    px = q.tobytes()
    pix = bytes((px[i] & 15) << 4 | (px[i + 1] & 15) for i in range(0, 4096, 2))
    pal565 = b"".join(rgb565(pal[i], pal[i + 1], pal[i + 2]).to_bytes(2, "little") for i in range(0, 48, 3))
    return pix, pal565, accent(im)


def accent(im):
    """the most visible vivid colour: big and saturated wins, then pushed to full brightness"""
    import colorsys
    q = im.resize((48, 48)).quantize(colors=8, method=Image.Quantize.MEDIANCUT)
    pal = q.getpalette()
    best, score = (110, 231, 183), -1
    for n, i in q.getcolors():
        r, g, b = pal[i * 3:i * 3 + 3]
        h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
        sc = n * (s ** 1.5) * (0.3 + v)
        if v > 0.15 and sc > score:
            score, best = sc, (r, g, b)
    h, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in best))
    if s < 0.15:
        return (255, 255, 255)                                # grey cover: white
    r, g, b = colorsys.hsv_to_rgb(h, max(s, 0.6), 1.0)
    return (int(r * 255), int(g * 255), int(b * 255))


class Kb:
    def __init__(self):
        self.ok = True              # firmware answers 04 E5
        self.retry_at = 0
        self.enabled = True         # v65: Settings > Music on the keyboard (reply byte 10 = 2, byte 11 = on)
        self.coloured = False       # the last send() really set the backlight colour

    def _xfer(self, w, sub, a5=0, data=b""):
        pk = bytearray(64); pk[0] = 4; pk[1] = 0xE5; pk[4] = sub; pk[5] = a5; pk[8:8 + len(data)] = data[:56]
        for _ in range(4):                 # the main loop answers it (up to ~100 ms while the screen redraws):
            w.set(list(pk))                # wait for the reply instead of sending again, which would restart it
            end = time.monotonic() + 0.25
            while time.monotonic() < end:
                r = w.get()
                if r[1] == 0xE5 and r[8:10] == b"MU":
                    if r[10] >= 2:
                        self.enabled = bool(r[11])
                    return True
                time.sleep(0.003)
        return False

    def send(self, packets, colour=None):
        """packets: list of (sub, a5, data). Returns False when the keyboard is not there / too old."""
        if A.flashing() or time.monotonic() < self.retry_at:
            return False
        node = A.wired_node()
        if not node:
            return False
        try:
            w = A.Wired(node)
        except OSError:
            return False
        try:
            for p in packets:
                if not self._xfer(w, *p):
                    log("keyboard does not answer 04 E5 (firmware older than v61?)")
                    self.retry_at = time.monotonic() + 60
                    return False
            self.coloured = colour is not None and self.enabled    # music switched off on the keyboard: colour stays
            if self.coloured:
                w.colour(colour[0] << 16 | colour[1] << 8 | colour[2])
            w.set([0x04, 0xE9] + [0] * 62); w.get()             # leave a harmless packet for a re-run
            return True
        except OSError as e:
            log("hid:", e); return False
        finally:
            w.close()


def text(s, n):
    b = (s or "").encode("utf-8")[:n - 1]
    while b and (b[-1] & 0xC0) == 0x80:                       # never cut a UTF-8 sequence in half
        b = b[:-1]
    if b and b[-1] >= 0xC0:
        b = b[:-1]
    return b + b"\0"


def main():
    kb = Kb()
    st = {}                       # last state from the shell
    st_t = time.monotonic()
    sent_cover = None             # url whose pixels are on the keyboard
    cov = None                    # (pix, pal, accent) of st["cover"]
    cov_url = None
    coloured = None               # track key the backlight colour was set for
    sent_on = False
    sent_artist = None
    last = 0.0
    need = True
    eof = False
    fd = sys.stdin.fileno()
    buf = b""
    while True:
        if not eof:
            r, _, _ = select.select([fd], [], [], 0.5)
            if r:                                              # raw read: a buffered readline can hold a line back
                chunk = os.read(fd, 65536)
                if not chunk:
                    eof = True; st = {"active": False}; need = True
                buf += chunk
                *lines, buf = buf.split(b"\n")
                for line in reversed(lines):                     # the newest complete line wins
                    try:
                        st = json.loads(line); st_t = time.monotonic(); need = True
                        break
                    except ValueError:
                        continue
        else:
            time.sleep(0.5)
        active = bool(st.get("active"))
        now = time.monotonic()
        if not active:
            if sent_on and need:
                if kb.send([(0x1F, 0, b"")]):
                    sent_on = False; sent_cover = None; coloured = None; sent_artist = None
            need = False
            if eof:
                return 0
            continue
        if not need and now - last < REFRESH:
            continue
        url = st.get("cover") or ""

        def meta_pk(with_cover, acc):
            pos = float(st.get("pos") or 0)
            if not st.get("paused"):
                pos += time.monotonic() - st_t                 # time since the shell's last line
            ln = int(st.get("len") or 0)
            flags = (0 if st.get("paused") else 1) | (2 if st.get("bar", True) else 0) | (4 if with_cover else 0)
            m = min(int(pos * 10), 65535).to_bytes(2, "little") + min(ln, 65535).to_bytes(2, "little") + bytes(acc) + b"\0"
            return (0x11, flags, m + text(st.get("title"), 48))

        key = (st.get("title"), st.get("artist"), url)
        if url != cov_url:
            # new song: time, title and the F-key bar first (fast), the cover after it has been fetched
            pk = [(0x12, 0, text(st.get("artist"), 48)), meta_pk(False, (110, 231, 183))]
            if kb.send(pk):
                sent_on = True; sent_artist = st.get("artist")
            cov_url = url; cov = cover_data(url) if url else None; sent_cover = None
        pk = []
        acc = cov[2] if cov else (110, 231, 183)
        if cov and sent_cover != url:
            pix, pal, _ = cov
            pk.append((0x13, 0, pal))
            pk += [(0x14, n, pix[n * 48:n * 48 + 48]) for n in range(43)]
        if sent_artist != st.get("artist"):
            pk.append((0x12, 0, text(st.get("artist"), 48)))
        pk.append(meta_pk(bool(cov), acc))                    # last, so its position is the freshest
        colour = acc if (st.get("color", True) and coloured != key) else None
        if kb.send(pk, colour):
            sent_on = True
            if cov: sent_cover = url
            if kb.coloured: coloured = key
            sent_artist = st.get("artist")
            last = time.monotonic(); need = False
        else:
            last = time.monotonic()                             # try again after REFRESH

if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        pass
