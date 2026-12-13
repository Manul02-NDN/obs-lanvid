#pragma once
// Live Phase 2 Backend powered by LanVid Video SDK v3.0.0 (lanvid/lanvid_sdk.h).
// Implements 100% of ILanVidBackend over the real LVSP v1 / LVC / H.264 / H.265 engine.

#include <atomic>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <thread>

#include "core/intercom_audio_io.hpp"
#include "core/lan_advertiser.hpp"
#include "core/lanvid_backend.hpp"

struct LvMultiCamHandle;
struct LvSenderHandle;
struct LvTallyIntercomHandle;

namespace obs_lanvid {

class SdkLanVidBackend final : public ILanVidBackend {
public:
    SdkLanVidBackend();
    ~SdkLanVidBackend() override;

    SdkLanVidBackend(const SdkLanVidBackend&) = delete;
    SdkLanVidBackend& operator=(const SdkLanVidBackend&) = delete;

    bool is_live_sdk() const override { return true; }

    void tick() override;
    RuntimeDiagnostics runtime_diagnostics() const override;
    PluginSettings settings() const override;
    void apply_settings(const PluginSettings& s) override;
    void apply_workflow_preset(WorkflowPreset preset) override;
    bool export_settings_json(const std::string& path) const override;
    bool import_settings_json(const std::string& path) override;
    void reset_defaults() override;

    std::vector<NetInterfaceInfo> list_network_interfaces(bool include_disconnected) const override;
    std::vector<DiscoveredPeer> scan_lan_peers(int timeout_ms = 400) override;
    std::vector<DiscoveredPeer> last_discovered_peers() const override;
    std::string build_connection_qr_uri() const override;
    void set_network_config(const NetworkConfig& cfg) override;

    bool start_multicam(const MultiCamConfig& cfg) override;
    void stop_multicam() override;
    bool is_multicam_running() const override;
    std::vector<MultiCamSlotState> multicam_slots() const override;
    void set_slot_label(uint32_t slot, const std::string& label) override;
    void pin_slot(uint32_t slot, const std::string& ip) override;
    void release_slot(uint32_t slot) override;
    void set_slot_playout(uint32_t slot, uint32_t delay_ms, bool fixed_mode) override;
    void set_slot_audio(uint32_t slot, double target_ms, float volume) override;
    void set_slot_concealment(uint32_t slot, ConcealmentMode mode) override;
    void set_program_slot(int slot) override;
    void set_preview_slot(int slot) override;
    void force_slot_idr(uint32_t slot) override;
    bool save_slot_screenshot(uint32_t slot, const std::string& path) override;
    uint16_t multicam_bound_port() const override;
    void set_slot_relay(uint32_t slot, const std::string& targets_csv) override;
    std::string slot_relay(uint32_t slot) const override;

    CameraControlState camera_control_state(uint32_t camera_id) const override;
    bool send_camera_control(const CameraControlState& ctl) override;
    VideoConfigSyncState video_config_sync_state(uint32_t camera_id) const override;
    bool send_video_config_sync(const VideoConfigSyncState& cfg) override;
    bool request_camera_keyframe(uint32_t camera_id) override;

    bool start_sender(bool is_preview, const SenderChannelConfig& cfg) override;
    void stop_sender(bool is_preview) override;
    bool is_sender_running(bool is_preview) const override;
    void update_sender_live(bool is_preview, int quality, uint32_t bitrate_kbps,
                            int fec_group_size, bool aimd_enabled, int q_min, int q_max) override;
    void force_sender_keyframe(bool is_preview) override;
    void set_sender_config(bool is_preview, const SenderChannelConfig& cfg) override;
    void set_sender_extra_destinations(bool is_preview, const std::vector<std::string>& targets) override;

    bool start_tally_intercom(const TallyIntercomConfig& cfg) override;
    void stop_tally_intercom() override;
    IntercomLiveState intercom_live_state() const override;
    std::vector<TallyCameraState> tally_cameras() const override;
    std::vector<AudioDeviceInfo> list_audio_devices() const override;
    void set_camera_tally(uint32_t camera_id, TallyState state, const std::string& label,
                          bool rec_trigger, bool high_bright, bool manual_override) override;
    void set_camera_intercom(uint32_t camera_id, bool talk_to_cam, bool listen_from_cam,
                             bool all_call) override;
    void set_director_intercom_state(bool talk_active, bool latch_mode, bool all_call,
                                     bool listen_muted, float rx_gain, float sidetone_gain) override;
    void set_tally_intercom_config(const TallyIntercomConfig& cfg) override;

    bool start_iso_all(const IsoSessionConfig& cfg) override;
    void stop_iso_all() override;
    bool set_iso_slot_recording(uint32_t slot, bool on) override;
    void set_iso_config(const IsoSessionConfig& cfg) override;
    void set_videobus_config(const VideoBusConfig& cfg) override;
    IsoVideoBusLiveState iso_videobus_state() const override;

    std::vector<StreamTelemetry> all_stream_telemetry() const override;
    std::vector<std::string> recent_logs() const override;

    void set_add_source_callback(AddSourceCallback cb) override;
    bool request_add_obs_source(uint32_t slot_index, const std::string& source_name) override;

    // Live Media Data-Plane
    bool acquire_multicam_frame_bgra(uint32_t slot, std::vector<uint8_t>& out_buf,
                                     int& out_w, int& out_h, uint64_t& inout_seq) override;
    int pop_multicam_audio_pcm16(uint32_t slot, int16_t* out_stereo, int num_frames) override;
    void push_sender_video_nv12(bool is_preview, const uint8_t* y, int ys,
                                const uint8_t* uv, int uvs, int w, int h, uint32_t ts_us) override;
    void push_sender_video_i420(bool is_preview, const uint8_t* y, int ys,
                                const uint8_t* u, int us, const uint8_t* v, int vs,
                                int w, int h, uint32_t ts_us) override;
    void push_sender_video_packed(bool is_preview, const uint8_t* data, int stride,
                                  int w, int h, PixelFormat fmt, uint32_t ts_us) override;
    void push_sender_audio(bool is_preview, const void* data, int num_frames,
                           int sample_rate, int channels, AudioFormat fmt, uint32_t ts_us) override;
    void set_sender_lifecycle_callback(SenderLifecycleCallback cb) override;

private:
    void restart_advertiser_locked();
    void start_poll_thread();
    void stop_poll_thread();
    void append_log_locked(const std::string& msg);
    std::string preferred_lan_ip_locked() const;
    void update_telemetry_histories_locked();
    bool apply_camera_playout_locked(uint32_t camera_id, uint32_t delay_ms, bool fixed_mode, uint64_t config_rev);

    mutable std::mutex mu_;
    mutable std::shared_mutex mc_life_mu_;
    PluginSettings settings_;
    std::string config_path_;

    LvMultiCamHandle* mc_ = nullptr;
    std::atomic<bool> mc_running_{false};
    int program_slot_ = 0;
    int preview_slot_ = -1;

    mutable std::mutex tx_main_mu_;
    mutable std::mutex tx_pvw_mu_;
    LvSenderHandle* tx_main_ = nullptr;
    LvSenderHandle* tx_pvw_ = nullptr;
    std::atomic<bool> tx_main_running_{false};
    std::atomic<bool> tx_pvw_running_{false};

    mutable std::mutex tally_mu_;
    LvTallyIntercomHandle* tally_ = nullptr;
    std::atomic<bool> poll_stop_{false};
    std::thread poll_thread_;
    IntercomAudioIo intercom_audio_;

    LanAdvertiser advertiser_;

    struct PendingCamPlayout {
        uint32_t delay_ms = 33;
        bool fixed_mode = true;
        uint64_t config_rev = 0;
    };
    std::map<uint32_t, CameraControlState> cam_controls_;
    std::map<uint32_t, VideoConfigSyncState> cam_configs_;
    std::map<uint32_t, PendingCamPlayout> pending_cam_playout_;
    std::map<uint32_t, std::pair<uint32_t, bool>> slot_playout_override_;
    std::map<uint32_t, bool> cam_manual_override_;
    std::map<uint32_t, bool> cam_high_bright_;
    std::map<uint32_t, double> slot_audio_target_ms_;
    std::map<uint32_t, float> slot_audio_volume_;
    std::map<uint32_t, ConcealmentMode> slot_conceal_;
    std::map<uint32_t, std::string> slot_relays_;
    uint16_t mc_bound_port_ = 5006;

    std::vector<DiscoveredPeer> peers_;
    std::map<std::string, StreamTelemetry> telemetry_;
    std::deque<std::string> logs_;

    AddSourceCallback add_source_cb_;
    SenderLifecycleCallback sender_life_cb_;
};

}  // namespace obs_lanvid
