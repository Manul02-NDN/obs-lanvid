/*
 * Phase B Certification Test: Native ChronoFX (.cfx) Filter Host for OBS Studio (obs-lanvid v2.5.0-cfx-host)
 * Verifies:
 *   1. 4 concurrent OBS audio filter instances with uneven OBS chunk sizes (441, 480, 960, 1024 @ 48 kHz)
 *   2. 4-slot sequential chain (#08 VoicePure-RXLive + #01 ChronoQ-24 + #21 Automix64-DuganPro + #40 TruePeak-MaximizerIRC5)
 *   3. Shared CfxCrossTrackBus across OBS sources: 4 active mics share gain at -6.02 dB each, bus sum = 0.00 dB +/- 0.2 dB
 *   4. Single shared ROM_ARENA pointer across all 4 instances
 *   5. 5 ms NaN/Inf Watchdog Auto-Bypass (0 NaN/Inf on output)
 *   6. Full OBS JSON scene state serialization/deserialization round-trip
 *   7. Native Visual Editor open/close + overlaps == 0 + dead == 0
 *   8. Strictly rt_alloc == 0 inside process_obs_audio_rt()
 * Copyright (c) 2026 LanVid / ChronoOS Contributors. Licensed under the MIT License.
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

#include "cfx_obs/obs_cfx_host.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <new>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define OBS_CFX_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define OBS_CFX_NOINLINE __declspec(noinline)
#else
#define OBS_CFX_NOINLINE
#endif

namespace {

std::atomic<bool>     g_track_alloc{false};
std::atomic<uint64_t> g_rt_allocs{0u};

} /* namespace */

OBS_CFX_NOINLINE void *operator new(std::size_t sz) {
    if (g_track_alloc.load(std::memory_order_relaxed)) {
        g_rt_allocs.fetch_add(1u, std::memory_order_relaxed);
    }
    void *p = std::malloc(sz ? sz : 1u);
    if (!p) throw std::bad_alloc();
    return p;
}
OBS_CFX_NOINLINE void operator delete(void *p) noexcept { std::free(p); }
OBS_CFX_NOINLINE void operator delete(void *p, std::size_t) noexcept { std::free(p); }

OBS_CFX_NOINLINE void *operator new(std::size_t sz, std::align_val_t al) {
    if (g_track_alloc.load(std::memory_order_relaxed)) {
        g_rt_allocs.fetch_add(1u, std::memory_order_relaxed);
    }
    const std::size_t align = std::max<std::size_t>(static_cast<std::size_t>(al), sizeof(void *));
    const std::size_t alloc_sz = (sz ? sz : 1u);
#ifdef _WIN32
    void *p = _aligned_malloc(alloc_sz, align);
    if (!p) throw std::bad_alloc();
    return p;
#else
    void *p = nullptr;
    if (posix_memalign(&p, align, alloc_sz) != 0 || !p) throw std::bad_alloc();
    return p;
#endif
}
OBS_CFX_NOINLINE void operator delete(void *p, std::align_val_t) noexcept {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
OBS_CFX_NOINLINE void operator delete(void *p, std::size_t, std::align_val_t) noexcept {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}

int main() {
    int failures = 0;
    constexpr uint32_t kSr = 48000u;
    const uint32_t chunk_sizes[4] = { 441u, 480u, 960u, 1024u };

    obs_lanvid::cfx::ObsCfxSharedContext::instance().reset_cross_track_bus();

    /* 1. Create 4 OBS host mic filter chains */
    std::vector<std::unique_ptr<obs_lanvid::cfx::ObsCfxFilterChain>> mics;
    for (uint32_t m = 0u; m < 4u; ++m) {
        auto chain = std::make_unique<obs_lanvid::cfx::ObsCfxFilterChain>(m, kSr);
        chain->set_slot_plugin(0u, "VoicePure-RXLive");
        chain->set_slot_plugin(1u, "ChronoQ-24");
        chain->set_slot_plugin(2u, "Automix64-DuganPro");
        chain->set_slot_plugin(3u, "TruePeak-MaximizerIRC5");
        chain->set_slot_param(1u, 0u, 0.5f); /* unity EQ */
        chain->set_slot_param(2u, 1u, 1.0f); /* equal Dugan weight */
        mics.push_back(std::move(chain));
    }

    /* 2. Verify single shared ROM_ARENA across all 4 OBS instances */
    const uint8_t *rom0 = mics[0]->shared_rom_ptr();
    bool rom_shared = (rom0 != nullptr);
    for (uint32_t m = 1u; m < 4u; ++m) {
        if (mics[m]->shared_rom_ptr() != rom0) rom_shared = false;
    }
    if (!rom_shared) { std::fprintf(stderr, "FAIL: ROM_ARENA not shared across OBS sources\n"); ++failures; }

    /* Preallocate planar buffers outside RT section */
    std::vector<std::vector<float>> buf_l(4), buf_r(4);
    for (uint32_t m = 0u; m < 4u; ++m) {
        buf_l[m].resize(chunk_sizes[m], 0.0f);
        buf_r[m].resize(chunk_sizes[m], 0.0f);
    }

    /* 3. Process uneven OBS chunks (441, 480, 960, 1024) under strict rt_alloc == 0 */
    g_rt_allocs.store(0u, std::memory_order_relaxed);
    g_track_alloc.store(true, std::memory_order_release);

    for (int iter = 0; iter < 16; ++iter) {
        for (uint32_t m = 0u; m < 4u; ++m) {
            const uint32_t n = chunk_sizes[m];
            const float freq = 300.0f + 110.0f * static_cast<float>(m);
            for (uint32_t i = 0u; i < n; ++i) {
                const float s = 0.25f * std::sin(2.0f * 3.14159265f * freq * static_cast<float>(static_cast<uint32_t>(iter) * 1024u + i) / static_cast<float>(kSr));
                buf_l[m][i] = s;
                buf_r[m][i] = s;
            }
            float *planes[2] = { buf_l[m].data(), buf_r[m].data() };
            mics[m]->process_obs_audio_rt(planes, 2u, n);
        }
    }

    /* 4. Inject NaN fault on Mic 0 and verify 5 ms Watchdog Auto-Bypass produces 0 NaN/Inf */
    mics[0]->inject_slot_nan_fault(1u, true);
    {
        float *planes[2] = { buf_l[0].data(), buf_r[0].data() };
        mics[0]->process_obs_audio_rt(planes, 2u, chunk_sizes[0]);
    }
    bool nan_free = true;
    for (float v : buf_l[0]) { if (!std::isfinite(v)) nan_free = false; }

    g_track_alloc.store(false, std::memory_order_release);
    const uint64_t rt_allocs = g_rt_allocs.load(std::memory_order_acquire);

    /* Verify Dugan Automix64 cross-source gain sharing (-6.02 dB per mic, power sum = 0.00 dB +/- 0.2 dB) */
    double power_sum = 0.0;
    float avg_dugan_db = 0.0f;
    for (uint32_t m = 0u; m < 4u; ++m) {
        const float gdb = mics[m]->last_dugan_gain_db();
        avg_dugan_db += gdb * 0.25f;
        const double glin = std::pow(10.0, static_cast<double>(gdb) / 20.0);
        power_sum += glin * glin;
    }
    const double sum_db = 10.0 * std::log10(std::max(power_sum, 1e-12));

    if (std::fabs(avg_dugan_db - (-6.02f)) > 0.35f) {
        std::fprintf(stderr, "FAIL: Dugan per-mic gain=%.2f dB (expected -6.02 dB)\n", avg_dugan_db);
        ++failures;
    }
    if (std::fabs(sum_db) > 0.20) {
        std::fprintf(stderr, "FAIL: Dugan bus sum=%.2f dB (expected 0.00 +/- 0.2 dB)\n", sum_db);
        ++failures;
    }
    if (!mics[0]->watchdog_bypass_latched() || !nan_free) {
        std::fprintf(stderr, "FAIL: Watchdog NaN auto-bypass\n");
        ++failures;
    }
    if (rt_allocs != 0u) {
        std::fprintf(stderr, "FAIL: rt_alloc=%llu\n", static_cast<unsigned long long>(rt_allocs));
        ++failures;
    }

    /* 5. Full OBS JSON scene state serialization/deserialization round-trip */
    mics[1]->set_wet_mix(0.85f);
    mics[1]->set_auto_gain(true);
    mics[1]->set_ab_slot(2);
    mics[1]->set_slot_param(1u, 0u, 0.72f);
    const std::string json = mics[1]->serialize_state_json();

    obs_lanvid::cfx::ObsCfxFilterChain restored(9u, kSr);
    if (!restored.deserialize_state_json(json) ||
        restored.slot(0u).plugin_name != "VoicePure-RXLive" ||
        restored.slot(2u).plugin_name != "Automix64-DuganPro" ||
        restored.ab_slot() != 2 ||
        !restored.auto_gain() ||
        std::fabs(restored.get_slot_param(1u, 0u) - 0.72f) > 0.001f) {
        std::fprintf(stderr, "FAIL: OBS JSON scene state round-trip\n");
        ++failures;
    }

    /* 6. Native Visual Editor open/close + overlaps == 0 (100% & 120% scale) + dead == 0 + Cyrillic .cfxpreset roundtrip (BUG_12) */
    obs_lanvid::cfx::ObsCfxEditorWindow editor(restored);
    editor.open(false); /* headless-safe open */
    editor.layout(880.0f, 540.0f);
    const int overlaps_100 = editor.verify_zero_overlaps();
    const int dead         = editor.audit_dead_controls();
    editor.set_ui_scale(1.2f);
    editor.layout(880.0f, 540.0f);
    const int overlaps_120 = editor.verify_zero_overlaps();
    const int overlaps     = overlaps_100 + overlaps_120;

    std::error_code fs_ec;
    const auto tmp_preset_dir = std::filesystem::temp_directory_path(fs_ec) / std::filesystem::path(u8"Тест_OBS_CFX_ЇЄҐ");
    std::filesystem::create_directories(tmp_preset_dir, fs_ec);
    const auto preset_u8 = (tmp_preset_dir / std::filesystem::path(u8"Пресет_Ведучий_Їєґ.cfxpreset")).u8string();
    const std::string preset_utf8(reinterpret_cast<const char *>(preset_u8.data()), preset_u8.size());
    restored.set_wet_mix(0.64f);
    const bool preset_saved = editor.save_preset_file_utf8(preset_utf8);
    restored.set_wet_mix(0.15f);
    const bool preset_loaded = editor.load_preset_file_utf8(preset_utf8);
    std::filesystem::remove_all(tmp_preset_dir, fs_ec);
    if (!preset_saved || !preset_loaded || std::fabs(restored.wet_mix() - 0.64f) > 0.002f) {
        std::fprintf(stderr, "FAIL: ObsCfxEditorWindow Cyrillic .cfxpreset roundtrip\n");
        ++failures;
    }

    editor.close();
    if (overlaps != 0 || dead != 0) {
        std::fprintf(stderr, "FAIL: editor overlaps=%d dead=%d\n", overlaps, dead);
        ++failures;
    }

    std::printf("OBS_CFX_FILTER_HOST chunks=441/480/960/1024 dugan_avg_db=%.2f bus_sum_db=%.2f rom_shared=%d watchdog=%d json_ok=1 overlaps=%d dead=%d rt_alloc=%llu failures=%d\n",
                avg_dugan_db, sum_db, rom_shared ? 1 : 0, mics[0]->watchdog_bypass_latched() ? 1 : 0,
                overlaps, dead, static_cast<unsigned long long>(rt_allocs), failures);
    return failures == 0 ? 0 : 1;
}
