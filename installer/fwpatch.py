#!/usr/bin/env python3
"""Quill F75 firmware patch: builds the Quill image from the user's own copy of AULA's stock v1.10 firmware.

The repository carries no AULA code: firmware/quill-f75-v76.qpatch holds only the bytes Quill changes. The stock
image comes from AULA's own Windows firmware updater for the F75 Max ("F75MAX firmware.exe"), which embeds it as
resource RCDATA 4000; the community Fn / Right-Ctrl fixed updater works too (its two-byte change is undone).

    python3 installer/fwpatch.py stock UPDATER.exe|IMAGE.bin      check it and save it as firmware/stock-v1.10.bin
    python3 installer/fwpatch.py build                            stock + patch -> firmware/quill-f75-v76.bin
    python3 installer/fwpatch.py make STOCK.bin QUILL.bin OUT     (maintainers) write a new patch file

Patch file: "QPF1", sha256(stock), sha256(result), then zlib of runs (u32 offset, u32 length, bytes).
"""
import hashlib, os, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.normpath(os.path.join(HERE, '..', 'firmware'))
STOCK_SHA = 'a7d458754f3cc3aed7c8956f854148e081bc63f524da230a8ea8d3b3b3a4b5e9'
STOCK_FILE = os.path.join(FW_DIR, 'stock-v1.10.bin')
QUILL_FILE = os.path.join(FW_DIR, 'quill-f75-v76.bin')
PATCH_FILE = os.path.join(FW_DIR, 'quill-f75-v76.qpatch')
SIZE = 0x40000
FN_FIX = ((0x13cdd, 0xe6, 0xaf), (0x13ce5, 0xaf, 0xe4))     # (offset, stock, community Fn/Ctrl fix)


class PatchError(Exception):
    pass


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ------------------------------------------------------------------ stock image from an updater .exe
def pe_resource(exe, rtype, rid):
    """data of resource (type, id) from a PE file, first language"""
    if exe[:2] != b'MZ':
        return None
    pe = struct.unpack_from('<I', exe, 0x3c)[0]
    if exe[pe:pe + 4] != b'PE\0\0':
        return None
    nsec, = struct.unpack_from('<H', exe, pe + 6)
    optsz, = struct.unpack_from('<H', exe, pe + 20)
    opt = pe + 24
    magic, = struct.unpack_from('<H', exe, opt)
    ddir = opt + (96 if magic == 0x10b else 112)
    rsrc_rva, _ = struct.unpack_from('<II', exe, ddir + 2 * 8)          # data directory 2 = resources
    secs = []
    for i in range(nsec):
        s = opt + optsz + 40 * i
        vsize, va, rawsize, raw = struct.unpack_from('<IIII', exe, s + 8)
        secs.append((va, max(vsize, rawsize), raw))

    def off(rva):
        for va, size, raw in secs:
            if va <= rva < va + size:
                return rva - va + raw
        raise PatchError('bad resource address')

    base = off(rsrc_rva)

    def entries(d):
        named, ids = struct.unpack_from('<HH', exe, base + d + 12)
        for i in range(named + ids):
            name, target = struct.unpack_from('<II', exe, base + d + 16 + 8 * i)
            yield name, target

    def find(d, want):
        for name, target in entries(d):
            if not name & 0x80000000 and name == want:
                return target
        return None

    t = find(0, rtype)
    if t is None or not t & 0x80000000:
        return None
    r = find(t & 0x7fffffff, rid)
    if r is None or not r & 0x80000000:
        return None
    lang = next(entries(r & 0x7fffffff), None)
    if lang is None or lang[1] & 0x80000000:
        return None
    rva, size = struct.unpack_from('<II', exe, base + lang[1])
    o = off(rva)
    return exe[o:o + size]


def stock_from(path):
    """stock v1.10 from an updater .exe or a .bin; sha256 checked"""
    try:
        data = open(path, 'rb').read()
    except OSError as e:
        raise PatchError('%s: %s' % (path, e.strerror))
    img = pe_resource(data, 10, 4000) if data[:2] == b'MZ' else data
    if img is None:
        raise PatchError('bu dosyada F75 Max yazılımı yok / no F75 Max firmware in this file')
    if len(img) != SIZE:
        raise PatchError('beklenmeyen boyut %d / unexpected size' % len(img))
    if sha(img) != STOCK_SHA:                       # the community Fn / Right-Ctrl fix: put the two bytes back
        b = bytearray(img)
        if all(b[o] == fixed for o, _, fixed in FN_FIX):
            for o, orig, _ in FN_FIX:
                b[o] = orig
            img = bytes(b)
    if sha(img) != STOCK_SHA:
        raise PatchError('bu stock v1.10 değil (sha256 tutmuyor) / not stock v1.10 (sha256 mismatch)')
    return img


# ------------------------------------------------------------------ patch files
def make(stock, target):
    if len(stock) != len(target):
        raise PatchError('size mismatch')
    runs, i, n = [], 0, len(stock)
    while i < n:
        if stock[i] == target[i]:
            i += 1
            continue
        j = i
        while j < n and (stock[j] != target[j] or stock[j:j + 8] != target[j:j + 8]):
            j += 1                                  # short equal gaps stay inside the run
        runs.append(struct.pack('<II', i, j - i) + target[i:j])
        i = j
    return b'QPF1' + bytes.fromhex(sha(stock)) + bytes.fromhex(sha(target)) + zlib.compress(b''.join(runs), 9)


def apply(stock, patch):
    if patch[:4] != b'QPF1':
        raise PatchError('not a Quill patch file')
    if patch[4:36].hex() != sha(stock):
        raise PatchError('yama bu stock için değil / patch is for another stock image')
    body, out, p = zlib.decompress(patch[68:]), bytearray(stock), 0
    while p < len(body):
        o, n = struct.unpack_from('<II', body, p)
        out[o:o + n] = body[p + 8:p + 8 + n]
        p += 8 + n
    out = bytes(out)
    if sha(out) != patch[36:68].hex():
        raise PatchError('yamalı imaj doğrulanamadı / patched image does not verify')
    return out


def build():
    """firmware/quill-f75-v76.bin from the saved stock image and the patch"""
    try:
        stock = open(STOCK_FILE, 'rb').read()
    except OSError:
        raise PatchError('stock imaj yok, önce: python3 installer/fwpatch.py stock UPDATER.exe / no stock image yet')
    img = apply(stock, open(PATCH_FILE, 'rb').read())
    open(QUILL_FILE, 'wb').write(img)
    return img


def main():
    a = sys.argv[1:]
    try:
        if a[:1] == ['stock'] and len(a) == 2:
            img = stock_from(a[1])
            open(STOCK_FILE, 'wb').write(img)
            print('stock v1.10 doğrulandı, kaydedildi / verified, saved: %s' % STOCK_FILE)
        elif a == ['build']:
            build()
            print('yazıldı / written: %s' % QUILL_FILE)
        elif a[:1] == ['make'] and len(a) == 4:
            p = make(open(a[1], 'rb').read(), open(a[2], 'rb').read())
            open(a[3], 'wb').write(p)
            print('%s: %d bytes' % (a[3], len(p)))
        else:
            print(__doc__)
            return 2
    except PatchError as e:
        print('HATA / ERROR: %s' % e)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
