#include "obs/lanvid_output.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

namespace obs_lanvid::obs_integration {

namespace {

uint32_t steady_now_us32() {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    return uint32_t(us & 0xFFFFFFFFu);
}

enum video_format to_obs_video_format(PixelFormat fmt) {
    switch (fmt) {
        case PixelFormat::Nv12:     return VIDEO_FORMAT_NV12;
        case PixelFormat::I420:     return VIDEO_FORMAT_I420;
        case PixelFormat::Rgba8888: return VIDEO_FORMAT_RGBA;
        default:                    return VIDEO_FORMAT_BGRA;
    }
}

}  // namespace

struct ObsOutputBridge::Channel {
    std::mutex mu;
    bool is_preview = false;
    std::atomic<bool> active{false};
    SenderChannelConfig cfg{};
    obs_view_t* preview_view = nullptr;
    video_t* video = nullptr;
    audio_t* audio = nullptr;
    size_t audio_mix_idx = 0;
    uint32_t width = 1920;
    uint32_t height = 1080;
    PixelFormat pixel_fmt = PixelFormat::Nv12;

    static void on_raw_video(void* param, struct video_data* frame) {
        auto* ch = static_cast<Channel*>(param);
        if (!ch || !frame || !ch->active.load(std::memory_order_acquire)) return;
        const uint32_t ts_us = frame->timestamp ? uint32_t((frame->timestamp / 1000ULL) & 0xFFFFFFFFu)
                                                : steady_now_us32();
        auto& b = global_backend();
        if (ch->pixel_fmt == PixelFormat::Nv12 && frame->data[0] && frame->data[1]) {
            b.push_sender_video_nv12(ch->is_preview, frame->data[0], int(frame->linesize[0]),
                                     frame->data[1], int(frame->linesize[1]),
                                     int(ch->width), int(ch->height), ts_us);
        } else if (ch->pixel_fmt == PixelFormat::I420 && frame->data[0] && frame->data[1] && frame->data[2]) {
            b.push_sender_video_i420(ch->is_preview, frame->data[0], int(frame->linesize[0]),
                                     frame->data[1], int(frame->linesize[1]),
                                     frame->data[2], int(frame->linesize[2]),
                                     int(ch->width), int(ch->height), ts_us);
        } else if (frame->data[0]) {
            b.push_sender_video_packed(ch->is_preview, frame->data[0], int(frame->linesize[0]),
                                       int(ch->width), int(ch->height), ch->pixel_fmt, ts_us);
        }
    }

    static void on_raw_audio(void* param, size_t /*mix_idx*/, struct audio_data* data) {
        auto* ch = static_cast<Channel*>(param);
        if (!ch || !data || !data->data[0] || data->frames == 0 || !ch->active.load(std::memory_order_acquire)) {
            return;
        }
        const uint32_t ts_us = data->timestamp ? uint32_t((data->timestamp / 1000ULL) & 0xFFFFFFFFu)
                                               : steady_now_us32();
        global_backend().push_sender_audio(
            ch->is_preview, data->data[0], int(data->frames),
            48000, std::clamp(ch->cfg.audio_channels, 1, 2), ch->cfg.audio_format, ts_us);
    }
};

ObsOutputBridge::ObsOutputBridge() {
    main_ = new Channel();
    main_->is_preview = false;
    preview_ = new Channel();
    preview_->is_preview = true;
}

ObsOutputBridge::~ObsOutputBridge() {
    stop_all();
    delete main_;
    delete preview_;
}

void ObsOutputBridge::on_sender_lifecycle(bool is_preview, bool running, const SenderChannelConfig& cfg) {
    if (running) start_channel(is_preview, cfg);
    else stop_channel(is_preview);
}

void ObsOutputBridge::start_channel(bool is_preview, const SenderChannelConfig& cfg) {
    stop_channel(is_preview);
    Channel* ch = is_preview ? preview_ : main_;
    std::lock_guard<std::mutex> lk(ch->mu);
    ch->cfg = cfg;
    ch->pixel_fmt = cfg.input_format;

    obs_video_info ovi{};
    uint32_t out_w = cfg.width > 0 ? uint32_t(cfg.width) : 1920;
    uint32_t out_h = cfg.height > 0 ? uint32_t(cfg.height) : 1080;
    if (obs_get_video_info(&ovi) && cfg.match_obs_video) {
        out_w = ovi.output_width;
        out_h = ovi.output_height;
    }
    // Keep even dimensions for NV12/I420
    out_w &= ~1u;
    out_h &= ~1u;
    if (out_w < 16 || out_h < 16) {
        out_w = 1920;
        out_h = 1080;
    }
    ch->width = out_w;
    ch->height = out_h;

    if (is_preview) {
        ch->preview_view = obs_view_create();
        obs_source_t* pvw = obs_frontend_preview_program_mode_active()
                                ? obs_frontend_get_current_preview_scene()
                                : obs_frontend_get_current_scene();
        if (pvw) {
            obs_view_set_source(ch->preview_view, 0, pvw);
            obs_source_release(pvw);
        }
        ch->video = obs_view_add(ch->preview_view);
    } else {
        ch->video = obs_get_video();
    }

    if (!ch->video) return;

    video_scale_info vsi{};
    vsi.format = to_obs_video_format(ch->pixel_fmt);
    vsi.width = ch->width;
    vsi.height = ch->height;
    vsi.colorspace = VIDEO_CS_709;
    vsi.range = VIDEO_RANGE_PARTIAL;

    ch->active.store(true, std::memory_order_release);
    if (!video_output_connect(ch->video, &vsi, &Channel::on_raw_video, ch)) {
        ch->active.store(false, std::memory_order_release);
        if (ch->preview_view) {
            obs_view_remove(ch->preview_view);
            obs_view_destroy(ch->preview_view);
            ch->preview_view = nullptr;
        }
        ch->video = nullptr;
        blog(LOG_WARNING, "[obs-lanvid] Failed to connect OBS video output for %s TX",
             is_preview ? "Preview" : "Main");
        return;
    }

    if (cfg.audio_enabled && !is_preview) {
        ch->audio = obs_get_audio();
        if (ch->audio) {
            ch->audio_mix_idx = cfg.audio_track > 0 ? size_t(std::clamp(cfg.audio_track - 1, 0, 5)) : 0;
            audio_convert_info aci{};
            aci.samples_per_sec = 48000;
            aci.format = (cfg.audio_format == AudioFormat::Float32) ? AUDIO_FORMAT_FLOAT : AUDIO_FORMAT_16BIT;
            aci.speakers = (cfg.audio_channels == 1) ? SPEAKERS_MONO : SPEAKERS_STEREO;
            if (!audio_output_connect(ch->audio, ch->audio_mix_idx, &aci, &Channel::on_raw_audio, ch)) {
                ch->audio = nullptr;
            }
        }
    }

    blog(LOG_INFO, "[obs-lanvid] Connected OBS %s output (%ux%u, fmt=%d, audio=%s)",
         is_preview ? "Preview" : "Main", ch->width, ch->height, int(ch->pixel_fmt),
         ch->audio ? "ON" : "OFF");
}

void ObsOutputBridge::stop_channel(bool is_preview) {
    Channel* ch = is_preview ? preview_ : main_;
    if (!ch) return;
    std::lock_guard<std::mutex> lk(ch->mu);
    ch->active.store(false, std::memory_order_release);
    if (ch->audio) {
        audio_output_disconnect(ch->audio, ch->audio_mix_idx, &Channel::on_raw_audio, ch);
        ch->audio = nullptr;
    }
    if (ch->video) {
        video_output_disconnect(ch->video, &Channel::on_raw_video, ch);
        ch->video = nullptr;
    }
    if (ch->preview_view) {
        obs_view_set_source(ch->preview_view, 0, nullptr);
        obs_view_remove(ch->preview_view);
        obs_view_destroy(ch->preview_view);
        ch->preview_view = nullptr;
    }
}

void ObsOutputBridge::on_preview_scene_changed() {
    if (!preview_) return;
    std::lock_guard<std::mutex> lk(preview_->mu);
    if (!preview_->preview_view || !preview_->active.load(std::memory_order_acquire)) return;
    obs_source_t* pvw = obs_frontend_preview_program_mode_active()
                            ? obs_frontend_get_current_preview_scene()
                            : obs_frontend_get_current_scene();
    obs_view_set_source(preview_->preview_view, 0, pvw);
    if (pvw) obs_source_release(pvw);
}

void ObsOutputBridge::stop_all() {
    stop_channel(false);
    stop_channel(true);
}

}  // namespace obs_lanvid::obs_integration
