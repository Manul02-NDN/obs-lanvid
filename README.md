# obs-lanvid — Cross-Platform OBS Studio Plugin for LanVid Protocol (v3.0.0)

Cross-platform (**macOS, Windows, Linux**) OBS Studio plugin (OBS 30–32+, Qt 6) providing complete integration with the **LanVid Video Protocol (`LVSP v1` & `LVC DCT`, `H.264/H.265`, 2-channel stereo audio)**:

- **OBS Source (`LanVid Source` / «Джерело LanVid»):** Multi-Cam Hub Slot (`:5006`) and Direct UDP Receiver (`:5000`), `VideoPlayoutBuffer` (Fixed/Adaptive, `5..250 ms`), 48 kHz stereo audio jitter buffer (`5..60 ms`), concealment, signal-loss handling, and automatic OBS PVW/PGM Tally sync.
- **OBS Tool (`Інструменти → LanVid — Центр керування` / `Tools → LanVid Control Center`):** 7-section Qt 6 studio interface covering 100% of LanVid v3.0.0 settings & controls (Network + Dual-NIC 1+1 Failover + QR Pairing, Multi-Cam 1..16, Remote Camera Control & Bidirectional VideoConfigSync, Main/Preview Sender TX, Tally & Full-Duplex Intercom `:5022`, Multi-Cam ISO Recording + OS VideoBus, Live Telemetry & Diagnostics).
- **OBS Dock (`LanVid Live Panel`):** Compact live-broadcast dock for Tally LEDs, Intercom PTT/All-Call, TX toggle, ISO REC + Timecode, and QR pairing.
- **OBS Filter (`LanVid Dedicated Output`):** Attach a dedicated LanVid TX output to any individual OBS source or scene.
- **Localization:** Full Ukrainian (`uk-UA`) and English (`en-US`) support synced with OBS locale + live language toggle.

## Build, Test & Install (macOS)

```bash
cmake --preset macos -DOBS_LANVID_ENABLE_SDK=ON
cmake --build build-macos --parallel
ctest --test-dir build-macos --output-on-failure
cmake --build build-macos --target install-obs-macos
```

## Standalone UI Launcher (Live SDK or Demo Preview)

```bash
# Live LanVid Video SDK v3.0.0 engine (real LAN Discovery, Multi-Cam :5006, Tally :5022, TX, ISO):
QT_PLUGIN_PATH="$PWD/.deps/qt6/plugins" ./build-macos/lanvid_obs_ui_preview --live

# Offline Demo/UI showcase mode:
QT_PLUGIN_PATH="$PWD/.deps/qt6/plugins" ./build-macos/lanvid_obs_ui_preview
```

Options: `--live`, `--uk`, `--en`, `--light`, `--screenshot-dir <dir>`.

## Cross-Platform Presets

- **macOS:** `cmake --preset macos` or `cmake --preset macos-universal`
- **Windows x64:** `cmake --preset windows-x64`
- **Linux x86_64:** `cmake --preset linux-x86_64`
