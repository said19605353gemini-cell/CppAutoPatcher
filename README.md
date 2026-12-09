# C++ GUI AutoPatcher (GitHub Releases + SHA Doğrulamalı)

Native C++20 ve Win32 + GDI+ + WinHTTP + Windows CNG (`BCrypt`) ile geliştirilmiş, **tek dosya (`.exe`) olarak bağımsız çalışabilen** modern koyu temalı autopatcher.

## Özellikler

- **GitHub Releases Entegrasyonu:** Açılışta doğrudan GitHub Release üzerinden `crclist.txt` (veya `crclsit.txt`) dosyasını indirir.
- **Esnek Manifest Formatı:**
  - `pack/root.pack/<sha256>` *(önerilen ve varsayılan format)*
  - `pack/root.pack|<sha256>` veya `pack/root.pack|<sha256>|<boyut>`
  - `<sha256>  pack/root.pack` (`sha256sum` formatı)
- **SHA Doğrulama:** Windows CNG (`BCrypt`) ile SHA-256 (ayrıca uzunluğa göre otomatik algılanan SHA-1, SHA-512, MD5) akışlı (streaming) doğrulama. Büyük `.pack` dosyalarını RAM'i şişirmeden hızlıca doğrular.
- **Güvenli Güncelleme:**
  - Path traversal (`..`, mutlak yollar, Windows ayrılmış isimler) engellenir.
  - Eksik veya SHA değeri uyuşmayan dosyalar önce `.patchtmp` olarak indirilir, **indirilen dosyanın SHA değeri doğrulandıktan sonra** hedefin üzerine atomik olarak yazılır.
  - Alt klasörler (`pack/`, `data/` vb.) otomatik oluşturulur.
  - GitHub 302 yönlendirmeleri (`release-assets.githubusercontent.com`) tam desteklenir.
- **Modern Koyu Arayüz & Ayarlar Penceresi:**
  - Çift tamponlamalı, DPI uyumlu GDI+ karanlık arayüz.
  - Ayarlar penceresinden tek tıkla URL yapıştırıp (`https://github.com/kullanici/repo/releases/download/da/crclist.txt`) alanları otomatik doldurabilme (`patcher.ini` olarak kaydedilir).
- **Yardımcı Araç (`CrclistGen.exe`):** Oyun/istemci klasörünüzü tarayıp otomatik `crclist.txt` oluşturur ve isterseniz GitHub Release'e yüklenecek dosyaları tek klasöre toplar.

## Nasıl Kullanılır?

### 1. Derleme (CMake + Visual Studio)

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Derleme sonrası çıktılar `build\Release\` içinde oluşur:
- `AutoPatcher.exe` (oyun klasörüne koyacağınız ana GUI program)
- `CrclistGenerator.exe` (klasör seçip görsel arayüzle `crclist.txt` ve release dosyaları oluşturan GUI araç)
- `CrclistGen.exe` (komut satırı / otomasyon için manifest oluşturucu)
- `PatcherTests.exe` (otomatik testler)

### 2. `crclist.txt` Oluşturma (GUI veya CLI ile)

**GUI ile (`CrclistGenerator.exe`):**
1. `CrclistGenerator.exe` programını açın.
2. **Klasör Seç...** ile oyun/pack klasörünüzü seçin (veya klasörü pencereye sürükleyip bırakın).
3. İsterseniz **"Release asset'lerini bu klasöre de topla"** kutucuğunu işaretleyin; böylece GitHub Release'e yüklenecek tüm dosyalar (`crclist.txt`, `root.pack` vb.) tek klasöre kopyalanır.
4. **Tara ve crclist.txt Oluştur** butonuna tıklayın; tüm pack yolları ve SHA-256 değerleri tabloda listelenir ve `crclist.txt` kaydedilir.

**Komut satırı ile (`CrclistGen.exe`):**
Oyun dosyalarınızın bulunduğu klasör (örneğin `C:\OyunIstemci` içinde `pack\root.pack`, `client.exe` vb.) için:

```powershell
.\build\Release\CrclistGen.exe C:\OyunIstemci C:\ReleaseUpload\crclist.txt --copy-assets C:\ReleaseUpload
```

Bu komut:
1. `C:\ReleaseUpload\crclist.txt` dosyasını şu formatta üretir:
   ```text
   pack/root.pack/e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
   client.exe/ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
   ```
2. Tüm dosyaları (`root.pack`, `client.exe` vb.) `C:\ReleaseUpload\` içine toplar.

### 3. GitHub Release Oluşturma

1. GitHub deponuzda **Releases -> Draft a new release** bölümüne girin.
2. Tag olarak örneğin `da` (veya `v1.0`) verin.
3. `C:\ReleaseUpload\` içindeki `crclist.txt`, `root.pack` gibi dosyalar ile birlikte duyuru sayfası olan [index.html](index.html) dosyasını da release asset alanına yükleyip yayınlayın.
4. Artık `.../releases/download/da/crclist.txt`, `.../releases/download/da/index.html` ve `.../releases/download/da/root.pack` erişilebilir olur.

### 4. AutoPatcher Yapılandırması (Duyurular, Çoklu Sunucu, Exe İsimleri ve Çoklu Dil)

`AutoPatcher.exe` ana menüsünde:
- **Duyurular** sekmesi açılışta `https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/index.html` adresinden `index.html` sayfasını indirip gömülü WebView2 panelinde görüntüler (**İşlem Günlüğü** sekmesine tıklayarak doğrulama loglarını görebilirsiniz).
- **OYUNU BAŞLAT** butonu varsayılan olarak `metin2client.exe` dosyasını başlatır.
- **Oyun Ayarları** butonu varsayılan olarak `config.exe` dosyasını açar.
- Üst başlıktaki **8 dil butonuna (`TR`, `EN`, `DE`, `ES`, `PL`, `RO`, `PT`, `RU`)** tıklayarak arayüz dilini anında değiştirebilirsiniz.
- Alt çubuktaki **sunucu butonlarına** tıklayarak aktif indirme sunucusunu seçebilir; **`⚙`** ikonuyla sunucu ekleyip sıralayabilir, `.exe` ve `index.html` adreslerini yönetebilirsiniz.
- **Otomatik Devam (Failover + Range Resume):** Sunuculardan biri cevap vermezse veya indirme yarıda kesilirse sıradaki sunucudan (`HTTP 206` destekliyorsa kaldığı yerden) otomatik devam eder.
  - **Exe İsimleri:** Başlatılacak oyun `.exe` (`launch_exe`, varsayılan `metin2client.exe`) ve oyun ayar `.exe` (`config_exe`, varsayılan `config.exe`) isimlerini GUI'den değiştirebilirsiniz.

Tüm ayarlar `AutoPatcher.exe` yanındaki `patcher.ini` dosyasına kaydedilir. İsterseniz derleme öncesi varsayılanları [src/config.hpp](src/config.hpp) içinden de belirleyebilirsiniz.
