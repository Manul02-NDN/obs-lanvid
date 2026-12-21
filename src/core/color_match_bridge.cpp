#include "core/color_match_bridge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(OBS_LANVID_HAS_SDK)
#include <lanvid/lanvid_sdk.h>
#endif

#if defined(OBS_LANVID_HAS_COLOR_MATCH)
#ifdef slots
#undef slots
#endif
#include <ullc/color_match_solver.hpp>
#endif

namespace obs_lanvid {

namespace {

uint64_t bridge_now_ns() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER qpc{}, freq{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&qpc);
    return (freq.QuadPart > 0)
               ? uint64_t((double(qpc.QuadPart) * 1e9) / double(freq.QuadPart))
               : 0ull;
#else
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

}  // namespace

struct StudioColorMatchBridge::Impl {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    mutable ullc::UllcSharedColorMatchRegistry reg;
    ullc::StudioAutoMatchSolver solver;
    std::mutex solver_mu;
    std::atomic<bool> self_is_leader{false};
    std::map<uint16_t, uint64_t> cpu_frame_ctr;
    std::map<uint16_t, uint64_t> last_direct_probe_ns;
    std::mutex ctr_mu;
#endif
};

StudioColorMatchBridge::StudioColorMatchBridge() : impl_(new Impl()) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    (void)impl_->reg.open();
#endif
}

StudioColorMatchBridge::~StudioColorMatchBridge() {
    shutdown_and_release_leader();
    delete impl_;
    impl_ = nullptr;
}

void StudioColorMatchBridge::init_from_saved(int mode, uint16_t master_sid, bool allow_physical) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_->reg.is_open() && !impl_->reg.open()) return;
    // Only seed SHM from saved OBS settings if no active solver leader (e.g. LanVid Monitor) is running
    if (impl_->reg.raw()->solver_leader_pid.load(std::memory_order_acquire) == 0u) {
        impl_->reg.set_mode(static_cast<ullc::AutoMatchMode>(std::clamp(mode, 0, 3)));
        if (master_sid != 0u) {
            impl_->reg.set_master_stream_id(master_sid);
        }
        impl_->reg.set_allow_physical_ctrl(allow_physical);
    }
#else
    (void)mode;
    (void)master_sid;
    (void)allow_physical;
#endif
}

void StudioColorMatchBridge::shutdown_and_release_leader() {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open()) {
        std::lock_guard<std::mutex> lk(impl_->solver_mu);
        impl_->reg.release_leader();
        impl_->self_is_leader.store(false, std::memory_order_release);
    }
#endif
}

void StudioColorMatchBridge::tick_service() {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open()) return;
    const uint64_t now_ns = bridge_now_ns();

    bool is_leader = false;
    {
        std::lock_guard<std::mutex> lk(impl_->solver_mu);
        // Auto-assign first online camera as Master if mode is OneShot/Live and Master is unset
        const auto m = impl_->reg.mode();
        if ((m == ullc::AutoMatchMode::OneShotLock || m == ullc::AutoMatchMode::ContinuousLive) &&
            impl_->reg.master_stream_id() == 0u) {
            if (const auto* tbl = impl_->reg.raw()) {
                for (const auto& e : tbl->entries) {
                    const uint16_t sid = static_cast<uint16_t>(e.stream_id.load(std::memory_order_acquire));
                    if (sid != 0u) {
                        impl_->reg.set_master_stream_id(sid);
                        break;
                    }
                }
            }
        }

        is_leader = impl_->solver.step_if_leader(impl_->reg, now_ns);
        impl_->self_is_leader.store(is_leader, std::memory_order_release);
    }

#if defined(OBS_LANVID_HAS_SDK)
    if (!is_leader) return;
    auto* tbl = impl_->reg.raw();
    if (!tbl) return;

    for (size_t i = 0; i < ullc::UllcColorMatchTableLayout::kMaxStreams; ++i) {
        const uint16_t sid = static_cast<uint16_t>(tbl->entries[i].stream_id.load(std::memory_order_acquire));
        if (sid == 0u) continue;

        char ep_ip[48]{};
        uint16_t ep_port = 5029u;
        const bool have_ep = impl_->reg.read_stream_endpoint(sid, ep_ip, sizeof(ep_ip), ep_port) && ep_ip[0] != '\0';
        if (!have_ep || ep_port == 0u) continue;

        // 1) Probe physical capabilities once if not yet reported (e.g. Secondary reader or newly discovered stream)
        ullc::UllcStreamPhysFeedback pfb{};
        const bool have_caps = impl_->reg.read_phys_feedback(sid, pfb) && (pfb.phys_caps_mask != 0u);
        if (!have_caps) {
            bool should_probe = false;
            {
                std::lock_guard<std::mutex> clk(impl_->ctr_mu);
                uint64_t& last_ns = impl_->last_direct_probe_ns[sid];
                if (now_ns > last_ns + 2'500'000'000ULL) {
                    last_ns = now_ns;
                    should_probe = true;
                }
            }
            if (should_probe) {
                LV_UllcPhysColorTelemetry qst{};
                if (lv_ullc_pc_client_query_phys_color_direct(ep_ip, ep_port, &qst, 220) == 0) {
                    publish_lvsp_phys_state(sid, qst.phys_caps_mask, qst.limit_flags,
                                            qst.studio_match_role, qst.antibanding_50hz,
                                            qst.applied_ev_x100, qst.applied_wb_kelvin, qst.applied_wb_tint,
                                            qst.min_ev_x100, qst.max_ev_x100, qst.applied_ctrl_seq);
                }
            }
        }

        // 2) Pop and dispatch any newly generated physical ISP / UVC command from the elected leader
        ullc::UllcPendingPhysColorCmd pcmd{};
        if (!impl_->reg.try_pop_pending_phys_cmd(sid, pcmd)) continue;

        LV_UllcCameraColorCtrlCmd wcmd{};
        lv_ullc_camera_color_ctrl_init(&wcmd);
        wcmd.stream_id             = sid;
        wcmd.studio_match_role     = pcmd.studio_match_role;
        wcmd.ae_lock               = pcmd.ae_lock;
        wcmd.wb_mode               = pcmd.wb_mode;
        wcmd.flags                 = pcmd.flags;
        wcmd.ev_x100               = pcmd.ev_x100;
        wcmd.wb_kelvin             = pcmd.wb_kelvin;
        wcmd.wb_tint               = pcmd.wb_tint;
        wcmd.uvc_brightness_permil = pcmd.uvc_brightness_permil;
        wcmd.uvc_contrast_permil   = pcmd.uvc_contrast_permil;
        wcmd.uvc_saturation_permil = pcmd.uvc_saturation_permil;
        wcmd.uvc_gain_permil       = pcmd.uvc_gain_permil;
        wcmd.ctrl_seq              = pcmd.cmd_seq;

        LV_UllcPhysColorTelemetry ack_st{};
        if (lv_ullc_pc_client_send_color_ctrl_direct(ep_ip, ep_port, &wcmd, &ack_st, 240) == 0) {
            publish_lvsp_phys_state(sid, ack_st.phys_caps_mask, ack_st.limit_flags,
                                    ack_st.studio_match_role, ack_st.antibanding_50hz,
                                    ack_st.applied_ev_x100, ack_st.applied_wb_kelvin, ack_st.applied_wb_tint,
                                    ack_st.min_ev_x100, ack_st.max_ev_x100, ack_st.applied_ctrl_seq);
        }
    }
#endif
#endif
}

void StudioColorMatchBridge::register_stream(uint16_t stream_id, const std::string& ip, uint16_t lvsp_port,
                                             const std::string& name, bool is_on_air_pgm,
                                             bool is_classic_lvsp_no_hw) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open() || stream_id == 0u) return;
    impl_->reg.register_stream_endpoint(
        stream_id,
        ip.empty() ? nullptr : ip.c_str(),
        lvsp_port,
        name.empty() ? nullptr : name.c_str());
    impl_->reg.update_stream_on_air_pgm(stream_id, is_on_air_pgm);
    if (is_classic_lvsp_no_hw) {
        ullc::UllcStreamPhysFeedback pfb{};
        if (!impl_->reg.read_phys_feedback(stream_id, pfb) || pfb.phys_caps_mask == 0u) {
            pfb.phys_caps_mask = ullc::kPhysCapReported;
            pfb.updated_ns     = bridge_now_ns();
            impl_->reg.publish_phys_feedback(stream_id, pfb);
        }
    }
#else
    (void)stream_id; (void)ip; (void)lvsp_port; (void)name; (void)is_on_air_pgm; (void)is_classic_lvsp_no_hw;
#endif
}

void StudioColorMatchBridge::update_stream_pgm(uint16_t stream_id, bool is_on_air_pgm) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open() || stream_id == 0u) return;
    impl_->reg.update_stream_on_air_pgm(stream_id, is_on_air_pgm);
#else
    (void)stream_id; (void)is_on_air_pgm;
#endif
}

void StudioColorMatchBridge::publish_lvsp_phys_state(uint16_t stream_id, uint8_t caps_mask, uint8_t lim_flags,
                                                     uint8_t role, uint8_t anti50, int16_t ev_x100,
                                                     uint16_t wb_kelvin, int16_t wb_tint,
                                                     int16_t min_ev_x100, int16_t max_ev_x100,
                                                     uint32_t ctrl_seq) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open() || stream_id == 0u) return;
    ullc::UllcStreamPhysFeedback pfb{};
    pfb.phys_caps_mask    = caps_mask;
    pfb.limit_flags       = lim_flags;
    pfb.studio_match_role = role;
    pfb.antibanding_50hz  = anti50;
    pfb.applied_ev_x100   = ev_x100;
    pfb.applied_wb_kelvin = wb_kelvin;
    pfb.applied_wb_tint   = wb_tint;
    pfb.min_ev_x100       = min_ev_x100;
    pfb.max_ev_x100       = max_ev_x100;
    pfb.applied_ctrl_seq  = ctrl_seq;
    pfb.updated_ns        = bridge_now_ns();
    impl_->reg.publish_phys_feedback(stream_id, pfb);
#else
    (void)stream_id; (void)caps_mask; (void)lim_flags; (void)role; (void)anti50;
    (void)ev_x100; (void)wb_kelvin; (void)wb_tint; (void)min_ev_x100; (void)max_ev_x100; (void)ctrl_seq;
#endif
}

void StudioColorMatchBridge::grade_cpu_frame_in_place(uint16_t stream_id, bool is_on_air_pgm,
                                                      uint8_t* pixels, uint32_t width, uint32_t height,
                                                      uint32_t stride_bytes, bool is_rgba, uint64_t frame_seq) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open() || stream_id == 0u || !pixels || width < 8u || height < 8u) return;
    uint64_t fctr = 0ull;
    {
        std::lock_guard<std::mutex> lk(impl_->ctr_mu);
        fctr = impl_->cpu_frame_ctr[stream_id]++;
    }
    // 1) Pre-Grade statistics at ~10 Hz (strictly BEFORE apply_studio_color_grade_bgra!)
    if ((fctr % 6ull) == 0ull) {
        const auto tr = impl_->reg.read_user_trim(stream_id);
        const auto st = ullc::extract_frame_color_stats_bgra(
            pixels, width, height, stride_bytes, tr.roi_rect, frame_seq, bridge_now_ns(), is_rgba);
        if (st.valid_samples > 0u) {
            impl_->reg.publish_frame_stats(stream_id, st);
        }
    }
    // 2) Post-stats Virtual Studio Grading (hard-blocking Split-Screen on PGM!)
    const auto gp = impl_->reg.read_grade_params(stream_id, is_on_air_pgm);
    if (gp.enabled != 0u && gp.strength > 0.0005f) {
        ullc::apply_studio_color_grade_bgra(pixels, width, height, stride_bytes, gp, is_on_air_pgm, is_rgba);
    }
#else
    (void)stream_id; (void)is_on_air_pgm; (void)pixels; (void)width;
    (void)height; (void)stride_bytes; (void)is_rgba; (void)frame_seq;
#endif
}

void StudioColorMatchBridge::set_mode(int mode) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open()) return;
    impl_->reg.set_mode(static_cast<ullc::AutoMatchMode>(std::clamp(mode, 0, 3)));
#else
    (void)mode;
#endif
}

void StudioColorMatchBridge::set_master_stream_id(uint16_t stream_id) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open()) impl_->reg.set_master_stream_id(stream_id);
#else
    (void)stream_id;
#endif
}

void StudioColorMatchBridge::set_allow_physical(bool allow) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open()) impl_->reg.set_allow_physical_ctrl(allow);
#else
    (void)allow;
#endif
}

void StudioColorMatchBridge::trigger_one_shot() {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open()) impl_->reg.trigger_one_shot();
#endif
}

void StudioColorMatchBridge::trigger_reset_all() {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open()) impl_->reg.trigger_reset_all();
#endif
}

void StudioColorMatchBridge::write_stream_trim(uint16_t stream_id, const AutoColorStreamTrim& trim) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open() || stream_id == 0u) return;
    ullc::UllcStreamUserTrim ut{};
    for (int k = 0; k < 4; ++k) ut.roi_rect[k] = trim.roi_rect[k];
    ut.strength        = trim.strength;
    ut.ev_trim         = trim.ev_trim;
    ut.temp_trim       = trim.temp_trim;
    ut.tint_trim       = trim.tint_trim;
    ut.contrast_trim   = trim.contrast_trim;
    ut.saturation_trim = trim.saturation_trim;
    ut.virtual_only    = trim.virtual_only ? 1u : 0u;
    ut.preview_split   = trim.preview_split ? 1u : 0u;
    ut.bypass          = trim.bypass ? 1u : 0u;
    impl_->reg.write_user_trim(stream_id, ut);
#else
    (void)stream_id; (void)trim;
#endif
}

void StudioColorMatchBridge::reset_stream(uint16_t stream_id) {
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (impl_ && impl_->reg.is_open() && stream_id != 0u) {
        impl_->reg.trigger_reset_camera(stream_id);
    }
#else
    (void)stream_id;
#endif
}

AutoColorGlobalSnapshot StudioColorMatchBridge::global_snapshot() const {
    AutoColorGlobalSnapshot out{};
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open()) return out;
    const auto* tbl      = impl_->reg.raw();
    out.mode             = int(impl_->reg.mode());
    out.master_stream_id = impl_->reg.master_stream_id();
    out.allow_physical   = impl_->reg.allow_physical_ctrl();
    out.self_is_leader   = impl_->self_is_leader.load(std::memory_order_relaxed);
    if (tbl) {
        out.one_shot_stage = tbl->one_shot_stage.load(std::memory_order_relaxed);
        out.reference_hold = (tbl->reference_hold_active.load(std::memory_order_relaxed) != 0u);
        out.leader_pid     = tbl->solver_leader_pid.load(std::memory_order_relaxed);
    }
#endif
    return out;
}

std::vector<AutoColorStreamSnapshot> StudioColorMatchBridge::list_streams() const {
    std::vector<AutoColorStreamSnapshot> out;
#if defined(OBS_LANVID_HAS_COLOR_MATCH)
    if (!impl_ || !impl_->reg.is_open()) return out;
    const auto* tbl = impl_->reg.raw();
    if (!tbl) return out;
    const uint16_t master_sid = impl_->reg.master_stream_id();
    const int cur_mode        = int(impl_->reg.mode());

    for (size_t i = 0; i < ullc::UllcColorMatchTableLayout::kMaxStreams; ++i) {
        const auto& e = tbl->entries[i];
        const uint16_t sid = static_cast<uint16_t>(e.stream_id.load(std::memory_order_acquire));
        if (sid == 0u) continue;

        AutoColorStreamSnapshot s{};
        s.stream_id     = sid;
        s.is_on_air_pgm = (e.is_on_air_pgm.load(std::memory_order_relaxed) != 0u);
        s.lvsp_port     = e.lvsp_port.load(std::memory_order_relaxed);

        char ip_buf[48]{};
        uint16_t port_out = s.lvsp_port;
        (void)impl_->reg.read_stream_endpoint(sid, ip_buf, sizeof(ip_buf), port_out);
        s.ip        = ip_buf;
        s.lvsp_port = port_out;
        if (e.camera_name[0] != '\0') {
            s.name = e.camera_name;
        } else if (!s.ip.empty()) {
            s.name = "Camera " + s.ip;
        } else {
            s.name = "Stream #" + std::to_string(sid);
        }

        s.is_master = (cur_mode != 3 && sid == master_sid && master_sid != 0u);
        const auto gp  = impl_->reg.read_grade_params(sid, s.is_on_air_pgm);
        s.grade_active = (gp.enabled != 0u && gp.strength > 0.0005f);

        ullc::UllcStreamPhysFeedback pfb{};
        if (impl_->reg.read_phys_feedback(sid, pfb)) {
            s.phys_caps_mask   = pfb.phys_caps_mask;
            s.phys_limit_flags = pfb.limit_flags;
            s.applied_ev_x100  = pfb.applied_ev_x100;
            s.applied_wb_k     = pfb.applied_wb_kelvin;
            s.hdmi_raw_only    = ((pfb.phys_caps_mask & ullc::kPhysCapReported) != 0u) &&
                                 ((pfb.phys_caps_mask & ullc::kPhysCapAnyMask) == 0u);
        }
        s.delta_e_ok     = float(impl_->reg.read_delta_e_x1000(sid)) * 0.001f;
        s.raw_delta_e_ok = float(impl_->reg.read_raw_delta_e_x1000(sid)) * 0.001f;

        const auto ut          = impl_->reg.read_user_trim(sid);
        for (int k = 0; k < 4; ++k) s.trim.roi_rect[k] = ut.roi_rect[k];
        s.trim.strength        = ut.strength;
        s.trim.ev_trim         = ut.ev_trim;
        s.trim.temp_trim       = ut.temp_trim;
        s.trim.tint_trim       = ut.tint_trim;
        s.trim.contrast_trim   = ut.contrast_trim;
        s.trim.saturation_trim = ut.saturation_trim;
        s.trim.virtual_only    = (ut.virtual_only != 0u);
        s.trim.preview_split   = (!s.is_on_air_pgm && ut.preview_split != 0u);
        s.trim.bypass          = (ut.bypass != 0u);
        out.push_back(std::move(s));
    }
#endif
    return out;
}

bool StudioColorMatchBridge::find_stream_by_ip_or_id(const std::string& ip, uint16_t fallback_sid,
                                                     AutoColorStreamSnapshot& out) const {
    const auto all = list_streams();
    for (const auto& s : all) {
        if ((fallback_sid != 0u && s.stream_id == fallback_sid) || (!ip.empty() && s.ip == ip)) {
            out = s;
            return true;
        }
    }
    return false;
}

StudioColorMatchBridge& global_color_match_bridge() {
    static StudioColorMatchBridge instance;
    return instance;
}

}  // namespace obs_lanvid
