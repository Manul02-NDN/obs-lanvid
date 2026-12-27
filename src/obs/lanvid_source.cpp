#include "obs/lanvid_source.hpp"

#include <graphics/graphics.h>
#include <obs-module.h>
#include <util/platform.h>

#include <QDir>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#endif

#ifdef OBS_LANVID_HAS_SDK
#include <lanvid/lanvid_sdk.h>
#endif

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
#ifdef slots
#undef slots
#endif
#include <ullc/d3d11_receiver.hpp>
#endif

#include "common/lv_chronosync_shm.h"
#include "common/lv_tally_arb_shm.h"
#include "core/arch03_bridge_helpers.hpp"
#include "core/color_match_bridge.hpp"
#include "core/lanvid_backend.hpp"
#include "core/studio_shm_audio_reader.hpp"

namespace obs_lanvid::obs_integration {

namespace {

std::mutex g_open_cc_mu;
std::function<void()> g_open_cc_cb;

// Gate M5.2 Clean Unified Properties
constexpr const char* kPropCameraSelect   = "camera_select";
constexpr const char* kPropRefreshCameras = "refresh_cameras";
constexpr const char* kPropManualIp       = "manual_camera_ip";
constexpr const char* kPropSavedUuid      = "saved_camera_uuid";
constexpr const char* kPropSavedIp        = "saved_camera_ip";
constexpr const char* kPropSavedName      = "saved_camera_name";
constexpr const char* kPropSavedLvspPort  = "saved_camera_lvsp_port";
constexpr const char* kPropSavedHasUllc   = "saved_camera_has_ullc";
constexpr const char* kPropSavedOs        = "saved_camera_os";

constexpr const char* kPropProtocol       = "protocol_codec";      // 0=Auto, 1=ULLC, 2=HEVC, 3=H.264
constexpr const char* kPropPipelineProfile = "pipeline_profile";   // 0=Stage ULL (<=20ms), 1=Broadcast HQ (<=100ms, FP16)
constexpr const char* kPropImageProfile   = "image_profile";       // 0=Low-Light Clean (Auto 3DNR), 1=Studio Sharp, 2=Hardware HEVC
constexpr const char* kPropOnAirKbps      = "ullc_on_air_kbps";    // 6000 .. 65000 kbps
constexpr const char* kPropPreviewEco     = "ullc_preview_eco";    // bool (12 Mbps + Quasi-TDMA)
constexpr const char* kPropResolution     = "ullc_resolution";     // 0=1080p, 1=720p
constexpr const char* kPropFps            = "ullc_fps";            // 0=Auto (Camera), 24, 25, 30, 50, 60
constexpr const char* kPropSignalLoss     = "signal_loss_mode";    // 0=Hold Clean, 2=Transparent Black, 1=Standby Card
constexpr const char* kPropAudioEnable    = "audio_enable";
constexpr const char* kPropAudioRouting   = "audio_routing_bus";   // 0=Camera Mic (LVSP), 1=Auto Studio Bus, 2=CrossLink 256 Tap, 3=BroadcastDAW ChronoAV, 4=Legacy 64
constexpr const char* kPropStudioStartCh  = "studio_bus_start_ch"; // 1..255
constexpr const char* kPropMicSyncMs      = "mic_sync_offset_ms";  // -100 .. +150 ms
constexpr const char* kPropAutoAvSync     = "auto_av_sync";        // bool: read effective_video_delay_us from LanVidTallyArb_v1 v3 SHM
constexpr const char* kPropSyncDelay      = "multicam_sync_delay_frames"; // 0 .. 4 frames @ 60 fps (0 .. 66.7 ms)
constexpr const char* kPropPhotonEst      = "photon_to_obs_est";
constexpr const char* kPropStatus         = "stream_status";
constexpr const char* kPropRefreshSlots   = "refresh_slots";
constexpr const char* kPropOpenCC         = "open_control_center";

// Studio Remote Camera Control properties (LVSP :5029)
constexpr const char* kPropGroupCamCtrl   = "group_ullc_cam_ctrl";
constexpr const char* kPropCamLens        = "ullc_cam_lens";        // -1=unchanged, 0=1x, 1=0.5x, 2=5x, 3=Front
constexpr const char* kPropCamZoomX100    = "ullc_cam_zoom_x100";   // 50..600 (100 = 1.0x)
constexpr const char* kPropCamAfMode      = "ullc_cam_af_mode";     // 0=unchanged, 1=Auto AF, 2=AF Lock
constexpr const char* kPropCamAeLock      = "ullc_cam_ae_lock";     // -1=unchanged, 0=Auto AE, 1=AE Lock
constexpr const char* kPropCamEvX10       = "ullc_cam_ev_x10";      // -32768=unchanged, -20..+20
constexpr const char* kPropCamReset       = "ullc_cam_reset";

// Backwards-compatible & advanced LVSP group properties
constexpr const char* kPropGroupLegacy    = "group_legacy_lvsp";
constexpr const char* kPropMode           = "receive_mode";
constexpr const char* kPropSlot           = "multicam_slot";
constexpr const char* kPropPinnedIp       = "pinned_ip";
constexpr const char* kPropForceIdr       = "force_idr";
constexpr const char* kPropScreenshot     = "save_screenshot";
constexpr const char* kPropBindIp         = "bind_ip";
constexpr const char* kPropListenPort     = "listen_port";
constexpr const char* kPropEnableDisc     = "enable_discovery";
constexpr const char* kPropDiscPort       = "discovery_port";
constexpr const char* kPropDeviceName     = "device_name";
constexpr const char* kPropPlayoutMode    = "playout_mode";
constexpr const char* kPropPlayoutDelay   = "playout_delay_ms";
constexpr const char* kPropPixelFormat    = "pixel_format";
constexpr const char* kPropConcealMode    = "conceal_mode";
constexpr const char* kPropFrameTimeout   = "frame_timeout_ms";
constexpr const char* kPropDecodeThreads  = "decode_threads";
constexpr const char* kPropAudioBufferMs  = "audio_buffer_ms";
constexpr const char* kPropOsAudio        = "enable_os_audio";
constexpr const char* kPropAutoTally      = "auto_tally";

uint64_t obs_now_ns() {
    return os_gettime_ns();
}

struct DiscoveredCamEntry {
    std::string uuid;
    std::string name;
    std::string ip;
    uint16_t lvsp_port = 5029;
    bool supports_ullc = true;
    std::string os;  // "ios", "android", ... ("" = older camera without the TXT `os` key)
};

// "ios" -> "iOS", "android" -> "Android" ...; "" for an unknown platform.
std::string os_display_name(const std::string& os) {
    if (os == "ios") return "iOS";
    if (os == "android") return "Android";
    if (os == "macos") return "macOS";
    if (os == "windows") return "Windows";
    if (os == "linux") return "Linux";
    return {};
}

// One cached gs texture per KMT texture of the 8-slot ULLC shared ring (== ullc::UllcShmRingLayout::kSlotCount).
constexpr int kKmtCacheSlots = 8;

struct LanVidSourceData {
    obs_source_t* source = nullptr;
    std::mutex cfg_mu;

    // Gate M5.2 Unified Camera & ULLC config
    std::string camera_select = "auto";
    std::string manual_ip;
    std::string saved_uuid;
    std::string saved_ip;
    std::string saved_name;
    uint16_t saved_lvsp_port = 5029;
    bool saved_has_ullc = true;
    std::string saved_os;

    int protocol_codec = 0;       // 0=Auto, 1=ULLC, 2=HEVC, 3=H.264
    int pipeline_profile = 0;     // 0=LV_PROFILE_STAGE_ULL (<=20ms), 1=LV_PROFILE_BROADCAST_HQ (<=100ms, FP16)
    int image_profile = 0;        // 0=Low-Light Clean (Auto 3DNR), 1=Studio Sharp, 2=Hardware HEVC
    uint32_t on_air_kbps = 40000;
    bool preview_eco = false;
    int ullc_resolution = 0;      // 0=1080p, 1=720p
    int ullc_fps = 0;             // 0=Auto (Camera), 24, 25, 30, 50, 60
    std::atomic<uint32_t> ullc_canvas_w{1920};
    std::atomic<uint32_t> ullc_canvas_h{1080};
    int mic_sync_ms = 45;
    bool auto_av_sync = true;
    std::atomic<bool> auto_av_sync_atomic{true};
    std::atomic<int64_t> last_auto_av_sync_ns{0};
    LvTallyArbHandle tally_arb_shm{};
    std::atomic<bool> current_kmt_is_fp16{false};
    std::atomic<uint8_t> current_kmt_pixel_format{0u};
    std::atomic<uint32_t> current_kmt_dxgi_format{kDxgiFormatB8G8R8A8Unorm};
    uint64_t ullc_cfg_rev = 1;
    std::atomic<uint64_t> direct_audio_ts_ns{0};

    // Remote Camera Control state (sent on explicit user modification or Reset button)
    bool cam_ctrl_initialized = false;
    int cam_lens = -1;
    int cam_zoom_x100 = 100;
    int cam_af_mode = 0;
    int cam_ae_lock = -1;
    int cam_ev_x10 = -32768;
    bool cam_reset_pending = false;
    int cam_last_sent_lens = -1;    // lens/zoom only go out when they changed: a lens switch never drags
    int cam_last_sent_zoom = 100;   // a stale zoom_x100 = 100 along (which would clamp 0.5x / 5x back to 1x)
    uint64_t cam_ctrl_rev = 0;
    uint32_t cam_ctrl_seq = 0;

    // Cache of last discovery run for instant property mapping
    std::vector<DiscoveredCamEntry> last_discovered;

    // Legacy LVSP Multi-Cam / Direct UDP config
    int receive_mode = 0;
    int slot_index = -1;
    std::string pinned_ip;
    std::string bind_ip = "0.0.0.0";
    uint16_t listen_port = 5000;
    bool enable_discovery = true;
    uint16_t discovery_port = 5099;
    std::string device_name = "OBS LanVid Source";

    int pixel_format = 0;
    int conceal_mode = 1;
    double frame_timeout_ms = 25.0;
    int decode_threads = 0;
    int signal_loss_mode = 0;     // 0=Hold Clean (default M5.2), 2=Transparent Black (>500 ms), 1=Standby Card
    // Gate M6.1 multicam alignment: render the KMT slot `published_seq - d` from the 8-slot shared ring
    // (index-only, no copies / allocations). Lets a faster camera (iOS ~42 ms) line up with a slower one.
    std::atomic<uint32_t> sync_delay_frames{0u};
    bool audio_enable = true;
    std::atomic<bool> audio_enable_atomic{true};
    int audio_routing_bus = 0;         // 0=Camera Mic, 1=Auto Studio SHM, 2=CrossLink 256 Tap, 3=BroadcastDAW ChronoAV, 4=Legacy 64
    uint32_t studio_bus_start_ch = 1u; // 1..255
    StudioShmAudioReader studio_audio_reader;
    double audio_buffer_ms = 12.0;
    bool os_audio = false;
    bool auto_tally = true;

    bool playout_initialized = false;
    int last_playout_delay = 33;
    int last_playout_mode = 1;
    int last_playout_slot = -999;
    std::atomic<int> resolved_active_slot{0};

    // Live dimensions & Tally state
    std::atomic<uint32_t> cur_width{1920};
    std::atomic<uint32_t> cur_height{1080};
    std::atomic<uint8_t> tally_state{1};  // 0=Standby, 1=PreviewOffAir, 2=ProgramOnAir
    std::atomic<bool> active_on_pgm{false};
    std::atomic<bool> using_ullc_path{false};
    std::atomic<uint64_t> last_live_frame_ns{0};
    std::atomic<uint32_t> cam_thermal_level{0};
    std::atomic<uint16_t> active_cpu_lvsp_sid{0};

    // CPU BGRA staging for LVSP HEVC/H.264 path (uploaded in video_render)
    std::mutex cpu_stage_mu;
    std::vector<uint8_t> cpu_stage_scratch;
    std::mutex cpu_frame_mu;
    std::vector<uint8_t> cpu_bgra_buf;
    uint32_t cpu_bgra_w = 0;
    uint32_t cpu_bgra_h = 0;
    bool cpu_bgra_is_rgba = false;
    std::atomic<uint64_t> cpu_frame_seq{0};

    // Graphics-thread-owned dynamic CPU texture
    gs_texture_t* cpu_dyn_tex = nullptr;
    uint32_t cpu_tex_w = 0;
    uint32_t cpu_tex_h = 0;
    bool cpu_tex_is_rgba = false;
    uint64_t uploaded_cpu_seq = 0;

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    uint64_t obs_device_luid = 0;
    ullc::UllcD3d11ReceiverEngine ullc_engine;
    std::atomic<bool> ullc_started{false};
    std::atomic<uint16_t> active_stream_id{0};

    // Graphics-thread-owned 8-slot KMT Zero-Copy texture cache
    // (fewer entries would re-open shared textures every frame with the multicam sync delay enabled)
    gs_texture_t* shared_tex[kKmtCacheSlots] = {};
    uint32_t opened_kmt_handle[kKmtCacheSlots] = {};
    uint16_t opened_ring_gen = 0;
    uint32_t replace_cursor = 0;
    gs_texture_t* current_kmt_tex = nullptr;
    uint64_t ullc_last_seq = 0;
    std::atomic<uint64_t> last_cam_tx_frames{0};
    LvChronoSyncHandle csync_shm{};
#endif

#ifdef OBS_LANVID_HAS_SDK
    std::mutex rx_mu;
    LvReceiverHandle* direct_rx = nullptr;
    std::atomic<bool> direct_running{false};
#endif

    std::atomic<bool> stop{false};
    std::thread worker_thread;
};

std::mutex g_unified_instances_mu;
std::vector<LanVidSourceData*> g_unified_instances;

void stage_cpu_video_frame(LanVidSourceData* d, const uint8_t* data, uint32_t stride,
                           uint32_t w, uint32_t h, bool is_rgba, bool mark_live) {
    if (!d || !data || w == 0 || h == 0 || w > 7680 || h > 4320) return;
    const size_t row_bytes = size_t(w) * 4u;
    {
        std::lock_guard<std::mutex> slk(d->cpu_stage_mu);
        d->cpu_stage_scratch.resize(row_bytes * size_t(h));
        if (stride == row_bytes) {
            std::memcpy(d->cpu_stage_scratch.data(), data, row_bytes * size_t(h));
        } else {
            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(d->cpu_stage_scratch.data() + size_t(y) * row_bytes,
                            data + size_t(y) * size_t(stride), row_bytes);
            }
        }
        if (mark_live && !d->using_ullc_path.load(std::memory_order_relaxed)) {
            const uint16_t lsid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed);
            if (lsid != 0u) {
                const bool is_pgm = (d->tally_state.load(std::memory_order_relaxed) >= 2u) ||
                                    d->active_on_pgm.load(std::memory_order_relaxed);
                const uint64_t next_seq = d->cpu_frame_seq.load(std::memory_order_relaxed) + 1ull;
                global_color_match_bridge().grade_cpu_frame_in_place(
                    lsid, is_pgm, d->cpu_stage_scratch.data(), w, h, uint32_t(row_bytes), is_rgba, next_seq);
            }
        }
        {
            std::lock_guard<std::mutex> lk(d->cpu_frame_mu);
            std::swap(d->cpu_bgra_buf, d->cpu_stage_scratch);
            d->cpu_bgra_w = w;
            d->cpu_bgra_h = h;
            d->cpu_bgra_is_rgba = is_rgba;
            d->cpu_frame_seq.fetch_add(1, std::memory_order_release);
        }
    }
    d->cur_width.store(w, std::memory_order_relaxed);
    d->cur_height.store(h, std::memory_order_relaxed);
    if (mark_live) {
        d->last_live_frame_ns.store(obs_now_ns(), std::memory_order_relaxed);
    }
}

void destroy_cpu_dyn_tex_gs(LanVidSourceData* d) {
    if (d->cpu_dyn_tex) {
        gs_texture_destroy(d->cpu_dyn_tex);
        d->cpu_dyn_tex = nullptr;
    }
    d->cpu_tex_w = 0;
    d->cpu_tex_h = 0;
    d->uploaded_cpu_seq = 0;
}

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
void destroy_cached_shared_textures_gs(LanVidSourceData* d) {
    d->current_kmt_tex = nullptr;
    d->ullc_last_seq = 0;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->shared_tex[i]) {
            gs_texture_destroy(d->shared_tex[i]);
            d->shared_tex[i] = nullptr;
        }
        d->opened_kmt_handle[i] = 0;
    }
}

gs_texture_t* resolve_or_open_kmt_texture_gs(LanVidSourceData* d, uint32_t kmt_handle) {
    if (kmt_handle == 0) return nullptr;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->opened_kmt_handle[i] == kmt_handle && d->shared_tex[i] != nullptr) {
            return d->shared_tex[i];
        }
    }
    int slot = -1;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->shared_tex[i] == nullptr) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = int(d->replace_cursor % uint32_t(kKmtCacheSlots));
        ++d->replace_cursor;
        gs_texture_destroy(d->shared_tex[slot]);
        d->shared_tex[slot] = nullptr;
        d->opened_kmt_handle[slot] = 0;
    }
    d->shared_tex[slot] = gs_texture_open_shared(kmt_handle);
    if (!d->shared_tex[slot]) return nullptr;
    d->opened_kmt_handle[slot] = kmt_handle;
    return d->shared_tex[slot];
}

uint64_t query_obs_d3d11_adapter_luid() {
    uint64_t luid = 0;
    obs_enter_graphics();
    if (gs_get_device_type() == GS_DEVICE_DIRECT3D_11) {
        if (void* dev_obj = gs_get_device_obj()) {
            luid = ullc::UllcD3d11ReceiverEngine::query_device_luid(dev_obj);
        }
    }
    obs_leave_graphics();
    return luid;
}
#endif

#ifdef OBS_LANVID_HAS_SDK
void direct_video_cb(const LV_VideoFrameView* frame, void* user_data) {
    auto* d = static_cast<LanVidSourceData*>(user_data);
    if (!d || !frame || !frame->data || frame->width <= 0 || frame->height <= 0) return;
    if (d->using_ullc_path.load(std::memory_order_relaxed)) return;
    const uint32_t stride = uint32_t(frame->stride > 0 ? frame->stride : frame->width * 4);
    const bool is_rgba = (frame->pixel_format == LV_PIXEL_FORMAT_RGBA8888);
    stage_cpu_video_frame(d, frame->data, stride, uint32_t(frame->width), uint32_t(frame->height), is_rgba, true);
}

void direct_audio_cb(const LV_AudioChunkView* audio, void* user_data) {
    auto* d = static_cast<LanVidSourceData*>(user_data);
    if (!d || !d->source || !d->audio_enable_atomic.load(std::memory_order_relaxed) ||
        !audio || !audio->data || audio->num_frames <= 0) return;
    const uint32_t sr = uint32_t(audio->sample_rate > 0 ? audio->sample_rate : 48000);
    const uint64_t cur_ns = obs_now_ns();
    uint64_t ts_ns = d->direct_audio_ts_ns.load(std::memory_order_relaxed);
    const int64_t drift_ns = (ts_ns == 0u) ? 0LL : (int64_t(cur_ns) - int64_t(ts_ns));
    if (ts_ns == 0u || drift_ns > 80'000'000LL || drift_ns < -80'000'000LL) {
        ts_ns = cur_ns;
    }
    obs_source_audio a{};
    a.data[0] = static_cast<const uint8_t*>(audio->data);
    a.frames = uint32_t(audio->num_frames);
    a.samples_per_sec = sr;
    a.speakers = (audio->channels == 1) ? SPEAKERS_MONO : SPEAKERS_STEREO;
    a.format = (audio->audio_format == LV_AUDIO_FORMAT_F32) ? AUDIO_FORMAT_FLOAT : AUDIO_FORMAT_16BIT;
    a.timestamp = ts_ns;
    obs_source_output_audio(d->source, &a);
    const uint64_t next_ts = ts_ns + (uint64_t(audio->num_frames) * 1'000'000'000ULL) / uint64_t(sr);
    d->direct_audio_ts_ns.store(next_ts, std::memory_order_relaxed);
}

void stop_direct_rx(LanVidSourceData* d) {
    std::lock_guard<std::mutex> lk(d->rx_mu);
    d->direct_running.store(false, std::memory_order_release);
    if (d->direct_rx) {
        lv_receiver_set_video_callback(d->direct_rx, nullptr, nullptr);
        lv_receiver_set_audio_callback(d->direct_rx, nullptr, nullptr);
        lv_receiver_stop(d->direct_rx);
        lv_receiver_destroy(d->direct_rx);
        d->direct_rx = nullptr;
    }
}

void restart_direct_rx(LanVidSourceData* d) {
    stop_direct_rx(d);
    LV_ReceiverConfig cfg{};
    lv_sdk_receiver_config_default(&cfg);
    int pipe_prof = 0;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        std::snprintf(cfg.bind_ip, sizeof(cfg.bind_ip), "%s", d->bind_ip.empty() ? "0.0.0.0" : d->bind_ip.c_str());
        cfg.bind_port = d->listen_port;
        cfg.discovery_port = d->discovery_port ? d->discovery_port : 5099;
        cfg.output_format = (d->pixel_format == 1) ? LV_PIXEL_FORMAT_RGBA8888 : LV_PIXEL_FORMAT_BGRA8888;
        cfg.decode_threads = d->decode_threads;
        cfg.conceal_mode = (d->conceal_mode == 0) ? LV_CONCEALMENT_GRAY : LV_CONCEALMENT_PREV_FRAME;
        cfg.frame_timeout_ms = d->frame_timeout_ms;
        cfg.audio_target_ms = d->audio_buffer_ms;
        cfg.enable_os_audio = d->os_audio ? 1 : 0;
        cfg.enable_discovery = d->enable_discovery ? 1 : 0;
        std::snprintf(cfg.device_name, sizeof(cfg.device_name), "%s", d->device_name.c_str());
        pipe_prof = d->pipeline_profile;
    }

    std::lock_guard<std::mutex> lk(d->rx_mu);
    d->direct_rx = lv_receiver_create();
    if (!d->direct_rx) return;
    lv_receiver_set_video_callback(d->direct_rx, direct_video_cb, d);
    lv_receiver_set_audio_callback(d->direct_rx, direct_audio_cb, d);
    lv_receiver_set_pipeline_profile(
        d->direct_rx, static_cast<uint8_t>(pipe_prof ? LV_PROFILE_BROADCAST_HQ : LV_PROFILE_STAGE_ULL));
    const int rc = lv_sdk_receiver_start(d->direct_rx, &cfg);
    d->direct_running.store(rc == LV_OK, std::memory_order_release);
    if (rc == LV_OK) {
        const std::string dkey = "lvsp-direct:" + std::to_string(cfg.bind_port);
        uint16_t dsid = lv_ullc_stream_id_from_uuid(dkey.c_str());
        if (dsid == 0u) dsid = uint16_t(50000u + (cfg.bind_port % 15000u));
        d->active_cpu_lvsp_sid.store(dsid, std::memory_order_relaxed);
        const std::string dname = cfg.device_name[0]
                                      ? std::string(cfg.device_name)
                                      : ("Direct UDP :" + std::to_string(cfg.bind_port));
        global_color_match_bridge().register_stream(
            dsid, "", 0, dname, d->tally_state.load(std::memory_order_relaxed) >= 2u, true);
    }
}
#endif

std::vector<DiscoveredCamEntry> run_lan_camera_discovery(int timeout_ms) {
    std::vector<DiscoveredCamEntry> out;
#ifdef OBS_LANVID_HAS_SDK
    LV_DiscoveredCamera raw[24]{};
    const int n = lv_camera_discover(timeout_ms, raw, 24);
    for (int i = 0; i < n; ++i) {
        if (!raw[i].ip[0]) continue;
        DiscoveredCamEntry e;
        e.uuid = raw[i].uuid[0] ? raw[i].uuid : raw[i].ip;
        e.name = raw[i].name[0] ? raw[i].name : "LanVid Camera";
        e.ip = raw[i].ip;
        e.lvsp_port = raw[i].lvsp_port ? raw[i].lvsp_port : 5029;
        e.supports_ullc = (raw[i].supports_ullc != 0);
        e.os = raw[i].os;
        out.push_back(std::move(e));
    }

    // Windows Defender Firewall may drop unicast replies to ephemeral UDP broadcast/mDNS sockets while cameras
    // are ALREADY connected to OBS Hub (:5006) or Tally (:5022, ON AIR red border). Probe every connected peer IP
    // directly over unicast TCP :5029 (`lv_camera_query_ip`) so auto-discovery always finds them in < 120 ms!
    std::vector<std::string> candidate_ips;
    auto add_cand_ip = [&](const std::string& ip) {
        if (ip.empty() || ip == "0.0.0.0") return;
        for (const auto& ex : out) {
            if (ex.ip == ip) return;
        }
        for (const auto& c : candidate_ips) {
            if (c == ip) return;
        }
        candidate_ips.push_back(ip);
    };
    for (const auto& s : global_backend().multicam_slots()) {
        if (s.bound && !s.sender_ip.empty()) add_cand_ip(s.sender_ip);
    }
    for (const auto& tc : global_backend().tally_cameras()) {
        if (!tc.connected || tc.address.empty()) continue;
        const auto colon = tc.address.find(':');
        add_cand_ip(colon != std::string::npos ? tc.address.substr(0, colon) : tc.address);
    }
    for (const auto& ip : candidate_ips) {
        LV_DiscoveredCamera q{};
        if (lv_camera_query_ip(ip.c_str(), 5029, &q, 140) == 0 && q.ip[0]) {
            DiscoveredCamEntry e;
            e.uuid = q.uuid[0] ? q.uuid : q.ip;
            e.name = q.name[0] ? q.name : "LanVid Camera";
            e.ip = q.ip;
            e.lvsp_port = q.lvsp_port ? q.lvsp_port : 5029;
            e.supports_ullc = (q.supports_ullc != 0);
            e.os = q.os;
            out.push_back(std::move(e));
        }
    }
#else
    (void)timeout_ms;
#endif
    return out;
}

void populate_camera_dropdown(obs_property_t* prop, LanVidSourceData* d, int timeout_ms) {
    obs_property_list_clear(prop);
    obs_property_list_add_string(prop, obs_module_text("LanVid.Source.Camera.Auto"), "auto");

    auto cams = run_lan_camera_discovery(timeout_ms);
    std::string saved_uuid, saved_ip, saved_name;
    bool saved_ullc = true;
    uint16_t saved_port = 5029;
    if (d) {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        d->last_discovered = cams;
        saved_uuid = d->saved_uuid;
        saved_ip = d->saved_ip;
        saved_name = d->saved_name;
        saved_ullc = d->saved_has_ullc;
        saved_port = d->saved_lvsp_port;
    }

    bool saved_found = false;
    for (const auto& c : cams) {
        const std::string val = "uuid:" + c.uuid;
        if (!saved_uuid.empty() && c.uuid == saved_uuid) saved_found = true;
        const std::string os_name = os_display_name(c.os);
        std::string label = c.name + " [" + (os_name.empty() ? "" : os_name + " • ") +
                            (c.supports_ullc ? "ULLC" : "LVSP") + "] — " + c.ip;
        obs_property_list_add_string(prop, label.c_str(), val.c_str());
    }

    if (!saved_uuid.empty() && !saved_found) {
        const std::string val = "uuid:" + saved_uuid;
        std::string label = (saved_name.empty() ? "LanVid Camera" : saved_name) +
                            (saved_ip.empty() ? "" : (" — " + saved_ip)) +
                            (saved_ullc ? " [ULLC · очікування]" : " [LVSP · очікування]");
        (void)saved_port;
        obs_property_list_add_string(prop, label.c_str(), val.c_str());
    }

    obs_property_list_add_string(prop, obs_module_text("LanVid.Source.Camera.Manual"), "manual");
}

void populate_slot_dropdown(obs_property_t* prop) {
    obs_property_list_clear(prop);
    obs_property_list_add_int(prop, obs_module_text("LanVid.Source.Slot.Auto"), -1);
    const auto cam_slots = global_backend().multicam_slots();
    for (const auto& s : cam_slots) {
        std::string label = "CAM " + std::to_string(s.index + 1) + " — " + s.label;
        if (s.streaming) {
            label += " (" + s.sender_ip + " · " + std::to_string(s.width) + "×" +
                     std::to_string(s.height) + " · " + s.codec + ")";
        } else {
            label += " [Standby]";
        }
        obs_property_list_add_int(prop, label.c_str(), s.index);
    }
}

std::string build_photon_est_line(LanVidSourceData* d) {
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    if (d && d->ullc_started.load(std::memory_order_acquire)) {
        const auto st = d->ullc_engine.stats();
        const double hal_ms = st.cam_t_hal_p50_ms > 0.1 ? st.cam_t_hal_p50_ms : 38.4;
        const double total_ms = st.estimated_photon_to_obs_ms > 1.0 ? st.estimated_photon_to_obs_ms : (hal_ms + 16.5 + 3.4);
        const double rx_ms = std::max(1.0, total_ms - hal_ms - 3.4);
        const uint32_t dly = d->sync_delay_frames.load(std::memory_order_relaxed);
        const double dly_ms = double(dly) * (1000.0 / 60.0);
        const double final_ms = std::round(total_ms + dly_ms);
        char buf[260];
        if (dly == 0u) {
            std::snprintf(buf, sizeof(buf),
                          "~%.0f мс (HAL %.1f + ULLC %.1f + OBS 3.4 мс) · X32/REAPER: +%.0f мс",
                          final_ms, hal_ms, rx_ms, final_ms);
        } else {
            std::snprintf(buf, sizeof(buf),
                          "~%.0f мс (HAL %.1f + ULLC %.1f + OBS 3.4 + вирівн. %.1f мс) · X32/REAPER: +%.0f мс",
                          final_ms, hal_ms, rx_ms, dly_ms, final_ms);
        }
        return buf;
    }
#endif
    // Not live yet: post-M8-B Photon-to-OBS PGM budget (iOS Metal ~42 ms, Android VK+AHB ~59 ms)
    std::string os;
    uint32_t dly = 0u;
    if (d) {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        os = d->saved_os;
        dly = d->sync_delay_frames.load(std::memory_order_relaxed);
    }
    const bool ios = (os == "ios");
    const double base_ms = ios ? 42.0 : 59.0;
    const double final_ms = std::round(base_ms + double(dly) * (1000.0 / 60.0));
    char buf[260];
    if (dly == 0u) {
        std::snprintf(buf, sizeof(buf),
                      "~%.0f мс (%s ULLC v12.2, типово) · X32/REAPER: +%.0f мс",
                      final_ms, ios ? "iOS Metal" : "Android VK+AHB", final_ms);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "~%.0f мс (%s %.0f мс + вирівн. %u×16,7 мс) · X32/REAPER: +%.0f мс",
                      final_ms, ios ? "iOS Metal" : "Android VK+AHB", base_ms, unsigned(dly), final_ms);
    }
    return buf;
}

std::string build_status_line(LanVidSourceData* d, int receive_mode, int slot_index) {
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    if (d && d->using_ullc_path.load(std::memory_order_acquire) &&
        d->ullc_started.load(std::memory_order_acquire)) {
        const auto st = d->ullc_engine.stats();
        const uint16_t port = st.bound_udp_port;
        if (st.firewall_or_isolation_blocked) {
            char warn[360];
            std::snprintf(warn, sizeof(warn),
                          "⚠️ LVSP підключено, але пакети відео UDP 51220–51235 не надходять > 1.5 с — перевірте Windows Firewall або AP Isolation на роутері (порт :%u)",
                          unsigned(port ? port : 51220u));
            return warn;
        }
        const double lip_ms = st.estimated_photon_to_obs_ms > 1.0 ? st.estimated_photon_to_obs_ms : 73.6;
        const double fps = st.measured_fps;
        const double qdel_ms = st.qdel_p99_ms;
        std::string role_str;
        if (st.is_primary) {
            std::string gpu = d->ullc_engine.adapter_description();
            if (gpu.size() > 18) gpu = gpu.substr(0, 18);
            role_str = "Primary (:" + std::to_string(port) + (gpu.empty() ? ")" : (", " + gpu + ")"));
        } else {
            role_str = "Shared Zero-Copy (:" + std::to_string(port) + ")";
        }
        std::string health_str;
        if (st.wifi_link_grade == 2u) {
            health_str += " | Wi-Fi Адапт. " + std::to_string(unsigned(st.wifi_rate_scale_pct)) + "%";
        } else if (st.wifi_link_grade == 1u) {
            health_str += " | Wi-Fi FEC";
        }
        if (st.battery_pct <= 100u) {
            const bool low_bat = (st.battery_pct <= 15u && !st.battery_charging);
            health_str += low_bat ? " | ⚠️ Бат " : " | Бат ";
            health_str += std::to_string(unsigned(st.battery_pct)) + "%";
            if (st.battery_charging) health_str += "⚡";
        }
        if (st.thermal_level >= 4u) {
            health_str += " | 🔥 CRITICAL";
        } else if (st.thermal_level >= 3u) {
            health_str += " | ⚠️ SEVERE";
        } else if (st.thermal_level == 2u) {
            health_str += " | Тепло: MOD";
        }
        std::string diag_str;
        if (st.gpu_is_integrated_with_discrete) {
            diag_str += " | ⚠️ Увага: рендер працює на інтегрованій iGPU за наявності дискретної відеокарти — оберіть High-Performance GPU";
        }
        if (st.qwave_service_stopped) {
            diag_str += " | ⚠️ Служба QWAVE зупинена — зворотний канал C(t) працює без пріоритету CS6 / DSCP 48";
        }
        if (global_color_match_bridge().global_snapshot().mode != 0) {
            AutoColorStreamSnapshot cms{};
            const uint16_t asid = d->active_stream_id.load(std::memory_order_relaxed);
            if (asid != 0u && global_color_match_bridge().find_stream_by_ip_or_id("", asid, cms)) {
                if (cms.is_master) {
                    health_str += " | ★ ЕТАЛОН";
                } else if (cms.grade_active || cms.phys_caps_mask != 0u) {
                    char cm_buf[96];
                    if (cms.hdmi_raw_only) {
                        std::snprintf(cm_buf, sizeof(cm_buf), " | 🎨 Авто GPU dE %.3f", double(cms.delta_e_ok));
                    } else {
                        std::snprintf(cm_buf, sizeof(cm_buf), " | 🎨 Авто EV %+.1f · %uK · dE %.3f",
                                      double(cms.applied_ev_x100) * 0.01,
                                      unsigned(cms.applied_wb_k ? cms.applied_wb_k : 5500u),
                                      double(cms.delta_e_ok));
                    }
                    health_str += cm_buf;
                }
            }
        }
        char buf[720];
        std::snprintf(buf, sizeof(buf),
                      "Роль: %s | %.0f fps | QDel P99: %.1f мс | EW-RLC: +%llu | Lip-Sync: ~%.0f мс%s%s",
                      role_str.c_str(),
                      fps,
                      qdel_ms,
                      static_cast<unsigned long long>(st.fec_recovered_pkts),
                      std::round(lip_ms),
                      health_str.c_str(),
                      diag_str.c_str());
        return buf;
    }
#endif

    if (receive_mode == 1) {
#ifdef OBS_LANVID_HAS_SDK
        if (d) {
            std::lock_guard<std::mutex> lk(d->rx_mu);
            if (d->direct_rx && d->direct_running.load()) {
                LV_StreamStats st{};
                lv_receiver_get_stream_stats(d->direct_rx, &st);
                if (st.state == LV_STATE_CONNECTED && st.width > 0) {
                    char buf[256];
                    std::snprintf(buf, sizeof(buf),
                                  "● Direct UDP :%u · %dx%d @ %.1f fps · %.1f Mbps · P50 %.1f ms",
                                  lv_receiver_get_local_port(d->direct_rx), st.width, st.height,
                                  st.fps, st.bitrate_mbps, st.latency_p50_ms);
                    return buf;
                }
                return "○ Direct UDP :" + std::to_string(lv_receiver_get_local_port(d->direct_rx)) +
                       " — Очікування потоку LanVid";
            }
        }
#endif
        return "○ Direct UDP — Режим очікування";
    }

    const auto cam_slots = global_backend().multicam_slots();
    int idx = slot_index;
    if (idx < 0) {
        for (const auto& s : cam_slots) {
            if (s.streaming) {
                idx = s.index;
                break;
            }
        }
    }
    if (idx >= 0 && idx < int(cam_slots.size())) {
        const auto& s = cam_slots[size_t(idx)];
        if (s.streaming) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "● %s (%s) · %dx%d @ %.1f fps · %s · %.1f Mbps · %.1f ms",
                          s.label.c_str(), s.sender_ip.c_str(), s.width, s.height,
                          s.fps, s.codec.c_str(), s.bitrate_mbps, s.latency_ms);
            return buf;
        }
        return "○ " + s.label + " — Очікування потоку (UDP :" + std::to_string(s.listen_port) + ")";
    }
    return "○ Автопошук камери LanVid у локальній мережі...";
}

void update_property_visibility(obs_properties_t* props, obs_data_t* settings) {
    if (!props || !settings) return;
    const char* cam_sel = obs_data_get_string(settings, kPropCameraSelect);
    const bool is_manual = (cam_sel && std::strcmp(cam_sel, "manual") == 0);
    if (auto* p = obs_properties_get(props, kPropManualIp)) {
        obs_property_set_visible(p, is_manual);
    }

    const int proto = int(obs_data_get_int(settings, kPropProtocol));
    const bool ullc_relevant = (proto == 0 || proto == 1);
    if (auto* p = obs_properties_get(props, kPropOnAirKbps)) obs_property_set_visible(p, ullc_relevant);
    if (auto* p = obs_properties_get(props, kPropPreviewEco)) obs_property_set_visible(p, ullc_relevant);
    if (auto* p = obs_properties_get(props, kPropResolution)) obs_property_set_visible(p, ullc_relevant);
    if (auto* p = obs_properties_get(props, kPropFps)) obs_property_set_visible(p, ullc_relevant);
    if (auto* p = obs_properties_get(props, kPropGroupCamCtrl)) obs_property_set_visible(p, ullc_relevant);
    if (auto* p = obs_properties_get(props, kPropGroupLegacy)) obs_property_set_visible(p, !ullc_relevant);

    const int aud_route = int(obs_data_get_int(settings, kPropAudioRouting));
    if (auto* p = obs_properties_get(props, kPropStudioStartCh)) obs_property_set_visible(p, aud_route > 0);
}

bool on_camera_or_proto_changed(void* data, obs_properties_t* props, obs_property_t* /*p*/, obs_data_t* settings) {
    auto* d = static_cast<LanVidSourceData*>(data);
    const char* sel = obs_data_get_string(settings, kPropCameraSelect);
    if (d && sel && std::strncmp(sel, "uuid:", 5) == 0) {
        const std::string target_uuid = sel + 5;
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        for (const auto& c : d->last_discovered) {
            if (c.uuid == target_uuid) {
                obs_data_set_string(settings, kPropSavedUuid, c.uuid.c_str());
                obs_data_set_string(settings, kPropSavedIp, c.ip.c_str());
                obs_data_set_string(settings, kPropSavedName, c.name.c_str());
                obs_data_set_int(settings, kPropSavedLvspPort, c.lvsp_port);
                obs_data_set_bool(settings, kPropSavedHasUllc, c.supports_ullc);
                obs_data_set_string(settings, kPropSavedOs, c.os.c_str());
                break;
            }
        }
    }
    update_property_visibility(props, settings);
    if (d) {
        int mode = 0, slot_idx = -1;
        {
            std::lock_guard<std::mutex> lk(d->cfg_mu);
            mode = d->receive_mode;
            slot_idx = d->slot_index;
        }
        obs_data_set_string(settings, kPropPhotonEst, build_photon_est_line(d).c_str());
        obs_data_set_string(settings, kPropStatus, build_status_line(d, mode, slot_idx).c_str());
    }
    return true;
}

bool on_refresh_cameras(obs_properties_t* props, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (auto* cam_p = obs_properties_get(props, kPropCameraSelect)) {
        populate_camera_dropdown(cam_p, d, 240);
    }
    if (auto* slot_p = obs_properties_get(props, kPropSlot)) {
        populate_slot_dropdown(slot_p);
    }
    if (d && d->source) {
        int mode = 0, slot_idx = -1;
        {
            std::lock_guard<std::mutex> lk(d->cfg_mu);
            mode = d->receive_mode;
            slot_idx = d->slot_index;
        }
        obs_data_t* s = obs_source_get_settings(d->source);
        if (s) {
            obs_data_set_string(s, kPropPhotonEst, build_photon_est_line(d).c_str());
            obs_data_set_string(s, kPropStatus, build_status_line(d, mode, slot_idx).c_str());
            obs_data_release(s);
        }
    }
    return true;
}

bool on_force_idr(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return false;
    int mode = 0, slot_idx = 0;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        mode = d->receive_mode;
        slot_idx = d->slot_index;
    }
#ifdef OBS_LANVID_HAS_SDK
    if (mode == 1) {
        std::lock_guard<std::mutex> lk(d->rx_mu);
        if (d->direct_rx) lv_receiver_request_keyframe(d->direct_rx);
        return false;
    }
#endif
    const int target_slot = (slot_idx >= 0) ? slot_idx : d->resolved_active_slot.load(std::memory_order_relaxed);
    global_backend().force_slot_idr(uint32_t(std::max(0, target_slot)));
    return false;
}

// Keeps the Zoom slider consistent with the chosen lens so a lens switch never sends a contradicting zoom.
bool on_cam_lens_changed(obs_properties_t* /*props*/, obs_property_t* /*p*/, obs_data_t* settings) {
    if (!settings) return false;
    const int lens = int(obs_data_get_int(settings, kPropCamLens));
    const int zoom = int(obs_data_get_int(settings, kPropCamZoomX100));
    int want = zoom;
    switch (lens) {
        case 1: if (zoom >= 100) want = 50; break;               // 0.5x Ultra-Wide
        case 0: if (zoom < 100 || zoom >= 200) want = 100; break;  // 1x Wide
        case 2: if (zoom < 200) want = 500; break;               // 5x Tele
        case 3: want = 100; break;                               // Front
        default: break;
    }
    if (want == zoom) return false;
    obs_data_set_int(settings, kPropCamZoomX100, want);
    return true;
}

bool on_reset_remote_camera(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return false;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        d->cam_lens = -1;
        d->cam_zoom_x100 = 100;
        d->cam_af_mode = 0;
        d->cam_ae_lock = -1;
        d->cam_ev_x10 = -32768;
        d->cam_last_sent_lens = -1;
        d->cam_last_sent_zoom = 100;
        d->cam_reset_pending = true;
        ++d->cam_ctrl_rev;
    }
    if (d->source) {
        obs_data_t* s = obs_source_get_settings(d->source);
        if (s) {
            obs_data_set_int(s, kPropCamLens, -1);
            obs_data_set_int(s, kPropCamZoomX100, 100);
            obs_data_set_int(s, kPropCamAfMode, 0);
            obs_data_set_int(s, kPropCamAeLock, -1);
            obs_data_set_int(s, kPropCamEvX10, -32768);
            obs_data_release(s);
        }
    }
    return true;
}

bool on_save_screenshot(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return false;
    int mode = 0, slot_idx = 0;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        mode = d->receive_mode;
        slot_idx = d->slot_index;
    }
    const int target_slot = (slot_idx >= 0) ? slot_idx : d->resolved_active_slot.load(std::memory_order_relaxed);
    const std::string path =
        QDir::home().filePath(QString("LanVid_OBS_Slot%1.ppm").arg(std::max(0, target_slot) + 1)).toStdString();
#ifdef OBS_LANVID_HAS_SDK
    if (mode == 1) {
        std::lock_guard<std::mutex> lk(d->rx_mu);
        if (d->direct_rx) lv_receiver_save_screenshot(d->direct_rx, path.c_str());
        return false;
    }
#endif
    global_backend().save_slot_screenshot(uint32_t(std::max(0, target_slot)), path);
    return false;
}

bool on_open_control_center(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* /*data*/) {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(g_open_cc_mu);
        cb = g_open_cc_cb;
    }
    if (cb) cb();
    return false;
}

void render_standby_card_bgra(std::vector<uint8_t>& buf, int w, int h, int slot_idx, TallyState tally,
                              uint32_t tick) {
    buf.resize(size_t(w) * size_t(h) * 4);
    const int idx = std::max(0, slot_idx);

    const uint8_t accent_r = (tally == TallyState::Program) ? 239 : (tally == TallyState::Preview ? 34 : 59);
    const uint8_t accent_g = (tally == TallyState::Program) ? 68  : (tally == TallyState::Preview ? 197 : 130);
    const uint8_t accent_b = (tally == TallyState::Program) ? 68  : (tally == TallyState::Preview ? 94 : 246);

    const int scan_x = int((tick * 10) % uint32_t(w));
    for (int y = 0; y < h; ++y) {
        uint8_t* row = buf.data() + size_t(y) * size_t(w) * 4;
        const bool border_y = (y < 6 || y >= h - 6);
        for (int x = 0; x < w; ++x) {
            const bool border = border_y || x < 6 || x >= w - 6;
            uint8_t r, g, b;
            if (border) {
                r = accent_r;
                g = accent_g;
                b = accent_b;
            } else {
                r = uint8_t(18 + (y * 14) / h);
                g = uint8_t(22 + (x * 14) / w);
                b = uint8_t(34 + ((idx * 31 + (y * 24) / h) % 48));
                if (std::abs(x - scan_x) < 3) {
                    r = uint8_t(std::min(255, int(r) + 32));
                    g = uint8_t(std::min(255, int(g) + 48));
                    b = uint8_t(std::min(255, int(b) + 72));
                }
            }
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
}

const char* src_get_name(void* /*unused*/) {
    return obs_module_text("LanVid.Source.Name");
}

void src_get_defaults(obs_data_t* settings) {
    obs_data_set_default_string(settings, kPropCameraSelect, "auto");
    obs_data_set_default_string(settings, kPropManualIp, "");
    obs_data_set_default_int(settings, kPropSavedLvspPort, 5029);
    obs_data_set_default_bool(settings, kPropSavedHasUllc, true);

    obs_data_set_default_int(settings, kPropProtocol, 0);        // Auto (ULLC v12.2 when supported)
    obs_data_set_default_int(settings, kPropPipelineProfile, 0); // 0 = Stage / Ultra-Low Latency (<= 20 ms)
    obs_data_set_default_int(settings, kPropImageProfile, 0);    // 0 = Clean Picture / Low-Light (Auto 3DNR)
    obs_data_set_default_int(settings, kPropOnAirKbps, 40000);   // 40 Mbps Studio HQ default (0 Wi-Fi bursts alongside NDI)
    obs_data_set_default_bool(settings, kPropPreviewEco, false); // Full L0+L1+L2 quality always by default!
    obs_data_set_default_int(settings, kPropResolution, 0);      // 1920x1080 (Full HD)
    obs_data_set_default_int(settings, kPropFps, 0);             // 0 = Auto (respects camera's 24..60 fps selection)
    obs_data_set_default_int(settings, kPropSignalLoss, 0);      // Hold Last Clean Frame
    obs_data_set_default_bool(settings, kPropAudioEnable, true);
    obs_data_set_default_int(settings, kPropAudioRouting, 0);    // 0 = Camera Microphone (LVSP) default
    obs_data_set_default_int(settings, kPropStudioStartCh, 1);   // Ch 1–2
    obs_data_set_default_int(settings, kPropMicSyncMs, 45);      // +45 ms Lip-Sync default for ULLC
    obs_data_set_default_bool(settings, kPropAutoAvSync, true);  // Auto A/V Sync Offset from LanVidTallyArb_v1 v3 SHM
    obs_data_set_default_int(settings, kPropSyncDelay, 0);       // Gate M6.1: no multicam alignment delay
    obs_data_set_default_int(settings, kPropCamLens, -1);
    obs_data_set_default_int(settings, kPropCamZoomX100, 100);
    obs_data_set_default_int(settings, kPropCamAfMode, 0);
    obs_data_set_default_int(settings, kPropCamAeLock, -1);
    obs_data_set_default_int(settings, kPropCamEvX10, -32768);

    // Legacy LVSP defaults
    obs_data_set_default_int(settings, kPropMode, 0);
    obs_data_set_default_int(settings, kPropSlot, -1);
    obs_data_set_default_string(settings, kPropPinnedIp, "");
    obs_data_set_default_string(settings, kPropBindIp, "0.0.0.0");
    obs_data_set_default_int(settings, kPropListenPort, 5000);
    obs_data_set_default_bool(settings, kPropEnableDisc, true);
    obs_data_set_default_int(settings, kPropDiscPort, 5099);
    obs_data_set_default_string(settings, kPropDeviceName, "OBS LanVid Source");

    obs_data_set_default_int(settings, kPropPlayoutMode, 1);
    obs_data_set_default_int(settings, kPropPlayoutDelay, 33);
#if defined(__linux__)
    obs_data_set_default_int(settings, kPropPixelFormat, 1);
#else
    obs_data_set_default_int(settings, kPropPixelFormat, 0);
#endif
    obs_data_set_default_int(settings, kPropConcealMode, 1);
    obs_data_set_default_double(settings, kPropFrameTimeout, 25.0);
    obs_data_set_default_int(settings, kPropDecodeThreads, 0);
    obs_data_set_default_double(settings, kPropAudioBufferMs, 12.0);
    obs_data_set_default_bool(settings, kPropOsAudio, false);
    obs_data_set_default_bool(settings, kPropAutoTally, true);
}

void src_update(void* data, obs_data_t* settings) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;

    bool direct_changed = false;
    int mode = 0, slot_idx = -1, conceal = 1, mic_sync_ms = 45, proto = 0, pipe_prof = 0;
    bool auto_av_sync = true;
    double audio_buf_ms = 12.0;
    std::string pinned_ip;
    bool apply_playout = false;
    int playout_delay = 33;
    int playout_mode = 1;

    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        const std::string new_cam_sel = obs_data_get_string(settings, kPropCameraSelect);
        const std::string new_manual_ip = obs_data_get_string(settings, kPropManualIp);
        const int new_proto = int(obs_data_get_int(settings, kPropProtocol));
        const int new_pipe_prof = std::clamp(int(obs_data_get_int(settings, kPropPipelineProfile)), 0, 1);
        const int new_img_profile = std::clamp(int(obs_data_get_int(settings, kPropImageProfile)), 0, 2);
        const uint32_t new_on_air = uint32_t(std::clamp<long long>(obs_data_get_int(settings, kPropOnAirKbps), 3000, 80000));
        const bool new_pvw_eco = obs_data_get_bool(settings, kPropPreviewEco);
        const int new_res = int(obs_data_get_int(settings, kPropResolution));
        int new_fps = int(obs_data_get_int(settings, kPropFps));
        if (new_fps != 0 && new_fps != 24 && new_fps != 25 && new_fps != 30 && new_fps != 50 && new_fps != 60) {
            new_fps = 0;
        }
        mic_sync_ms = std::clamp(int(obs_data_get_int(settings, kPropMicSyncMs)), -100, 150);
        auto_av_sync = obs_data_get_bool(settings, kPropAutoAvSync);
        pipe_prof = new_pipe_prof;

        std::string s_uuid = obs_data_get_string(settings, kPropSavedUuid);
        std::string s_ip = obs_data_get_string(settings, kPropSavedIp);
        std::string s_name = obs_data_get_string(settings, kPropSavedName);
        uint16_t s_port = uint16_t(std::clamp<long long>(obs_data_get_int(settings, kPropSavedLvspPort), 1, 65535));
        bool s_ullc = obs_data_get_bool(settings, kPropSavedHasUllc);
        std::string s_os = obs_data_get_string(settings, kPropSavedOs);

        if (new_cam_sel.rfind("uuid:", 0) == 0) {
            const std::string sel_uuid = new_cam_sel.substr(5);
            for (const auto& c : d->last_discovered) {
                if (c.uuid == sel_uuid) {
                    s_uuid = c.uuid;
                    s_ip = c.ip;
                    s_name = c.name;
                    s_port = c.lvsp_port;
                    s_ullc = c.supports_ullc;
                    s_os = c.os;
                    obs_data_set_string(settings, kPropSavedOs, s_os.c_str());
                    obs_data_set_string(settings, kPropSavedUuid, s_uuid.c_str());
                    obs_data_set_string(settings, kPropSavedIp, s_ip.c_str());
                    obs_data_set_string(settings, kPropSavedName, s_name.c_str());
                    obs_data_set_int(settings, kPropSavedLvspPort, s_port);
                    obs_data_set_bool(settings, kPropSavedHasUllc, s_ullc);
                    break;
                }
            }
            if (s_uuid.empty()) s_uuid = sel_uuid;
        }

        if (new_cam_sel != d->camera_select || new_manual_ip != d->manual_ip ||
            s_uuid != d->saved_uuid || new_proto != d->protocol_codec ||
            new_pipe_prof != d->pipeline_profile ||
            new_img_profile != d->image_profile ||
            new_on_air != d->on_air_kbps || new_pvw_eco != d->preview_eco ||
            new_res != d->ullc_resolution || new_fps != d->ullc_fps) {
            ++d->ullc_cfg_rev;
        }

        d->camera_select = new_cam_sel.empty() ? "auto" : new_cam_sel;
        d->manual_ip = new_manual_ip;
        d->saved_uuid = s_uuid;
        d->saved_ip = s_ip;
        d->saved_name = s_name;
        d->saved_lvsp_port = s_port ? s_port : 5029;
        d->saved_has_ullc = s_ullc;
        d->saved_os = s_os;
        d->protocol_codec = (new_proto == 0 && new_img_profile == 2) ? 2 : new_proto;
        d->pipeline_profile = new_pipe_prof;
        d->image_profile = new_img_profile;
        d->on_air_kbps = new_on_air;
        d->preview_eco = new_pvw_eco;
        d->ullc_resolution = new_res;
        d->ullc_fps = new_fps;
        d->ullc_canvas_w.store((new_res == 1) ? 1280u : 1920u, std::memory_order_relaxed);
        d->ullc_canvas_h.store((new_res == 1) ? 720u : 1080u, std::memory_order_relaxed);
        d->mic_sync_ms = mic_sync_ms;
        d->auto_av_sync = auto_av_sync;
        d->auto_av_sync_atomic.store(auto_av_sync, std::memory_order_relaxed);
        proto = new_proto;

        const int new_cam_lens = int(obs_data_get_int(settings, kPropCamLens));
        const int new_cam_zoom = std::clamp(int(obs_data_get_int(settings, kPropCamZoomX100)), 50, 600);
        const int new_cam_af   = int(obs_data_get_int(settings, kPropCamAfMode));
        const int new_cam_ae   = int(obs_data_get_int(settings, kPropCamAeLock));
        const int new_cam_ev   = int(obs_data_get_int(settings, kPropCamEvX10));
        if (!d->cam_ctrl_initialized) {
            d->cam_ctrl_initialized = true;
            d->cam_lens = new_cam_lens;
            d->cam_zoom_x100 = new_cam_zoom;
            d->cam_af_mode = new_cam_af;
            d->cam_ae_lock = new_cam_ae;
            d->cam_ev_x10 = new_cam_ev;
            if (new_cam_lens >= 0 || new_cam_af > 0 || new_cam_ae >= 0 ||
                (new_cam_ev >= -30 && new_cam_ev <= 30) || new_cam_zoom != 100) {
                ++d->cam_ctrl_rev;
            }
        } else if (new_cam_lens != d->cam_lens || new_cam_zoom != d->cam_zoom_x100 ||
                   new_cam_af != d->cam_af_mode || new_cam_ae != d->cam_ae_lock ||
                   new_cam_ev != d->cam_ev_x10) {
            d->cam_lens = new_cam_lens;
            d->cam_zoom_x100 = new_cam_zoom;
            d->cam_af_mode = new_cam_af;
            d->cam_ae_lock = new_cam_ae;
            d->cam_ev_x10 = new_cam_ev;
            ++d->cam_ctrl_rev;
        }

        const int new_mode = int(obs_data_get_int(settings, kPropMode));
        const std::string new_bind = obs_data_get_string(settings, kPropBindIp);
        const uint16_t new_port = uint16_t(obs_data_get_int(settings, kPropListenPort));
        const bool new_disc = obs_data_get_bool(settings, kPropEnableDisc);
        const uint16_t new_dport = uint16_t(obs_data_get_int(settings, kPropDiscPort));
        const std::string new_dev = obs_data_get_string(settings, kPropDeviceName);
        const int new_pfmt = int(obs_data_get_int(settings, kPropPixelFormat));
        const int new_threads = int(obs_data_get_int(settings, kPropDecodeThreads));
        const double new_timeout = obs_data_get_double(settings, kPropFrameTimeout);
        const bool new_os_aud = obs_data_get_bool(settings, kPropOsAudio);
        playout_delay = std::clamp(int(obs_data_get_int(settings, kPropPlayoutDelay)), 5, 500);
        playout_mode = int(obs_data_get_int(settings, kPropPlayoutMode));

        direct_changed = (new_mode != d->receive_mode || new_bind != d->bind_ip ||
                          new_port != d->listen_port || new_disc != d->enable_discovery ||
                          new_dport != d->discovery_port || new_dev != d->device_name ||
                          new_pfmt != d->pixel_format || new_threads != d->decode_threads ||
                          new_timeout != d->frame_timeout_ms || new_os_aud != d->os_audio);

        d->receive_mode = new_mode;
        d->slot_index = int(obs_data_get_int(settings, kPropSlot));
        d->pinned_ip = obs_data_get_string(settings, kPropPinnedIp);
        d->bind_ip = new_bind;
        d->listen_port = new_port;
        d->enable_discovery = new_disc;
        d->discovery_port = new_dport;
        d->device_name = new_dev;
        d->pixel_format = new_pfmt;
        d->conceal_mode = int(obs_data_get_int(settings, kPropConcealMode));
        d->frame_timeout_ms = new_timeout;
        d->decode_threads = new_threads;
        d->signal_loss_mode = int(obs_data_get_int(settings, kPropSignalLoss));
        d->sync_delay_frames.store(uint32_t(std::clamp<long long>(obs_data_get_int(settings, kPropSyncDelay), 0, 4)),
                                   std::memory_order_relaxed);
        d->audio_enable = obs_data_get_bool(settings, kPropAudioEnable);
        d->audio_enable_atomic.store(d->audio_enable, std::memory_order_relaxed);
        d->audio_routing_bus = int(std::clamp<long long>(obs_data_get_int(settings, kPropAudioRouting), 0, 4));
        d->studio_bus_start_ch = uint32_t(std::clamp<long long>(obs_data_get_int(settings, kPropStudioStartCh), 1, 255));
        d->audio_buffer_ms = obs_data_get_double(settings, kPropAudioBufferMs);
        d->os_audio = new_os_aud;
        d->auto_tally = obs_data_get_bool(settings, kPropAutoTally);
        if (!d->auto_tally && d->tally_state.load(std::memory_order_acquire) == 2u) {
            // Unchecking Auto-sync Tally must not leave the phone stuck ON AIR (red + On-Air bitrate).
            d->tally_state.store(1u, std::memory_order_release);
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
            if (d->ullc_started.load(std::memory_order_acquire)) {
                d->ullc_engine.set_obs_tally_state(1u);
            }
            if (const uint16_t sid = d->active_stream_id.load(std::memory_order_relaxed); sid != 0u) {
                global_color_match_bridge().update_stream_pgm(sid, false);
            }
#endif
            if (const uint16_t lsid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed); lsid != 0u) {
                global_color_match_bridge().update_stream_pgm(lsid, false);
            }
        }

        if (!d->playout_initialized) {
            apply_playout = (playout_delay != 33 || playout_mode != 1);
            d->playout_initialized = true;
        } else {
            apply_playout = (playout_delay != d->last_playout_delay ||
                             playout_mode != d->last_playout_mode ||
                             d->slot_index != d->last_playout_slot);
        }
        d->last_playout_delay = playout_delay;
        d->last_playout_mode = playout_mode;
        d->last_playout_slot = d->slot_index;

        mode = d->receive_mode;
        slot_idx = d->slot_index;
        conceal = d->conceal_mode;
        audio_buf_ms = d->audio_buffer_ms;
        pinned_ip = d->pinned_ip;
    }

    // Apply hardware-accurate OBS audio Lip-Sync offset:
    //   - When Auto A/V Sync Offset is enabled, read effective_video_delay_us from LanVidTallyArb_v1 v3 SHM (0 when stale).
    //   - When disabled, use the manual Camera Mic sync offset slider (-100 .. +150 ms).
    if (d->source) {
        if (auto_av_sync) {
            int64_t auto_ns = 0;
            if (!d->tally_arb_shm.view) {
                (void)lv_tally_arb_open(&d->tally_arb_shm, 0);
            }
            if (d->tally_arb_shm.view) {
                LvTallyArbShm arb_snap{};
                if (lv_tally_arb_read_snapshot(d->tally_arb_shm.view, &arb_snap)) {
                    const uint64_t steady_ns = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count());
                    uint32_t sid = 0u;
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
                    sid = d->active_stream_id.load(std::memory_order_relaxed);
#endif
                    if (sid == 0u) sid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed);
                    const auto dec = compute_auto_av_sync_offset(&arb_snap, sid, steady_ns, true);
                    auto_ns = dec.sync_offset_ns;
                }
            }
            d->last_auto_av_sync_ns.store(auto_ns, std::memory_order_relaxed);
            obs_source_set_sync_offset(d->source, auto_ns);
        } else {
            d->last_auto_av_sync_ns.store(0, std::memory_order_relaxed);
            obs_source_set_sync_offset(d->source, int64_t(mic_sync_ms) * 1'000'000LL);
        }
    }

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    const bool want_ullc = (proto == 0 || proto == 1);
#else
    const bool want_ullc = false;
    (void)proto;
#endif

    if (want_ullc || mode == 0) {
#ifdef OBS_LANVID_HAS_SDK
        stop_direct_rx(d);
#endif
        if (slot_idx >= 0) {
            const uint32_t slot = uint32_t(slot_idx);
            if (!pinned_ip.empty()) global_backend().pin_slot(slot, pinned_ip);
            if (apply_playout) {
                global_backend().set_slot_playout(slot, uint32_t(playout_delay), playout_mode != 0);
            }
            global_backend().set_slot_audio(slot, audio_buf_ms, 1.0f);
            global_backend().set_slot_concealment(slot, ConcealmentMode(conceal));
        }
    } else {
#ifdef OBS_LANVID_HAS_SDK
        if (direct_changed || !d->direct_running.load()) {
            restart_direct_rx(d);
        } else {
            std::lock_guard<std::mutex> lk(d->rx_mu);
            if (d->direct_rx) {
                lv_receiver_set_concealment(d->direct_rx, conceal == 0 ? LV_CONCEALMENT_GRAY
                                                                       : LV_CONCEALMENT_PREV_FRAME);
                lv_receiver_set_audio_target_ms(d->direct_rx, audio_buf_ms);
                lv_receiver_set_pipeline_profile(
                    d->direct_rx, static_cast<uint8_t>(pipe_prof ? LV_PROFILE_BROADCAST_HQ : LV_PROFILE_STAGE_ULL));
            }
        }
#endif
    }

    obs_data_set_string(settings, kPropPhotonEst, build_photon_est_line(d).c_str());
    obs_data_set_string(settings, kPropStatus, build_status_line(d, mode, slot_idx).c_str());
}

void* src_create(obs_data_t* settings, obs_source_t* source) {
    auto* d = new LanVidSourceData();
    d->source = source;
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    d->obs_device_luid = query_obs_d3d11_adapter_luid();
#endif
    {
        std::lock_guard<std::mutex> lk(g_unified_instances_mu);
        g_unified_instances.push_back(d);
    }
    src_update(d, settings);

    d->worker_thread = std::thread([d]() {
#if defined(_WIN32)
        struct TimerResolution {
            TimerResolution() { timeBeginPeriod(1); }
            ~TimerResolution() { timeEndPeriod(1); }
        } timer_resolution;
#endif
        std::vector<uint8_t> frame_buf;
        std::vector<int16_t> audio_pcm(480 * 2);
        uint64_t last_seq = 0;
        int last_slot = -999;
        int cached_auto_slot = 0;
        auto last_auto_scan = std::chrono::steady_clock::now() - std::chrono::seconds(2);
        auto last_live_tp = std::chrono::steady_clock::now() - std::chrono::seconds(5);
        uint32_t standby_tick = 0;
        auto next_standby = std::chrono::steady_clock::now();
        auto last_standby_tally_scan = std::chrono::steady_clock::now() - std::chrono::seconds(2);
        TallyState cached_standby_tally = TallyState::Standby;
        uint64_t audio_ts_ns = 0;
        auto last_auto_sync_poll = std::chrono::steady_clock::now() - std::chrono::seconds(1);

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11) && defined(OBS_LANVID_HAS_SDK)
        LvUllcPcClientHandle* lvsp_client = nullptr;
        uint16_t running_stream_id = 0;
        int running_pipeline_profile = -1;
        std::string resolved_uuid;
        std::string resolved_ip;
        std::string resolved_name;
        uint16_t resolved_lvsp_port = 5029;
        bool resolved_supports_ullc = true;
        bool sent_lvsp_start = false;
        bool prev_was_primary = false;
        uint64_t applied_reconfig_rev = 0;
        uint64_t applied_cam_ctrl_rev = 0;
        uint32_t tel_key = 0xFFFFFFFFu, tel_w = 0u, tel_h = 0u;
        uint64_t tel_last_ns = 0;
        uint64_t tel_pcm_frames = 0;  // 48 kHz camera-microphone frames handed to OBS
        uint64_t tel_mic_seen = 0, tel_mic_seen_ns = 0, tel_mic_gap_ns = 0;  // longest pause between microphone packets
        uint64_t tel_prev_pcm = 0, tel_prev_mic = 0, tel_prev_ic_rx = 0, tel_prev_ic_tx = 0;
        std::string last_cam_sel_key;
        auto last_disc_tp = std::chrono::steady_clock::now() - std::chrono::seconds(5);
        auto last_connect_try = std::chrono::steady_clock::now() - std::chrono::seconds(5);
        uint64_t last_ullc_rx_pkts = 0ull;
        auto last_ullc_rx_tp = std::chrono::steady_clock::now();
        int lvsp_connect_failures = 0;

        auto close_lvsp_and_engine = [&](bool allow_send_stop) {
            d->ullc_engine.notify_lvsp_connected(false);
            if (d->ullc_started.load(std::memory_order_acquire)) {
                const bool was_last = d->ullc_engine.stop_and_check_last_consumer();
                d->ullc_started.store(false, std::memory_order_release);
                if (allow_send_stop && was_last && running_stream_id != 0 &&
                    !resolved_ip.empty() && resolved_lvsp_port > 0) {
                    LV_UllcStopCmd stop_cmd{};
                    stop_cmd.stream_id = running_stream_id;
                    stop_cmd.reason = 0;
                    lv_ullc_pc_client_send_stop_direct(resolved_ip.c_str(), resolved_lvsp_port, &stop_cmd, 400);
                }
            }
            if (lvsp_client) {
                lv_ullc_pc_client_destroy(lvsp_client);
                lvsp_client = nullptr;
            }
            running_stream_id = 0;
            d->active_stream_id.store(0, std::memory_order_relaxed);
            sent_lvsp_start = false;
            prev_was_primary = false;
        };
#endif

        while (!d->stop.load(std::memory_order_acquire)) {
            int mode = 0, slot_cfg = -1, loss_mode = 0, proto = 0, pipe_prof = 0, ullc_res = 0, ullc_fps = 0;
            int audio_route = 0;
            uint32_t studio_start_ch = 1u;
            bool audio_en = true, pvw_eco = true, saved_has_ullc = true, auto_av_sync = true;
            uint32_t on_air_kbps = 35000;
            uint64_t cfg_rev = 0;
            std::string cam_sel, manual_ip, s_uuid, s_ip, s_name;
            uint16_t s_lvsp_port = 5029;
            {
                std::lock_guard<std::mutex> lk(d->cfg_mu);
                mode = d->receive_mode;
                slot_cfg = d->slot_index;
                loss_mode = d->signal_loss_mode;
                audio_en = d->audio_enable;
                audio_route = d->audio_routing_bus;
                studio_start_ch = d->studio_bus_start_ch;
                proto = d->protocol_codec;
                pipe_prof = d->pipeline_profile;
                auto_av_sync = d->auto_av_sync;
                ullc_res = d->ullc_resolution;
                ullc_fps = d->ullc_fps;
                on_air_kbps = d->on_air_kbps;
                pvw_eco = d->preview_eco;
                cfg_rev = d->ullc_cfg_rev;
                cam_sel = d->camera_select;
                manual_ip = d->manual_ip;
                s_uuid = d->saved_uuid;
                s_ip = d->saved_ip;
                s_name = d->saved_name;
                s_lvsp_port = d->saved_lvsp_port;
                saved_has_ullc = d->saved_has_ullc;
            }

            const auto loop_now = std::chrono::steady_clock::now();

            // ARCH-03 Auto A/V Sync Offset: poll LanVidTallyArb_v1 v3 SHM at ~10 Hz and keep OBS sync_offset aligned.
            if (auto_av_sync && d->source && (loop_now - last_auto_sync_poll) >= std::chrono::milliseconds(100)) {
                last_auto_sync_poll = loop_now;
                int64_t target_sync_ns = 0;
                if (!d->tally_arb_shm.view) {
                    (void)lv_tally_arb_open(&d->tally_arb_shm, 0);
                }
                if (d->tally_arb_shm.view) {
                    LvTallyArbShm arb_snap{};
                    if (lv_tally_arb_read_snapshot(d->tally_arb_shm.view, &arb_snap)) {
                        const uint64_t steady_ns = static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(loop_now.time_since_epoch()).count());
                        uint32_t sid = 0u;
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
                        sid = d->active_stream_id.load(std::memory_order_relaxed);
#endif
                        if (sid == 0u) sid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed);
                        const auto dec = compute_auto_av_sync_offset(&arb_snap, sid, steady_ns, true);
                        target_sync_ns = dec.sync_offset_ns;
                    }
                }
                const int64_t prev_ns = d->last_auto_av_sync_ns.load(std::memory_order_relaxed);
                const int64_t diff_ns = (target_sync_ns >= prev_ns) ? (target_sync_ns - prev_ns) : (prev_ns - target_sync_ns);
                if (diff_ns >= 500'000LL || (target_sync_ns == 0 && prev_ns != 0)) {
                    d->last_auto_av_sync_ns.store(target_sync_ns, std::memory_order_relaxed);
                    obs_source_set_sync_offset(d->source, target_sync_ns);
                }
            }

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11) && defined(OBS_LANVID_HAS_SDK)
            const std::string cam_key = cam_sel + "|" + manual_ip + "|" + s_uuid;
            if (cam_key != last_cam_sel_key) {
                last_cam_sel_key = cam_key;
                resolved_uuid.clear();
                resolved_ip.clear();
                resolved_name.clear();
                last_disc_tp = loop_now - std::chrono::seconds(5);
            }

            const bool want_ullc = (proto == 1) || (proto == 0 && (cam_sel != "uuid:" + s_uuid || saved_has_ullc));
            if (want_ullc) {
                // Step 1: Resolve target camera UUID + IP via mDNS/UDP discovery or manual query
                if (cam_sel == "manual") {
                    if (!manual_ip.empty()) {
                        resolved_ip = manual_ip;
                        if (resolved_uuid.empty() && (loop_now - last_disc_tp) >= std::chrono::milliseconds(1500)) {
                            last_disc_tp = loop_now;
                            LV_DiscoveredCamera q{};
                            if (lv_camera_query_ip(manual_ip.c_str(), 5029, &q, 150) == 0 && q.uuid[0]) {
                                resolved_uuid = q.uuid;
                                resolved_name = q.name[0] ? q.name : "";
                                resolved_lvsp_port = q.lvsp_port ? q.lvsp_port : 5029;
                                resolved_supports_ullc = (q.supports_ullc != 0);
                            } else {
                                resolved_uuid = manual_ip;
                                resolved_name = "Camera " + manual_ip;
                                resolved_lvsp_port = 5029;
                                resolved_supports_ullc = true;
                            }
                        }
                    }
                } else if (cam_sel.rfind("uuid:", 0) == 0) {
                    resolved_uuid = cam_sel.substr(5);
                    if (resolved_name.empty() && !s_name.empty()) resolved_name = s_name;
                    if (resolved_ip.empty() && !s_ip.empty()) {
                        resolved_ip = s_ip;
                        resolved_lvsp_port = s_lvsp_port ? s_lvsp_port : 5029;
                        resolved_supports_ullc = saved_has_ullc;
                    }
                    if ((resolved_ip.empty() || (!lvsp_client && d->ullc_started.load() && d->ullc_engine.stats().is_primary)) &&
                        (loop_now - last_disc_tp) >= std::chrono::milliseconds(900)) {
                        last_disc_tp = loop_now;
                        const auto cams = run_lan_camera_discovery(180);
                        for (const auto& c : cams) {
                            if (c.uuid == resolved_uuid) {
                                resolved_ip = c.ip;
                                if (!c.name.empty()) resolved_name = c.name;
                                resolved_lvsp_port = c.lvsp_port;
                                resolved_supports_ullc = c.supports_ullc;
                                break;
                            }
                        }
                    }
                } else {
                    // Auto-select first available ULLC camera on LAN (or re-resolve IP if cleared after DHCP/timeout!)
                    if ((resolved_uuid.empty() || resolved_ip.empty()) &&
                        (loop_now - last_disc_tp) >= std::chrono::milliseconds(800)) {
                        last_disc_tp = loop_now;
                        const auto cams = run_lan_camera_discovery(250);
                        // Atomically claim the first camera not already claimed by another unified source in OBS
                        {
                            std::lock_guard<std::mutex> ilk(g_unified_instances_mu);
                            std::set<uint16_t> claimed_sids;
                            for (LanVidSourceData* other : g_unified_instances) {
                                if (other && other != d) {
                                    const uint16_t osid = other->active_stream_id.load(std::memory_order_relaxed);
                                    if (osid != 0) claimed_sids.insert(osid);
                                }
                            }
                            bool matched_existing = false;
                            if (!resolved_uuid.empty()) {
                                for (const auto& c : cams) {
                                    if (c.uuid == resolved_uuid) {
                                        resolved_ip = c.ip;
                                        if (!c.name.empty()) resolved_name = c.name;
                                        resolved_lvsp_port = c.lvsp_port;
                                        resolved_supports_ullc = c.supports_ullc;
                                        matched_existing = true;
                                        break;
                                    }
                                }
                            }
                            if (!matched_existing && resolved_uuid.empty()) {
                                for (const auto& c : cams) {
                                    if (!c.supports_ullc && proto == 0) continue;
                                    const uint16_t cand_sid = lv_ullc_stream_id_from_uuid(c.uuid.c_str());
                                    if (cand_sid != 0 && claimed_sids.count(cand_sid) == 0) {
                                        d->active_stream_id.store(cand_sid, std::memory_order_relaxed);
                                        resolved_uuid = c.uuid;
                                        resolved_ip = c.ip;
                                        resolved_name = c.name;
                                        resolved_lvsp_port = c.lvsp_port;
                                        resolved_supports_ullc = c.supports_ullc;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }

                if (proto == 0 && (resolved_uuid.empty() || !resolved_supports_ullc)) {
                    // Either still searching for a ULLC camera or camera only speaks LVSP HEVC/H.264 ->
                    // fall through cleanly to LVSP Hub receiver so an active :5006 stream is NEVER blacked out!
                    close_lvsp_and_engine(!resolved_uuid.empty());
                    d->using_ullc_path.store(false, std::memory_order_release);
                } else {
                    d->using_ullc_path.store(true, std::memory_order_release);
                    const uint16_t target_sid = resolved_uuid.empty()
                                                    ? 0u
                                                    : lv_ullc_stream_id_from_uuid(resolved_uuid.c_str());

                    if (target_sid != 0u && (target_sid != running_stream_id || pipe_prof != running_pipeline_profile)) {
                        close_lvsp_and_engine(target_sid != running_stream_id);
                        d->active_stream_id.store(target_sid, std::memory_order_relaxed);
                        ullc::UllcD3d11ReceiverConfig ucfg{};
                        ucfg.stream_id = target_sid;
                        ucfg.listen_port = 0;  // 51220..51235 firewall pool or Secondary SHM attach
                        ucfg.width = (ullc_res == 1) ? 1280u : 1920u;
                        ucfg.visible_height = (ullc_res == 1) ? 720u : 1080u;
                        ucfg.obs_required_luid = d->obs_device_luid;
                        ucfg.is_obs_host = true;
                        ucfg.pipeline_profile = static_cast<uint8_t>(
                            pipe_prof ? LV_PROFILE_BROADCAST_HQ : LV_PROFILE_STAGE_ULL);
                        ucfg.output_fp16_surface = (pipe_prof == LV_PROFILE_BROADCAST_HQ);

                        if (d->ullc_engine.start(ucfg)) {
                            running_stream_id = target_sid;
                            running_pipeline_profile = pipe_prof;
                            d->active_stream_id.store(target_sid, std::memory_order_relaxed);
                            d->ullc_started.store(true, std::memory_order_release);
                            d->ullc_engine.set_obs_tally_state(d->tally_state.load(std::memory_order_relaxed));
                            prev_was_primary = d->ullc_engine.stats().is_primary;
                            sent_lvsp_start = false;
                            applied_reconfig_rev = cfg_rev;
                            blog(LOG_INFO, "[obs-lanvid][ULLC] Bound camera '%s' (%s) -> stream #%u UDP :%u (%s)",
                                 resolved_uuid.c_str(), resolved_ip.c_str(),
                                 unsigned(target_sid),
                                 unsigned(d->ullc_engine.stats().bound_udp_port),
                                 prev_was_primary ? "PRIMARY" : "SECONDARY SHM");
                        } else {
                            d->active_stream_id.store(0, std::memory_order_relaxed);
                            resolved_uuid.clear();
                        }
                    }

                    if (d->ullc_started.load(std::memory_order_acquire)) {
                        if (running_stream_id != 0u) {
                            const std::string disp_name = !resolved_name.empty() ? resolved_name
                                                          : (!s_name.empty() ? s_name : resolved_uuid);
                            const bool is_pgm_now = (d->tally_state.load(std::memory_order_relaxed) >= 2u) ||
                                                    d->active_on_pgm.load(std::memory_order_relaxed);
                            global_color_match_bridge().register_stream(
                                running_stream_id,
                                resolved_ip,
                                resolved_lvsp_port ? resolved_lvsp_port : 5029u,
                                disp_name,
                                is_pgm_now,
                                false);
                        }
                        const auto st = d->ullc_engine.stats();
                        if (!st.is_primary) {
                            // Secondary consumer: Zero-Copy SHM only; NEVER send duplicate LVSP_ULLC_START
                            if (lvsp_client) {
                                lv_ullc_pc_client_destroy(lvsp_client);
                                lvsp_client = nullptr;
                            }
                            sent_lvsp_start = false;
                            prev_was_primary = false;
                        } else {
                            const bool failover_takeover = (!prev_was_primary && st.rx_packets > 0);
                            prev_was_primary = true;

                            if (!lvsp_client && !resolved_ip.empty() && st.bound_udp_port > 0 &&
                                (loop_now - last_connect_try) >= std::chrono::milliseconds(400)) {
                                last_connect_try = loop_now;
                                lvsp_client = lv_ullc_pc_client_create();
                                char routed_ip[48]{};
                                if (lv_ullc_pc_client_connect_and_get_routed_ip(
                                        lvsp_client, resolved_ip.c_str(), resolved_lvsp_port,
                                        routed_ip, sizeof(routed_ip), 450) == 0) {
                                    lvsp_connect_failures = 0;
                                    if (failover_takeover) {
                                        // Zero-reconfig WAIT_ABANDONED takeover: UDP packets are already flowing
                                        // to bound_udp_port; keep passive TCP control socket open for EPOCH_INFO/STOP!
                                        sent_lvsp_start = true;
                                        applied_reconfig_rev = cfg_rev;
                                        blog(LOG_INFO, "[obs-lanvid][ULLC] Seamless Primary failover on UDP :%u (0 LVSP reconfig)",
                                             unsigned(st.bound_udp_port));
                                    } else {
                                        LV_UllcStartCmd scmd{};
                                        scmd.stream_id = running_stream_id;
                                        std::snprintf(scmd.rx_ipv4, sizeof(scmd.rx_ipv4), "%s", routed_ip);
                                        scmd.rx_udp_port = st.bound_udp_port;
                                        scmd.rx_audio_port = global_backend().settings().multicam.base_port;
                                        scmd.rx_intercom_port = global_backend().settings().tally_intercom.bind_port;
                                        scmd.width = (ullc_res == 1) ? 1280u : 1920u;
                                        scmd.height = (ullc_res == 1) ? 720u : 1080u;
                                        scmd.fps = uint32_t(ullc_fps);
                                        scmd.on_air_kbps = on_air_kbps;
                                        scmd.preview_kbps = pvw_eco ? std::min<uint32_t>(on_air_kbps, 12000u) : on_air_kbps;
                                        scmd.auto_tally_bitrate = pvw_eco ? 1u : 0u;
                                        scmd.initial_tally = d->tally_state.load(std::memory_order_relaxed);

                                        LV_UllcStartAck ack{};
                                        if (lv_ullc_pc_client_send_start(lvsp_client, &scmd, &ack, 800) == 0 && ack.status == 0) {
                                            sent_lvsp_start = true;
                                            last_ullc_rx_pkts = st.rx_packets;
                                            last_ullc_rx_tp = loop_now;
                                            d->ullc_engine.notify_lvsp_connected(true);
                                            applied_reconfig_rev = cfg_rev;
                                            if (ack.canonical_ctrl_port != 0u) {
                                                d->ullc_engine.notify_camera_ctrl_port(ack.canonical_ctrl_port);
                                            }
                                            if (ack.epoch_id > 0 || ack.t_hal_p50_us > 0) {
                                                d->ullc_engine.notify_epoch_info(
                                                    ack.epoch_id ? ack.epoch_id : 1u,
                                                    scmd.width, scmd.height,
                                                    ack.thermal_level, ack.t_hal_p50_us);
                                            }
                                            blog(LOG_INFO, "[obs-lanvid][ULLC] LVSP_ULLC_START ACK <- %s (routed=%s:%u, epoch=%u)",
                                                 resolved_ip.c_str(), routed_ip, unsigned(st.bound_udp_port), unsigned(ack.epoch_id));
                                        } else {
                                            lv_ullc_pc_client_destroy(lvsp_client);
                                            lvsp_client = nullptr;
                                        }
                                    }
                                } else {
                                    lv_ullc_pc_client_destroy(lvsp_client);
                                    lvsp_client = nullptr;
                                    // Clear cached IP only after 3 consecutive failures so transient startup hiccups retry fast,
                                    // while real DHCP changes still trigger fresh mDNS/peer lookup!
                                    if (++lvsp_connect_failures >= 3 && cam_sel != "manual") {
                                        lvsp_connect_failures = 0;
                                        resolved_ip.clear();
                                    }
                                }
                            }

                            // Hot bitrate / resolution / FPS reconfigure without restarting ULLC
                            if (lvsp_client && sent_lvsp_start && cfg_rev != applied_reconfig_rev) {
                                LV_UllcReconfigCmd rcmd{};
                                rcmd.stream_id = running_stream_id;
                                rcmd.width = (ullc_res == 1) ? 1280u : 1920u;
                                rcmd.height = (ullc_res == 1) ? 720u : 1080u;
                                rcmd.fps = uint32_t(ullc_fps);
                                rcmd.on_air_kbps = on_air_kbps;
                                rcmd.preview_kbps = pvw_eco ? std::min<uint32_t>(on_air_kbps, 12000u) : on_air_kbps;
                                rcmd.auto_tally_bitrate = pvw_eco ? 1u : 0u;
                                if (lv_ullc_pc_client_send_reconfig(lvsp_client, &rcmd) == 0) {
                                    applied_reconfig_rev = cfg_rev;
                                }
                            }

                            // Drain asynchronous LVSP_ULLC_EPOCH_INFO (lens switch + firewall TX counter + HAL latency)
                            if (lvsp_client) {
                                for (int poll_i = 0; poll_i < 4; ++poll_i) {
                                    LV_UllcEpochInfo ep{};
                                    const int pr = lv_ullc_pc_client_poll_epoch_info(lvsp_client, &ep);
                                    if (pr == 1) {
                                        d->ullc_engine.notify_epoch_info(
                                            ep.epoch_id, ep.width, ep.height, ep.thermal_level, ep.t_hal_p50_us);
                                        uint8_t bat_pct = 255u, bat_chg = 0u;
                                        if (lv_ullc_unpack_battery(ep.reserved, &bat_pct, &bat_chg)) {
                                            d->ullc_engine.notify_battery_status(bat_pct, bat_chg != 0u);
                                        }
                                        d->ullc_engine.notify_lvsp_camera_tx_frames(ep.tx_frames_sent);
                                        d->last_cam_tx_frames.store(ep.tx_frames_sent, std::memory_order_relaxed);
                                        d->cam_thermal_level.store(ep.thermal_level, std::memory_order_relaxed);
                                    } else if (pr < 0) {
                                        lv_ullc_pc_client_destroy(lvsp_client);
                                        lvsp_client = nullptr;
                                        sent_lvsp_start = false;
                                        d->ullc_engine.notify_lvsp_connected(false);
                                        break;
                                    } else {
                                        break;
                                    }
                                }
                                // Drain Studio Auto Camera Match physical ISP/UVC feedback (0x5A)
                                if (lvsp_client) {
                                    for (int cpoll = 0; cpoll < 4; ++cpoll) {
                                        LV_UllcPhysColorTelemetry cst{};
                                        const int cr = lv_ullc_pc_client_poll_phys_color_state(lvsp_client, &cst);
                                        if (cr == 1) {
                                            global_color_match_bridge().publish_lvsp_phys_state(
                                                cst.stream_id ? cst.stream_id : running_stream_id,
                                                cst.phys_caps_mask, cst.limit_flags,
                                                cst.studio_match_role, cst.antibanding_50hz,
                                                cst.applied_ev_x100, cst.applied_wb_kelvin, cst.applied_wb_tint,
                                                cst.min_ev_x100, cst.max_ev_x100, cst.applied_ctrl_seq);
                                        } else {
                                            break;
                                        }
                                    }
                                }
                            }

                            // Auto-recover if the phone app restarted/reinstalled while OBS stayed open:
                            // if 0 UDP packets arrived for > 10.0 s after LVSP_ULLC_START, reconnect :5029 and re-start!
                            if (sent_lvsp_start) {
                                if (st.rx_packets != last_ullc_rx_pkts) {
                                    last_ullc_rx_pkts = st.rx_packets;
                                    last_ullc_rx_tp = loop_now;
                                } else if ((loop_now - last_ullc_rx_tp) >= std::chrono::milliseconds(10000)) {
                                    last_ullc_rx_tp = loop_now;
                                    if (lvsp_client) {
                                        lv_ullc_pc_client_destroy(lvsp_client);
                                        lvsp_client = nullptr;
                                    }
                                    sent_lvsp_start = false;
                                    d->ullc_engine.notify_lvsp_connected(false);
                                }
                            }
                        }

                        // Studio Remote Camera Control (works in both Primary and Secondary Zero-Copy modes!)
                        uint64_t want_cam_rev = 0;
                        LV_UllcCameraCtrlCmd ccmd{};
                        lv_ullc_camera_ctrl_init(&ccmd);
                        bool has_cam_cmd = false;
                        {
                            std::lock_guard<std::mutex> lk(d->cfg_mu);
                            want_cam_rev = d->cam_ctrl_rev;
                            if (want_cam_rev != applied_cam_ctrl_rev && !resolved_ip.empty() && running_stream_id != 0) {
                                ccmd.stream_id = running_stream_id;
                                ccmd.ctrl_seq  = ++d->cam_ctrl_seq;
                                if (d->cam_reset_pending) {
                                    ccmd.flags = LV_ULLC_CAM_FLAG_RESET_AUTO;
                                    d->cam_reset_pending = false;
                                } else {
                                    const bool lens_changed = (d->cam_lens != d->cam_last_sent_lens);
                                    const bool zoom_changed = (d->cam_zoom_x100 != d->cam_last_sent_zoom);
                                    if (lens_changed && d->cam_lens >= 0 && d->cam_lens <= 3) {
                                        ccmd.lens = uint8_t(d->cam_lens);
                                    }
                                    if (zoom_changed && d->cam_zoom_x100 >= 50 && d->cam_zoom_x100 <= 600) {
                                        ccmd.zoom_x100 = uint16_t(d->cam_zoom_x100);
                                    }
                                    d->cam_last_sent_lens = d->cam_lens;
                                    d->cam_last_sent_zoom = d->cam_zoom_x100;
                                    if (d->cam_af_mode >= 1 && d->cam_af_mode <= 2) {
                                        ccmd.af_mode = uint8_t(d->cam_af_mode);
                                    }
                                    if (d->cam_ae_lock == 0 || d->cam_ae_lock == 1) {
                                        ccmd.ae_lock = uint8_t(d->cam_ae_lock);
                                    }
                                    if (d->cam_ev_x10 >= -30 && d->cam_ev_x10 <= 30) {
                                        ccmd.ev_x10 = int16_t(d->cam_ev_x10);
                                    }
                                }
                                has_cam_cmd = true;
                            }
                        }
                        if (has_cam_cmd) {
                            int crc = -1;
                            if (lvsp_client && sent_lvsp_start) {
                                crc = lv_ullc_pc_client_send_camera_ctrl(lvsp_client, &ccmd);
                            }
                            if (crc != 0) {
                                crc = lv_ullc_pc_client_send_camera_ctrl_direct(
                                    resolved_ip.c_str(), resolved_lvsp_port ? resolved_lvsp_port : 5029u, &ccmd, 250);
                            }
                            if (crc == 0) {
                                applied_cam_ctrl_rev = want_cam_rev;
                            }
                        }

                        // Field telemetry in the OBS log: role / tally / epoch / size changes and a 10 s summary.
                        const auto ts = d->ullc_engine.stats();
                        const uint32_t tel_now_key = (ts.is_primary ? 1u : 0u) | (uint32_t(ts.effective_tally) << 1u) |
                                                     (uint32_t(ts.epoch_id) << 8u) | (uint32_t(ts.firewall_or_isolation_blocked) << 16u);
                        if (tel_now_key != tel_key || ts.frame_width != tel_w || ts.frame_height != tel_h) {
                            blog(LOG_INFO, "[obs-lanvid][ULLC] #%u %s :%u tally=%s epoch=%u %ux%u ring_gen=%u consumers=%u%s",
                                 unsigned(running_stream_id), ts.is_primary ? "Primary" : "Secondary",
                                 unsigned(ts.bound_udp_port), ts.effective_tally ? "ON_AIR" : "PREVIEW",
                                 unsigned(ts.epoch_id), ts.frame_width, ts.frame_height, ts.ring_generation,
                                 ts.active_consumers, ts.firewall_or_isolation_blocked ? " UDP_BLOCKED" : "");
                            tel_key = tel_now_key;
                            tel_w = ts.frame_width;
                            tel_h = ts.frame_height;
                        }
                        const uint64_t tel_now_ns = obs_now_ns();
                        if (tel_now_ns - tel_last_ns >= 10'000'000'000ULL) {
                            blog(LOG_INFO, "[obs-lanvid][ULLC] #%u stats: %.2f fps, %.1f Mbps, QDel P99 %.2f ms, GPU %.0f us, "
                                           "rANS %.0f us, clean %u/%u, FEC rec %llu, frames %llu (partial %llu, anchors %llu), urgent C(t) %llu, "
                                           "takeovers %u, align %u fr",
                                 unsigned(running_stream_id), ts.measured_fps, ts.wire_mbps, ts.qdel_p99_ms,
                                 ts.last_gpu_recon_us, ts.last_rans_dec_us, ts.last_clean_sbs, ts.total_sbs,
                                 static_cast<unsigned long long>(ts.fec_recovered_pkts),
                                 static_cast<unsigned long long>(ts.frames_reconstructed),
                                 static_cast<unsigned long long>(ts.frames_partial),
                                 static_cast<unsigned long long>(ts.anchors_received),
                                 static_cast<unsigned long long>(ts.urgent_tally_c_sent), ts.takeover_events,
                                 unsigned(d->sync_delay_frames.load(std::memory_order_relaxed)));
                            // Same window, the two side channels of the LVSP session: camera microphone (hub port) and
                            // intercom voice (Tally port). (+N) = since the previous line.
                            int mic_slot = -1;
                            uint64_t mic_pkts = 0;
                            double mic_buf_ms = 0.0;
                            float mic_peak = -120.0f;
                            for (const auto& s : global_backend().multicam_slots()) {
                                if (resolved_ip.empty() || !s.bound || s.sender_ip != resolved_ip) continue;
                                mic_slot = s.index;
                                mic_pkts = s.audio_packets;
                                mic_buf_ms = s.audio_buffer_ms;
                                mic_peak = s.audio_peak_dbfs;
                                break;
                            }
                            bool ic_found = false, ic_op_speaking = false;
                            uint64_t ic_rx = 0, ic_tx = 0;
                            for (const auto& c : global_backend().tally_cameras()) {
                                if (resolved_ip.empty() || !c.connected || c.address.rfind(resolved_ip + ":", 0) != 0) continue;
                                ic_found = true;
                                ic_rx = c.intercom_rx_pkts;
                                ic_tx = c.intercom_tx_pkts;
                                ic_op_speaking = c.operator_speaking;
                                break;
                            }
                            const auto ic = global_backend().intercom_live_state();
                            const auto delta = [](uint64_t now, uint64_t& prev) {
                                const uint64_t dv = now >= prev ? now - prev : now;  // a counter restart counts from zero
                                prev = now;
                                return static_cast<unsigned long long>(dv);
                            };
                            const unsigned long long d_mic = delta(mic_pkts, tel_prev_mic);
                            const unsigned long long d_pcm = delta(tel_pcm_frames, tel_prev_pcm);
                            const unsigned long long d_rx = delta(ic_rx, tel_prev_ic_rx);
                            const unsigned long long d_tx = delta(ic_tx, tel_prev_ic_tx);
                            blog(LOG_INFO, "[obs-lanvid][ULLC] #%u LVSP audio: mic slot %d pkts %llu (+%llu), PCM to OBS %.2f s (+%.2f), "
                                           "gap max %.0f ms, buffer %.0f ms, peak %.1f dBFS | intercom :%u %s rx %llu (+%llu) tx %llu (+%llu)%s%s",
                                 unsigned(running_stream_id), mic_slot, static_cast<unsigned long long>(mic_pkts), d_mic,
                                 double(tel_pcm_frames) / 48000.0, double(d_pcm) / 48000.0, double(tel_mic_gap_ns) * 1e-6, mic_buf_ms, double(mic_peak),
                                 unsigned(ic.bound_port), ic_found ? "camera linked" : "no camera link",
                                 static_cast<unsigned long long>(ic_rx), d_rx, static_cast<unsigned long long>(ic_tx), d_tx,
                                 ic_op_speaking ? " OPERATOR" : "", ic.director_speaking ? " DIRECTOR" : "");
                            tel_mic_gap_ns = 0;
                            tel_last_ns = tel_now_ns;
                        }
                    }

                    // Drain either Studio SHM Bus (CrossLink ULAC-256 Tap / BroadcastDAW ChronoAV / Legacy 64) OR camera microphone (:5006)
                    if (audio_en && audio_route > 0) {
                        const StudioAudioBusMode smode = static_cast<StudioAudioBusMode>(audio_route - 1);
                        const uint32_t first_ch = studio_start_ch > 0u ? (studio_start_ch - 1u) : 0u;
                        const int64_t steady_ns = static_cast<int64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(loop_now.time_since_epoch()).count());
                        if (d->ullc_started.load(std::memory_order_relaxed)) {
                            const auto ust = d->ullc_engine.stats();
                            const double lip_ms = ust.estimated_photon_to_obs_ms > 1.0 ? ust.estimated_photon_to_obs_ms : 59.0;
                            const double align_ms = double(d->sync_delay_frames.load(std::memory_order_relaxed)) * (1000.0 / 60.0);
                            d->studio_audio_reader.publish_video_latency_feedback(
                                static_cast<int64_t>((lip_ms + align_ms) * 1e6),
                                static_cast<int64_t>(obs_now_ns()),
                                running_stream_id,
                                steady_ns);
                        }
                        float shm_l[480]{}, shm_r[480]{};
                        float* planes[2] = { shm_l, shm_r };
                        for (int chunk = 0; chunk < 4; ++chunk) {
                            const uint32_t got_shm = d->studio_audio_reader.read_planar_f32(smode, first_ch, 2u, planes, 480u, steady_ns);
                            if (got_shm == 0u) break;
                            tel_pcm_frames += got_shm;
                            const uint32_t sr = d->studio_audio_reader.status().sample_rate > 0u
                                                    ? d->studio_audio_reader.status().sample_rate : 48000u;
                            const uint64_t cur_ns = obs_now_ns();
                            const int64_t drift_ns = (audio_ts_ns == 0) ? 0 : int64_t(cur_ns) - int64_t(audio_ts_ns);
                            if (audio_ts_ns == 0 || drift_ns > 100'000'000LL || drift_ns < -100'000'000LL) {
                                audio_ts_ns = cur_ns;
                            }
                            obs_source_audio a{};
                            a.data[0] = reinterpret_cast<const uint8_t*>(shm_l);
                            a.data[1] = reinterpret_cast<const uint8_t*>(shm_r);
                            a.frames = got_shm;
                            a.samples_per_sec = sr;
                            a.speakers = SPEAKERS_STEREO;
                            a.format = AUDIO_FORMAT_FLOAT_PLANAR;
                            a.timestamp = audio_ts_ns;
                            obs_source_output_audio(d->source, &a);
                            audio_ts_ns += (uint64_t(got_shm) * 1'000'000'000ull) / uint64_t(sr);
                        }
                        const auto ast = d->studio_audio_reader.status();
                        d->ullc_engine.notify_audio_levels(std::max(ast.peak_dbfs_l, ast.peak_dbfs_r),
                                                           std::min(ast.peak_dbfs_l, ast.peak_dbfs_r));
                    } else if (audio_en) {
                        int audio_slot = -1;
                        const auto cam_slots = global_backend().multicam_slots();
                        for (const auto& s : cam_slots) {
                            if (!resolved_ip.empty() && s.bound && s.sender_ip == resolved_ip) {
                                audio_slot = s.index;
                                if (s.audio_packets != tel_mic_seen) {
                                    const uint64_t seen_ns = obs_now_ns();
                                    if (tel_mic_seen_ns != 0 && s.audio_packets > tel_mic_seen)
                                        tel_mic_gap_ns = std::max(tel_mic_gap_ns, seen_ns - tel_mic_seen_ns);
                                    tel_mic_seen = s.audio_packets;
                                    tel_mic_seen_ns = seen_ns;
                                }
                                break;
                            }
                        }
                        if (audio_slot < 0 && slot_cfg >= 0) audio_slot = slot_cfg;
                        if (audio_slot >= 0) {
                            float chunk_peak = 0.0f;
                            double chunk_sq_sum = 0.0;
                            size_t chunk_samples = 0u;
                            for (int chunk = 0; chunk < 4; ++chunk) {
                                const int got_audio = global_backend().pop_multicam_audio_pcm16(
                                    uint32_t(audio_slot), audio_pcm.data(), 480);
                                if (got_audio <= 0) break;
                                tel_pcm_frames += uint64_t(got_audio);
                                const size_t nsamp = size_t(got_audio) * 2u;
                                for (size_t si = 0; si < nsamp; ++si) {
                                    const float s = float(audio_pcm[si]) * (1.0f / 32768.0f);
                                    const float a = std::fabs(s);
                                    if (a > chunk_peak) chunk_peak = a;
                                    chunk_sq_sum += double(s) * double(s);
                                }
                                chunk_samples += nsamp;
                                const uint64_t cur_ns = obs_now_ns();
                                const int64_t drift_ns = (audio_ts_ns == 0) ? 0 : int64_t(cur_ns) - int64_t(audio_ts_ns);
                                if (audio_ts_ns == 0 || drift_ns > 100'000'000LL || drift_ns < -100'000'000LL) {
                                    audio_ts_ns = cur_ns;
                                }
                                obs_source_audio a{};
                                a.data[0] = reinterpret_cast<const uint8_t*>(audio_pcm.data());
                                a.frames = uint32_t(got_audio);
                                a.samples_per_sec = 48000;
                                a.speakers = SPEAKERS_STEREO;
                                a.format = AUDIO_FORMAT_16BIT;
                                a.timestamp = audio_ts_ns;
                                obs_source_output_audio(d->source, &a);
                                audio_ts_ns += (uint64_t(got_audio) * 1'000'000'000ull) / 48000ull;
                            }
                            if (chunk_samples > 0u) {
                                const float peak_db = (chunk_peak > 1e-6f) ? (20.0f * std::log10(chunk_peak)) : -120.0f;
                                const float rms = float(std::sqrt(chunk_sq_sum / double(chunk_samples)));
                                const float rms_db = (rms > 1e-6f) ? (20.0f * std::log10(rms)) : -120.0f;
                                d->ullc_engine.notify_audio_levels(peak_db, rms_db);
                            }
                        }
                    }

                    if (loss_mode == 1) {
                        const uint64_t last_ns = d->last_live_frame_ns.load(std::memory_order_relaxed);
                        const auto ullc_now = std::chrono::steady_clock::now();
                        if ((last_ns == 0 || (obs_now_ns() - last_ns) > 1'500'000'000ULL) && ullc_now >= next_standby) {
                            const int cw = int(d->ullc_canvas_w.load(std::memory_order_relaxed));
                            const int ch = int(d->ullc_canvas_h.load(std::memory_order_relaxed));
                            const uint8_t tval = d->tally_state.load(std::memory_order_relaxed);
                            const TallyState ts = (tval == 2u) ? TallyState::Program
                                                               : (tval == 1u ? TallyState::Preview : TallyState::Standby);
                            render_standby_card_bgra(frame_buf, cw, ch, 0, ts, standby_tick++);
                            stage_cpu_video_frame(d, frame_buf.data(), uint32_t(cw * 4), uint32_t(cw), uint32_t(ch), false, false);
                            next_standby = ullc_now + std::chrono::milliseconds(100);
                        }
                    }

                    std::this_thread::sleep_for(std::chrono::milliseconds(audio_en ? 4 : 15));
                    continue;
                }
            } else {
                close_lvsp_and_engine(true);
                d->using_ullc_path.store(false, std::memory_order_release);
            }
#else
            (void)proto; (void)ullc_res; (void)ullc_fps; (void)on_air_kbps; (void)pvw_eco; (void)cfg_rev;
            (void)cam_sel; (void)manual_ip; (void)s_uuid; (void)s_ip; (void)s_lvsp_port; (void)saved_has_ullc;
            d->using_ullc_path.store(false, std::memory_order_relaxed);
#endif

            // ---- LVSP HEVC / H.264 / LVC Multi-Cam & Direct UDP path ----
            if (mode == 1) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }

            int active_slot = slot_cfg;
            if (active_slot < 0) {
                if ((loop_now - last_auto_scan) >= std::chrono::milliseconds(500)) {
                    last_auto_scan = loop_now;
                    const auto cam_slots = global_backend().multicam_slots();
                    int found = cached_auto_slot;
                    bool current_still_live = false;
                    for (const auto& s : cam_slots) {
                        if (s.index == cached_auto_slot && s.streaming) {
                            current_still_live = true;
                            break;
                        }
                    }
                    if (!current_still_live) {
                        found = 0;
                        for (const auto& s : cam_slots) {
                            if (s.streaming) {
                                found = s.index;
                                break;
                            }
                        }
                    }
                    cached_auto_slot = found;
                }
                active_slot = cached_auto_slot;
            }
            if (active_slot != last_slot) {
                last_slot = active_slot;
                last_seq = 0;
                audio_ts_ns = 0;
            }
            d->resolved_active_slot.store(std::max(0, active_slot), std::memory_order_relaxed);

            int w = 0, h = 0;
            const bool got_frame = global_backend().acquire_multicam_frame_bgra(
                uint32_t(std::max(0, active_slot)), frame_buf, w, h, last_seq);

            if (got_frame && w > 0 && h > 0) {
                const uint32_t uslot = uint32_t(std::max(0, active_slot));
                uint16_t msid = uint16_t(40000u + (uslot & 0x0FFFu));
                std::string m_ip;
                std::string m_label = "LVSP CAM " + std::to_string(uslot + 1u);
                if ((last_seq % 30ull) == 1ull || d->active_cpu_lvsp_sid.load(std::memory_order_relaxed) == 0u) {
                    const auto cam_slots = global_backend().multicam_slots();
                    if (uslot < cam_slots.size()) {
                        m_ip = cam_slots[uslot].sender_ip;
                        if (!cam_slots[uslot].label.empty()) m_label = cam_slots[uslot].label;
                    }
#ifdef OBS_LANVID_HAS_SDK
                    if (!m_ip.empty()) {
                        const std::string key = "lvsp-hub:" + m_ip;
                        const uint16_t hsid = lv_ullc_stream_id_from_uuid(key.c_str());
                        if (hsid != 0u) msid = hsid;
                    }
#endif
                    d->active_cpu_lvsp_sid.store(msid, std::memory_order_relaxed);
                    const bool is_pgm_now = (d->tally_state.load(std::memory_order_relaxed) >= 2u) ||
                                            d->active_on_pgm.load(std::memory_order_relaxed);
                    global_color_match_bridge().register_stream(msid, m_ip, 0, m_label, is_pgm_now, true);
                }
                stage_cpu_video_frame(d, frame_buf.data(), uint32_t(w * 4), uint32_t(w), uint32_t(h), false, true);
                last_live_tp = std::chrono::steady_clock::now();
            }

            if (audio_en && audio_route > 0) {
                const StudioAudioBusMode smode = static_cast<StudioAudioBusMode>(audio_route - 1);
                const uint32_t first_ch = studio_start_ch > 0u ? (studio_start_ch - 1u) : 0u;
                const int64_t steady_ns = static_cast<int64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(loop_now.time_since_epoch()).count());
                float shm_l[480]{}, shm_r[480]{};
                float* planes[2] = { shm_l, shm_r };
                for (int chunk = 0; chunk < 4; ++chunk) {
                    const uint32_t got_shm = d->studio_audio_reader.read_planar_f32(smode, first_ch, 2u, planes, 480u, steady_ns);
                    if (got_shm == 0u) break;
                    const uint32_t sr = d->studio_audio_reader.status().sample_rate > 0u
                                            ? d->studio_audio_reader.status().sample_rate : 48000u;
                    const uint64_t cur_ns = obs_now_ns();
                    const int64_t drift_ns = (audio_ts_ns == 0) ? 0 : int64_t(cur_ns) - int64_t(audio_ts_ns);
                    if (audio_ts_ns == 0 || drift_ns > 100'000'000LL || drift_ns < -100'000'000LL) {
                        audio_ts_ns = cur_ns;
                    }
                    obs_source_audio a{};
                    a.data[0] = reinterpret_cast<const uint8_t*>(shm_l);
                    a.data[1] = reinterpret_cast<const uint8_t*>(shm_r);
                    a.frames = got_shm;
                    a.samples_per_sec = sr;
                    a.speakers = SPEAKERS_STEREO;
                    a.format = AUDIO_FORMAT_FLOAT_PLANAR;
                    a.timestamp = audio_ts_ns;
                    obs_source_output_audio(d->source, &a);
                    audio_ts_ns += (uint64_t(got_shm) * 1'000'000'000ull) / uint64_t(sr);
                }
            } else if (audio_en) {
                for (int chunk = 0; chunk < 4; ++chunk) {
                    const int got_audio = global_backend().pop_multicam_audio_pcm16(
                        uint32_t(std::max(0, active_slot)), audio_pcm.data(), 480);
                    if (got_audio <= 0) break;
                    const uint64_t cur_ns = obs_now_ns();
                    const int64_t drift_ns = (audio_ts_ns == 0) ? 0 : int64_t(cur_ns) - int64_t(audio_ts_ns);
                    if (audio_ts_ns == 0 || drift_ns > 100'000'000LL || drift_ns < -100'000'000LL) {
                        audio_ts_ns = cur_ns;
                    }
                    obs_source_audio a{};
                    a.data[0] = reinterpret_cast<const uint8_t*>(audio_pcm.data());
                    a.frames = uint32_t(got_audio);
                    a.samples_per_sec = 48000;
                    a.speakers = SPEAKERS_STEREO;
                    a.format = AUDIO_FORMAT_16BIT;
                    a.timestamp = audio_ts_ns;
                    obs_source_output_audio(d->source, &a);
                    audio_ts_ns += (uint64_t(got_audio) * 1'000'000'000ull) / 48000ull;
                }
            }

            const auto now = std::chrono::steady_clock::now();
            const bool recently_live = (now - last_live_tp) <= std::chrono::milliseconds(1500);
            if (!got_frame && !recently_live) {
                audio_ts_ns = 0;
                if (loss_mode == 1 && now >= next_standby) {
                    if ((now - last_standby_tally_scan) >= std::chrono::milliseconds(500)) {
                        last_standby_tally_scan = now;
                        const auto cam_slots = global_backend().multicam_slots();
                        const int sidx = std::max(0, active_slot);
                        cached_standby_tally =
                            (sidx < int(cam_slots.size())) ? cam_slots[size_t(sidx)].tally : TallyState::Standby;
                    }
                    constexpr int kW = 1280, kH = 720;
                    render_standby_card_bgra(frame_buf, kW, kH, active_slot, cached_standby_tally, standby_tick++);
                    stage_cpu_video_frame(d, frame_buf.data(), uint32_t(kW * 4), uint32_t(kW), uint32_t(kH), false, false);
                    next_standby = now + std::chrono::milliseconds(100);
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(recently_live ? 1 : 16));
        }

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11) && defined(OBS_LANVID_HAS_SDK)
        close_lvsp_and_engine(true);
#endif
    });
    return d;
}

void src_destroy(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;
    {
        std::lock_guard<std::mutex> lk(g_unified_instances_mu);
        g_unified_instances.erase(
            std::remove(g_unified_instances.begin(), g_unified_instances.end(), d),
            g_unified_instances.end());
    }
    d->stop.store(true, std::memory_order_release);
    if (d->worker_thread.joinable()) d->worker_thread.join();
#ifdef OBS_LANVID_HAS_SDK
    stop_direct_rx(d);
#endif
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    d->ullc_engine.stop();
    lv_chronosync_close(&d->csync_shm);
#endif
    lv_tally_arb_close(&d->tally_arb_shm);
    obs_enter_graphics();
    destroy_cpu_dyn_tex_gs(d);
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    destroy_cached_shared_textures_gs(d);
#endif
    obs_leave_graphics();
    delete d;
}

uint32_t src_get_width(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    return d ? d->cur_width.load(std::memory_order_relaxed) : 1920u;
}

uint32_t src_get_height(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    return d ? d->cur_height.load(std::memory_order_relaxed) : 1080u;
}

void src_activate(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;
    d->active_on_pgm.store(true, std::memory_order_release);
    bool auto_t = true;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        auto_t = d->auto_tally;
    }
    if (auto_t) {
        d->tally_state.store(2u, std::memory_order_release);
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
        if (d->ullc_started.load(std::memory_order_acquire)) {
            d->ullc_engine.set_obs_tally_state(2u);
        }
        if (const uint16_t sid = d->active_stream_id.load(std::memory_order_relaxed); sid != 0u) {
            global_color_match_bridge().update_stream_pgm(sid, true);
        }
#endif
        if (const uint16_t lsid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed); lsid != 0u) {
            global_color_match_bridge().update_stream_pgm(lsid, true);
        }
    }
}

void src_deactivate(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;
    d->active_on_pgm.store(false, std::memory_order_release);
    bool auto_t = true;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        auto_t = d->auto_tally;
    }
    if (auto_t && d->tally_state.load(std::memory_order_acquire) == 2u) {
        d->tally_state.store(1u, std::memory_order_release);
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
        if (d->ullc_started.load(std::memory_order_acquire)) {
            d->ullc_engine.set_obs_tally_state(1u);
        }
        if (const uint16_t sid = d->active_stream_id.load(std::memory_order_relaxed); sid != 0u) {
            global_color_match_bridge().update_stream_pgm(sid, false);
        }
#endif
        if (const uint16_t lsid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed); lsid != 0u) {
            global_color_match_bridge().update_stream_pgm(lsid, false);
        }
    }
}

enum gs_color_space src_get_color_space(void* data, size_t /*count*/,
                                        const enum gs_color_space* /*preferred_spaces*/) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (d && d->using_ullc_path.load(std::memory_order_relaxed) &&
        d->current_kmt_is_fp16.load(std::memory_order_relaxed)) {
        return GS_CS_SRGB_16F;
    }
    return GS_CS_SRGB;
}

void src_video_render(void* data, gs_effect_t* effect) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;
    gs_effect_t* draw_effect = effect ? effect : obs_get_base_effect(OBS_EFFECT_DEFAULT);
    if (!draw_effect) return;

    int loss_mode = 0;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        loss_mode = d->signal_loss_mode;
    }

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
    if (d->using_ullc_path.load(std::memory_order_acquire)) {
        ullc::UllcSharedGpuSlot slot_desc{};
        bool acquired_slot = false;
        if (d->ullc_started.load(std::memory_order_acquire)) {
            const uint32_t manual_delay = d->sync_delay_frames.load(std::memory_order_relaxed);
            uint64_t target_horizon_qpc_ns = 0ull;
            if (manual_delay == 0u) {
                if (!d->csync_shm.view) {
                    (void)lv_chronosync_open(&d->csync_shm, 0);
                }
                if (d->csync_shm.view) {
                    LvChronoSyncShm cs_snap{};
                    if (lv_chronosync_read_snapshot(d->csync_shm.view, &cs_snap) &&
                        cs_snap.sync_mode == LV_CHRONOSYNC_MODE_GENLOCK) {
                        const uint64_t now_qpc = static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
                        const uint64_t h_ns = lv_chronosync_effective_horizon_ns(&cs_snap, now_qpc);
                        if (h_ns > 0ull && now_qpc > h_ns) {
                            target_horizon_qpc_ns = now_qpc - h_ns;
                        }
                    }
                }
            }
            if (target_horizon_qpc_ns > 0ull) {
                acquired_slot = d->ullc_engine.acquire_shared_frame_for_horizon(
                    d->ullc_last_seq, target_horizon_qpc_ns, slot_desc);
            } else {
                acquired_slot = d->ullc_engine.acquire_shared_frame_delayed(
                    d->ullc_last_seq, manual_delay, slot_desc);
            }
        }
        if (acquired_slot &&
            slot_desc.dxgi_shared_handle != 0 && slot_desc.width > 0 && slot_desc.height > 0) {
            const uint16_t slot_ring_gen = static_cast<uint16_t>((slot_desc.flags >> 16u) & 0xFFFFu);
            if (slot_ring_gen != 0u && slot_ring_gen != d->opened_ring_gen) {
                destroy_cached_shared_textures_gs(d);
                d->opened_ring_gen = slot_ring_gen;
            }
            d->ullc_last_seq = slot_desc.frame_seq;
            // Keep logical OBS source dimensions locked to configured ULLC canvas (1920x1080 or 1280x720) so a
            // thermal 720p step smoothly scales to 16:9 full-canvas instead of shrinking into the top-left corner!
            d->cur_width.store(d->ullc_canvas_w.load(std::memory_order_relaxed), std::memory_order_relaxed);
            d->cur_height.store(d->ullc_canvas_h.load(std::memory_order_relaxed), std::memory_order_relaxed);
            d->last_live_frame_ns.store(obs_now_ns(), std::memory_order_relaxed);
            d->current_kmt_pixel_format.store(slot_desc.kmt_pixel_format, std::memory_order_relaxed);
            d->current_kmt_dxgi_format.store(slot_desc.dxgi_format, std::memory_order_relaxed);
            d->current_kmt_tex = resolve_or_open_kmt_texture_gs(
                d, static_cast<uint32_t>(slot_desc.dxgi_shared_handle));
        }

        const uint64_t last_ns = d->last_live_frame_ns.load(std::memory_order_relaxed);
        if (loss_mode == 2 && (last_ns == 0 || (obs_now_ns() - last_ns) > 500'000'000ULL)) {
            return;  // Transparent black screen on signal loss > 500 ms
        }

        const bool show_ullc_standby = (loss_mode == 1 && (last_ns == 0 || (obs_now_ns() - last_ns) > 1'500'000'000ULL));
        if (!show_ullc_standby) {
            gs_texture_t* tex = d->current_kmt_tex;
            if (!tex) return;

            const uint32_t cx = d->ullc_canvas_w.load(std::memory_order_relaxed);
            const uint32_t cy = d->ullc_canvas_h.load(std::memory_order_relaxed);
            d->cur_width.store(cx, std::memory_order_relaxed);
            d->cur_height.store(cy, std::memory_order_relaxed);

            const enum gs_color_format tex_fmt = gs_texture_get_color_format(tex);
            const bool has_srgb_decomp = (gs_effect_get_technique(draw_effect, "DrawSrgbDecompress") != nullptr);
            const KmtRenderPlan plan = plan_kmt_render(
                d->current_kmt_pixel_format.load(std::memory_order_relaxed),
                d->current_kmt_dxgi_format.load(std::memory_order_relaxed),
                tex_fmt == GS_RGBA16F,
                tex_fmt == GS_BGRA,
                has_srgb_decomp);
            d->current_kmt_is_fp16.store(plan.use_fp16_color_space, std::memory_order_relaxed);

            const bool previous = gs_framebuffer_srgb_enabled();
            gs_enable_framebuffer_srgb(plan.enable_framebuffer_srgb);

            gs_blend_state_push();
            gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

            gs_eparam_t* const image = gs_effect_get_param_by_name(draw_effect, "image");
            if (plan.use_srgb_srv) {
                gs_effect_set_texture_srgb(image, tex);
            } else {
                gs_effect_set_texture(image, tex);
            }
            while (gs_effect_loop(draw_effect, plan.technique_name)) {
                gs_draw_sprite(tex, 0, cx, cy);
            }

            gs_blend_state_pop();
            gs_enable_framebuffer_srgb(previous);
            return;
        }
    }
#endif

    // CPU-staged LVSP HEVC / H.264 / Standby path
    const uint64_t avail_seq = d->cpu_frame_seq.load(std::memory_order_acquire);
    if (avail_seq != d->uploaded_cpu_seq) {
        std::lock_guard<std::mutex> lk(d->cpu_frame_mu);
        if (d->cpu_bgra_w > 0 && d->cpu_bgra_h > 0 && !d->cpu_bgra_buf.empty()) {
            if (!d->cpu_dyn_tex || d->cpu_tex_w != d->cpu_bgra_w ||
                d->cpu_tex_h != d->cpu_bgra_h || d->cpu_tex_is_rgba != d->cpu_bgra_is_rgba) {
                destroy_cpu_dyn_tex_gs(d);
                d->cpu_dyn_tex = gs_texture_create(
                    d->cpu_bgra_w, d->cpu_bgra_h,
                    d->cpu_bgra_is_rgba ? GS_RGBA : GS_BGRA,
                    1, nullptr, GS_DYNAMIC);
                d->cpu_tex_w = d->cpu_bgra_w;
                d->cpu_tex_h = d->cpu_bgra_h;
                d->cpu_tex_is_rgba = d->cpu_bgra_is_rgba;
            }
            if (d->cpu_dyn_tex) {
                gs_texture_set_image(d->cpu_dyn_tex, d->cpu_bgra_buf.data(), d->cpu_bgra_w * 4u, false);
                d->uploaded_cpu_seq = avail_seq;
            }
        }
    }

    if (loss_mode == 2) {
        const uint64_t last_ns = d->last_live_frame_ns.load(std::memory_order_relaxed);
        if (last_ns == 0 || (obs_now_ns() - last_ns) > 500'000'000ULL) {
            return;
        }
    }

    if (!d->cpu_dyn_tex) return;

    const bool previous = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(true);
    gs_eparam_t* const image = gs_effect_get_param_by_name(draw_effect, "image");
    gs_effect_set_texture_srgb(image, d->cpu_dyn_tex);
    while (gs_effect_loop(draw_effect, "Draw")) {
        gs_draw_sprite(d->cpu_dyn_tex, 0, d->cpu_tex_w, d->cpu_tex_h);
    }
    gs_enable_framebuffer_srgb(previous);
}

obs_properties_t* src_get_properties(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    obs_properties_t* props = obs_properties_create();

    // 1. Camera selector (mDNS/NSD + Refresh + Manual IP)
    obs_property_t* cam_prop = obs_properties_add_list(
        props, kPropCameraSelect, obs_module_text("LanVid.Source.Camera"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    populate_camera_dropdown(cam_prop, d, 180);
    obs_property_set_modified_callback2(cam_prop, on_camera_or_proto_changed, d);

    obs_properties_add_button2(props, kPropRefreshCameras, obs_module_text("LanVid.Source.RefreshCameras"),
                               on_refresh_cameras, d);
    obs_properties_add_text(props, kPropManualIp, obs_module_text("LanVid.Source.ManualIp"), OBS_TEXT_DEFAULT);

    // 2. Protocol / Codec
    obs_property_t* proto = obs_properties_add_list(
        props, kPropProtocol, obs_module_text("LanVid.Source.Protocol"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(proto, obs_module_text("LanVid.Source.Protocol.Auto"), 0);
    obs_property_list_add_int(proto, obs_module_text("LanVid.Source.Protocol.Ullc"), 1);
    obs_property_list_add_int(proto, obs_module_text("LanVid.Source.Protocol.Hevc"), 2);
    obs_property_list_add_int(proto, obs_module_text("LanVid.Source.Protocol.H264"), 3);
    obs_property_set_modified_callback2(proto, on_camera_or_proto_changed, d);

    // 2a. ARCH-03 Pipeline Profile (Stage ULL <= 20 ms vs Broadcast HQ <= 100 ms FP16)
    obs_property_t* pipe_prof = obs_properties_add_list(
        props, kPropPipelineProfile, obs_module_text("LanVid.Source.PipelineProfile"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(pipe_prof, obs_module_text("LanVid.Source.PipelineProfile.StageUll"),
                              LV_PROFILE_STAGE_ULL);
    obs_property_list_add_int(pipe_prof, obs_module_text("LanVid.Source.PipelineProfile.BroadcastHq"),
                              LV_PROFILE_BROADCAST_HQ);

    // 2b. 3-Mode Image Profile Selector (Clean Low-Light / Studio Sharp / Hardware HEVC)
    obs_property_t* img_prof = obs_properties_add_list(
        props, kPropImageProfile, obs_module_text("LanVid.Source.ImageProfile"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(img_prof, obs_module_text("LanVid.Source.ImageProfile.LowLight"), 0);
    obs_property_list_add_int(img_prof, obs_module_text("LanVid.Source.ImageProfile.StudioSharp"), 1);
    obs_property_list_add_int(img_prof, obs_module_text("LanVid.Source.ImageProfile.HardwareHevc"), 2);

    // 3. On-Air Bitrate + Preview Airtime Eco (12 Mbps + Quasi-TDMA)
    obs_property_t* br = obs_properties_add_list(
        props, kPropOnAirKbps, obs_module_text("LanVid.Source.OnAirBitrate"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.6M"), 6000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.10M"), 10000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.15M"), 15000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.25M"), 25000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.35M"), 35000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.40M"), 40000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.45M"), 45000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.55M"), 55000);
    obs_property_list_add_int(br, obs_module_text("LanVid.Source.Bitrate.65M"), 65000);
    obs_properties_add_bool(props, kPropPreviewEco, obs_module_text("LanVid.Source.PreviewEco"));

    // 4. Resolution & Frame Rate (24 / 25 / 30 / 50 / 60 FPS)
    obs_property_t* res = obs_properties_add_list(
        props, kPropResolution, obs_module_text("LanVid.Source.Resolution"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(res, "1920×1080 (Full HD)", 0);
    obs_property_list_add_int(res, "1280×720 (HD)", 1);

    obs_property_t* fps_prop = obs_properties_add_list(
        props, kPropFps, obs_module_text("LanVid.Source.Fps"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(fps_prop, obs_module_text("LanVid.Source.Fps.Auto"), 0);
    obs_property_list_add_int(fps_prop, "24 fps", 24);
    obs_property_list_add_int(fps_prop, "25 fps", 25);
    obs_property_list_add_int(fps_prop, "30 fps", 30);
    obs_property_list_add_int(fps_prop, "50 fps", 50);
    obs_property_list_add_int(fps_prop, "60 fps", 60);

    // 5. On Signal Loss
    obs_property_t* loss = obs_properties_add_list(
        props, kPropSignalLoss, obs_module_text("LanVid.Source.SignalLoss"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.HoldClean"), 0);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.TransparentBlack"), 2);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.Standby"), 1);

    // 6. Camera Microphone / Studio Audio Bus & Lip-Sync Offset
    obs_properties_add_bool(props, kPropAudioEnable, obs_module_text("LanVid.Source.AudioEnable"));
    obs_property_t* aud_rt = obs_properties_add_list(
        props, kPropAudioRouting, obs_module_text("LanVid.Source.AudioRouting"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(aud_rt, obs_module_text("LanVid.Source.AudioRouting.CameraMic"), 0);
    obs_property_list_add_int(aud_rt, obs_module_text("LanVid.StudioAudio.Mode.Auto"), 1);
    obs_property_list_add_int(aud_rt, obs_module_text("LanVid.StudioAudio.Mode.CrossLink256"), 2);
    obs_property_list_add_int(aud_rt, obs_module_text("LanVid.StudioAudio.Mode.BroadcastDaw"), 3);
    obs_property_list_add_int(aud_rt, obs_module_text("LanVid.StudioAudio.Mode.Legacy64"), 4);
    obs_property_set_modified_callback2(aud_rt, on_camera_or_proto_changed, d);
    obs_properties_add_int(props, kPropStudioStartCh, obs_module_text("LanVid.StudioAudio.StartChannel"), 1, 255, 1);

    obs_properties_add_bool(props, kPropAutoAvSync, obs_module_text("LanVid.Source.AutoAvSync"));
    obs_properties_add_int_slider(props, kPropMicSyncMs, obs_module_text("LanVid.Source.MicSyncOffset"),
                                  -100, 150, 1);
    obs_property_t* sync_dly = obs_properties_add_int_slider(
        props, kPropSyncDelay, obs_module_text("LanVid.Source.MulticamSyncDelay"), 0, 4, 1);
    obs_property_set_long_description(sync_dly, obs_module_text("LanVid.Source.MulticamSyncDelay.Tooltip"));
    obs_property_t* photon = obs_properties_add_text(
        props, kPropPhotonEst, obs_module_text("LanVid.Source.PhotonToObs"), OBS_TEXT_DEFAULT);
    obs_property_set_enabled(photon, false);

    // 7. Read-Only Live Diagnostics + Auto Tally
    obs_property_t* status = obs_properties_add_text(
        props, kPropStatus, obs_module_text("LanVid.Source.LiveDiagnostics"), OBS_TEXT_DEFAULT);
    obs_property_set_enabled(status, false);

    obs_properties_add_bool(props, kPropAutoTally, obs_module_text("LanVid.Source.AutoTally"));
    obs_properties_add_button2(props, kPropOpenCC, obs_module_text("LanVid.Source.OpenControlCenter"),
                               on_open_control_center, d);

    // 8. Studio Remote Camera Control over LVSP (:5029)
    obs_properties_t* cam_grp = obs_properties_create();
    obs_property_t* c_lens = obs_properties_add_list(
        cam_grp, kPropCamLens, obs_module_text("LanVid.Source.CamCtrl.Lens"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(c_lens, obs_module_text("LanVid.Source.CamCtrl.Unchanged"), -1);
    obs_property_list_add_int(c_lens, "0.5× (Ultra-Wide)", 1);
    obs_property_list_add_int(c_lens, "1× (Wide)", 0);
    obs_property_list_add_int(c_lens, "5× (Tele)", 2);
    obs_property_list_add_int(c_lens, "Front", 3);
    obs_property_set_modified_callback(c_lens, on_cam_lens_changed);

    obs_properties_add_int_slider(cam_grp, kPropCamZoomX100,
                                  obs_module_text("LanVid.Source.CamCtrl.Zoom"), 50, 600, 10);

    obs_property_t* c_af = obs_properties_add_list(
        cam_grp, kPropCamAfMode, obs_module_text("LanVid.Source.CamCtrl.Af"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(c_af, obs_module_text("LanVid.Source.CamCtrl.Unchanged"), 0);
    obs_property_list_add_int(c_af, obs_module_text("LanVid.Source.CamCtrl.AfAuto"), 1);
    obs_property_list_add_int(c_af, "AF Lock", 2);

    obs_property_t* c_ae = obs_properties_add_list(
        cam_grp, kPropCamAeLock, obs_module_text("LanVid.Source.CamCtrl.Ae"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(c_ae, obs_module_text("LanVid.Source.CamCtrl.Unchanged"), -1);
    obs_property_list_add_int(c_ae, obs_module_text("LanVid.Source.CamCtrl.AeAuto"), 0);
    obs_property_list_add_int(c_ae, "AE Lock", 1);

    obs_property_t* c_ev = obs_properties_add_list(
        cam_grp, kPropCamEvX10, obs_module_text("LanVid.Source.CamCtrl.Ev"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(c_ev, obs_module_text("LanVid.Source.CamCtrl.Unchanged"), -32768);
    obs_property_list_add_int(c_ev, "-2.0 EV", -20);
    obs_property_list_add_int(c_ev, "-1.5 EV", -15);
    obs_property_list_add_int(c_ev, "-1.0 EV", -10);
    obs_property_list_add_int(c_ev, "-0.5 EV", -5);
    obs_property_list_add_int(c_ev, "0.0 EV", 0);
    obs_property_list_add_int(c_ev, "+0.5 EV", 5);
    obs_property_list_add_int(c_ev, "+1.0 EV", 10);
    obs_property_list_add_int(c_ev, "+1.5 EV", 15);
    obs_property_list_add_int(c_ev, "+2.0 EV", 20);

    obs_properties_add_button2(cam_grp, kPropCamReset, obs_module_text("LanVid.Source.CamCtrl.Reset"),
                               on_reset_remote_camera, d);
    obs_properties_add_group(props, kPropGroupCamCtrl, obs_module_text("LanVid.Source.Group.CamCtrl"),
                             OBS_GROUP_NORMAL, cam_grp);

    // Collapsible Advanced LVSP Multi-Cam / Direct UDP settings (hidden in ULLC mode)
    obs_properties_t* leg_grp = obs_properties_create();
    obs_property_t* mode = obs_properties_add_list(
        leg_grp, kPropMode, obs_module_text("LanVid.Source.Mode"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(mode, obs_module_text("LanVid.Source.Mode.MultiCam"), 0);
    obs_property_list_add_int(mode, obs_module_text("LanVid.Source.Mode.Direct"), 1);

    obs_property_t* slot = obs_properties_add_list(
        leg_grp, kPropSlot, obs_module_text("LanVid.Source.Slot"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    populate_slot_dropdown(slot);

    obs_properties_add_button2(leg_grp, kPropRefreshSlots, obs_module_text("LanVid.Source.RefreshSlots"),
                               on_refresh_cameras, d);
    obs_properties_add_text(leg_grp, kPropPinnedIp, obs_module_text("LanVid.Source.PinnedIp"), OBS_TEXT_DEFAULT);
    obs_properties_add_int_slider(leg_grp, kPropPlayoutDelay, obs_module_text("LanVid.Source.PlayoutDelayMs"), 5, 500, 1);
    obs_properties_add_float_slider(leg_grp, kPropAudioBufferMs, obs_module_text("LanVid.Source.AudioBufferMs"), 5.0, 60.0, 1.0);
    obs_properties_add_button2(leg_grp, kPropForceIdr, obs_module_text("LanVid.Source.ForceIdr"), on_force_idr, d);
    obs_properties_add_button2(leg_grp, kPropScreenshot, obs_module_text("LanVid.Source.Screenshot"), on_save_screenshot, d);

    obs_properties_add_group(props, kPropGroupLegacy, obs_module_text("LanVid.Source.Group.LegacyLvsp"),
                             OBS_GROUP_NORMAL, leg_grp);

    return props;
}

}  // namespace

void set_open_control_center_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lk(g_open_cc_mu);
    g_open_cc_cb = std::move(cb);
}

void register_lanvid_source() {
    obs_source_info info{};
    info.id = "lanvid_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_AUDIO | OBS_SOURCE_SRGB | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.get_name = src_get_name;
    info.create = src_create;
    info.destroy = src_destroy;
    info.get_defaults = src_get_defaults;
    info.get_properties = src_get_properties;
    info.update = src_update;
    info.get_width = src_get_width;
    info.get_height = src_get_height;
    info.activate = src_activate;
    info.deactivate = src_deactivate;
    info.video_render = src_video_render;
    info.video_get_color_space = src_get_color_space;
    obs_register_source(&info);
}

void sync_lanvid_unified_sources_tally(const std::set<obs_source_t*>& pgm_sources,
                                       const std::set<obs_source_t*>& pvw_sources) {
    std::lock_guard<std::mutex> lk(g_unified_instances_mu);
    // OR-aggregate is_pgm across all duplicate obs-lanvid source instances sharing a stream_id
    // before notifying StudioColorMatchBridge so a hidden/preview duplicate never clobbers ON AIR!
    std::unordered_map<uint16_t, bool> sid_pgm;
    for (LanVidSourceData* d : g_unified_instances) {
        if (!d || !d->source) continue;
        bool auto_t = true;
        {
            std::lock_guard<std::mutex> clk(d->cfg_mu);
            auto_t = d->auto_tally;
        }
        if (!auto_t) continue;

        uint8_t next_tally = 0u;
        if (pgm_sources.count(d->source) > 0 ||
            d->active_on_pgm.load(std::memory_order_acquire) ||
            obs_source_active(d->source)) {
            next_tally = 2u;  // ProgramOnAir (0 us hold delay, full On-Air bitrate, S_anchor)
        } else if (pvw_sources.count(d->source) > 0 || obs_source_showing(d->source)) {
            next_tally = 1u;  // PreviewOffAir
        }
        d->tally_state.store(next_tally, std::memory_order_release);
        const bool is_pgm = (next_tally >= 2u);
#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
        if (d->ullc_started.load(std::memory_order_acquire)) {
            d->ullc_engine.set_obs_tally_state(next_tally);
        }
        if (const uint16_t sid = d->active_stream_id.load(std::memory_order_relaxed); sid != 0u) {
            sid_pgm[sid] = sid_pgm[sid] || is_pgm;
        }
#endif
        if (const uint16_t lsid = d->active_cpu_lvsp_sid.load(std::memory_order_relaxed); lsid != 0u) {
            sid_pgm[lsid] = sid_pgm[lsid] || is_pgm;
        }
    }
    for (const auto& kv : sid_pgm) {
        global_color_match_bridge().update_stream_pgm(kv.first, kv.second);
    }
}

}  // namespace obs_lanvid::obs_integration
