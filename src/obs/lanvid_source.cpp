#include "obs/lanvid_source.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <QDir>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>  // timeBeginPeriod (winmm, linked in CMakeLists.txt)
#endif

#ifdef OBS_LANVID_HAS_SDK
#include <lanvid/lanvid_sdk.h>
#endif

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::obs_integration {

namespace {

std::mutex g_open_cc_mu;
std::function<void()> g_open_cc_cb;

constexpr const char* kPropMode          = "receive_mode";
constexpr const char* kPropSlot          = "multicam_slot";
constexpr const char* kPropRefreshSlots  = "refresh_slots";
constexpr const char* kPropPinnedIp      = "pinned_ip";
constexpr const char* kPropStatus        = "stream_status";
constexpr const char* kPropForceIdr      = "force_idr";
constexpr const char* kPropScreenshot    = "save_screenshot";
constexpr const char* kPropOpenCC        = "open_control_center";

constexpr const char* kPropGroupDirect   = "group_direct_net";
constexpr const char* kPropBindIp        = "bind_ip";
constexpr const char* kPropListenPort    = "listen_port";
constexpr const char* kPropEnableDisc    = "enable_discovery";
constexpr const char* kPropDiscPort      = "discovery_port";
constexpr const char* kPropDeviceName    = "device_name";

constexpr const char* kPropGroupVideo    = "group_video";
constexpr const char* kPropPlayoutMode   = "playout_mode";
constexpr const char* kPropPlayoutDelay  = "playout_delay_ms";
constexpr const char* kPropPixelFormat   = "pixel_format";
constexpr const char* kPropConcealMode   = "conceal_mode";
constexpr const char* kPropFrameTimeout  = "frame_timeout_ms";
constexpr const char* kPropDecodeThreads = "decode_threads";
constexpr const char* kPropSignalLoss    = "signal_loss_mode";

constexpr const char* kPropGroupAudio    = "group_audio";
constexpr const char* kPropAudioEnable   = "audio_enable";
constexpr const char* kPropAudioBufferMs = "audio_buffer_ms";
constexpr const char* kPropOsAudio       = "enable_os_audio";

constexpr const char* kPropGroupTally    = "group_tally";
constexpr const char* kPropAutoTally     = "auto_tally";

uint64_t obs_now_ns() {
    return os_gettime_ns();
}

struct LanVidSourceData {
    obs_source_t* source = nullptr;
    std::mutex cfg_mu;

    int receive_mode = 0;  // 0 = Multi-Cam Hub Slot, 1 = Direct UDP
    int slot_index = 0;    // -1 = auto, 0..15 = CAM 1..16
    std::string pinned_ip;
    std::string bind_ip = "0.0.0.0";
    uint16_t listen_port = 5000;
    bool enable_discovery = true;
    uint16_t discovery_port = 5099;
    std::string device_name = "OBS LanVid Source";

    int pixel_format = 0;  // 0 = BGRA, 1 = RGBA
    int conceal_mode = 1;
    double frame_timeout_ms = 25.0;
    int decode_threads = 0;
    int signal_loss_mode = 1;
    bool audio_enable = true;
    std::atomic<bool> audio_enable_atomic{true};
    double audio_buffer_ms = 12.0;
    bool os_audio = false;
    bool auto_tally = true;

    bool playout_initialized = false;
    int last_playout_delay = 33;
    int last_playout_mode = 1;
    int last_playout_slot = -999;
    std::atomic<int> resolved_active_slot{0};

#ifdef OBS_LANVID_HAS_SDK
    std::mutex rx_mu;
    LvReceiverHandle* direct_rx = nullptr;
    std::atomic<bool> direct_running{false};
#endif

    std::atomic<bool> stop{false};
    std::thread worker_thread;
};

#ifdef OBS_LANVID_HAS_SDK
void direct_video_cb(const LV_VideoFrameView* frame, void* user_data) {
    auto* d = static_cast<LanVidSourceData*>(user_data);
    if (!d || !d->source || !frame || !frame->data || frame->width <= 0 || frame->height <= 0) return;
    obs_source_frame f{};
    f.data[0] = const_cast<uint8_t*>(frame->data);
    f.linesize[0] = uint32_t(frame->stride > 0 ? frame->stride : frame->width * 4);
    f.width = uint32_t(frame->width);
    f.height = uint32_t(frame->height);
    f.format = (frame->pixel_format == LV_PIXEL_FORMAT_RGBA8888) ? VIDEO_FORMAT_RGBA : VIDEO_FORMAT_BGRA;
    f.timestamp = obs_now_ns();
    obs_source_output_video(d->source, &f);
}

void direct_audio_cb(const LV_AudioChunkView* audio, void* user_data) {
    auto* d = static_cast<LanVidSourceData*>(user_data);
    if (!d || !d->source || !d->audio_enable_atomic.load(std::memory_order_relaxed) ||
        !audio || !audio->data || audio->num_frames <= 0) return;
    obs_source_audio a{};
    a.data[0] = static_cast<const uint8_t*>(audio->data);
    a.frames = uint32_t(audio->num_frames);
    a.samples_per_sec = uint32_t(audio->sample_rate > 0 ? audio->sample_rate : 48000);
    a.speakers = (audio->channels == 1) ? SPEAKERS_MONO : SPEAKERS_STEREO;
    a.format = (audio->audio_format == LV_AUDIO_FORMAT_F32) ? AUDIO_FORMAT_FLOAT : AUDIO_FORMAT_16BIT;
    a.timestamp = obs_now_ns();
    obs_source_output_audio(d->source, &a);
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
    }

    std::lock_guard<std::mutex> lk(d->rx_mu);
    d->direct_rx = lv_receiver_create();
    if (!d->direct_rx) return;
    lv_receiver_set_video_callback(d->direct_rx, direct_video_cb, d);
    lv_receiver_set_audio_callback(d->direct_rx, direct_audio_cb, d);
    const int rc = lv_sdk_receiver_start(d->direct_rx, &cfg);
    d->direct_running.store(rc == LV_OK, std::memory_order_release);
    if (rc != LV_OK) {
        blog(LOG_WARNING, "[obs-lanvid] Direct UDP receiver failed to start on %s:%u (%s)",
             cfg.bind_ip, cfg.bind_port, lv_error_string(rc));
    } else {
        blog(LOG_INFO, "[obs-lanvid] Direct UDP receiver listening on %s:%u",
             cfg.bind_ip, lv_receiver_get_local_port(d->direct_rx));
    }
}
#endif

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

std::string build_status_line(LanVidSourceData* d, int receive_mode, int slot_index) {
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
                       " — Listening for LanVid stream";
            }
        }
#else
        (void)d;
#endif
        return "○ Direct UDP Receiver — Standby";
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
                          "● %s (%s) · %dx%d @ %.1f fps · %s · %.1f Mbps · %.1f ms · Buf %ums (D:%llu H:%llu)",
                          s.label.c_str(), s.sender_ip.c_str(), s.width, s.height,
                          s.fps, s.codec.c_str(), s.bitrate_mbps, s.latency_ms,
                          unsigned(s.playout_delay_ms),
                          static_cast<unsigned long long>(s.playout_drops),
                          static_cast<unsigned long long>(s.playout_holds));
            return buf;
        }
        return "○ " + s.label + " — Standby / Waiting for stream (UDP :" + std::to_string(s.listen_port) + ")";
    }
    return "○ Waiting for LanVid camera";
}

bool on_mode_changed(obs_properties_t* props, obs_property_t* /*p*/, obs_data_t* settings) {
    const int mode = int(obs_data_get_int(settings, kPropMode));
    const bool is_multicam = (mode == 0);
    obs_property_set_visible(obs_properties_get(props, kPropSlot), is_multicam);
    obs_property_set_visible(obs_properties_get(props, kPropRefreshSlots), is_multicam);
    obs_property_set_visible(obs_properties_get(props, kPropPinnedIp), is_multicam);
    obs_property_set_visible(obs_properties_get(props, kPropGroupDirect), !is_multicam);

    const int slot = int(obs_data_get_int(settings, kPropSlot));
    obs_data_set_string(settings, kPropStatus, build_status_line(nullptr, mode, slot).c_str());
    return true;
}

bool on_refresh_slots(obs_properties_t* props, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (auto* slot_p = obs_properties_get(props, kPropSlot)) {
        populate_slot_dropdown(slot_p);
    }
    if (d && d->source) {
        int mode = 0, slot_idx = 0;
        {
            std::lock_guard<std::mutex> lk(d->cfg_mu);
            mode = d->receive_mode;
            slot_idx = d->slot_index;
        }
        obs_data_t* s = obs_source_get_settings(d->source);
        if (s) {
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
    obs_data_set_default_int(settings, kPropMode, 0);
    obs_data_set_default_int(settings, kPropSlot, 0);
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
    obs_data_set_default_int(settings, kPropSignalLoss, 1);

    obs_data_set_default_bool(settings, kPropAudioEnable, true);
    obs_data_set_default_double(settings, kPropAudioBufferMs, 12.0);
    obs_data_set_default_bool(settings, kPropOsAudio, false);
    obs_data_set_default_bool(settings, kPropAutoTally, true);
}

void src_update(void* data, obs_data_t* settings) {
    auto* d = static_cast<LanVidSourceData*>(data);
    bool direct_changed = false;
    int mode = 0, slot_idx = 0, conceal = 1;
    double audio_buf_ms = 12.0;
    std::string pinned_ip;
    bool apply_playout = false;
    int playout_delay = 33;
    int playout_mode = 1;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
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
        d->audio_enable = obs_data_get_bool(settings, kPropAudioEnable);
        d->audio_enable_atomic.store(d->audio_enable, std::memory_order_relaxed);
        d->audio_buffer_ms = obs_data_get_double(settings, kPropAudioBufferMs);
        d->os_audio = new_os_aud;
        d->auto_tally = obs_data_get_bool(settings, kPropAutoTally);

        // Only push playout delay to backend when playout properties or slot actually changed,
        // or on initial scene load if the saved scene explicitly chose a non-default delay/mode.
        // Prevents unrelated property edits (or default scene loads) from stomping camera-synced delay!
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

    if (mode == 0) {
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
            }
        }
#endif
    }
}

void* src_create(obs_data_t* settings, obs_source_t* source) {
    auto* d = new LanVidSourceData();
    d->source = source;
    // VideoPlayoutBuffer & AudioJitterBuffer already perform studio playout pacing and jitter
    // absorption. Disable OBS's redundant second-layer async frame buffering & A/V lockstep so
    // camera/canvas rate differences (e.g. 60.9 fps camera on 30/60 fps OBS) and brief Wi-Fi
    // jitter spikes never stall OBS's `last_frame_ts` or hit `MAX_ASYNC_FRAMES` cache wipes!
    obs_source_set_async_unbuffered(d->source, true);
    obs_source_set_async_decoupled(d->source, true);
    src_update(d, settings);

    // Worker thread: delivers live decoded Multi-Cam frames & 48 kHz stereo audio to OBS,
    // or renders the Standby card / clears frame on signal loss.
    d->worker_thread = std::thread([d]() {
#if defined(_WIN32)
        // The loop below sleeps 1 ms between playout polls while live. Without a 1 ms timer
        // resolution Windows rounds that up to ~15.6 ms, so 60 fps frames left in uneven bursts.
        // Per-process since Windows 10 2004; released when the source thread ends.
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
        bool cleared_on_loss = false;
        uint64_t audio_ts_ns = 0;

        while (!d->stop.load(std::memory_order_acquire)) {
            int mode = 0, slot_cfg = 0, loss_mode = 1;
            bool audio_en = true;
            {
                std::lock_guard<std::mutex> lk(d->cfg_mu);
                mode = d->receive_mode;
                slot_cfg = d->slot_index;
                loss_mode = d->signal_loss_mode;
                audio_en = d->audio_enable;
            }

            if (mode == 1) {
                // Direct UDP receiver delivers via zero-copy callbacks directly into OBS
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }

            const auto loop_now = std::chrono::steady_clock::now();

            // Resolve slot (Auto picks first actively streaming slot, refreshed at 2 Hz instead of 500 Hz)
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
                obs_source_frame f{};
                f.data[0] = frame_buf.data();
                f.linesize[0] = uint32_t(w * 4);
                f.width = uint32_t(w);
                f.height = uint32_t(h);
                f.format = VIDEO_FORMAT_BGRA;
                f.timestamp = obs_now_ns();
                obs_source_output_video(d->source, &f);
                last_live_tp = std::chrono::steady_clock::now();
                cleared_on_loss = false;
            }

            // Drain ready 10 ms (480-sample) stereo audio chunks at 1.0x real-time with smooth
            // monotonic timestamps (pop_multicam_audio_pcm16 returns 0 until a full chunk is ready).
            if (audio_en) {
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

            // Handle signal-loss fallback (Standby card or Clear alpha) after 1.5 s without live frames
            const auto now = std::chrono::steady_clock::now();
            const bool recently_live = (now - last_live_tp) <= std::chrono::milliseconds(1500);
            if (!got_frame && !recently_live) {
                audio_ts_ns = 0;
                if (loss_mode == 2) {
                    if (!cleared_on_loss) {
                        obs_source_output_video(d->source, nullptr);
                        cleared_on_loss = true;
                    }
                } else if (loss_mode == 1 && now >= next_standby) {
                    if ((now - last_standby_tally_scan) >= std::chrono::milliseconds(500)) {
                        last_standby_tally_scan = now;
                        const auto cam_slots = global_backend().multicam_slots();
                        const int sidx = std::max(0, active_slot);
                        cached_standby_tally =
                            (sidx < int(cam_slots.size())) ? cam_slots[size_t(sidx)].tally : TallyState::Standby;
                    }
                    constexpr int kW = 1280, kH = 720;
                    render_standby_card_bgra(frame_buf, kW, kH, active_slot, cached_standby_tally, standby_tick++);
                    obs_source_frame f{};
                    f.data[0] = frame_buf.data();
                    f.linesize[0] = uint32_t(kW * 4);
                    f.width = uint32_t(kW);
                    f.height = uint32_t(kH);
                    f.format = VIDEO_FORMAT_BGRA;
                    f.timestamp = obs_now_ns();
                    obs_source_output_video(d->source, &f);
                    next_standby = now + std::chrono::milliseconds(100);
                }
            }

            // Tight 1 ms cadence while streaming for <1 ms handoff jitter from VideoPlayoutBuffer
            // (cost is near-zero since unchanged polls do zero allocations and zero global locks);
            // relax to 16 ms while in standby.
            std::this_thread::sleep_for(std::chrono::milliseconds(recently_live ? 1 : 16));
        }
    });
    return d;
}

void src_destroy(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    if (!d) return;
    d->stop.store(true, std::memory_order_release);
    if (d->worker_thread.joinable()) d->worker_thread.join();
#ifdef OBS_LANVID_HAS_SDK
    stop_direct_rx(d);
#endif
    delete d;
}

obs_properties_t* src_get_properties(void* data) {
    auto* d = static_cast<LanVidSourceData*>(data);
    obs_properties_t* props = obs_properties_create();

    obs_property_t* mode = obs_properties_add_list(
        props, kPropMode, obs_module_text("LanVid.Source.Mode"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(mode, obs_module_text("LanVid.Source.Mode.MultiCam"), 0);
    obs_property_list_add_int(mode, obs_module_text("LanVid.Source.Mode.Direct"), 1);
    obs_property_set_modified_callback(mode, on_mode_changed);

    obs_property_t* slot = obs_properties_add_list(
        props, kPropSlot, obs_module_text("LanVid.Source.Slot"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    populate_slot_dropdown(slot);

    obs_properties_add_button2(props, kPropRefreshSlots, obs_module_text("LanVid.Source.RefreshSlots"),
                               on_refresh_slots, d);
    obs_properties_add_text(props, kPropPinnedIp, obs_module_text("LanVid.Source.PinnedIp"), OBS_TEXT_DEFAULT);

    obs_property_t* status = obs_properties_add_text(
        props, kPropStatus, obs_module_text("LanVid.Source.Status"), OBS_TEXT_DEFAULT);
    obs_property_set_enabled(status, false);

    obs_properties_add_button2(props, kPropForceIdr, obs_module_text("LanVid.Source.ForceIdr"), on_force_idr, d);
    obs_properties_add_button2(props, kPropScreenshot, obs_module_text("LanVid.Source.Screenshot"), on_save_screenshot, d);
    obs_properties_add_button2(props, kPropOpenCC, obs_module_text("LanVid.Source.OpenControlCenter"),
                               on_open_control_center, d);

    // Direct Receiver Network Group
    obs_properties_t* dir_grp = obs_properties_create();
    obs_property_t* bind_ip = obs_properties_add_list(
        dir_grp, kPropBindIp, obs_module_text("LanVid.Source.BindIp"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(bind_ip, "0.0.0.0 (All Interfaces)", "0.0.0.0");
    for (const auto& nic : global_backend().list_network_interfaces(false)) {
        const std::string label = nic.friendly_name + " — " + nic.ipv4;
        obs_property_list_add_string(bind_ip, label.c_str(), nic.ipv4.c_str());
    }
    obs_properties_add_int(dir_grp, kPropListenPort, obs_module_text("LanVid.Source.ListenPort"), 0, 65535, 1);
    obs_properties_add_bool(dir_grp, kPropEnableDisc, obs_module_text("LanVid.Source.EnableDiscovery"));
    obs_properties_add_int(dir_grp, kPropDiscPort, obs_module_text("LanVid.Source.DiscoveryPort"), 0, 65535, 1);
    obs_properties_add_text(dir_grp, kPropDeviceName, obs_module_text("LanVid.Source.DeviceName"), OBS_TEXT_DEFAULT);
    obs_properties_add_group(props, kPropGroupDirect, obs_module_text("LanVid.Source.Group.DirectNet"),
                             OBS_GROUP_NORMAL, dir_grp);

    // Video & Playout Buffer Group
    obs_properties_t* vid_grp = obs_properties_create();
    obs_property_t* pmode = obs_properties_add_list(
        vid_grp, kPropPlayoutMode, obs_module_text("LanVid.Source.PlayoutMode"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(pmode, obs_module_text("LanVid.Source.PlayoutMode.Fixed"), 1);
    obs_property_list_add_int(pmode, obs_module_text("LanVid.Source.PlayoutMode.Adaptive"), 0);
    obs_properties_add_int_slider(vid_grp, kPropPlayoutDelay, obs_module_text("LanVid.Source.PlayoutDelayMs"), 5, 500, 1);

    obs_property_t* pfmt = obs_properties_add_list(
        vid_grp, kPropPixelFormat, obs_module_text("LanVid.Source.PixelFormat"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(pfmt, "BGRA8888 (macOS / Windows)", 0);
    obs_property_list_add_int(pfmt, "RGBA8888 (Linux / OpenGL)", 1);

    obs_property_t* conc = obs_properties_add_list(
        vid_grp, kPropConcealMode, obs_module_text("LanVid.Source.ConcealMode"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(conc, obs_module_text("LanVid.Source.ConcealMode.PrevFrame"), 1);
    obs_property_list_add_int(conc, obs_module_text("LanVid.Source.ConcealMode.Gray"), 0);

    obs_properties_add_float_slider(vid_grp, kPropFrameTimeout, obs_module_text("LanVid.Source.FrameTimeoutMs"),
                                    5.0, 200.0, 1.0);
    obs_properties_add_int(vid_grp, kPropDecodeThreads, obs_module_text("LanVid.Source.DecodeThreads"), 0, 32, 1);

    obs_property_t* loss = obs_properties_add_list(
        vid_grp, kPropSignalLoss, obs_module_text("LanVid.Source.SignalLoss"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.Hold"), 0);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.Standby"), 1);
    obs_property_list_add_int(loss, obs_module_text("LanVid.Source.SignalLoss.Clear"), 2);

    obs_properties_add_group(props, kPropGroupVideo, obs_module_text("LanVid.Source.Group.Video"),
                             OBS_GROUP_NORMAL, vid_grp);

    // Stereo Audio Group
    obs_properties_t* aud_grp = obs_properties_create();
    obs_properties_add_bool(aud_grp, kPropAudioEnable, obs_module_text("LanVid.Source.AudioEnable"));
    obs_properties_add_float_slider(aud_grp, kPropAudioBufferMs, obs_module_text("LanVid.Source.AudioBufferMs"),
                                    5.0, 60.0, 1.0);
    obs_properties_add_bool(aud_grp, kPropOsAudio, obs_module_text("LanVid.Source.OsAudioEnable"));
    obs_properties_add_group(props, kPropGroupAudio, obs_module_text("LanVid.Source.Group.Audio"),
                             OBS_GROUP_NORMAL, aud_grp);

    // Tally Integration Group
    obs_properties_t* tally_grp = obs_properties_create();
    obs_properties_add_bool(tally_grp, kPropAutoTally, obs_module_text("LanVid.Source.AutoTally"));
    obs_properties_add_group(props, kPropGroupTally, obs_module_text("LanVid.Source.Group.Tally"),
                             OBS_GROUP_NORMAL, tally_grp);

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
    info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.get_name = src_get_name;
    info.create = src_create;
    info.destroy = src_destroy;
    info.get_defaults = src_get_defaults;
    info.get_properties = src_get_properties;
    info.update = src_update;
    obs_register_source(&info);
}

}  // namespace obs_lanvid::obs_integration
