# Quill F75

**English: [README.en.md](README.en.md)**

AULA F75 Max klavyesi için özel yazılım (firmware), Linux servisi (`aulad`), basit bir ayar penceresi
ve kurulum betiği.

**Tuşa basmandan bilgisayarın tuşu almasına kadar ortalama 0,13 ms** (fabrika ayarında aynı klavyede ~15 ms). Hiç parça
eklemeden, yalnızca yazılımla. Bu bizim ölçümümüz: 16 kHz tarama, Linux'ta 8 kHz USB sorgusu (`kmod/`), kablo. Nasıl
ölçüldüğü ve kendin nasıl ölçebileceğin: [Gecikme](#gecikme). USB analizörün varsa ölçüp sonucu yazman çok işe yarar.

> **Bu proje Claude ile yapıldı.** Firmware analizi, yamalar, aulad, kurulum betiği ve bu belgeler
> Anthropic'in Claude Opus 5.5 ve 5.6 modelleriyle birlikte geliştirildi.

---

## ⚠️ Sorumluluk reddi / Disclaimer

**Bu yazılım resmi değildir; AULA ya da klavyenin üreticisiyle hiçbir bağı yoktur.**

Klavyenin yazılımını değiştirmek garantiyi bozabilir ve klavyeyi kullanılamaz hale getirebilir.
Bu yazılımı yazanlar ve dağıtanlar; klavyenin, bilgisayarın ya da verilerin başına gelebilecek
**hiçbir şeyden hiçbir şekilde sorumluluk kabul etmez.** Bütün risk tamamen size aittir.
Kurulum betiği başlamadan önce bunu onaylamanızı ister.

Bir şey ters giderse klavye neredeyse her zaman kurtarılabilir: **[docs/KURTARMA.md](docs/KURTARMA.md)**.

*This is unofficial software with no relation to AULA. Flashing can void the warranty and can leave the keyboard
unusable. The authors and distributors accept no responsibility of any kind for any damage. Use at your own risk.*

---

## Ne yapıyor

**Firmware (klavyenin içinde, stock v1.10'un üzerine yama)**

- Ekran: saat (bilgisayardan ayarlanır), çalan şarkı (kapak, ad, sanatçı, ilerleme), Claude Code
  kullanım limitleri sayfası. Ana ekranda knob ile sayfalar arasında gezilir.
- Ekrandaki Ayarlar menüsü: debounce (anında dahil), SOCD, rapid trigger, çalan şarkının F tuşlarında ilerlemesi,
  **tarama hızı** (4 / 8 / 16 kHz), gecikme testi, küçük bir refleks oyunu, **bağlantı seçimi** (Switch / Kablo /
  Bluetooth / 2.4G / Otomatik). Bağlantı seçimi, bozuk ya da zor oynayan bir bağlantı switch'inin yerine geçer.
- **Fn + knob** ile LED modları ileri ve geri değişir.
- Gerçek zamanlı tuş başına RGB, ek LED efektleri ve bilgisayardan yüklenen 16 özel efekt yuvası. Pil seviyesi
  Del, PgUp, PgDn ve End tuşlarında görünür.
- **16 kHz tuş tarama**, ışıklar ve ekran açıkken: tuşlarda değişiklik var mı diye saniyede 16.000 kez bakılır ve
  rapor taramanın içinden gönderilir. Debounce beklenmez, tuşun ilk değişikliğinde rapor çıkar. Ayrıntı için aşağıdaki "Gecikme" bölümüne bakın.
- 2.4G düzeltmeleri: alıcıdan gelen veriler artık kaybolmuyor (radyo kesmesi önceliklendirildi, yapışık
  paketler ayrıştırılıyor). Tuş raporları radyoya beklemeden veriliyor. Ayarlar, müzik ve Claude sayfası 2.4G'de de çalışıyor.
- Güvenlik: kablodan stock'a dönüş yolu korunur. Knob ile ve PCB'deki iki halkayla acil mod.

**aulad (Linux servisi, Rust)**: klavyeyle kablodan ya da 2.4G alıcısı üzerinden konuşur. Saat ve Claude
kullanımını gönderir, müzik bilgisini ekrana taşır, ayarları okur ve değiştirir, gecikmeyi ölçer.
`$XDG_RUNTIME_DIR/aulad.sock` üzerinden JSON satırları kabul eder.

**quill (ayar penceresi, Rust)**: Quickshell'e bağlı olmayan, kendi arayüzü olan ayar programı. Durum (bağlantı, pil,
mod, renk, tarama hızı), ışık modları ve renk, canlı önizlemeli 16 özel efekt yuvası, klavye ayarları (debounce, SOCD,
rapid trigger, 4/8/16 kHz tarama, bağlantı seçimi), gecikme ölçümü ve işlemci yükü (04 DF). aulad çalışıyorsa onun
üzerinden, çalışmıyorsa klavyeyle doğrudan konuşur. Arayüz İngilizce.

**gui/quill_gui.py**: eski, basit Tk penceresi (quill'in yerine hâlâ kullanılabilir).

**Güvenlik**: aulad ve quill klavyeye yalnızca Quill'in ayar komutlarını gönderir (`04 D0 D1 D2 DF E2 E3 E4 E5 E9 EC`).
Stock komutları, firmware'in hata ayıklama / RAM komutları ve flash ya da ROM önyükleyicisine götürebilecek her şey
`aulad/src/hid.rs` içinde reddedilir. `$XDG_RUNTIME_DIR/aula-flash.lock` varken (15 dakikaya kadar) ya da klavye ROM
modunda (`0c45:7140`) göründüğü sürece hiçbir şey gönderilmez.

## Klasörler

| Klasör | İçerik |
|---|---|
| `firmware/quill-f75-s16.qpatch` | Quill s16 yaması: yalnızca bizim baytlarımız, AULA kodu içermez |
| `firmware/src/` | Firmware kaynakları, `build.sh`, font üreticisi `mkfont.py` |
| `installer/quill_install.py` | Kurulum betiği (stock klavyeler için) |
| `installer/fwpatch.py` | Stock'u güncelleyiciden çıkarır, yamayı uygular |
| `aulad/` | Servis kaynakları (Rust) |
| `quill/` | Ayar penceresi (Rust, egui) |
| `gui/quill_gui.py` | Eski ayar penceresi (Tk) |
| `extras/` | Müzik köprüsü (MPRIS), Claude Code durum satırı betiği |
| `kmod/` | İsteğe bağlı: 2/4/8 kHz USB sorgu modülü (Linux çekirdek modülü, GPL-2.0) |
| `udev/`, `systemd/` | Erişim kuralı, servis dosyası |
| `docs/KURTARMA.md` | Acil mod ve kurtarma kılavuzu |

## Kurulum

Gerekenler: Linux, Python 3, USB kablo. Acil mod için ayrıca `pip install pyusb`.

0. **Stock yazılımı edinin.** Bu depoda AULA'nın kodu yoktur. Stock v1.10 imajı AULA'nın Windows firmware
   güncelleyicisinin içinde gömülüdür. Bu güncelleyici AULA'nın sitesinde herkese açık listelenmiyor (sitede yalnızca sürücü var).
   Edinmenin iki yolu var:
   - topluluğun Fn/Ctrl düzeltmeli güncelleyicisi:
     [marcoantonio-cyber/AULA-F75-Max-Firmware-Fix---Space-Fn-Ctrl](https://github.com/marcoantonio-cyber/AULA-F75-Max-Firmware-Fix---Space-Fn-Ctrl)
     içindeki `F75MAX-Fixed-Firmware-Fn_Ctrl.exe`. Betik, o yamanın değiştirdiği iki baytı geri alır;
   - AULA destekten (support@aulakeyboard.com) istenen resmi `F75MAX firmware.exe`.

   `.exe` dosyasını çalıştırmanız gerekmez, Windows da gerekmez. Betik içindeki imajı kendisi çıkarır ve sha256 ile
   doğrular; yanlış bir dosya verilirse hiçbir şey yapmaz. Bunu yalnızca bir kez yapmanız yeterli:

   ```
   sudo python3 installer/quill_install.py --from F75MAX-Fixed-Firmware-Fn_Ctrl.exe
   ```

   Stock imaj `firmware/stock-v1.10.bin` olarak saklanır. Quill imajı her seferinde bu dosya ve
   `firmware/quill-f75-s16.qpatch` yamasından üretilip doğrulanır.

1. Klavyenin bağlantı switch'ini **kablo** konumuna alın ve klavyeyi USB kabloyla bağlayın.
2. Firmware'i yükleyin:

   ```
   sudo python3 installer/quill_install.py
   ```

   Betik uyarıyı gösterir ve `KABUL EDIYORUM` yazmanızı ister. Klavyeyi bulur, yazılımı yazıp doğrular.
   Ardından klavyede bir tuşa basmanızı ister. 2 dakika içinde tuş basışı gelmezse stock yazılımı geri yükler.

   En düşük gecikme için sonra klavyenin ekranından **Ayarlar > Tarama > 16 kHz** seçin ve `kmod/` modülünü kurun
   (aşağıda). Klavye her açılışta 4 kHz ile başlar.

   - Stock'a dönmek için: `sudo python3 installer/quill_install.py --stock`
   - Klavye acil moddaysa: `sudo python3 installer/quill_install.py --rescue` ([docs/KURTARMA.md](docs/KURTARMA.md))

3. Klavyeye kullanıcı olarak erişmek için (aulad ve ayar penceresi):

   ```
   sudo cp udev/60-quill-f75.rules /etc/udev/rules.d/
   sudo udevadm control --reload
   ```

   Sonra klavyeyi ve alıcıyı çıkarıp yeniden takın.

4. aulad'ı derleyin ve kurun (Rust gerekir):

   ```
   cd aulad && cargo build --release
   install -Dm755 target/release/aulad ~/.local/bin/aulad
   install -Dm644 ../systemd/aulad.service ~/.config/systemd/user/aulad.service
   systemctl --user enable --now aulad
   ```

5. Ayar penceresi (Rust gerekir):

   ```
   sh quill/install.sh
   quill
   ```

   Betik pencereyi `~/.local/bin/quill` olarak kurar ve uygulama menüsüne "Quill F75" olarak ekler. Her güncellemeden
   sonra yeniden çalıştırın. Pencere açılmazsa sebebi `~/.local/state/quill.log` dosyasına yazılır.

   Pencere İngilizcedir. Görünümü IBM Plex Serif Medium Italic yazı tipine göre çizilmiş sade, basılı sayfa tarzı bir
   düzendir: kâğıt ve mürekkep renkleri, kutu yerine ince çizgilerle ayrılan bölümler, tek bir vurgu rengi; sayılar ve
   küçük başlıklar IBM Plex Mono ile yazılır. Açık / koyu tema masaüstüne uyar ya da Settings bölümünden seçilir. `quill --page keys` gibi bir komutla doğrudan bir bölümde açılır
   (`overview`, `lighting`, `effects`, `keys`, `performance`, `connection`, `settings`). Custom effects bölümündeki önizleme
   firmware'in `fx_custom.c` kodunun aynısıyla hesaplanır. Eski Tk penceresi: `python3 gui/quill_gui.py`
   (Tk gerekir: Arch `pacman -S tk`, Debian/Ubuntu `apt install python3-tk`).

   quill'i güncellediğinizde 4. adımdaki aulad'ı da yeniden kurup `systemctl --user restart aulad` ile yeniden
   başlatın. Eski bir aulad çalışıyorsa tanımadığı komutları (saat eşitleme, CPU raporu) pencere klavyeye doğrudan
   gönderir ve üstte bir uyarı gösterir.

   Tarama hızı firmware'de bilerek kaydedilmez, klavye her açılışta 4 kHz ile başlar. Performance bölümünde "Set again on
   plug-in" açılırsa aulad, klavye kabloda göründükten 30 saniye sonra seçilen hızı (8/16 kHz) yeniden ayarlar; flash
   kilidinden sonraki 10 dakika bunu yapmaz. Ayar `~/.config/aula-f75max/quill.json` dosyasındadır.

   Yazı tipleri (IBM Plex Serif Medium Italic, IBM Plex Mono Regular) pencereyle birlikte gelir, ayrıca kurmak gerekmez
   (SIL Open Font License, `quill/assets/IBMPlex-OFL.txt`; dosyalar IBM'in resmi `@ibm/plex-serif` ve `@ibm/plex-mono`
   paketlerinden alınmıştır).

6. İsteğe bağlı:
   - Müzik bilgisi (Quickshell yoksa, `playerctl` gerekir): `python3 extras/music_bridge.py`.
     aulad arka ışığı artık kapağın rengine göre değiştirmez. Çalan şarkının ilerlemesi Esc ve F1–F12'de
     görünür; quill'de Lighting > "Song on the F keys" ile kapatılıp açılır.
   - Claude Code sayfası: `extras/claude-statusline.sh` dosyasını Claude Code'un `statusLine` komutu
     olarak ayarlayın (`jq` gerekir). Betik limitleri aulad'a bırakır.

## Firmware'i kaynaktan derlemek

`arm-none-eabi-gcc` gerekir:

```
sh firmware/src/build.sh ../quill-f75-custom.bin
```

`build.sh` yalnızca `firmware/stock-v1.10.bin` dosyasını okur (önce 0. adım) ve yeni bir dosya yazar.
Hiçbir cihaza dokunmaz. `make_image.py` flash'taki kodu ve yamaları, `buildhot.py` ile `embedhot.py` RAM'den çalışan
tarama kodunu (`hot.c`, `t16.c`, `t16.S`, `t16l.S`) hazırlar. Aynı kaynaklar s16 yamasının ürettiği imajı birebir
üretir (GCC sürümüne bağlıdır; biz arm-none-eabi-gcc 16.2.0 kullandık). Fontu yeniden üretmek için
`python3 mkfont.py ui_font.h` (Pillow ve Inter fontu gerekir).

Yeni bir yama dosyası: `python3 installer/fwpatch.py make firmware/stock-v1.10.bin YENİ.bin firmware/YENİ.qpatch`.
İçinde AULA'nın baytı kalmadığını kontrol etmek için: `python3 installer/fwpatch.py check firmware/YENİ.qpatch`.

## Gecikme

Bu klavyede ölçülen değerler, kabloda, **tuşun kontağı kapandığı andan bilgisayar raporu alana kadar**:

| | Ortalama |
|---|---|
| Stock v1.10, fabrika ayarında | ~14,6 ms |
| **Quill s16, 16 kHz tarama, 8 kHz USB (`kmod/`)** | **~0,13 ms** |
| Quill s16, 16 kHz tarama, modülsüz (1000 Hz USB) | ~0,6 ms (hesap) |

Quill'in 0,13 ms'si dört parçadan oluşur (ışıklar ve ekran açık, 201 gerçek tuş basışı, 2027-01-01):

| Adım | Ortalama | Nereden |
|---|---|---|
| Sıradaki taramayı bekleme (62,5 µs'lik turun yarısı) | 31 µs | hesap |
| Taramanın başından zaman damgasına | 7 µs | simülatör |
| Zaman damgasından rapor USB donanımına yazılana kadar | 14 µs | klavyenin saati |
| Bilgisayar raporu alıp onaylayana (ACK) kadar | 79 µs | klavyenin saati |

Klavyenin kendi ölçtüğü kısım (son iki satır) ortalama 93, en kısa 24, en uzun 266 µs. Stock'un 14,6 ms'si de aynı
klavyede, stock yazılıma yalnızca ölçüm eklenerek bulundu: klavyenin içinde ortalama 12,7 ms (181 basış, 11,3–23,8),
üstüne ~1,4 ms tarama beklemesi ve ~0,5 ms USB.

**Sayılar bağımsız bir cihazla doğrulanmadı.** Süreyi klavye kendi saatiyle ölçer: başlangıç, basışın ilk görüldüğü
taramanın zaman damgası; bitiş, `0x81` uç noktasındaki raporu bilgisayarın onaylamasıyla gelen USB kesmesi.
Tuşun kontağa kadar olan yolu ve onaydan sonra işletim sisteminde geçen süre dahil değildir.

Kendin denemek için: quill'de **Performance > Measure 20 s**, sonra 20 saniye yaz ("Scan → PC" satırı). Ya da:

```
aulad settings '{"latency_arm":true}'     # 20 saniye yaz
aulad settings                            # latency.pc: keys, avg_us, min_us, max_us
```

USB analizörü ya da mantık analizörü olanlar için: başlangıç tuşun iki ucunun birleştiği an, bitiş `0x81` IN paketinin
ACK'i. Sonucu bir issue olarak yazarsan buraya ekleriz, bizimkinden kötü çıksa da.

## 1000 Hz'in üstü: `kmod/` (deneysel)

Klavye USB'ye 12 Mbit/s ile bağlanır; USB standardı bu cihazları en fazla 1000 Hz sorgulatır. Linux'un xHCI sürücüsü
de sorgu aralığını en az 1 ms'ye sabitler. `kmod/f75_poll.c` küçük bir çekirdek modülüdür ve yalnızca F75 Max'in
(`0c45:800a`) tuş endpoint'lerinin (0x81, 0x82) aralığını düşürür; başka hiçbir cihaza dokunmaz. Ayrıca Linux'ta bu
durumda ortaya çıkan bir hesap hatasını da düzeltir (aralık 0'a yuvarlanıyor, `can't resubmit intr, status -22`).

```
sudo kmod/install.sh 8000      # 2000, 4000 ya da 8000; DKMS ile kurulur, açılışta ve her takışta geçerli
sudo kmod/install.sh --remove  # kaldırır, klavye hemen 1000 Hz'e döner
```

DKMS ve çekirdek başlıkları gerekir (Arch: `pacman -S dkms linux-headers`). Yalnızca x86-64.

**Standart dışıdır, USB denetleyicinize bağlıdır.** Intel 600 serisi denetleyicide 2, 4 ve 8 kHz usbmon ile ölçüldü:
raporlar 500, 250 ve 125 µs'lik ızgaraya düşüyor, hata yok. Başka denetleyiciler kabul etmeyebilir. Kontrol:

```
sudo cat /sys/kernel/debug/usb/xhci/*/devices/*/ep-context | grep "Type Int"
```

Tuş takılırsa ya da `dmesg`'de klavye sürekli `reset` oluyorsa `--remove` çalıştırın. 8 kHz'de USB beklemesi
ortalama ~0.06 ms'ye iner (1 kHz'de 0.5 ms). Klavyeyi de 16 kHz taramaya alın; 4 kHz taramada tuşun taranmayı
beklemesi tek başına ortalama 0.13 ms sürer.

## Türkçe karakter düzeltme (`aulad tr`, deneysel)

İngilizce (US) tuş kapaklarıyla Türkçe yazarken `cok guzel` yazdığında, boşluğa bastığın anda kelimeyi `çok güzel`
yapar. Varsayılan olarak **kapalıdır**.

- **Nasıl:** aulad klavyenin tuşlarını yalnızca dinler (araya girmez, tuşlar hiç beklemez), boşluktan sonra kelimeyi
  bir sanal klavyeyle (`Quill Turkish fix`) silip doğrusunu yazar. Türkçe kelime çevirisi Deniz Yüret'in
  turkish-mode'undan (Emacs, MIT) alınmıştır; İngilizce kelimeler SCOWL sözlüğüyle ayrılır ve olduğu gibi kalır.
- **Klavye düzeni:** düzeltmeler AltGr ile yazılır, o yüzden masaüstünde **Türkçe (Alt-Q)** düzeni seçili olmalı.
  Bu düzen harflerde ve sembollerde US ile birebir aynıdır; yalnız sağ Alt AltGr olur (AltGr+c = ç, AltGr+g = ğ,
  AltGr+i = ı, AltGr+Shift+i = İ, AltGr+o = ö, AltGr+s = ş, AltGr+u = ü).
  - Hyprland: `input { kb_layout = tr; kb_variant = alt }`
  - niri: `input { keyboard { xkb { layout "tr"; variant "alt"; } } }`
  - sway: `input type:keyboard { xkb_layout tr; xkb_variant alt }`
  - GNOME / KDE: klavye ayarlarından "Türkçe (Alt-Q)"
- **Açma:** udev kuralını (yukarıda) yeniden kur, sonra `aulad tr on`. Durum: `aulad tr`. Kapatma: `aulad tr off`.
  Denemek için: `aulad tr test "bugun hava cok guzel"`. Canlı izlemek için (düzeltmeleri terminale yazar): `aulad tr run`.
- **Anlık durdurma:** iki Shift'e birlikte bas; tekrar basınca devam eder.
- **Kendiliğinden durduğu yerler:** oyun açıkken (Steam/Proton, gamescope, Lutris, `.exe`), şifre yöneticilerinde
  (KeePassXC, 1Password, Bitwarden) ve düzen Türkçe (Alt-Q) değilken. Başka uygulamalar için
  `aulad prefs '{"tr_fix_skip_apps":["kitty","code"]}'` (pencere sınıfı; Hyprland/niri'de çalışır).
- **Sınırlar:** Enter veya Tab'dan hemen önceki kelime düzeltilmez (tuş çoktan gitmiştir); ok tuşu, kısayol,
  1,5 sn'den uzun duraklama ya da basılı tutulan tuştan sonra önceki kelimelere dokunmaz; Caps Lock açıkken çalışmaz.
  `gore`/`göre`, `besin`/`beşin` gibi iki türlü okunabilen kelimelerde bazen yanılır.
- **Gizlilik:** düzeltilen kelimeler hiçbir yere yazılmaz, yalnız sayısı tutulur. udev kuralı oturumdaki
  programların bu klavyenin tuşlarını okumasına izin verir; özelliği kullanmayacaksan son üç satırı ekleme.

## Lisans

Bu projenin kodu **MIT** lisanslıdır ([LICENSE](LICENSE)); yalnızca `kmod/` içindeki çekirdek modülü, Linux çekirdeği
gereği **GPL-2.0**'dır. Lisans AULA'nın stock firmware'ini kapsamaz; o bu depoda
yer almaz ve her kullanıcı AULA'nın güncelleyicisinden kendisi edinir. Ekran fontu
[Inter](https://rsms.me/inter)'den üretilmiştir (SIL Open Font License 1.1).

AULA, AULA'nın ticari markasıdır. Bu proje AULA ile bağlantılı değildir ve AULA tarafından onaylanmamıştır.

## Bilinen sınırlar

- 2.4G kabloya yetişemez; seri hat, radyo modülü ve alıcı ek gecikme ekler. Kapak fotoğrafı 2.4G'de 8–9 sn sürer.
- aulad'ın gecikme testi yalnızca kabloda çalışır (ekrandaki gecikme sayfası 2.4G'de de çalışır).
- Her flaşta klavyenin ayar sayfası (bağlantı seçimi ve refleks oyununun rekoru dahil) varsayılana döner.
- 4 ve 8 kHz taramada, bilgisayar bir raporu henüz almadan basılan ikinci tuş bazen ana döngüyü bekler
  (simülatörde 8–60 ms). 16 kHz'de bu yoktur.
- Bu sürüm Inter fontuyla derlendi ve simülatörde denendi. Gerçek klavyede denenen, yazı tipi ve bağlantının varsayılan
  ayarı dışında aynı olan derlemedir; tuş tarama kodu ikisinde bayt bayt aynıdır.
- Bluetooth yolu ayrıca test edilmedi.
