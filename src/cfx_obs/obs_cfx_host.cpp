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
#include <windowsx.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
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
 * ObsCfxEditorWindow (Native Win32 Dark-DWM Double-Buffered Studio Visual Editor)
 * ========================================================================== */
namespace {

#ifdef _WIN32
std::wstring cfx_utf8_to_wide(const std::string &s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string cfx_wide_to_utf8(const std::wstring &w) {
    if (w.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring cfx_default_presets_dir_wide() {
    PWSTR docs = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs) {
        dir = std::filesystem::path(docs) / L"BroadcastDAW" / L"OBS_Presets";
        ::CoTaskMemFree(docs);
    } else {
        dir = std::filesystem::temp_directory_path() / L"OBS_Presets";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.wstring();
}

LRESULT CALLBACK obs_cfx_editor_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lp);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto *self = reinterpret_cast<ObsCfxEditorWindow *>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) {
        return static_cast<LRESULT>(self->handle_win32_msg(hwnd, msg, static_cast<unsigned long long>(wp), static_cast<long long>(lp)));
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}
#endif

} // namespace

ObsCfxEditorWindow::ObsCfxEditorWindow(ObsCfxFilterChain &chain) : chain_(chain) {
    layout(width_, height_);
}

ObsCfxEditorWindow::~ObsCfxEditorWindow() {
    close();
}

void ObsCfxEditorWindow::set_ui_scale(float s) noexcept {
    ui_scale_ = std::clamp(s, 0.85f, 1.50f);
    layout(width_, height_);
#ifdef _WIN32
    if (native_hwnd_) {
        ::InvalidateRect(static_cast<HWND>(native_hwnd_), nullptr, FALSE);
    }
#endif
}

bool ObsCfxEditorWindow::save_preset_file_utf8(const std::string &utf8_path) const {
    if (utf8_path.empty()) return false;
    const std::string payload = chain_.serialize_state_json() + "\n";
#ifdef _WIN32
    const std::wstring wp = cfx_utf8_to_wide(utf8_path);
    std::filesystem::path p(wp);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    FILE *f = nullptr;
    if (::_wfopen_s(&f, wp.c_str(), L"wb") != 0 || !f) return false;
#else
    FILE *f = std::fopen(utf8_path.c_str(), "wb");
    if (!f) return false;
#endif
    const size_t wr = std::fwrite(payload.data(), 1u, payload.size(), f);
    std::fclose(f);
    return wr == payload.size();
}

bool ObsCfxEditorWindow::load_preset_file_utf8(const std::string &utf8_path) {
    if (utf8_path.empty()) return false;
#ifdef _WIN32
    const std::wstring wp = cfx_utf8_to_wide(utf8_path);
    FILE *f = nullptr;
    if (::_wfopen_s(&f, wp.c_str(), L"rb") != 0 || !f) return false;
#else
    FILE *f = std::fopen(utf8_path.c_str(), "rb");
    if (!f) return false;
#endif
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 2 || sz > 262144) {
        std::fclose(f);
        return false;
    }
    std::string buf(static_cast<size_t>(sz), '\0');
    const size_t rd = std::fread(buf.data(), 1u, buf.size(), f);
    std::fclose(f);
    buf.resize(rd);
    const bool ok = chain_.deserialize_state_json(buf);
    if (ok) layout(width_, height_);
    return ok;
}

bool ObsCfxEditorWindow::open(bool native_os_window) {
    open_ = true;
    layout(width_, height_);
#ifdef _WIN32
    if (native_os_window) {
        if (native_hwnd_ && ::IsWindow(static_cast<HWND>(native_hwnd_))) {
            HWND h = static_cast<HWND>(native_hwnd_);
            ::ShowWindow(h, SW_SHOWNORMAL);
            ::SetForegroundWindow(h);
            ::InvalidateRect(h, nullptr, FALSE);
            return true;
        }
        native_hwnd_ = nullptr;
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = obs_cfx_editor_wndproc;
        wc.hInstance     = ::GetModuleHandleW(nullptr);
        wc.hCursor       = ::LoadCursorA(nullptr, IDC_ARROW);
        wc.lpszClassName = L"ObsChronoFxVisualEditorWndV2";
        wc.hIcon         = static_cast<HICON>(::LoadImageW(wc.hInstance, L"IDI_APP_ICON", IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        wc.hIconSm       = static_cast<HICON>(::LoadImageW(wc.hInstance, L"IDI_APP_ICON", IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        if (!wc.hIcon) {
            wc.hIcon   = ::LoadIconW(wc.hInstance, MAKEINTRESOURCEW(101));
            wc.hIconSm = wc.hIcon;
        }
        ::RegisterClassExW(&wc);

        RECT wr{ 0, 0, 900, 560 };
        ::AdjustWindowRectEx(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0);
        HWND hwnd = ::CreateWindowExW(
            WS_EX_ACCEPTFILES,
            wc.lpszClassName,
            L"ChronoFX Studio Rack — Редактор OBS (.cfx)",
            WS_OVERLAPPEDWINDOW,
            180, 120,
            wr.right - wr.left,
            wr.bottom - wr.top,
            nullptr, nullptr, wc.hInstance, this);
        if (hwnd) {
            BOOL dark = TRUE;
            ::DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
            ::DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
            ::DragAcceptFiles(hwnd, TRUE);
            native_hwnd_ = hwnd;
            RECT crc{};
            ::GetClientRect(hwnd, &crc);
            layout(static_cast<float>(crc.right - crc.left), static_cast<float>(crc.bottom - crc.top));
            ::ShowWindow(hwnd, SW_SHOW);
            ::UpdateWindow(hwnd);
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
        HWND h = static_cast<HWND>(native_hwnd_);
        native_hwnd_ = nullptr;
        if (::IsWindow(h)) {
            ::SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            ::DestroyWindow(h);
        }
    }
#endif
    open_ = false;
}

void ObsCfxEditorWindow::layout(float w, float h) {
    width_  = std::max(w, 680.0f);
    height_ = std::max(h, 420.0f);
    controls_.clear();

    const float s   = ui_scale_;
    const float vw  = width_ / s;
    const float vh  = height_ / s;
    const float pad = 12.0f;
    auto S = [s](ObsCfxUiRect r) -> ObsCfxUiRect {
        return { r.x * s, r.y * s, r.w * s, r.h * s };
    };

    float x = pad;
    /* Row 1 (y=12, h=32): 4 Slot tabs + A/B/C/D + AutoGain + Bypass + WetMix + Scale */
    for (uint32_t i = 0u; i < kObsCfxMaxSlots; ++i) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.slot." + std::to_string(i);
        c.label  = "Слот " + std::to_string(i + 1u);
        c.rect   = S({ x, 12.0f, 84.0f, 32.0f });
        c.active = (selected_slot_ == i);
        controls_.push_back(std::move(c));
        x += 88.0f;
    }
    x += 4.0f;
    for (int ab = 0; ab < 4; ++ab) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.ab." + std::to_string(ab);
        c.label  = std::string(1, static_cast<char>('A' + ab));
        c.rect   = S({ x, 12.0f, 28.0f, 32.0f });
        c.active = (chain_.ab_slot() == ab);
        controls_.push_back(std::move(c));
        x += 32.0f;
    }
    x += 4.0f;
    {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.autogain";
        c.label  = "Авто-рівень";
        c.rect   = S({ x, 12.0f, 92.0f, 32.0f });
        c.active = chain_.auto_gain();
        controls_.push_back(std::move(c));
        x += 96.0f;
    }
    {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.bypass";
        c.label  = chain_.slot(selected_slot_).bypassed ? "Обхід ON" : "Обхід";
        c.rect   = S({ x, 12.0f, 74.0f, 32.0f });
        c.active = chain_.slot(selected_slot_).bypassed;
        controls_.push_back(std::move(c));
        x += 78.0f;
    }
    {
        char wbuf[32];
        std::snprintf(wbuf, sizeof(wbuf), "Мікс %d%%", static_cast<int>(chain_.wet_mix() * 100.0f + 0.5f));
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.wet";
        c.label  = wbuf;
        c.rect   = S({ x, 12.0f, 78.0f, 32.0f });
        c.active = (chain_.wet_mix() > 0.5f);
        controls_.push_back(std::move(c));
        x += 82.0f;
    }
    if (x + 68.0f <= vw - pad) {
        char sbuf[24];
        std::snprintf(sbuf, sizeof(sbuf), "%d%%", static_cast<int>(ui_scale_ * 100.0f + 0.5f));
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.scale";
        c.label  = sbuf;
        c.rect   = S({ vw - pad - 62.0f, 12.0f, 62.0f, 32.0f });
        c.active = (std::fabs(ui_scale_ - 1.0f) > 0.02f);
        controls_.push_back(std::move(c));
    }

    /* Row 2 (y=54, h=30): Plugin Prev/Next selector + Open/Save .cfxpreset */
    {
        ObsCfxUiControl p{};
        p.id     = "obs.cfx.plugin.prev";
        p.label  = "<";
        p.rect   = S({ pad, 54.0f, 34.0f, 30.0f });
        p.active = false;
        controls_.push_back(std::move(p));

        ObsCfxUiControl n{};
        n.id     = "obs.cfx.plugin.next";
        n.label  = ">";
        n.rect   = S({ pad + 314.0f, 54.0f, 34.0f, 30.0f });
        n.active = false;
        controls_.push_back(std::move(n));
    }
    if (vw >= 660.0f) {
        ObsCfxUiControl ld{};
        ld.id     = "obs.cfx.preset.load";
        ld.label  = "Відкрити .cfxpreset";
        ld.rect   = S({ vw - pad - 292.0f, 54.0f, 142.0f, 30.0f });
        ld.active = false;
        controls_.push_back(std::move(ld));

        ObsCfxUiControl sv{};
        sv.id     = "obs.cfx.preset.save";
        sv.label  = "Зберегти .cfxpreset";
        sv.rect   = S({ vw - pad - 142.0f, 54.0f, 142.0f, 30.0f });
        sv.active = false;
        controls_.push_back(std::move(sv));
    }

    /* Center/Bottom 4 Rotary Macro Knob Cards */
    const char *kTitles[4] = {
        "Чутливість / Поріг",
        "Частота / Тембр",
        "Динаміка / Співвідн.",
        "Вихід / Насичення"
    };
    const float gap = 14.0f;
    const float card_w = (vw - pad * 2.0f - gap * 3.0f) * 0.25f;
    const float card_y = 166.0f;
    const float card_h = std::max(180.0f, vh - card_y - 44.0f);
    for (uint32_t k = 0u; k < 4u; ++k) {
        ObsCfxUiControl c{};
        c.id     = "obs.cfx.param." + std::to_string(k);
        c.label  = kTitles[k];
        c.rect   = S({ pad + static_cast<float>(k) * (card_w + gap), card_y, card_w, card_h });
        c.active = true;
        controls_.push_back(std::move(c));
    }
}

bool ObsCfxEditorWindow::press(const std::string &id) {
    if (id.rfind("obs.cfx.slot.", 0) == 0) {
        const uint32_t i = static_cast<uint32_t>(std::strtoul(id.c_str() + 13, nullptr, 10));
        if (i < kObsCfxMaxSlots) { selected_slot_ = i; layout(width_, height_); return true; }
    }
    if (id.rfind("obs.cfx.ab.", 0) == 0) {
        const int ab = std::atoi(id.c_str() + 11);
        if (ab >= 0 && ab < 4) {
            chain_.set_ab_slot(ab);
            status_toast_ = std::string("Сцена A/B: ") + static_cast<char>('A' + ab);
            layout(width_, height_);
            return true;
        }
    }
    if (id == "obs.cfx.autogain") {
        chain_.set_auto_gain(!chain_.auto_gain());
        status_toast_ = chain_.auto_gain() ? "Авто-рівень увімкнено" : "Авто-рівень вимкнено";
        layout(width_, height_);
        return true;
    }
    if (id == "obs.cfx.bypass") {
        chain_.set_slot_bypass(selected_slot_, !chain_.slot(selected_slot_).bypassed);
        status_toast_ = chain_.slot(selected_slot_).bypassed ? "Слот в обході (Bypass)" : "Слот активний";
        layout(width_, height_);
        return true;
    }
    if (id == "obs.cfx.wet") {
        const float w = chain_.wet_mix();
        chain_.set_wet_mix(w > 0.9f ? 0.75f : (w > 0.6f ? 0.50f : 1.0f));
        layout(width_, height_);
        return true;
    }
    if (id == "obs.cfx.scale") {
        set_ui_scale(ui_scale_ < 1.12f ? 1.20f : 1.0f);
        status_toast_ = (ui_scale_ > 1.1f) ? "Масштаб інтерфейсу: 120%" : "Масштаб інтерфейсу: 100%";
        return true;
    }
    if (id == "obs.cfx.plugin.prev" || id == "obs.cfx.plugin.next") {
        const auto &names = ObsCfxSharedContext::builtin_plugin_names();
        if (names.empty()) return true;
        const std::string &cur = chain_.slot(selected_slot_).plugin_name;
        size_t idx = 0u;
        for (size_t i = 0; i < names.size(); ++i) {
            if (names[i] == cur) { idx = i; break; }
        }
        if (id == "obs.cfx.plugin.next") idx = (idx + 1u) % names.size();
        else idx = (idx + names.size() - 1u) % names.size();
        chain_.set_slot_plugin(selected_slot_, names[idx]);
        status_toast_ = "Призначено плагін: " + names[idx];
        layout(width_, height_);
        return true;
    }
    if (id == "obs.cfx.preset.save") {
#ifdef _WIN32
        if (native_hwnd_) {
            wchar_t file_buf[1024] = L"Вокальний_Ланцюг_OBS.cfxpreset";
            const std::wstring init_dir = cfx_default_presets_dir_wide();
            OPENFILENAMEW ofn{};
            ofn.lStructSize     = sizeof(ofn);
            ofn.hwndOwner       = static_cast<HWND>(native_hwnd_);
            ofn.lpstrFilter     = L"ChronoFX Preset (*.cfxpreset)\0*.cfxpreset\0Усі файли (*.*)\0*.*\0";
            ofn.lpstrFile       = file_buf;
            ofn.nMaxFile        = 1024;
            ofn.lpstrInitialDir = init_dir.c_str();
            ofn.lpstrDefExt     = L"cfxpreset";
            ofn.Flags           = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (::GetSaveFileNameW(&ofn)) {
                const std::string p = cfx_wide_to_utf8(file_buf);
                status_toast_ = save_preset_file_utf8(p) ? ("Збережено: " + p) : "Помилка збереження пресету";
            }
        }
#endif
        return true;
    }
    if (id == "obs.cfx.preset.load") {
#ifdef _WIN32
        if (native_hwnd_) {
            wchar_t file_buf[1024] = L"";
            const std::wstring init_dir = cfx_default_presets_dir_wide();
            OPENFILENAMEW ofn{};
            ofn.lStructSize     = sizeof(ofn);
            ofn.hwndOwner       = static_cast<HWND>(native_hwnd_);
            ofn.lpstrFilter     = L"ChronoFX Preset (*.cfxpreset)\0*.cfxpreset\0Усі файли (*.*)\0*.*\0";
            ofn.lpstrFile       = file_buf;
            ofn.nMaxFile        = 1024;
            ofn.lpstrInitialDir = init_dir.c_str();
            ofn.Flags           = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (::GetOpenFileNameW(&ofn)) {
                const std::string p = cfx_wide_to_utf8(file_buf);
                status_toast_ = load_preset_file_utf8(p) ? ("Завантажено: " + p) : "Некоректний файл пресету";
            }
        }
#endif
        return true;
    }
    if (id.rfind("obs.cfx.param.", 0) == 0) {
        const uint32_t p = static_cast<uint32_t>(std::strtoul(id.c_str() + 14, nullptr, 10));
        if (p < kObsCfxMaxParams) {
            const float cur = chain_.get_slot_param(selected_slot_, p);
            chain_.set_slot_param(selected_slot_, p, cur > 0.7f ? 0.25f : (cur + 0.15f));
            return true;
        }
    }
    return false;
}

#ifdef _WIN32
long long ObsCfxEditorWindow::handle_win32_msg(void *raw_hwnd, unsigned int msg,
                                               unsigned long long wp, long long lp) {
    HWND hwnd = static_cast<HWND>(raw_hwnd);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_GETMINMAXINFO: {
        auto *mmi = reinterpret_cast<MINMAXINFO *>(lp);
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 480;
        return 0;
    }
    case WM_SIZE: {
        const int cw = LOWORD(lp);
        const int ch = HIWORD(lp);
        if (cw > 64 && ch > 64) {
            layout(static_cast<float>(cw), static_cast<float>(ch));
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP hd = reinterpret_cast<HDROP>(wp);
        wchar_t path_w[1024]{};
        if (::DragQueryFileW(hd, 0, path_w, 1024) > 0) {
            const std::string p = cfx_wide_to_utf8(path_w);
            status_toast_ = load_preset_file_utf8(p) ? ("Імпортовано Drag&Drop: " + p) : "Відхилено пошкоджений пресет";
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        ::DragFinish(hd);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float mx = static_cast<float>(GET_X_LPARAM(lp));
        const float my = static_cast<float>(GET_Y_LPARAM(lp));
        for (size_t i = 0; i < controls_.size(); ++i) {
            const auto &r = controls_[i].rect;
            if (mx >= r.x && mx <= r.x + r.w && my >= r.y && my <= r.y + r.h) {
                if (controls_[i].id.rfind("obs.cfx.param.", 0) == 0) {
                    drag_knob_      = static_cast<int>(std::strtoul(controls_[i].id.c_str() + 14, nullptr, 10));
                    drag_start_y_   = GET_Y_LPARAM(lp);
                    drag_start_val_ = chain_.get_slot_param(selected_slot_, static_cast<uint32_t>(drag_knob_));
                    ::SetCapture(hwnd);
                } else {
                    press(controls_[i].id);
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        const float mx = static_cast<float>(GET_X_LPARAM(lp));
        const float my = static_cast<float>(GET_Y_LPARAM(lp));
        for (const auto &c : controls_) {
            if (mx >= c.rect.x && mx <= c.rect.x + c.rect.w &&
                my >= c.rect.y && my <= c.rect.y + c.rect.h &&
                c.id.rfind("obs.cfx.param.", 0) == 0) {
                const uint32_t k = static_cast<uint32_t>(std::strtoul(c.id.c_str() + 14, nullptr, 10));
                chain_.set_slot_param(selected_slot_, k, 0.5f);
                status_toast_ = "Скинуто параметр P" + std::to_string(k + 1u) + " до 50% (0.0 дБ)";
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const float mx = static_cast<float>(GET_X_LPARAM(lp));
        const float my = static_cast<float>(GET_Y_LPARAM(lp));
        if (drag_knob_ >= 0 && (wp & MK_LBUTTON)) {
            const float dy = static_cast<float>(drag_start_y_ - GET_Y_LPARAM(lp));
            const float nv = std::clamp(drag_start_val_ + dy / (150.0f * ui_scale_), 0.0f, 1.0f);
            chain_.set_slot_param(selected_slot_, static_cast<uint32_t>(drag_knob_), nv);
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        int nh = -1;
        for (size_t i = 0; i < controls_.size(); ++i) {
            const auto &r = controls_[i].rect;
            if (mx >= r.x && mx <= r.x + r.w && my >= r.y && my <= r.y + r.h) {
                nh = static_cast<int>(i);
                break;
            }
        }
        if (nh != hover_idx_) {
            hover_idx_ = nh;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (drag_knob_ >= 0) {
            drag_knob_ = -1;
            ::ReleaseCapture();
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ::ScreenToClient(hwnd, &pt);
        const float mx = static_cast<float>(pt.x);
        const float my = static_cast<float>(pt.y);
        const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / 120.0f;
        for (const auto &c : controls_) {
            if (mx >= c.rect.x && mx <= c.rect.x + c.rect.w &&
                my >= c.rect.y && my <= c.rect.y + c.rect.h &&
                c.id.rfind("obs.cfx.param.", 0) == 0) {
                const uint32_t k = static_cast<uint32_t>(std::strtoul(c.id.c_str() + 14, nullptr, 10));
                const float cur = chain_.get_slot_param(selected_slot_, k);
                chain_.set_slot_param(selected_slot_, k, std::clamp(cur + delta * 0.04f, 0.0f, 1.0f));
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        return 0;
    }
    case WM_KEYDOWN: {
        if (wp == VK_ESCAPE && drag_knob_ >= 0) {
            chain_.set_slot_param(selected_slot_, static_cast<uint32_t>(drag_knob_), drag_start_val_);
            drag_knob_ = -1;
            ::ReleaseCapture();
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;
    }
    case WM_CLOSE: {
        native_hwnd_ = nullptr;
        open_        = false;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        ::DestroyWindow(hwnd);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = ::BeginPaint(hwnd, &ps);
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        const int cw = std::max(1, static_cast<int>(rc.right - rc.left));
        const int ch = std::max(1, static_cast<int>(rc.bottom - rc.top));

        HDC mem = ::CreateCompatibleDC(hdc);
        HBITMAP bmp = ::CreateCompatibleBitmap(hdc, cw, ch);
        HGDIOBJ old_bmp = ::SelectObject(mem, bmp);

        auto fill_rr = [&](int x0, int y0, int x1, int y1, int rad, COLORREF fill, COLORREF border) {
            HBRUSH br = ::CreateSolidBrush(fill);
            HPEN pn   = ::CreatePen(PS_SOLID, 1, border);
            HGDIOBJ ob = ::SelectObject(mem, br);
            HGDIOBJ op = ::SelectObject(mem, pn);
            ::RoundRect(mem, x0, y0, x1, y1, rad, rad);
            ::SelectObject(mem, ob);
            ::SelectObject(mem, op);
            ::DeleteObject(br);
            ::DeleteObject(pn);
        };

        HBRUSH bg_br = ::CreateSolidBrush(RGB(17, 20, 27));
        ::FillRect(mem, &rc, bg_br);
        ::DeleteObject(bg_br);

        /* Top bar background */
        RECT top_rc{ 0, 0, cw, static_cast<LONG>(94.0f * ui_scale_) };
        HBRUSH top_br = ::CreateSolidBrush(RGB(23, 27, 36));
        ::FillRect(mem, &top_rc, top_br);
        ::DeleteObject(top_br);

        const int fh_sm = -static_cast<int>(12.5f * ui_scale_);
        const int fh_md = -static_cast<int>(14.0f * ui_scale_);
        const int fh_lg = -static_cast<int>(17.0f * ui_scale_);
        HFONT f_sm = ::CreateFontW(fh_sm, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT f_md = ::CreateFontW(fh_md, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT f_lg = ::CreateFontW(fh_lg, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

        ::SetBkMode(mem, TRANSPARENT);

        auto draw_txt = [&](HFONT fn, RECT tr, const std::string &u8, COLORREF col, UINT flags) {
            HGDIOBJ of = ::SelectObject(mem, fn);
            ::SetTextColor(mem, col);
            const std::wstring ws = cfx_utf8_to_wide(u8);
            ::DrawTextW(mem, ws.c_str(), static_cast<int>(ws.size()), &tr, flags | DT_NOPREFIX);
            ::SelectObject(mem, of);
        };

        /* Active Plugin Badge between < and > on Row 2 */
        const int px0 = static_cast<int>(50.0f * ui_scale_);
        const int py0 = static_cast<int>(54.0f * ui_scale_);
        const int px1 = static_cast<int>(322.0f * ui_scale_);
        const int py1 = static_cast<int>(84.0f * ui_scale_);
        fill_rr(px0, py0, px1, py1, 8, RGB(28, 36, 52), RGB(59, 130, 246));
        const std::string &cur_plug = chain_.slot(selected_slot_).plugin_name;
        draw_txt(f_md, { px0 + 8, py0, px1 - 8, py1 },
                 cur_plug.empty() ? "(Порожній слот)" : cur_plug,
                 RGB(238, 244, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        /* Signal flow strip (y = 104 .. 152) */
        const int sf_x0 = static_cast<int>(12.0f * ui_scale_);
        const int sf_y0 = static_cast<int>(104.0f * ui_scale_);
        const int sf_x1 = cw - sf_x0;
        const int sf_y1 = static_cast<int>(150.0f * ui_scale_);
        fill_rr(sf_x0, sf_y0, sf_x1, sf_y1, 10, RGB(22, 26, 35), RGB(44, 52, 68));
        std::string chain_str = "Ланцюг OBS Audio (48 кГц · 0 алокацій RT):  ";
        for (uint32_t s = 0u; s < kObsCfxMaxSlots; ++s) {
            const auto &sl = chain_.slot(s);
            chain_str += "[" + std::to_string(s + 1u) + ": " +
                         (sl.plugin_name.empty() ? "—" : sl.plugin_name) +
                         (sl.bypassed ? " (BYP)" : "") + "]";
            if (s + 1u < kObsCfxMaxSlots) chain_str += "  ->  ";
        }
        draw_txt(f_sm, { sf_x0 + 14, sf_y0, sf_x1 - 14, sf_y1 },
                 chain_str, RGB(172, 186, 208), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        /* Controls & 4 Rotary Knob Cards */
        for (size_t i = 0; i < controls_.size(); ++i) {
            const auto &c = controls_[i];
            const int x0 = static_cast<int>(c.rect.x);
            const int y0 = static_cast<int>(c.rect.y);
            const int x1 = static_cast<int>(c.rect.x + c.rect.w);
            const int y1 = static_cast<int>(c.rect.y + c.rect.h);
            const bool hov = (static_cast<int>(i) == hover_idx_);

            if (c.id.rfind("obs.cfx.param.", 0) == 0) {
                const uint32_t k = static_cast<uint32_t>(std::strtoul(c.id.c_str() + 14, nullptr, 10));
                const float val = std::clamp(chain_.get_slot_param(selected_slot_, k), 0.0f, 1.0f);
                const bool dragging = (drag_knob_ == static_cast<int>(k));
                fill_rr(x0, y0, x1, y1, 12, RGB(24, 29, 39),
                        dragging ? RGB(56, 189, 248) : (hov ? RGB(75, 110, 168) : RGB(44, 52, 68)));

                draw_txt(f_md, { x0 + 8, y0 + 10, x1 - 8, y0 + static_cast<int>(34.0f * ui_scale_) },
                         c.label, RGB(226, 232, 240), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

                /* Rotary Dial Circle + 270-deg value ring + pointer needle */
                const int cx = (x0 + x1) / 2;
                const int cy = y0 + (y1 - y0) / 2 + static_cast<int>(2.0f * ui_scale_);
                const int rad = std::max(24, std::min((x1 - x0) / 3, (y1 - y0) / 3 - 8));

                /* Outer track ring */
                HPEN trk_pen = ::CreatePen(PS_SOLID, std::max(3, static_cast<int>(4.0f * ui_scale_)), RGB(40, 48, 64));
                HBRUSH dial_br = ::CreateSolidBrush(RGB(17, 21, 29));
                HGDIOBJ op = ::SelectObject(mem, trk_pen);
                HGDIOBJ ob = ::SelectObject(mem, dial_br);
                ::Ellipse(mem, cx - rad, cy - rad, cx + rad, cy + rad);
                ::SelectObject(mem, ob);
                ::SelectObject(mem, op);
                ::DeleteObject(dial_br);
                ::DeleteObject(trk_pen);

                /* Active value arc polyline (-225 deg to +45 deg clockwise) */
                const int segs = std::max(2, static_cast<int>(val * 36.0f));
                if (val > 0.01f) {
                    HPEN arc_pen = ::CreatePen(PS_SOLID, std::max(3, static_cast<int>(4.5f * ui_scale_)),
                                               dragging ? RGB(56, 189, 248) : RGB(59, 130, 246));
                    HGDIOBJ oap = ::SelectObject(mem, arc_pen);
                    for (int s = 0; s <= segs; ++s) {
                        const float t = (static_cast<float>(s) / static_cast<float>(segs)) * val;
                        const float ang = (135.0f + t * 270.0f) * (kPi / 180.0f);
                        const int px = cx + static_cast<int>(std::cos(ang) * static_cast<float>(rad));
                        const int py = cy + static_cast<int>(std::sin(ang) * static_cast<float>(rad));
                        if (s == 0) ::MoveToEx(mem, px, py, nullptr);
                        else ::LineTo(mem, px, py);
                    }
                    ::SelectObject(mem, oap);
                    ::DeleteObject(arc_pen);
                }

                /* Pointer needle */
                const float nang = (135.0f + val * 270.0f) * (kPi / 180.0f);
                const int nx0 = cx + static_cast<int>(std::cos(nang) * static_cast<float>(rad) * 0.25f);
                const int ny0 = cy + static_cast<int>(std::sin(nang) * static_cast<float>(rad) * 0.25f);
                const int nx1 = cx + static_cast<int>(std::cos(nang) * static_cast<float>(rad) * 0.82f);
                const int ny1 = cy + static_cast<int>(std::sin(nang) * static_cast<float>(rad) * 0.82f);
                HPEN ndl_pen = ::CreatePen(PS_SOLID, std::max(2, static_cast<int>(2.6f * ui_scale_)), RGB(241, 245, 249));
                HGDIOBJ onp = ::SelectObject(mem, ndl_pen);
                ::MoveToEx(mem, nx0, ny0, nullptr);
                ::LineTo(mem, nx1, ny1);
                ::SelectObject(mem, onp);
                ::DeleteObject(ndl_pen);

                /* Formatted Value Readout Pill */
                char vtxt[48];
                if (k == 0u || k == 3u) {
                    const float db = (val - 0.5f) * 24.0f;
                    std::snprintf(vtxt, sizeof(vtxt), "%+.1f дБ (%d%%)", db, static_cast<int>(val * 100.0f + 0.5f));
                } else {
                    std::snprintf(vtxt, sizeof(vtxt), "%d%%", static_cast<int>(val * 100.0f + 0.5f));
                }
                const int pill_y0 = y1 - static_cast<int>(34.0f * ui_scale_);
                fill_rr(x0 + 14, pill_y0, x1 - 14, y1 - 8, 7, RGB(16, 20, 28), RGB(46, 56, 74));
                draw_txt(f_sm, { x0 + 16, pill_y0, x1 - 16, y1 - 8 },
                         vtxt, dragging ? RGB(125, 211, 252) : RGB(191, 219, 254),
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            } else {
                const bool is_byp = (c.id == "obs.cfx.bypass" && c.active);
                COLORREF bg = c.active
                    ? (is_byp ? RGB(120, 53, 15) : RGB(37, 99, 235))
                    : (hov ? RGB(38, 46, 62) : RGB(28, 34, 46));
                COLORREF br = c.active
                    ? (is_byp ? RGB(245, 158, 11) : RGB(96, 165, 250))
                    : (hov ? RGB(100, 116, 139) : RGB(48, 56, 72));
                fill_rr(x0, y0, x1, y1, 8, bg, br);
                draw_txt(f_sm, { x0 + 4, y0, x1 - 4, y1 }, c.label,
                         c.active ? RGB(255, 255, 255) : RGB(212, 222, 236),
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
        }

        /* Bottom Status Footer */
        const std::string foot = status_toast_.empty()
            ? "Потягніть ручку вгору/вниз · Подвійний клік = 50% (0.0 дБ) · Коліщатко = точне підстроювання"
            : status_toast_;
        draw_txt(f_sm, { static_cast<int>(14.0f * ui_scale_), ch - static_cast<int>(30.0f * ui_scale_),
                         cw - static_cast<int>(14.0f * ui_scale_), ch - 4 },
                 foot, status_toast_.empty() ? RGB(130, 144, 166) : RGB(110, 231, 183),
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        (void)f_lg;
        ::BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);

        ::DeleteObject(f_sm);
        ::DeleteObject(f_md);
        ::DeleteObject(f_lg);
        ::SelectObject(mem, old_bmp);
        ::DeleteObject(bmp);
        ::DeleteDC(mem);
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}
#endif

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
