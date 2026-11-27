#pragma once
// Interactive Phase 1 Mock/Preview Backend for obs-lanvid.
// Simulates realistic Multi-Cam streams, real local NIC enumeration, LAN discovery,
// Remote Camera Control, Bidirectional VideoConfigSync, Main/Preview TX, Tally & Duplex
// Intercom, ISO Recording with live timecode, VideoBus, and rolling telemetry sparklines.

#include <map>
#include <mutex>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid {

class MockLanVidBackend final : public ILanVidBackend {
public:
    MockLanVidBackend();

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

private:
    void init_demo_state_locked();
    void append_log_locked(const std::string& msg);
    void sync_slot_ports_locked();
    std::string preferred_lan_ip_locked() const;

    mutable std::mutex mu_;
    PluginSettings settings_;
    std::string config_path_;
    uint64_t tick_counter_ = 0;

    bool multicam_running_ = true;
    std::vector<MultiCamSlotState> slots_;
    int program_slot_ = 0;
    int preview_slot_ = 1;

    std::map<uint32_t, CameraControlState> cam_controls_;
    std::map<uint32_t, VideoConfigSyncState> cam_configs_;

    bool main_tx_running_ = false;
    bool preview_tx_running_ = false;

    IntercomLiveState intercom_live_;
    std::vector<TallyCameraState> tally_cams_;

    IsoVideoBusLiveState iso_state_;
    uint64_t iso_elapsed_ticks_ = 0;

    std::vector<DiscoveredPeer> peers_;
    std::map<std::string, StreamTelemetry> telemetry_;
    std::deque<std::string> logs_;

    AddSourceCallback add_source_cb_;
};

}  // namespace obs_lanvid
