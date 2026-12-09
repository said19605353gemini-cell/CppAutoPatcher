<img width="738" height="488" alt="image" src="https://github.com/user-attachments/assets/7323b1a3-f427-4f52-8212-b213b37cb05e" />


<img width="660" height="584" alt="image" src="https://github.com/user-attachments/assets/70a9e18d-2bf9-4043-8e82-7270429da55f" />


# CppAutoPatcher — C++20 GUI AutoPatcher & CrclistGenerator

Modern koyu temalı, **tek dosya (`.exe`) olarak harici runtime gerektirmeden (`/MT`)** çalışan native Windows **C++20 GUI AutoPatcher** ve yardımcı **Crclist Oluşturucu** araçları.

Win32 API, GDI+, WinHTTP, WinDNS, Windows CNG (`BCrypt`) ve statik WebView2 yükleyici (`WebView2LoaderStatic.lib`) kullanılarak geliştirilmiştir.

---

## Öne Çıkan Özellikler

### 1. Sadece Exe Dizini, Önceden Temizlik ve Sıralı Güncelleme Akışı
`AutoPatcher.exe` tüm ayarları, geçici dosyaları, logları ve indirdiği paketleri **kendi bulunduğu klasörün içinde** tutar; başka bir sistem klasörüne veri yazmaz. Açılışta veya sol alttaki **Yenile** butonuna basıldığında her zaman şu sıra izlenir:

1. **Eski dosyaları temizleme:** Dizindeki önceki manifest (`crclist.txt` vb.) ve duyuru (`index.html` vb.) dosyaları silinir.
2. **Güncel manifesti indirme:** Sunucudan yapılandırılmış liste dosyası (`crclist.txt` veya sunucuya özel örn. `tr2.txt`) HTTP önbelleği atlanarak (`WINHTTP_FLAG_REFRESH` + `Cache-Control: no-cache`) taze olarak indirilir ve exe dizinine yazılır.
3. **Duyuru HTML sayfasını indirme ve arayüzü güncelleme:** Sunucudan yapılandırılmış HTML dosyası (`index.html` veya örn. `duyuru.html`) exe dizinine indirilir ve gömülü WebView2 **Duyurular** paneli doğrudan yerelden (`file:///`) güncellenir.
4. **SHA-256 doğrulama ve atomik güncelleme:** Manifestteki tüm dosyalar streaming `BCrypt` SHA-256 ile kontrol edilir. Eksik veya hash değeri uyuşmayan dosyalar önce `.patchtmp` olarak indirilir; indirilen verinin hash'i doğrulandıktan sonra eski dosyanın (`READONLY` özniteliği gerekirse kaldırılıp silinerek) yerine atomik olarak taşınır.

### 2. Ağ ve DNS Dayanıklılığı
- GitHub Releases `302` yönlendirmeleri (`github.com` → `release-assets.githubusercontent.com`) tam desteklenir.
- Proxy önceliklendirmesi ve bağlantı kesilmelerinde çoklu deneme uygulanır.
- Windows `dnscache` negatif önbelleği veya sorunlu IPv6 DNS sunucuları nedeniyle `ERROR_WINHTTP_NAME_NOT_RESOLVED` (`kod=12007`) hatası alındığında `WinDNS` (`DnsQuery_W`) üzerinden sistem DNS, Cloudflare (`1.1.1.1`) ve Google (`8.8.8.8`) IPv4 A kaydı çözülür; WinHTTP bu isteği gerçek TLS SNI ve Schannel sertifika doğrulamasını bozmadan çözülen IPv4 üzerinden tamamlar.

### 3. Çoklu Sunucu, Kişiselleştirme ve Çoklu Dil
- **Sunucu Seçimi & Yedek (Failover) + `HTTP 206` Devam:** Alt çubuktaki sunucu butonları ile sunucu seçilebilir. Bir sunucudan indirilemeyen veya yarıda kesilen dosya sıradaki ayna (mirror) sunucudan destekleniyorsa kaldığı yerden (`Range`) devam eder.
- **Sunucuya Özel Dosya Adları:** Her sunucu için taban URL (örn. `.../releases/download/da/` veya `.../releases/tag/da`) yanı sıra ayrı liste adı (örn. `tr2.txt`) ve duyuru HTML adı (örn. `duyuru.html`) atanabilir. Hızlı seçim butonları (`crclist.txt`, `index.html`) ayar ekranında yer alır.
- **Özelleştirilebilir Çalıştırıcılar:** `OYUNU BAŞLAT` (varsayılan `metin2client.exe`) ve `Oyun Ayarları` (varsayılan `config.exe`) için hedef `.exe` adları GUI'den ayarlanabilir.
- **8 Dil Desteği:** Üst çubuktaki butonlardan arayüz dili anında değiştirilebilir: `TR`, `EN`, `DE`, `ES`, `PL`, `RO`, `PT`, `RU`.
- **Kalıcı Yapılandırma (`patcher.ini`):** Arayüzde seçilen son dil, son aktif sunucu ve tüm ayarlar otomatik olarak exe yanındaki `patcher.ini` dosyasına kaydedilir.
- **Tanı ve Çökme Kaydı (`syserr` + minidump):** Her oturumda exe klasörüne detaylı zaman damgalı `autopatcher_syserr.txt` yazılır; beklenmeyen çökmelerde `autopatcher_crash.dmp` oluşturulur.

### 4. Yardımcı Araçlar (`CrclistGenerator.exe` ve `CrclistGen.exe`)
- **`CrclistGenerator.exe` (GUI):** Oyun klasörünü seçerek (veya sürükle-bırak yaparak) alt klasörlerdeki tüm dosyaların SHA-256 değerlerini hesaplar, tabloda listeler, `crclist.txt` (veya istediğiniz adla) oluşturur ve isteğe bağlı olarak GitHub Release'e yüklenecek tüm dosyaları tek yükleme klasörüne toplar.
- **`CrclistGen.exe` (CLI):** Otomasyon ve batch script'ler için aynı manifest üretimini komut satırından gerçekleştirir.

---

## Proje Dosya Yapısı

```text
CppAutoPatcher/
├── CMakeLists.txt              # CMake + /MT statik CRT + statik WebView2 yapılandırması
├── index.html                  # Örnek duyuru sayfası şablonu
├── src/
│   ├── main_gui.cpp            # AutoPatcher.exe giriş noktası
│   ├── gui_window.*            # Ana pencere, butonlar, ilerleme çubuğu, GDI+ koyu tema
│   ├── news_webview.*          # Gömülü WebView2 duyuru görüntüleyici
│   ├── settings_dialog.*       # Ayarlar ve Sunucu Ekle/Düzenle pencereleri
│   ├── patch_engine.*          # Temizlik, sıralı indirme, doğrulama ve atomik değiştirme
│   ├── github_release.*        # Doğrudan Release URL ve GitHub API istemcisi
│   ├── http_client.*           # WinHTTP + WinDNS fallback + Range resume + atomik yazım
│   ├── manifest.*              # Çoklu manifest formatı ve path traversal güvenliği
│   ├── hash_utils.*            # Windows CNG (BCrypt) akışlı SHA-256 / SHA-1 / SHA-512 / MD5
│   ├── config.*                # patcher.ini okuma/yazma ve GitHub Release URL normalleştirme
│   ├── diag_logger.*           # Kalıcı autopatcher_syserr.txt ve minidump yakalayıcı
│   ├── i18n.*                  # 8 dil arayüz metinleri
│   ├── crclist_builder.*       # Klasör tarama ve manifest üretme motoru
│   ├── crclist_gen_gui.cpp     # CrclistGenerator.exe (GUI)
│   └── crclist_gen_main.cpp    # CrclistGen.exe (CLI)
└── tests/
    └── test_main.cpp           # Yerel HTTP mock sunucusu ile uçtan uca birim testleri
```

---

## Kurulum ve Derleme

### Gereksinimler
- Windows 10/11 + Windows SDK (`10.0.20348+` / `10.0.26100.0`)
- Visual Studio 2022 (`MSVC` C++20) ve CMake (`3.20+`)
- *(Opsiyonel ama önerilen)* NuGet önbelleğinde `Microsoft.Web.WebView2` (`CMakeLists.txt` `$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native` yolundan statik `.lib` dosyasını otomatik bulur)

### Derleme Komutları
```powershell
cmake -S . -B build
cmake --build build --config Release --parallel
```

Derleme çıktıları `build\Release\` klasöründe oluşur:
- `AutoPatcher.exe` — Son kullanıcı oyun klasörüne konacak bağımsız autopatcher
- `CrclistGenerator.exe` — Yönetici için GUI tabanlı liste oluşturucu
- `CrclistGen.exe` — Yönetici için CLI liste oluşturucu
- `PatcherTests.exe` — Otomatik test çalıştırıcısı

### Testleri Çalıştırma
```powershell
ctest --test-dir build -C Release --output-on-failure
```

---

## Nasıl Kullanılır? (Adım Adım Rehber)

### Adım 1: Pack ve Oyun Dosyalarını Tarayıp `crclist.txt` Üretme

**GUI ile (`CrclistGenerator.exe`):**
1. `CrclistGenerator.exe` uygulamasını açın.
2. **Klasör Seç...** butonu ile oyun istemcinizin klasörünü (örneğin içinde `pack\root.pack`, `metin2client.exe` bulunan dizini) seçin.
3. **Release asset'lerini bu klasöre de topla** seçeneğini işaretlerseniz GitHub Release'e yüklenecek tüm dosyalar (`crclist.txt`, `root.pack` vb.) tek klasörde hazırlanır.
4. **Tara ve Oluştur** butonuna tıklayın.

**Komut Satırı ile (`CrclistGen.exe`):**
```powershell
.\build\Release\CrclistGen.exe C:\OyunIstemci C:\ReleaseUpload\crclist.txt --copy-assets C:\ReleaseUpload
```

Üretilen `crclist.txt` (varsayılan) formatı:
```text
pack/root.pack/e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
metin2client.exe/ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
```
> Desteklenen diğer manifest satır formatları: `yol|<hash>`, `yol|<hash>|<boyut>` ve `<hash>  yol`.

### Adım 2: GitHub Release Üzerinden Dosyaları Yayınlama
1. GitHub deponuzda **Releases → Draft a new release** bölümüne girin ve bir etiket verin (örneğin `da` veya `v1.0`).
2. `C:\ReleaseUpload\` içindeki `crclist.txt`, pack dosyaları (`root.pack`, vb.) ve duyuru sayfası olan [index.html](index.html) dosyasını **Release assets** alanına sürükleyip yayınlayın.
3. Örnek taban adresiniz artık şudur:
   ```text
   https://github.com/KULLANICI/REPO/releases/download/da/
   ```
   *(Ayarlar'a `/releases/tag/da` bağlantısını yapıştırsanız bile program otomatik olarak `/releases/download/da/` formatına çevirir.)*

### Adım 3: `AutoPatcher.exe` Yapılandırması ve Dağıtımı
1. `AutoPatcher.exe` dosyasını oyun klasörünüze (`metin2client.exe` ve `config.exe` ile aynı dizine) kopyalayın.
2. Program açıldığında alt kısımdaki **Ayarlar (`⚙`)** ikonuna tıklayın:
   - **Sunucu Listesi / Ekle:** Sunucu adını ve indirme taban URL'sini (`.../releases/download/da/`) ekleyin. Birden fazla ayna (mirror) sunucu eklerseniz sırayla yedekli çalışır.
   - **Liste/CRC Dosyası:** Varsayılan `crclist.txt` veya kendi özel adınızı (ör. `tr2.txt`) girin.
   - **Duyuru HTML Dosyası:** Varsayılan `index.html` veya özel HTML dosya adını (ör. `duyuru.html`) girin.
   - **Oyun Exe / Ayar Exe:** Başlatılacak dosya adlarını belirleyin.
3. **Kaydet ve Güncelle** butonuna basın. Ayarlar exe yanındaki `patcher.ini` dosyasına kalıcı olarak yazılır ve güncelleme başlatılır.
4. Dağıtım yaparken oyun klasörüne yalnızca `AutoPatcher.exe` + yapılandırdığınız `patcher.ini` dosyasını koymanız yeterlidir.

---

## Sorun Giderme (`autopatcher_syserr.txt`)
Herhangi bir indirme, erişim veya çalıştırma sorununda `AutoPatcher.exe` ile aynı klasörde oluşan `autopatcher_syserr.txt` dosyasını kontrol edin:
- Hangi sunucu ve hop'un denendiğini (`[HTTP]`, `[HTTP_MEM]`, `[HTTP_FILE]`),
- DNS yedek çözümlemesini (`[DNS]`),
- Dosya doğrulama/değiştirme adımlarını (`[PATCH]`) milisaniye ve sayısal hata kodlarıyla (`[kod=...]`) doğrudan görebilirsiniz.
