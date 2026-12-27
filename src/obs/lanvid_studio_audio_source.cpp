#include "obs/lanvid_studio_audio_source.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/lv_chronosync_shm.h"
#include "common/lv_diag_flight_recorder.h"
#include "core/studio_shm_audio_reader.hpp"

namespace obs_lanvid::obs_integration {

namespace {

constexpr const char* kPropBusMode        = "studio_bus_mode";       // 0=Auto, 1=CrossLink256, 2=BroadcastDAW, 3=Legacy64
constexpr const char* kPropDawPreset      = "daw_bus_preset";        // 0=PGM(1-2), 2=Clean(3-4), 4..18=Stems, -1=Custom
constexpr const char* kPropStartCh        = "start_channel";         // 1..255 (1-indexed for engineers)
constexpr const char* kPropSpeakers       = "speaker_channels";      // 2, 4, 6, 8
constexpr const char* kPropSyncOffsetMs   = "sync_offset_ms";        // -200 .. +500 ms
constexpr const char* kPropPublishLipSync = "publish_video_latency"; // bool -> reverse feedback to BroadcastDAW v4.3
constexpr const char* kPropVideoLatMs     = "video_latency_ms";      // 0 .. 250 ms
constexpr const char* kPropStatus         = "studio_bus_status";
constexpr const char* kPropRefresh        = "refresh_studio_bus";

speaker_layout speakers_for_count(uint32_t ch) {
    switch (ch) {
    case 4u: return SPEAKERS_4POINT0;
    case 6u: return SPEAKERS_5POINT1;
    case 8u: return SPEAKERS_7POINT1;
    default: return SPEAKERS_STEREO;
    }
}

struct StudioAudioSourceData {
    obs_source_t* source = nullptr;
    mutable std::mutex cfg_mu;

    StudioAudioBusMode bus_mode = StudioAudioBusMode::Auto;
    int      daw_preset = 0;         // 0 = PGM Master L/R (Ch 1-2)
    uint32_t start_channel_1based = 1u;
    uint32_t num_channels = 2u;      // 2, 4, 6, 8
    int      sync_offset_ms = 0;
    bool     publish_lip_sync = true;
    int      video_latency_ms = 59;  // Typical ULLC Photon-to-OBS latency

    StudioShmAudioReader reader;
    std::atomic<bool> stop{false};
    std::thread worker;

    uint32_t effective_first_ch_0based() const {
        if ((bus_mode == StudioAudioBusMode::BroadcastDawAv || bus_mode == StudioAudioBusMode::Auto) && daw_preset >= 0) {
            // Note: in Auto mode, if CrossLink 256 Tap is active and user picked custom start_channel > 1, respect start_channel when daw_preset == -1
            if (bus_mode == StudioAudioBusMode::BroadcastDawAv) {
                return static_cast<uint32_t>(daw_preset);
            }
            if (daw_preset > 0) {
                return static_cast<uint32_t>(daw_preset);
            }
        }
        return start_channel_1based > 0u ? (start_channel_1based - 1u) : 0u;
    }
};

const char* studio_audio_get_name(void* /*unused*/) {
    return obs_module_text("LanVid.StudioAudio.Name");
}

void studio_audio_get_defaults(obs_data_t* s) {
    obs_data_set_default_int(s, kPropBusMode, 0);      // Auto (BroadcastDAW -> CrossLink 256 -> Legacy 64)
    obs_data_set_default_int(s, kPropDawPreset, 0);    // PGM Master L/R (Ch 1-2)
    obs_data_set_default_int(s, kPropStartCh, 1);      // Ch 1
    obs_data_set_default_int(s, kPropSpeakers, 2);     // Stereo 2.0
    obs_data_set_default_int(s, kPropSyncOffsetMs, 0);
    obs_data_set_default_bool(s, kPropPublishLipSync, true);
    obs_data_set_default_int(s, kPropVideoLatMs, 59);
}

void update_studio_audio_visibility(obs_properties_t* props, obs_data_t* s) {
    if (!props || !s) return;
    const int mode = static_cast<int>(obs_data_get_int(s, kPropBusMode));
    const int preset = static_cast<int>(obs_data_get_int(s, kPropDawPreset));
    const bool pub_lat = obs_data_get_bool(s, kPropPublishLipSync);

    const bool show_daw_preset = (mode == 0 || mode == 2);
    const bool show_start_ch   = (mode == 1 || mode == 3 || preset < 0 || (mode == 0 && preset == 0));
    const bool show_lip_sync   = (mode == 0 || mode == 2);

    if (auto* p = obs_properties_get(props, kPropDawPreset))      obs_property_set_visible(p, show_daw_preset);
    if (auto* p = obs_properties_get(props, kPropStartCh))        obs_property_set_visible(p, show_start_ch);
    if (auto* p = obs_properties_get(props, kPropPublishLipSync)) obs_property_set_visible(p, show_lip_sync);
    if (auto* p = obs_properties_get(props, kPropVideoLatMs))     obs_property_set_visible(p, show_lip_sync && pub_lat);
}

void refresh_status_field(StudioAudioSourceData* d, obs_data_t* s) {
    if (!d || !s) return;
    StudioAudioBusMode mode;
    uint32_t first_ch = 0u, num_ch = 2u;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        mode = d->bus_mode;
        first_ch = d->effective_first_ch_0based();
        num_ch = d->num_channels;
    }
    obs_data_set_string(s, kPropStatus, d->reader.format_status_line(mode, first_ch, num_ch).c_str());
}

bool on_studio_prop_modified(void* data, obs_properties_t* props, obs_property_t* /*p*/, obs_data_t* s) {
    update_studio_audio_visibility(props, s);
    refresh_status_field(static_cast<StudioAudioSourceData*>(data), s);
    return true;
}

bool on_refresh_studio_status(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<StudioAudioSourceData*>(data);
    if (d && d->source) {
        obs_data_t* s = obs_source_get_settings(d->source);
        if (s) {
            refresh_status_field(d, s);
            obs_data_release(s);
        }
    }
    return true;
}

void studio_audio_update(void* data, obs_data_t* s) {
    auto* d = static_cast<StudioAudioSourceData*>(data);
    if (!d || !s) return;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        const int m = static_cast<int>(std::clamp<long long>(obs_data_get_int(s, kPropBusMode), 0, 3));
        d->bus_mode = static_cast<StudioAudioBusMode>(m);
        d->daw_preset = static_cast<int>(obs_data_get_int(s, kPropDawPreset));
        const uint32_t max_start = (d->bus_mode == StudioAudioBusMode::LegacyCrossLink64) ? 63u
                                 : (d->bus_mode == StudioAudioBusMode::BroadcastDawAv ? 19u : 255u);
        d->start_channel_1based = static_cast<uint32_t>(std::clamp<long long>(obs_data_get_int(s, kPropStartCh), 1, max_start));
        const int spk = static_cast<int>(obs_data_get_int(s, kPropSpeakers));
        d->num_channels = (spk == 4 || spk == 6 || spk == 8) ? static_cast<uint32_t>(spk) : 2u;
        d->sync_offset_ms = static_cast<int>(std::clamp<long long>(obs_data_get_int(s, kPropSyncOffsetMs), -200, 500));
        d->publish_lip_sync = obs_data_get_bool(s, kPropPublishLipSync);
        d->video_latency_ms = static_cast<int>(std::clamp<long long>(obs_data_get_int(s, kPropVideoLatMs), 0, 250));
    }
    refresh_status_field(d, s);
}

void* studio_audio_create(obs_data_t* s, obs_source_t* source) {
    auto* d = new StudioAudioSourceData();
    d->source = source;
    studio_audio_update(d, s);

    d->worker = std::thread([d]() {
        constexpr uint32_t kMaxChunk = 480u;  // 10 ms @ 48 kHz
        constexpr uint32_t kMaxPlanes = 8u;
        std::vector<float> plane_storage(static_cast<size_t>(kMaxPlanes) * kMaxChunk, 0.0f);
        std::array<float*, kMaxPlanes> planes{};
        for (uint32_t c = 0u; c < kMaxPlanes; ++c) {
            planes[c] = plane_storage.data() + static_cast<size_t>(c) * kMaxChunk;
        }

        uint64_t audio_ts_ns = 0u;
        uint64_t last_fb_ns = 0u;
        uint64_t last_reported_horizon_ns = 0u;
        LvChronoSyncHandle csync_shm{};
        (void)lv_chronosync_open(&csync_shm, 0);

        while (!d->stop.load(std::memory_order_acquire)) {
            StudioAudioBusMode mode;
            uint32_t first_ch = 0u, num_ch = 2u;
            int sync_ms = 0, vid_lat_ms = 59;
            bool pub_lip = true;
            {
                std::lock_guard<std::mutex> lk(d->cfg_mu);
                mode       = d->bus_mode;
                first_ch   = d->effective_first_ch_0based();
                num_ch     = std::min<uint32_t>(d->num_channels, kMaxPlanes);
                sync_ms    = d->sync_offset_ms;
                pub_lip    = d->publish_lip_sync;
                vid_lat_ms = d->video_latency_ms;
            }

            const uint64_t obs_ns = os_gettime_ns();
            const int64_t steady_ns = static_cast<int64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());

            if (!csync_shm.view) {
                (void)lv_chronosync_open(&csync_shm, 0);
            }
            uint64_t measured_horizon_ns = 0u;
            if (csync_shm.view) {
                LvChronoSyncShm snap{};
                if (lv_chronosync_read_snapshot(csync_shm.view, &snap)) {
                    measured_horizon_ns = lv_chronosync_effective_horizon_ns(
                        &snap, static_cast<uint64_t>(std::max<int64_t>(0, steady_ns)));
                }
            }

            if (pub_lip && (mode == StudioAudioBusMode::Auto || mode == StudioAudioBusMode::BroadcastDawAv) &&
                (obs_ns - last_fb_ns) >= 50'000'000ULL) {
                const int64_t feedback_lat_ns = (measured_horizon_ns > 0u)
                                                    ? static_cast<int64_t>(measured_horizon_ns)
                                                    : static_cast<int64_t>(vid_lat_ms) * 1'000'000LL;
                d->reader.publish_video_latency_feedback(
                    feedback_lat_ns,
                    static_cast<int64_t>(obs_ns),
                    1u,
                    steady_ns);
                if (measured_horizon_ns != last_reported_horizon_ns) {
                    last_reported_horizon_ns = measured_horizon_ns;
                    lv_diag_record(0u, LV_DIAG_DOM_CHRONOSYNC, LV_DIAG_EVT_SYNC_HORIZON,
                                   feedback_lat_ns, static_cast<int64_t>(sync_ms));
                    lv_diag_counter_add(LV_DIAG_CTR_SYNC_HORIZON_UPDATES, 1ULL);
                }
                last_fb_ns = obs_ns;
            }

            bool got_any = false;
            for (int burst = 0; burst < 4; ++burst) {
                const uint32_t got = d->reader.read_planar_f32(mode, first_ch, num_ch, planes.data(), kMaxChunk, steady_ns);
                if (got == 0u) break;
                got_any = true;

                const auto st = d->reader.status();
                const uint32_t sr = st.sample_rate > 0u ? st.sample_rate : 48000u;
                const uint64_t cur_obs_ns = os_gettime_ns();
                // Align OBS audio timestamp to BroadcastDAW ChronoAvTelemetry::audio_pts_ns when available.
                uint64_t target_obs_ns = cur_obs_ns;
                if (st.anchor_pts_ns > 0 && steady_ns > 0) {
                    const int64_t age_ns = steady_ns - st.anchor_pts_ns;
                    if (age_ns >= -50'000'000LL && age_ns <= 250'000'000LL) {
                        const int64_t aligned = static_cast<int64_t>(cur_obs_ns) - age_ns;
                        if (aligned > 0) target_obs_ns = static_cast<uint64_t>(aligned);
                    }
                }
                const int64_t drift = (audio_ts_ns == 0u) ? 0LL : (static_cast<int64_t>(target_obs_ns) - static_cast<int64_t>(audio_ts_ns));
                if (audio_ts_ns == 0u || drift > 80'000'000LL || drift < -80'000'000LL) {
                    audio_ts_ns = target_obs_ns;
                }

                const int64_t off_ns = static_cast<int64_t>(sync_ms) * 1'000'000LL;
                const uint64_t out_ts = (static_cast<int64_t>(audio_ts_ns) + off_ns > 0)
                                            ? static_cast<uint64_t>(static_cast<int64_t>(audio_ts_ns) + off_ns)
                                            : audio_ts_ns;

                obs_source_audio a{};
                for (uint32_t c = 0u; c < num_ch; ++c) {
                    a.data[c] = reinterpret_cast<const uint8_t*>(planes[c]);
                }
                a.frames          = got;
                a.samples_per_sec = sr;
                a.speakers        = speakers_for_count(num_ch);
                a.format          = AUDIO_FORMAT_FLOAT_PLANAR;
                a.timestamp       = out_ts;
                obs_source_output_audio(d->source, &a);

                audio_ts_ns += (static_cast<uint64_t>(got) * 1'000'000'000ULL) / static_cast<uint64_t>(sr);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(got_any ? 3 : 10));
        }
        lv_chronosync_close(&csync_shm);
    });
    return d;
}

void studio_audio_destroy(void* data) {
    auto* d = static_cast<StudioAudioSourceData*>(data);
    if (!d) return;
    d->stop.store(true, std::memory_order_release);
    if (d->worker.joinable()) d->worker.join();
    d->reader.close();
    delete d;
}

obs_properties_t* studio_audio_get_properties(void* data) {
    auto* d = static_cast<StudioAudioSourceData*>(data);
    obs_properties_t* props = obs_properties_create();

    obs_property_t* mode = obs_properties_add_list(
        props, kPropBusMode, obs_module_text("LanVid.StudioAudio.BusMode"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(mode, obs_module_text("LanVid.StudioAudio.Mode.Auto"), 0);
    obs_property_list_add_int(mode, obs_module_text("LanVid.StudioAudio.Mode.CrossLink256"), 1);
    obs_property_list_add_int(mode, obs_module_text("LanVid.StudioAudio.Mode.BroadcastDaw"), 2);
    obs_property_list_add_int(mode, obs_module_text("LanVid.StudioAudio.Mode.Legacy64"), 3);
    obs_property_set_modified_callback2(mode, on_studio_prop_modified, d);

    obs_property_t* preset = obs_properties_add_list(
        props, kPropDawPreset, obs_module_text("LanVid.StudioAudio.DawPreset"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(preset, obs_module_text("LanVid.StudioAudio.Daw.Pgm"), 0);
    obs_property_list_add_int(preset, obs_module_text("LanVid.StudioAudio.Daw.Clean"), 2);
    obs_property_list_add_int(preset, "Stem 1 — Drums (Ch 5–6)", 4);
    obs_property_list_add_int(preset, "Stem 2 — Band (Ch 7–8)", 6);
    obs_property_list_add_int(preset, "Stem 3 — Vocals (Ch 9–10)", 8);
    obs_property_list_add_int(preset, "Stem 4 — Hosts (Ch 11–12)", 10);
    obs_property_list_add_int(preset, "Stem 5 — Ambience (Ch 13–14)", 12);
    obs_property_list_add_int(preset, "Stem 6 — SFX (Ch 15–16)", 14);
    obs_property_list_add_int(preset, "Stem 7 — Playback (Ch 17–18)", 16);
    obs_property_list_add_int(preset, "Stem 8 — Spare (Ch 19–20)", 18);
    obs_property_list_add_int(preset, obs_module_text("LanVid.StudioAudio.Daw.Custom"), -1);
    obs_property_set_modified_callback2(preset, on_studio_prop_modified, d);

    obs_properties_add_int(props, kPropStartCh, obs_module_text("LanVid.StudioAudio.StartChannel"), 1, 255, 1);

    obs_property_t* spk = obs_properties_add_list(
        props, kPropSpeakers, obs_module_text("LanVid.StudioAudio.SpeakerLayout"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(spk, "Stereo 2.0 (2 ch)", 2);
    obs_property_list_add_int(spk, "Quad 4.0 (4 ch)", 4);
    obs_property_list_add_int(spk, "Surround 5.1 (6 ch)", 6);
    obs_property_list_add_int(spk, "Surround 7.1 (8 ch)", 8);

    obs_properties_add_int_slider(props, kPropSyncOffsetMs, obs_module_text("LanVid.StudioAudio.SyncOffsetMs"),
                                  -200, 500, 1);

    obs_property_t* pub = obs_properties_add_bool(
        props, kPropPublishLipSync, obs_module_text("LanVid.StudioAudio.PublishLipSync"));
    obs_property_set_modified_callback2(pub, on_studio_prop_modified, d);

    obs_properties_add_int_slider(props, kPropVideoLatMs, obs_module_text("LanVid.StudioAudio.VideoLatencyMs"),
                                  0, 250, 1);

    obs_property_t* st = obs_properties_add_text(
        props, kPropStatus, obs_module_text("LanVid.Source.LiveDiagnostics"), OBS_TEXT_DEFAULT);
    obs_property_set_enabled(st, false);

    obs_properties_add_button2(props, kPropRefresh, obs_module_text("LanVid.UllcSource.RefreshStatus"),
                               on_refresh_studio_status, d);
    return props;
}

}  // namespace

void register_lanvid_studio_audio_source() {
    obs_source_info info{};
    info.id             = "lanvid_studio_audio_source";
    info.type           = OBS_SOURCE_TYPE_INPUT;
    info.output_flags   = OBS_SOURCE_AUDIO;
    info.get_name       = studio_audio_get_name;
    info.create         = studio_audio_create;
    info.destroy        = studio_audio_destroy;
    info.get_defaults   = studio_audio_get_defaults;
    info.get_properties = studio_audio_get_properties;
    info.update         = studio_audio_update;
    obs_register_source(&info);
}

}  // namespace obs_lanvid::obs_integration
