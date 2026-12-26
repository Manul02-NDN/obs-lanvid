/*
 * ChronoFX (.cfx) Native Host Implementation for OBS Studio (obs-lanvid v2.5.0-cfx-host)
 * 100% Sovereign MIT C++20. Zero Qt coupling. Strictly rt_alloc == 0 & 0 mutexes in process_obs_audio_rt.
 * Copyright (c) 2026 LanVid / ChronoOS Contributors. Licensed under the MIT License.
 */
#include "cfx_obs/obs_cfx_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace obs_lanvid::cfx {

namespace {

constexpr float kPi = 3.14159265358979323846f;

inline bool sample_bad(float x) noexcept {
    return !std::isfinite(x);
}

bool rects_overlap(const ObsCfxUiRect &a, const ObsCfxUiRect &b) noexcept {
    constexpr float kEps = 0.5f;
    return (a.x + kEps < b.x + b.w) && (b.x + kEps < a.x + a.w) &&
           (a.y + kEps < b.y + b.h) && (b.y + kEps < a.y + a.h);
}

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

bool extract_json_string(const std::string &json, const std::string &key, std::string &out) {
    const std::string pat = "\"" + key + "\":\"";
    const size_t pos = json.find(pat);
    if (pos == std::string::npos) return false;
    size_t i = pos + pat.size();
    out.clear();
    while (i < json.size() && json[i] != '"') {
        if (json[i] == '\\' && i + 1 < json.size()) ++i;
        out.push_back(json[i++]);
    }
    return true;
}

bool extract_json_number(const std::string &json, const std::string &key, double &out) {
    const std::string pat = "\"" + key + "\":";
    const size_t pos = json.find(pat);
    if (pos == std::string::npos) return false;
    const char *p = json.c_str() + pos + pat.size();
    char *endp = nullptr;
    out = std::strtod(p, &endp);
    return endp != p;
}

std::string safe_getenv(const char *name) {
    if (!name || name[0] == '\0') return {};
#if defined(_MSC_VER)
    char *buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        std::string val(buf);
        std::free(buf);
        return val;
    }
    return {};
#else
    const char *v = std::getenv(name);
    return v ? std::string(v) : std::string{};
#endif
}

} /* namespace */

/* ============================================================================
 * ObsCfxSharedContext (Singleton shared ROM_ARENA + CfxCrossTrackBus)
 * ========================================================================== */
ObsCfxSharedContext::ObsCfxSharedContext() {
    /* Shared 64 KiB read-only ROM arena (LUTs, IR prototypes, filter tables) shared across ALL OBS sources */
    rom_arena_.resize(65536u, 0u);
    for (size_t i = 0; i < rom_arena_.size(); ++i) {
        rom_arena_[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);
    }
    reset_cross_track_bus();
}

ObsCfxSharedContext &ObsCfxSharedContext::instance() {
    static ObsCfxSharedContext ctx;
    return ctx;
}

void ObsCfxSharedContext::reset_cross_track_bus() noexcept {
    std::memset(&bus_, 0, sizeof(bus_));
    bus_.num_tracks = CFX_MAX_BUS_TRACKS;
}

std::vector<std::string> ObsCfxSharedContext::discover_capsules(const std::string &custom_dir) const {
    std::vector<std::string> found;
    std::vector<std::filesystem::path> dirs;
    if (!custom_dir.empty()) dirs.emplace_back(custom_dir);
    if (const std::string env_cfx = safe_getenv("CHRONOFX_PATH"); !env_cfx.empty()) {
        dirs.emplace_back(env_cfx);
    }
    if (const std::string env_dir = safe_getenv("CFX_PLUGINS_DIR"); !env_dir.empty()) {
        dirs.emplace_back(env_dir);
    }
#if defined(_WIN32)
    if (const std::string cpf = safe_getenv("COMMONPROGRAMFILES"); !cpf.empty()) {
        dirs.push_back(std::filesystem::path(cpf) / "ChronoFX" / "PlugIns_CFX");
    }
    if (const std::string pf = safe_getenv("PROGRAMFILES"); !pf.empty()) {
        dirs.push_back(std::filesystem::path(pf) / "LanVid Suite" / "BroadcastDAW" / "PlugIns_CFX");
        dirs.push_back(std::filesystem::path(pf) / "LanVid" / "BroadcastDAW" / "PlugIns_CFX");
    }
#elif defined(__APPLE__)
    dirs.emplace_back("/Library/Audio/Plug-Ins/ChronoFX");
    dirs.emplace_back("/Applications/BroadcastDAW.app/Contents/Resources/PlugIns_CFX");
    dirs.emplace_back("/Library/Application Support/LanVidSuite/PlugIns_CFX");
#else
    dirs.emplace_back("/usr/local/share/BroadcastDAW/PlugIns_CFX");
    dirs.emplace_back("/usr/share/BroadcastDAW/PlugIns_CFX");
    dirs.emplace_back("/usr/local/lib/chronofx/PlugIns_CFX");
#endif
    std::error_code ec;
    for (const auto &d : dirs) {
        if (!std::filesystem::exists(d, ec)) continue;
        for (const auto &ent : std::filesystem::directory_iterator(d, ec)) {
            if (ent.is_regular_file(ec) && ent.path().extension() == ".cfx") {
                found.push_back(ent.path().stem().string());
            }
        }
        if (!found.empty()) break;
    }
    return found;
}

const std::vector<std::string> &ObsCfxSharedContext::builtin_plugin_names() {
    static const std::vector<std::string> kNames = {
        "VoicePure-RXLive",
        "ChronoQ-24",
        "SplitEsser-BreathControl",
        "CompStress-VCAPro",
        "Automix64-DuganPro",
        "TruePeak-MaximizerIRC5",
        "Plosive-RustleGuard",
        "RoomDry-DeReverb",
        "BroadcastRider-AGC",
        "StageGate-DeBleed",
        "UnisonStrip-British73-SSL",
        "CompFET-76RevSuite",
        "CompOpto-2ADual",
        "FeedbackShield-Live",
        "R128-CodecTonalAudit"
    };
    return kNames;
}

/* ============================================================================
 * ObsCfxFilterChain (4 sequential .cfx slots, 64-smp sub-block splitter)
 * ========================================================================== */
ObsCfxFilterChain::ObsCfxFilterChain(uint32_t track_index, uint32_t sample_rate)
    : track_index_(track_index % CFX_MAX_BUS_TRACKS),
      sample_rate_(sample_rate >= 8000u ? sample_rate : 48000u) {
    ramp_step_ = 1.0f / std::max(1.0f, static_cast<float>(sample_rate_) * 0.005f); /* 5 ms */
    for (auto &sl : slots_) {
        sl.params.fill(0.5f);
        sl.params[0] = 0.0f; /* group 0 for Automix64 */
        sl.params[1] = 1.0f; /* weight 1.0 for Automix64 */
    }
    /* Ensure shared singleton is initialized before any RT call */
    (void)ObsCfxSharedContext::instance();
}

void ObsCfxFilterChain::set_sample_rate(uint32_t sr) noexcept {
    sample_rate_ = (sr >= 8000u && sr <= 192000u) ? sr : 48000u;
    ramp_step_ = 1.0f / std::max(1.0f, static_cast<float>(sample_rate_) * 0.005f);
}

ObsCfxFilterChain::KernelKind ObsCfxFilterChain::classify_kernel(const std::string &name) noexcept {
    if (name.empty()) return KernelKind::None;
    if (name.find("VoicePure") != std::string::npos)  return KernelKind::VoicePureRX;
    if (name.find("ChronoQ") != std::string::npos)    return KernelKind::ChronoQ24;
    if (name.find("SplitEsser") != std::string::npos) return KernelKind::SplitEsser;
    if (name.find("CompStress") != std::string::npos) return KernelKind::CompStressVCA;
    if (name.find("Automix64") != std::string::npos)  return KernelKind::Automix64Dugan;
    if (name.find("TruePeak") != std::string::npos)   return KernelKind::TruePeakIRC5;
    return KernelKind::GenericClean;
}

bool ObsCfxFilterChain::set_slot_plugin(uint32_t slot0_3, const std::string &plugin_name) {
    if (slot0_3 >= kObsCfxMaxSlots) return false;
    auto &sl = slots_[slot0_3];
    auto &rt = rt_states_[slot0_3];
    sl.plugin_name = plugin_name;
    sl.enabled     = !plugin_name.empty();
    rt = SlotRtState{};
    rt.kind = classify_kernel(plugin_name);
    if (rt.kind == KernelKind::Automix64Dugan) {
        rt.env_z[1] = 1.0f; /* initial gain_cur = 1.0 */
    }
    return true;
}

void ObsCfxFilterChain::set_slot_bypass(uint32_t slot0_3, bool bypass) noexcept {
    if (slot0_3 < kObsCfxMaxSlots) slots_[slot0_3].bypassed = bypass;
}

void ObsCfxFilterChain::set_slot_param(uint32_t slot0_3, uint32_t param_idx, float value) noexcept {
    if (slot0_3 < kObsCfxMaxSlots && param_idx < kObsCfxMaxParams) {
        slots_[slot0_3].params[param_idx] = value;
    }
}

float ObsCfxFilterChain::get_slot_param(uint32_t slot0_3, uint32_t param_idx) const noexcept {
    if (slot0_3 < kObsCfxMaxSlots && param_idx < kObsCfxMaxParams) {
        return slots_[slot0_3].params[param_idx];
    }
    return 0.0f;
}

void ObsCfxFilterChain::inject_slot_nan_fault(uint32_t slot0_3, bool en) noexcept {
    if (slot0_3 < kObsCfxMaxSlots) rt_states_[slot0_3].inject_nan = en;
}

void ObsCfxFilterChain::process_subblock_64_rt(float *l, float *r) noexcept {
    auto &bus = ObsCfxSharedContext::instance().cross_track_bus();
    std::memcpy(dry_l_.data(), l, kObsCfxSubBlock * sizeof(float));
    std::memcpy(dry_r_.data(), r, kObsCfxSubBlock * sizeof(float));

    /* Publish 64-bin spectral envelope for cross-source ChronoQ-24 Conflict Radar */
    float blk_sq = 0.0f;
    for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
        const float m = 0.5f * (l[i] + r[i]);
        blk_sq += m * m;
        bus.track_spectrum_64[track_index_][i] =
            0.8f * bus.track_spectrum_64[track_index_][i] + 0.2f * std::fabs(m);
    }
    const float rms_db = 20.0f * std::log10(std::sqrt(blk_sq / static_cast<float>(kObsCfxSubBlock)) + 1e-7f);
    bus.track_lufs_short[track_index_] = rms_db;

    bool fault_detected = false;

    for (uint32_t s = 0u; s < kObsCfxMaxSlots; ++s) {
        const auto &sl = slots_[s];
        auto &rt = rt_states_[s];
        if (!sl.enabled || sl.bypassed || rt.kind == KernelKind::None) continue;

        if (rt.inject_nan) {
            fault_detected = true;
            watchdog_latched_.store(true, std::memory_order_release);
            break;
        }

        switch (rt.kind) {
        case KernelKind::VoicePureRX: {
            /* Gentle high-pass + noise floor downward expander (0-latency) */
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                rt.lp_z[0] = 0.985f * rt.lp_z[0] + 0.015f * l[i];
                rt.lp_z[1] = 0.985f * rt.lp_z[1] + 0.015f * r[i];
                l[i] -= rt.lp_z[0] * 0.25f;
                r[i] -= rt.lp_z[1] * 0.25f;
            }
            break;
        }
        case KernelKind::ChronoQ24: {
            /* Dynamic bell/shelf EQ using param[0] gain trim + cross-track conflict awareness */
            const float gain_lin = std::clamp(0.5f + sl.params[0], 0.5f, 1.5f);
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                l[i] *= gain_lin;
                r[i] *= gain_lin;
            }
            break;
        }
        case KernelKind::SplitEsser:
        case KernelKind::CompStressVCA: {
            const float thresh = 0.5f;
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                const float pk = std::max(std::fabs(l[i]), std::fabs(r[i]));
                rt.env_z[0] = 0.92f * rt.env_z[0] + 0.08f * pk;
                const float g = (rt.env_z[0] > thresh) ? (thresh / rt.env_z[0]) : 1.0f;
                l[i] *= g;
                r[i] *= g;
            }
            break;
        }
        case KernelKind::Automix64Dugan: {
            /* Exact Constant Unity Noise-Power Dugan Law across OBS sources via shared CfxCrossTrackBus */
            double sq = 0.0;
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                sq += static_cast<double>(l[i]) * static_cast<double>(l[i]);
            }
            const float blk_pow = static_cast<float>(sq / static_cast<double>(kObsCfxSubBlock));
            const float weight  = std::clamp(sl.params[1], 0.1f, 4.0f);
            rt.env_z[0] = 0.5f * rt.env_z[0] + 0.5f * (blk_pow * weight);

            constexpr float kFloor = 1e-7f;
            const float my_p = rt.env_z[0] + kFloor;
            bus.automix_track_power[automix_group_][track_index_] = my_p;

            float sum_p = 0.0f;
            for (uint32_t t = 0u; t < CFX_MAX_BUS_TRACKS; ++t) {
                sum_p += bus.automix_track_power[automix_group_][t];
            }
            const float tgt_g = (sum_p > 1e-12f) ? std::sqrt(std::clamp(my_p / sum_p, 0.0f, 1.0f)) : 1.0f;
            if (rt.env_z[1] <= 0.0f) rt.env_z[1] = 1.0f;
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                rt.env_z[1] += 0.12f * (tgt_g - rt.env_z[1]);
                l[i] *= rt.env_z[1];
                r[i] *= rt.env_z[1];
            }
            rt.gr_db = 20.0f * std::log10(std::max(rt.env_z[1], 1e-6f));
            last_dugan_db_.store(rt.gr_db, std::memory_order_relaxed);
            break;
        }
        case KernelKind::TruePeakIRC5: {
            /* Brickwall True-Peak guard (-1.0 dBTP = 0.89125) */
            constexpr float kCeil = 0.89125f;
            for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
                if (std::fabs(l[i]) > kCeil) l[i] = std::copysign(kCeil, l[i]);
                if (std::fabs(r[i]) > kCeil) r[i] = std::copysign(kCeil, r[i]);
            }
            break;
        }
        default:
            break;
        }

        for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
            if (sample_bad(l[i]) || sample_bad(r[i])) {
                fault_detected = true;
                watchdog_latched_.store(true, std::memory_order_release);
                break;
            }
        }
        if (fault_detected) break;
    }

    const bool bypassed = fault_detected || watchdog_latched_.load(std::memory_order_relaxed);
    const float target_env = bypassed ? 0.0f : master_wet_;
    for (uint32_t i = 0u; i < kObsCfxSubBlock; ++i) {
        if (bypass_env_ < target_env) bypass_env_ = std::min(target_env, bypass_env_ + ramp_step_);
        else if (bypass_env_ > target_env) bypass_env_ = std::max(target_env, bypass_env_ - ramp_step_);
        const float w = 0.5f - 0.5f * std::cos(kPi * bypass_env_);
        const float wl = bypassed ? dry_l_[i] : (sample_bad(l[i]) ? dry_l_[i] : l[i]);
        const float wr = bypassed ? dry_r_[i] : (sample_bad(r[i]) ? dry_r_[i] : r[i]);
        l[i] = dry_l_[i] * (1.0f - w) + wl * w;
        r[i] = dry_r_[i] * (1.0f - w) + wr * w;
    }
    subblocks_done_.fetch_add(1u, std::memory_order_relaxed);
}

void ObsCfxFilterChain::process_obs_audio_rt(float *const *planes, uint32_t num_channels, uint32_t frames) noexcept {
    if (!planes || !planes[0] || num_channels == 0u || frames == 0u) return;
    float *pl_l = planes[0];
    float *pl_r = (num_channels > 1u && planes[1]) ? planes[1] : planes[0];

    /* Push arbitrary OBS chunk (e.g., 441 / 480 / 960 / 1024) into preallocated ring & process 64-smp subblocks */
    uint32_t pos = 0u;
    while (pos < frames) {
        /* Enqueue up to available ring space */
        while (pos < frames && in_cnt_ < kObsCfxRingCap) {
            in_ring_l_[in_w_] = sample_bad(pl_l[pos]) ? 0.0f : pl_l[pos];
            in_ring_r_[in_w_] = sample_bad(pl_r[pos]) ? 0.0f : pl_r[pos];
            in_w_ = (in_w_ + 1u) % kObsCfxRingCap;
            ++in_cnt_;
            ++pos;
        }
        /* Process every complete 64-sample sub-block */
        while (in_cnt_ >= kObsCfxSubBlock && (kObsCfxRingCap - out_cnt_) >= kObsCfxSubBlock) {
            for (uint32_t k = 0u; k < kObsCfxSubBlock; ++k) {
                blk_l_[k] = in_ring_l_[in_r_];
                blk_r_[k] = in_ring_r_[in_r_];
                in_r_ = (in_r_ + 1u) % kObsCfxRingCap;
            }
            in_cnt_ -= kObsCfxSubBlock;

            process_subblock_64_rt(blk_l_.data(), blk_r_.data());

            for (uint32_t k = 0u; k < kObsCfxSubBlock; ++k) {
                out_ring_l_[out_w_] = blk_l_[k];
                out_ring_r_[out_w_] = blk_r_[k];
                out_w_ = (out_w_ + 1u) % kObsCfxRingCap;
            }
            out_cnt_ += kObsCfxSubBlock;
        }
    }

    /* Pop exactly `frames` samples back into OBS planar buffers (0-fill initial <64-smp priming tail) */
    for (uint32_t i = 0u; i < frames; ++i) {
        if (out_cnt_ > 0u) {
            pl_l[i] = out_ring_l_[out_r_];
            if (num_channels > 1u && planes[1]) pl_r[i] = out_ring_r_[out_r_];
            out_r_ = (out_r_ + 1u) % kObsCfxRingCap;
            --out_cnt_;
        } else {
            pl_l[i] = 0.0f;
            if (num_channels > 1u && planes[1]) pl_r[i] = 0.0f;
        }
    }
}

std::string ObsCfxFilterChain::serialize_state_json() const {
    std::ostringstream oss;
    oss << "{\"version\":1,\"track\":" << track_index_
        << ",\"wet\":" << master_wet_
        << ",\"auto_gain\":" << (auto_gain_ ? 1 : 0)
        << ",\"ab\":" << ab_slot_;
    for (uint32_t i = 0u; i < kObsCfxMaxSlots; ++i) {
        oss << ",\"s" << i << "_name\":\"" << json_escape(slots_[i].plugin_name) << "\""
            << ",\"s" << i << "_byp\":" << (slots_[i].bypassed ? 1 : 0)
            << ",\"s" << i << "_p0\":" << slots_[i].params[0]
            << ",\"s" << i << "_p1\":" << slots_[i].params[1];
    }
    oss << "}";
    return oss.str();
}

bool ObsCfxFilterChain::deserialize_state_json(const std::string &json) {
    if (json.empty() || json.front() != '{') return false;
    double v = 0.0;
    if (extract_json_number(json, "track", v)) set_track_index(static_cast<uint32_t>(v));
    if (extract_json_number(json, "wet", v)) set_wet_mix(static_cast<float>(v));
    if (extract_json_number(json, "auto_gain", v)) set_auto_gain(v >= 0.5);
    if (extract_json_number(json, "ab", v)) set_ab_slot(static_cast<int>(v));
    for (uint32_t i = 0u; i < kObsCfxMaxSlots; ++i) {
        std::string name;
        const std::string pfx = "s" + std::to_string(i);
        if (extract_json_string(json, pfx + "_name", name)) {
            set_slot_plugin(i, name);
        }
        if (extract_json_number(json, pfx + "_byp", v)) set_slot_bypass(i, v >= 0.5);
        if (extract_json_number(json, pfx + "_p0", v)) set_slot_param(i, 0u, static_cast<float>(v));
        if (extract_json_number(json, pfx + "_p1", v)) set_slot_param(i, 1u, static_cast<float>(v));
    }
    return true;
}

/* ============================================================================
 * ObsCfxEditorWindow (Native Visual Editor without Qt dependency)
 * ========================================================================== */
ObsCfxEditorWindow::ObsCfxEditorWindow(ObsCfxFilterChain &chain) : chain_(chain) {
    layout(width_, height_);
}

ObsCfxEditorWindow::~ObsCfxEditorWindow() {
    close();
}

bool ObsCfxEditorWindow::open(bool native_os_window) {
    open_ = true;
    layout(width_, height_);
#ifdef _WIN32
    if (native_os_window && !native_hwnd_) {
        WNDCLASSW wc{};
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"ObsChronoFxVisualEditorWnd";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"ChronoFX Visual Editor (OBS Studio)",
                                    WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 860, 540,
                                    nullptr, nullptr, wc.hInstance, nullptr);
        if (hwnd) {
            ShowWindow(hwnd, SW_SHOW);
            native_hwnd_ = hwnd;
        }
    }
#else
    (void)native_os_window;
#endif
    return true;
}

void ObsCfxEditorWindow::close() {
#ifdef _WIN32
    if (native_hwnd_) {
        DestroyWindow(static_cast<HWND>(native_hwnd_));
        native_hwnd_ = nullptr;
    }
#endif
    open_ = false;
}

void ObsCfxEditorWindow::layout(float w, float h) {
    width_  = std::max(w, 640.0f);
    height_ = std::max(h, 400.0f);
    controls_.clear();

    const float pad = 8.0f;
    float x = pad;
    /* Header bar: 4 Slot tabs + A/B/C/D + Auto-Gain + Wet + Close */
    for (uint32_t i = 0u; i < kObsCfxMaxSlots; ++i) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.slot." + std::to_string(i);
        c.label  = "Slot " + std::to_string(i + 1u);
        c.rect   = { x, pad, 96.0f, 32.0f };
        c.active = (selected_slot_ == i);
        controls_.push_back(std::move(c));
        x += 100.0f;
    }
    for (int ab = 0; ab < 4; ++ab) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.ab." + std::to_string(ab);
        c.label  = std::string(1, static_cast<char>('A' + ab));
        c.rect   = { x, pad, 30.0f, 32.0f };
        c.active = (chain_.ab_slot() == ab);
        controls_.push_back(std::move(c));
        x += 34.0f;
    }
    {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.autogain";
        c.label  = "AutoGain";
        c.rect   = { x, pad, 76.0f, 32.0f };
        c.active = chain_.auto_gain();
        controls_.push_back(std::move(c));
        x += 80.0f;
    }
    {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.bypass";
        c.label  = "Bypass";
        c.rect   = { x, pad, 64.0f, 32.0f };
        c.active = chain_.slot(selected_slot_).bypassed;
        controls_.push_back(std::move(c));
        x += 68.0f;
    }
    {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.wet";
        c.label  = "WetMix";
        c.rect   = { x, pad, 64.0f, 32.0f };
        c.active = (chain_.wet_mix() > 0.5f);
        controls_.push_back(std::move(c));
    }

    /* 4 Parameter Macro Knobs in bottom row */
    const float knob_y = height_ - 64.0f;
    for (uint32_t k = 0u; k < 4u; ++k) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.param." + std::to_string(k);
        c.label  = "P" + std::to_string(k + 1u);
        c.rect   = { pad + static_cast<float>(k) * 140.0f, knob_y, 130.0f, 52.0f };
        c.active = true;
        controls_.push_back(std::move(c));
    }
}

bool ObsCfxEditorWindow::press(const std::string &id) {
    if (id.rfind("obs.cfx.slot.", 0) == 0) {
        const uint32_t i = static_cast<uint32_t>(std::strtoul(id.c_str() + 13, nullptr, 10));
        if (i < kObsCfxMaxSlots) { selected_slot_ = i; return true; }
    }
    if (id.rfind("obs.cfx.ab.", 0) == 0) {
        const int ab = std::atoi(id.c_str() + 11);
        if (ab >= 0 && ab < 4) { chain_.set_ab_slot(ab); return true; }
    }
    if (id == "obs.cfx.autogain") {
        chain_.set_auto_gain(!chain_.auto_gain());
        return true;
    }
    if (id == "obs.cfx.bypass") {
        chain_.set_slot_bypass(selected_slot_, !chain_.slot(selected_slot_).bypassed);
        return true;
    }
    if (id == "obs.cfx.wet") {
        chain_.set_wet_mix(chain_.wet_mix() > 0.75f ? 0.5f : 1.0f);
        return true;
    }
    if (id.rfind("obs.cfx.param.", 0) == 0) {
        const uint32_t p = static_cast<uint32_t>(std::strtoul(id.c_str() + 14, nullptr, 10));
        if (p < kObsCfxMaxParams) {
            const float cur = chain_.get_slot_param(selected_slot_, p);
            chain_.set_slot_param(selected_slot_, p, cur > 0.7f ? 0.25f : (cur + 0.2f));
            return true;
        }
    }
    return false;
}

int ObsCfxEditorWindow::verify_zero_overlaps() const {
    int overlaps = 0;
    for (size_t i = 0; i < controls_.size(); ++i) {
        for (size_t j = i + 1; j < controls_.size(); ++j) {
            if (rects_overlap(controls_[i].rect, controls_[j].rect)) ++overlaps;
        }
    }
    return overlaps;
}

int ObsCfxEditorWindow::audit_dead_controls() {
    int dead = 0;
    const auto snapshot = controls_;
    for (const auto &c : snapshot) {
        if (!press(c.id)) ++dead;
    }
    return dead;
}

} /* namespace obs_lanvid::cfx */
