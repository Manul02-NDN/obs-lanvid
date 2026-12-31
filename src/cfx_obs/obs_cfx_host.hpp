/*
 * ChronoFX (.cfx) Native Host for OBS Studio (obs-lanvid v2.5.0-cfx-host)
 * 4-Slot Sequential .cfx Filter Chain, Shared ROM_ARENA, Cross-Source CfxCrossTrackBus
 * (Automix64-DuganPro + ChronoQ-24 Conflict Radar across OBS sources),
 * Arbitrary OBS Chunk Sub-Block Splitter (64-smp fixed), 5 ms NaN/Inf Watchdog Auto-Bypass,
 * JSON Scene Serialization, and Native Visual Editor (no Qt dependency).
 * 100% Sovereign MIT C++20. Strictly Hard-RT safe (rt_alloc == 0, 0 mutexes in filter_audio).
 * Copyright (c) 2026 LanVid / ChronoOS Contributors. Licensed under the MIT License.
 */
#ifndef OBS_CFX_HOST_HPP
#define OBS_CFX_HOST_HPP

#include "cfx_obs/cfx_abi.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace obs_lanvid::cfx {

constexpr uint32_t kObsCfxMaxSlots    = 4u;
constexpr uint32_t kObsCfxSubBlock    = 64u;
constexpr uint32_t kObsCfxRingCap     = 4096u;
constexpr uint32_t kObsCfxMaxParams   = 32u;

/* Process-wide shared ROM_ARENA + zero-copy CfxCrossTrackBus across ALL OBS audio sources */
class ObsCfxSharedContext {
public:
    static ObsCfxSharedContext &instance();

    const uint8_t *shared_rom_ptr() const noexcept { return rom_arena_.data(); }
    uint64_t       shared_rom_bytes() const noexcept { return static_cast<uint64_t>(rom_arena_.size()); }
    CfxCrossTrackBus &cross_track_bus() noexcept { return bus_; }
    const CfxCrossTrackBus &cross_track_bus() const noexcept { return bus_; }

    /* Reset cross-track power accumulators (for tests / scene switches) */
    void reset_cross_track_bus() noexcept;

    /* Discover signed .cfx capsules in PlugIns_CFX next to LanVid Suite / BroadcastDAW or custom path */
    std::vector<std::string> discover_capsules(const std::string &custom_dir = "") const;

    /* Built-in canonical plugin names supported in OBS Filter Chain */
    static const std::vector<std::string> &builtin_plugin_names();

private:
    ObsCfxSharedContext();
    std::vector<uint8_t> rom_arena_;
    CfxCrossTrackBus     bus_{};
};

struct ObsCfxSlotConfig {
    std::string plugin_name;
    bool        enabled  = false;
    bool        bypassed = false;
    float       wet_mix  = 1.0f;
    std::array<float, kObsCfxMaxParams> params{};
};

/*
 * 4-Slot Hard-RT ChronoFX Filter Chain for a single OBS Audio Source:
 *   - Preallocated state/scratch + 64-sample fixed sub-block ring for uneven OBS chunks (441/480/960/1024)
 *   - 0 heap allocations & 0 mutexes inside process_obs_audio_rt()
 *   - 5 ms NaN/Inf Watchdog Auto-Bypass
 *   - Cross-source Dugan Automix64 + Spectral Conflict Radar via ObsCfxSharedContext::cross_track_bus()
 */
class ObsCfxFilterChain {
public:
    explicit ObsCfxFilterChain(uint32_t track_index = 0u, uint32_t sample_rate = 48000u);
    ~ObsCfxFilterChain() = default;

    void set_track_index(uint32_t track_idx) noexcept { track_index_ = track_idx % CFX_MAX_BUS_TRACKS; }
    uint32_t track_index() const noexcept { return track_index_; }
    void set_sample_rate(uint32_t sr) noexcept;
    void set_automix_group(uint32_t g0_3) noexcept { automix_group_ = g0_3 & 3u; }
    void set_wet_mix(float w01) noexcept { master_wet_ = (w01 < 0.0f ? 0.0f : (w01 > 1.0f ? 1.0f : w01)); }
    float wet_mix() const noexcept { return master_wet_; }
    void set_auto_gain(bool on) noexcept { auto_gain_ = on; }
    bool auto_gain() const noexcept { return auto_gain_; }
    void set_ab_slot(int slot0_3) noexcept { ab_slot_ = (slot0_3 >= 0 && slot0_3 < 4) ? slot0_3 : 0; }
    int  ab_slot() const noexcept { return ab_slot_; }
    void set_plugins_dir(const std::string &dir) { plugins_dir_ = dir; }
    const std::string &plugins_dir() const noexcept { return plugins_dir_; }

    /* Non-RT slot configuration */
    bool set_slot_plugin(uint32_t slot0_3, const std::string &plugin_name);
    void set_slot_bypass(uint32_t slot0_3, bool bypass) noexcept;
    void set_slot_param(uint32_t slot0_3, uint32_t param_idx, float value) noexcept;
    float get_slot_param(uint32_t slot0_3, uint32_t param_idx) const noexcept;
    const ObsCfxSlotConfig &slot(uint32_t slot0_3) const noexcept { return slots_[slot0_3 < kObsCfxMaxSlots ? slot0_3 : 0u]; }

    /* Fault injection hook for Watchdog Auto-Bypass certification */
    void inject_slot_nan_fault(uint32_t slot0_3, bool en) noexcept;
    bool watchdog_bypass_latched() const noexcept { return watchdog_latched_.load(std::memory_order_acquire); }
    void clear_watchdog_latch() noexcept { watchdog_latched_.store(false, std::memory_order_release); }

    /* Shared ROM pointer verification */
    const uint8_t *shared_rom_ptr() const noexcept { return ObsCfxSharedContext::instance().shared_rom_ptr(); }

    /* Last computed Dugan gain in dB (for Automix64 telemetry & tests) */
    float last_dugan_gain_db() const noexcept { return last_dugan_db_.load(std::memory_order_relaxed); }
    uint64_t subblocks_processed() const noexcept { return subblocks_done_.load(std::memory_order_relaxed); }

    /*
     * Hard-RT OBS filter_audio entry point (planar float stereo/mono, arbitrary frame count 1..2048):
     * STRICTLY rt_alloc == 0, 0 mutexes, 0 NaN/Inf outputs!
     */
    void process_obs_audio_rt(float *const *planes, uint32_t num_channels, uint32_t frames) noexcept;

    /* Full JSON scene state serialization for OBS obs_data_t */
    std::string serialize_state_json() const;
    bool        deserialize_state_json(const std::string &json);

private:
    enum class KernelKind : uint8_t {
        None = 0,
        VoicePureRX,
        ChronoQ24,
        SplitEsser,
        CompStressVCA,
        Automix64Dugan,
        TruePeakIRC5,
        GenericClean
    };

    struct alignas(64) SlotRtState {
        KernelKind kind = KernelKind::None;
        float lp_z[2]{};
        float env_z[2]{};
        float gr_db = 0.0f;
        bool  inject_nan = false;
    };

    void process_subblock_64_rt(float *l, float *r) noexcept;
    static KernelKind classify_kernel(const std::string &name) noexcept;

    uint32_t track_index_   = 0u;
    uint32_t sample_rate_   = 48000u;
    uint32_t automix_group_ = 0u;
    float    master_wet_    = 1.0f;
    bool     auto_gain_     = false;
    int      ab_slot_       = 0;
    std::string plugins_dir_;

    std::array<ObsCfxSlotConfig, kObsCfxMaxSlots> slots_{};
    std::array<SlotRtState, kObsCfxMaxSlots>      rt_states_{};

    /* Preallocated 64B-aligned arenas & 64-sample fixed sub-block FIFO ring (rt_alloc == 0) */
    alignas(64) std::array<float, kObsCfxRingCap> in_ring_l_{};
    alignas(64) std::array<float, kObsCfxRingCap> in_ring_r_{};
    alignas(64) std::array<float, kObsCfxRingCap> out_ring_l_{};
    alignas(64) std::array<float, kObsCfxRingCap> out_ring_r_{};
    uint32_t in_r_  = 0u, in_w_  = 0u, in_cnt_  = 0u;
    uint32_t out_r_ = 0u, out_w_ = 0u, out_cnt_ = 0u;

    alignas(64) std::array<float, kObsCfxSubBlock> blk_l_{};
    alignas(64) std::array<float, kObsCfxSubBlock> blk_r_{};
    alignas(64) std::array<float, kObsCfxSubBlock> dry_l_{};
    alignas(64) std::array<float, kObsCfxSubBlock> dry_r_{};

    float bypass_env_ = 1.0f;
    float ramp_step_  = 1.0f / 240.0f;
    std::atomic<bool>     watchdog_latched_{false};
    std::atomic<float>    last_dugan_db_{0.0f};
    std::atomic<uint64_t> subblocks_done_{0u};
};

/*
 * Native ChronoFX Visual Editor Window for OBS (zero Qt coupling, Win32 Direct2D / headless-safe):
 * Provides interactive 4-slot selector, parameter controls, A/B/C/D, Wet/Dry, Auto-Gain,
 * and strict zero-overlap / zero-dead-control layout verification.
 */
struct ObsCfxUiRect { float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f; };
struct ObsCfxUiControl {
    std::string  id;
    std::string  label;
    ObsCfxUiRect rect;
    bool         active = false;
};

class ObsCfxEditorWindow {
public:
    explicit ObsCfxEditorWindow(ObsCfxFilterChain &chain);
    ~ObsCfxEditorWindow();

    bool open(bool native_os_window = true);
    void close();
    bool is_open() const noexcept { return open_; }

    void layout(float w, float h);
    bool press(const std::string &id);
    int  verify_zero_overlaps() const;
    int  audit_dead_controls();

    const std::vector<ObsCfxUiControl> &controls() const noexcept { return controls_; }
    uint32_t selected_slot() const noexcept { return selected_slot_; }
    float    ui_scale() const noexcept { return ui_scale_; }
    void     set_ui_scale(float s) noexcept;
    bool     save_preset_file_utf8(const std::string &utf8_path) const;
    bool     load_preset_file_utf8(const std::string &utf8_path);
#ifdef _WIN32
    void    *native_hwnd() const noexcept { return native_hwnd_; }
    long long handle_win32_msg(void *hwnd, unsigned int msg, unsigned long long wp, long long lp);
#endif

private:
    ObsCfxFilterChain &chain_;
    bool     open_ = false;
    uint32_t selected_slot_ = 0u;
    float    width_    = 880.0f;
    float    height_   = 540.0f;
    float    ui_scale_ = 1.0f;
    std::string status_toast_;
    std::vector<ObsCfxUiControl> controls_;
#ifdef _WIN32
    int      hover_idx_ = -1;
    int      drag_knob_ = -1;
    int      drag_start_y_ = 0;
    float    drag_start_val_ = 0.5f;
    void    *native_hwnd_ = nullptr;
#endif
};

} /* namespace obs_lanvid::cfx */

#endif /* OBS_CFX_HOST_HPP */
