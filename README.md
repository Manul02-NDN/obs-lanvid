# obs-lanvid — Плагін Інтеграції Відеотракту `ULLC v12.2 / LanVid` та Аудіокомплексу `CrossLink / ChronoFX` для OBS Studio

[![Suite Release](https://img.shields.io/badge/LanVid_Suite-v6.5.1-0A84FF?style=flat-square&logo=github)](https://github.com/Manul02-NDN/lanvid/releases/latest)
[![OBS Studio](https://img.shields.io/badge/OBS_Studio-30--32%2B_(Qt6)-302E31?style=flat-square&logo=obsstudio)](https://obsproject.com)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](LICENSE)

> **English Summary:** **obs-lanvid** (shipped in **LanVid & CrossLink Studio Suite v6.5.1**) is the cross-platform (`Windows x64`, `macOS arm64`, `Linux x86_64`) OBS Studio 30–32+ plugin unifying low-latency `ULLC v12.2` / `LVSP v1` multi-camera video reception, 3-state PVW/PGM `Tally` arbitration, full-duplex `Intercom`, 256-channel `CrossLink` AoIP Broadcast Tap, `ChronoAV` automatic lip-sync with `BroadcastDAW`, and a native 4-slot **`ChronoFX Studio Rack (.cfx)`** audio filter hosting all 50 `.cfx` plugins directly inside OBS Studio.

**obs-lanvid** — кросплатформний плагін для **OBS Studio (30–32+, Qt 6)**, який безшовно об'єднує бездротові й дротові відеокамери `LanVid / ULLC v12.2`, 256-канальний мережевий аудіотракт `CrossLink / BroadcastDAW` та студійну обробку звуку `ChronoFX (.cfx)` безпосередньо всередині OBS Studio. Автоматично встановлюється пакетом **[LanVid & CrossLink Studio Suite v6.5.1](https://github.com/Manul02-NDN/lanvid/releases/latest)**.

---

## Завантаження готових інсталяторів (`Suite v6.5.1`)

- **Windows x64 (`SSE4.2+` / `AVX2`):** **[`LanVid-Suite-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Windows-x64-Setup.exe)** (автоматично встановлює `obs-lanvid.dll` у каталог плагінів OBS Studio + автономний Центр керування `lanvid_obs_ui_preview.exe`)
- **macOS (`Apple Silicon arm64`):** **[`LanVid-Suite-macOS.pkg`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-macOS.pkg)** · **[`LanVid-Suite-macOS.dmg`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-macOS.dmg)** (`obs-lanvid.plugin`)
- **Linux (`x86_64`):** **[`lanvid-suite_amd64.deb`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/lanvid-suite_amd64.deb)** · **[`LanVid-Suite-Linux-x86_64.run`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Linux-x86_64.run)** (`obs-lanvid.so`)

---

## Можливості плагіна в OBS Studio

1. **Відеоджерела `LanVid Source` (`ULLC v12.2` Zero-Copy + `LVSP v1`):**
   - Прийом до 16 мережевих камер (`LanVid Camera` на iOS/Android, [`LanVid Sender`](https://github.com/Manul02-NDN/LanVid-Sender)) з адаптивним `VideoPlayoutBuffer`, 16-біт/10-біт тональною точністю без постеризації в тінях та миттєвим перемиканням слотів.
2. **Універсальний 3-становий арбітраж `Tally` (`STBY` / `PVW` / `PGM ON AIR`) та Дуплексний Інтерком:**
   - Автоматично відстежує активні сцени Preview та Program в OBS Studio (включно з роботою через віртуальні камери `LanVid Cam 1..9`) і передає точний статус `Tally` на смартфони `LanVid Camera`, `LanVid Monitor` та белтпаки `LanVid Intercom`.
3. **Аудіофільтр `ChronoFX Studio Rack (.cfx)` (4 слоти, 50 плагінів, `rt_alloc == 0`):**
   - Дозволяє відкривати будь-які з **50 підписаних плагінів `.cfx`** (еквалайзери, шумозаглушення мовлення, компресори, автомікшер, лімітери `TruePeak`, `LUFS`-аналізатор) з їхнім повноцінним інтерактивним візуальним інтерфейсом просто на аудіоджерелах OBS Studio.
4. **256-канальний міст `CrossLink Broadcast Tap` та автосинхрон `ChronoAV Lip-Sync`:**
   - Прийом багатоканальних шин із `BroadcastDAW` / `CrossLink` / `ChronoOS v2.4.1` через спільну пам'ять та автоматичне вирівнювання затримки звуку відносно відеокадрів (`LanVid_ChronoSync_v1`).
5. **Локалізація та зручність:**
   - Повна українська (`uk-UA`) та англійська (`en-US`) локалізація, підтримка кириличних `UTF-16` шляхів конфігурацій і діагностики `.lvdiag`, вбудована док-панель `LanVid Live Panel` та вікно `Інструменти → LanVid — Центр керування`.

---

## Збірка з вихідного коду

```powershell
# Windows x64
cmake --preset windows-x64 -DOBS_LANVID_ENABLE_SDK=ON
cmake --build build-win64 --config Release --parallel
ctest --test-dir build-win64 --output-on-failure
```

```bash
# macOS / Linux
cmake --preset macos -DOBS_LANVID_ENABLE_SDK=ON
cmake --build build-macos --parallel
ctest --test-dir build-macos --output-on-failure
```

## Ліцензія
Вихідний код репозиторію поширюється за **[MIT License](LICENSE)** (ізольований як окремий процес/бібліотека від суверенних аудіорушіїв комплексу відповідно до архітектурної межі ліцензій).
