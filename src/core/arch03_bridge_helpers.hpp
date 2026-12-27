#pragma once
// ARCH-03 Sovereign MIT Bridge Helpers (zero GPL / zero libobs dependencies):
//   1) GS_RGBA16F vs GS_BGRA_UNORM KMT shared-surface compositing plan (prevents double-gamma).
//   2) LanVidTallyArb_v1 v3 Auto A/V Sync Offset resolver (effective_video_delay_us -> OBS sync_offset_ns).

#include <cstdint>

#include "common/lv_tally_arb_shm.h"

namespace obs_lanvid {

inline constexpr uint32_t kDxgiFormatR16G16B16A16Float = 10u;
inline constexpr uint32_t kDxgiFormatB8G8R8A8Unorm     = 87u;
inline constexpr uint32_t kMaxAutoAvSyncDelayUs        = 120000u;

enum class KmtSurfaceMode : uint8_t {
    Bgra8Unorm  = 0u,
    Rgba16Float = 1u,
};

struct KmtRenderPlan {
    KmtSurfaceMode surface_mode            = KmtSurfaceMode::Bgra8Unorm;
    bool           use_fp16_color_space    = false;  // GS_CS_SRGB_16F when true, GS_CS_SRGB when false
    bool           use_srgb_srv            = false;  // gs_effect_set_texture_srgb (GS_BGRA only)
    bool           use_srgb_decompress     = false;  // DrawSrgbDecompress (GS_BGRA_UNORM only)
    bool           enable_framebuffer_srgb = false;
    const char*    technique_name          = "Draw";
};

inline KmtRenderPlan plan_kmt_render(uint8_t kmt_pixel_format,
                                     uint32_t dxgi_format,
                                     bool obs_tex_is_rgba16f,
                                     bool obs_tex_is_bgra_srgb,
                                     bool has_srgb_decompress_tech) noexcept {
    KmtRenderPlan p{};
    const bool is_fp16 = (kmt_pixel_format == 1u) ||
                         (dxgi_format == kDxgiFormatR16G16B16A16Float) ||
                         obs_tex_is_rgba16f;
    if (is_fp16) {
        // Broadcast HQ FP16 (DXGI_FORMAT_R16G16B16A16_FLOAT / GS_RGBA16F):
        // Render directly via "Draw" without sRGB decompression or _SRGB SRV so
        // there is zero double-gamma and clean 16-bit floating-point compositing.
        p.surface_mode            = KmtSurfaceMode::Rgba16Float;
        p.use_fp16_color_space    = true;
        p.use_srgb_srv            = false;
        p.use_srgb_decompress     = false;
        p.enable_framebuffer_srgb = false;
        p.technique_name          = "Draw";
        return p;
    }

    p.surface_mode         = KmtSurfaceMode::Bgra8Unorm;
    p.use_fp16_color_space = false;
    if (obs_tex_is_bgra_srgb) {
        p.use_srgb_srv            = true;
        p.use_srgb_decompress     = false;
        p.enable_framebuffer_srgb = true;
        p.technique_name          = "Draw";
    } else if (has_srgb_decompress_tech) {
        p.use_srgb_srv            = false;
        p.use_srgb_decompress     = true;
        p.enable_framebuffer_srgb = true;
        p.technique_name          = "DrawSrgbDecompress";
    } else {
        p.use_srgb_srv            = false;
        p.use_srgb_decompress     = false;
        p.enable_framebuffer_srgb = false;
        p.technique_name          = "Draw";
    }
    return p;
}

struct AutoAvSyncDecision {
    int64_t  sync_offset_ns   = 0;
    uint32_t delay_us         = 0u;
    uint8_t  profile_mode     = LV_PROFILE_STAGE_ULL;
    bool     active_and_fresh = false;
};

inline AutoAvSyncDecision compute_auto_av_sync_offset(const LvTallyArbShm* snap,
                                                      uint32_t stream_id,
                                                      uint64_t now_ns,
                                                      bool enabled) noexcept {
    AutoAvSyncDecision out{};
    if (!enabled || !snap || snap->video_delay_heartbeat_ns == 0ULL) {
        return out;
    }
    if (now_ns > snap->video_delay_heartbeat_ns &&
        (now_ns - snap->video_delay_heartbeat_ns) > LV_TALLY_STALE_TIMEOUT_NS) {
        return out;  // Stale -> 0 ms
    }

    uint32_t delay_us = 0u;
    uint8_t profile = LV_PROFILE_STAGE_ULL;
    if (stream_id != 0u) {
        for (uint32_t i = 0u; i < LV_TALLY_MAX_STREAMS; ++i) {
            if (snap->streams[i].stream_id == stream_id) {
                delay_us = snap->effective_video_delay_us[i];
                profile = snap->video_profile_mode[i];
                break;
            }
        }
    }

    if (delay_us == 0u) {
        delay_us = lv_tally_arb_resolve_pgm_video_delay_us(snap, now_ns);
        if (delay_us > 0u) {
            for (uint32_t i = 0u; i < LV_TALLY_MAX_STREAMS; ++i) {
                if (snap->effective_video_delay_us[i] == delay_us) {
                    profile = snap->video_profile_mode[i];
                    break;
                }
            }
        }
    }

    if (delay_us > kMaxAutoAvSyncDelayUs) {
        delay_us = kMaxAutoAvSyncDelayUs;
    }
    out.delay_us = delay_us;
    out.profile_mode = (profile != 0u) ? static_cast<uint8_t>(LV_PROFILE_BROADCAST_HQ)
                                       : static_cast<uint8_t>(LV_PROFILE_STAGE_ULL);
    out.sync_offset_ns = static_cast<int64_t>(delay_us) * 1000LL;
    out.active_and_fresh = (delay_us > 0u);
    return out;
}

}  // namespace obs_lanvid
