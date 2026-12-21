#pragma once
// Cross-process Studio Auto Camera Match coordinator bridge for obs-lanvid & Control Center.
// Encapsulates `Local\LanVidColorMatchTable` (`UllcSharedColorMatchRegistry` + `StudioAutoMatchSolver`)
// without exposing `<windows.h>` or colliding with Qt `slots` macros in UI translation units.

#include <cstdint>
#include <string>
#include <vector>

namespace obs_lanvid {

struct AutoColorStreamTrim {
    float roi_rect[4]     = {0.0f, 0.0f, 1.0f, 1.0f};
    float strength        = 1.0f;
    float ev_trim         = 0.0f;
    float temp_trim       = 0.0f;
    float tint_trim       = 0.0f;
    float contrast_trim   = 0.0f;
    float saturation_trim = 0.0f;
    bool  virtual_only    = false;
    bool  preview_split   = false;
    bool  bypass          = false;
};

struct AutoColorStreamSnapshot {
    uint16_t    stream_id        = 0u;
    std::string name;
    std::string ip;
    uint16_t    lvsp_port        = 5029u;
    bool        is_on_air_pgm    = false;
    bool        is_master        = false;
    bool        grade_active     = false;
    bool        hdmi_raw_only    = false;
    uint8_t     phys_caps_mask   = 0u;
    uint8_t     phys_limit_flags = 0u;
    int16_t     applied_ev_x100  = 0;
    uint16_t    applied_wb_k     = 5500u;
    float       raw_delta_e_ok   = 0.0f;
    float       delta_e_ok       = 0.0f;
    AutoColorStreamTrim trim{};
};

struct AutoColorGlobalSnapshot {
    int      mode              = 0;     // 0=Off, 1=OneShotLock, 2=ContinuousLive, 3=NeutralAuto
    uint16_t master_stream_id  = 0u;
    bool     allow_physical    = true;
    uint8_t  one_shot_stage    = 0u;    // 0=Idle, 1=SettlingPhysical, 2=Locked
    bool     reference_hold    = false;
    bool     self_is_leader    = false;
    uint32_t leader_pid        = 0u;
};

class StudioColorMatchBridge {
public:
    StudioColorMatchBridge();
    ~StudioColorMatchBridge();

    StudioColorMatchBridge(const StudioColorMatchBridge&) = delete;
    StudioColorMatchBridge& operator=(const StudioColorMatchBridge&) = delete;

    void init_from_saved(int mode, uint16_t master_sid, bool allow_physical);
    void shutdown_and_release_leader();

    // Called at ~10 Hz from background service thread (`SdkLanVidBackend::poll_thread_` or UI timer in preview mode)
    void tick_service();

    // Stream endpoint, Tally PGM guard, and physical feedback hooks (called by `lanvid_source.cpp`)
    void register_stream(uint16_t stream_id, const std::string& ip, uint16_t lvsp_port,
                         const std::string& name, bool is_on_air_pgm, bool is_classic_lvsp_no_hw = false);
    void update_stream_pgm(uint16_t stream_id, bool is_on_air_pgm);
    void publish_lvsp_phys_state(uint16_t stream_id, uint8_t caps_mask, uint8_t lim_flags,
                                 uint8_t role, uint8_t anti50, int16_t ev_x100,
                                 uint16_t wb_kelvin, int16_t wb_tint,
                                 int16_t min_ev_x100, int16_t max_ev_x100, uint32_t ctrl_seq);

    // Pre-Grade 10 Hz stats extraction + 60 fps CPU perceptual grading for non-ULLC LVSP streams
    void grade_cpu_frame_in_place(uint16_t stream_id, bool is_on_air_pgm,
                                  uint8_t* pixels, uint32_t width, uint32_t height,
                                  uint32_t stride_bytes, bool is_rgba, uint64_t frame_seq);

    // UI Control & Inspection API (`CameraControlPage` & `LiveDockWidget`)
    void set_mode(int mode);
    void set_master_stream_id(uint16_t stream_id);
    void set_allow_physical(bool allow);
    void trigger_one_shot();
    void trigger_reset_all();
    void write_stream_trim(uint16_t stream_id, const AutoColorStreamTrim& trim);
    void reset_stream(uint16_t stream_id);

    AutoColorGlobalSnapshot global_snapshot() const;
    std::vector<AutoColorStreamSnapshot> list_streams() const;
    bool find_stream_by_ip_or_id(const std::string& ip, uint16_t fallback_sid, AutoColorStreamSnapshot& out) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

StudioColorMatchBridge& global_color_match_bridge();

}  // namespace obs_lanvid
