#include "core/mock_backend.hpp"

#include <QDir>
#include <QFile>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTime>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <thread>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

#include "core/lanvid_config.hpp"
#include "core/lanvid_i18n.hpp"

namespace obs_lanvid {

namespace {

std::mutex g_backend_mu;
std::shared_ptr<ILanVidBackend> g_backend;

std::string url_encode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(char(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

const char* iso_ext(IsoContainer c) {
    switch (c) {
        case IsoContainer::Mkv: return "mkv";
        case IsoContainer::Mov: return "mov";
        default:                return "mp4";
    }
}

void push_history(std::deque<double>& q, double v, size_t max_len = 48) {
    q.push_back(v);
    while (q.size() > max_len) q.pop_front();
}

std::vector<NetInterfaceInfo> enumerate_real_nics(bool include_disconnected) {
    std::vector<NetInterfaceInfo> out;
#if !defined(_WIN32)
    struct ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0 && ifa) {
        for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            const std::string name = p->ifa_name ? p->ifa_name : "";
            if (name.empty()) continue;
            const bool is_loop = (p->ifa_flags & IFF_LOOPBACK) != 0;
            const bool is_up = (p->ifa_flags & IFF_UP) != 0 && (p->ifa_flags & IFF_RUNNING) != 0;
            if (is_loop) continue;
            if (!include_disconnected && !is_up) continue;

            char ip_buf[INET_ADDRSTRLEN]{};
            auto* sin = reinterpret_cast<sockaddr_in*>(p->ifa_addr);
            if (!inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf))) continue;

            char mask_buf[INET_ADDRSTRLEN]{};
            if (p->ifa_netmask) {
                auto* msin = reinterpret_cast<sockaddr_in*>(p->ifa_netmask);
                inet_ntop(AF_INET, &msin->sin_addr, mask_buf, sizeof(mask_buf));
            }

            NetInterfaceInfo info;
            info.id = name;
            info.system_name = name;
            info.ipv4 = ip_buf;
            info.subnet_mask = mask_buf[0] ? mask_buf : "255.255.255.0";
            info.is_up = is_up;
            info.if_index = if_nametoindex(name.c_str());

            if (name == "en0" || name.rfind("wl", 0) == 0) {
                info.type = NetInterfaceType::Wifi;
                info.friendly_name = "Wi-Fi (" + name + ")";
                info.link_speed_mbps = 1200;
            } else if (name.rfind("en", 0) == 0 || name.rfind("eth", 0) == 0) {
                info.type = NetInterfaceType::Ethernet;
                info.friendly_name = "Ethernet (" + name + ")";
                info.link_speed_mbps = 1000;
            } else if (name.rfind("utun", 0) == 0 || name.rfind("bridge", 0) == 0 || name.rfind("docker", 0) == 0) {
                info.type = NetInterfaceType::Virtual;
                info.friendly_name = "Virtual (" + name + ")";
                info.link_speed_mbps = 1000;
            } else {
                info.type = NetInterfaceType::UsbEthernet;
                info.friendly_name = "USB / LAN (" + name + ")";
                info.link_speed_mbps = 1000;
            }
            out.push_back(std::move(info));
        }
        freeifaddrs(ifa);
    }
#endif
    if (out.empty()) {
        NetInterfaceInfo eth;
        eth.id = "eth0";
        eth.system_name = "eth0";
        eth.friendly_name = "Ethernet 1GbE (Demo)";
        eth.type = NetInterfaceType::Ethernet;
        eth.is_up = true;
        eth.ipv4 = "198.51.100.10";
        eth.subnet_mask = "255.255.255.0";
        eth.link_speed_mbps = 1000;
        eth.if_index = 1;
        out.push_back(eth);

        NetInterfaceInfo wifi;
        wifi.id = "wlan0";
        wifi.system_name = "wlan0";
        wifi.friendly_name = "Wi-Fi 6E Backup (Demo)";
        wifi.type = NetInterfaceType::Wifi;
        wifi.is_up = true;
        wifi.ipv4 = "198.51.100.11";
        wifi.subnet_mask = "255.255.255.0";
        wifi.link_speed_mbps = 1200;
        wifi.if_index = 2;
        out.push_back(wifi);
    }
    return out;
}

}  // namespace

ILanVidBackend& global_backend() {
    std::lock_guard<std::mutex> lk(g_backend_mu);
    if (!g_backend) {
        g_backend = std::make_shared<MockLanVidBackend>();
    }
    return *g_backend;
}

void set_global_backend(std::shared_ptr<ILanVidBackend> backend) {
    std::shared_ptr<ILanVidBackend> old;
    {
        std::lock_guard<std::mutex> lk(g_backend_mu);
        old = std::move(g_backend);
        g_backend = std::move(backend);
    }
    old.reset();
}

MockLanVidBackend::MockLanVidBackend() : config_path_(default_config_file_path()) {
    settings_ = default_plugin_settings();
    load_settings_from_file(config_path_, settings_);
    set_language_preference(settings_.network.ui_language);
    init_demo_state_locked();
}

void MockLanVidBackend::init_demo_state_locked() {
    slots_.clear();
    slots_.resize(16);
    for (int i = 0; i < 16; ++i) {
        auto& s = slots_[size_t(i)];
        s.index = i;
        s.label = "CAM " + std::to_string(i + 1);
        s.listen_port = settings_.multicam.port_mode == MultiCamPortMode::SequentialPorts
                            ? uint16_t(settings_.multicam.base_port + 2 * i)
                            : settings_.multicam.base_port;
        s.playout_delay_ms = settings_.multicam.default_playout_delay_ms;
        s.playout_effective_ms = double(s.playout_delay_ms);
        s.playout_fixed_mode = settings_.multicam.default_playout_fixed;
        s.audio_target_ms = settings_.multicam.default_audio_target_ms;
        s.conceal_mode = settings_.multicam.default_conceal_mode;
    }

    // Seed 3 realistic studio demo cameras so every panel is immediately testable
    auto seed_cam = [&](int idx, uint32_t cid, const char* label, const char* src, const char* ip,
                        int w, int h, double fps, const char* codec, double mbps, double lat,
                        int bat, int temp, TallyState tally, std::array<uint8_t, 4> rgba) {
        auto& s = slots_[size_t(idx)];
        s.camera_id = cid;
        s.label = label;
        s.source_name = src;
        s.sender_ip = ip;
        s.bound = true;
        s.streaming = true;
        s.width = w;
        s.height = h;
        s.fps = fps;
        s.codec = codec;
        s.codec_is_hw = (std::string(codec) != "DCT");
        s.bitrate_mbps = mbps;
        s.latency_ms = lat;
        s.battery_pct = bat;
        s.temp_c = temp;
        s.audio_peak_dbfs = -18.0f;
        s.tally = tally;
        s.vcam_active = settings_.videobus.publish_video_bus && uint32_t(idx) < settings_.videobus.vcam_count;
        s.assigned_cam_number = uint8_t(idx + 1);
        s.assigned_cam_tag = "CAM " + std::to_string(idx + 1);
        s.badge_rgba = rgba;
        s.config_synced = true;

        CameraControlState ctl;
        ctl.camera_id = cid;
        ctl.revision = 1;
        ctl.lens = (idx == 0) ? CameraLens::Wide : (idx == 1 ? CameraLens::Tele : CameraLens::UltraWide);
        ctl.focus_auto = true;
        ctl.focus_pos = 520;
        ctl.quality = (w >= 3840) ? QualityPreset::P4K : QualityPreset::P1080;
        ctl.zoom_x100 = (idx == 1) ? 200 : 100;
        cam_controls_[cid] = ctl;

        VideoConfigSyncState vcs;
        vcs.config_revision = 1;
        vcs.origin_id = 1;
        vcs.camera_id = cid;
        vcs.assigned_cam_number = uint8_t(idx + 1);
        vcs.resolution_preset = ctl.quality;
        vcs.target_fps = uint8_t(fps);
        vcs.codec = (std::string(codec) == "DCT") ? CodecType::LanVidDct
                    : (std::string(codec) == "H.265") ? CodecType::H265
                                                      : CodecType::H264;
        vcs.bitrate_kbps = uint32_t(mbps * 1000.0);
        vcs.video_delay_ms = uint16_t(s.playout_delay_ms);
        vcs.fixed_delay_mode = s.playout_fixed_mode;
        vcs.camera_lens = ctl.lens;
        vcs.has_badge_color = true;
        vcs.badge_accent_rgba = rgba;
        vcs.assigned_cam_tag = s.assigned_cam_tag;
        vcs.sync_ack = true;
        cam_configs_[cid] = vcs;

        TallyCameraState tc;
        tc.camera_id = cid;
        tc.label = label;
        tc.address = ip;
        tc.connected = true;
        tc.tally_state = tally;
        tc.listen_from_cam = true;
        tc.battery_pct = uint8_t(bat);
        tc.temp_c = int8_t(temp);
        tc.assigned_cam_number = uint8_t(idx + 1);
        tc.assigned_cam_tag = s.assigned_cam_tag;
        tc.config_synced = true;
        tally_cams_.push_back(tc);
    };

    tally_cams_.clear();
    seed_cam(0, 1001, "CAM 1 · Wide", "iPhone 16 Pro", "198.51.100.41", 1920, 1080, 60.0,
             "H.264", 18.4, 12.6, 86, 36, TallyState::Program, {239, 68, 68, 255});
    seed_cam(1, 1002, "CAM 2 · Close-up", "iPhone 15 Pro Max", "198.51.100.42", 1920, 1080, 60.0,
             "H.265", 22.1, 14.2, 64, 39, TallyState::Preview, {34, 197, 94, 255});
    seed_cam(2, 1003, "CAM 3 · Desk / LVC", "MacBook Studio Sender", "198.51.100.45", 1920, 1080, 60.0,
             "DCT", 68.5, 3.4, 100, 31, TallyState::Standby, {59, 130, 246, 255});

    program_slot_ = 0;
    preview_slot_ = 1;

    intercom_live_.server_running = settings_.tally_intercom.enabled;
    intercom_live_.bound_port = settings_.tally_intercom.bind_port;

    peers_ = {
        {"198.51.100.50", 5000, 1, "LanVid Monitor — Stage", "macOS", "ARM64 NEON", "video"},
        {"198.51.100.62", 5000, 2, "FOH Broadcast PC", "Windows", "x86_64 AVX2", "video"},
        {"198.51.100.74", 5006, 3, "Linux Recording Node", "Linux", "x86_64 AVX2", "video"},
    };

    iso_state_.video_bus_open = settings_.videobus.publish_video_bus;
    const QStorageInfo st(QString::fromStdString(settings_.iso.output_dir));
    iso_state_.disk_free_bytes = st.isValid() ? uint64_t(std::max<qint64>(0, st.bytesAvailable()))
                                              : uint64_t(128ULL * 1024 * 1024 * 1024);

    append_log_locked("obs-lanvid initialized (Phase 1 Interactive UI Preview · Protocol LVSP v1 / LVC v3.0.0)");
    append_log_locked("Multi-Cam Hub active on UDP :" + std::to_string(settings_.multicam.base_port) +
                      " (3 demo cameras connected)");
}

void MockLanVidBackend::append_log_locked(const std::string& msg) {
    const std::string ts = QTime::currentTime().toString("HH:mm:ss").toStdString();
    logs_.push_back("[" + ts + "] " + msg);
    while (logs_.size() > 150) logs_.pop_front();
}

void MockLanVidBackend::sync_slot_ports_locked() {
    for (size_t i = 0; i < slots_.size(); ++i) {
        slots_[i].listen_port = settings_.multicam.port_mode == MultiCamPortMode::SequentialPorts
                                    ? uint16_t(settings_.multicam.base_port + 2 * i)
                                    : settings_.multicam.base_port;
    }
}

std::string MockLanVidBackend::preferred_lan_ip_locked() const {
    if (!settings_.network.primary_nic_ip.empty() && settings_.network.primary_nic_ip != "0.0.0.0") {
        return settings_.network.primary_nic_ip;
    }
    const auto nics = enumerate_real_nics(false);
    for (const auto& n : nics) {
        if (n.is_up && !n.ipv4.empty() && n.type != NetInterfaceType::Virtual) return n.ipv4;
    }
    if (!nics.empty()) return nics.front().ipv4;
    return "198.51.100.10";
}

void MockLanVidBackend::tick() {
    std::lock_guard<std::mutex> lk(mu_);
    ++tick_counter_;
    const double t = double(tick_counter_) * 0.25;

    // Update active Multi-Cam slots & telemetry
    for (size_t i = 0; i < slots_.size(); ++i) {
        auto& s = slots_[i];
        s.vcam_active = multicam_running_ && settings_.videobus.publish_video_bus &&
                        s.streaming && i < settings_.videobus.vcam_count;

        if (!multicam_running_ || !s.streaming) continue;

        const double wave = std::sin(t * 1.1 + double(i) * 1.7);
        const double wave2 = std::cos(t * 0.6 + double(i) * 0.9);
        s.frames += 15;
        s.fps = 59.94 + wave * 0.08;
        const double base_mbps = (s.codec == "DCT") ? 68.0 : (s.codec == "H.265" ? 22.0 : 18.0);
        s.bitrate_mbps = std::max(1.0, base_mbps + wave * (base_mbps * 0.06));
        const double base_lat = (s.codec == "DCT") ? 3.2 : 12.8;
        s.latency_ms = std::max(1.2, base_lat + wave2 * 1.1);
        s.playout_jitter_ms = std::max(0.1, 1.4 + std::abs(wave) * 1.8);
        s.playout_effective_ms = s.playout_fixed_mode
                                     ? double(s.playout_delay_ms)
                                     : std::clamp(double(s.playout_delay_ms) + s.playout_jitter_ms * 2.5, 5.0, 200.0);
        s.audio_peak_dbfs = float(-26.0 + (wave * 0.5 + 0.5) * 18.0);

        const std::string key = "rx_slot_" + std::to_string(i);
        auto& tel = telemetry_[key];
        tel.stream_key = key;
        tel.display_name = "RX · " + s.label + " (" + s.sender_ip + ")";
        tel.is_sender = false;
        tel.state = StreamState::Connected;
        tel.width = s.width;
        tel.height = s.height;
        tel.active_quality = 82;
        tel.fps = s.fps;
        tel.bitrate_mbps = s.bitrate_mbps;
        tel.latency_p50_ms = s.latency_ms;
        tel.latency_p99_ms = s.latency_ms + 3.2 + std::abs(wave) * 1.4;
        tel.encode_decode_ms = (s.codec == "DCT") ? 1.1 : 2.6;
        tel.jitter_ms = s.playout_jitter_ms;
        tel.packet_loss_pct = (tick_counter_ % 29 == 0) ? 0.08 : 0.0;
        tel.frames_total = s.frames;
        tel.packets_total += uint64_t(s.bitrate_mbps * 22.0);
        if (tick_counter_ % 29 == 0) tel.fec_recovered += 1;
        tel.audio_packets += 50;
        tel.audio_kbps = 1536.0;
        tel.audio_buffer_ms = s.audio_target_ms + wave2 * 0.7;
        tel.audio_peak_l_dbfs = s.audio_peak_dbfs;
        tel.audio_peak_r_dbfs = s.audio_peak_dbfs - 1.4f;
        tel.active_codec = (s.codec == "DCT") ? CodecType::LanVidDct
                           : (s.codec == "H.265") ? CodecType::H265
                                                  : CodecType::H264;
        tel.codec_is_hardware = s.codec_is_hw;
        tel.target_bitrate_kbps = uint32_t(s.bitrate_mbps * 1000.0);
        tel.codec_backend = (s.codec == "DCT")
                                ? "LVC SIMD (NEON/AVX2)"
#if defined(__APPLE__)
                                : "Apple VideoToolbox (IOSurface Zero-Copy)";
#elif defined(_WIN32)
                                : "Media Foundation D3D11";
#else
                                : "FFmpeg VAAPI / NVDEC";
#endif
        push_history(tel.latency_history, tel.latency_p50_ms);
        push_history(tel.bitrate_history, tel.bitrate_mbps);
        push_history(tel.loss_history, tel.packet_loss_pct);
    }

    // Update TX telemetry (Main & Preview)
    auto update_tx = [&](bool is_preview, bool running, const SenderChannelConfig& cfg) {
        const std::string key = is_preview ? "tx_preview" : "tx_main";
        auto& tel = telemetry_[key];
        tel.stream_key = key;
        tel.display_name = is_preview ? "TX · OBS Preview (" + cfg.dest_ip + ":" + std::to_string(cfg.dest_port) + ")"
                                      : "TX · OBS Program (" + cfg.dest_ip + ":" + std::to_string(cfg.dest_port) + ")";
        tel.is_sender = true;
        tel.state = running ? StreamState::Connected : StreamState::Stopped;
        if (!running) {
            tel.fps = 0.0;
            tel.bitrate_mbps = 0.0;
            return;
        }
        const double wave = std::sin(t * 0.9 + (is_preview ? 2.1 : 0.0));
        tel.width = cfg.width;
        tel.height = cfg.height;
        tel.fps = cfg.fps - std::abs(wave) * 0.05;
        tel.active_codec = cfg.codec;
        tel.codec_is_hardware = (cfg.codec != CodecType::LanVidDct);
        tel.active_quality = cfg.adaptive_quality ? std::clamp(cfg.q_max - int(std::abs(wave) * 5), cfg.q_min, cfg.q_max)
                                                  : cfg.quality;
        tel.target_bitrate_kbps = cfg.bitrate_kbps;
        const double target_mbps = (cfg.codec == CodecType::LanVidDct)
                                       ? (double(tel.active_quality) * 0.85)
                                       : (double(cfg.bitrate_kbps) / 1000.0);
        tel.bitrate_mbps = std::max(0.5, target_mbps + wave * (target_mbps * 0.05));
        tel.encode_decode_ms = (cfg.codec == CodecType::LanVidDct) ? 1.4 : 2.9;
        tel.latency_p50_ms = tel.encode_decode_ms + 1.8;
        tel.latency_p99_ms = tel.latency_p50_ms + 1.9;
        tel.frames_total += 15;
        tel.packets_total += uint64_t(tel.bitrate_mbps * 22.0);
        if (!cfg.secondary_nic_ip.empty() && tick_counter_ % 40 == 0) {
            tel.failover_packets += 2;
            tel.secondary_bytes += 2600;
        }
        tel.audio_packets += cfg.audio_enabled ? 50 : 0;
        tel.audio_kbps = cfg.audio_enabled ? (cfg.audio_format == AudioFormat::Float32 ? 3072.0 : 1536.0) : 0.0;
        tel.audio_buffer_ms = 5.0;
        tel.audio_peak_l_dbfs = float(-16.0 + wave * 6.0);
        tel.audio_peak_r_dbfs = float(-17.5 + wave * 6.0);
        tel.codec_backend = (cfg.codec == CodecType::LanVidDct)
                                ? "LVC SIMD Encoder"
#if defined(__APPLE__)
                                : "Apple VideoToolbox HW";
#elif defined(_WIN32)
                                : "Media Foundation D3D11 HW";
#else
                                : "FFmpeg NVENC / VAAPI";
#endif
        push_history(tel.latency_history, tel.latency_p50_ms);
        push_history(tel.bitrate_history, tel.bitrate_mbps);
        push_history(tel.loss_history, 0.0);
    };

    update_tx(false, main_tx_running_, settings_.main_output);
    update_tx(true, preview_tx_running_, settings_.preview_output);

    // Update Intercom live animation
    intercom_live_.server_running = settings_.tally_intercom.enabled;
    intercom_live_.bound_port = settings_.tally_intercom.bind_port;
    intercom_live_.director_speaking = settings_.tally_intercom.enabled &&
                                       (settings_.tally_intercom.talk_active || settings_.tally_intercom.all_call);
    intercom_live_.ducking_gain = (intercom_live_.director_speaking && settings_.tally_intercom.duck_program_enabled)
                                      ? 0.25f
                                      : 1.0f;
    intercom_live_.tx_peak_dbfs = intercom_live_.director_speaking
                                      ? float(-14.0 + std::sin(t * 4.5) * 7.0)
                                      : -96.0f;

    bool any_op_speaking = false;
    for (size_t i = 0; i < tally_cams_.size(); ++i) {
        auto& c = tally_cams_[i];
        c.tally_tx_count += settings_.tally_intercom.enabled ? 1 : 0;
        c.operator_speaking = settings_.tally_intercom.enabled && c.listen_from_cam &&
                              ((tick_counter_ / 16) % 5 == i);
        c.voice_peak_dbfs = c.operator_speaking ? float(-18.0 + std::sin(t * 5.0 + double(i)) * 8.0) : -96.0f;
        if (c.operator_speaking) {
            any_op_speaking = true;
            c.intercom_rx_pkts += 25;
            intercom_live_.rx_packets += 25;
        }
        if (intercom_live_.director_speaking && (c.talk_to_cam || settings_.tally_intercom.all_call)) {
            c.intercom_tx_pkts += 25;
            intercom_live_.tx_packets += 25;
            if (settings_.tally_intercom.wifi_redundancy) {
                intercom_live_.duplicates_dropped += 25;
            }
        }
    }
    intercom_live_.rx_peak_dbfs = (any_op_speaking && !settings_.tally_intercom.listen_muted)
                                      ? float(-16.0 + std::cos(t * 4.0) * 6.0)
                                      : -96.0f;

    // Update ISO Recording stats & SMPTE timecode
    bool any_rec = false;
    for (auto& st : iso_state_.slot_stats) {
        if (!st.recording) continue;
        any_rec = true;
        st.waiting_for_keyframe = false;
        st.duration_us += 250000;
        st.frames += 15;
        const double mb_per_s = 2.4 + double(st.slot_index % 3) * 0.6;
        st.write_mbps = mb_per_s;
        st.bytes += uint64_t(mb_per_s * 0.25 * 1024.0 * 1024.0);
    }
    if (iso_state_.program_stats.recording) {
        any_rec = true;
        iso_state_.program_stats.waiting_for_keyframe = false;
        iso_state_.program_stats.duration_us += 250000;
        iso_state_.program_stats.frames += 15;
        iso_state_.program_stats.write_mbps = 3.1;
        iso_state_.program_stats.bytes += uint64_t(3.1 * 0.25 * 1024.0 * 1024.0);
    }
    iso_state_.recording_any = any_rec;
    if (any_rec) {
        ++iso_elapsed_ticks_;
        const uint64_t total_frames = iso_elapsed_ticks_ * 15;
        const uint64_t ff = total_frames % 60;
        const uint64_t total_s = total_frames / 60;
        const uint64_t ss = total_s % 60;
        const uint64_t mm = (total_s / 60) % 60;
        const uint64_t hh = (total_s / 3600) % 24;
        char tc[32];
        std::snprintf(tc, sizeof(tc), "%02llu:%02llu:%02llu:%02llu",
                      static_cast<unsigned long long>(hh),
                      static_cast<unsigned long long>(mm),
                      static_cast<unsigned long long>(ss),
                      static_cast<unsigned long long>(ff));
        iso_state_.session_timecode = tc;
    }
}

RuntimeDiagnostics MockLanVidBackend::runtime_diagnostics() const {
    std::lock_guard<std::mutex> lk(mu_);
    RuntimeDiagnostics d;
    d.plugin_version = OBS_LANVID_VERSION;
    d.sdk_version = "3.0.0";
    d.protocol_version = "LVSP v1 / LVC";
    d.backend_mode = is_ukrainian() ? "Інтерактивний UI-прев'ю (Demo Mode · Етап 1)"
                                    : "Interactive UI Preview (Demo Mode · Phase 1)";
    d.platform_os = QSysInfo::prettyProductName().toStdString();
    d.hostname = QSysInfo::machineHostName().toStdString();
#if defined(__aarch64__) || defined(_M_ARM64)
    d.cpu_simd = settings_.network.enable_simd ? "ARM64 NEON" : "Scalar (SIMD Disabled)";
#else
    d.cpu_simd = settings_.network.enable_simd ? "x86_64 AVX2" : "Scalar (SIMD Disabled)";
#endif
    d.simd_enabled = settings_.network.enable_simd;
    d.hw_threads = std::max(1u, std::thread::hardware_concurrency());
    d.qos_dscp_ef_active = settings_.network.enable_qos_dscp;

#if defined(__APPLE__)
    const std::string hw = "Apple VideoToolbox (Zero-Copy IOSurface)";
#elif defined(_WIN32)
    const std::string hw = "Media Foundation (D3D11 VideoProcessor)";
#else
    const std::string hw = "FFmpeg libavcodec (NVENC / VAAPI)";
#endif
    d.codecs = {
        {CodecType::LanVidDct, "LanVid DCT (LVC, Intra-Only)", d.cpu_simd, d.cpu_simd, false, false, true},
        {CodecType::H264, "H.264 / AVC (Zero-Latency, B=0)", hw, hw, true, true, true},
        {CodecType::H265, "H.265 / HEVC (Zero-Latency, B=0)", hw, hw, true, true, true},
    };
    return d;
}

PluginSettings MockLanVidBackend::settings() const {
    std::lock_guard<std::mutex> lk(mu_);
    return settings_;
}

void MockLanVidBackend::apply_settings(const PluginSettings& s) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_ = s;
    set_language_preference(settings_.network.ui_language);
    sync_slot_ports_locked();
    iso_state_.video_bus_open = settings_.videobus.publish_video_bus;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Settings applied and saved.");
}

void MockLanVidBackend::apply_workflow_preset(WorkflowPreset preset) {
    std::lock_guard<std::mutex> lk(mu_);
    apply_preset_to_settings(settings_, preset);
    for (auto& s : slots_) {
        s.playout_delay_ms = settings_.multicam.default_playout_delay_ms;
        s.playout_fixed_mode = settings_.multicam.default_playout_fixed;
        s.audio_target_ms = settings_.multicam.default_audio_target_ms;
    }
    save_settings_to_file(config_path_, settings_);
    const char* name = preset == WorkflowPreset::UltraLowLatencyLanDct ? "Ultra-Low-Latency LAN (DCT)"
                       : preset == WorkflowPreset::WifiBroadcastH264   ? "Wi-Fi Broadcast (H.264 + FEC 6)"
                                                                       : "4K Studio Ethernet (HEVC)";
    append_log_locked(std::string("Applied preset: ") + name);
}

bool MockLanVidBackend::export_settings_json(const std::string& path) const {
    std::lock_guard<std::mutex> lk(mu_);
    return save_settings_to_file(path, settings_);
}

bool MockLanVidBackend::import_settings_json(const std::string& path) {
    PluginSettings loaded;
    if (!load_settings_from_file(path, loaded)) return false;
    apply_settings(loaded);
    return true;
}

void MockLanVidBackend::reset_defaults() {
    apply_settings(default_plugin_settings());
}

std::vector<NetInterfaceInfo> MockLanVidBackend::list_network_interfaces(bool include_disconnected) const {
    return enumerate_real_nics(include_disconnected);
}

std::vector<DiscoveredPeer> MockLanVidBackend::scan_lan_peers(int /*timeout_ms*/) {
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked("LAN discovery scan completed (ports :" +
                      std::to_string(settings_.network.discovery_port_video) + " / :" +
                      std::to_string(settings_.network.discovery_port_legacy) + ") -> " +
                      std::to_string(peers_.size()) + " peers");
    return peers_;
}

std::vector<DiscoveredPeer> MockLanVidBackend::last_discovered_peers() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peers_;
}

std::string MockLanVidBackend::build_connection_qr_uri() const {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string ip = preferred_lan_ip_locked();
    std::ostringstream os;
    os << "lanvid://connect?host=" << url_encode(ip)
       << "&vport=" << settings_.multicam.base_port;
    if (settings_.tally_intercom.enabled && settings_.tally_intercom.bind_port != 0) {
        os << "&tport=" << settings_.tally_intercom.bind_port;
    }
    if (!settings_.network.device_name.empty()) {
        os << "&name=" << url_encode(settings_.network.device_name);
    }
    return os.str();
}

void MockLanVidBackend::set_network_config(const NetworkConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.network = cfg;
    set_language_preference(cfg.ui_language);
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Network config updated (NIC=" + cfg.primary_nic_ip +
                      ", Failover=" + (cfg.secondary_nic_ip.empty() ? "Off" : cfg.secondary_nic_ip) + ")");
}

bool MockLanVidBackend::start_multicam(const MultiCamConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.multicam = cfg;
    multicam_running_ = true;
    sync_slot_ports_locked();
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Multi-Cam Hub started on :" + std::to_string(cfg.base_port) +
                      " (slots=" + std::to_string(cfg.max_slots) + ")");
    return true;
}

void MockLanVidBackend::stop_multicam() {
    std::lock_guard<std::mutex> lk(mu_);
    multicam_running_ = false;
    append_log_locked("Multi-Cam Hub stopped.");
}

bool MockLanVidBackend::is_multicam_running() const {
    std::lock_guard<std::mutex> lk(mu_);
    return multicam_running_;
}

std::vector<MultiCamSlotState> MockLanVidBackend::multicam_slots() const {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t n = std::min<size_t>(settings_.multicam.max_slots, slots_.size());
    return std::vector<MultiCamSlotState>(slots_.begin(), slots_.begin() + ptrdiff_t(n));
}

void MockLanVidBackend::set_slot_label(uint32_t slot, const std::string& label) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    slots_[slot].label = label;
    for (auto& tc : tally_cams_) {
        if (tc.camera_id == slots_[slot].camera_id) tc.label = label;
    }
    append_log_locked("Slot " + std::to_string(slot + 1) + " renamed to \"" + label + "\"");
}

void MockLanVidBackend::pin_slot(uint32_t slot, const std::string& ip) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    slots_[slot].pinned_ip = ip;
    append_log_locked("Slot " + std::to_string(slot + 1) +
                      (ip.empty() ? " unpinned" : (" pinned to IP " + ip)));
}

void MockLanVidBackend::release_slot(uint32_t slot) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    auto& s = slots_[slot];
    s.bound = false;
    s.streaming = false;
    s.sender_ip.clear();
    s.source_name.clear();
    s.fps = 0.0;
    s.bitrate_mbps = 0.0;
    s.latency_ms = 0.0;
    s.tally = TallyState::Standby;
    append_log_locked("Slot " + std::to_string(slot + 1) + " released.");
}

void MockLanVidBackend::set_slot_playout(uint32_t slot, uint32_t delay_ms, bool fixed_mode) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    slots_[slot].playout_delay_ms = std::clamp(delay_ms, 5u, 250u);
    slots_[slot].playout_fixed_mode = fixed_mode;
    append_log_locked("Slot " + std::to_string(slot + 1) + " playout -> " +
                      std::to_string(slots_[slot].playout_delay_ms) + " ms (" +
                      (fixed_mode ? "Fixed" : "Adaptive Wi-Fi") + ")");
}

void MockLanVidBackend::set_slot_audio(uint32_t slot, double target_ms, float volume) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    slots_[slot].audio_target_ms = std::clamp(target_ms, 5.0, 60.0);
    slots_[slot].audio_volume = std::clamp(volume, 0.0f, 1.5f);
}

void MockLanVidBackend::set_slot_concealment(uint32_t slot, ConcealmentMode mode) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return;
    slots_[slot].conceal_mode = mode;
}

void MockLanVidBackend::set_program_slot(int slot) {
    std::lock_guard<std::mutex> lk(mu_);
    program_slot_ = slot;
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (int(i) == program_slot_) {
            slots_[i].tally = TallyState::Program;
        } else if (int(i) == preview_slot_) {
            slots_[i].tally = TallyState::Preview;
        } else {
            slots_[i].tally = TallyState::Standby;
        }
        for (auto& tc : tally_cams_) {
            if (tc.camera_id == slots_[i].camera_id && !tc.manual_override) {
                tc.tally_state = slots_[i].tally;
            }
        }
    }
    append_log_locked("Program Tally switched to Slot " + std::to_string(slot + 1));
}

void MockLanVidBackend::set_preview_slot(int slot) {
    std::lock_guard<std::mutex> lk(mu_);
    preview_slot_ = slot;
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (int(i) == program_slot_) {
            slots_[i].tally = TallyState::Program;
        } else if (int(i) == preview_slot_) {
            slots_[i].tally = TallyState::Preview;
        } else {
            slots_[i].tally = TallyState::Standby;
        }
        for (auto& tc : tally_cams_) {
            if (tc.camera_id == slots_[i].camera_id && !tc.manual_override) {
                tc.tally_state = slots_[i].tally;
            }
        }
    }
}

void MockLanVidBackend::force_slot_idr(uint32_t slot) {
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked("Requested immediate IDR keyframe for Slot " + std::to_string(slot + 1));
}

bool MockLanVidBackend::save_slot_screenshot(uint32_t slot, const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::WriteOnly)) return false;
    // Write a valid 320x180 binary PPM preview card
    const int w = 320, h = 180;
    const QByteArray hdr = QString("P6\n%1 %2\n255\n").arg(w).arg(h).toUtf8();
    f.write(hdr);
    std::vector<uint8_t> rgb(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (size_t(y) * size_t(w) + size_t(x)) * 3;
            rgb[idx + 0] = uint8_t(24 + (x * 40) / w);
            rgb[idx + 1] = uint8_t(28 + (y * 50) / h);
            rgb[idx + 2] = uint8_t(48 + ((slot * 37) % 120));
        }
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), qint64(rgb.size()));
    append_log_locked("Saved screenshot for Slot " + std::to_string(slot + 1) + " -> " + path);
    return true;
}

CameraControlState MockLanVidBackend::camera_control_state(uint32_t camera_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = cam_controls_.find(camera_id);
    if (it != cam_controls_.end()) return it->second;
    CameraControlState def;
    def.camera_id = camera_id;
    return def;
}

bool MockLanVidBackend::send_camera_control(const CameraControlState& ctl) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = ctl;
    next.revision = cam_controls_[ctl.camera_id].revision + 1;
    cam_controls_[ctl.camera_id] = next;
    append_log_locked("Camera Control -> cam_id=" + std::to_string(ctl.camera_id) +
                      " lens=" + std::to_string(int(ctl.lens)) +
                      " zoom=" + std::to_string(ctl.zoom_x100 / 100.0).substr(0, 4) + "x" +
                      " af=" + (ctl.focus_auto ? "ON" : "MF"));
    return true;
}

VideoConfigSyncState MockLanVidBackend::video_config_sync_state(uint32_t camera_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = cam_configs_.find(camera_id);
    if (it != cam_configs_.end()) return it->second;
    VideoConfigSyncState def;
    def.camera_id = camera_id;
    return def;
}

bool MockLanVidBackend::send_video_config_sync(const VideoConfigSyncState& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = cfg;
    next.config_revision = cam_configs_[cfg.camera_id].config_revision + 1;
    next.sync_ack = true;
    cam_configs_[cfg.camera_id] = next;
    for (auto& s : slots_) {
        if (s.camera_id == cfg.camera_id) {
            s.assigned_cam_number = cfg.assigned_cam_number;
            s.assigned_cam_tag = cfg.assigned_cam_tag;
            s.badge_rgba = cfg.badge_accent_rgba;
            s.playout_delay_ms = cfg.video_delay_ms;
            s.playout_fixed_mode = cfg.fixed_delay_mode;
            s.codec = cfg.codec == CodecType::LanVidDct ? "DCT"
                      : (cfg.codec == CodecType::H265 ? "H.265" : "H.264");
            s.fps = double(cfg.target_fps);
            s.config_synced = true;
        }
    }
    for (auto& tc : tally_cams_) {
        if (tc.camera_id == cfg.camera_id) {
            tc.assigned_cam_number = cfg.assigned_cam_number;
            tc.assigned_cam_tag = cfg.assigned_cam_tag;
            tc.config_synced = true;
        }
    }
    append_log_locked("VideoConfigSync rev=" + std::to_string(next.config_revision) +
                      " -> cam_id=" + std::to_string(cfg.camera_id) +
                      " tag=\"" + cfg.assigned_cam_tag + "\"");
    return true;
}

bool MockLanVidBackend::request_camera_keyframe(uint32_t camera_id) {
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked("Smart IDR request sent to cam_id=" + std::to_string(camera_id));
    return true;
}

bool MockLanVidBackend::start_sender(bool is_preview, const SenderChannelConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
    dst = cfg;
    dst.enabled = true;
    if (is_preview) preview_tx_running_ = true;
    else main_tx_running_ = true;
    save_settings_to_file(config_path_, settings_);
    append_log_locked(std::string(is_preview ? "Preview" : "Main") + " TX started -> " +
                      cfg.dest_ip + ":" + std::to_string(cfg.dest_port));
    return true;
}

void MockLanVidBackend::stop_sender(bool is_preview) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
    dst.enabled = false;
    if (is_preview) preview_tx_running_ = false;
    else main_tx_running_ = false;
    save_settings_to_file(config_path_, settings_);
    append_log_locked(std::string(is_preview ? "Preview" : "Main") + " TX stopped.");
}

bool MockLanVidBackend::is_sender_running(bool is_preview) const {
    std::lock_guard<std::mutex> lk(mu_);
    return is_preview ? preview_tx_running_ : main_tx_running_;
}

void MockLanVidBackend::update_sender_live(bool is_preview, int quality, uint32_t bitrate_kbps,
                                           int fec_group_size, bool aimd_enabled, int q_min, int q_max) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
    dst.quality = std::clamp(quality, 1, 100);
    dst.bitrate_kbps = std::clamp(bitrate_kbps, 250u, 150000u);
    dst.fec_group_size = std::clamp(fec_group_size, 0, 16);
    dst.adaptive_quality = aimd_enabled;
    dst.q_min = std::clamp(q_min, 1, 100);
    dst.q_max = std::clamp(q_max, dst.q_min, 100);
}

void MockLanVidBackend::force_sender_keyframe(bool is_preview) {
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked(std::string("Forced IDR keyframe on ") + (is_preview ? "Preview" : "Main") + " TX");
}

bool MockLanVidBackend::start_tally_intercom(const TallyIntercomConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom = cfg;
    settings_.tally_intercom.enabled = true;
    intercom_live_.server_running = true;
    intercom_live_.bound_port = cfg.bind_port;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Tally & Intercom server listening on UDP :" + std::to_string(cfg.bind_port));
    return true;
}

void MockLanVidBackend::stop_tally_intercom() {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom.enabled = false;
    intercom_live_.server_running = false;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Tally & Intercom server stopped.");
}

IntercomLiveState MockLanVidBackend::intercom_live_state() const {
    std::lock_guard<std::mutex> lk(mu_);
    return intercom_live_;
}

std::vector<TallyCameraState> MockLanVidBackend::tally_cameras() const {
    std::lock_guard<std::mutex> lk(mu_);
    return tally_cams_;
}

std::vector<AudioDeviceInfo> MockLanVidBackend::list_audio_devices() const {
    return {
        {"default_in", "OS Default Microphone", true, true, 48000, 1},
        {"usb_headset_in", "Director Headset Mic (48 kHz)", false, true, 48000, 1},
        {"interface_in", "Studio Audio Interface Ch 1", false, true, 48000, 2},
        {"default_out", "OS Default Headphones", true, false, 48000, 2},
        {"usb_headset_out", "Director Headset Output (IFB)", false, false, 48000, 2},
        {"interface_out", "Studio Control Room Phones", false, false, 48000, 2},
    };
}

void MockLanVidBackend::set_camera_tally(uint32_t camera_id, TallyState state, const std::string& label,
                                         bool rec_trigger, bool high_bright, bool manual_override) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& tc : tally_cams_) {
        if (tc.camera_id == camera_id) {
            tc.tally_state = state;
            if (!label.empty()) tc.label = label;
            tc.rec_trigger = rec_trigger;
            tc.high_bright = high_bright;
            tc.manual_override = manual_override;
        }
    }
    for (auto& s : slots_) {
        if (s.camera_id == camera_id) {
            s.tally = state;
        }
    }
}

void MockLanVidBackend::set_camera_intercom(uint32_t camera_id, bool talk_to_cam, bool listen_from_cam,
                                            bool all_call) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom.all_call = all_call;
    for (auto& tc : tally_cams_) {
        if (tc.camera_id == camera_id) {
            tc.talk_to_cam = talk_to_cam;
            tc.listen_from_cam = listen_from_cam;
        }
    }
}

void MockLanVidBackend::set_director_intercom_state(bool talk_active, bool latch_mode, bool all_call,
                                                    bool listen_muted, float rx_gain, float sidetone_gain) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom.talk_active = talk_active;
    settings_.tally_intercom.latch_mode = latch_mode;
    settings_.tally_intercom.all_call = all_call;
    settings_.tally_intercom.listen_muted = listen_muted;
    settings_.tally_intercom.rx_gain = std::clamp(rx_gain, 0.0f, 2.0f);
    settings_.tally_intercom.sidetone_gain = std::clamp(sidetone_gain, 0.0f, 1.0f);
}

void MockLanVidBackend::set_tally_intercom_config(const TallyIntercomConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom = cfg;
    save_settings_to_file(config_path_, settings_);
}

bool MockLanVidBackend::start_iso_all(const IsoSessionConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.iso = cfg;
    iso_elapsed_ticks_ = 0;
    const std::string ext = iso_ext(cfg.container);
    iso_state_.session_dir = QDir(QString::fromStdString(cfg.output_dir))
                                 .filePath(QString::fromStdString(cfg.session_name + "_Session"))
                                 .toStdString();
    iso_state_.slot_stats.clear();
    const size_t n = std::min<size_t>(settings_.multicam.max_slots, slots_.size());
    for (size_t i = 0; i < n; ++i) {
        if (!slots_[i].streaming) continue;
        if ((cfg.slot_mask & (1u << i)) == 0) continue;
        IsoSlotState st;
        st.slot_index = int32_t(i);
        st.label = slots_[i].label;
        st.recording = true;
        st.waiting_for_keyframe = false;
        st.path = iso_state_.session_dir + "/CAM" + std::to_string(i + 1) + "." + ext;
        iso_state_.slot_stats.push_back(st);
        slots_[i].recording = true;
    }
    iso_state_.program_stats = {};
    iso_state_.program_stats.slot_index = -1;
    iso_state_.program_stats.label = "PGM_Master";
    if (cfg.record_program) {
        iso_state_.program_stats.recording = true;
        iso_state_.program_stats.path = iso_state_.session_dir + "/PGM_Master." + ext;
    }
    iso_state_.recording_any = !iso_state_.slot_stats.empty() || iso_state_.program_stats.recording;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("ISO REC ALL started -> " + iso_state_.session_dir);
    return true;
}

void MockLanVidBackend::stop_iso_all() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& st : iso_state_.slot_stats) st.recording = false;
    iso_state_.program_stats.recording = false;
    for (auto& s : slots_) s.recording = false;
    iso_state_.recording_any = false;
    append_log_locked("ISO REC ALL stopped (timecode " + iso_state_.session_timecode + ")");
}

bool MockLanVidBackend::set_iso_slot_recording(uint32_t slot, bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    if (slot >= slots_.size()) return false;
    slots_[slot].recording = on;
    for (auto& st : iso_state_.slot_stats) {
        if (st.slot_index == int32_t(slot)) {
            st.recording = on;
            return true;
        }
    }
    if (on) {
        IsoSlotState st;
        st.slot_index = int32_t(slot);
        st.label = slots_[slot].label;
        st.recording = true;
        st.path = settings_.iso.output_dir + "/CAM" + std::to_string(slot + 1) + "." +
                  iso_ext(settings_.iso.container);
        iso_state_.slot_stats.push_back(st);
    }
    return true;
}

void MockLanVidBackend::set_iso_config(const IsoSessionConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.iso = cfg;
    const QStorageInfo st(QString::fromStdString(cfg.output_dir));
    if (st.isValid()) {
        iso_state_.disk_free_bytes = uint64_t(std::max<qint64>(0, st.bytesAvailable()));
    }
    save_settings_to_file(config_path_, settings_);
}

void MockLanVidBackend::set_videobus_config(const VideoBusConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.videobus = cfg;
    iso_state_.video_bus_open = cfg.publish_video_bus;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("VideoBus (" + cfg.video_bus_name + ") -> " +
                      (cfg.publish_video_bus ? ("OPEN (" + std::to_string(cfg.vcam_count) + " cams)") : "CLOSED"));
}

IsoVideoBusLiveState MockLanVidBackend::iso_videobus_state() const {
    std::lock_guard<std::mutex> lk(mu_);
    return iso_state_;
}

std::vector<StreamTelemetry> MockLanVidBackend::all_stream_telemetry() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<StreamTelemetry> out;
    out.reserve(telemetry_.size());
    for (const auto& kv : telemetry_) out.push_back(kv.second);
    return out;
}

std::vector<std::string> MockLanVidBackend::recent_logs() const {
    std::lock_guard<std::mutex> lk(mu_);
    return std::vector<std::string>(logs_.begin(), logs_.end());
}

void MockLanVidBackend::set_add_source_callback(AddSourceCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    add_source_cb_ = std::move(cb);
}

bool MockLanVidBackend::request_add_obs_source(uint32_t slot_index, const std::string& source_name) {
    AddSourceCallback cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cb = add_source_cb_;
    }
    if (cb) {
        const bool ok = cb(slot_index, source_name);
        std::lock_guard<std::mutex> lk(mu_);
        append_log_locked(std::string(ok ? "Added OBS Source: " : "Failed to add OBS Source: ") + source_name);
        return ok;
    }
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked("Preview mode: would add OBS Source \"" + source_name + "\" (Slot " +
                      std::to_string(slot_index + 1) + ")");
    return true;
}

}  // namespace obs_lanvid
