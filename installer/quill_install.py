#!/usr/bin/env python3
"""Quill F75 installer: puts the Quill firmware on a stock AULA F75 Max (Linux).

    sudo python3 installer/quill_install.py --from "F75MAX firmware.exe"   first run: AULA's own updater (or a .bin)
    sudo python3 installer/quill_install.py              install the latest Quill firmware
    sudo python3 installer/quill_install.py --stock      put the stock v1.10 firmware back
    sudo python3 installer/quill_install.py --rescue     keyboard in emergency mode (0c45:7140): flash from there

The repository carries no AULA code. The stock image comes from AULA's own Windows firmware updater for the
F75 Max: the first run takes it with --from, checks it and keeps it as firmware/stock-v1.10.bin; the Quill image is
then built from it and firmware/quill-f75-s16.qpatch (only Quill's own bytes). See installer/fwpatch.py.

The keyboard must be on the USB cable, with the connection switch on the cable position.
Emergency mode needs pyusb (pip install pyusb); everything else only needs Python 3.
"""
import argparse, glob, hashlib, os, select, struct, sys, time, fcntl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwpatch

HERE = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.join(HERE, '..', 'firmware')
QUILL = ('quill-f75-s16.bin', 'bc361c673eee971869b5eaae27f994c284b4bc81ad067cc8683d42600a4a750a')
STOCK = ('stock-v1.10.bin', 'a7d458754f3cc3aed7c8956f854148e081bc63f524da230a8ea8d3b3b3a4b5e9')
STOCK_SUM = 0xb9d0                       # flash checksum of stock v1.10 as the ROM reports it

VID, APP_PID, ROM_PID = 0x0c45, 0x800a, 0x7140
BOOT_MAGIC = bytes.fromhex('aa42895aff7162cc')   # app -> ROM request (stock v1.10 and Quill both take it)

DISCLAIMER = """
==============================================================================
  UYARI / WARNING
==============================================================================
  Bu yazılım resmi DEĞİLDİR. AULA / üretici ile hiçbir bağı yoktur.
  Klavyenin yazılımını değiştirmek garantiyi bozabilir ve klavyeyi
  kullanılamaz hale getirebilir.

  Bu yazılımı yazanlar ve dağıtanlar, klavyenin, bilgisayarın veya
  verilerin başına gelebilecek HİÇBİR şeyden HİÇBİR ŞEKİLDE sorumluluk
  kabul ETMEZ. Tüm risk tamamen size aittir.

  Bir şey ters giderse: docs/KURTARMA.md (acil mod kılavuzu).

  This is NOT official software and has no relation to AULA. Flashing can
  void the warranty and can leave the keyboard unusable. The authors and
  distributors accept NO responsibility of ANY kind for any damage to the
  keyboard, the computer or data. You use it entirely at your own risk.
  If something goes wrong: docs/KURTARMA.md (emergency mode guide).
==============================================================================
"""
AGREE = 'KABUL EDIYORUM'


def say(*a):
    print(*a, flush=True)


def die(msg):
    say('\nHATA / ERROR: ' + msg)
    sys.exit(1)


# ---------------------------------------------------------------- image checks
def checksum(data):
    return sum(struct.unpack('<%dH' % (len(data) // 2), data)) & 0xffff


def load(entry):
    name, sha = entry
    path = os.path.join(FW_DIR, name)
    try:
        if entry is QUILL:
            img = fwpatch.apply(load(STOCK), open(fwpatch.PATCH_FILE, 'rb').read())
        else:
            img = open(path, 'rb').read()
    except fwpatch.PatchError as e:
        die(str(e))
    except OSError:
        if entry is STOCK:
            die('stock v1.10 imajı yok / no stock image yet. README.md, adım 0: F75 Max firmware güncelleyicisini\n'
                '       (.exe) bir kez verin / give the F75 Max firmware updater once:\n'
                '       sudo python3 installer/quill_install.py --from F75MAX-Fixed-Firmware-Fn_Ctrl.exe')
        die('%s bulunamadı / not found' % path)
    if hashlib.sha256(img).hexdigest() != sha:
        die('%s bozuk (sha256 tutmuyor) / corrupt (sha256 mismatch)' % name)
    if len(img) != 0x40000 or struct.unpack_from('<I', img, len(img) - 4)[0] != 0xaaaa5555:
        die('%s geçerli bir F75 Max imajı değil / not a valid image' % name)
    if img[0x1a88:0x1a90] != BOOT_MAGIC:
        die('%s içinde kablodan geri dönüş yolu yok / no cable-only way back' % name)
    return img


# ---------------------------------------------------------------- hidraw (app and ROM on hidraw)
def IOC(d, t, nr, size):
    return (d << 30) | (size << 16) | (t << 8) | nr


def hidraw_nodes(pid, iface):
    out = []
    for n in sorted(glob.glob('/sys/class/hidraw/hidraw*')):
        dev = os.path.basename(os.path.realpath(os.path.join(n, 'device')))       # 0003:0C45:800A.0001
        try:
            _, v, p = dev.split('.')[0].split(':')
        except ValueError:
            continue
        if int(v, 16) != VID or int(p, 16) != pid:
            continue
        intf = os.path.basename(os.path.dirname(os.path.realpath(os.path.join(n, 'device'))))
        if intf.rsplit('.', 1)[-1] == str(iface):
            out.append('/dev/' + os.path.basename(n))
    return out


class Hid:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR)
    def close(self):
        os.close(self.fd)
    def set(self, data64):
        fcntl.ioctl(self.fd, IOC(3, ord('H'), 0x06, 65), bytearray(b'\0' + data64))
    def get(self):
        buf = bytearray(65)
        fcntl.ioctl(self.fd, IOC(3, ord('H'), 0x07, 65), buf)
        return bytes(buf[1:])


class UsbRom:
    """emergency mode: the ROM shows up as 0c45:7140 without a hidraw node; same reports as control transfers"""
    def __init__(self, dev):
        self.d = dev
    def close(self):
        pass
    def set(self, data64):
        self.d.ctrl_transfer(0x21, 0x09, 0x0300, 0, bytes(data64), timeout=5000)
    def get(self):
        import usb.core
        try:
            return bytes(self.d.ctrl_transfer(0xA1, 0x01, 0x0300, 0, 64, timeout=5000))
        except usb.core.USBError as e:
            raise OSError(str(e))


class Rom:
    """SN32F29x ROM ISP: word0 = 0x55aa00|op, ACK = same word + 0xfafafafa"""
    def __init__(self, h):
        self.h = h
    def cmd(self, op, fields=(), wait=0.02, timeout=15.0):
        p = bytearray(64); struct.pack_into('<I', p, 0, 0x55aa00 | op)
        for off, fmt, v in fields:
            struct.pack_into(fmt, p, off, v)
        self.h.set(bytes(p))
        if op == 7:
            return None
        time.sleep(wait)
        return self.reply(op, timeout)
    def reply(self, op, timeout=15.0):
        end = time.monotonic() + timeout
        while True:
            try:
                r = self.h.get()
            except OSError as e:
                r = b'busy:' + str(e).encode()
            if len(r) >= 8 and struct.unpack_from('<II', r) == (0x55aa00 | op, 0xfafafafa):
                return r
            if time.monotonic() > end:
                raise RuntimeError('ROM cevap vermedi / no ROM answer (op %d)' % op)
            time.sleep(0.05)
    def identify(self):
        r = self.cmd(1)
        fam, chip, opt = r[8], r[9], struct.unpack_from('<H', r, 12)[0]
        if (fam, chip) != (32, 5):
            raise RuntimeError('SN32F29x değil / not an SN32F29x (%d, %d)' % (fam, chip))
        if opt & 5 != 5:
            raise RuntimeError('ROM kod seçenekleri kapalı / ROM code options disabled')
    def sum(self):
        return struct.unpack_from('<H', self.cmd(6), 8)[0]


def program(rom, img):
    want = checksum(img)
    say('  siliniyor / erasing...')
    r = rom.cmd(4, [(4, '<H', 0), (8, '<H', 256)])
    if struct.unpack_from('<H', r, 8)[0] != 0 or rom.sum() != 0:
        raise RuntimeError('silme doğrulanamadı / erase not verified')
    say('  yazılıyor / programming...')
    rom.cmd(5, [(4, '<I', 0), (8, '<I', len(img) // 64)])
    for off in range(0, len(img), 64):
        rom.h.set(img[off:off + 64])
        if (off + 64) % 0x10000 == 0:
            say('    %3d%%' % ((off + 64) * 100 // len(img)))
    done = rom.reply(5)
    got = rom.sum()
    if struct.unpack_from('<H', done, 8)[0] != want or got != want:
        raise RuntimeError('doğrulama başarısız / verify failed (%04x != %04x)' % (got, want))
    say('  doğrulandı / verified (checksum %04x)' % want)


# ---------------------------------------------------------------- finding the keyboard
def flash_lock(on):
    """aulad / aula-rgb leave the keyboard alone while this file exists"""
    uid = os.environ.get('SUDO_UID') or str(os.getuid())
    p = os.path.join('/run/user', uid, 'aula-flash.lock')
    try:
        if on:
            open(p, 'w').write(str(os.getpid()))
        elif os.path.exists(p):
            os.unlink(p)
    except OSError:
        pass


def rom_from_app():
    app = hidraw_nodes(APP_PID, 0)
    if len(app) != 1:
        return None
    h = Hid(app[0]); h.set(BOOT_MAGIC + bytes(56)); h.close()
    say('Klavye ROM moduna alınıyor / switching the keyboard to ROM mode...')
    end = time.monotonic() + 10
    while time.monotonic() < end:
        time.sleep(0.3)
        for pid in (ROM_PID, APP_PID):
            for node in hidraw_nodes(pid, 0):
                try:
                    rom = Rom(Hid(node)); rom.identify(); return rom
                except Exception:
                    pass
        r = rom_from_usb()
        if r:
            return r
    die('ROM cevap vermedi. Kabloyu çıkarıp takın; olmazsa docs/KURTARMA.md / ROM did not answer.')


def rom_from_usb():
    try:
        import usb.core
    except ImportError:
        return None
    dev = usb.core.find(idVendor=VID, idProduct=ROM_PID)
    if dev is None:
        return None
    try:
        if dev.is_kernel_driver_active(0):
            dev.detach_kernel_driver(0)
    except Exception:
        pass
    rom = Rom(UsbRom(dev)); rom.identify()
    return rom


def wait_rom(rescue):
    if rescue:
        try:
            import usb.core  # noqa: F401
        except ImportError:
            die('acil mod için pyusb gerekli: pip install pyusb / emergency mode needs pyusb')
        say('\nAcil mod: klavyeyi docs/KURTARMA.md\'deki gibi takın. 2 dakika bekleniyor...')
        say('Emergency mode: plug the keyboard in as in docs/KURTARMA.md. Waiting 2 minutes...')
        end = time.monotonic() + 120
        while time.monotonic() < end:
            r = rom_from_usb()
            if r:
                say('Acil modda klavye bulundu / keyboard found in emergency mode (0c45:7140).')
                return r
            time.sleep(0.5)
        die('acil modda klavye bulunamadı / no keyboard in emergency mode')
    r = rom_from_usb()
    if r:
        say('Klavye zaten acil modda / keyboard is already in emergency mode.')
        return r
    for pid in (ROM_PID, APP_PID):                 # already in ROM mode (an earlier run stopped half-way)?
        for node in hidraw_nodes(pid, 0):
            try:
                rom = Rom(Hid(node)); rom.identify()
                say('Klavye zaten ROM modunda / keyboard is already in ROM mode.')
                return rom
            except Exception:
                pass
    say('Klavye aranıyor (USB kablo) / looking for the keyboard on the USB cable...')
    end = time.monotonic() + 30
    while time.monotonic() < end:
        if len(hidraw_nodes(APP_PID, 0)) == 1:
            return rom_from_app()
        time.sleep(0.5)
    die('klavye bulunamadı. Kablo takılı ve bağlantı switch\'i kablo konumunda mı? '
        '/ keyboard not found: cable in, switch on the cable position?')


def wait_keypress(timeout):
    """the new firmware works when a key press comes from the F75 itself"""
    end = time.monotonic() + timeout; fds = {}
    while time.monotonic() < end:
        for e in glob.glob('/sys/class/input/event*'):
            try:
                v = open(e + '/device/id/vendor').read().strip(); p = open(e + '/device/id/product').read().strip()
            except OSError:
                continue
            n = '/dev/input/' + os.path.basename(e)
            if (v, p) == ('0c45', '800a') and n not in fds.values():
                try:
                    fds[os.open(n, os.O_RDONLY | os.O_NONBLOCK)] = n
                except OSError:
                    pass
        if not fds:
            time.sleep(0.5); continue
        r, _, _ = select.select(list(fds), [], [], 0.5)
        for fd in r:
            try:
                data = os.read(fd, 24 * 64)
            except OSError:
                os.close(fd); fds.pop(fd, None); continue
            for o in range(0, len(data) - 23, 24):
                _, _, typ, _, val = struct.unpack_from('llHHi', data, o)
                if typ == 1 and val == 1:
                    for f in fds:
                        os.close(f)
                    return True
    for f in fds:
        os.close(f)
    return False


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--stock', action='store_true', help='stock v1.10 yazılımını geri yükle / restore stock')
    ap.add_argument('--rescue', action='store_true', help='klavye acil modda / keyboard in emergency mode')
    ap.add_argument('--from', dest='src', metavar='DOSYA',
                    help="stock v1.10: AULA'nın güncelleyicisi (.exe) ya da .bin / AULA's updater or a .bin")
    ap.add_argument('--yes', action='store_true', help=argparse.SUPPRESS)
    a = ap.parse_args()

    if a.src:                                   # before anything else: nothing is flashed if this file is wrong
        try:
            os.makedirs(FW_DIR, exist_ok=True)
            open(fwpatch.STOCK_FILE, 'wb').write(fwpatch.stock_from(a.src))
            if os.environ.get('SUDO_UID'):
                os.chown(fwpatch.STOCK_FILE, int(os.environ['SUDO_UID']), int(os.environ.get('SUDO_GID', '0')))
        except fwpatch.PatchError as e:
            die(str(e))
        except OSError as e:
            die('%s yazılamadı / cannot write: %s' % (fwpatch.STOCK_FILE, e))
        say('stock v1.10 doğrulandı / verified: %s' % fwpatch.STOCK_FILE)

    if sys.platform != 'linux':
        die('şimdilik yalnızca Linux / Linux only for now')
    say(DISCLAIMER)
    if not a.yes:
        ans = input('Devam etmek için "%s" yazın / type "%s" to continue: ' % (AGREE, AGREE))
        if ans.strip().upper() != AGREE:
            die('onay verilmedi, hiçbir şey yapılmadı / not confirmed, nothing done')
    if os.geteuid() != 0:
        die('sudo ile çalıştırın / run with sudo: sudo python3 %s' % ' '.join(sys.argv))

    img = load(STOCK if a.stock else QUILL)
    stock = load(STOCK)
    what = 'stock v1.10' if a.stock else 'Quill F75 (%s)' % QUILL[0]
    say('\nYüklenecek / to install: %s\n' % what)

    flash_lock(True)
    try:
        time.sleep(1.5)
        rom = wait_rom(a.rescue)
        cur = rom.sum()
        known = {STOCK_SUM: 'stock v1.10', checksum(load(QUILL)): 'Quill F75'}
        say('Klavyedeki yazılım / installed now: %s (checksum %04x)' % (known.get(cur, 'bilinmiyor / unknown'), cur))
        # a firmware that has been running saves its settings in its own flash, so its checksum is no longer the
        # image's: an unknown value is normal and only reported
        for attempt in range(1, 4):
            try:
                program(rom, img); break
            except Exception as e:
                say('  deneme %d başarısız / attempt failed: %s' % (attempt, e))
                if attempt == 3:
                    die('yazılamadı; klavye ROM modunda bekliyor (güvenli). Tekrar çalıştırın veya --rescue. '
                        '/ could not program; the keyboard waits in ROM mode (safe). Run again or use --rescue.')
                time.sleep(2)
        rom.cmd(7)
    finally:
        flash_lock(False)

    say('\nKlavye yeniden başlıyor. 2 dakika içinde KLAVYEDE herhangi bir tuşa basın.')
    say('The keyboard restarts. Press any key ON THE KEYBOARD within 2 minutes.')
    time.sleep(4)
    if wait_keypress(120):
        say('\nTAMAM / DONE: %s çalışıyor / is running.' % what)
        if not a.stock:
            say('Ekran menüsü, müzik ve diğer özellikler için: README.md (aulad, quill)')
            say('En düşük gecikme: Ayarlar > Tarama > 16 kHz ve kmod/ / lowest latency: Settings > Scan > 16 kHz, and kmod/')
        return
    if a.stock:
        die('tuş basışı gelmedi. docs/KURTARMA.md / no key press came; see docs/KURTARMA.md')
    say('\nTuş basışı gelmedi: stock yazılım geri yükleniyor / no key press: putting stock back...')
    flash_lock(True)
    try:
        time.sleep(1)
        rom = wait_rom(False)
        program(rom, stock); rom.cmd(7)
        say('Stock v1.10 geri yüklendi / stock restored.')
    finally:
        flash_lock(False)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        flash_lock(False)
        say('\nkesildi / interrupted')
