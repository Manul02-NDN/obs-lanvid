#include "core/sdk_backend.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QTime>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>
#include <thread>

#include <lanvid/lanvid_sdk.h>

#include "core/lanvid_config.hpp"
#include "core/lanvid_i18n.hpp"
#include "core/color_match_bridge.hpp"

namespace obs_lanvid {

namespace {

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

void push_history(std::deque<double>& q, double v, size_t max_len = 48) {
    q.push_back(v);
    while (q.size() > max_len) q.pop_front();
}

template <size_t N>
void copy_cstr(char (&dst)[N], const std::string& src) {
    std::snprintf(dst, N, "%s", src.c_str());
}

std::string trim_ws(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool parse_ip_port(const std::string& token, uint16_t default_port, std::string& out_ip, uint16_t& out_port) {
    const std::string t = trim_ws(token);
    if (t.empty()) return false;
    const size_t colon = t.rfind(':');
    if (colon != std::string::npos) {
        const std::string ip = trim_ws(t.substr(0, colon));
        const std::string pstr = trim_ws(t.substr(colon + 1));
        if (ip.empty() || pstr.empty()) return false;
        try {
            const int p = std::stoi(pstr);
            if (p <= 0 || p > 65535) return false;
            out_ip = ip;
            out_port = uint16_t(p);
            return true;
        } catch (...) {
            return false;
        }
    }
    if (default_port == 0 || t.find('.') == std::string::npos) return false;
    out_ip = t;
    out_port = default_port;
    return true;
}

std::vector<std::string> split_targets_csv(const std::string& csv) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= csv.size()) {
        size_t end = csv.find_first_of(",;\n", start);
        if (end == std::string::npos) end = csv.size();
        const std::string tok = trim_ws(csv.substr(start, end - start));
        if (!tok.empty()) out.push_back(tok);
        if (end == csv.size()) break;
        start = end + 1;
    }
    return out;
}

}  // namespace

SdkLanVidBackend::SdkLanVidBackend() : config_path_(default_config_file_path()) {
    lv_init();
    settings_ = default_plugin_settings();
    load_settings_from_file(config_path_, settings_);
    global_color_match_bridge().init_from_saved(settings_.auto_color_match.mode,
                                                settings_.auto_color_match.master_stream_id,
                                                settings_.auto_color_match.allow_physical_ctrl);
    set_language_preference(settings_.network.ui_language);
    lv_set_simd_enabled(settings_.network.enable_simd ? 1 : 0);

    mc_ = lv_multicam_create();
    tx_main_ = lv_sender_create();
    tx_pvw_ = lv_sender_create();

    {
        std::lock_guard<std::mutex> lk(mu_);
        append_log_locked(std::string("LanVid Video SDK v") + lv_get_version_string() +
                          " initialized (SIMD: " + lv_get_cpu_simd_info() + ")");
    }

    // Start Multi-Cam Hub & Tally/Intercom server automatically according to persisted settings
    start_multicam(settings_.multicam);
    if (settings_.tally_intercom.enabled) {
        start_tally_intercom(settings_.tally_intercom);
    }
    start_poll_thread();
}

SdkLanVidBackend::~SdkLanVidBackend() {
    // Tear down runtime threads, audio queues, sockets, and SDK handles cleanly
    // WITHOUT clobbering persisted user preferences (e.g., tally_intercom.enabled) on disk.
    tx_main_running_.store(false, std::memory_order_release);
    tx_pvw_running_.store(false, std::memory_order_release);
    if (tx_main_) {
        std::lock_guard<std::mutex> lk(tx_main_mu_);
        lv_sender_stop(tx_main_);
    }
    if (tx_pvw_) {
        std::lock_guard<std::mutex> lk(tx_pvw_mu_);
        lv_sender_stop(tx_pvw_);
    }

    stop_poll_thread();
    global_color_match_bridge().shutdown_and_release_leader();
    intercom_audio_.stop();
    advertiser_.stop();
    // Stop MultiCam BEFORE destroying Tally so no in-flight IDR/telemetry callback can race teardown.
    {
        std::lock_guard<std::mutex> lk(mu_);
        std::unique_lock<std::shared_mutex> mlk(mc_life_mu_);
        if (mc_ && mc_running_.load(std::memory_order_acquire)) {
            mc_running_.store(false, std::memory_order_release);
            lv_multicam_stop(mc_);
        }
    }
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) {
            lv_tally_intercom_destroy(tally_);
            tally_ = nullptr;
        }
    }

    if (tx_main_) {
        lv_sender_destroy(tx_main_);
        tx_main_ = nullptr;
    }
    if (tx_pvw_) {
        lv_sender_destroy(tx_pvw_);
        tx_pvw_ = nullptr;
    }
    {
        std::unique_lock<std::shared_mutex> mlk(mc_life_mu_);
        if (mc_) {
            lv_multicam_destroy(mc_);
            mc_ = nullptr;
        }
    }
    lv_shutdown();
}

void SdkLanVidBackend::append_log_locked(const std::string& msg) {
    const std::string ts = QTime::currentTime().toString("HH:mm:ss").toStdString();
    logs_.push_back("[" + ts + "] " + msg);
    while (logs_.size() > 200) logs_.pop_front();
}

std::string SdkLanVidBackend::preferred_lan_ip_locked() const {
    if (!settings_.network.primary_nic_ip.empty() && settings_.network.primary_nic_ip != "0.0.0.0") {
        return settings_.network.primary_nic_ip;
    }
    LvNetInterfaceInfo raw[32]{};
    const int n = lv_net_list_interfaces_ex(raw, 32, 0, 0);
    auto to_lower = [](std::string s) {
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    auto is_virtual_or_apipa = [&](const LvNetInterfaceInfo& inf) -> bool {
        if (inf.type == LV_NET_IFACE_VIRTUAL) return true;
        const std::string ip(inf.ipv4_address);
        if (ip.rfind("169.254.", 0) == 0 || ip.rfind("127.", 0) == 0) return true;
        const std::string sn = to_lower(inf.system_name);
        static const char* const kSkipPfx[] = {
            "lo", "vmenet", "bridge", "utun", "awdl", "llw", "feth", "anpi",
            "docker", "vmnet", "vbox", "tailscale", "virbr", "br-", "veth",
            "tun", "tap", "wg", "zt", "podman", "lxc", "cni", "flannel", "cali", "waydroid"
        };
        for (const char* p : kSkipPfx) {
            if (sn.rfind(p, 0) == 0) return true;
        }
        // On Windows, system_name is a GUID; virtual/VM/VPN adapters must also be checked via friendly_name.
        const std::string fn = to_lower(inf.friendly_name);
        static const char* const kSkipSubstr[] = {
            "virtual", "vmware", "virtualbox", "vbox", "hyper-v", "vethernet",
            "wsl", "docker", "tailscale", "zerotier", "wireguard", "wintun",
            "tap-windows", "openvpn", "bluetooth", "npcap", "loopback", "cloudflare", "warp"
        };
        for (const char* k : kSkipSubstr) {
            if (fn.find(k) != std::string::npos) return true;
        }
        return false;
    };
    // Prefer physical Ethernet, then USB Ethernet, then Wi-Fi, skipping VM/tunnel/link-local adapters.
    for (int pass = 0; pass < 3; ++pass) {
        for (int i = 0; i < n; ++i) {
            if (!raw[i].is_up || !raw[i].ipv4_address[0] || is_virtual_or_apipa(raw[i])) continue;
            if (pass == 0 && raw[i].type != LV_NET_IFACE_ETHERNET) continue;
            if (pass == 1 && raw[i].type != LV_NET_IFACE_USB_ETHERNET) continue;
            return raw[i].ipv4_address;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (raw[i].is_up && raw[i].ipv4_address[0] && std::string(raw[i].ipv4_address).rfind("169.254.", 0) != 0) {
            return raw[i].ipv4_address;
        }
    }
    return "127.0.0.1";
}

void SdkLanVidBackend::restart_advertiser_locked() {
    advertiser_.stop();
    if (!settings_.network.enable_udp_discovery && !settings_.network.enable_mdns) return;
    const uint16_t d_vid = settings_.network.enable_udp_discovery ? settings_.network.discovery_port_video : 0;
    const uint16_t d_leg = settings_.network.enable_udp_discovery ? settings_.network.discovery_port_legacy : 0;
    const uint16_t tport = settings_.tally_intercom.enabled ? settings_.tally_intercom.bind_port : 0;
    const uint16_t vport = (mc_running_ && mc_bound_port_ != 0) ? mc_bound_port_ : settings_.multicam.base_port;
    const std::string adv_ip = preferred_lan_ip_locked();
    const bool ok = advertiser_.start(vport, settings_.network.device_name,
                                      d_vid, d_leg, settings_.network.primary_nic_ip,
                                      settings_.network.enable_mdns, lv_get_cpu_simd_info(), tport, adv_ip);
    append_log_locked(ok ? ("LAN Discovery advertiser active (video :" + std::to_string(vport) +
                            ", UDP :" + std::to_string(d_vid) + "/:" +
                            std::to_string(d_leg) + ", mDNS=" + (settings_.network.enable_mdns ? "ON" : "OFF") + ")")
                         : "LAN Discovery advertiser could not bind UDP discovery ports.");
}

void SdkLanVidBackend::start_poll_thread() {
    stop_poll_thread();
    poll_stop_.store(false, std::memory_order_release);
    poll_thread_ = std::thread([this]() {
        int retry_ticks = 0;
        int sync_ticks = 0;
        int color_ticks = 0;
        int idr_ticks = 0;
        std::array<uint64_t, 16> prev_slot_pkts{};
        while (!poll_stop_.load(std::memory_order_acquire)) {
            bool need_retry = false;
            const bool do_telemetry_sync = (++sync_ticks >= 20);  // 5 Hz (200 ms) instead of 100 Hz!
            if (do_telemetry_sync) sync_ticks = 0;
            {
                std::lock_guard<std::mutex> tlk(tally_mu_);
                if (tally_) {
                    lv_tally_intercom_poll(tally_);
                    if (do_telemetry_sync && mc_ && mc_running_.load(std::memory_order_acquire)) {
                        std::shared_lock<std::shared_mutex> mlk(mc_life_mu_);
                        if (mc_ && mc_running_.load(std::memory_order_acquire)) {
                            lv_multicam_sync_tally_telemetry(mc_, tally_);
                        }
                    }
                    retry_ticks = 0;
                } else if (++retry_ticks >= 200) {  // ~2 s auto-retry if :5022 was temporarily busy
                    retry_ticks = 0;
                    need_retry = true;
                }
            }
            // Apply any camera-requested static/adaptive playout delay at 5 Hz once its slot binds.
            if (do_telemetry_sync) {
                std::lock_guard<std::mutex> lk(mu_);
                if (mc_ && mc_running_.load(std::memory_order_acquire) && !pending_cam_playout_.empty()) {
                    for (auto it = pending_cam_playout_.begin(); it != pending_cam_playout_.end();) {
                        if (apply_camera_playout_locked(it->first, it->second.delay_ms,
                                                        it->second.fixed_mode, it->second.config_rev)) {
                            it = pending_cam_playout_.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
            }
            if (need_retry) {
                TallyIntercomConfig retry_cfg;
                bool want_enabled = false;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    want_enabled = settings_.tally_intercom.enabled;
                    retry_cfg = settings_.tally_intercom;
                }
                if (want_enabled) {
                    start_tally_intercom(retry_cfg);
                }
            }
            // Fast IDR lock-on: if a slot is actively receiving packets on :5006 but awaiting its first
            // decoded frame (joined mid-GOP), nudge lv_multicam_force_idr once/sec (which already sends
            // both UDP PLI and Tally IDR request — no duplicate second Tally loop, and never spam dead slots!).
            if (++idr_ticks >= 100) {
                idr_ticks = 0;
                std::lock_guard<std::mutex> lk(mu_);
                if (mc_ && mc_running_.load(std::memory_order_acquire)) {
                    const uint32_t cnt = std::min<uint32_t>(lv_multicam_slot_count(mc_), 16u);
                    for (uint32_t i = 0; i < cnt; ++i) {
                        LV_MultiCamSlotInfo info{};
                        LV_MultiCamSlotExt ext{};
                        if (lv_multicam_get_slot_info(mc_, i, &info) != LV_OK) continue;
                        lv_multicam_get_slot_ext(mc_, i, &ext);
                        const bool packets_flowing = (ext.packets_total > prev_slot_pkts[i]);
                        prev_slot_pkts[i] = ext.packets_total;
                        if (info.bound && !info.streaming && packets_flowing) {
                            lv_multicam_force_idr(mc_, i);
                        }
                    }
                }
            }
            if (++color_ticks >= 10) { // 10 Hz Studio Auto Camera Match coordinator & leader failover
                color_ticks = 0;
                global_color_match_bridge().tick_service();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
}

void SdkLanVidBackend::stop_poll_thread() {
    poll_stop_.store(true, std::memory_order_release);
    if (poll_thread_.joinable()) poll_thread_.join();
}

void SdkLanVidBackend::tick() {
    std::lock_guard<std::mutex> lk(mu_);
    update_telemetry_histories_locked();
}

void SdkLanVidBackend::update_telemetry_histories_locked() {
    if (mc_ && mc_running_) {
        const uint32_t cnt = lv_multicam_slot_count(mc_);
        for (uint32_t i = 0; i < cnt; ++i) {
            LV_MultiCamSlotInfo info{};
            if (lv_multicam_get_slot_info(mc_, i, &info) != LV_OK) continue;
            const std::string key = "rx_slot_" + std::to_string(i);
            if (!info.bound && !info.streaming) {
                auto it = telemetry_.find(key);
                if (it != telemetry_.end()) {
                    it->second.state = StreamState::Stopped;
                    it->second.fps = 0.0;
                    it->second.bitrate_mbps = 0.0;
                    push_history(it->second.bitrate_history, 0.0);
                }
                continue;
            }
            LV_MultiCamSlotExt ext{};
            lv_multicam_get_slot_ext(mc_, i, &ext);

            auto& tel = telemetry_[key];
            tel.stream_key = key;
            tel.display_name = "RX · " + std::string(info.label) +
                               (info.sender_ip[0] ? (" (" + std::string(info.sender_ip) + ")") : "");
            tel.is_sender = false;
            tel.state = info.streaming ? StreamState::Connected : StreamState::Running;
            tel.width = info.width;
            tel.height = info.height;
            tel.fps = info.fps;
            tel.bitrate_mbps = info.bitrate_mbps;
            tel.latency_p50_ms = info.latency_ms;
            tel.latency_p99_ms = info.latency_ms + ext.playout_jitter_ms * 2.0;
            tel.jitter_ms = ext.playout_jitter_ms;
            tel.packet_loss_pct = ext.packet_loss_pct;
            tel.frames_total = info.frames;
            tel.frames_concealed = ext.frames_concealed;
            tel.packets_total = ext.packets_total;
            tel.fec_recovered = ext.fec_recovered;
            tel.crc_errors = ext.crc_errors;
            tel.late_packets = ext.late_packets;
            tel.audio_packets = ext.audio_packets;
            tel.audio_buffer_ms = ext.audio_buffer_ms;
            tel.audio_peak_l_dbfs = info.audio_peak_dbfs;
            tel.audio_peak_r_dbfs = info.audio_peak_dbfs;
            tel.codec_is_hardware = ext.decoder_is_hw != 0;
            tel.codec_backend = ext.decoder_backend[0] ? ext.decoder_backend : info.codec;
            tel.active_codec = (std::strcmp(info.codec, "DCT") == 0) ? CodecType::LanVidDct
                               : (std::strcmp(info.codec, "H.265") == 0 ? CodecType::H265 : CodecType::H264);
            push_history(tel.latency_history, tel.latency_p50_ms);
            push_history(tel.bitrate_history, tel.bitrate_mbps);
            push_history(tel.loss_history, tel.packet_loss_pct);
        }
    }

    auto sample_tx = [&](bool is_preview, LvSenderHandle* h, bool running, const SenderChannelConfig& cfg) {
        const std::string key = is_preview ? "tx_preview" : "tx_main";
        auto& tel = telemetry_[key];
        tel.stream_key = key;
        tel.display_name = (is_preview ? "TX · OBS Preview (" : "TX · OBS Program (") +
                           cfg.dest_ip + ":" + std::to_string(cfg.dest_port) + ")";
        tel.is_sender = true;
        if (!h || !running) {
            tel.state = StreamState::Stopped;
            tel.fps = 0.0;
            tel.bitrate_mbps = 0.0;
            return;
        }
        LV_StreamStats st{};
        lv_sender_get_stream_stats(h, &st);
        uint64_t fo_pkts = 0, sec_bytes = 0;
        lv_sender_get_failover_stats(h, &fo_pkts, &sec_bytes);

        tel.state = StreamState(st.state);
        tel.width = st.width;
        tel.height = st.height;
        tel.active_quality = st.active_quality;
        tel.fps = st.fps;
        tel.bitrate_mbps = st.bitrate_mbps;
        tel.latency_p50_ms = st.latency_p50_ms;
        tel.latency_p99_ms = st.latency_p99_ms;
        tel.encode_decode_ms = st.encode_ms;
        tel.packet_loss_pct = st.packet_loss_pct;
        tel.frames_total = st.frames_total;
        tel.frames_concealed = st.frames_concealed;
        tel.packets_total = st.packets_total;
        tel.fec_recovered = st.fec_recovered;
        tel.crc_errors = st.crc_errors;
        tel.late_packets = st.late_packets;
        tel.failover_packets = fo_pkts;
        tel.secondary_bytes = sec_bytes;
        tel.audio_packets = st.audio_packets;
        tel.audio_kbps = st.audio_kbps;
        tel.audio_buffer_ms = st.audio_buffer_ms;
        tel.active_codec = CodecType(st.active_codec);
        tel.codec_is_hardware = st.codec_is_hardware != 0;
        tel.target_bitrate_kbps = st.target_bitrate_kbps;
        tel.codec_backend = st.codec_backend;
        push_history(tel.latency_history, tel.encode_decode_ms);
        push_history(tel.bitrate_history, tel.bitrate_mbps);
        push_history(tel.loss_history, tel.packet_loss_pct);
    };

    sample_tx(false, tx_main_, tx_main_running_.load(std::memory_order_acquire), settings_.main_output);
    sample_tx(true, tx_pvw_, tx_pvw_running_.load(std::memory_order_acquire), settings_.preview_output);
}

RuntimeDiagnostics SdkLanVidBackend::runtime_diagnostics() const {
    std::lock_guard<std::mutex> lk(mu_);
    RuntimeDiagnostics d;
    d.plugin_version = OBS_LANVID_VERSION;
    d.sdk_version = lv_get_version_string();
    d.protocol_version = "LVSP v1 / LVC";
    d.backend_mode = is_ukrainian() ? (std::string("Живий рушій LanVid Video SDK v") + d.sdk_version)
                                    : (std::string("Live LanVid Video SDK v") + d.sdk_version + " Engine");
    d.platform_os = QSysInfo::prettyProductName().toStdString();
    d.hostname = QSysInfo::machineHostName().toStdString();
    d.cpu_simd = lv_get_cpu_simd_info();
    d.simd_enabled = settings_.network.enable_simd;
    d.hw_threads = std::max(1u, std::thread::hardware_concurrency());
    d.qos_dscp_ef_active = settings_.network.enable_qos_dscp;

    if (char* json = lv_get_supported_codecs()) {
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json));
        lv_free_string(json);
        if (doc.isArray()) {
            for (const auto& v : doc.array()) {
                const QJsonObject o = v.toObject();
                CodecCapability cap;
                cap.codec = CodecType(o.value("id").toInt(0));
                cap.name = o.value("name").toString().toStdString();
                cap.encode_backend = o.value("encoder_backend")
                                         .toString(o.value("backend").toString())
                                         .toStdString();
                cap.decode_backend = o.value("decoder_backend")
                                         .toString(o.value("backend").toString())
                                         .toStdString();
                cap.encode_hw = o.value("encoder_hw")
                                    .toBool(o.value("hw_encode").toBool(o.value("hardware").toBool(false)));
                cap.decode_hw = o.value("decoder_hw")
                                    .toBool(o.value("hw_decode").toBool(o.value("hardware").toBool(false)));
                cap.available = o.value("encoder").toBool(true) || o.value("decoder").toBool(true);
                d.codecs.push_back(std::move(cap));
            }
        }
    }
    if (d.codecs.empty()) {
        d.codecs = {
            {CodecType::LanVidDct, "LanVid DCT (LVC)", d.cpu_simd, d.cpu_simd, false, false, true},
            {CodecType::H264, "H.264 / AVC", "Hardware/SW", "Hardware/SW", true, true, true},
            {CodecType::H265, "H.265 / HEVC", "Hardware/SW", "Hardware/SW", true, true, true},
        };
    }
    return d;
}

PluginSettings SdkLanVidBackend::settings() const {
    std::lock_guard<std::mutex> lk(mu_);
    return settings_;
}

void SdkLanVidBackend::apply_settings(const PluginSettings& s) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        settings_ = s;
        set_language_preference(s.network.ui_language);
        lv_set_simd_enabled(s.network.enable_simd ? 1 : 0);
        save_settings_to_file(config_path_, settings_);
        restart_advertiser_locked();
    }
    if (mc_running_) start_multicam(s.multicam);
    if (s.tally_intercom.enabled) start_tally_intercom(s.tally_intercom);
}

void SdkLanVidBackend::apply_workflow_preset(WorkflowPreset preset) {
    PluginSettings updated;
    {
        std::lock_guard<std::mutex> lk(mu_);
        apply_preset_to_settings(settings_, preset);
        updated = settings_;
        save_settings_to_file(config_path_, settings_);
        append_log_locked("Applied workflow preset -> updated Playout, Codec, FEC, AIMD & Wi-Fi redundancy.");
    }
    if (mc_ && mc_running_) {
        const uint32_t cnt = lv_multicam_slot_count(mc_);
        for (uint32_t i = 0; i < cnt; ++i) {
            lv_multicam_set_slot_playout(mc_, i, updated.multicam.default_playout_delay_ms,
                                         updated.multicam.default_playout_fixed ? 1 : 0);
            lv_multicam_set_slot_audio_config(mc_, i, updated.multicam.default_audio_target_ms, 1.0f);
        }
    }
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) {
            lv_tally_intercom_set_wifi_redundancy(tally_, updated.tally_intercom.wifi_redundancy ? 1 : 0,
                                                  updated.tally_intercom.wifi_stagger_us);
        }
    }
    update_sender_live(false, updated.main_output.quality, updated.main_output.bitrate_kbps,
                       updated.main_output.fec_group_size, updated.main_output.adaptive_quality,
                       updated.main_output.q_min, updated.main_output.q_max);
}

bool SdkLanVidBackend::export_settings_json(const std::string& path) const {
    std::lock_guard<std::mutex> lk(mu_);
    return save_settings_to_file(path, settings_);
}

bool SdkLanVidBackend::import_settings_json(const std::string& path) {
    PluginSettings loaded;
    if (!load_settings_from_file(path, loaded)) return false;
    apply_settings(loaded);
    return true;
}

void SdkLanVidBackend::reset_defaults() {
    apply_settings(default_plugin_settings());
}

std::vector<NetInterfaceInfo> SdkLanVidBackend::list_network_interfaces(bool include_disconnected) const {
    LvNetInterfaceInfo raw[64]{};
    const int n = lv_net_list_interfaces_ex(raw, 64, include_disconnected ? 1 : 0, include_disconnected ? 1 : 0);
    std::vector<NetInterfaceInfo> out;
    out.reserve(size_t(std::max(0, n)));
    for (int i = 0; i < std::min(n, 64); ++i) {
        NetInterfaceInfo info;
        info.id = raw[i].id;
        info.system_name = raw[i].system_name;
        info.friendly_name = raw[i].friendly_name[0] ? raw[i].friendly_name : raw[i].system_name;
        info.type = NetInterfaceType(raw[i].type);
        info.is_up = raw[i].is_up != 0;
        info.ipv4 = raw[i].ipv4_address;
        info.subnet_mask = raw[i].subnet_mask;
        info.mac = raw[i].mac_address;
        info.link_speed_mbps = raw[i].link_speed_mbps;
        info.if_index = raw[i].if_index;
        out.push_back(std::move(info));
    }
    return out;
}

std::vector<DiscoveredPeer> SdkLanVidBackend::scan_lan_peers(int timeout_ms) {
    uint16_t port_vid = 5023, port_leg = 5099;
    {
        std::lock_guard<std::mutex> lk(mu_);
        port_vid = settings_.network.discovery_port_video;
        port_leg = settings_.network.discovery_port_legacy;
    }

    std::vector<DiscoveredPeer> found;
    std::set<std::string> seen;

    auto scan_one = [&](uint16_t dport, const char* role) {
        if (dport == 0) return;
        LV_DiscoveredPeer raw[64]{};
        const int n = lv_discovery_scan_peers(std::clamp(timeout_ms, 100, 3000), dport, raw, 64);
        for (int i = 0; i < std::min(n, 64); ++i) {
            const std::string key = std::string(raw[i].ip) + ":" + std::to_string(raw[i].port);
            if (!seen.insert(key).second) continue;
            DiscoveredPeer p;
            p.ip = raw[i].ip;
            p.port = raw[i].port;
            p.rtt_ms = raw[i].rtt_ms;
            p.name = raw[i].name;
            p.os = raw[i].os;
            p.simd = raw[i].simd;
            p.role = role;
            found.push_back(std::move(p));
        }
    };

    scan_one(port_vid, "video");
    if (port_leg != port_vid) scan_one(port_leg, "");
    if (port_vid != 5025 && port_leg != 5025) scan_one(5025, "intercom");

    std::lock_guard<std::mutex> lk(mu_);
    peers_ = found;
    append_log_locked("LAN scan (:" + std::to_string(port_vid) + "/:" + std::to_string(port_leg) +
                      ") found " + std::to_string(found.size()) + " peer(s).");
    return found;
}

std::vector<DiscoveredPeer> SdkLanVidBackend::last_discovered_peers() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peers_;
}

std::string SdkLanVidBackend::build_connection_qr_uri() const {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string ip = preferred_lan_ip_locked();
    const uint16_t vport = (mc_running_ && mc_bound_port_ != 0) ? mc_bound_port_ : settings_.multicam.base_port;
    std::ostringstream os;
    os << "lanvid://connect?host=" << url_encode(ip)
       << "&vport=" << vport;
    if (settings_.tally_intercom.enabled && settings_.tally_intercom.bind_port != 0) {
        os << "&tport=" << settings_.tally_intercom.bind_port;
    }
    if (!settings_.tally_intercom.enable_voice_intercom &&
        !settings_.tally_intercom.external_intercom_host.empty()) {
        const uint16_t iport = settings_.tally_intercom.external_intercom_port
                                   ? settings_.tally_intercom.external_intercom_port
                                   : 5024;
        os << "&ihost=" << url_encode(settings_.tally_intercom.external_intercom_host)
           << "&iport=" << iport;
    }
    if (!settings_.network.device_name.empty()) {
        os << "&name=" << url_encode(settings_.network.device_name);
    }
    return os.str();
}

void SdkLanVidBackend::set_network_config(const NetworkConfig& cfg) {
    bool nic_changed = false;
    MultiCamConfig mc_cfg_copy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        nic_changed = (cfg.primary_nic_ip != settings_.network.primary_nic_ip);
        settings_.network = cfg;
        mc_cfg_copy = settings_.multicam;
        set_language_preference(cfg.ui_language);
        lv_set_simd_enabled(cfg.enable_simd ? 1 : 0);
        save_settings_to_file(config_path_, settings_);
        restart_advertiser_locked();
        append_log_locked("Network config saved (NIC=" + cfg.primary_nic_ip +
                          ", Failover=" + (cfg.secondary_nic_ip.empty() ? "Off" : cfg.secondary_nic_ip) + ")");
    }
    if (nic_changed && mc_running_.load(std::memory_order_acquire)) {
        start_multicam(mc_cfg_copy);
    }
}

bool SdkLanVidBackend::start_multicam(const MultiCamConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.multicam = cfg;
    if (!mc_) return false;

    LV_MultiCamConfig raw{};
    lv_multicam_config_default(&raw);
    const std::string bind_ip = (cfg.bind_ip.empty() || cfg.bind_ip == "0.0.0.0")
                                    ? settings_.network.primary_nic_ip
                                    : cfg.bind_ip;
    copy_cstr(raw.bind_ip, bind_ip.empty() ? "0.0.0.0" : bind_ip);
    const uint16_t requested_port = cfg.base_port ? cfg.base_port : 5006;
    raw.base_port = requested_port;
    raw.port_mode = (cfg.port_mode == MultiCamPortMode::SequentialPorts) ? 1 : 0;
    raw.max_slots = std::clamp(cfg.max_slots, 1u, 16u);
    raw.auto_assign = cfg.auto_assign ? 1 : 0;
    raw.publish_video_bus = settings_.videobus.publish_video_bus ? 1 : 0;
    raw.vcam_count = std::min(settings_.videobus.vcam_count, 8u);
    raw.vcam_placeholder = settings_.videobus.vcam_placeholder ? 1 : 0;
    copy_cstr(raw.video_bus_name, settings_.videobus.video_bus_name);

    int rc = LV_ERR_INTERNAL;
    {
        // Exclusive lifetime lock prevents hot OBS frame/audio pollers from racing slots_.clear().
        std::unique_lock<std::shared_mutex> mlk(mc_life_mu_);
        mc_running_.store(false, std::memory_order_release);
        rc = lv_multicam_start(mc_, &raw);
        if (rc != LV_OK && cfg.port_mode == MultiCamPortMode::SingleDemux) {
            // Multi-app coexistence: if another local receiver already holds :5006, automatically
            // fall back to the next free even video port (:5008, :5010, :5012) and advertise it via mDNS/QR.
            for (uint16_t delta : {uint16_t(2), uint16_t(4), uint16_t(6)}) {
                if (uint32_t(requested_port) + delta > 65500u) break;
                raw.base_port = uint16_t(requested_port + delta);
                rc = lv_multicam_start(mc_, &raw);
                if (rc == LV_OK) break;
            }
        }
        mc_running_.store(rc == LV_OK, std::memory_order_release);
    }
    if (mc_running_.load(std::memory_order_acquire)) {
        const uint16_t actual = lv_multicam_bound_port(mc_);
        mc_bound_port_ = actual ? actual : raw.base_port;
        for (uint32_t i = 0; i < raw.max_slots; ++i) {
            uint32_t delay_ms = cfg.default_playout_delay_ms;
            bool fixed = cfg.default_playout_fixed;
            auto pit = slot_playout_override_.find(i);
            if (pit != slot_playout_override_.end()) {
                delay_ms = pit->second.first;
                fixed = pit->second.second;
            }
            lv_multicam_set_slot_playout(mc_, i, delay_ms, fixed ? 1 : 0);

            const double aud_ms = std::clamp(
                slot_audio_target_ms_.count(i) ? slot_audio_target_ms_.at(i) : cfg.default_audio_target_ms,
                5.0, 60.0);
            const float aud_vol = std::clamp(
                slot_audio_volume_.count(i) ? slot_audio_volume_.at(i) : 1.0f,
                0.0f, 2.0f);
            lv_multicam_set_slot_audio_config(mc_, i, aud_ms, aud_vol);

            const ConcealmentMode conceal =
                slot_conceal_.count(i) ? slot_conceal_.at(i) : cfg.default_conceal_mode;
            lv_multicam_set_slot_concealment(mc_, i, int(conceal));
            auto rit = slot_relays_.find(i);
            if (rit != slot_relays_.end() && !rit->second.empty()) {
                lv_multicam_clear_slot_relays(mc_, i);
                for (const auto& tok : split_targets_csv(rit->second)) {
                    std::string rip;
                    uint16_t rport = 0;
                    if (parse_ip_port(tok, 5008, rip, rport)) {
                        lv_multicam_add_slot_relay(mc_, i, rip.c_str(), rport);
                    }
                }
            }
        }
        restart_advertiser_locked();
        if (mc_bound_port_ != requested_port) {
            append_log_locked("Multi-Cam Hub port :" + std::to_string(requested_port) +
                              " busy (another app running) -> auto-bound UDP " + std::string(raw.bind_ip) + ":" +
                              std::to_string(mc_bound_port_) + " (" + std::to_string(raw.max_slots) + " slots)");
        } else {
            append_log_locked("Multi-Cam Hub listening on UDP " + std::string(raw.bind_ip) + ":" +
                              std::to_string(mc_bound_port_) + " (" + std::to_string(raw.max_slots) + " slots)");
        }
    } else {
        mc_bound_port_ = requested_port;
        append_log_locked("Multi-Cam Hub failed to bind UDP :" + std::to_string(requested_port) +
                          " (" + lv_error_string(rc) + ")");
    }
    save_settings_to_file(config_path_, settings_);
    return mc_running_;
}

void SdkLanVidBackend::stop_multicam() {
    std::lock_guard<std::mutex> lk(mu_);
    std::unique_lock<std::shared_mutex> mlk(mc_life_mu_);
    if (mc_ && mc_running_.load(std::memory_order_acquire)) {
        mc_running_.store(false, std::memory_order_release);
        lv_multicam_stop(mc_);
        append_log_locked("Multi-Cam Hub stopped.");
    }
}

bool SdkLanVidBackend::is_multicam_running() const {
    std::lock_guard<std::mutex> lk(mu_);
    return mc_running_;
}

std::vector<MultiCamSlotState> SdkLanVidBackend::multicam_slots() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<MultiCamSlotState> out;
    const uint32_t n = (mc_ && mc_running_) ? lv_multicam_slot_count(mc_) : settings_.multicam.max_slots;
    out.reserve(n);
    const uint16_t effective_base = (mc_running_ && mc_bound_port_ != 0) ? mc_bound_port_ : settings_.multicam.base_port;
    for (uint32_t i = 0; i < n; ++i) {
        MultiCamSlotState s;
        s.index = int32_t(i);
        s.label = "CAM " + std::to_string(i + 1);
        s.listen_port = settings_.multicam.port_mode == MultiCamPortMode::SequentialPorts
                            ? uint16_t(effective_base + 2 * i)
                            : effective_base;
        s.playout_delay_ms = settings_.multicam.default_playout_delay_ms;
        s.playout_effective_ms = double(s.playout_delay_ms);
        s.playout_fixed_mode = settings_.multicam.default_playout_fixed;
        s.audio_target_ms = slot_audio_target_ms_.count(i) ? slot_audio_target_ms_.at(i)
                                                           : settings_.multicam.default_audio_target_ms;
        s.audio_volume = slot_audio_volume_.count(i) ? slot_audio_volume_.at(i) : 1.0f;
        s.conceal_mode = slot_conceal_.count(i) ? slot_conceal_.at(i) : settings_.multicam.default_conceal_mode;
        s.relay_targets = slot_relays_.count(i) ? slot_relays_.at(i) : "";

        if (mc_ && mc_running_) {
            LV_MultiCamSlotInfo info{};
            if (lv_multicam_get_slot_info(mc_, i, &info) == LV_OK) {
                s.camera_id = info.camera_id;
                s.label = info.label[0] ? info.label : s.label;
                s.source_name = info.source_name;
                s.sender_ip = info.sender_ip;
                s.listen_port = info.listen_port ? info.listen_port : s.listen_port;
                s.bound = info.bound != 0;
                s.streaming = info.streaming != 0;
                s.width = info.width;
                s.height = info.height;
                s.fps = info.fps;
                s.codec = info.codec[0] ? info.codec : "—";
                s.bitrate_mbps = info.bitrate_mbps;
                s.latency_ms = info.latency_ms;
                s.battery_pct = info.battery_pct;
                s.temp_c = info.temp_c;
                s.audio_peak_dbfs = info.audio_peak_dbfs;
                s.tally = TallyState(info.tally);
                s.recording = info.recording != 0;
                s.vcam_active = info.vcam_active != 0;
                s.frames = info.frames;
            }
            LV_MultiCamSlotExt ext{};
            if (lv_multicam_get_slot_ext(mc_, i, &ext) == LV_OK) {
                s.pinned_ip = ext.pinned_ip;
                s.playout_delay_ms = ext.playout_delay_ms;
                s.playout_effective_ms = ext.playout_effective_ms;
                s.playout_fixed_mode = ext.playout_fixed_mode != 0;
                s.playout_jitter_ms = ext.playout_jitter_ms;
                s.playout_drops = ext.playout_drops;
                s.playout_holds = ext.playout_holds;
                s.assigned_cam_number = ext.assigned_cam_number;
                s.assigned_cam_tag = ext.assigned_cam_tag;
                s.config_synced = ext.config_synced != 0;
                s.codec_is_hw = ext.decoder_is_hw != 0;
                s.audio_packets = ext.audio_packets;
                s.audio_buffer_ms = ext.audio_buffer_ms;
            }
        }
        out.push_back(std::move(s));
    }
    return out;
}

void SdkLanVidBackend::set_slot_label(uint32_t slot, const std::string& label) {
    std::lock_guard<std::mutex> lk(mu_);
    if (mc_ && mc_running_) lv_multicam_set_slot_label(mc_, slot, label.c_str());
    append_log_locked("Slot " + std::to_string(slot + 1) + " label -> \"" + label + "\"");
}

void SdkLanVidBackend::pin_slot(uint32_t slot, const std::string& ip) {
    std::lock_guard<std::mutex> lk(mu_);
    if (mc_ && mc_running_) lv_multicam_pin_slot(mc_, slot, ip.c_str());
    append_log_locked("Slot " + std::to_string(slot + 1) + (ip.empty() ? " unpinned." : (" pinned -> " + ip)));
}

void SdkLanVidBackend::release_slot(uint32_t slot) {
    std::lock_guard<std::mutex> lk(mu_);
    if (mc_ && mc_running_) lv_multicam_release_slot(mc_, slot);
    append_log_locked("Slot " + std::to_string(slot + 1) + " released.");
}

bool SdkLanVidBackend::apply_camera_playout_locked(uint32_t camera_id, uint32_t delay_ms,
                                                   bool fixed_mode, uint64_t config_rev) {
    if (!mc_ || !mc_running_.load(std::memory_order_acquire) || camera_id == 0) return false;
    const uint32_t clamped = std::clamp<uint32_t>(delay_ms, 5, 500);
    const uint32_t cnt = lv_multicam_slot_count(mc_);
    for (uint32_t i = 0; i < cnt; ++i) {
        LV_MultiCamSlotInfo info{};
        if (lv_multicam_get_slot_info(mc_, i, &info) == LV_OK && info.bound && info.camera_id == camera_id) {
            // Only keep an explicit OBS scene override when the camera sends its initial default
            // 33 ms connect handshake (rev <= 1). Any explicit camera delay change (rev > 1 or
            // non-default delay) is honored in BOTH directions (increasing or decreasing)!
            auto oit = slot_playout_override_.find(i);
            const bool is_initial_default = (config_rev <= 1 && clamped == 33 && fixed_mode);
            if (is_initial_default && oit != slot_playout_override_.end() && clamped < oit->second.first) {
                append_log_locked("Camera " + std::to_string(camera_id) + " (Slot " + std::to_string(i + 1) +
                                  ") initial 33 ms sync; keeping OBS override (" +
                                  std::to_string(oit->second.first) + " ms)");
                return true;
            }
            slot_playout_override_[i] = {clamped, fixed_mode};
            lv_multicam_set_slot_playout(mc_, i, clamped, fixed_mode ? 1 : 0);
            append_log_locked("Camera " + std::to_string(camera_id) + " (Slot " + std::to_string(i + 1) +
                              ") playout -> " + std::to_string(clamped) + " ms (" +
                              (fixed_mode ? "Fixed" : "Adaptive Wi-Fi") + ")");
            return true;
        }
    }
    return false;
}

void SdkLanVidBackend::set_slot_playout(uint32_t slot, uint32_t delay_ms, bool fixed_mode) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint32_t clamped = std::clamp<uint32_t>(delay_ms, 5, 500);
    slot_playout_override_[slot] = {clamped, fixed_mode};
    if (mc_ && mc_running_.load(std::memory_order_acquire)) lv_multicam_set_slot_playout(mc_, slot, clamped, fixed_mode ? 1 : 0);
}

void SdkLanVidBackend::set_slot_audio(uint32_t slot, double target_ms, float volume) {
    std::lock_guard<std::mutex> lk(mu_);
    slot_audio_target_ms_[slot] = target_ms;
    slot_audio_volume_[slot] = volume;
    if (mc_ && mc_running_) lv_multicam_set_slot_audio_config(mc_, slot, target_ms, volume);
}

void SdkLanVidBackend::set_slot_concealment(uint32_t slot, ConcealmentMode mode) {
    std::lock_guard<std::mutex> lk(mu_);
    slot_conceal_[slot] = mode;
    if (mc_ && mc_running_) lv_multicam_set_slot_concealment(mc_, slot, mode == ConcealmentMode::Gray ? 0 : 1);
}

void SdkLanVidBackend::set_program_slot(int slot) {
    std::lock_guard<std::mutex> lk(mu_);
    program_slot_ = slot;
    if (mc_ && mc_running_) lv_multicam_set_program(mc_, slot);
}

void SdkLanVidBackend::set_preview_slot(int slot) {
    std::lock_guard<std::mutex> lk(mu_);
    preview_slot_ = slot;
    if (mc_ && mc_running_) lv_multicam_set_preview(mc_, slot);
}

void SdkLanVidBackend::force_slot_idr(uint32_t slot) {
    std::lock_guard<std::mutex> lk(mu_);
    if (mc_ && mc_running_) {
        lv_multicam_force_idr(mc_, slot);
        append_log_locked("PLI/IDR requested for Multi-Cam Slot " + std::to_string(slot + 1));
    }
}

bool SdkLanVidBackend::save_slot_screenshot(uint32_t slot, const std::string& path) {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    uint64_t seq = 0;
    if (!acquire_multicam_frame_bgra(slot, bgra, w, h, seq) || w <= 0 || h <= 0) return false;

    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::WriteOnly)) return false;
    const QByteArray hdr = QString("P6\n%1 %2\n255\n").arg(w).arg(h).toUtf8();
    f.write(hdr);
    std::vector<uint8_t> rgb(size_t(w) * size_t(h) * 3);
    for (size_t p = 0; p < size_t(w) * size_t(h); ++p) {
        rgb[p * 3 + 0] = bgra[p * 4 + 2];
        rgb[p * 3 + 1] = bgra[p * 4 + 1];
        rgb[p * 3 + 2] = bgra[p * 4 + 0];
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), qint64(rgb.size()));
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked("Saved live screenshot of Slot " + std::to_string(slot + 1) + " -> " + path);
    return true;
}

uint16_t SdkLanVidBackend::multicam_bound_port() const {
    std::lock_guard<std::mutex> lk(mu_);
    return (mc_running_ && mc_bound_port_ != 0) ? mc_bound_port_ : settings_.multicam.base_port;
}

void SdkLanVidBackend::set_slot_relay(uint32_t slot, const std::string& targets_csv) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto tokens = split_targets_csv(targets_csv);
    std::string normalized;
    if (mc_ && mc_running_) {
        lv_multicam_clear_slot_relays(mc_, slot);
    }
    int added = 0;
    for (const auto& tok : tokens) {
        std::string ip;
        uint16_t port = 0;
        if (!parse_ip_port(tok, 5008, ip, port)) continue;
        if (!normalized.empty()) normalized += ", ";
        normalized += ip + ":" + std::to_string(port);
        if (mc_ && mc_running_) {
            if (lv_multicam_add_slot_relay(mc_, slot, ip.c_str(), port) == LV_OK) ++added;
        }
    }
    if (normalized.empty()) slot_relays_.erase(slot);
    else slot_relays_[slot] = normalized;
    append_log_locked("Slot " + std::to_string(slot + 1) +
                      (normalized.empty() ? " UDP relay cleared."
                                          : (" UDP relay -> " + normalized + " (" + std::to_string(added) + " active)")));
}

std::string SdkLanVidBackend::slot_relay(uint32_t slot) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = slot_relays_.find(slot);
    return it != slot_relays_.end() ? it->second : "";
}

CameraControlState SdkLanVidBackend::camera_control_state(uint32_t camera_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = cam_controls_.find(camera_id);
    if (it != cam_controls_.end()) return it->second;
    CameraControlState def;
    def.camera_id = camera_id;
    return def;
}

bool SdkLanVidBackend::send_camera_control(const CameraControlState& ctl) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto next = ctl;
        next.revision = cam_controls_[ctl.camera_id].revision + 1;
        cam_controls_[ctl.camera_id] = next;
    }
    LV_CameraControl raw{};
    raw.camera_id = ctl.camera_id;
    raw.lens = uint8_t(ctl.lens);
    raw.focus_auto = ctl.focus_auto ? 1 : 0;
    raw.focus_pos = ctl.focus_pos;
    raw.quality = uint8_t(ctl.quality);
    raw.flags = uint8_t((ctl.torch_enabled ? 0x01 : 0) | (ctl.exposure_locked ? 0x02 : 0));
    raw.zoom_x100 = ctl.zoom_x100;

    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (!tally_) return false;
    return lv_tally_intercom_set_camera_control(tally_, &raw) != 0;
}

VideoConfigSyncState SdkLanVidBackend::video_config_sync_state(uint32_t camera_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = cam_configs_.find(camera_id);
    if (it != cam_configs_.end()) return it->second;
    VideoConfigSyncState def;
    def.camera_id = camera_id;
    return def;
}

bool SdkLanVidBackend::send_video_config_sync(const VideoConfigSyncState& cfg) {
    VideoConfigSyncState next = cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        next.config_revision = cam_configs_[cfg.camera_id].config_revision + 1;
        cam_configs_[cfg.camera_id] = next;
    }

    LV_VideoConfigSync raw{};
    raw.config_revision = next.config_revision;
    raw.origin_id = next.origin_id ? next.origin_id : 1;
    raw.camera_id = next.camera_id;
    raw.assigned_cam_number = next.assigned_cam_number;
    raw.resolution_preset = uint8_t(next.resolution_preset);
    raw.target_fps = next.target_fps;
    raw.codec = uint8_t(next.codec);
    raw.bitrate_kbps = next.bitrate_kbps;
    raw.video_delay_ms = next.video_delay_ms;
    raw.fixed_delay_mode = next.fixed_delay_mode ? 1 : 0;
    raw.camera_lens = uint8_t(next.camera_lens);
    raw.flags = next.has_badge_color ? 0x04 : 0x00;
    std::memcpy(raw.badge_accent_rgba, next.badge_accent_rgba.data(), 4);
    copy_cstr(raw.assigned_cam_tag, next.assigned_cam_tag);

    int rc = LV_ERR_NOT_RUNNING;
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) rc = lv_tally_intercom_send_video_config_sync(tally_, &raw);
    }

    if (mc_ && mc_running_) {
        std::lock_guard<std::mutex> lk(mu_);
        pending_cam_playout_.erase(next.camera_id);
        const uint32_t cnt = lv_multicam_slot_count(mc_);
        for (uint32_t i = 0; i < cnt; ++i) {
            LV_MultiCamSlotInfo info{};
            if (lv_multicam_get_slot_info(mc_, i, &info) == LV_OK && info.camera_id == next.camera_id) {
                if (next.assigned_cam_number > 0) {
                    lv_multicam_set_slot_assigned_camera(mc_, i, next.assigned_cam_number,
                                                         next.assigned_cam_tag.c_str(), next.badge_accent_rgba.data());
                }
                lv_multicam_set_slot_playout(mc_, i, std::clamp<uint32_t>(next.video_delay_ms, 5, 500),
                                             next.fixed_delay_mode ? 1 : 0);
                break;
            }
        }
    }
    return rc == LV_OK;
}

bool SdkLanVidBackend::request_camera_keyframe(uint32_t camera_id) {
    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (!tally_) return false;
    return lv_tally_intercom_request_keyframe(tally_, camera_id) == LV_OK;
}

void SdkLanVidBackend::set_sender_config(bool is_preview, const SenderChannelConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    if (is_preview) {
        settings_.preview_output = cfg;
    } else {
        settings_.main_output = cfg;
    }
    save_settings_to_file(config_path_, settings_);
}

bool SdkLanVidBackend::start_sender(bool is_preview, const SenderChannelConfig& cfg) {
    LvSenderHandle* h = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    if (!h) return false;

    SenderChannelConfig effective = cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (effective.primary_nic_ip.empty() || effective.primary_nic_ip == "0.0.0.0") {
            effective.primary_nic_ip = settings_.network.primary_nic_ip;
        }
        if (effective.secondary_nic_ip.empty()) {
            effective.secondary_nic_ip = settings_.network.secondary_nic_ip;
        }
    }

    LV_SenderConfig scfg{};
    lv_sdk_sender_config_default(&scfg);
    copy_cstr(scfg.dest_ip, effective.dest_ip.empty() ? "127.0.0.1" : effective.dest_ip);
    scfg.dest_port = effective.dest_port ? effective.dest_port : 5000;
    scfg.width = effective.width > 0 ? effective.width : 1920;
    scfg.height = effective.height > 0 ? effective.height : 1080;
    scfg.fps = effective.fps > 1.0 ? effective.fps : 60.0;
    scfg.quality = std::clamp(effective.quality, 1, 100);
    scfg.chroma = int32_t(effective.chroma);
    scfg.slice_height = std::clamp(effective.slice_height, 8, 64);
    scfg.mtu = std::clamp(effective.mtu, 256, 9000);
    scfg.enable_crc = effective.enable_crc ? 1 : 0;
    scfg.fec_group_size = std::clamp(effective.fec_group_size, 0, 16);
    scfg.adaptive_quality = effective.adaptive_quality ? 1 : 0;
    scfg.q_min = std::clamp(effective.q_min, 1, 100);
    scfg.q_max = std::clamp(effective.q_max, scfg.q_min, 100);
    scfg.threads = std::max(0, effective.threads);
    scfg.pace_mbps = std::max(0.0, effective.pace_mbps);
    scfg.codec = int32_t(effective.codec);
    scfg.bitrate_kbps = std::clamp(effective.bitrate_kbps, 250u, 150000u);
    scfg.keyframe_interval = std::clamp(effective.keyframe_interval, 1u, 600u);

    int rc = LV_ERR_INTERNAL;
    int extra_added = 0;
    {
        std::lock_guard<std::mutex> lk(tx_mu);
        lv_sender_set_network_interfaces(h, effective.primary_nic_ip.c_str(), effective.secondary_nic_ip.c_str());
        lv_sender_clear_extra_destinations(h);
        rc = lv_sdk_sender_start(h, &scfg);
        if (rc == LV_OK) {
            for (const auto& tok : effective.extra_destinations) {
                std::string eip;
                uint16_t eport = 0;
                if (parse_ip_port(tok, scfg.dest_port, eip, eport)) {
                    if (lv_sender_add_destination(h, eip.c_str(), eport) == LV_OK) ++extra_added;
                }
            }
        }
    }

    const bool ok = (rc == LV_OK);
    if (is_preview) tx_pvw_running_.store(ok, std::memory_order_release);
    else tx_main_running_.store(ok, std::memory_order_release);

    SenderLifecycleCallback cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
        dst = cfg;
        dst.enabled = ok;
        save_settings_to_file(config_path_, settings_);
        append_log_locked(std::string(is_preview ? "Preview TX " : "Main TX ") +
                          (ok ? ("started -> " + std::string(scfg.dest_ip) + ":" + std::to_string(scfg.dest_port) +
                                 (extra_added > 0 ? (" (+" + std::to_string(extra_added) + " fan-out)") : ""))
                              : ("failed: " + std::string(lv_error_string(rc)))));
        cb = sender_life_cb_;
    }
    if (ok && cb) cb(is_preview, true, cfg);
    return ok;
}

void SdkLanVidBackend::stop_sender(bool is_preview) {
    SenderLifecycleCallback cb;
    SenderChannelConfig cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
        dst.enabled = false;
        cfg = dst;
        cb = sender_life_cb_;
    }
    if (cb) cb(is_preview, false, cfg);

    if (is_preview) tx_pvw_running_.store(false, std::memory_order_release);
    else tx_main_running_.store(false, std::memory_order_release);

    LvSenderHandle* h = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    if (h) {
        std::lock_guard<std::mutex> lk(tx_mu);
        lv_sender_stop(h);
    }
    std::lock_guard<std::mutex> lk(mu_);
    save_settings_to_file(config_path_, settings_);
    append_log_locked(std::string(is_preview ? "Preview TX stopped." : "Main TX stopped."));
}

bool SdkLanVidBackend::is_sender_running(bool is_preview) const {
    return is_preview ? tx_pvw_running_.load(std::memory_order_acquire)
                      : tx_main_running_.load(std::memory_order_acquire);
}

void SdkLanVidBackend::update_sender_live(bool is_preview, int quality, uint32_t bitrate_kbps,
                                          int fec_group_size, bool aimd_enabled, int q_min, int q_max) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
        dst.quality = std::clamp(quality, 1, 100);
        dst.bitrate_kbps = std::clamp(bitrate_kbps, 250u, 150000u);
        dst.fec_group_size = std::clamp(fec_group_size, 0, 16);
        dst.adaptive_quality = aimd_enabled;
        dst.q_min = std::clamp(q_min, 1, 100);
        dst.q_max = std::clamp(q_max, dst.q_min, 100);
    }
    LvSenderHandle* h = is_preview ? tx_pvw_ : tx_main_;
    if (!h || !is_sender_running(is_preview)) return;
    lv_sender_request_keyframe_quality(h, std::clamp(quality, 1, 100));
    lv_sender_set_bitrate(h, std::clamp(bitrate_kbps, 250u, 150000u));
    lv_sender_set_fec_group(h, std::clamp(fec_group_size, 0, 16));
    lv_sender_set_adaptive_quality(h, aimd_enabled ? 1 : 0, std::clamp(q_min, 1, 100),
                                   std::clamp(q_max, std::clamp(q_min, 1, 100), 100));
}

void SdkLanVidBackend::force_sender_keyframe(bool is_preview) {
    LvSenderHandle* h = is_preview ? tx_pvw_ : tx_main_;
    if (h && is_sender_running(is_preview)) {
        lv_sender_force_keyframe(h);
        std::lock_guard<std::mutex> lk(mu_);
        append_log_locked(std::string("Forced IDR keyframe on ") + (is_preview ? "Preview TX" : "Main TX"));
    }
}

void SdkLanVidBackend::set_sender_extra_destinations(bool is_preview,
                                                     const std::vector<std::string>& targets) {
    uint16_t def_port = 5006;
    std::vector<std::string> clean;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& dst = is_preview ? settings_.preview_output : settings_.main_output;
        def_port = dst.dest_port ? dst.dest_port : 5006;
        for (const auto& t : targets) {
            std::string ip;
            uint16_t port = 0;
            if (parse_ip_port(t, def_port, ip, port)) {
                clean.push_back(ip + ":" + std::to_string(port));
            }
        }
        dst.extra_destinations = clean;
        save_settings_to_file(config_path_, settings_);
    }

    LvSenderHandle* h = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    int added = 0;
    if (h) {
        std::lock_guard<std::mutex> lk(tx_mu);
        lv_sender_clear_extra_destinations(h);
        for (const auto& entry : clean) {
            std::string ip;
            uint16_t port = 0;
            if (parse_ip_port(entry, def_port, ip, port)) {
                if (lv_sender_add_destination(h, ip.c_str(), port) == LV_OK) ++added;
            }
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    append_log_locked(std::string(is_preview ? "Preview TX " : "Main TX ") +
                      "extra fan-out targets updated (" + std::to_string(added) + " active).");
}

bool SdkLanVidBackend::start_tally_intercom(const TallyIntercomConfig& cfg) {
    intercom_audio_.stop();
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) {
            lv_tally_intercom_destroy(tally_);
            tally_ = nullptr;
        }
        tally_ = lv_tally_intercom_create_studio(cfg.bind_port ? cfg.bind_port : 5022);
        if (tally_) {
            lv_tally_intercom_set_wifi_redundancy(tally_, cfg.wifi_redundancy ? 1 : 0, cfg.wifi_stagger_us);
            const bool voice_on = cfg.enable_voice_intercom;
            lv_intercom_set_state(tally_, (voice_on && (cfg.talk_active || cfg.all_call)) ? 1 : 0,
                                  (!voice_on || cfg.listen_muted) ? 1 : 0,
                                  cfg.rx_gain, cfg.sidetone_gain);
            lv_tally_intercom_set_camera_intercom(tally_, 0, 0, voice_on ? 1 : 0, (voice_on && cfg.all_call) ? 1 : 0);
            lv_tally_intercom_set_video_config_sync_callback(
                tally_,
                [](const LV_VideoConfigSync* vc, void* ud) {
                    if (!vc || !ud || (vc->flags & 0x01) != 0) return;  // ignore IDR-only requests
                    auto* self = static_cast<SdkLanVidBackend*>(ud);
                    std::lock_guard<std::mutex> lk(self->mu_);
                    auto& dst = self->cam_configs_[vc->camera_id];
                    dst.camera_id = vc->camera_id;
                    dst.config_revision = vc->config_revision;
                    dst.origin_id = vc->origin_id;
                    if (vc->assigned_cam_number > 0) dst.assigned_cam_number = vc->assigned_cam_number;
                    if (vc->assigned_cam_tag[0] != '\0') dst.assigned_cam_tag = vc->assigned_cam_tag;
                    if (vc->target_fps >= 15) dst.target_fps = vc->target_fps;
                    if (vc->bitrate_kbps >= 1000) dst.bitrate_kbps = vc->bitrate_kbps;
                    dst.resolution_preset = QualityPreset(std::clamp<int>(vc->resolution_preset, 0, 3));
                    dst.codec = CodecType(std::clamp<int>(vc->codec, 0, 2));
                    dst.camera_lens = CameraLens(std::clamp<int>(vc->camera_lens, 0, 3));
                    if (vc->video_delay_ms >= 5) {
                        const uint32_t d_ms = std::clamp<uint32_t>(vc->video_delay_ms, 5, 500);
                        const bool fixed = (vc->fixed_delay_mode != 0);
                        dst.video_delay_ms = uint16_t(d_ms);
                        dst.fixed_delay_mode = fixed;
                        if (!self->apply_camera_playout_locked(vc->camera_id, d_ms, fixed, vc->config_revision)) {
                            self->pending_cam_playout_[vc->camera_id] = {d_ms, fixed, vc->config_revision};
                        } else {
                            self->pending_cam_playout_.erase(vc->camera_id);
                        }
                    }
                },
                this);
        }
    }

    const bool ok = (tally_ != nullptr);
    if (ok && cfg.enable_voice_intercom) {
        intercom_audio_.start(
            cfg.mic_device_id, cfg.headphones_device_id,
            [this](const float* samples, int frames) {
                std::unique_lock<std::mutex> tlk(tally_mu_, std::try_to_lock);
                if (tlk.owns_lock() && tally_) lv_intercom_push_mic_pcm(tally_, samples, frames);
            },
            [this](float* out_samples, int frames) -> int {
                std::unique_lock<std::mutex> tlk(tally_mu_, std::try_to_lock);
                return (tlk.owns_lock() && tally_) ? lv_intercom_pull_rx_pcm(tally_, out_samples, frames) : 0;
            });
    }

    std::lock_guard<std::mutex> lk(mu_);
    const bool changed_state = !settings_.tally_intercom.enabled || (settings_.tally_intercom.bind_port != cfg.bind_port);
    settings_.tally_intercom = cfg;
    // Preserve desired enabled=true on transient bind conflict so OBS never permanently disables Tally on disk!
    settings_.tally_intercom.enabled = true;
    if (ok || changed_state) {
        save_settings_to_file(config_path_, settings_);
    }
    append_log_locked(ok ? ("Tally Studio Server listening on UDP :" +
                            std::to_string(lv_tally_intercom_port(tally_)) +
                            (cfg.enable_voice_intercom ? " (Tally + Voice Intercom)"
                                                       : " (Tally & Optics only · External Intercom mode)"))
                         : ("Tally & Intercom failed to bind UDP :" + std::to_string(cfg.bind_port) +
                            " (will retry automatically)"));
    return ok;
}

void SdkLanVidBackend::stop_tally_intercom() {
    intercom_audio_.stop();
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) {
            lv_tally_intercom_destroy(tally_);
            tally_ = nullptr;
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    settings_.tally_intercom.enabled = false;
    save_settings_to_file(config_path_, settings_);
    append_log_locked("Tally & Intercom server stopped.");
}

IntercomLiveState SdkLanVidBackend::intercom_live_state() const {
    IntercomLiveState out;
    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (!tally_) return out;
    LV_IntercomStats st{};
    if (lv_tally_intercom_get_stats(tally_, &st) == LV_OK) {
        out.server_running = st.running != 0;
        out.bound_port = st.bound_port;
        out.director_speaking = st.director_speaking != 0;
        out.ducking_gain = st.ducking_gain;
        out.tx_peak_dbfs = st.tx_peak_dbfs;
        out.rx_peak_dbfs = st.rx_peak_dbfs;
        out.tx_packets = st.tx_packets;
        out.rx_packets = st.rx_packets;
        out.duplicates_dropped = st.duplicates_dropped;
    }
    return out;
}

std::vector<TallyCameraState> SdkLanVidBackend::tally_cameras() const {
    std::vector<TallyCameraState> out;
    LV_StudioCameraInfo raw[16]{};
    int n = 0;
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) n = lv_tally_intercom_list_cameras(tally_, raw, 16);
    }
    std::lock_guard<std::mutex> lk(mu_);
    for (int i = 0; i < std::min(n, 16); ++i) {
        TallyCameraState c;
        c.camera_id = raw[i].camera_id;
        c.label = raw[i].label;
        c.address = raw[i].address;
        c.connected = raw[i].connected != 0;
        c.tally_state = TallyState(raw[i].tally_state);
        c.manual_override = cam_manual_override_.count(c.camera_id) ? cam_manual_override_.at(c.camera_id) : false;
        c.rec_trigger = raw[i].rec_trigger != 0;
        c.high_bright = cam_high_bright_.count(c.camera_id) ? cam_high_bright_.at(c.camera_id) : false;
        c.talk_to_cam = raw[i].talk_to_cam != 0;
        c.listen_from_cam = raw[i].listen_from_cam != 0;
        c.battery_pct = raw[i].battery_pct;
        c.temp_c = raw[i].temp_c;
        c.operator_speaking = raw[i].operator_speaking != 0;
        c.voice_peak_dbfs = raw[i].voice_peak_dbfs;
        c.tally_tx_count = raw[i].tally_tx_count;
        c.intercom_rx_pkts = raw[i].intercom_rx_pkts;
        c.intercom_tx_pkts = raw[i].intercom_tx_pkts;
        c.assigned_cam_number = raw[i].assigned_cam_number;
        c.assigned_cam_tag = raw[i].assigned_cam_tag;
        c.config_synced = raw[i].config_synced != 0;
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<AudioDeviceInfo> SdkLanVidBackend::list_audio_devices() const {
    return IntercomAudioIo::enumerate_devices();
}

void SdkLanVidBackend::set_camera_tally(uint32_t camera_id, TallyState state, const std::string& label,
                                        bool rec_trigger, bool high_bright, bool manual_override) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cam_manual_override_[camera_id] = manual_override;
        cam_high_bright_[camera_id] = high_bright;
    }
    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (tally_) {
        lv_tally_intercom_set_camera_tally(tally_, camera_id, uint8_t(state), label.c_str(), rec_trigger ? 1 : 0);
    }
}

void SdkLanVidBackend::set_camera_intercom(uint32_t camera_id, bool talk_to_cam, bool listen_from_cam,
                                           bool all_call) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        settings_.tally_intercom.all_call = all_call;
    }
    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (tally_) {
        lv_tally_intercom_set_camera_intercom(tally_, camera_id, talk_to_cam ? 1 : 0,
                                              listen_from_cam ? 1 : 0, all_call ? 1 : 0);
    }
}

void SdkLanVidBackend::set_director_intercom_state(bool talk_active, bool latch_mode, bool all_call,
                                                   bool listen_muted, float rx_gain, float sidetone_gain) {
    bool voice_on = true;
    {
        std::lock_guard<std::mutex> lk(mu_);
        voice_on = settings_.tally_intercom.enable_voice_intercom;
        settings_.tally_intercom.talk_active = talk_active;
        settings_.tally_intercom.latch_mode = latch_mode;
        settings_.tally_intercom.all_call = all_call;
        settings_.tally_intercom.listen_muted = listen_muted;
        settings_.tally_intercom.rx_gain = std::clamp(rx_gain, 0.0f, 2.0f);
        settings_.tally_intercom.sidetone_gain = std::clamp(sidetone_gain, 0.0f, 1.0f);
    }
    std::lock_guard<std::mutex> tlk(tally_mu_);
    if (tally_) {
        if (!voice_on) {
            lv_intercom_set_state(tally_, 0, 1, 0.0f, 0.0f);
            lv_tally_intercom_set_camera_intercom(tally_, 0, 0, 0, 0);
            LV_StudioCameraInfo raw[16]{};
            const int n = lv_tally_intercom_list_cameras(tally_, raw, 16);
            for (int i = 0; i < std::min(n, 16); ++i) {
                if (raw[i].camera_id != 0 && raw[i].talk_to_cam != 0) {
                    lv_tally_intercom_set_camera_intercom(tally_, raw[i].camera_id, 0,
                                                          raw[i].listen_from_cam, 0);
                }
            }
            return;
        }
        bool any_direct_talk = false;
        LV_StudioCameraInfo raw[16]{};
        const int n = lv_tally_intercom_list_cameras(tally_, raw, 16);
        for (int i = 0; i < std::min(n, 16); ++i) {
            if (raw[i].talk_to_cam != 0) {
                any_direct_talk = true;
                break;
            }
        }
        // If Director presses PTT without pre-selecting a specific camera TALK target, address all cameras cleanly.
        const bool effective_all_call = all_call || (talk_active && !any_direct_talk);
        lv_intercom_set_state(tally_, (talk_active || all_call) ? 1 : 0, listen_muted ? 1 : 0,
                              std::clamp(rx_gain, 0.0f, 2.0f), std::clamp(sidetone_gain, 0.0f, 1.0f));
        lv_tally_intercom_set_camera_intercom(tally_, 0, 0, 1, effective_all_call ? 1 : 0);
    }
}

void SdkLanVidBackend::set_tally_intercom_config(const TallyIntercomConfig& cfg) {
    bool need_restart = false;
    bool port_changed = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        port_changed = (cfg.bind_port != settings_.tally_intercom.bind_port);
        need_restart = (port_changed ||
                        cfg.enable_voice_intercom != settings_.tally_intercom.enable_voice_intercom ||
                        cfg.mic_device_id != settings_.tally_intercom.mic_device_id ||
                        cfg.headphones_device_id != settings_.tally_intercom.headphones_device_id);
        settings_.tally_intercom = cfg;
        save_settings_to_file(config_path_, settings_);
        if (port_changed) restart_advertiser_locked();
    }
    bool server_running = false;
    {
        std::lock_guard<std::mutex> tlk(tally_mu_);
        if (tally_) {
            server_running = true;
            lv_tally_intercom_set_wifi_redundancy(tally_, cfg.wifi_redundancy ? 1 : 0, cfg.wifi_stagger_us);
        }
    }
    if ((need_restart || !server_running) && cfg.enabled) {
        start_tally_intercom(cfg);
    }
}

bool SdkLanVidBackend::start_iso_all(const IsoSessionConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.iso = cfg;
    save_settings_to_file(config_path_, settings_);
    if (!mc_ || !mc_running_) return false;

    LV_IsoSessionConfig raw{};
    copy_cstr(raw.output_dir, cfg.output_dir);
    copy_cstr(raw.session_name, cfg.session_name);
    raw.container = int32_t(cfg.container);
    raw.record_program = cfg.record_program ? 1 : 0;
    raw.slot_mask = cfg.slot_mask;
    const int rc = lv_multicam_rec_start_all(mc_, &raw);
    append_log_locked(rc == LV_OK ? ("ISO REC ALL started in " + cfg.output_dir)
                                  : ("ISO REC ALL failed: " + std::string(lv_error_string(rc))));
    return rc == LV_OK;
}

void SdkLanVidBackend::stop_iso_all() {
    std::lock_guard<std::mutex> lk(mu_);
    if (mc_ && mc_running_) {
        lv_multicam_rec_stop_all(mc_);
        append_log_locked("ISO REC ALL stopped.");
    }
}

bool SdkLanVidBackend::set_iso_slot_recording(uint32_t slot, bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!mc_ || !mc_running_) return false;
    return lv_multicam_rec_slot(mc_, slot, on ? 1 : 0) == LV_OK;
}

void SdkLanVidBackend::set_iso_config(const IsoSessionConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    settings_.iso = cfg;
    save_settings_to_file(config_path_, settings_);
}

void SdkLanVidBackend::set_videobus_config(const VideoBusConfig& cfg) {
    bool need_restart_mc = false;
    MultiCamConfig mc_cfg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        need_restart_mc = (cfg.publish_video_bus != settings_.videobus.publish_video_bus ||
                           cfg.video_bus_name != settings_.videobus.video_bus_name);
        settings_.videobus = cfg;
        mc_cfg = settings_.multicam;
        save_settings_to_file(config_path_, settings_);
        if (mc_ && mc_running_ && !need_restart_mc) {
            lv_multicam_set_vcam(mc_, std::min(cfg.vcam_count, 8u), cfg.vcam_placeholder ? 1 : 0);
        }
    }
    if (need_restart_mc && mc_running_) {
        start_multicam(mc_cfg);
    }
}

IsoVideoBusLiveState SdkLanVidBackend::iso_videobus_state() const {
    std::lock_guard<std::mutex> lk(mu_);
    IsoVideoBusLiveState out;
    if (!mc_ || !mc_running_) return out;

    LV_MultiCamSessionInfo sinfo{};
    if (lv_multicam_get_session_info(mc_, settings_.iso.output_dir.c_str(), &sinfo) == LV_OK) {
        out.recording_any = sinfo.recording_any != 0;
        out.video_bus_open = sinfo.video_bus_open != 0;
        out.session_dir = sinfo.session_dir;
        out.session_timecode = sinfo.session_timecode[0] ? sinfo.session_timecode : "00:00:00:00";
        out.disk_free_bytes = sinfo.disk_free_bytes;

        out.program_stats.slot_index = -1;
        out.program_stats.label = "PGM_Master";
        out.program_stats.recording = sinfo.program_stats.recording != 0;
        out.program_stats.waiting_for_keyframe = sinfo.program_stats.waiting_for_keyframe != 0;
        out.program_stats.path = sinfo.program_stats.path;
        out.program_stats.bytes = sinfo.program_stats.bytes;
        out.program_stats.duration_us = sinfo.program_stats.duration_us;
        out.program_stats.frames = sinfo.program_stats.frames;
        out.program_stats.write_mbps = sinfo.program_stats.write_mbps;
    }

    const uint32_t cnt = lv_multicam_slot_count(mc_);
    for (uint32_t i = 0; i < cnt; ++i) {
        LV_IsoSlotStats st{};
        if (lv_multicam_get_rec_stats(mc_, i, &st) != LV_OK) continue;
        if (!st.recording && !st.path[0]) continue;
        LV_MultiCamSlotInfo si{};
        lv_multicam_get_slot_info(mc_, i, &si);
        IsoSlotState row;
        row.slot_index = int32_t(i);
        row.label = si.label[0] ? si.label : ("CAM " + std::to_string(i + 1));
        row.recording = st.recording != 0;
        row.waiting_for_keyframe = st.waiting_for_keyframe != 0;
        row.path = st.path;
        row.bytes = st.bytes;
        row.duration_us = st.duration_us;
        row.frames = st.frames;
        row.write_mbps = st.write_mbps;
        out.slot_stats.push_back(std::move(row));
    }
    return out;
}

std::vector<StreamTelemetry> SdkLanVidBackend::all_stream_telemetry() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<StreamTelemetry> out;
    out.reserve(telemetry_.size());
    for (const auto& kv : telemetry_) out.push_back(kv.second);
    return out;
}

std::vector<std::string> SdkLanVidBackend::recent_logs() const {
    std::lock_guard<std::mutex> lk(mu_);
    return std::vector<std::string>(logs_.begin(), logs_.end());
}

void SdkLanVidBackend::set_add_source_callback(AddSourceCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    add_source_cb_ = std::move(cb);
}

bool SdkLanVidBackend::request_add_obs_source(uint32_t slot_index, const std::string& source_name) {
    AddSourceCallback cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cb = add_source_cb_;
    }
    return cb ? cb(slot_index, source_name) : false;
}

void SdkLanVidBackend::set_sender_lifecycle_callback(SenderLifecycleCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    sender_life_cb_ = std::move(cb);
}

// ---- Live Zero-Tear Media Data-Plane ----

bool SdkLanVidBackend::acquire_multicam_frame_bgra(uint32_t slot, std::vector<uint8_t>& out_buf,
                                                   int& out_w, int& out_h, uint64_t& inout_seq) {
    std::shared_lock<std::shared_mutex> mlk(mc_life_mu_);
    if (!mc_ || !mc_running_.load(std::memory_order_acquire)) return false;
    if (out_buf.empty()) out_buf.resize(1920u * 1080u * 4u);
    int w = 0, h = 0;
    int rc = lv_multicam_get_latest_frame_bgra(mc_, slot, out_buf.data(), out_buf.size(), &w, &h, &inout_seq);
    if (rc == LV_ERR_BUFFER_TOO_SMALL && w > 0 && h > 0) {
        out_buf.resize(size_t(w) * size_t(h) * 4u);
        rc = lv_multicam_get_latest_frame_bgra(mc_, slot, out_buf.data(), out_buf.size(), &w, &h, &inout_seq);
    }
    if (rc == 1 && w > 0 && h > 0) {
        out_w = w;
        out_h = h;
        return true;
    }
    return false;
}

int SdkLanVidBackend::pop_multicam_audio_pcm16(uint32_t slot, int16_t* out_stereo, int num_frames) {
    std::shared_lock<std::shared_mutex> mlk(mc_life_mu_);
    if (!mc_ || !mc_running_.load(std::memory_order_acquire)) return 0;
    return lv_multicam_pop_slot_audio_pcm16(mc_, slot, out_stereo, num_frames);
}

void SdkLanVidBackend::push_sender_video_nv12(bool is_preview, const uint8_t* y, int ys,
                                              const uint8_t* uv, int uvs, int w, int h, uint32_t ts_us) {
    if (!is_sender_running(is_preview)) return;
    LvSenderHandle* handle = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    std::unique_lock<std::mutex> lk(tx_mu, std::try_to_lock);
    if (!lk.owns_lock() || !handle) return;
    LV_YuvPlanes p{};
    p.plane_y = y;
    p.plane_u = uv;
    p.plane_v = nullptr;
    p.y_stride = ys;
    p.u_stride = uvs;
    p.v_stride = uvs;
    p.uv_pixel_stride = 2;
    p.pixel_format = LV_PIXEL_FORMAT_NV12;
    lv_sender_push_yuv_planes(handle, &p, w, h, ts_us);
}

void SdkLanVidBackend::push_sender_video_i420(bool is_preview, const uint8_t* y, int ys,
                                              const uint8_t* u, int us, const uint8_t* v, int vs,
                                              int w, int h, uint32_t ts_us) {
    if (!is_sender_running(is_preview)) return;
    LvSenderHandle* handle = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    std::unique_lock<std::mutex> lk(tx_mu, std::try_to_lock);
    if (!lk.owns_lock() || !handle) return;
    LV_YuvPlanes p{};
    p.plane_y = y;
    p.plane_u = u;
    p.plane_v = v;
    p.y_stride = ys;
    p.u_stride = us;
    p.v_stride = vs;
    p.uv_pixel_stride = 1;
    p.pixel_format = LV_PIXEL_FORMAT_I420;
    lv_sender_push_yuv_planes(handle, &p, w, h, ts_us);
}

void SdkLanVidBackend::push_sender_video_packed(bool is_preview, const uint8_t* data, int stride,
                                                int w, int h, PixelFormat fmt, uint32_t ts_us) {
    if (!is_sender_running(is_preview)) return;
    LvSenderHandle* handle = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    std::unique_lock<std::mutex> lk(tx_mu, std::try_to_lock);
    if (!lk.owns_lock() || !handle) return;
    lv_sender_push_packed_frame(handle, data, w, h, stride, int(fmt), ts_us);
}

void SdkLanVidBackend::push_sender_audio(bool is_preview, const void* data, int num_frames,
                                         int sample_rate, int channels, AudioFormat fmt, uint32_t ts_us) {
    if (!is_sender_running(is_preview)) return;
    LvSenderHandle* handle = is_preview ? tx_pvw_ : tx_main_;
    std::mutex& tx_mu = is_preview ? tx_pvw_mu_ : tx_main_mu_;
    std::unique_lock<std::mutex> lk(tx_mu, std::try_to_lock);
    if (!lk.owns_lock() || !handle) return;
    lv_sender_push_audio_chunk(handle, data, num_frames, sample_rate, channels, int(fmt), ts_us);
}

}  // namespace obs_lanvid
