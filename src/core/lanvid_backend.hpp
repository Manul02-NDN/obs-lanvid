#pragma once
// Complete domain model and backend abstraction for obs-lanvid covering 100% of
// LanVid Video Protocol v3.0.0 (LVSP v1 & LVC DCT, H.264/H.265, Multi-Cam 1..16,
// VideoPlayoutBuffer, Direct RX, Dual-NIC TX, Remote Camera Control, Bidirectional
// VideoConfigSync, Tally & Full-Duplex Intercom, ISO Recording, and VideoBus).

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace obs_lanvid {

// ---- Protocol Enumerations (1:1 with lanvid_types.h & packet.hpp) ----

enum class PixelFormat : int32_t {
    Bgra8888 = 0,
    Rgba8888 = 1,
    I420     = 2,
    Nv12     = 3,
    Nv21     = 4
};

enum class AudioFormat : int32_t {
    Pcm16   = 0,
    Float32 = 1
};

enum class CodecType : int32_t {
    LanVidDct = 0,  // Intra-only slice-parallel AVX2/NEON DCT (< 2 ms)
    H264      = 1,  // Zero-latency H.264 (AVC) Annex-B
    H265      = 2   // Zero-latency H.265 (HEVC) Annex-B
};

enum class ChromaFormat : int32_t {
    Yuv420 = 0,
    Yuv422 = 1,
    Yuv444 = 2
};

enum class ConcealmentMode : int32_t {
    Gray      = 0,
    PrevFrame = 1
};

enum class StreamState : int32_t {
    Stopped   = 0,
    Starting  = 1,
    Running   = 2,
    Connected = 3,
    Error     = 4
};

enum class NetInterfaceType : uint8_t {
    Other       = 0,
    Ethernet    = 1,
    Wifi        = 2,
    UsbEthernet = 3,
    Virtual     = 4
};

enum class MultiCamPortMode : int32_t {
    SingleDemux     = 0,  // All senders -> base_port (5006), demux by sender IP:port
    SequentialPorts = 1   // Slot N -> base_port + 2*N (5006, 5008, ...)
};

enum class TallyState : uint8_t {
    Standby = 0,
    Preview = 1,
    Program = 2
};

enum class CameraLens : uint8_t {
    Wide      = 0,
    UltraWide = 1,
    Tele      = 2,
    Front     = 3
};

enum class QualityPreset : uint8_t {
    P360  = 0,
    P720  = 1,
    P1080 = 2,
    P4K   = 3
};

enum class IsoContainer : int32_t {
    Mp4 = 0,
    Mkv = 1,
    Mov = 2
};

enum class SignalLossBehavior : int32_t {
    HoldLastFrame = 0,
    StandbyCard   = 1,
    ClearAlpha    = 2
};

enum class WorkflowPreset : int32_t {
    UltraLowLatencyLanDct = 0,  // LVC DCT, Q82, 4:2:0, Fixed 16ms, FEC off
    WifiBroadcastH264     = 1,  // H.264, 15 Mbps, AIMD on, FEC 6, Adaptive 50ms, Wi-Fi 1+1
    Studio4kEthernetHevc  = 2   // H.265, 45 Mbps, Fixed 16ms, FEC 4, CRC on
};

// ---- Runtime Introspection ----

struct NetInterfaceInfo {
    std::string id;
    std::string system_name;
    std::string friendly_name;
    NetInterfaceType type = NetInterfaceType::Other;
    bool is_up = false;
    std::string ipv4;
    std::string subnet_mask;
    std::string mac;
    uint32_t link_speed_mbps = 0;
    uint32_t if_index = 0;
};

struct DiscoveredPeer {
    std::string ip;
    uint16_t port = 5000;
    uint32_t rtt_ms = 0;
    std::string name;
    std::string os;
    std::string simd;
    std::string role;  // "video" or ""
};

struct CodecCapability {
    CodecType codec = CodecType::LanVidDct;
    std::string name;
    std::string encode_backend;
    std::string decode_backend;
    bool encode_hw = false;
    bool decode_hw = false;
    bool available = true;
};

struct AudioDeviceInfo {
    std::string id;
    std::string name;
    bool is_default = false;
    bool is_input = false;
    int32_t sample_rate = 48000;
    int32_t channels = 2;
};

struct RuntimeDiagnostics {
    std::string plugin_version = "1.0.0";
    std::string sdk_version = "3.0.0";
    std::string protocol_version = "LVSP v1 / LVC";
    std::string backend_mode = "Interactive UI Preview (Mock)";
    std::string platform_os;
    std::string hostname;
    std::string cpu_simd;
    bool simd_enabled = true;
    uint32_t hw_threads = 8;
    bool qos_dscp_ef_active = true;
    std::vector<CodecCapability> codecs;
};

// ---- Section 1: Global Network & Discovery Configuration ----

struct NetworkConfig {
    std::string primary_nic_ip = "0.0.0.0";
    std::string secondary_nic_ip;  // Optional Dual-NIC 1+1 failover
    std::string device_name = "OBS Studio — LanVid";
    bool enable_udp_discovery = true;
    uint16_t discovery_port_video = 5023;
    uint16_t discovery_port_legacy = 5099;
    bool enable_mdns = true;
    bool enable_qos_dscp = true;
    bool enable_simd = true;
    bool show_disconnected_nics = false;
    std::string ui_language = "auto";  // "auto", "uk-UA", "en-US"
};

// ---- Section 2: Multi-Cam Hub (1..16 slots) & Per-Slot State ----

struct MultiCamConfig {
    std::string bind_ip = "0.0.0.0";
    uint16_t base_port = 5006;
    MultiCamPortMode port_mode = MultiCamPortMode::SingleDemux;
    uint32_t max_slots = 8;  // 1..16
    bool auto_assign = true;
    uint32_t default_playout_delay_ms = 33;  // 5..250 ms
    bool default_playout_fixed = true;
    double default_audio_target_ms = 12.0;   // 5..60 ms
    ConcealmentMode default_conceal_mode = ConcealmentMode::PrevFrame;
    double default_frame_timeout_ms = 25.0;
    int32_t default_decode_threads = 0;      // 0 = auto
    PixelFormat output_format = PixelFormat::Bgra8888;
};

struct MultiCamSlotState {
    int32_t index = 0;  // 0..15
    uint32_t camera_id = 0;
    std::string label;
    std::string source_name;
    std::string sender_ip;
    std::string pinned_ip;
    uint16_t listen_port = 5006;
    bool bound = false;
    bool streaming = false;
    int32_t width = 0;
    int32_t height = 0;
    double fps = 0.0;
    std::string codec = "H.264";
    bool codec_is_hw = true;
    double bitrate_mbps = 0.0;
    double latency_ms = 0.0;
    int32_t battery_pct = -1;
    int32_t temp_c = -100;
    float audio_peak_dbfs = -120.0f;
    uint64_t audio_packets = 0;    // camera microphone packets received on the hub port
    double audio_buffer_ms = 0.0;  // current audio jitter-buffer depth
    TallyState tally = TallyState::Standby;
    bool recording = false;
    bool vcam_active = false;
    uint64_t frames = 0;

    // VideoPlayoutBuffer & per-slot receiver tuning
    uint32_t playout_delay_ms = 33;
    double playout_effective_ms = 33.0;
    bool playout_fixed_mode = true;
    double playout_jitter_ms = 0.0;
    uint64_t playout_drops = 0;
    uint64_t playout_holds = 0;
    double audio_target_ms = 12.0;
    float audio_volume = 1.0f;
    ConcealmentMode conceal_mode = ConcealmentMode::PrevFrame;

    // Camera Badge & VideoConfigSync status
    uint8_t assigned_cam_number = 0;  // 1..16
    std::string assigned_cam_tag;
    std::array<uint8_t, 4> badge_rgba{56, 139, 253, 255};
    bool config_synced = false;

    // Optional zero-transcode raw UDP relay targets ("ip:port, ip2:port2")
    std::string relay_targets;
};

// ---- Section 3: Remote Camera Control & Bidirectional Video Config Sync ----

struct CameraControlState {
    uint32_t camera_id = 0;
    uint32_t revision = 0;
    CameraLens lens = CameraLens::Wide;
    bool focus_auto = true;
    uint16_t focus_pos = 500;  // 0 (near) .. 1000 (infinity)
    QualityPreset quality = QualityPreset::P1080;
    bool torch_enabled = false;
    bool exposure_locked = false;
    uint16_t zoom_x100 = 100;  // 100 = 1.00x .. 1000 = 10.00x
};

struct VideoConfigSyncState {
    uint64_t config_revision = 0;
    uint32_t origin_id = 1;
    uint32_t camera_id = 0;
    uint8_t assigned_cam_number = 1;  // 0..16
    QualityPreset resolution_preset = QualityPreset::P1080;
    uint8_t target_fps = 60;          // 24/25/30/50/60
    CodecType codec = CodecType::H264;
    uint32_t bitrate_kbps = 25000;    // 5000..150000
    uint16_t video_delay_ms = 33;     // 5..250
    bool fixed_delay_mode = true;
    CameraLens camera_lens = CameraLens::Wide;
    bool has_badge_color = true;
    std::array<uint8_t, 4> badge_accent_rgba{56, 139, 253, 255};
    std::string assigned_cam_tag = "CAM 1";
    bool sync_ack = false;
};

// ---- Section 4: LanVid Sender / Output Configuration ----

struct SenderChannelConfig {
    bool enabled = false;
    std::string dest_ip = "127.0.0.1";
    uint16_t dest_port = 5000;
    std::vector<std::string> extra_destinations;  // Multi-target zero-re-encode UDP fan-out ("ip:port")
    std::string primary_nic_ip = "0.0.0.0";
    std::string secondary_nic_ip;
    bool match_obs_video = true;
    int32_t width = 1920;
    int32_t height = 1080;
    double fps = 60.0;
    PixelFormat input_format = PixelFormat::Nv12;

    CodecType codec = CodecType::LanVidDct;
    // LVC DCT
    int32_t quality = 80;       // 1..100
    ChromaFormat chroma = ChromaFormat::Yuv420;
    int32_t slice_height = 16;  // 8/16/32
    // H.264 / H.265
    uint32_t bitrate_kbps = 12000;     // 250..150000
    uint32_t keyframe_interval = 120;  // frames
    // AIMD Adaptive Quality
    bool adaptive_quality = false;
    int32_t q_min = 35;
    int32_t q_max = 85;
    // Transport & Reliability
    int32_t mtu = 1400;          // 256..9000
    bool enable_crc = true;
    int32_t fec_group_size = 6;  // 0=off, 2..16
    double pace_mbps = 0.0;      // 0=unpaced
    int32_t threads = 0;         // 0=auto
    // 1-2ch Stereo Audio TX
    bool audio_enabled = true;
    int32_t audio_track = 0;     // 0=OBS Program Mix, 1..6=Track
    int32_t audio_channels = 2;  // 1 or 2
    int32_t audio_sample_rate = 48000;
    AudioFormat audio_format = AudioFormat::Pcm16;
};

// ---- Section 5: Tally & Full-Duplex Intercom ----

struct TallyIntercomConfig {
    bool enabled = true;
    uint16_t bind_port = 5022;
    bool auto_sync_obs_tally = true;
    bool high_bright_default = false;
    bool wifi_redundancy = false;
    uint32_t wifi_stagger_us = 1500;

    std::string mic_device_id;
    std::string headphones_device_id;
    bool talk_active = false;
    bool latch_mode = false;
    bool all_call = false;
    bool listen_muted = false;
    float rx_gain = 1.0f;         // 0.0 .. 2.0
    float sidetone_gain = 0.15f;  // 0.0 .. 1.0
    bool duck_program_enabled = true;
    bool intercom_use_opus = true;  // true=Opus 48kHz mono, false=PCM16

    // Split Tally vs Intercom voice routing:
    // When false, OBS serves Tally + Camera Control + ConfigSync ONLY without seizing Mic/Headphones
    // audio devices, allowing standalone LanVid Intercom (:5024) to handle voice cleanly.
    bool enable_voice_intercom = true;
    std::string external_intercom_host;
    uint16_t external_intercom_port = 5024;
};

struct TallyCameraState {
    uint32_t camera_id = 0;
    std::string label;
    std::string address;
    bool connected = false;
    TallyState tally_state = TallyState::Standby;
    bool manual_override = false;
    bool rec_trigger = false;
    bool high_bright = false;
    bool talk_to_cam = false;
    bool listen_from_cam = true;
    uint8_t battery_pct = 100;
    int8_t temp_c = 32;
    bool operator_speaking = false;
    float voice_peak_dbfs = -120.0f;
    uint64_t tally_tx_count = 0;
    uint64_t intercom_rx_pkts = 0;
    uint64_t intercom_tx_pkts = 0;
    uint8_t assigned_cam_number = 0;
    std::string assigned_cam_tag;
    bool config_synced = false;
};

struct IntercomLiveState {
    bool server_running = false;
    uint16_t bound_port = 5022;
    bool director_speaking = false;
    float ducking_gain = 1.0f;
    float tx_peak_dbfs = -120.0f;
    float rx_peak_dbfs = -120.0f;
    uint64_t tx_packets = 0;
    uint64_t rx_packets = 0;
    uint64_t duplicates_dropped = 0;
};

// ---- Section 6: ISO Recording & Virtual Camera VideoBus ----

struct IsoSessionConfig {
    std::string output_dir;
    std::string session_name = "LanVid_OBS";
    IsoContainer container = IsoContainer::Mp4;
    bool record_program = true;
    bool sync_with_obs_recording = false;
    uint32_t slot_mask = 0xFFFFu;
};

struct IsoSlotState {
    int32_t slot_index = 0;  // -1 for PGM Master
    std::string label;
    bool recording = false;
    bool waiting_for_keyframe = false;
    std::string path;
    uint64_t bytes = 0;
    uint64_t duration_us = 0;
    uint64_t frames = 0;
    double write_mbps = 0.0;
};

struct VideoBusConfig {
    bool publish_video_bus = false;
    uint32_t vcam_count = 4;  // 0..8
    bool vcam_placeholder = true;
    std::string video_bus_name = "LanVidVideoBus_v1";
};

struct IsoVideoBusLiveState {
    bool recording_any = false;
    std::string session_dir;
    std::string session_timecode = "00:00:00:00";
    uint64_t disk_free_bytes = 0;
    IsoSlotState program_stats;
    std::vector<IsoSlotState> slot_stats;
    bool video_bus_open = false;
};

// ---- Section 7: Unified Telemetry & Rolling Graphs ----

struct StreamTelemetry {
    std::string stream_key;
    std::string display_name;
    bool is_sender = false;
    StreamState state = StreamState::Stopped;
    int32_t width = 0;
    int32_t height = 0;
    int32_t active_quality = 80;
    double fps = 0.0;
    double bitrate_mbps = 0.0;
    double latency_p50_ms = 0.0;
    double latency_p99_ms = 0.0;
    double encode_decode_ms = 0.0;
    double jitter_ms = 0.0;
    double packet_loss_pct = 0.0;
    uint64_t frames_total = 0;
    uint64_t frames_concealed = 0;
    uint64_t packets_total = 0;
    uint64_t fec_recovered = 0;
    uint64_t crc_errors = 0;
    uint64_t late_packets = 0;
    uint64_t failover_packets = 0;
    uint64_t secondary_bytes = 0;
    uint64_t audio_packets = 0;
    double audio_kbps = 0.0;
    double audio_buffer_ms = 0.0;
    float audio_peak_l_dbfs = -120.0f;
    float audio_peak_r_dbfs = -120.0f;
    CodecType active_codec = CodecType::H264;
    bool codec_is_hardware = true;
    uint32_t target_bitrate_kbps = 0;
    std::string codec_backend;
    std::deque<double> latency_history;
    std::deque<double> bitrate_history;
    std::deque<double> loss_history;
};

// ---- Complete Persisted Plugin Settings ----

struct AutoColorMatchSavedConfig {
    int      mode                = 0;  // 0=Off, 1=OneShotLock, 2=ContinuousLive, 3=NeutralAuto
    uint16_t master_stream_id    = 0;
    bool     allow_physical_ctrl = true;
};

struct PluginSettings {
    NetworkConfig network;
    MultiCamConfig multicam;
    SenderChannelConfig main_output;
    SenderChannelConfig preview_output;
    TallyIntercomConfig tally_intercom;
    IsoSessionConfig iso;
    VideoBusConfig videobus;
    AutoColorMatchSavedConfig auto_color_match;
};

// ---- Backend Abstraction Interface (Mock in Phase 1 -> LanVidSDK v3.0.0 in Phase 2) ----

class ILanVidBackend {
public:
    virtual ~ILanVidBackend() = default;

    // Lifecycle & periodic tick (called from UI timer or service thread)
    virtual void tick() = 0;
    virtual RuntimeDiagnostics runtime_diagnostics() const = 0;
    virtual PluginSettings settings() const = 0;
    virtual void apply_settings(const PluginSettings& s) = 0;
    virtual void apply_workflow_preset(WorkflowPreset preset) = 0;
    virtual bool export_settings_json(const std::string& path) const = 0;
    virtual bool import_settings_json(const std::string& path) = 0;
    virtual void reset_defaults() = 0;

    // Network & Discovery
    virtual std::vector<NetInterfaceInfo> list_network_interfaces(bool include_disconnected) const = 0;
    virtual std::vector<DiscoveredPeer> scan_lan_peers(int timeout_ms = 400) = 0;
    virtual std::vector<DiscoveredPeer> last_discovered_peers() const = 0;
    virtual std::string build_connection_qr_uri() const = 0;
    virtual void set_network_config(const NetworkConfig& cfg) = 0;

    // Multi-Cam Hub
    virtual bool start_multicam(const MultiCamConfig& cfg) = 0;
    virtual void stop_multicam() = 0;
    virtual bool is_multicam_running() const = 0;
    virtual std::vector<MultiCamSlotState> multicam_slots() const = 0;
    virtual void set_slot_label(uint32_t slot, const std::string& label) = 0;
    virtual void pin_slot(uint32_t slot, const std::string& ip) = 0;
    virtual void release_slot(uint32_t slot) = 0;
    virtual void set_slot_playout(uint32_t slot, uint32_t delay_ms, bool fixed_mode) = 0;
    virtual void set_slot_audio(uint32_t slot, double target_ms, float volume) = 0;
    virtual void set_slot_concealment(uint32_t slot, ConcealmentMode mode) = 0;
    virtual void set_program_slot(int slot) = 0;
    virtual void set_preview_slot(int slot) = 0;
    virtual void force_slot_idr(uint32_t slot) = 0;
    virtual bool save_slot_screenshot(uint32_t slot, const std::string& path) = 0;
    virtual uint16_t multicam_bound_port() const { return settings().multicam.base_port; }
    virtual void set_slot_relay(uint32_t /*slot*/, const std::string& /*targets_csv*/) {}
    virtual std::string slot_relay(uint32_t /*slot*/) const { return {}; }

    // Remote Camera Control & Bidirectional Video Config Sync
    virtual CameraControlState camera_control_state(uint32_t camera_id) const = 0;
    virtual bool send_camera_control(const CameraControlState& ctl) = 0;
    virtual VideoConfigSyncState video_config_sync_state(uint32_t camera_id) const = 0;
    virtual bool send_video_config_sync(const VideoConfigSyncState& cfg) = 0;
    virtual bool request_camera_keyframe(uint32_t camera_id) = 0;

    // Sender / Output TX (Main Program + Preview)
    virtual bool start_sender(bool is_preview, const SenderChannelConfig& cfg) = 0;
    virtual void stop_sender(bool is_preview) = 0;
    virtual bool is_sender_running(bool is_preview) const = 0;
    virtual void update_sender_live(bool is_preview, int quality, uint32_t bitrate_kbps,
                                    int fec_group_size, bool aimd_enabled, int q_min, int q_max) = 0;
    virtual void force_sender_keyframe(bool is_preview) = 0;
    virtual void set_sender_config(bool /*is_preview*/, const SenderChannelConfig& /*cfg*/) {}
    virtual void set_sender_extra_destinations(bool /*is_preview*/,
                                               const std::vector<std::string>& /*targets*/) {}

    // Tally & Full-Duplex Intercom
    virtual bool start_tally_intercom(const TallyIntercomConfig& cfg) = 0;
    virtual void stop_tally_intercom() = 0;
    virtual IntercomLiveState intercom_live_state() const = 0;
    virtual std::vector<TallyCameraState> tally_cameras() const = 0;
    virtual std::vector<AudioDeviceInfo> list_audio_devices() const = 0;
    virtual void set_camera_tally(uint32_t camera_id, TallyState state, const std::string& label,
                                  bool rec_trigger, bool high_bright, bool manual_override) = 0;
    virtual void set_camera_intercom(uint32_t camera_id, bool talk_to_cam, bool listen_from_cam,
                                     bool all_call) = 0;
    virtual void set_director_intercom_state(bool talk_active, bool latch_mode, bool all_call,
                                             bool listen_muted, float rx_gain, float sidetone_gain) = 0;
    virtual void set_tally_intercom_config(const TallyIntercomConfig& cfg) = 0;

    // ISO Recording & VideoBus
    virtual bool start_iso_all(const IsoSessionConfig& cfg) = 0;
    virtual void stop_iso_all() = 0;
    virtual bool set_iso_slot_recording(uint32_t slot, bool on) = 0;
    virtual void set_iso_config(const IsoSessionConfig& cfg) = 0;
    virtual void set_videobus_config(const VideoBusConfig& cfg) = 0;
    virtual IsoVideoBusLiveState iso_videobus_state() const = 0;

    // Telemetry & Logs
    virtual std::vector<StreamTelemetry> all_stream_telemetry() const = 0;
    virtual std::vector<std::string> recent_logs() const = 0;

    // Optional OBS Integration Callback: 1-click "Add Slot as OBS Source"
    using AddSourceCallback = std::function<bool(uint32_t slot_index, const std::string& source_name)>;
    virtual void set_add_source_callback(AddSourceCallback cb) = 0;
    virtual bool request_add_obs_source(uint32_t slot_index, const std::string& source_name) = 0;

    // Live Media Data-Plane Hooks (used by OBS Source RX and OBS Program/Preview Output TX)
    virtual bool is_live_sdk() const { return false; }
    virtual bool acquire_multicam_frame_bgra(uint32_t /*slot*/, std::vector<uint8_t>& /*out_buf*/,
                                             int& /*out_w*/, int& /*out_h*/, uint64_t& /*inout_seq*/) {
        return false;
    }
    virtual int pop_multicam_audio_pcm16(uint32_t /*slot*/, int16_t* /*out_stereo*/, int /*num_frames*/) {
        return 0;
    }
    virtual void push_sender_video_nv12(bool /*is_preview*/, const uint8_t* /*y*/, int /*ys*/,
                                        const uint8_t* /*uv*/, int /*uvs*/, int /*w*/, int /*h*/,
                                        uint32_t /*ts_us*/) {}
    virtual void push_sender_video_i420(bool /*is_preview*/, const uint8_t* /*y*/, int /*ys*/,
                                        const uint8_t* /*u*/, int /*us*/, const uint8_t* /*v*/, int /*vs*/,
                                        int /*w*/, int /*h*/, uint32_t /*ts_us*/) {}
    virtual void push_sender_video_packed(bool /*is_preview*/, const uint8_t* /*data*/, int /*stride*/,
                                          int /*w*/, int /*h*/, PixelFormat /*fmt*/, uint32_t /*ts_us*/) {}
    virtual void push_sender_audio(bool /*is_preview*/, const void* /*data*/, int /*num_frames*/,
                                   int /*sample_rate*/, int /*channels*/, AudioFormat /*fmt*/,
                                   uint32_t /*ts_us*/) {}

    using SenderLifecycleCallback =
        std::function<void(bool is_preview, bool running, const SenderChannelConfig& cfg)>;
    virtual void set_sender_lifecycle_callback(SenderLifecycleCallback /*cb*/) {}
};

// Global plugin backend accessor (safe across OBS Source, Filter, Tool, and Dock)
ILanVidBackend& global_backend();
void set_global_backend(std::shared_ptr<ILanVidBackend> backend);

}  // namespace obs_lanvid
