#include "core/studio_shm_audio_reader.hpp"

#include "audio_bus/crosslink/cl_shm_map.hpp"
#include "audio_bus/daw_av_shm.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace obs_lanvid {

namespace {

int64_t steady_now_ns() {
    using namespace std::chrono;
    return static_cast<int64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

const char* daw_bus_pair_name(uint32_t first_ch) {
    switch (first_ch) {
    case 0u:  return "PGM Master L/R";
    case 2u:  return "Clean Feed M&E L/R";
    case 4u:  return "Stem 1 Drums L/R";
    case 6u:  return "Stem 2 Band L/R";
    case 8u:  return "Stem 3 Vocals L/R";
    case 10u: return "Stem 4 Hosts L/R";
    case 12u: return "Stem 5 Ambience L/R";
    case 14u: return "Stem 6 SFX L/R";
    case 16u: return "Stem 7 Playback L/R";
    case 18u: return "Stem 8 Spare L/R";
    default:  return "Custom Pair";
    }
}

}  // namespace

struct StudioShmAudioReader::Impl {
    std::string daw_slot;
    std::string tap_slot;
    std::string leg_slot;

    daw::av::ChronoAvShmMapping daw_map;
    crosslink::TapMapping       tap_map;
    crosslink::LegacyBusMirror  leg_map;

    // Local cursorless SPMC cursors (zero shared-memory write contention!)
    uint64_t daw_read_pos = 0u;
    uint32_t daw_seen_pid = 0u;
    bool     daw_cursor_init = false;

    crosslink::TapReaderCursor tap_cursor{};

    uint64_t leg_read_pos = 0u;
    bool     leg_cursor_init = false;

    int64_t last_daw_probe_ns = 0;
    int64_t last_tap_probe_ns = 0;
    int64_t last_leg_probe_ns = 0;
    StudioAudioReadStatus st{};

    void maybe_attach_buses(StudioAudioBusMode mode, int64_t now_ns) {
        if ((mode == StudioAudioBusMode::Auto || mode == StudioAudioBusMode::BroadcastDawAv) && !daw_map.is_open()) {
            if (last_daw_probe_ns == 0 || (now_ns - last_daw_probe_ns) >= 250'000'000LL) {
                last_daw_probe_ns = now_ns;
                (void)daw_map.open_slot(daw_slot.empty() ? nullptr : daw_slot.c_str(), false);
            }
        }
        if ((mode == StudioAudioBusMode::Auto || mode == StudioAudioBusMode::CrossLink256Tap) && !tap_map.is_open()) {
            if (last_tap_probe_ns == 0 || (now_ns - last_tap_probe_ns) >= 250'000'000LL) {
                last_tap_probe_ns = now_ns;
                (void)tap_map.open_slot(tap_slot.empty() ? nullptr : tap_slot.c_str(), false);
            }
        }
        if ((mode == StudioAudioBusMode::Auto || mode == StudioAudioBusMode::LegacyCrossLink64) && !leg_map.is_open()) {
            if (last_leg_probe_ns == 0 || (now_ns - last_leg_probe_ns) >= 250'000'000LL) {
                last_leg_probe_ns = now_ns;
                (void)leg_map.open(leg_slot.empty() ? nullptr : leg_slot.c_str(), false);
            }
        }
    }

    bool daw_is_alive(int64_t now_ns) const {
        if (!daw_map.is_open() || daw_map.block() == nullptr) return false;
        const auto* b = daw_map.block();
        const int64_t hb = b->producer_heartbeat_ns.load(std::memory_order_acquire);
        // Allow either monotonic ns within 1.5 s or freshly advancing write_pos
        if (hb == 0) return false;
        if (now_ns >= hb && (now_ns - hb) < 1'500'000'000LL) return true;
        return false;
    }

    bool tap_is_alive(int64_t now_ns) const {
        if (!tap_map.is_open() || tap_map.block() == nullptr) return false;
        return crosslink::tap_host_alive(*tap_map.block(), now_ns);
    }

    bool leg_is_alive() const {
        if (!leg_map.is_open() || leg_map.layout() == nullptr) return false;
        const uint64_t now_ms = crosslink::legacy_bus_now_ms();
        const uint64_t hhb = leg_map.layout()->hdr.host_heartbeat_ms.load(std::memory_order_acquire);
        return hhb != 0u && (now_ms <= hhb || (now_ms - hhb) < 1500u);
    }

    uint32_t read_daw_av(uint32_t first_ch, uint32_t num_ch, float* const* out_planes, uint32_t max_frames, int64_t now_ns) {
        if (!daw_is_alive(now_ns)) {
            daw_cursor_init = false;
            return 0u;
        }
        const auto* b = daw_map.block();
        const uint32_t pid = b->producer_pid.load(std::memory_order_acquire);
        const uint64_t w   = b->write_pos.load(std::memory_order_acquire);
        if (!daw_cursor_init || pid != daw_seen_pid || w < daw_read_pos) {
            daw_seen_pid = pid;
            daw_read_pos = (w > max_frames) ? (w - max_frames) : 0u;
            daw_cursor_init = true;
        }
        if (w - daw_read_pos > (daw::av::kChronoAvRingFrames - 512u)) {
            daw_read_pos = w - max_frames;
            ++st.overrun_resets;
        }
        const uint64_t avail = w - daw_read_pos;
        if (avail == 0u) return 0u;
        const uint32_t got = avail > max_frames ? max_frames : static_cast<uint32_t>(avail);
        const uint32_t mask = daw::av::kChronoAvRingFrames - 1u;

        for (uint32_t c = 0u; c < num_ch; ++c) {
            float* dst = out_planes[c];
            if (!dst) continue;
            const uint32_t src_c = first_ch + c;
            if (src_c >= daw::av::kChronoAvChannels) {
                std::memset(dst, 0, static_cast<size_t>(got) * sizeof(float));
            } else {
                for (uint32_t i = 0u; i < got; ++i) {
                    dst[i] = b->pcm[(daw_read_pos + i) & mask][src_c];
                }
            }
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t w_after = b->write_pos.load(std::memory_order_acquire);
        if (w_after - daw_read_pos > daw::av::kChronoAvRingFrames) {
            daw_read_pos = w_after;
            ++st.overrun_resets;
            return 0u;
        }
        daw_read_pos += got;

        st.active_bus = StudioResolvedBus::BroadcastDawAv;
        st.sample_rate = b->sample_rate.load(std::memory_order_relaxed);
        if (st.sample_rate == 0u) st.sample_rate = 48000u;
        st.bus_total_channels = daw::av::kChronoAvChannels;
        std::snprintf(st.channel_label, sizeof(st.channel_label), "%s (Ch %u-%u)",
                      daw_bus_pair_name(first_ch), first_ch + 1u, first_ch + num_ch);

        daw::av::ChronoAvTelemetry tel{};
        if (daw::av::chrono_av_read_telem(b, tel)) {
            st.anchor_pts_ns      = tel.audio_pts_ns;
            st.daw_on_air         = (tel.on_air != 0u);
            st.daw_auto_lip_sync  = (tel.auto_lip_sync != 0u);
            const bool is_clean   = (first_ch == 2u);
            st.daw_lufs_m         = is_clean ? tel.clean_lufs_m : tel.pgm_lufs_m;
            st.daw_lufs_i         = is_clean ? tel.clean_lufs_i : tel.pgm_lufs_i;
            st.daw_true_peak_dbtp = is_clean ? tel.clean_true_peak_dbtp : tel.pgm_true_peak_dbtp;
        }
        return got;
    }

    uint32_t read_cl_tap(uint32_t first_ch, uint32_t num_ch, float* const* out_planes, uint32_t max_frames, int64_t now_ns) {
        if (!tap_map.is_open() || tap_map.block() == nullptr) return 0u;
        const auto& b = *tap_map.block();
        const uint64_t prev_ovr = tap_cursor.overrun_resets;
        const uint32_t got = crosslink::tap_read_planar_f32(b, tap_cursor, first_ch, num_ch, out_planes, max_frames, now_ns);
        st.overrun_resets += (tap_cursor.overrun_resets - prev_ovr);
        if (got == 0u) return 0u;

        st.active_bus = StudioResolvedBus::CrossLink256Tap;
        st.sample_rate = b.sample_rate.load(std::memory_order_relaxed);
        if (st.sample_rate == 0u) st.sample_rate = 48000u;
        st.bus_total_channels = b.active_channels.load(std::memory_order_relaxed);
        st.anchor_pts_ns = b.chrono_anchor_pts_ns.load(std::memory_order_relaxed);
        const char* nm0 = (first_ch < CL_TAP_MAX_CH && b.ch_names[first_ch][0] != '\0') ? b.ch_names[first_ch] : "ULAC";
        std::snprintf(st.channel_label, sizeof(st.channel_label), "%s (Ch %u-%u / %u)",
                      nm0, first_ch + 1u, first_ch + num_ch, st.bus_total_channels);
        return got;
    }

    uint32_t read_legacy_64(uint32_t first_ch, uint32_t num_ch, float* const* out_planes, uint32_t max_frames) {
        if (!leg_map.is_open() || leg_map.layout() == nullptr) return 0u;
        const uint32_t got = leg_map.read_rx_non_destructive(leg_read_pos, leg_cursor_init, first_ch, num_ch, out_planes, max_frames);
        if (got == 0u) return 0u;

        const auto& hdr = leg_map.layout()->hdr;
        st.active_bus = StudioResolvedBus::LegacyCrossLink64;
        st.sample_rate = hdr.sample_rate.load(std::memory_order_relaxed);
        if (st.sample_rate == 0u) st.sample_rate = 48000u;
        st.bus_total_channels = hdr.active_channels.load(std::memory_order_relaxed);
        if (st.bus_total_channels == 0u) st.bus_total_channels = crosslink::kLegacyBusChannels;
        st.anchor_pts_ns = 0;
        std::snprintf(st.channel_label, sizeof(st.channel_label), "Legacy 64-ch (Ch %u-%u)",
                      first_ch + 1u, first_ch + num_ch);
        return got;
    }
};

StudioShmAudioReader::StudioShmAudioReader() : impl_(std::make_unique<Impl>()) {}
StudioShmAudioReader::~StudioShmAudioReader() { close(); }

void StudioShmAudioReader::set_slot_overrides(const char* daw_av_slot,
                                              const char* cl_tap_slot,
                                              const char* legacy_slot) {
    close();
    impl_->daw_slot = daw_av_slot ? daw_av_slot : "";
    impl_->tap_slot = cl_tap_slot ? cl_tap_slot : "";
    impl_->leg_slot = legacy_slot ? legacy_slot : "";
}

uint32_t StudioShmAudioReader::read_planar_f32(StudioAudioBusMode mode,
                                               uint32_t first_channel,
                                               uint32_t num_channels,
                                               float* const* out_planes,
                                               uint32_t max_frames,
                                               int64_t now_ns) {
    if (!out_planes || num_channels == 0u || max_frames == 0u) return 0u;
    const int64_t ts = (now_ns > 0) ? now_ns : steady_now_ns();
    impl_->maybe_attach_buses(mode, ts);

    uint32_t got = 0u;
    switch (mode) {
    case StudioAudioBusMode::BroadcastDawAv:
        got = impl_->read_daw_av(first_channel, num_channels, out_planes, max_frames, ts);
        if (got == 0u && !impl_->daw_is_alive(ts)) impl_->st.active_bus = StudioResolvedBus::None;
        break;
    case StudioAudioBusMode::CrossLink256Tap:
        got = impl_->read_cl_tap(first_channel, num_channels, out_planes, max_frames, ts);
        if (got == 0u && !impl_->tap_is_alive(ts)) impl_->st.active_bus = StudioResolvedBus::None;
        break;
    case StudioAudioBusMode::LegacyCrossLink64:
        got = impl_->read_legacy_64(first_channel, num_channels, out_planes, max_frames);
        if (got == 0u && !impl_->leg_is_alive()) impl_->st.active_bus = StudioResolvedBus::None;
        break;
    case StudioAudioBusMode::Auto:
    default:
        // Priority 1: BroadcastDAW v4.3 Mastering Bus (post-Finalizer, post-True-Peak Limiter, Lip-Sync aligned)
        if (impl_->daw_is_alive(ts)) {
            const uint32_t ch0 = (first_channel < daw::av::kChronoAvChannels) ? first_channel : 0u;
            got = impl_->read_daw_av(ch0, num_channels, out_planes, max_frames, ts);
            if (got > 0u || impl_->daw_is_alive(ts)) break;
        }
        // Priority 2: CrossLink v1.1.0 ULAC-256 SPMC Broadcast Tap (256 ch)
        if (impl_->tap_is_alive(ts)) {
            got = impl_->read_cl_tap(first_channel, num_channels, out_planes, max_frames, ts);
            if (got > 0u || impl_->tap_is_alive(ts)) break;
        }
        // Priority 3: Legacy CrossLinkAudioBus_v1 (64 ch; only wakes dormant mirror when neither DAW nor 256-Tap is live!)
        if (impl_->leg_is_alive()) {
            const uint32_t ch0 = (first_channel < crosslink::kLegacyBusChannels) ? first_channel : 0u;
            got = impl_->read_legacy_64(ch0, num_channels, out_planes, max_frames);
            if (got > 0u) break;
        }
        impl_->st.active_bus = StudioResolvedBus::None;
        break;
    }

    if (got > 0u) {
        impl_->st.total_frames_read += got;
        float pk0 = 0.0f, pk1 = 0.0f;
        if (out_planes[0]) {
            for (uint32_t i = 0u; i < got; ++i) pk0 = std::max(pk0, std::fabs(out_planes[0][i]));
        }
        if (num_channels > 1u && out_planes[1]) {
            for (uint32_t i = 0u; i < got; ++i) pk1 = std::max(pk1, std::fabs(out_planes[1][i]));
        } else {
            pk1 = pk0;
        }
        impl_->st.peak_dbfs_l = (pk0 > 1e-6f) ? (20.0f * std::log10(pk0)) : -120.0f;
        impl_->st.peak_dbfs_r = (pk1 > 1e-6f) ? (20.0f * std::log10(pk1)) : -120.0f;
    }
    return got;
}

void StudioShmAudioReader::publish_video_latency_feedback(int64_t video_latency_ns,
                                                          int64_t video_pts_ns,
                                                          uint32_t stream_id,
                                                          int64_t now_ns) {
    if (!impl_->daw_map.is_open() || impl_->daw_map.is_read_only() || impl_->daw_map.block() == nullptr) return;
    auto* b = impl_->daw_map.block();
    b->video_pipeline_latency_ns.store(video_latency_ns, std::memory_order_relaxed);
    b->video_pts_ns.store(video_pts_ns, std::memory_order_relaxed);
    b->video_stream_id.store(stream_id, std::memory_order_relaxed);
    b->video_heartbeat_ns.store(now_ns > 0 ? now_ns : steady_now_ns(), std::memory_order_release);
}

StudioAudioReadStatus StudioShmAudioReader::status() const {
    return impl_->st;
}

std::string StudioShmAudioReader::format_status_line(StudioAudioBusMode configured_mode,
                                                     uint32_t first_channel,
                                                     uint32_t num_channels) const {
    const auto s = impl_->st;
    char buf[320];
    switch (s.active_bus) {
    case StudioResolvedBus::BroadcastDawAv:
        std::snprintf(buf, sizeof(buf),
                      "● BroadcastDAW v4.3 ChronoAV · %s · %u Hz · M %.1f LUFS / %.1f dBTP%s%s",
                      s.channel_label, s.sample_rate,
                      double(s.daw_lufs_m), double(s.daw_true_peak_dbtp),
                      s.daw_on_air ? " · ON AIR" : "",
                      s.daw_auto_lip_sync ? " · Auto Lip-Sync" : "");
        return buf;
    case StudioResolvedBus::CrossLink256Tap:
        std::snprintf(buf, sizeof(buf),
                      "● CrossLink ULAC-256 Tap · %s · %u Hz · Peak %.1f / %.1f dBFS · %llu frames",
                      s.channel_label, s.sample_rate,
                      double(s.peak_dbfs_l), double(s.peak_dbfs_r),
                      static_cast<unsigned long long>(s.total_frames_read));
        return buf;
    case StudioResolvedBus::LegacyCrossLink64:
        std::snprintf(buf, sizeof(buf),
                      "● Legacy CrossLinkAudioBus_v1 · %s · %u Hz · Peak %.1f / %.1f dBFS",
                      s.channel_label, s.sample_rate,
                      double(s.peak_dbfs_l), double(s.peak_dbfs_r));
        return buf;
    case StudioResolvedBus::None:
    default: {
        const char* want = "Auto (BroadcastDAW -> CrossLink 256 -> Legacy 64)";
        if (configured_mode == StudioAudioBusMode::CrossLink256Tap) want = "CrossLink_Broadcast_Tap (256 ch)";
        else if (configured_mode == StudioAudioBusMode::BroadcastDawAv) want = "BroadcastDAW_ChronoAV_v1 (20 ch)";
        else if (configured_mode == StudioAudioBusMode::LegacyCrossLink64) want = "CrossLinkAudioBus_v1 (64 ch)";
        std::snprintf(buf, sizeof(buf), "○ Standby — waiting for %s (Ch %u–%u)",
                      want, first_channel + 1u, first_channel + num_channels);
        return buf;
    }
    }
}

void StudioShmAudioReader::close() {
    impl_->daw_map.close();
    impl_->tap_map.close();
    impl_->leg_map.close();
    impl_->daw_cursor_init = false;
    impl_->tap_cursor.reset();
    impl_->leg_cursor_init = false;
    impl_->last_daw_probe_ns = 0;
    impl_->last_tap_probe_ns = 0;
    impl_->last_leg_probe_ns = 0;
    impl_->st = StudioAudioReadStatus{};
}

}  // namespace obs_lanvid
