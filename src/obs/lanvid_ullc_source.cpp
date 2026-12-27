#include "obs/lanvid_ullc_source.hpp"

#include <graphics/graphics.h>
#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "core/arch03_bridge_helpers.hpp"
#include "core/color_match_bridge.hpp"
#include "core/lanvid_backend.hpp"

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)
#ifdef slots
#undef slots
#endif
#include <ullc/d3d11_receiver.hpp>
#endif

namespace obs_lanvid::obs_integration {

#if defined(_WIN32) && defined(OBS_LANVID_HAS_ULLC_D3D11)

namespace {

constexpr const char* kPropStreamId   = "ullc_stream_id";
constexpr const char* kPropListenPort = "ullc_listen_port";
constexpr const char* kPropAutoTally  = "ullc_auto_tally";
constexpr const char* kPropStatus     = "ullc_status";
constexpr const char* kPropRefresh    = "ullc_refresh_status";

// One cached gs texture per KMT texture of the 8-slot ULLC shared ring (== ullc::UllcShmRingLayout::kSlotCount).
constexpr int kKmtCacheSlots = 8;

struct UllcObsSourceData {
    obs_source_t* source = nullptr;
    std::mutex cfg_mu;

    uint16_t stream_id = 1;
    uint16_t listen_port = 5100;
    bool auto_tally = true;
    bool started = false;

    uint64_t obs_device_luid = 0;
    ullc::UllcD3d11ReceiverEngine engine;

    // Graphics-thread-owned 8-slot KMT shared texture ring cache
    // (fewer entries would re-open shared textures every frame with the multicam sync delay enabled)
    gs_texture_t* shared_tex[kKmtCacheSlots] = {};
    uint32_t opened_kmt_handle[kKmtCacheSlots] = {};
    uint16_t opened_ring_gen = 0;
    uint32_t replace_cursor = 0;
    gs_texture_t* current_tex = nullptr;
    uint64_t last_seq = 0;
    std::atomic<bool> current_kmt_is_fp16{false};
    std::atomic<uint8_t> current_kmt_pixel_format{0u};
    std::atomic<uint32_t> current_kmt_dxgi_format{kDxgiFormatB8G8R8A8Unorm};

    std::atomic<uint32_t> cur_width{1920};
    std::atomic<uint32_t> cur_height{1080};
    std::atomic<uint8_t> tally_state{1};  // 0=Standby, 1=Preview, 2=ProgramOnAir
    std::atomic<bool> active_on_pgm{false};
};

std::mutex g_instances_mu;
std::vector<UllcObsSourceData*> g_instances;

void destroy_cached_shared_textures_gs(UllcObsSourceData* d) {
    d->current_tex = nullptr;
    d->last_seq = 0;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->shared_tex[i]) {
            gs_texture_destroy(d->shared_tex[i]);
            d->shared_tex[i] = nullptr;
        }
        d->opened_kmt_handle[i] = 0;
    }
}

gs_texture_t* resolve_or_open_kmt_texture_gs(UllcObsSourceData* d, uint32_t kmt_handle) {
    if (kmt_handle == 0) return nullptr;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->opened_kmt_handle[i] == kmt_handle && d->shared_tex[i] != nullptr) {
            return d->shared_tex[i];
        }
    }
    int slot = -1;
    for (int i = 0; i < kKmtCacheSlots; ++i) {
        if (d->shared_tex[i] == nullptr) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = int(d->replace_cursor % uint32_t(kKmtCacheSlots));
        ++d->replace_cursor;
        gs_texture_destroy(d->shared_tex[slot]);
        d->shared_tex[slot] = nullptr;
        d->opened_kmt_handle[slot] = 0;
    }
    d->shared_tex[slot] = gs_texture_open_shared(kmt_handle);
    if (!d->shared_tex[slot]) return nullptr;
    d->opened_kmt_handle[slot] = kmt_handle;
    return d->shared_tex[slot];
}

uint64_t query_obs_d3d11_adapter_luid() {
    uint64_t luid = 0;
    obs_enter_graphics();
    if (gs_get_device_type() == GS_DEVICE_DIRECT3D_11) {
        void* dev_obj = gs_get_device_obj();
        if (dev_obj) {
            luid = ullc::UllcD3d11ReceiverEngine::query_device_luid(dev_obj);
        }
    }
    obs_leave_graphics();
    return luid;
}

std::string build_ullc_status_line(UllcObsSourceData* d) {
    if (!d || !d->started) return "Standby";
    const auto st = d->engine.stats();
    const char* role_str = st.is_primary ? "PRIMARY (UDP + RX 570 HLSL)"
                                         : "SECONDARY (Zero-Copy DXGI SHM)";
    const uint8_t tally = d->tally_state.load(std::memory_order_relaxed);
    const char* tally_str = (tally == 2) ? "ON AIR (0 us hold)" : (tally == 1 ? "PREVIEW" : "STANDBY");

    char buf[340];
    std::snprintf(buf, sizeof(buf),
                  "%s | Stream #%u UDP :%u | %ux%u | Frames %llu | HLSL %.2f ms | RLC +%llu | %s (hold %u us)",
                  role_str,
                  unsigned(d->stream_id),
                  unsigned(st.bound_udp_port ? st.bound_udp_port : d->listen_port),
                  unsigned(d->cur_width.load(std::memory_order_relaxed)),
                  unsigned(d->cur_height.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(st.frames_reconstructed),
                  st.last_gpu_recon_us / 1000.0,
                  static_cast<unsigned long long>(st.fec_recovered_pkts),
                  tally_str,
                  unsigned(st.active_tdma_hold_us));
    return buf;
}

const char* ullc_src_get_name(void* /*unused*/) {
    return obs_module_text("LanVid.UllcSource.Name");
}

void ullc_src_get_defaults(obs_data_t* settings) {
    obs_data_set_default_int(settings, kPropStreamId, 1);
    obs_data_set_default_int(settings, kPropListenPort, 0);
    obs_data_set_default_bool(settings, kPropAutoTally, true);
}

void restart_ullc_engine(UllcObsSourceData* d) {
    d->engine.stop();
    d->started = false;
    obs_enter_graphics();
    destroy_cached_shared_textures_gs(d);
    obs_leave_graphics();

    d->obs_device_luid = query_obs_d3d11_adapter_luid();

    ullc::UllcD3d11ReceiverConfig cfg{};
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        cfg.stream_id = d->stream_id;
        cfg.listen_port = d->listen_port;
    }
    cfg.width = 1920;
    cfg.visible_height = 1080;
    cfg.obs_required_luid = d->obs_device_luid;
    cfg.is_obs_host = true;

    if (!d->engine.start(cfg)) {
        blog(LOG_ERROR, "[obs-lanvid][ULLC] Failed to start stream #%u on UDP :%u (OBS LUID=0x%016llX)",
             unsigned(cfg.stream_id), unsigned(cfg.listen_port),
             static_cast<unsigned long long>(d->obs_device_luid));
    } else {
        d->started = true;
        const uint8_t ts = d->tally_state.load(std::memory_order_relaxed);
        d->engine.set_obs_tally_state(ts);
        blog(LOG_INFO, "[obs-lanvid][ULLC] Started stream #%u on UDP :%u (OBS LUID=0x%016llX, Engine=%s LUID=0x%016llX)",
             unsigned(cfg.stream_id), unsigned(cfg.listen_port),
             static_cast<unsigned long long>(d->obs_device_luid),
             d->engine.adapter_description().c_str(),
             static_cast<unsigned long long>(d->engine.adapter_luid()));
    }
}

void ullc_src_update(void* data, obs_data_t* settings) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (!d) return;

    bool need_restart = false;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        const uint16_t new_sid = uint16_t(std::clamp<long long>(obs_data_get_int(settings, kPropStreamId), 1, 65535));
        const long long raw_port = obs_data_get_int(settings, kPropListenPort);
        const uint16_t new_port = (raw_port <= 0) ? 0u : uint16_t(std::clamp<long long>(raw_port, 1024, 65535));
        const bool new_tally = obs_data_get_bool(settings, kPropAutoTally);

        need_restart = (!d->started || new_sid != d->stream_id || new_port != d->listen_port);
        d->stream_id = new_sid;
        d->listen_port = new_port;
        d->auto_tally = new_tally;
    }

    if (need_restart) {
        restart_ullc_engine(d);
    }
    obs_data_set_string(settings, kPropStatus, build_ullc_status_line(d).c_str());
}

void* ullc_src_create(obs_data_t* settings, obs_source_t* source) {
    auto* d = new UllcObsSourceData();
    d->source = source;
    {
        std::lock_guard<std::mutex> lk(g_instances_mu);
        g_instances.push_back(d);
    }
    ullc_src_update(d, settings);
    return d;
}

void ullc_src_destroy(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (!d) return;
    {
        std::lock_guard<std::mutex> lk(g_instances_mu);
        g_instances.erase(std::remove(g_instances.begin(), g_instances.end(), d), g_instances.end());
    }
    d->engine.stop();
    obs_enter_graphics();
    destroy_cached_shared_textures_gs(d);
    obs_leave_graphics();
    delete d;
}

uint32_t ullc_src_get_width(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    return d ? d->cur_width.load(std::memory_order_relaxed) : 1920u;
}

uint32_t ullc_src_get_height(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    return d ? d->cur_height.load(std::memory_order_relaxed) : 1080u;
}

void ullc_src_activate(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (!d) return;
    d->active_on_pgm.store(true, std::memory_order_release);
    bool auto_t = true;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        auto_t = d->auto_tally;
    }
    if (auto_t) {
        d->tally_state.store(2u, std::memory_order_release);
        d->engine.set_obs_tally_state(2u);  // ProgramOnAir -> 0 us VSync hold penalty!
        global_color_match_bridge().update_stream_pgm(d->stream_id, true);
    }
}

void ullc_src_deactivate(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (!d) return;
    d->active_on_pgm.store(false, std::memory_order_release);
    bool auto_t = true;
    {
        std::lock_guard<std::mutex> lk(d->cfg_mu);
        auto_t = d->auto_tally;
    }
    if (auto_t && d->tally_state.load(std::memory_order_acquire) == 2u) {
        d->tally_state.store(1u, std::memory_order_release);
        d->engine.set_obs_tally_state(1u);
        global_color_match_bridge().update_stream_pgm(d->stream_id, false);
    }
}

enum gs_color_space ullc_src_get_color_space(void* data, size_t /*count*/,
                                             const enum gs_color_space* /*preferred_spaces*/) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (d && d->current_kmt_is_fp16.load(std::memory_order_relaxed)) {
        return GS_CS_SRGB_16F;
    }
    return GS_CS_SRGB;
}

void ullc_src_video_render(void* data, gs_effect_t* effect) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (!d) return;

    ullc::UllcSharedGpuSlot slot_desc{};
    if (d->engine.acquire_latest_shared_frame(d->last_seq, slot_desc) &&
        slot_desc.dxgi_shared_handle != 0 && slot_desc.width > 0 && slot_desc.height > 0) {
        const uint16_t slot_ring_gen = static_cast<uint16_t>((slot_desc.flags >> 16u) & 0xFFFFu);
        if (slot_ring_gen != 0u && slot_ring_gen != d->opened_ring_gen) {
            destroy_cached_shared_textures_gs(d);
            d->opened_ring_gen = slot_ring_gen;
        }
        d->last_seq = slot_desc.frame_seq;
        d->cur_width.store(slot_desc.width, std::memory_order_relaxed);
        d->cur_height.store(slot_desc.height, std::memory_order_relaxed);
        d->current_kmt_pixel_format.store(slot_desc.kmt_pixel_format, std::memory_order_relaxed);
        d->current_kmt_dxgi_format.store(slot_desc.dxgi_format, std::memory_order_relaxed);
        d->current_tex = resolve_or_open_kmt_texture_gs(
            d, static_cast<uint32_t>(slot_desc.dxgi_shared_handle));
    }

    gs_texture_t* tex = d->current_tex;
    if (!tex) return;

    gs_effect_t* draw_effect = effect ? effect : obs_get_base_effect(OBS_EFFECT_DEFAULT);
    if (!draw_effect) return;

    const uint32_t cx = d->cur_width.load(std::memory_order_relaxed);
    const uint32_t cy = d->cur_height.load(std::memory_order_relaxed);

    const enum gs_color_format tex_fmt = gs_texture_get_color_format(tex);
    const bool has_srgb_decomp = (gs_effect_get_technique(draw_effect, "DrawSrgbDecompress") != nullptr);
    const KmtRenderPlan plan = plan_kmt_render(
        d->current_kmt_pixel_format.load(std::memory_order_relaxed),
        d->current_kmt_dxgi_format.load(std::memory_order_relaxed),
        tex_fmt == GS_RGBA16F,
        tex_fmt == GS_BGRA,
        has_srgb_decomp);
    d->current_kmt_is_fp16.store(plan.use_fp16_color_space, std::memory_order_relaxed);

    const bool previous = gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(plan.enable_framebuffer_srgb);

    gs_blend_state_push();
    gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

    gs_eparam_t* const image = gs_effect_get_param_by_name(draw_effect, "image");
    if (plan.use_srgb_srv) {
        gs_effect_set_texture_srgb(image, tex);
    } else {
        gs_effect_set_texture(image, tex);
    }
    while (gs_effect_loop(draw_effect, plan.technique_name)) {
        gs_draw_sprite(tex, 0, cx, cy);
    }

    gs_blend_state_pop();
    gs_enable_framebuffer_srgb(previous);
}

bool on_refresh_ullc_status(obs_properties_t* /*props*/, obs_property_t* /*p*/, void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    if (d && d->source) {
        obs_data_t* st = obs_source_get_settings(d->source);
        if (st) {
            obs_data_set_string(st, kPropStatus, build_ullc_status_line(d).c_str());
            obs_data_release(st);
        }
    }
    return true;
}

obs_properties_t* ullc_src_get_properties(void* data) {
    auto* d = static_cast<UllcObsSourceData*>(data);
    obs_properties_t* props = obs_properties_create();

    obs_properties_add_int(props, kPropStreamId, obs_module_text("LanVid.UllcSource.StreamId"), 1, 65535, 1);
    obs_properties_add_int(props, kPropListenPort, obs_module_text("LanVid.Source.ListenPort"), 0, 65535, 1);
    obs_properties_add_bool(props, kPropAutoTally, obs_module_text("LanVid.Source.AutoTally"));

    obs_property_t* status = obs_properties_add_text(
        props, kPropStatus, obs_module_text("LanVid.Source.Status"), OBS_TEXT_DEFAULT);
    obs_property_set_enabled(status, false);

    obs_properties_add_button2(props, kPropRefresh, obs_module_text("LanVid.UllcSource.RefreshStatus"),
                               on_refresh_ullc_status, d);
    return props;
}

}  // namespace

void register_lanvid_ullc_source() {
    obs_source_info info{};
    info.id = "lanvid_ullc_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_DEPRECATED;
    info.get_name = ullc_src_get_name;
    info.create = ullc_src_create;
    info.destroy = ullc_src_destroy;
    info.get_defaults = ullc_src_get_defaults;
    info.get_properties = ullc_src_get_properties;
    info.update = ullc_src_update;
    info.get_width = ullc_src_get_width;
    info.get_height = ullc_src_get_height;
    info.activate = ullc_src_activate;
    info.deactivate = ullc_src_deactivate;
    info.video_render = ullc_src_video_render;
    info.video_get_color_space = ullc_src_get_color_space;
    obs_register_source(&info);
}

void sync_ullc_sources_tally(const std::set<obs_source_t*>& pgm_sources,
                             const std::set<obs_source_t*>& pvw_sources) {
    std::lock_guard<std::mutex> lk(g_instances_mu);
    std::map<uint16_t, bool> sid_pgm;
    for (UllcObsSourceData* d : g_instances) {
        if (!d || !d->source) continue;
        bool auto_t = true;
        {
            std::lock_guard<std::mutex> clk(d->cfg_mu);
            auto_t = d->auto_tally;
        }
        if (!auto_t) continue;

        uint8_t next_tally = 0u;
        if (pgm_sources.count(d->source) > 0 || d->active_on_pgm.load(std::memory_order_acquire)) {
            next_tally = 2u;  // ProgramOnAir (0 us hold delay!)
        } else if (pvw_sources.count(d->source) > 0) {
            next_tally = 1u;  // PreviewOffAir
        }
        const uint8_t prev = d->tally_state.exchange(next_tally, std::memory_order_acq_rel);
        if (prev != next_tally) {
            d->engine.set_obs_tally_state(next_tally);
        }
        if (d->stream_id != 0u) {
            sid_pgm[d->stream_id] = sid_pgm[d->stream_id] || (next_tally >= 2u);
        }
    }
    for (const auto& kv : sid_pgm) {
        global_color_match_bridge().update_stream_pgm(kv.first, kv.second);
    }
}

#else

void register_lanvid_ullc_source() {}
void sync_ullc_sources_tally(const std::set<obs_source_t*>&, const std::set<obs_source_t*>&) {}

#endif

}  // namespace obs_lanvid::obs_integration
