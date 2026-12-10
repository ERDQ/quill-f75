# Kurtarma: acil mod (emergency mode)

Flaştan sonra klavye açılmıyorsa, ışıkları yanmıyorsa ya da bilgisayar onu görmüyorsa
klavye **acil moda** alınıp yazılım yeniden yüklenebilir. Acil mod çipin kendi ROM'unda
bulunur; flaştaki yazılım ne kadar bozuk olursa olsun çalışır.

> Bu işlemi kendi sorumluluğunuzda yaparsınız. Klavyeyi açmak garantiyi bozabilir.
> Yazarlar hiçbir sorumluluk kabul etmez (README.md'deki uyarıya bakın).

## Gerekenler

- Küçük bir yıldız tornavida (kasa vidaları için)
- Metal bir **ataş** (ya da ince, iletken bir tel)
- `pip install pyusb` (kurulum betiği acil modu pyusb ile görür)

## Yöntem 1: Knob (yalnızca Quill yazılımı yüklüyse)

Klavyede Quill yazılımı çalışıyor ama bir şey ters gittiyse önce bunu deneyin. Klavyeyi açmanız gerekmez.

1. USB kablosunu çıkarın.
2. Kabloyu takın ve **2 saniye içinde knob'a (döner düğmeye) basın**.
3. Klavye karanlık kalır ve bilgisayarda `0c45:7140` olarak görünür
   (`lsusb | grep 0c45` ile kontrol edebilirsiniz).
4. `sudo python3 installer/quill_install.py --rescue` komutunu çalıştırın.

## Yöntem 2: PCB üzerindeki iki halka (her durumda çalışır)

1. Klavyeyi açın ve **PCB'yi** kasadan çıkarın.
2. PCB'nin arkasındaki **süngere benzer köpük katmanı** sökün.
3. Altında, ortası **delik iki küçük halka** (iki yuvarlak altın pad) göreceksiniz.
   Bunlar 8 bacaklı SPI flash çipinin (U6) hemen altında, RU5 / RU8'in sağında durur.
4. Kurulum betiğini acil mod için başlatın; acil modda klavyeyi 2 dakika boyunca arar:

   ```
   sudo python3 installer/quill_install.py --rescue
   ```

5. Kablo çıkarken iki halkayı **ataşla birbirine değdirin (kısa devre)** ve öyle tutun.
6. Halkalar kısa devreliyken **USB kablosunu takın**.
7. Kablo takıldıktan **yaklaşık 2 saniye sonra** klavye acil moda geçer. Ataşı çekebilirsiniz.
8. Betik klavyeyi `0c45:7140` olarak bulup flaşlamayı yeniden dener.

Flaş bitince klavye kendiliğinden yeniden başlar. Betik sizden klavyede bir tuşa basmanızı ister.

## Stock yazılıma dönüş

Herhangi bir durumda fabrika yazılımına (v1.10) dönmek için:

```
sudo python3 installer/quill_install.py --stock            # klavye normal çalışıyorsa
sudo python3 installer/quill_install.py --stock --rescue   # klavye acil moddaysa
```

## İpuçları

- Flaştan önce bağlantı switch'ini **kablo** konumuna alın. 2.4G ya da Bluetooth konumundayken
  klavye USB'den birkaç saniye sonra kopar ve flaş yarıda kalabilir (klavye ROM'da güvenle bekler).
- Bir flaş yarıda kalırsa klavye ROM modunda kalır; bu güvenlidir. Betiği tekrar çalıştırmanız yeterli.
- Bir USB hub yerine bilgisayarın kendi USB portunu kullanın.
