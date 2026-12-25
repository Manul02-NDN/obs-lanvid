#pragma once

// Unified Lock-Free Studio Shared-Memory Audio Reader for obs-lanvid:
//   - Mode 0 (Auto): BroadcastDAW_ChronoAV_v1 -> CrossLink_Broadcast_Tap (256 ch) -> CrossLinkAudioBus_v1 (Legacy 64 ch)
//   - Mode 1 (CrossLink256Tap): SPMC cursorless 256-ch Int32LSB -> planar float32 (0 sample stealing across N readers!)
//   - Mode 2 (BroadcastDawAv):  SPMC cursorless 20-ch float32 (PGM / Clean / 8 Stems) + reverse video_pipeline_latency_ns
//   - Mode 3 (LegacyCrossLink64): Non-destructive 64-ch float32 reader (wakes CrossLink v1.1.0-ulac dormant AVX2 mirror)

#include <cstdint>
#include <memory>
#include <string>

namespace obs_lanvid {

enum class StudioAudioBusMode : int {
    Auto              = 0,  // BroadcastDAW_ChronoAV_v1 -> CrossLink_Broadcast_Tap -> CrossLinkAudioBus_v1
    CrossLink256Tap   = 1,  // Local\CrossLink_Broadcast_Tap (256-ch ULAC-256 Int32LSB)
    BroadcastDawAv    = 2,  // Local\BroadcastDAW_ChronoAV_v1 (20-ch float32 Mastering + Lip-Sync)
    LegacyCrossLink64 = 3,  // Local\CrossLinkAudioBus_v1 (64-ch float32 backward-compatible)
};

enum class StudioResolvedBus : uint8_t {
    None              = 0,
    BroadcastDawAv    = 1,
    CrossLink256Tap   = 2,
    LegacyCrossLink64 = 3,
};

struct StudioAudioReadStatus {
    StudioResolvedBus active_bus = StudioResolvedBus::None;
    uint32_t          sample_rate = 48000u;
    uint32_t          bus_total_channels = 0u;
    int64_t           anchor_pts_ns = 0;
    bool              daw_on_air = false;
    bool              daw_auto_lip_sync = false;
    float             daw_lufs_m = -120.0f;
    float             daw_lufs_i = -120.0f;
    float             daw_true_peak_dbtp = -120.0f;
    float             peak_dbfs_l = -120.0f;
    float             peak_dbfs_r = -120.0f;
    uint64_t          total_frames_read = 0u;
    uint64_t          overrun_resets = 0u;
    char              channel_label[48]{};
};

class StudioShmAudioReader {
public:
    StudioShmAudioReader();
    ~StudioShmAudioReader();

    StudioShmAudioReader(const StudioShmAudioReader&) = delete;
    StudioShmAudioReader& operator=(const StudioShmAudioReader&) = delete;

    // Optional slot name overrides for isolated multi-bus ctest verification (empty = production slot names)
    void set_slot_overrides(const char* daw_av_slot, const char* cl_tap_slot, const char* legacy_slot);

    // Non-destructive SPMC read into planar float32 buffers (`out_planes[0 .. num_channels - 1]`, each >= max_frames).
    // `first_channel` is 0-indexed (`0` = Ch 1, `250` = Ch 251).
    // Returns number of frames read (`0` if bus is offline or no new frames yet).
    uint32_t read_planar_f32(StudioAudioBusMode mode,
                             uint32_t first_channel,
                             uint32_t num_channels,
                             float* const* out_planes,
                             uint32_t max_frames,
                             int64_t now_ns);

    // Publishes reverse video pipeline latency & PTS to BroadcastDAW_ChronoAV_v1 for millisecond-exact Auto Lip-Sync
    void publish_video_latency_feedback(int64_t video_latency_ns,
                                        int64_t video_pts_ns,
                                        uint32_t stream_id,
                                        int64_t now_ns);

    StudioAudioReadStatus status() const;
    std::string format_status_line(StudioAudioBusMode configured_mode,
                                   uint32_t first_channel,
                                   uint32_t num_channels) const;

    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace obs_lanvid
