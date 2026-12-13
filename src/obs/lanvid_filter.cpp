#include "obs/lanvid_filter.hpp"

#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>

#ifdef OBS_LANVID_HAS_SDK
#include <lanvid/lanvid_sdk.h>
#endif

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::obs_integration {

namespace {

constexpr const char* kFltEnable     = "flt_enable";
constexpr const char* kFltDestIp     = "flt_dest_ip";
constexpr const char* kFltDestPort   = "flt_dest_port";
constexpr const char* kFltCodec      = "flt_codec";
constexpr const char* kFltQuality    = "flt_quality";
constexpr const char* kFltChroma     = "flt_chroma";
constexpr const char* kFltSliceH     = "flt_slice_height";
constexpr const char* kFltBitrate    = "flt_bitrate_kbps";
constexpr const char* kFltKeyInt     = "flt_keyframe_interval";
constexpr const char* kFltAimd       = "flt_aimd";
constexpr const char* kFltQMin       = "flt_q_min";
constexpr const char* kFltQMax       = "flt_q_max";
constexpr const char* kFltFec        = "flt_fec_group";
constexpr const char* kFltMtu        = "flt_mtu";
constexpr const char* kFltCrc        = "flt_enable_crc";
constexpr const char* kFltPace       = "flt_pace_mbps";
constexpr const char* kFltThreads    = "flt_threads";
constexpr const char* kFltAudio      = "flt_audio_enable";
constexpr const char* kFltForceIdr   = "flt_force_idr";

struct LanVidFilterData {
    obs_source_t* source = nullptr;
    std::mutex tx_mu;
    std::atomic<bool> enabled{false};
    bool audio_enabled = true;

    // Offscreen GPU readback surfaces for zero-stall per-source/scene capture
    gs_texrender_t* texrender = nullptr;
    gs_stagesurf_t* stagesurf = nullptr;
    uint32_t tex_w = 0;
    uint32_t tex_h = 0;

#ifdef OBS_LANVID_HAS_SDK
    LvSenderHandle* sender = nullptr;
    bool sender_running = false;
    LV_SenderConfig active_cfg{};
#endif
};

uint32_t now_us32() {
    return uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count() & 0xFFFFFFFFu);
}

bool on_codec_changed(obs_properties_t* props, obs_property_t* /*p*/, obs_data_t* settings) {
    const int codec = int(obs_data_get_int(settings, kFltCodec));
    const bool is_dct = (codec == 0);
    obs_property_set_visible(obs_properties_get(props, kFltQuality), is_dct);
    obs_property_set_visible(obs_properties_get(props, kFltChroma), is_dct);
    obs_property_set_visible(obs_properties_get(props, kFltSliceH), is_dct);
    obs_property_set_visible(obs_properties_get(props, kFltBitrate), !is_dct);
    obs_property_set_visible(obs_properties_get(props, kFltKeyInt), !is_dct);
    return true;
}

bool on_filter_force_idr(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<LanVidFilterData*>(data);
#ifdef OBS_LANVID_HAS_SDK
    if (d) {
        std::lock_guard<std::mutex> lk(d->tx_mu);
        if (d->sender && d->sender_running) {
            lv_sender_force_keyframe(d->sender);
            return false;
        }
    }
#else
    (void)d;
#endif
    // Filter output is not running: do nothing (never force an IDR on the unrelated main Program TX).
    return false;
}

bool on_filter_aimd_changed(obs_properties_t* props, obs_property_t* /*p*/, obs_data_t* settings) {
    const bool aimd = obs_data_get_bool(settings, kFltAimd);
    obs_property_set_visible(obs_properties_get(props, kFltQMin), aimd);
    obs_property_set_visible(obs_properties_get(props, kFltQMax), aimd);
    return true;
}

const char* flt_get_name(void* /*unused*/) {
    return obs_module_text("LanVid.Filter.Name");
}

void flt_get_defaults(obs_data_t* s) {
    obs_data_set_default_bool(s, kFltEnable, false);
    obs_data_set_default_string(s, kFltDestIp, "127.0.0.1");
    obs_data_set_default_int(s, kFltDestPort, 5010);
    obs_data_set_default_int(s, kFltCodec, 0);
    obs_data_set_default_int(s, kFltQuality, 80);
    obs_data_set_default_int(s, kFltChroma, 0);
    obs_data_set_default_int(s, kFltSliceH, 16);
    obs_data_set_default_int(s, kFltBitrate, 12000);
    obs_data_set_default_int(s, kFltKeyInt, 120);
    obs_data_set_default_bool(s, kFltAimd, false);
    obs_data_set_default_int(s, kFltQMin, 35);
    obs_data_set_default_int(s, kFltQMax, 85);
    obs_data_set_default_int(s, kFltFec, 6);
    obs_data_set_default_int(s, kFltMtu, 1400);
    obs_data_set_default_bool(s, kFltCrc, true);
    obs_data_set_default_double(s, kFltPace, 0.0);
    obs_data_set_default_int(s, kFltThreads, 0);
    obs_data_set_default_bool(s, kFltAudio, true);
}

void flt_update(void* data, obs_data_t* settings) {
    auto* d = static_cast<LanVidFilterData*>(data);
    const bool en = obs_data_get_bool(settings, kFltEnable);
    d->enabled.store(en, std::memory_order_release);
    d->audio_enabled = obs_data_get_bool(settings, kFltAudio);

#ifdef OBS_LANVID_HAS_SDK
    std::lock_guard<std::mutex> lk(d->tx_mu);
    if (!en) {
        if (d->sender && d->sender_running) {
            lv_sender_stop(d->sender);
            d->sender_running = false;
        }
        return;
    }

    if (!d->sender) d->sender = lv_sender_create();
    LV_SenderConfig cfg{};
    lv_sdk_sender_config_default(&cfg);
    std::snprintf(cfg.dest_ip, sizeof(cfg.dest_ip), "%s", obs_data_get_string(settings, kFltDestIp));
    cfg.dest_port = uint16_t(obs_data_get_int(settings, kFltDestPort));
    cfg.codec = int32_t(obs_data_get_int(settings, kFltCodec));
    cfg.quality = int32_t(obs_data_get_int(settings, kFltQuality));
    cfg.chroma = int32_t(obs_data_get_int(settings, kFltChroma));
    cfg.slice_height = int32_t(obs_data_get_int(settings, kFltSliceH));
    cfg.bitrate_kbps = uint32_t(obs_data_get_int(settings, kFltBitrate));
    cfg.keyframe_interval = uint32_t(obs_data_get_int(settings, kFltKeyInt));
    cfg.adaptive_quality = obs_data_get_bool(settings, kFltAimd) ? 1 : 0;
    cfg.q_min = int32_t(obs_data_get_int(settings, kFltQMin));
    cfg.q_max = int32_t(obs_data_get_int(settings, kFltQMax));
    cfg.fec_group_size = int32_t(obs_data_get_int(settings, kFltFec));
    cfg.mtu = int32_t(obs_data_get_int(settings, kFltMtu));
    cfg.enable_crc = obs_data_get_bool(settings, kFltCrc) ? 1 : 0;
    cfg.pace_mbps = obs_data_get_double(settings, kFltPace);
    cfg.threads = int32_t(obs_data_get_int(settings, kFltThreads));

    const auto net = global_backend().settings().network;
    lv_sender_set_network_interfaces(d->sender, net.primary_nic_ip.c_str(), net.secondary_nic_ip.c_str());
    const int rc = lv_sdk_sender_start(d->sender, &cfg);
    d->sender_running = (rc == LV_OK);
    d->active_cfg = cfg;
    blog(LOG_INFO, "[obs-lanvid] Dedicated filter TX -> %s:%u (%s)",
         cfg.dest_ip, cfg.dest_port, d->sender_running ? "STARTED" : lv_error_string(rc));
#endif
}

void* flt_create(obs_data_t* settings, obs_source_t* source) {
    auto* d = new LanVidFilterData();
    d->source = source;
    flt_update(d, settings);
    return d;
}

void flt_destroy(void* data) {
    auto* d = static_cast<LanVidFilterData*>(data);
    if (!d) return;
#ifdef OBS_LANVID_HAS_SDK
    {
        std::lock_guard<std::mutex> lk(d->tx_mu);
        if (d->sender) {
            lv_sender_stop(d->sender);
            lv_sender_destroy(d->sender);
            d->sender = nullptr;
            d->sender_running = false;
        }
    }
#endif
    obs_enter_graphics();
    if (d->stagesurf) gs_stagesurface_destroy(d->stagesurf);
    if (d->texrender) gs_texrender_destroy(d->texrender);
    obs_leave_graphics();
    delete d;
}

void flt_video_render(void* data, gs_effect_t* /*effect*/) {
    auto* d = static_cast<LanVidFilterData*>(data);
    if (!d || !d->source) return;

    obs_source_skip_video_filter(d->source);

#ifdef OBS_LANVID_HAS_SDK
    if (!d->enabled.load(std::memory_order_acquire)) return;
    obs_source_t* target = obs_filter_get_target(d->source);
    if (!target) return;

    const uint32_t w = obs_source_get_base_width(target);
    const uint32_t h = obs_source_get_base_height(target);
    if (w < 16 || h < 16) return;

    if (!d->texrender) d->texrender = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
    if (!d->stagesurf || d->tex_w != w || d->tex_h != h) {
        if (d->stagesurf) gs_stagesurface_destroy(d->stagesurf);
        d->stagesurf = gs_stagesurface_create(w, h, GS_BGRA);
        d->tex_w = w;
        d->tex_h = h;
    }

    gs_texrender_reset(d->texrender);
    if (gs_texrender_begin(d->texrender, w, h)) {
        vec4 clear_color{};
        gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
        gs_ortho(0.0f, float(w), 0.0f, float(h), -100.0f, 100.0f);
        obs_source_video_render(target);
        gs_texrender_end(d->texrender);

        gs_texture_t* tex = gs_texrender_get_texture(d->texrender);
        if (tex) {
            gs_stage_texture(d->stagesurf, tex);
            uint8_t* ptr = nullptr;
            uint32_t linesize = 0;
            if (gs_stagesurface_map(d->stagesurf, &ptr, &linesize)) {
                std::unique_lock<std::mutex> lk(d->tx_mu, std::try_to_lock);
                if (lk.owns_lock() && d->sender && d->sender_running) {
                    lv_sender_push_packed_frame(d->sender, ptr, int(w), int(h), int(linesize),
                                                LV_PIXEL_FORMAT_BGRA8888, now_us32());
                }
                gs_stagesurface_unmap(d->stagesurf);
            }
        }
    }
#endif
}

obs_properties_t* flt_get_properties(void* data) {
    obs_properties_t* props = obs_properties_create();
    obs_properties_add_bool(props, kFltEnable, obs_module_text("LanVid.Filter.Enable"));
    obs_properties_add_text(props, kFltDestIp, obs_module_text("LanVid.Filter.DestIp"), OBS_TEXT_DEFAULT);
    obs_properties_add_int(props, kFltDestPort, obs_module_text("LanVid.Filter.DestPort"), 1, 65535, 1);

    obs_property_t* codec = obs_properties_add_list(
        props, kFltCodec, obs_module_text("LanVid.Filter.Codec"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(codec, "LanVid DCT (LVC · <2 ms)", 0);
    obs_property_list_add_int(codec, "H.264 / AVC (Zero-Latency)", 1);
    obs_property_list_add_int(codec, "H.265 / HEVC (Zero-Latency)", 2);
    obs_property_set_modified_callback(codec, on_codec_changed);

    obs_properties_add_int_slider(props, kFltQuality, obs_module_text("LanVid.Filter.Quality"), 1, 100, 1);
    obs_property_t* chroma = obs_properties_add_list(
        props, kFltChroma, obs_module_text("LanVid.Filter.Chroma"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(chroma, "4:2:0", 0);
    obs_property_list_add_int(chroma, "4:2:2", 1);
    obs_property_list_add_int(chroma, "4:4:4", 2);

    obs_property_t* sh = obs_properties_add_list(
        props, kFltSliceH, obs_module_text("LanVid.Filter.SliceHeight"),
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(sh, "8 px", 8);
    obs_property_list_add_int(sh, "16 px", 16);
    obs_property_list_add_int(sh, "32 px", 32);

    obs_properties_add_int(props, kFltBitrate, obs_module_text("LanVid.Filter.BitrateKbps"), 250, 150000, 500);
    obs_properties_add_int(props, kFltKeyInt, obs_module_text("LanVid.Filter.KeyframeInterval"), 1, 600, 1);
    obs_property_t* aimd_p = obs_properties_add_bool(props, kFltAimd, obs_module_text("LanVid.Filter.AimdEnable"));
    obs_property_set_modified_callback(aimd_p, on_filter_aimd_changed);
    obs_properties_add_int(props, kFltQMin, obs_module_text("LanVid.Filter.QMin"), 1, 100, 1);
    obs_properties_add_int(props, kFltQMax, obs_module_text("LanVid.Filter.QMax"), 1, 100, 1);
    obs_properties_add_int_slider(props, kFltFec, obs_module_text("LanVid.Filter.FecGroup"), 0, 16, 1);
    obs_properties_add_int(props, kFltMtu, obs_module_text("LanVid.Filter.Mtu"), 256, 9000, 16);
    obs_properties_add_bool(props, kFltCrc, obs_module_text("LanVid.Filter.EnableCrc"));
    obs_properties_add_float(props, kFltPace, obs_module_text("LanVid.Filter.PaceMbps"), 0.0, 2000.0, 1.0);
    obs_properties_add_int(props, kFltThreads, obs_module_text("LanVid.Filter.Threads"), 0, 64, 1);
    // Video-only filter (OBS_SOURCE_VIDEO): no stereo-audio checkbox that would silently do nothing.
    obs_properties_add_button2(props, kFltForceIdr, obs_module_text("LanVid.Filter.ForceIdr"), on_filter_force_idr, data);

    return props;
}

}  // namespace

void register_lanvid_filter() {
    obs_source_info info{};
    info.id = "lanvid_dedicated_output_filter";
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = flt_get_name;
    info.create = flt_create;
    info.destroy = flt_destroy;
    info.get_defaults = flt_get_defaults;
    info.get_properties = flt_get_properties;
    info.update = flt_update;
    info.video_render = flt_video_render;
    obs_register_source(&info);
}

}  // namespace obs_lanvid::obs_integration
