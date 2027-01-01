<div align="center">

<img alt="VISE — VI Script Extender" src="docs/assets/banner.jpg" width="100%">

<br/>

[![Latest Release](https://img.shields.io/github/v/release/letilav0/VISE?style=flat-square&label=Download&color=ec4899)](https://github.com/letilav0/VISE/releases/latest)
[![Fluxer Community](https://img.shields.io/badge/Fluxer-Join%20Community-5865F2?style=flat-square)](https://fluxer.gg/qVj9nZUv)
[![Windows + Linux CI](https://img.shields.io/github/actions/workflow/status/letilav0/VISE/offline-smoke.yml?branch=main&style=flat-square&label=CI&logo=githubactions&logoColor=white)](https://github.com/letilav0/VISE/actions/workflows/offline-smoke.yml)
[![Natives](https://img.shields.io/badge/1.0.2.1%20Natives-6%2C829%2F6%2C829%20Verified-f59e0b?style=flat-square)](https://letilav0.github.io/VISE/)
[![C ABI](https://img.shields.io/badge/C%2FC%2B%2B%20SDK-ABI%201.7-06b6d4?style=flat-square)](docs/abi.md)
[![Platforms](https://img.shields.io/badge/Windows%20%7C%20Linux-45%2B%20Runners%20%C2%B7%208%20Launchers-6366f1?style=flat-square)](#kurulum-30-saniye)
[![License](https://img.shields.io/github/license/letilav0/VISE?style=flat-square&color=10b981)](LICENSE)

<br/>

[English](README.md) | [Русский](README.ru.md) | **Türkçe** | [한국어](README.ko.md) | [العربية](README.ar.md) | [简体中文](README.zh-CN.md)

<br/>

[Kurulum](#kurulum-30-saniye) &nbsp;&middot;&nbsp;
[Menü Önizlemesi](#vise-menü-önizlemesi) &nbsp;&middot;&nbsp;
[Kontroller](#kontroller) &nbsp;&middot;&nbsp;
[Mod Kurulumu](#modları-kurma) &nbsp;&middot;&nbsp;
[Mod Geliştirme](#mod-yazma) &nbsp;&middot;&nbsp;
[Fluxer Topluluğu](https://fluxer.gg/qVj9nZUv) &nbsp;&middot;&nbsp;
[Native Veritabanı Portalı](https://letilav0.github.io/VISE/) &nbsp;&middot;&nbsp;
[Değişiklik Günlüğü](CHANGELOG.md) &nbsp;&middot;&nbsp;
[Teknik Ayrıntılar](#teknik-genel-bakış)

</div>

---

**VISE** (*VI Script Extender*), çevrimdışı tek oyunculu GTA VI (`1.0.2.1`) için açık kaynaklı bir mod yükleyici, betik çatısı (**anında yeniden yüklenebilen Luau** + **C++ `.asi`/`.so`** + **ViceHook ve ScriptHook-VI mod uyumluluğu**) ve yerleşik trainer menüsüdür (`vise-menu.asi`).

**VODKA**, **LarpCity**, **CNF-Larp**, **DILIH**, **Jaxe**, **Sousa**, **LARPSLOP**, **ReVIctory**, **Vesper**, **VIctory** ve **Linux (`PengVIn` / `xmem`)** üzerinde kutudan çıktığı gibi çalışır; **VODKA Launcher** ve **AmericasLauncher** sürümleri de dahildir. Oyunun exe dosyasına yama yapmaz, ek bağımlılık gerektirmez; sürükleyip bırakmanız yeterlidir. Mod sürümleri, sorun giderme ve betik tartışmaları için resmî [**VISE Fluxer Topluluğu**](https://fluxer.gg/qVj9nZUv)'na katılın.

---

## Kurulum (30 Saniye)

### Windows

Kurulum araçları şunları tanır: Aura, VODKA ve VODKA RDNA, Tequila, LarpCity, CNF-Larp, Larp-AMD, DILIH, Jaxe, Sousa, MiniXS, LARPSLOP, GIMZZY, ReVIctory, Vesper, VIctory, Foxhound, Darner, OceanDrive, Anachronic ve DarlingLucia, JustCity, Clancy, Kestrel-Next ile Project ReVIve gibi yeni forklar.

- **VODKA `0.7.0+` veya Ignition `1.3.11` mi kullanıyorsunuz?** VODKA, yerleşik bir **Mods → VISE** yönetici sekmesi içerir; Ignition'ın **Mods** sekmesi ise VISE'ı tek tıkla otomatik kurup güncelleyebilir.
- **Elle kurulum / tek tıkla kurulum:**
  1. [**Releases**](https://github.com/letilav0/VISE/releases/latest) sayfasına gidin ve **`VISE-Runner-Bundle-*-windows-x64.zip`** dosyasını indirin *(VISE Core + yerleşik **VISE Menü** + **PC Fare ve Klavye (`vise-mnk.asi`)** + **Çalışma Zamanı VFS (`vise-vfs.asi`)** + **Çalışma Zamanı Dokuları (`vise-textures.asi`)** + **Luau betik yükleyici** + **ViceHook/ScriptHook-VI uyumluluğu** + **`Install-VISE.cmd`** içerir)*.
  2. **ZIP dosyasının tamamını çıkarın ve `Install-VISE.cmd` dosyasına çift tıklayın.** Önceden var olan `xinput1_4.dll` dosyasını yedekler; `vise.ini`, eklenti ayarları ve özel modlarınızı korur. Ayrıca `Install-VISE.cmd /install "<dir>"` ve `/uninstall "<dir>"` komutlarını kullanabilir veya dosyaları runner çalıştırılabilir dosyasının yanına kopyalayabilirsiniz.

Otomatik algılama; VODKA Launcher, Tequila Launcher, AmericasLauncher, Ignition, XSEmu, VILauncher, ViceLauncher, MiniXS Launcher ve LARP Launcher'ı kapsar. İşaretli bir `bin\` klasörü veya bir AmericasLauncher derleme dizini tek bir uygun çalıştırılabilir dosya içeriyorsa, yeniden adlandırılmış bir runner'ı da bulabilir. Bir klasör yalnızca ham GTA VI oyun verisi içeriyorsa, bunun yerine runner'ı barındıran klasörü seçin.

| Runner | Dosyaların bırakılacağı yer |
| :--- | :--- |
| **VODKA / VODKA Launcher** | `vodka.exe` dosyasını içeren klasör *(`Install-VISE.cmd` tarafından otomatik algılanır)* |
| **Tequila / Tequila Launcher** | `tequila.exe` dosyasını içeren klasör, `tequila-launcher.exe` dosyasının yanı *(`Install-VISE.cmd` tarafından otomatik algılanır; `native\` klasörü değil)* |
| **Aura** | v1.1.0'da `AURA\engine\`, `aura.exe` dosyasının yanı |
| **LarpCity / CNF-Larp / Larp** | `Larp\bin\` *(`larp.exe` ile aynı klasör)* |
| **DILIH / Jaxe / Sousa / MiniXS** | Runner çalıştırılabilir dosyasını içeren klasör (örneğin bir paketin `bin\` klasörü) |
| **AmericasLauncher** | `%LOCALAPPDATA%\AmericasLauncher\sources\<runner>\` altında veya yapılandırılmış özel runner dizininde, kurulu ya da derlenmiş runner'ın yanı |
| **LARPSLOP** | `LARPSLOP\` *(`larp.exe` ile aynı klasör)* |
| **ReVIctory / VIctory** | `revictory.exe` veya `victory.exe` dosyasını içeren klasör |
| **Vesper** | `vesper\` *(`vesper.exe` ile aynı klasör)* |
| **Coroq (`v1.5.1+`) / Kelvaroq** | Script-hook kipi *(`xinput1_4.dll` dosyasını yok sayar)*: `VISE-Kelvaroq-*-windows-x64.zip` arşivini kendi klasörüne çıkarın ve `vise_kelvaroq_hook.dll` dosyasını Coroq'ta **Mods → Add a mod...** (`coroq_on_title_mapped`) ya da Kelvaroq'ta **Mods → Add a script hook.** ile ekleyin ([docs/kelvaroq.md](docs/kelvaroq.md)) |
| **Linux (`PengVIn` / `xmem` / Linux Vesper)** | `./Install-VISE.sh` çalıştırın *(PengVIn Proton `run.sh` veya yerel `LD_PRELOAD` — aşağıya bakın)* |

   Runner klasörünüzde artık runner `.exe` dosyasının yanında `xinput1_4.dll`, `vise_core.dll`, `vise.ini`, `profiles/`, `plugins/` ve `scripts/` bulunmalıdır.
3. **Oyunu normal şekilde başlatın.** Trainer'ı kurduysanız shader derlemesinin bitmesini bekleyin, ardından **`Insert`** tuşuna basın *(temiz kurulumda varsayılan; güncellemede **`F4`** korunur)* ve VISE Menü'yü açın.

[VODKA 0.7.0](https://github.com/skuza-oss/vodka/blob/v0.7.0/README.md#mods) üzerinde, kurulumdan sonra VISE yükleyicisini, eklentilerini ve Luau betiklerini yönetmek için **Mods → VISE** sekmesini açın. Başlatıcının **Native mods** anahtarı ayrı olan `mods/` yükleyicisini denetler.

`Install-VISE.cmd`, yukarı ve aşağı oklarla etkileşimli bir trainer seçici açar (**VISE Menü**, **Kerosene + VISE Menü**, yayın arşivindeki sabit `optional/kerosene.zip` dosyasından çevrimdışı kurulan **yalnızca Kerosene**, veya **None**; sormadan geçmek için `--no-trainer`). Kerosene (`F4`) ile VISE Menü (`Insert`) birlikte kalsın diye `ViceHook.ini` yazar (`reload_key=145`, Scroll Lock). Yeni bir `vise.ini`, `enable_overlay = true` ve `game_tick = frame` değerlerini açar ve `[luau]` altında `max_scripts = 64` yazar. ViceHook ve Kerosene bindirmesi `enable_overlay = true` ister.

**Yükleyici çakışmaları.** VISE'ın `xinput1_4.dll` dosyasını runner çalıştırılabilir dosyasının yanında tutun. Başka bir mod yükleyicisinin `xinput1_4.dll` dosyası onu değiştirir. Düz `.asi` modlarını runner'ın `plugins/` dizinine, `.luau` betiklerini ise `scripts/` dizinine koyun.

**Sürüm dosyaları.** Windows'ta veya Wine/Proton ile oynamak için `VISE-Runner-Bundle-<version>-windows-x64.zip` dosyasını kullanın. `VISE-Kelvaroq-<version>-windows-x64.zip` dosyasını **Kelvaroq ve Coroq** script-hook kurulumları için kullanın (hem `kelvaroq_on_title_mapped` hem `coroq_on_title_mapped` dışa aktarır). Yerel Linux runner'ları için `VISE-Linux-Runner-Bundle-<version>-linux-x64.tar.gz` dosyasını kullanın. `VISE-Offline-Luau-<version>-windows-x64.zip` arşivi, mod geliştirme ve test için SDK'yı ve çevrimdışı ana bilgisayar programlarını içerir.

> **Çalıştığını doğrulayın:** Bir kez başlattıktan sonra runner `.exe` dosyasının yanında bir `vise.log` dosyası belirir. `matched target image: build='1.0.2.1'` satırını ve trainer'ı kurduysanız `loaded plugin 'vise-menu.asi'` satırını görmelisiniz.

### Linux (`PengVIn` / `xmem` / Linux Vesper)

1. [**Releases**](https://github.com/letilav0/VISE/releases/latest) sayfasından **`VISE-Runner-Bundle-*-windows-x64.zip`** arşivini açın *(**PengVIn** Proton/Wine `run.sh` ve tam DX12 bindirme için)* veya **`VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz`** arşivini açın *(yerel Linux ELF `pengvin` / `xmem` için)*, ardından tek adımlı kurucuyu çalıştırın:
   ```bash
   ./Install-VISE.sh --install /path/to/runner   # ya da ./Install-VISE.sh ile PengVIn / xmem kendiliğinden bulunur
   ```
2. Runner'ı başlatın:
   ```bash
   # PengVIn (Proton / Wine run.sh):
   cd ~/Games/PengVIn && ./run.sh play 'WINEDLLOVERRIDES=mmdevapi=b;d3dcompiler_47=n,b;xinput1_4=n,b;winemenubuilder.exe=d'

   # Yerel Linux ELF (yerel PengVIn / xmem):
   cd /path/to/native-runner && LD_PRELOAD="$PWD/libvise_core.so" ./xmem
   ```
   PengVIn kurulumu, SteamOS başlatma seçenekleri ve sorun giderme için [docs/linux-runner-guide.md](docs/linux-runner-guide.md) dosyasına bakın.

---

## Kontroller

| Eylem | Klavye | Kumanda (Xbox / PlayStation DualSense) |
| :--- | :--- | :--- |
| **VISE Menü'yü Aç / Kapat** | `Insert` *(temiz kurulum)* veya `F4` *(güncelleme)* | `LB / L1 + D-Pad Sağ` veya `RB + D-Pad Sol` *(özelleştirilebilir)* |
| **Ortak Mods Merkezi (UI Kit)** | [`F7` (varsayılan)](docs/ui/kit.md#one-mods-menu-for-every-mod) | `RB + D-Pad Aşağı` / `R1 + D-Pad Aşağı` |
| **Oyun İçi Native Konsolu** | `~` *(`vise-console.asi` dosyasını etkinleştirin)* | — |
| **Gezin** | `Ok Tuşları` veya `Numpad 8 / 2 / 4 / 6` | `D-Pad` / `Sol Analog` |
| **Seç / Aç-Kapat** | `Enter` veya `Numpad 5` | `A` / `Çarpı` |
| **Geri** | `Backspace` veya `Numpad 0` | `B` / `Daire` |
| **Hızlı Kaydırma / Atlama** | `PageUp` / `PageDown` / `Home` / `End` | — |
| **Favori / İkincil** | `F7` veya `Numpad *` | `X` / `Kare` |
| **Hızlı Kısayollar** | *Varsayılan olarak kapalı* — **Settings -> Quick Hotkeys** altında isteğe bağlı atanabilir (`Noclip`, `Freecam`, `First-Person`, `Waypoint TP`, `Heal + Repair`; üçüncü taraf kancalarla çakışma yok) | — |
| **Fare Bakışı Kilidi (`vise-mnk.asi`)** | `F2` *(varsayılan olarak etkin; `LMB` Ateş/Gaz, `RMB` Nişan/Fren, `X` -> Xbox `X` QTE düzeltmesi; yerel F&K runner'larında ve donanım kumandalarında otomatik bekleme)* | Otomatik öncelik |

Tüm tuş atamaları, ADS hassasiyet ayarı ve `plugins/vise-mnk.ini` başvurusu: **[PC Fare ve Klavye Kontrol Kılavuzu](docs/mnk-controls.md)**.

---

## Modları Kurma

- **C++ / C modları (Windows'ta `.asi`, Linux'ta `.so`):** runner `.exe` dosyasının yanındaki **`plugins/`** klasörüne bırakın. VISE SDK'sı olmadan derlenmiş düz ASI modları da buraya konur; VISE bunları yüklü tutar ancak çağırmaz.
- **Luau betik modları (`.luau`):** **`scripts/`** klasörüne bırakın — değişiklikler oyunu yeniden başlatmadan **oyun içinde otomatik olarak yeniden yüklenir**!
- **Gevşek varlık ve veri geçersiz kılmaları (`plugins/vise-vfs.asi` ile `mods/` ve `mods/stream/`):**
  - **Bağlama noktası geçersiz kılmaları (`mods/<mount>/<path>`):** gevşek `.meta`, `.xml`, `.ymt` veya `.rpf` geçersiz kılmalarını `mods/<mount>/<path>` içine bırakın (örn. `mods/common/data/handling.meta`, `common:/data/handling.meta` dosyasını; `mods/platform/...`, `platform:/...` yolunu; `mods/g/...`, `g:/...` yolunu geçersiz kılar).
  - **Tek dosyalı akış geçersiz kılmaları ve eklentiler (`mods/stream/`):** tek tek RAGE9 akış dosyalarını (`.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt` vb. — alt klasörler desteklenir) doğrudan `mods/stream/` içine bırakarak stok akış varlıklarını geçersiz kılın veya **hiç `.rpf` kopyalamadan** yepyeni eklentiler kaydedin! **[VFS ve Akış Modlama Kılavuzu](docs/vfs-modding-guide.md)**'na bakın.
- **Özel nesne / silah dokuları (`plugins/vise-textures.asi` ile `mods/textures/*.dgtex`):** `scripts/stream-texture/stream_texture.py` ile (bir PNG ve stok şablondan) üretilen doku ekleme dosyalarını `mods/textures/` içine bırakın ve kopyalanmış bir modelin yuvalarını `stream_texture.py slot` ile bunlara yönlendirin. Hiçbir oyun dosyası değiştirilmez. **[Özel Dokular](docs/custom-textures.md)** sayfasına bakın.
- **Bağımsız özel silahlar (Luau'da `vise.weapon.register`):** stok bir şablondan, kendi etiketi, simge değişimi ve yerel bırakma kimliğiyle yeni bir silah hash'i ve weaponspec/öğe hash'i kaydedin; arşivi yeniden oluşturmak gerekmez. **[Özel Silahlar](docs/custom-weapons.md)** sayfasına bakın.
- Bir modu silmeden devre dışı bırakmak mı istiyorsunuz? Onu `plugins/disabled/` veya `scripts/disabled/` klasörüne taşıyın (ya da betikleri / VFS yönlendirmesini VISE Menü içinden anında açıp kapatın).

---

## VISE Menü Önizlemesi

VISE'ın kendi genel SDK'sı ile yazılmış yerleşik trainer (`plugins/vise-menu.asi`, yalnızca `KERNEL32.dll` kullanan statik içe aktarımlar) şunları içerir: 25 sınıfta **402 araç** (**329** temel model + **73** Polis, Servis ve Askerî varyant, Ada/`0xHash` ile Oluşturma, kalıcı **Garajım**, Yol Tutuş/Drift/Duruş, mod mağazası, boyalar, plakalar, sınırsız nitro/yakıt), **Hikâye Akışı (`220` adlandırılmış görev / `266` düğüm + `105` Betik Aşaması Kataloğu)**, **Animasyon Oynatıcı (48+ ön ayar + özel dict/clip)**, **İnsan Ölçeğinde Nesne Oluşturucu ve Kayıtlı Nesne Setleri**, **Çökmesiz NPC Model Değiştirici, Gardırop ve Kayıt Koruması** (Rastgeleleştirici ve yuva kilitleriyle **2.319** yaya + **6.311** Gardırop öğesi), **742 doğrulanmış Senaryo**, **117 silah** + **Eğlenceli Silahlar**, **Antrenman ve Fitness** seviyeleri, **17 Kum Havuzu Oyuncağı**, **2.757 doğrulanmış Leonida Dünya Noktası**, **Protagonist Temel Statları / Sınırsız Odak / Suç Profili / Aranma Isısı / Jason ve Lucia İlişkisi**, **Cüzdan/Banka/Saklama Parası ve Transferler**, **Serbest Kamera / Fotoğraf Modu** (yatış, FOV, dünyayı dondurma, HUD'u gizleme), **Eklenti Performans Profilleyicisi**, **Yerel DualSense/DualShock istemleri**, **12 dil** (`en`, `ar`, `zh-CN`, `zh-TW`, `es`, `pt-BR`, `de`, `fr`, `ru`, `tr`, `ko-KR`, `vi` + `plugins/locales/`), **5 tema** ve **oyun içi Luau betik yöneticisi**:

<table>
  <tr>
    <td align="center" width="49%">
      <img src="docs/assets/vise-menu-preview.png" alt="VISE Menü — Klasik Mavi Tema" width="100%">
      <br/>
      <sub><strong>Klasik Mavi</strong> — Varsayılan GTA paleti + Telemetri HUD'u</sub>
    </td>
    <td align="center" width="49%">
      <img src="docs/assets/vise-menu-vicedusk.png" alt="VISE Menü — Vice Alacakaranlığı Teması" width="100%">
      <br/>
      <sub><strong>Vice Alacakaranlığı</strong> — Neon gün batımı paleti + Telemetri HUD'u</sub>
    </td>
  </tr>
</table>

---

## Teknik Genel Bakış

**VISE**, MIT lisanslı eksiksiz bir GTA VI (`1.0.2.1`) modlama platformudur. Asgari bir çekirdek çalışma zamanı (`vise_core.dll` / `libvise_core.so`), yalnızca eklemeli **C11/C++20 SDK (`ABI 1.7`)**, korumalı alanlı **Luau (`0.748`)** motoru, **iki katmanlı VFS**, **oyun içi Native Konsolu ve Canlı Native Çağrı İzleyicisi** ile hazır bir **ViceHook `0.10.1` (77 dışa aktarım, Kerosene uyumlu) ve ScriptHook-VI uyumluluk katmanı** üzerine kuruludur; oyun çalıştırılabilir dosyasına yama yapılmaz, oyun dosyası paketlenmez ve sevk edilen 7 `.asi` eklentisinin tamamında yalnızca **`KERNEL32.dll`** statik içe aktarımları bulunur.

| Sütun | Yetenekler |
| :--- | :--- |
| **C/C++ SDK (`ABI 1.7`) ve Kancalar** | Yalnızca eklemeli `ABI 1.0 -> 1.7`: canlı ana bilgisayar günlüğü halka tamponu (`read_log`, `ABI 1.7`), yerel oyun fonksiyonu kancalama (otomatik x64 trambolin, RIP göreli yeniden yazma, iş parçacığı askıya alma ve boşaltma temizliğiyle `register_hook` / `unregister_hook` — [docs/hooks.md](docs/hooks.md)), işbirlikçi fiber'lar (`ABI 1.4`), ImGui kullanmayan 2B HUD çizim API'si, klavye geri çağrıları, yerel duraklatma menüsü geri çağrıları (`ABI 1.5`), çift yönlü C++ <-> Luau JSON olay yolu (`ABI 1.3`), `vise_menu_ext_v1` (`ABI 1.2`) ve doğrudan `vise_core_get_gameui_api` C tablosu ([docs/ui/c-abi.md](docs/ui/c-abi.md)). |
| **Canlı Tersine Mühendislik, Konsol ve Native Çağrı İzleyicisi** | Yerleşik **Oyun İçi Native Konsolu** (`~`, `vise-console.asi`, [docs/native-console.md](docs/native-console.md)): canlı `vise.log` akışı (`ABI 1.7`), doğrulanmış tüm **6.829 / 6.829** `1.0.2.1` native'i üzerinde Tab ile otomatik tamamlama, canlı `me`/`veh`/`pos`/`$last` değişkenleri, türlü bağımsız değişken hazırlama ve hataya karşı korumalı bellek `peek`; ayrıca hem oyun betiği dağıtımını hem de mod çağrılarını izleyen, `unnamed_only` native araştırma filtresi, izin/engel listesi, hash başına kısıtlama ve `.log`/`.jsonl` dökümleri sunan, ek yükü sıfır olan **Canlı Native Çağrı İzleyicisi** ([docs/native-tracer.md](docs/native-tracer.md)). Bunlara **1.051 denetlenmiş ABI farkı**, **648 ikili düzeyde kanıtlanmış adsız native keşfi** ve aranabilir [Native Veritabanı Portalı](https://letilav0.github.io/VISE/) destek verir. |
| **ViceHook `0.10.1` (Kerosene) ve SHVI Uyumluluğu** | Temiz oda MIT **`ViceHook.dll` (`0.10.1`, 77 dışa aktarım, `getHookVersion` `0x000A01`, önceki sıra numaraları korunur)**: gerçek DX12 GPU dokuları (`createTexture`/`drawImage`), ViceHook'un kendi bindirme çizimi (DirectWrite yazı tipleri, `drawTextFont`/`drawPoly`/`drawImageAdd` uzantıları), canlı oluşturma tutamacı yoklaması, çoklu monitör `gameInView()`, `plugins/` içinde yerleşik **ScriptHook-VI (`ABI 1.0–1.14`)** yükleyicisi ([docs/compat-layer.md](docs/compat-layer.md)), harici `ViceHook.dll` yükleyicileriyle otomatik birlikte çalışma, düz `.asi` korunumu, başlangıç örnekleri ve C/C++ taşıma başlıkları ([docs/migrating-to-vise.md](docs/migrating-to-vise.md)). |
| **Anında Yeniden Yüklenen Luau (`0.748`) ve Mod Test Kiti** | 60+ FPS `game_tick = frame` ile korumalı alanlı `vise-luau.asi` (yalnızca `KERNEL32.dll`) ve `libvise-luau.so`; `require()` standart kütüphanesi (`world_nav`, `mission_flow`, `npc_director`, `body_prop`, `ui_kit`, `debug_draw`, `spawn_hooks`), anında yeniden yüklemede durum korunumu (`vise.hot`), modlar arası dışa aktarımlar (`vise.exports`), `vise.time`, `vise.story.*`, hata yalıtımlı NPC/araç oluşturma yakalama (`vise.spawn.*`, [docs/spawn-intercept.md](docs/spawn-intercept.md)), 3B uzamsal `.wav`/`.opus` ses (`vise.audio.play_at`), mod başına hikâye kaydı blob'ları (`save_get`/`save_set`), `VISE::_ADD_CASH` / `_CREATE_PED` / `_CREATE_VEHICLE` / `_CREATE_OBJECT` / `_START_GPS_ROUTE` / `_SHOW_SUBTITLE` / `_WARDROBE_*` / `_FLOW_RUN` / `_FLOW_PASS_NODE`, **85 sıkı doğrulanmış betik**, VS Code IntelliSense (`sdk/vscode/`) ve çevrimdışı **Mod Test Kiti** (`vise-manage test` + GitHub Actions CI denetimi, [docs/mod-testing.md](docs/mod-testing.md)). |
| **Yerel Oyun Arayüzü, Telefon, Harita ve Radyo** | Rockstar tarzında özgün duraklatma ekranları, Ayarlar satırları, HUD bildirimleri/istemleri, **dinamik metin hash'leri (`text_set` / `text_clear`)**, **telefon ana ekranı yaşam döngüsü (`phone_screen_state` / `phone_overlay_set`, Luau `vise.gameui.phone.screen_state` / `overlay_set`)**, **çok sayfalı özel iFruit Telefon uygulamaları (en fazla 32) + 60–144 FPS Canlı RGBA8 Tuval + yerel `UiCallScreen` telefon araması kancaları** ([docs/ui/phone.md](docs/ui/phone.md)), özel duraklatma haritası filtre satırları, iç içe gruplar, blip simgeleri/stilleri/hedefi ([docs/ui/map.md](docs/ui/map.md)) ve özel radyo istasyonları ([docs/ui/radio.md](docs/ui/radio.md)). |
| **Erken Çalışma Zamanı VFS ve Akış** | `vise-vfs.asi`, eklenti yüklenirken erkenden devreye girer: 1. Katman `mods/<mount>/<path>` geçersiz kılmaları (`fiDevice`) ve 2. Katman `mods/stream/` tek dosyalı RAGE9 akış geçersiz kılmaları + başlangıçta `addon/` `.zdr` model kaydı; hiç `.rpf` yeniden paketlemesi gerekmez ([docs/vfs-modding-guide.md](docs/vfs-modding-guide.md)). |
| **Çalışma Zamanı Doku Ekleme (`vise-textures.asi`)** | `mods/textures/` içindeki `.dgtex` doku dosyalarını oyunun DirectStorage doku havuzu okumaları üzerinden sunar (havuz dokuları eklenir veya değiştirilir, hiçbir oyun dosyasına dokunulmaz); `scripts/stream-texture`, stok şablonlar kullanarak PNG'lerden `.dgtex` dosyaları üretir ve kopyalanmış `.zdr` gölgelendirici yuvalarını bunlara yönlendirir ([docs/custom-textures.md](docs/custom-textures.md)). |
| **Platformlar Arası Çekirdek, Bindirme ve Girdi** | Yerel Windows x64 (`xinput1_4.dll` vekili + SEH yığın taşması hata koruması) ve yerel Linux x86_64 (`LD_PRELOAD` `libvise_core.so` + POSIX sinyal koruması); `Present1`/`ResizeBuffers1` kancalamalı DX12 ImGui bindirmesi, `_TYPELESS` RTV/PSO normalleştirme, yazı tipi SRV korunumu, ayrık 8 yuvalı kare halkası ve **ReShade 6.8+ / RenoDX HDR / OptiScaler / Streamline / AMD FSR FG** için swapchain kendini onarımı; yerel **PlayStation DualSense/DualShock SDL3** desteği + evrensel `vise-mnk.asi`. |
| **Canlı Oyun İçi ve Otomatik Doğrulama** | CNF-Larp, Larp, LarpCity, LARPSLOP, ReVIctory, Vesper, VIctory, VODKA ve Linux (`xmem`) üzerinde `1.0.2.1` ile **oyun içinde canlı doğrulandı**; bkz. **[Canlı Oyun Doğrulama Matrisi](docs/live-verification.md)** (`skipped=0` ile doğrulanmış **6.829 / 6.829** canlı native işleyicisi, DX12/ReShade/HDR/AMD FSR FG bindirmesi, DualSense SDL3, erken VFS bağlamaları, Hikâye Akışı ve Kayıt Koruması ile hikâye kaydı blob'ları); ayrıca Windows MSVC `/WX`, Linux GCC ASan+UBSan+LSan ve Linux Clang `-Werror` üzerinde otomatik CTest'ler, `11/11` depo bütünlüğü denetimi ve CLI birim testleri. |

---

## Uygulama Durumu

| Bileşen | Durum | Doğrulama |
| :--- | :--- | :--- |
| Genel C11 ABI (`1.7`) ve C++20 SDK (`sdk/`) | **Canlı ve Doğrulanmış** | Yalnızca eklemeli ABI `1.0 -> 1.7` (`log_read`, `hooks`, `pause_menu`, `fibers`, `overlay_draw`, `keyboard`, `events`), C11 x64 `_Static_assert` düzen korumaları, `<vise_natives.hpp>` (6.829 sabit), `<vise_game.hpp>`, `<vise_story.hpp>`, `vise_menu_ext_v1` ABI `1.2`, `vise_core_get_gameui_api`, ViceHook/SHVI uyumluluk başlıkları (`sdk/compat/`), VS Code Modcu Kiti (`sdk/vscode/` + 6.829 native'lik `sdk/luau/vise.d.luau`) |
| Saf Windows Çekirdeği (`core/` + `adapters/xinput1_4/`) | **Canlı ve Doğrulanmış** | Betik iş parçacığı satır içi sapması (`0x03DE2550`), 128 baytlık AVX2 dönüş tamponu, `.pdata` sınırlı **6.829 / 6.829** native doğrulaması (`skipped=0`), ReShade 6.8+ / RenoDX HDR / OptiScaler kendini onarımlı DX12 `Present1`/`ResizeBuffers1` bindirmesi, Canlı Native Çağrı İzleyicisi, Win32 fiber'ları, `SetThreadStackGuarantee` yığın taşması kurtarmalı Windows SEH hata koruması, 7 sıra numaralı `xinput1_4.dll` vekili |
| Yerel Linux Çekirdeği ve Luau (`adapters/linux_preload/`, `plugins/luau/`) | **CI ile Doğrulanmış (`ubuntu-latest`)** | `libvise_core.so` ve `libvise-luau.so` ELF64 `-Werror` derlemeleri ve dışa aktarılan sembol denetimleri, `/proc/self/maps` PE64 tarayıcısı, `ms_abi` + 128 baytlık AVX2 köprüsü, W^X `mmap` sapması, X11 kullanmayan `evdev` girdi arka ucu, `dladdr` telemetrili Linux POSIX (`SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`) hata yalıtımı, `vise.adapter.linux_portability` |
| ViceHook ve ScriptHook-VI Uyumluluğu (`compat/`) | **Canlı ve Doğrulanmış** | Temiz oda MIT `ViceHook.dll` + yerleşik SHVI ABI `1.0–1.14` yükleyicisi, harici `ViceHook.dll` ile birlikte çalışma ve geçişli içe aktarma denetimleri, `vise.compat.*` ve `vise.compat.stress.*` CTest'leri |
| `1.0.2.1` Native Denetimi, 13 Derin Tersine Mühendislik Belgesi ve ECS Haritası (`profiles/`, `docs/`) | **%100,0 Denetlendi** | 58 ad alanında **6.829 / 6.829** native denetimi + **13** derin tersine mühendislik alt sistem başvurusu + **1.051** ABI farkı (`ragetools-diff-report.md`, `ragetools-pr-patches.json`) + 3 turda **648** ikili düzeyde kanıtlanmış adsız native keşfi (`349` 1. Tur + `110` 2. Tur + `189` 3. Tur) + **494** sabit alanlı (159 kimlik) ve **357** çok biçimli (68 genel kimlik) ECS erişimcisi |
| Canlı `vise-menu.asi` Trainer ve `vise-console.asi` (`plugins/`) | **Geliştirildi ve Doğrulandı** | **402** araç (329 temel + 73 Polis, Servis ve Askerî ön ayar + Ada/`0xHash` ile Oluşturma + **Garajım**), **117** silah, **Antrenman ve Fitness** ile **17 Kum Havuzu Oyuncağı**, **Kayıtlı Nesne Setleri**, **Hikâye Akışı** (`220` adlandırılmış görev / `266` düğüm + `105` Aşama Kataloğu), **Kayıt Koruması**, **48+** Animasyon Oynatıcı, Yol Tutuş/Drift/Duruş, Serbest Kamera/Fotoğraf Modu, Eklenti Performans Profilleyicisi, **10** dil + `plugins/locales/`, Yerel DualSense SDL3 istemleri, Gardırop Rastgeleleştirici ve yuva kilitleri, Suç Kaydı/Profili/İlişki, sağlamlaştırılmış Cüzdan/Banka/Saklama parası, ayrıca `~` Oyun İçi Native Konsolu (canlı `vise.log` akışlı `vise-console.asi`); sevk edilen 7 `.asi` eklentisinin tamamı yalnızca `KERNEL32.dll` kullanır olarak doğrulandı |
| Luau Çalışma Zamanı, 85 Sıkı Doğrulanmış Betik ve Mod Test Kiti (`plugins/luau/`, `scripts/`, `hosts/mod-test/`) | **Canlı ve Doğrulanmış** | `vise.hot`, `vise.exports`, `vise.time`, `vise.story`, `vise.spawn.*`, `vise.audio.play_at`, `vise.gameui`, `debug_draw`, oynanış kütüphaneleri (`world_nav`, `mission_flow`, `npc_director`, `body_prop`) içeren `vise-luau.asi` (yalnızca `KERNEL32.dll`) ve `libvise-luau.so` (Luau `0.748`), **85** sıkı doğrulanmış `.luau` betiği (`validate-luau-scripts.py --strict --check`) ve `vise-mod-test` çevrimdışı mod test çalıştırıcısı (`vise-manage test`) |
| Araçlar, Örnekler, Geliştirici Portalı ve CI (`scripts/`, `examples/`, `site/`) | **CI ile Doğrulanmış** | `vise-manage.{py,ps1,sh}` (`install`/`doctor`/`mods`/`toggle`/`mnk`/`diff`/`plugins`/`scripts`/`new-mod`/`test`/`lookup`/`validate`), `Install-VISE.cmd` (45+ runner ve 8 başlatıcı), GitHub Pages portalı ([`site/`](site/)), **152** Windows + Linux CTest paketi (MSVC `/WX`, GCC ASan+UBSan+LSan, Clang `-Werror`) + `11/11` depo bütünlüğü ve `83` CLI birim testi |

---

## Mimari

```mermaid
flowchart LR
    subgraph WinLive["Windows x64 Runtime (Verified Live on 1.0.2.1)"]
        WinRunner["Windows Runner (45+ Forks / 8 Launchers)"] --> Proxy["xinput1_4.dll Proxy"]
        Proxy --> CoreDLL["vise_core.dll + SEH Guard + Native Tracer + DX12 Present1 Overlay"]
        CoreDLL -- "x64 Inline Hook (0x03DE2550)" --> ScriptThread["Game Script Thread + 6,829/6,829 Verified Natives"]
    end

    subgraph LinuxLive["Linux x64 Runtime (ubuntu-latest CI Verified)"]
        LinuxRunner["Linux Runner (xmem / Linux Vesper)"] -- "LD_PRELOAD" --> CoreSO["libvise_core.so (POSIX Signal Guard + ms_abi)"]
        CoreSO -- "W^X Inline Hook (0x03DE2550)" --> ScriptThread
    end

    subgraph Offline["Automated Test Suite (152 CTests — Win + Linux CI)"]
        OfflineHost["Offline Hosts (smoke / mod-test / sdk-host / dx12-fixture)"] --> OfflineCore["vise::offline_core"]
    end

    CoreDLL -- "C ABI 1.7" --> ViseMenu["vise-menu.asi (402 Vehicles, Missions, DualSense SDL3)"]
    CoreDLL -- "C ABI 1.7" --> ViseConsole["vise-console.asi (~ Live Native Console + Log Feed)"]
    CoreDLL -- "C ABI 1.7" --> ViseVfs["vise-vfs.asi (Early Layer 1 + Layer 2 Stream/Addons)"]
    CoreDLL -- "C ABI 1.7" --> Compat["ViceHook.dll (0.10.1 / 77 exports) + ScriptHook-VI Plugins"]
    CoreDLL -- "C ABI 1.7" --> NativeMods["plugins/*.asi (C11 / C++20)"]
    CoreSO -- "C ABI 1.7" --> LinuxMods["plugins/*.so (C11 / C++20)"]
    CoreDLL -- "C ABI 1.7" --> LuauASI["vise-luau.asi (KERNEL32-only)"]
    CoreSO -- "C ABI 1.7" --> LuauSO["libvise-luau.so"]
    OfflineCore -- "C ABI 1.7" --> NativeMods
    OfflineCore -- "C ABI 1.7" --> LuauASI
    OfflineCore -- "C ABI 1.7" --> LuauSO
    LuauASI --> Scripts["scripts/*.luau (Hot-Reload + GameUI + Spawn Hooks + 3D Audio)"]
    LuauSO --> Scripts
```

Tasarım ayrıntıları, ömür kuralları ve GTA VI motor iç yapıları için [docs/architecture.md](docs/architecture.md), [docs/architecture/gta6-scarlett-ecs-reference.md](docs/architecture/gta6-scarlett-ecs-reference.md), [docs/abi.md](docs/abi.md), [docs/natives-abi-1.1.md](docs/natives-abi-1.1.md) ve [docs/linux-runner-guide.md](docs/linux-runner-guide.md) dosyalarına bakın.

---

## Hızlı Kurulum ve Tanılama (`vise-manage`)

**Arapça, Korece veya Vietnamca desteği olmayan bir sürüme geri dönme**

`vise-manage` ile yapılan kurulumlarda, sürümü düşürmeden önce güncel çalışma kopyasındaki ilgili aracı çalıştırın. `python scripts/vise-manage.py uninstall --target "<runner>" --dry-run` ile önizleyin, ardından kaldırmak için `python scripts/vise-manage.py uninstall --target "<runner>"` komutunu çalıştırın. `plugins/locales/` içindeki özel `ar.json`, `ko-KR.json` veya `vi.json` dosyalarının yerinde durduğunu ya da geri yüklendiğini kontrol edin. Eski kaldırıcılar bilinmeyen dil paketlerinin kayıtlarını silebilir. Bu zaten olduysa güncel dosyanın bir kopyasını saklayın ve çevirinizi yedeğinizden ya da varsa ilgili `.pre-vise.bak` dosyasından elle geri alın.

VISE'ı güvenle kurmak, runner sağlığını ve `vise.log` dosyasını tanılamak, eklentileri/betikleri açıp kapatmak, yeni bir mod iskeleti oluşturmak, `1.0.2.1` native/varlık kataloglarında çevrimdışı arama yapmak (`lookup`) veya Luau betiklerini sıkı biçimde doğrulamak (`validate`) için sıfır bağımlılıklı Python 3 CLI'ını (`vise-manage.ps1` / `vise-manage.sh` üzerinden `scripts/vise-manage.py`) kullanın — [docs/installer-cli.md](docs/installer-cli.md) ve [docs/getting-started.md](docs/getting-started.md) dosyalarına bakın:

```powershell
# Windows (VODKA / LarpCity / DILIH / ReVIctory) — kurulumu önizleyin, kurun, tanılayın ve native'leri çevrimdışı arayın
.\scripts\vise-manage.ps1 install  --target "F:\gta6\VODKA" --bundle .\VISE-Runner-Bundle-0.6.0-windows-x64.zip --dry-run
.\scripts\vise-manage.ps1 install  --target "F:\gta6\VODKA" --bundle .\VISE-Runner-Bundle-0.6.0-windows-x64.zip
.\scripts\vise-manage.ps1 doctor   --target "F:\gta6\VODKA"
.\scripts\vise-manage.ps1 lookup   SET_PLAYER_WANTED_LEVEL
.\scripts\vise-manage.ps1 validate --strict --check
```

```bash
# Linux (PengVIn / xmem / Linux Vesper) — tarball'ı kurun, tanılamayı çalıştırın ve başlatın
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-0.6.0-linux-x64.tar.gz
./scripts/vise-manage.sh doctor  --target /opt/xmem
LD_PRELOAD=/opt/xmem/libvise_core.so /opt/xmem/xmem --game /path/to/game_scarlett_master.exe
```

---

## Mod Yazma

> **VISE modculuğuna yeni mi başlıyorsunuz?** **[5 Dakikalık Modcu Hızlı Başlangıcı](docs/modder-quickstart.md)** ile başlayın — `--with-vscode` ile iskelet oluşturun, `scripts/lib/` klasörünü korumalı alanlı `require()` ile yeniden kullanın ve `vise-menu` içine dakikalar içinde özel kontroller ekleyin. Her sürümü ve ABI eklemesini **[CHANGELOG.md](CHANGELOG.md)** dosyasından takip edin.

### Tek Komutla Mod İskeleti Oluşturucu (C++20 / C11 / Luau)

[`scripts/create-vise-mod.ps1`](scripts/create-vise-mod.ps1), [`scripts/create-vise-mod.sh`](scripts/create-vise-mod.sh) veya `vise-manage new-mod --with-vscode` ile tek komutta derlemeye hazır bir **C++20**, **C11** veya **Luau** (VS Code `luau-lsp` ile önceden yapılandırılmış) modu oluşturun:

```powershell
# Windows (PowerShell) — -Language cpp | c | luau destekler
.\scripts\create-vise-mod.ps1 -Name MyMod -Language cpp -OutDir .\my-mod -Author "YourName"
.\scripts\create-vise-mod.ps1 -Name MyLuauMod -Language luau -OutDir .\my-luau-mod -Author "YourName"
```

```bash
# Linux / Bash — --lang cpp | c | luau destekler
./scripts/create-vise-mod.sh --name MyMod --lang cpp --out ./my-mod --author "YourName"
./scripts/create-vise-mod.sh --name MyLuauMod --lang luau --out ./my-luau-mod --author "YourName"
```

### Luau Betikleri (Anında Yeniden Yükleme + `require()` + `vise.menu` + 27+ Doğrulanmış Betik)

Herhangi bir `.luau` dosyasını Windows'ta (`vise-luau.asi`, yalnızca `KERNEL32.dll`) veya Linux'ta (`libvise-luau.so`) `scripts/` klasörüne bırakın — değişiklikler bir sonraki geciktirilmiş tick'te otomatik olarak yeniden yüklenir; sözdizimi/çalışma zamanı hataları betik başına yalıtılır. Kopyala-yapıştır yapılabilir `1.0.2.1` tarifleri için **[Luau Modlama Yemek Kitabı](docs/luau-cookbook.md)**'na bakın; [`sdk/luau/vise.d.luau`](sdk/luau/vise.d.luau) içindeki **6.829** native'in tamamına karşı eksiksiz `luau-lsp` IntelliSense için [`sdk/vscode/settings.recommended.json`](sdk/vscode/settings.recommended.json) dosyasını ve [`sdk/vscode/`](sdk/vscode/) içindeki parçacıkları kopyalayın (veya `vise-manage new-mod` komutuna `--with-vscode` geçin) ve betikleri başlatmadan önce statik olarak denetleyin:

```bash
python scripts/validate-luau-scripts.py --strict --check
```

[`scripts/lib/`](scripts/lib/) içindeki 6 korumalı alanlı `require()` standart kütüphane modülünü (`vise_helpers.luau`, `math_helpers.luau`, `vehicle_helpers.luau`, `menu_bridge.luau`, `prompt_helpers.luau`, `list_menu_helpers.luau`) ve **27+** sıkı doğrulanmış `.luau` betiğinin tamamını inceleyin (tam kısayol tablosu için [`scripts/examples/README.md`](scripts/examples/README.md) dosyasına bakın); bunlar arasında şunlar bulunur:
- [`leonida_tour.luau`](scripts/examples/leonida_tour.luau) — `vise.storage` belleği ve `vise.events` yayınlarıyla, ikili düzeyde doğrulanmış 10 `1.0.2.1` Leonida simge yapısında rehberli gezi turu
- [`stunt_vehicle_plus.luau`](scripts/examples/stunt_vehicle_plus.luau) — Roket hızlandırma, araç zıplatma, anında ters çevirme ve 6 lastik onarımı, siren/uzun far ışık şovu
- [`storm_director.luau`](scripts/examples/storm_director.luau) — `leonida_tour:arrived` kıyı etkileşimiyle Vice Coast kasırgası ve Beaufort okyanus dalgası yönetmeni (`0`–`12`)
- [`gravity_sandbox.luau`](scripts/examples/gravity_sandbox.luau) — Kameranın baktığı yöne yerçekimi kuyuları (radyan `GET_GAMEPLAY_CAM_ROT`), sıfır yerçekimi süzülmesi ve ağır çekim mermi zamanı
- [`native_inspector.luau`](scripts/examples/native_inspector.luau) — Kalıcı JSON yer imleri ve `"inspector:snapshot"` olaylarıyla canlı varlık/koordinat/yön/model/başrol denetleyicisi
- [`protagonist_switcher.luau`](scripts/examples/protagonist_switcher.luau) — Güvenli, eşzamanlı A Yolu `Jason <-> Lucia` geçiş aracı (`PLAYER::_CHANGE_PLAYER_TO_PED`, sıfır TLS çökme riski)
- Ayrıca [`super_powers.luau`](scripts/examples/super_powers.luau), [`session_logger_hud.luau`](scripts/examples/session_logger_hud.luau), [`freecam.luau`](scripts/examples/freecam.luau), [`chaos_guns.luau`](scripts/examples/chaos_guns.luau), [`world_director.luau`](scripts/examples/world_director.luau), [`vehicle_sandbox.luau`](scripts/examples/vehicle_sandbox.luau), [`ped_companions.luau`](scripts/examples/ped_companions.luau), [`vise_trainer.luau`](scripts/examples/vise_trainer.luau), [`custom_hud_example.luau`](scripts/examples/custom_hud_example.luau), [`heartbeat.luau`](scripts/examples/heartbeat.luau) ve [`state_machine.luau`](scripts/examples/state_machine.luau).

```lua
if not vise.native.available() then
    vise.log("natives unavailable; running offline")
    return
end

vise.on_tick(function()
    if vise.input.just_pressed("F8") then
        local ok_h, h = pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
        local ok_m, m = pcall(vise.native.call, "CLOCK::GET_CLOCK_MINUTES", "->i32")
        if ok_h and ok_m then
            local next_h = (h + 2) % 24
            pcall(vise.native.call, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", next_h, m, 0, false)
            vise.storage.set("last_hour", next_h)
            vise.events.emit("clock:advanced", { hour = next_h, minute = m })
            vise.log(string.format("Clock -> %02d:%02d", next_h, m))
        end
    end
end)
```

### Yerel C++20 Eklentisi (`<vise_game.hpp>` ve `<vise_natives.hpp>` ile `.asi` / `.so`)

**[C/C++ SDK Hızlı Başlangıcı](docs/sdk-quickstart.md)** kılavuzunu izleyin, `create-vise-mod` ile iskelet oluşturun veya VISE'ın eksiksiz iki bağımsız C++20 örnek modundan — [`examples/cpp-native-mod/`](examples/cpp-native-mod/) ve [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/) — başlayın; bunlar yalnızca başlıktan oluşan [`<vise_game.hpp>`](sdk/include/vise_game.hpp) dosyasını (`Protagonist`, `Player`, `Ped`, `Entity`, `Vehicle`, `Fire`, `Audio`, `Object`, `Graphics`, `Camera`, `Map`, `Streaming`, `Weapon`, `Inventory`, `Water`, `Clock`, `World`, `Task`) kullanır:

```cpp
#include <vise_game.hpp>

namespace {

vise::Host g_host(nullptr);
vise_handle_t g_tick{};

void VISE_CALL on_tick(void*, double)
{
    const vise::game::NativeInvoker inv(g_host);
    if (!inv.ready())
        return;

    const auto player = vise::game::Player::local(inv);
    if (const auto veh = player.current_vehicle(); veh.valid()) {
        veh.add_mod_item("NITROUS_BOOST_BASIC"); // 1.0.2.1 hash adresli Mod Mağazası
        veh.repair();
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (!api.has_capability("script_tick"))
        return VISE_ERR_NOT_SUPPORTED;
    if (const auto status = vise::fill_info(info, "example-asi", "0.2.0", "author");
        status != VISE_OK)
        return status;
    if (const auto status = api.register_tick(&on_tick, nullptr, &g_tick);
        status != VISE_OK)
        return status;

    g_host = api;
    g_host.log(VISE_LOG_INFO, "example-asi loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;
    g_host.unregister_tick(g_tick);
    g_host = vise::Host(nullptr);
}
```

<details>
<summary><strong>Saf C11 Eklenti Örneği</strong></summary>

```c
#include <vise.h>
#include <string.h>

static const vise_host_api_v1 *g_host;
static vise_handle_t g_tick;

static vise_str_view_t str_view(const char *s)
{
    const vise_str_view_t v = {s, strlen(s)};
    return v;
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    (void)user;
    if (dt_seconds > 0.0)
        g_host->log(g_host->ctx, VISE_LOG_INFO, str_view("c11 tick"));
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    vise_status_t status;
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->register_tick || !host->unregister_tick)
        return VISE_ERR_INVALID_ARG;

    status = host->register_tick(host->ctx, on_tick, NULL, &g_tick);
    if (status != VISE_OK)
        return status;

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, VISE_ABI_MINOR,
        str_view("example-c11"), str_view("0.2.0"), str_view("author")
    };
    g_host = host;
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_host || host != g_host)
        return;
    host->unregister_tick(host->ctx, g_tick);
    g_host = NULL;
}
```

</details>

---

## Derleme ve Test

**Windows x64 Gereksinimleri:** Visual Studio 2022 (`MSVC 19.44+`), CMake `3.24+`.
**Linux x64 Gereksinimleri:** GCC `11+` veya Clang `14+` (C++20), CMake `3.24+`.

```powershell
# Windows x64 — Tam paketi yapılandırın (çekirdek, adaptörler, ana bilgisayarlar, vise-menu.asi, Luau, DX12 bindirmesi)
cmake -S . -B build -A x64 `
  -DVISE_BUILD_HOSTS=ON `
  -DVISE_BUILD_PLUGINS=ON `
  -DVISE_BUILD_ADAPTERS=ON `
  -DVISE_BUILD_LUAU_TESTS=ON `
  -DVISE_BUILD_LUAU_PLUGIN=ON `
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON

# Release modunda 90 çevrimdışı/ABI/fuzz/birim CTest'in tamamını derleyin ve çalıştırın
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure --no-tests=error

# Depo bütünlüğü denetimini, Python doğrulayıcısını, profilleyici ve CLI birim paketlerini çalıştırın
python scripts/check-repo-integrity.py
python scripts/validate-luau-scripts.py --strict --check
python scripts/test-validate-luau.py
python scripts/test-luau-prof.py
python scripts/test-vise-manage.py
```

```bash
# Linux x64 — Yerel libvise_core.so (LD_PRELOAD), libvise-luau.so, çevrimdışı ana bilgisayarları ve tüm Linux + Luau CTest'lerini derleyin
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release \
  -DVISE_BUILD_HOSTS=ON -DVISE_BUILD_PLUGINS=ON -DVISE_BUILD_ADAPTERS=ON \
  -DVISE_BUILD_LUAU_PLUGIN=ON -DVISE_BUILD_LUAU_TESTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build-linux --parallel 4
ctest --test-dir build-linux --output-on-failure --no-tests=error
```

<details>
<summary><strong>Runner'a Kurulum, CMake Seçenekleri, Bağımsız Paketleme ve SDK Kurulumu</strong></summary>

#### VISE'ı Uyumlu Bir Windows x64 Runner Dizinine Yerleştirme

```powershell
# Manifest takipli, geri alınabilir yerleştirme (xinput1_4.dll, vise_core.dll, profiles, vise-menu.asi, vise-luau.asi, scripts dosyalarını kopyalar)
powershell -ExecutionPolicy Bypass -File ./scripts/stage-victory-test.ps1 `
  -StageDir "F:\path\to\runner" -BuildDir build -Config Release -IncludeLuau -IncludeMenu

# Yalnızca VISE'ın yerleştirdiği dosyaları temiz biçimde kaldırın
powershell -ExecutionPolicy Bypass -File ./scripts/stage-victory-test.ps1 `
  -StageDir "F:\path\to\runner" -Clean
```

#### CMake Seçenekleri

| Seçenek | Varsayılan | Açıklama |
| :--- | :---: | :--- |
| `VISE_BUILD_CORE` | `OFF` | Statik `vise::offline_core` kütüphanesini derler (Windows'ta `vise::dx12_overlay` de) |
| `VISE_BUILD_HOSTS` | `OFF` | Çevrimdışı test ana bilgisayarlarını, CTest paketini ve Windows DX12 test düzenini derler |
| `VISE_BUILD_PLUGINS` | `OFF` | Yerel eklentileri derler (Windows'ta `hello.asi` ve `vise-menu.asi`) |
| `VISE_BUILD_MENU_PLUGIN` | `ON` (Win) | Sıfırdan yazılmış `vise-menu.asi` trainer eklentisini, birim testlerini ve önizleme CLI'ını derler (`VISE_BUILD_PLUGINS` gerektirir) |
| `VISE_BUILD_VFS_PLUGIN` | `ON` | İki katmanlı gevşek dosya VFS ve `mods/stream/` eklentisini derler (`vise-vfs.asi`, `VISE_BUILD_PLUGINS` gerektirir) |
| `VISE_BUILD_MNK_PLUGIN` | `ON` | Evrensel PC Fare ve Klavye sanal kumanda eklentisini derler (`vise-mnk.asi`, `VISE_BUILD_PLUGINS` gerektirir) |
| `VISE_BUILD_TEXTURES_PLUGIN` | `ON` (Win) | Çalışma zamanı doku ekleme eklentisini derler (`vise-textures.asi`, `VISE_BUILD_PLUGINS` gerektirir) |
| `VISE_BUILD_ADAPTERS` | `OFF` | Windows `xinput1_4.dll` vekilini + `vise_core.dll`'yi veya Linux `libvise_core.so` (`LD_PRELOAD`) dosyasını derler |
| `VISE_BUILD_LUAU_PLUGIN` | `OFF` | `vise-luau.asi` (Windows) veya `libvise-luau.so` (Linux), çevrimdışı CLI ana bilgisayarları ve CPack ZIP yapılandırmasını derler |
| `VISE_BUILD_LUAU_TESTS` | `OFF` | Windows ve Linux'ta hash sabitlemeli Luau `0.748` çevrimdışı test paketini etkinleştirir (`VISE_BUILD_HOSTS` gerektirir) |
| `VISE_ENABLE_IMGUI_OVERLAY` | `ON` (Win) | Dear ImGui `v1.91.6` isteğe bağlı DX12 bindirme oluşturucusunu `vise::dx12_overlay` içine derler |

#### Dağıtım Arşivlerini Paketleme ve Doğrulama

```powershell
# Bağımsız çevrimdışı Luau + SDK ZIP'i (yalnızca KERNEL32.dll kullanan ikili dosyalar)
cpack --config build/CPackConfig.cmake -C Release -B build/dist
./scripts/verify-offline-luau-package.ps1 `
  -Archive build/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip `
  -BuiltPlugin build/plugins/luau/Release/vise-luau.asi `
  -BuiltDemo build/hosts/offline-demo/Release/vise-offline-demo.exe `
  -BuiltSdkHost build/hosts/offline-demo/Release/vise-sdk-host.exe

# Sürükle-bırak Windows runner paketi ZIP'i (6.829 native'li 1.0.2.1 kataloğunu, vise-menu.asi'yi ve Luau betiklerini içerir)
powershell -ExecutionPolicy Bypass -File ./scripts/package-runner-bundle.ps1 -BuildDir build -Config Release
```

```bash
# Sürükle-bırak Linux runner paketi tarball'ı (libvise_core.so, libvise-luau.so, profiles, scripts)
./scripts/package-linux-bundle.sh --build-dir build-linux
```

#### Yalnızca Başlıktan Oluşan SDK Kurulumu (`find_package(VISE 0.1 CONFIG REQUIRED)`)

```powershell
cmake -S . -B build/sdk
cmake --install build/sdk --prefix "C:/path/to/VISE-SDK"
```

</details>

---

## Depo Yapısı

| Yol | Amaç |
| :--- | :--- |
| [`sdk/`](sdk/) | Genel C11 ABI `1.7` (`vise.h`), C++20 sarmalayıcı (`vise.hpp`), 6.829 native kataloğu (`vise_natives.hpp`), yüksek seviyeli C++20 SDK (`vise_game.hpp`, `vise_story.hpp`), ViceHook/SHVI taşıma başlıkları (`sdk/compat/`), Luau LSP türleri (`sdk/luau/vise.d.luau`), VS Code Modcu Kiti (`sdk/vscode/`), CMake paket yapılandırması |
| [`core/`](core/) | Statik `vise::offline_core` (tarayıcılar, satır içi kanca, 128B AVX2 dönüş tamponu, `vise.ini`, native kayıt defteri, Canlı Native Çağrı İzleyicisi, Win32 fiber'ları, çökme telemetrili platformlar arası Windows SEH ve Linux POSIX hata koruması), DX12 `Present1`/`ResizeBuffers1` ImGui bindirmesi ve `vise_core.dll` |
| [`compat/`](compat/) | Temiz oda MIT ViceHook (`ViceHook.dll`, harici yükleyiciyle birlikte çalışma) ve ScriptHook-VI (`ABI 1.0–1.14`) çalışma zamanı uyumluluk katmanı ile stres testleri |
| [`adapters/`](adapters/) | Windows `xinput1_4.dll` vekil adaptörü (`adapters/xinput1_4/`), Kelvaroq / Coroq script-hook adaptörü `vise_kelvaroq_hook.dll` (`adapters/kelvaroq/`) ve yerel Linux `LD_PRELOAD` çalışma zamanı `libvise_core.so` (`adapters/linux_preload/`) |
| [`plugins/vise-menu/`](plugins/vise-menu/) | Sıfırdan yazılmış, birinci taraf MIT lisanslı trainer (`vise-menu.asi`, yalnızca `KERNEL32.dll`): 402 araç (73 Polis, Servis ve Askerî ön ayar dahil) + Garajım, 117 silah, Antrenman ve Fitness, 17 Kum Havuzu Oyuncağı, Kayıtlı Nesne Setleri, Hikâye Akışı (`220` adlandırılmış / `266` düğüm + `105` Aşama Kataloğu), Kayıt Koruması, Animasyon Oynatıcı, Yol Tutuş/Drift/Duruş, Serbest Kamera/Fotoğraf Modu, Eklenti Performans Profilleyicisi, 12 dil + `plugins/locales/`, Yerel DualSense SDL3 istemleri, Gardırop Rastgeleleştirici, Cüzdan/Banka/Saklama parası, Canlı Telemetri HUD'u, Luau Betik Yöneticisi |
| [`plugins/vise-console/`](plugins/vise-console/) | Oyun İçi Native Konsolu (`vise-console.asi`, `~`): tüm 6.829 native üzerinde Tab ile otomatik tamamlama, dinamik `me`/`veh`/`pos`/`$last` değişkenleri, türlü bağımsız değişken hazırlama, `find`, `hash`, hataya karşı korumalı bellek `peek` |
| [`plugins/luau/`](plugins/luau/) | Birinci taraf sınırlı Luau `0.748` eklentisi (Windows'ta yalnızca `KERNEL32.dll` kullanan `vise-luau.asi`, Linux'ta `libvise-luau.so`: `vise.hot`, `vise.exports`, `vise.time`, `vise.spawn`, `vise.audio.play_at`, `vise.gameui`, `vise.events`, `vise.storage`, `vise.input`, `vise.native`, `vise.ui`, geciktirilmiş anında yeniden yükleme) |
| [`plugins/vise-vfs/`](plugins/vise-vfs/) | Erkenden devreye giren iki katmanlı çalışma zamanı gevşek dosya VFS ve akış geçersiz kılma yükleyicisi (`vise-vfs.asi`): 1. Katman `mods/<mount>/<path>` sanal bağlama yönlendirmesi (`fiDevice`) + 2. Katman `mods/stream/` tek dosyalı RAGE9 akış geçersiz kılmaları ve başlangıçta `addon/` model kaydı; hiç `.rpf` kopyalaması gerekmez |
| [`plugins/vise-mnk/`](plugins/vise-mnk/) | Evrensel PC Fare ve Klavye eklentisi (`vise-mnk.asi`): çift `SDL3.dll` + `xinput1_4.dll` sanal kumanda köprüleri, yerel F&K runner'larında ve donanım kumandalarında otomatik bekleme, `F2` Fare Bakışı Kilidi, menü içinde canlı ayar (`plugins/vise-mnk.ini`) |
| [`plugins/vise-textures/`](plugins/vise-textures/) | Çalışma zamanı doku ekleme eklentisi (`vise-textures.asi`): `mods/textures/` içindeki `.dgtex` dosyalarını yükler; eklenen/değiştirilen doku havuzu kayıtlarını ve piksellerini oyunun DirectStorage kuyruğu üzerinden sunar, statik yama yapmaz |
| [`plugins/hello-asi/`](plugins/hello-asi/) | Minimal örnek yerel `.asi` eklentisi |
| [`examples/`](examples/) | Bağımsız C++20 örnek modlar: [`examples/cpp-native-mod/`](examples/cpp-native-mod/), [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/), [`examples/cpp-fiber-hud-mod/`](examples/cpp-fiber-hud-mod/), [`examples/cpp-hook-mod/`](examples/cpp-hook-mod/), [`examples/cpp-v032-messenger/`](examples/cpp-v032-messenger/) ve ViceHook/SHVI uyumluluk örnekleri |
| [`profiles/`](profiles/) | Derleme başına JSON profilleri (`1.0.2.1.json`) ve eşitlenmiş 6.829 girdili `1.0.2.1` native kataloğu (`natives.1.0.2.1.json`) |
| [`hosts/`](hosts/) | Çevrimdışı smoke ana bilgisayarı, `vise-mod-test` Luau test çalıştırıcısı, 152 testlik CTest altyapısı, `vise-offline-demo`, `vise-sdk-host` ve bağımsız DX12 test düzeni |
| [`scripts/`](scripts/) | `vise-manage.{py,ps1,sh}` CLI'ı (`install`/`doctor`/`diff`/`plugins`/`scripts`/`new-mod`/`test`/`lookup`/`validate`), `Install-VISE.cmd`, `Install-VISE.sh`, `stream-prop/`, `stream-texture/`, `create-vise-mod.{ps1,sh}`, `validate-luau-scripts.py`, `check-repo-integrity.py`, standart modüller ([`scripts/lib/`](scripts/lib/)) ve **85** sıkı doğrulanmış `.luau` betiği ([`scripts/examples/`](scripts/examples/)) |
| [`site/`](site/) | Etkileşimli GitHub Pages Geliştirici Portalı (aranabilir 6.829 native tarayıcısı, 648 adsız native keşfi, Çatı ve Uyumluluk Gezgini, varlık/araç/silah/harita/ECS tabloları) |
| [`docs/`](docs/) | Başlangıç, modcu hızlı başlangıcı, ABI `1.7` ve kancalar, Native Konsolu, Canlı Native Çağrı İzleyicisi, ViceHook/SHVI uyumluluğu ve taşıma, Oluşturma Yakalama, Oynanış Kütüphaneleri, Mod Testi, GameUI/Telefon/Harita/Radyo, `ragetools` %100,0 ABI fark raporu, GTA VI ECS başvurusu ve 13 derin tersine mühendislik alt sistem başvurusu |

## Belgeler

### Buradan Başlayın ve Modlama Kılavuzları

| Rol | Kılavuz | Kapsadığı Konular |
| :--- | :--- | :--- |
| **Oyuncular (F&K)** | [PC Fare ve Klavye Kontrolleri](docs/mnk-controls.md) | Tüm runner'larda `vise-mnk.asi` tuş atamaları, ADS ve ölü bölge ayarı, `X` QTE düzeltmesi, `plugins/vise-mnk.ini` |
| **Varlık Modcuları** | [Çalışma Zamanı VFS ve Akış Modlama Kılavuzu](docs/vfs-modding-guide.md) | `vise-vfs.asi` 1. Katman `mods/<mount>/` geçersiz kılmaları ve 2. Katman `mods/stream/` tek dosyalı akış |
| **Luau Betik Yazarları** | [Luau Modlama Yemek Kitabı](docs/luau-cookbook.md) | Anında yeniden yükleme tarifleri, güvenli `1.0.2.1` native çağrıları, `menu_bridge` alt menüleri, zamanlayıcılar ve paketleme |
| **Varlık ve Luau Modcuları** | [Özel Nesneler](docs/custom-props.md) | `scripts/stream-prop` bir OBJ dosyasını `mods/stream/addon/` için nesne modeline dönüştürür; `body_prop` onu bir yayaya, göğse veya herhangi bir kemiğe sabitleyerek giydirir |
| **Karakter ve Yaya Modcuları** | [Özel Yayalar ve Iskeletler](docs/custom-peds.md) | `scripts/stream-ped`, iskeletli `.glb` karakterleri (Roblox R15 ön ayarı dahil) `vise-vfs` eklentilerine ve paketlerine böler; ayrıca RAGE9 kaplamalı `.zdr`/`.zdd` donör klonlaması sunar; `body_rig`, çok parçalı eklemli iskeletleri Luau'da canlı yönetir |
| **Doku Modcuları** | [Özel Dokular](docs/custom-textures.md) | `scripts/stream-texture`, PNG'lerden ve stok şablonlardan `.dgtex` doku dosyaları üretir ve kopyalanmış `.zdr` gölgelendirici yuvalarını bunlara yönlendirir; `vise-textures.asi` bunları `mods/textures/` içinden sunar |
| **Özel Silah Modcuları** | [Özel Silahlar](docs/custom-weapons.md) | `vise.weapon.register`, çalışma zamanında tam bir bağımsız silah kaydeder: stok şablondan yeni silah/spec/öğe hash'leri, etiket, simge anahtarı değişimi ve yerel bırakma kimliği |
| **Poz ve Silah Betik Yazarları** | [Yaya Kemik Pozu ve Silah Bilgisi Native'leri](docs/pose-and-weapon-natives.md) | 13 yerleşik `VISE::_PED_BONE_*` ve `VISE::_WEAPON_INFO_*` native'i, `pose_helpers` / `weapon_helpers` Luau modülleri ve C++20 `vise::pose` / `vise::weapon` sarmalayıcıları |
| **Araç Modcuları** | [Vehicle Forge Eklentileri](docs/vehicle-addons.md) | [Vehicle Forge](https://github.com/zexrox/vehicle-forge) ile hazırlanan özel GLB/glTF araçları başlangıç VFS'i, `vise-vfs` yoklaması ve menüdeki Eklenti Araçları sayfası üzerinden kurun ve oluşturun |
| **Araç Modcuları** | [Araç Ayarları ve Parça Parametreleri](docs/vehicle-tuning-and-parts.md) | Türlü `_SET_VEHICLE_PART_PARAMETER` keşfi/erişimcileri (stok ve eklentiler), stok sıfırlamalı 18 canlı yol tutuş/fizik alanı ve mod kiti katalog incelemesi (Luau + C++20) |
| **Luau Betik Yazarları** | [Modunuzu Test Etme](docs/mod-testing.md) | `vise-manage test`, bir modun testlerini sahte bir oyuna karşı çevrimdışı çalıştırır; mod depoları için hazır bir GitHub denetimi |
| **C/C++ Eklenti Geliştiricileri** | [C/C++ SDK Hızlı Başlangıcı](docs/sdk-quickstart.md) ve [Yerleşik Native SDK'sı](docs/cpp-builtins-sdk.md) | C11/C++20 ABI `1.7`, `find_package(VISE)`, `vise-sdk-host`, `<vise_game.hpp>`, `<vise_builtins.hpp>` (21 ad alanında 166 `VISE::_*` sarmalayıcısı), `vise_menu_ext_v1` ve `register_hook` |
| **Tersine Mühendislik ve Hata Ayıklama** | [Native Konsolu](docs/native-console.md) ve [Canlı Native Çağrı İzleyicisi](docs/native-tracer.md) | Tüm 6.829 native üzerinde oyun içi `~` konsolu, bellek `peek`, canlı `unnamed_only` native izleme ve `.jsonl` dökümleri |
| **Mod Taşıma** | [ViceHook ve SHVI Uyumluluğu](docs/compat-layer.md) ve [Taşıma Kılavuzu](docs/migrating-to-vise.md) | Hazır `.asi`/`.so` uyumluluğu, harici `ViceHook.dll` ile birlikte çalışma ve 1 sayfalık C++ taşıma özeti |
| **Başlatıcı Geliştiricileri** | [Başlatıcı ve Mod Yöneticisi Entegrasyonu](docs/launcher-integration.md) | `vise-bundle.json`, `Install-VISE.cmd`, `vise-manage.py --json` ve runner klasörü algılama |

- [5 Dakikalık Modcu Hızlı Başlangıcı](docs/modder-quickstart.md) — `--with-vscode` ile mod iskeleti oluşturun, `scripts/lib/` klasörünü korumalı alanlı `require()` ile yeniden kullanın, `vise.ini` dosyasını yapılandırın ve `vise-menu` içine özel alt menüler ekleyin
- [Değişiklik Günlüğü](CHANGELOG.md) — Eksiksiz sürüm geçmişi ve yayın zaman çizelgesi
- [Başlangıç Kılavuzu](docs/getting-started.md) — Uçtan uca Windows ve Linux kurulumu (`vise-manage` veya elle sürükle-bırak), `vise-menu.asi` klavye + Xbox/DualSense kontrolleri, Luau betiklerini çalıştırma ve doğrulama ve ilk modunuzu oluşturma
- [Sürüm Notları (`v0.6.0`)](docs/releases/v0.6.0.md), [(`v0.5.2`)](docs/releases/v0.5.2.md), [(`v0.5.0`)](docs/releases/v0.5.0.md), [(`v0.4.0`)](docs/releases/v0.4.0.md), [(`v0.3.2`)](docs/releases/v0.3.2.md), [(`v0.3.1`)](docs/releases/v0.3.1.md), [(`v0.3.0`)](docs/releases/v0.3.0.md) ve [(`v0.2.0`)](docs/releases/v0.2.0.md) — Tam Kerosene uyumluluğu ve trainer seçici, PengVIn ve `Install-VISE.sh`, Hikâye Akışı / Garaj / Nesne Setleri / Kum Havuzu Oyuncakları, ABI `1.7` canlı konsol günlüğü, `game_tick = frame`, `stream-prop`, çok sayfalı telefon uygulamaları ve harita filtre satırları ile DX12/VFS/menü düzeltmeleri
- [Oluşturma Yakalama (`vise.spawn.*`)](docs/spawn-intercept.md), [Oynanış Kütüphaneleri](docs/gameplay-libs.md), [GPS Rotaları](docs/gps-route.md), [Araç Kitleri](docs/vehicle-kits.md) ve [Modcu DX](docs/modder-dx.md) — Hata yalıtımlı NPC/araç oluşturma kancaları, `world_nav`/`mission_flow`/`npc_director`, `VISE::_START_GPS_ROUTE`, mod başına performans profilleyicisi ve `debug_draw`
- [Modlama Kılavuzu](docs/modding-guide.md) — Tek komutlu iskelet oluşturucular, Luau API'si (`require`/`menu`/`events`/`storage`/`input`/`stats`/`native`/`ui`), VS Code Modcu Kiti (`sdk/vscode/`), statik doğrulayıcı, C++20 `<vise_game.hpp>` ve C11 modları, **GTA VI `1.0.2.1` Modcu Tuzakları**, `vise.ini` ve çökme tanılaması
- [Yükleyici, Tanılama Doktoru ve Mod Yöneticisi CLI'ı (`vise-manage`)](docs/installer-cli.md) — `install`, `doctor`, `diff`, `plugins`, `scripts`, `mods`, `toggle`, `mnk`, `new-mod`, `lookup`, `validate` ve `--json` otomasyon şemaları
- [VISE Menü (`vise-menu.asi`)](plugins/vise-menu/README.md) — Kontroller, temalar, menü ağacı ve derleme/test komutları
- [Gevşek Dosya VFS ve Akış Geçersiz Kılma Yükleyicisi (`vise-vfs.asi`)](plugins/vise-vfs/README.md) — 1. Katman `mods/<mount>/<path>` bağlama geçersiz kılmaları + 2. Katman `mods/stream/` tek dosyalı akış geçersiz kılmaları ve eklenti varlıkları (hiç `.rpf` kopyalamadan)
- [Vehicle Forge Eklenti Araçları](docs/vehicle-addons.md) — Vehicle Forge ile hazırlanan özel GLB/glTF araçları kurun ve oluşturun: başlangıç VFS sözleşmesi, `vise-vfs` eklenti yoklaması, menüdeki Eklenti Araçları sayfası ve Luau keşfi
- [Luau Mod Başlangıç Paketi ve Yardımcı Kütüphane](scripts/examples/README.md) — [`scripts/lib/`](scripts/lib/) standart kütüphanesi + tüm vitrin `.luau` modları ve kısayolları
- [Yerel Oyun Arayüzü Başvurusu (`vise_gameui_api_v1` / `vise.gameui`)](docs/ui/README.md) — Yerel HUD bildirimleri, istemler, resimler, uyarı sayfaları, duraklatma/ayarlar satırları, telefon duvar kâğıdı/uygulamaları ve radyo çarkı entegrasyonu
- [Oyun Fonksiyonu Kancaları (C ABI 1.6)](docs/hooks.md) — `register_hook` / `unregister_hook`: bir oyun fonksiyonunun önüne, görüntü ofsetiyle, beklenen bayt denetimleri ve otomatik kaldırma ile bir C/C++ sapması yerleştirin
- [C++20 Oyun Fonksiyonu Kancası Örneği](examples/cpp-hook-mod/README.md) — `MISC::GET_GAME_TIMER` işleyicisini kancalayan ve oyunun ona yaptığı çağrıları sayan bağımsız C++20 `.asi`
- [C++20 Yerel Mod Şablonu](examples/cpp-native-mod/README.md) — `<vise_game.hpp>` ve `<vise_natives.hpp>` içeren bağımsız C++20 `.asi` şablonu
- [C++20 Telemetri HUD Örneği](examples/cpp-telemetry-hud/README.md) — Radyan->pusula matematiği, Leonida bölgeleri ve birim testleri içeren, ImGui kullanmayan bağımsız C++20 telemetri HUD'u
- [C++20 Telefon Mesajlaşma Örneği](examples/cpp-v032-messenger/README.md) — `VISE::_ADD_TEXT_MESSAGE` ve `vise_menu_ext_v1` entegrasyonunu gösteren bağımsız C++20 eklentisi
- [Linux Uyumluluk Runner Kılavuzu (`PengVIn` / `LD_PRELOAD`)](docs/linux-runner-guide.md) — 1 adımlı `Install-VISE.sh`, PengVIn Proton ve yerel ELF kurulumu ile `libvise_core.so` ve `libvise-luau.so` dosyalarını Linux x86_64 üzerinde (`PengVIn` / `xmem` / Linux Vesper) derleme ve çalıştırma

### GTA VI `1.0.2.1` Tersine Mühendislik ve Native Katalogları (13 Derin İkili Düzey Tersine Mühendislik Başvurusu)
- [GTA VI `1.0.2.1` ECS ve Oyun Motoru Mimarisi Başvurusu](docs/architecture/gta6-scarlett-ecs-reference.md) — `scrThread` VM (`0x03DE2550`), **494** sabit alanlı ECS erişimcisi (159 kimlik) + **357** çok biçimli erişimci (68 genel kimlik), MM3-64 ve JOAAT32 hashleme, eşzamansız araç oluşturma ve envanter/cüzdan/silah işlemleri
- [GTA VI `1.0.2.1` Ana ABI Fark Raporu (`ragetools/vi-natives`)](docs/ragetools-diff-report.md) — 58 ad alanında **6.829 / 6.829 (%100,0)** sökme denetimi; **1.051** tekilleştirilmiş tutarsızlığı kataloglar (**55** çökme/taşma tehlikesi, 119 adet 64 bit hash düzeltmesi, 109 NOOP/sabit taslak, **11/11** `signature-differs` çözüldü)
- [Makineyle İçe Aktarılabilir `vi-natives` ABI Yaması (`ragetools-pr-patches.json`)](docs/ragetools-pr-patches.json) — [`scripts/export-vi-natives-patch.py`](scripts/export-vi-natives-patch.py) tarafından üretilen, deterministik `vise.vi-natives-abi-audit.v1` JSON yama kataloğu
- [İkili Düzeyde Kanıtlanmış Adsız Native Keşif Raporları (3 Turda Toplam 648)](docs/re-deep/discovered-unnamed-natives.md) — **349** 1. Tur (`244 HIGH` + `105 MEDIUM`), **110** [2. Tur](docs/re-deep/discovered-unnamed-natives-pass2.md) (`86 HIGH` + `24 MEDIUM`) ve **189** [3. Tur](docs/re-deep/discovered-unnamed-natives-pass3.md) (`97 HIGH` + `92 MEDIUM`), ayrıca [v0.3 Terfi Önceliklendirme Paketi](docs/re-deep/promotion-candidates-v0.3.md)
- [Derin Tersine Mühendislik 1: Yaya, 329 Araç ve Leonida Harita Kataloğu](docs/re-deep/scarlett-1.0.2.1-assets.md) — 25 sınıfta 329 doğrulanmış araç, `SET_PLAYER_MODEL` ölü halka tamponu, `PED::_CREATE_PED_OUTFIT` ve tam Leonida sınırları (`X ∈ [-10156, +4712], Y ∈ [-8574, +10742]`)
- [Derin Tersine Mühendislik 2: Oyuncu Geçişi (`Jason <-> Lucia`), `PersChar` ve Araç Mod Mağazası](docs/re-deep/player-swap-and-mods-1.0.2.1.md) — Gerçek geçiş çekirdeği (`0x01EBA830`), A Yolu ve B Yolu, `scriptResourceId = -1` çökme tuzağı ve `CVehicleModComponent` ofset yığını katalogları
- [Derin Tersine Mühendislik 3: Patlamalar, Radyo ve Silahlar/Mermi](docs/re-deep/explosions-radio-weapons-1.0.2.1.md) — 69 `eExplosionTag` girdisi (59'u çift hash ile doğrulanmış), 7 hücreli `FIRE::ADD_EXPLOSION`, 79 `RadioGenre` girdisi ve JOAAT32 `AUDIO::` radyo API'leri, silah/mermi kayıt defterleri
- [Derin Tersine Mühendislik 4: Zaman Döngüleri, AnimPostFX, İç Mekânlar / IPL'ler ve Nesneler](docs/re-deep/interiors-props-timecycles-1.0.2.1.md) — 17 zaman döngüsü hash'i, 39 AnimPostFX yığın hash'i, 27 `INTERIOR::` native'inin tamamı, 64 bit `MM3-64` IPL'ler ve `OBJECT::CREATE_OBJECT` `+0x28` dolgu yuvası
- [Derin Tersine Mühendislik 5: Aranma / Kanun Sistemi, Polis Görevlendirmesi ve Temel Sandbox ABI'leri](docs/re-deep/law-peds-world-1.0.2.1.md) — 6 yıldız aranma sınırı (`0..6`, `CPedECS_C4A`, `CIncident`), yaya tutamaçlı `PLAYER::` aranma ABI'si, 14 girdili `DispatchType` (K9/OnFoot/Plane), `PED::SET_PED_ARMOUR` süre sayacı tuzağı ve 6 bölgeli zırh, kilitsiz `alignas(16)` zemin Z'si
- [Derin Tersine Mühendislik 6: Kamera, HUD / İşaretler / Hedef Noktaları ve Model / Dünya Akışı](docs/re-deep/cam-hud-streaming-1.0.2.1.md) — Denetlenen 100 `CAMERA::`/`MAP::`/`HUD::`/`STREAMING::` native'i, radyan dönüşler ve derece FOV `[1..130]`, `SET_CAM_COORD`/`ROT` sondaki kirli bayraklar, `HUD::_SET_NEW_WAYPOINT_AT_COORD` paketlenmemiş `f32` tuzağı ve `NEW_LOAD_SCENE_STOP` yanlış adlandırması
- [Derin Tersine Mühendislik 7: Araç Fiziği, Sürüş, Nitro/Yakıt, Kapılar/Camlar ve Işıklar](docs/re-deep/vehicle-physics-controls-1.0.2.1.md) — Denetlenen 90 `VEHICLE::` native'i, normalleştirilmiş `[0..1]` motor/gövde/benzin sağlığı ve kir seviyesi, yalnızca `1/2` değerli `SET_VEHICLE_LIGHTS`, çok depolu yakıt ve `CVehicleECS_C12` nitrosu ile çıkarılan 10 `parEnumData` tablosu (`eVehicleClass` `0..29`)
- [Derin Tersine Mühendislik 8: Envanter, Silah Yuvası Sınırları, Para/Cüzdan ve Savaş Hileleri](docs/re-deep/inventory-weapons-combat-1.0.2.1.md) — 97 `INVENTORY::` native'i, 2 uzun namlulu / 2 kısa namlulu taşıma sınırı (`_SET_LONGARM_CARRY_LIMIT` `2..50`), Cüzdan/Banka/Saklama `PATHSET_PLAYER_CURRENCY*` (`MONEY::` kaldırıldı), yerel `CPlayerInfo+0x10A` Patlayıcı/Yanıcı Mermi hileleri, `SET_AMMO_IN_CLIP` `Guid*` bozulması ve yalnızca gelen hasar için `_SET_TOTAL_PED_DAMAGE_MODIFIER`
- [Derin Tersine Mühendislik 9: Hava Durumu, Rüzgâr, Islaklık, Saat/Zaman ve Su/Okyanus Sistemleri](docs/re-deep/weather-time-water-1.0.2.1.md) — 64 `MISC::` hava durumu/rüzgâr/ıslaklık native'i, birleşik 7 bağımsız değişkenli `SET_WEATHER_TYPE`, sahipsiz `SET_RAIN`, yanlış adlandırılmış `SET_WIND_DIRECTION` ıslaklık geçersiz kılması, 4 bağımsız değişkenli `CLOCK::SET_CLOCK_TIME` (2 saatlik varsayılan gün), Beaufort okyanus dalgaları (`-1..12`) ve Leonida Su Baskını genel su yüksekliği ofseti
- [Derin Tersine Mühendislik 10: Yaya Yapılandırma/Savaş Bayrakları, Ragdoll/Euphoria ve Animasyon/Senaryo Görevleri](docs/re-deep/ped-flags-anims-tasks-1.0.2.1.md) — 1.116 `ePedScriptConfigFlags` (`6=Seatbelt`, `51=PreventAutoShuffle`, `209=NoCriticalHits`, `211=DrownsInWater`, `540=InfiniteStamina`), `SET_PED_RESET_FLAG` ve `TASK_PLAY_ANIM` kaldırmaları, `eCombatAttributes` (`163` girdi), `JOAAT32` animasyon sözlükleri ve senaryo/görev ABI tuzakları
- [RAGE9 `fiDevice` VFS, `RawStreamer` ve `strPackfileManager` (`1.0.2.1`)](docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md) — 1. Katman `fiDevice::GetDevice` / 81 yuvalı `fiDeviceLocal` vtable başvurusu + 2. Katman `RawStreamer::sm_Instance`, `fiCollection` ve `strPackfileManager::RegisterStreamingFile` RVA'ları
- [Gardırop, Yaya Modelleri ve Nesne Oluşturucu (`1.0.2.1`)](docs/re-deep/wardrobe-ped-models-1.0.2.1.md) — Doğrulanmış 36 native'lik ABI başvurusu, `g_RawPedPool` ve `CModelInfo` nesne/yaya numaralandırıcıları, `COutfitManager` ön ayar/öğe/paket katalogları ve ölü `SET_PLAYER_MODEL` halka tamponu çözümlemesi
- [GTA VI Native Katalog Eşitlemesi (`ragetools/vi-natives`)](docs/ragetools-sync.md) — Eşitleme iş akışı, güven katmanları, `vise_natives.hpp` ve `vise.d.luau`
- [GTA VI `1.0.2.1` Sökme ile Doğrulanmış Native'ler](docs/natives-verified-1.0.2.1.md) — [`docs/re-shards/`](docs/re-shards/) içindeki 9 alt sistem sökme parçasının yönetici özeti ve dizini

### Çatı İç Yapısı ve Doğrulama
- [Canlı Oyun Doğrulama Matrisi (`v0.6.0`)](docs/live-verification.md) — Doğrulanmış Windows (`CNF-Larp`, `Larp`, `LarpCity`, `LARPSLOP`, `ReVIctory`, `Vesper`, `VIctory`, `Vodka`) ve Linux (`xmem`) runner'ları ile canlı oyun özellik matrisi
- [Hikâye Akışı ve Kayıt Koruması](docs/story-flow.md) — 266 hikâye grafiği düğümü (`220` adlandırılmış görev), `vise.story.*` betik API'si ve NPC kılığı kayıt koruması
- [Native'ler ve Arayüz Çağrısı (`C ABI 1.1`)](docs/natives-abi-1.1.md) — Yalnızca eklemeli native ve türlü arayüz dağıtım belirtimi ile JSON native harita biçimi
- [Mimari Genel Bakış](docs/architecture.md) — Süreç modeli, önyükleme sırası, profiller, betik iş parçacığı kancası ve bindirme tasarımı
- [C ABI Belirtimi](docs/abi.md) — Sürümleme, çağrı kuralları, giriş/kapanış sözleşmesi, tutamaçlar ve dizgi görünümleri
- [Runner Entegrasyon Kılavuzu](docs/runner-integration.md) — Sürükle-bırak `xinput1_4.dll` düzeni, eşlenmiş PE önyükleme yaşam döngüsü, DX12 ana bilgisayar notları ve geri alınabilir yerleştirme
- [Çevrimdışı Çekirdek Sözleşmesi](core/README.md) — Oturum sahipliği, çekirdek iç yapısı, hata yalıtımı, DX12 bindirme ana bilgisayarı ve `vise_core.dll` çalışma zamanı
- [Çevrimdışı Test Ana Bilgisayarları ve DX12 Test Düzeni](hosts/README.md) — CTest çalıştırma, tanılama test düzenleri, bindirme/vtable testleri ve DX12 penceresi
- [Luau Eklentisi ve Windows Demo Kılavuzu](plugins/luau/README.md) — Hızlı başlangıç, anında yeniden yükleme semantiği, `WAIT` sınırları ve harici SDK derlemeleri
- [Çevrimdışı Sürüm Kontrol Listesi](docs/offline-release-checklist.md) — Windows x64 aday paketleri için doğrulama adımları
- [Katkı Kılavuzu](CONTRIBUTING.md) — Yerel iş akışı, kodlama kuralları ve çekme isteği kontrol listesi

---

## Katkıda Bulunanlar ve Hukuki Notlar

- **reditec** ([SparkIV](https://github.com/reditec/SparkIV) ve [OpenRage](https://github.com/reditec/openrage), MIT) — VISE x64 sökme doğrulamasıyla birleştirilen, GTA VI `1.0.2.1` native işleyicileri ve RVA tabloları üzerine temel açık kaynak araştırması.
- **zexrox** ([vise-forge](https://github.com/zexrox/vise-forge), MIT ve [vehicle-forge](https://github.com/zexrox/vehicle-forge)) — VISE'a aktarılan yerel eklenti araç başlangıç VFS'i, keşif ve oluşturma mimarisi. Bkz. [Vehicle Forge eklenti araçları](docs/vehicle-addons.md).
- **ragetools** ([vi-natives](https://github.com/ragetools/vi-natives) ve [rage.tools](https://rage.tools/#/gta6/natives)) — İkili düzeyde doğrulanmış 6.829 `1.0.2.1` işleyicinin tamamında eşitlenen, standart GTA VI native adlandırma uyumu, ad alanları ve güven üstverisi.
- **DeadlineEm** ([RAGE-Tools](https://github.com/Deadlineem/RAGE-Tools) ve [ragetools.stt.to](https://ragetools.stt.to/)) — Özgün RAGE-Tools projesini ve [`ragetools/vi-natives`](https://github.com/ragetools/vi-natives) ile birlikte ilk herkese açık GTA VI native listelerini oluşturdu.
- **ikt32** ([GTAVMenuBase](https://github.com/ikt32/GTAVMenuBase), MIT) — VISE'ın sıfırdan yazılmış [`vise-menu.asi`](plugins/vise-menu/) oluşturucusu için klasik GTA etkileşim menüsü oranları ve kullanıcı deneyimi ilhamı.
- **ACDevkit** ([Kerosene](https://github.com/ACDevkit/Kerosene) ve [ViceHook](https://github.com/ACDevkit/ViceHook), MIT) — VISE'ın çökmesiz NPC Model Değiştiricisine yön veren TLS görev belirteçli eşzamansız yaya oluşturma kalıpları; ayrıca MIT lisansı altında VISE Menü'ye aktarılan Antrenman ve Fitness seviyeleri ile Kum Havuzu Oyuncakları.
- **joeplenty** ([menyoo-dx12](https://github.com/joeplenty/menyoo-dx12), MIT) — Nesne Oluşturucu için canlı `g_ObjectPool` (`0x0ABBE2E8`) AABB insan ölçeğinde nesne filtreleme başvurusu.
- **shyncf-source** ([gta6-runtime-hashes](https://github.com/shyncf-source/gta6-runtime-hashes)) — VISE Menü'nün Dünya Noktaları ve Senaryolar kataloglarına entegre edilen Leonida dünya noktaları/mağazalarının, etiket hash'lerinin ve kayıt defteriyle doğrulanmış 742 NPC senaryosunun canlı 1.0.2.1 çalışma zamanı bellek dökümü (resmî `en-US` etiketleri 1.0.2.1 metin tablosundan çözümlenmiştir).
- **ApolloVulpez** ([QuicksilverVI](https://github.com/ApolloVulpez/QuicksilverVI), MIT) — VISE Menü'nün oyun motoru yerel Hızlı Koşusunu çalıştıran, ikili düzeyde doğrulanmış `1.0.2.1` fizik entegratörü, temas çözücü, dönüş geri alma, çarpıştırıcı hız sınırı ve animasyon zaman adımı kancaları.
- **Dear ImGui** ([ocornut/imgui](https://github.com/ocornut/imgui), MIT) ve **Luau** ([luau-lang/luau](https://github.com/luau-lang/luau), MIT) — Gömülü arayüz oluşturma ve korumalı alanlı betik çalışma zamanları.
- **Topluluk** — Destek, vitrin betikleri ve sürüm güncellemeleri için resmî [VISE Fluxer Sunucusu](https://fluxer.gg/qVj9nZUv)'na katılın.
- VISE, [MIT Lisansı](LICENSE) kapsamında yalnızca **çevrimdışı, tek oyunculu kullanım** için geliştirilmiştir. Bu depo oyun ikili dosyaları, varlıkları, dökümleri, anahtarları veya uyumluluk katmanları içermez. Oyunun yasal bir kopyasına sahip olmanız gerekir.

---

## Geliştirmeyi Destekleyin

VISE, MIT Lisansı altında ücretsiz ve açık kaynaklıdır. Süregelen geliştirmeyi desteklemek isterseniz isteğe bağlı kripto bağışları memnuniyetle karşılanır:

- **USDT (BEP-20 / BNB Smart Chain):** `0x27B959eFc6901b918d0Dd203A33DbeE77a98B44F`
