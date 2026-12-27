#include "obs/obs_tally_bridge.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "audio_bus/daw_av_shm.h"
#include "common/lv_diag_flight_recorder.h"
#include "common/lv_tally_arb_shm.h"
#include "core/lanvid_backend.hpp"
#include "obs/lanvid_source.hpp"
#include "obs/lanvid_ullc_source.hpp"

namespace obs_lanvid::obs_integration {

namespace {

std::function<void(bool)> g_on_theme;
std::function<void()> g_on_preview_changed;
std::function<void()> g_on_exit;
QPointer<QTimer> g_tally_sync_timer;
daw::av::ChronoAvShmMapping g_afv_shm;
LvTallyArbHandle g_tally_arb_shm{};
uint64_t g_tally_arb_epoch = 1ull;

uint32_t hash_scene_name(const char* name) {
    if (!name || !name[0]) return 0u;
    uint32_t h = 2166136261u;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

void publish_afv_tally_to_chrono_av(const std::set<int>& pgm_slots,
                                    const std::set<int>& pvw_slots,
                                    uint32_t active_scene_id) {
    if (!g_afv_shm.is_open()) {
        (void)g_afv_shm.open_slot(daw::av::kChronoAvDefaultSlot, false);
    }
    if (!g_afv_shm.is_open() || g_afv_shm.block() == nullptr) return;
    uint64_t pgm_mask = 0u;
    uint64_t pvw_mask = 0u;
    for (int s : pgm_slots) {
        if (s >= 0 && s < 64) pgm_mask |= (1ull << static_cast<uint32_t>(s));
    }
    for (int s : pvw_slots) {
        if (s >= 0 && s < 64) pvw_mask |= (1ull << static_cast<uint32_t>(s));
    }
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    daw::av::chrono_av_publish_afv_tally(g_afv_shm.block(), pgm_mask, pvw_mask, active_scene_id, now_ns);
}

struct CollectContext {
    std::set<int>* out_slots = nullptr;
    std::set<uint32_t>* out_stream_ids = nullptr;
    std::set<obs_source_t*>* out_ullc_sources = nullptr;
    std::set<obs_scene_t*>* visited = nullptr;
    int auto_slot_index = 0;
};

// Minimal read-only ABI prefix of lvm::vcam::VCamShmLayout (`Local\LanVidVCamShm_1..9`).
struct VCamShmHeaderPrefix {
    uint32_t magic;
    uint32_t version;
    uint32_t slot_index;
    uint32_t bound_stream_id;
};
constexpr uint32_t kVCamShmMagic = 0x4D43564Cu;  // "LVCM"

int parse_lanvid_vcam_slot_from_text(const char* raw) {
    if (!raw || !raw[0]) return -1;
    std::string lower;
    lower.reserve(std::strlen(raw));
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
        lower.push_back(static_cast<char>(std::tolower(*p)));
    }
    // Match "lanvid cam 1" .. "lanvid cam 9"
    const size_t pos = lower.find("lanvid cam ");
    if (pos != std::string::npos && pos + 11u < lower.size()) {
        const char d = lower[pos + 11u];
        if (d >= '1' && d <= '9') return int(d - '1');
    }
    // Match DirectShow CLSIDs {b4c8e310-7a2d-4f91-9e52-3d6a1c8f4b01} .. 09
    const size_t clsid_pos = lower.find("b4c8e310-7a2d-4f91-9e52-3d6a1c8f4b0");
    if (clsid_pos != std::string::npos && clsid_pos + 35u < lower.size()) {
        const char d = lower[clsid_pos + 35u];
        if (d >= '1' && d <= '9') return int(d - '1');
    }
    return -1;
}

uint32_t read_vcam_bound_stream_id(int vcam_slot_zero_based) {
    if (vcam_slot_zero_based < 0 || vcam_slot_zero_based >= 9) return 0u;
    const unsigned cam_num = static_cast<unsigned>(vcam_slot_zero_based + 1);
    VCamShmHeaderPrefix hdr{};
#if defined(_WIN32)
    wchar_t wname[64]{};
    std::swprintf(wname, 64, L"Local\\LanVidVCamShm_%u", cam_num);
    HANDLE hmap = ::OpenFileMappingW(FILE_MAP_READ, FALSE, wname);
    if (!hmap) return 0u;
    const void* view = ::MapViewOfFile(hmap, FILE_MAP_READ, 0, 0, sizeof(VCamShmHeaderPrefix));
    if (view) {
        std::memcpy(&hdr, view, sizeof(VCamShmHeaderPrefix));
        ::UnmapViewOfFile(view);
    }
    ::CloseHandle(hmap);
#else
    char path[96]{};
    std::snprintf(path, sizeof(path), "/tmp/LanVidVCamShm_%u.shm", cam_num);
    const int fd = ::open(path, O_RDONLY);
    if (fd < 0) return 0u;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && static_cast<size_t>(st.st_size) >= sizeof(VCamShmHeaderPrefix)) {
        const void* view = ::mmap(nullptr, sizeof(VCamShmHeaderPrefix), PROT_READ, MAP_SHARED, fd, 0);
        if (view != MAP_FAILED) {
            std::memcpy(&hdr, view, sizeof(VCamShmHeaderPrefix));
            (void)::munmap(const_cast<void*>(view), sizeof(VCamShmHeaderPrefix));
        }
    }
    (void)::close(fd);
#endif
    if (hdr.magic == kVCamShmMagic && hdr.version >= 2u) {
        return hdr.bound_stream_id;
    }
    return 0u;
}

bool is_system_capture_source_id(const char* id) {
    if (!id) return false;
    return std::strcmp(id, "dshow_input") == 0 ||
           std::strcmp(id, "macos-avcapture") == 0 ||
           std::strcmp(id, "av_capture_input") == 0 ||
           std::strcmp(id, "av_capture_input_v2") == 0 ||
           std::strcmp(id, "v4l2_input") == 0;
}

void collect_lanvid_slots_in_scene_impl(obs_scene_t* scene, CollectContext& ctx);

bool collect_scene_item_cb(obs_scene_t*, obs_sceneitem_t* item, void* param) {
    if (!item || !obs_sceneitem_visible(item)) return true;
    auto* ctx = static_cast<CollectContext*>(param);

    // Recurse into OBS Groups
    if (obs_sceneitem_is_group(item)) {
        obs_sceneitem_group_enum_items(item, collect_scene_item_cb, ctx);
        return true;
    }

    obs_source_t* src = obs_sceneitem_get_source(item);
    if (!src) return true;

    // Recurse into Nested Scenes
    if (obs_scene_t* nested = obs_scene_from_source(src)) {
        collect_lanvid_slots_in_scene_impl(nested, *ctx);
        return true;
    }

    const char* id = obs_source_get_id(src);
    if (id && std::strcmp(id, "lanvid_ullc_source") == 0) {
        if (ctx->out_ullc_sources) ctx->out_ullc_sources->insert(src);
        if (ctx->out_slots) {
            obs_data_t* st = obs_source_get_settings(src);
            if (st) {
                const int sid = int(obs_data_get_int(st, "stream_id"));
                if (sid > 0 && sid <= 64) {
                    ctx->out_slots->insert(sid - 1);
                } else {
                    ctx->out_slots->insert(ctx->auto_slot_index);
                }
                obs_data_release(st);
            }
        }
        return true;
    }
    if (id && std::strcmp(id, "lanvid_source") == 0) {
        if (ctx->out_ullc_sources) ctx->out_ullc_sources->insert(src);
        if (!ctx->out_slots) return true;
        obs_data_t* st = obs_source_get_settings(src);
        if (st) {
            if (obs_data_get_bool(st, "auto_tally") && obs_data_get_int(st, "receive_mode") == 0) {
                int slot = int(obs_data_get_int(st, "multicam_slot"));
                if (slot < 0) slot = ctx->auto_slot_index;
                if (slot >= 0) {
                    ctx->out_slots->insert(slot);
                }
            }
            obs_data_release(st);
        }
        return true;
    }
    if (is_system_capture_source_id(id)) {
        obs_data_t* st = obs_source_get_settings(src);
        if (st) {
            int vcam_slot = parse_lanvid_vcam_slot_from_text(obs_data_get_string(st, "video_device_id"));
            if (vcam_slot < 0) vcam_slot = parse_lanvid_vcam_slot_from_text(obs_data_get_string(st, "device_name"));
            if (vcam_slot < 0) vcam_slot = parse_lanvid_vcam_slot_from_text(obs_data_get_string(st, "device"));
            if (vcam_slot >= 0) {
                if (ctx->out_slots) ctx->out_slots->insert(vcam_slot);
                const uint32_t bound_sid = read_vcam_bound_stream_id(vcam_slot);
                if (bound_sid != 0u && ctx->out_stream_ids) {
                    ctx->out_stream_ids->insert(bound_sid);
                }
            }
            obs_data_release(st);
        }
    }
    return true;
}

void collect_lanvid_slots_in_scene_impl(obs_scene_t* scene, CollectContext& ctx) {
    if (!scene || !ctx.visited || !ctx.visited->insert(scene).second) return;
    obs_scene_enum_items(scene, collect_scene_item_cb, &ctx);
}

void collect_lanvid_slots_in_scene(obs_source_t* scene_src, std::set<int>& out_slots,
                                   std::set<uint32_t>& out_stream_ids,
                                   std::set<obs_source_t*>& out_ullc_sources, int auto_slot_index) {
    if (!scene_src) return;
    obs_scene_t* scene = obs_scene_from_source(scene_src);
    if (!scene) return;
    std::set<obs_scene_t*> visited;
    CollectContext ctx{&out_slots, &out_stream_ids, &out_ullc_sources, &visited, auto_slot_index};
    collect_lanvid_slots_in_scene_impl(scene, ctx);
}

void sync_obs_tally_now(bool only_if_changed = false) {
    auto& backend = global_backend();
    const auto cam_slots = backend.multicam_slots();
    int first_streaming_slot = 0;
    for (const auto& s : cam_slots) {
        if (s.streaming) {
            first_streaming_slot = s.index;
            break;
        }
    }

    std::set<int> pgm_slots;
    std::set<int> pvw_slots;
    std::set<uint32_t> pgm_stream_ids;
    std::set<uint32_t> pvw_stream_ids;
    std::set<obs_source_t*> pgm_ullc;
    std::set<obs_source_t*> pvw_ullc;

    uint32_t active_scene_id = 0u;
    if (obs_source_t* pgm = obs_frontend_get_current_scene()) {
        active_scene_id = hash_scene_name(obs_source_get_name(pgm));
        collect_lanvid_slots_in_scene(pgm, pgm_slots, pgm_stream_ids, pgm_ullc, first_streaming_slot);
        obs_source_release(pgm);
    }
    if (obs_frontend_preview_program_mode_active()) {
        if (obs_source_t* pvw = obs_frontend_get_current_preview_scene()) {
            collect_lanvid_slots_in_scene(pvw, pvw_slots, pvw_stream_ids, pvw_ullc, first_streaming_slot);
            obs_source_release(pvw);
        }
    }

    // BroadcastDAW v4.6 AFV1 (Audio Follows Video) lock-free SHM tally update (includes ULLC + Multi-Cam + VCam)
    publish_afv_tally_to_chrono_av(pgm_slots, pvw_slots, active_scene_id);

    // Publish OBS authoritative Program/Preview state into LanVidTallyArb_v1 (LV_TALLY_CTRL_OBS)
    if (!g_tally_arb_shm.view) {
        (void)lv_tally_arb_open(&g_tally_arb_shm, 1);
    }
    if (g_tally_arb_shm.view) {
        uint8_t arb_tallies[LV_TALLY_MAX_STREAMS]{};
        for (int s : pvw_slots) {
            if (s >= 0 && s < int(LV_TALLY_MAX_STREAMS)) arb_tallies[s] = uint8_t(LV_TALLY_PREVIEW);
        }
        for (uint32_t sid : pvw_stream_ids) {
            const uint32_t slot = lv_tally_arb_slot_for_stream(g_tally_arb_shm.view, sid);
            if (slot < LV_TALLY_MAX_STREAMS) arb_tallies[slot] = uint8_t(LV_TALLY_PREVIEW);
        }
        for (int s : pgm_slots) {
            if (s >= 0 && s < int(LV_TALLY_MAX_STREAMS)) arb_tallies[s] = uint8_t(LV_TALLY_PROGRAM);
        }
        for (uint32_t sid : pgm_stream_ids) {
            const uint32_t slot = lv_tally_arb_slot_for_stream(g_tally_arb_shm.view, sid);
            if (slot < LV_TALLY_MAX_STREAMS) arb_tallies[slot] = uint8_t(LV_TALLY_PROGRAM);
        }
        const uint64_t now_ns = lv_diag_mono_ns();
        lv_tally_arb_write_controller(g_tally_arb_shm.view, LV_TALLY_CTRL_OBS, g_tally_arb_epoch++,
                                      now_ns, static_cast<uint32_t>(lv_diag_get_pid()), arb_tallies);
        if (!only_if_changed) {
            lv_diag_record(active_scene_id, LV_DIAG_DOM_TALLY, LV_DIAG_EVT_TALLY_CHANGE,
                           static_cast<int64_t>(pgm_slots.size()),
                           static_cast<int64_t>(pvw_slots.size()));
            lv_diag_counter_add(LV_DIAG_CTR_TALLY_CHANGES, 1ULL);
        }
    }

    // Always synchronize ULLC zero-copy D3D11 sources directly with Local\LanVidTdmaTable + QoS2 CS6 C(t),
    // independent of the legacy :5008 Intercom server.
    sync_ullc_sources_tally(pgm_ullc, pvw_ullc);
    sync_lanvid_unified_sources_tally(pgm_ullc, pvw_ullc);

    const auto cfg = backend.settings().tally_intercom;
    if (!cfg.enabled || !cfg.auto_sync_obs_tally) return;
    if (!backend.intercom_live_state().server_running) return;

    backend.set_program_slot(!pgm_slots.empty() ? *pgm_slots.begin() : -1);
    backend.set_preview_slot(!pvw_slots.empty() ? *pvw_slots.begin() : -1);

    std::map<uint32_t, TallyCameraState> existing_by_id;
    for (const auto& tc : backend.tally_cameras()) {
        existing_by_id[tc.camera_id] = tc;
    }

    for (const auto& s : cam_slots) {
        if (s.camera_id == 0) continue;
        TallyState ts = TallyState::Standby;
        // Only send red Program / green Preview tally when this slot is actively streaming video
        // (avoids lighting up red ON AIR on intercom-only or stopped cameras).
        if (s.streaming) {
            if (pgm_slots.count(s.index) > 0) ts = TallyState::Program;
            else if (pvw_slots.count(s.index) > 0) ts = TallyState::Preview;
        }

        bool rec_trigger = false;
        bool manual_override = false;
        bool need_send = !only_if_changed;
        auto it = existing_by_id.find(s.camera_id);
        if (it != existing_by_id.end()) {
            manual_override = it->second.manual_override;
            rec_trigger = it->second.rec_trigger;
            if (it->second.tally_state != ts || (ts != TallyState::Standby && it->second.tally_tx_count == 0)) {
                need_send = true;
            }
        } else {
            need_send = true;
        }
        if (manual_override || !need_send) continue;

        backend.set_camera_tally(s.camera_id, ts, s.label, rec_trigger, cfg.high_bright_default, false);
    }
}

void on_frontend_event(enum obs_frontend_event event, void* /*private_data*/) {
    switch (event) {
        case OBS_FRONTEND_EVENT_SCENE_CHANGED:
        case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
        case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
        case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
        case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
        case OBS_FRONTEND_EVENT_FINISHED_LOADING:
        case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
            sync_obs_tally_now(false);
            if (g_on_preview_changed) g_on_preview_changed();
            break;

        case OBS_FRONTEND_EVENT_RECORDING_STARTED:
            if (global_backend().settings().iso.sync_with_obs_recording) {
                global_backend().start_iso_all(global_backend().settings().iso);
            }
            break;

        case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
            if (global_backend().settings().iso.sync_with_obs_recording &&
                global_backend().iso_videobus_state().recording_any) {
                global_backend().stop_iso_all();
            }
            break;

        case OBS_FRONTEND_EVENT_THEME_CHANGED:
            if (g_on_theme) g_on_theme(obs_frontend_is_theme_dark());
            break;

        case OBS_FRONTEND_EVENT_EXIT:
            if (g_tally_sync_timer) {
                g_tally_sync_timer->stop();
                g_tally_sync_timer->deleteLater();
                g_tally_sync_timer.clear();
            }
            if (g_on_exit) g_on_exit();
            break;

        default:
            break;
    }
}

}  // namespace

void init_frontend_bridge(std::function<void(bool dark)> on_theme_changed,
                          std::function<void()> on_preview_changed,
                          std::function<void()> on_exit) {
    g_on_theme = std::move(on_theme_changed);
    g_on_preview_changed = std::move(on_preview_changed);
    g_on_exit = std::move(on_exit);
    obs_frontend_add_event_callback(on_frontend_event, nullptr);

    // Lightweight 200 ms reconciliation timer on OBS UI thread (7.5x safety margin inside 1500 ms LV_TALLY_STALE_TIMEOUT_NS):
    // automatically sends PGM/PVW Tally when a camera connects AFTER OBS is already on a scene,
    // or when the user toggles a source's visibility eye icon or slot assignment!
    if (auto* main_win = static_cast<QMainWindow*>(obs_frontend_get_main_window())) {
        QMetaObject::invokeMethod(main_win, [main_win]() {
            if (!g_tally_sync_timer) {
                g_tally_sync_timer = new QTimer(main_win);
                g_tally_sync_timer->setInterval(200);
                QObject::connect(g_tally_sync_timer, &QTimer::timeout, []() { sync_obs_tally_now(true); });
                g_tally_sync_timer->start();
            }
            sync_obs_tally_now(false);
        }, Qt::QueuedConnection);
    }
}

void shutdown_frontend_bridge() {
    obs_frontend_remove_event_callback(on_frontend_event, nullptr);
    if (g_tally_sync_timer) {
        g_tally_sync_timer->stop();
        delete g_tally_sync_timer;
        g_tally_sync_timer.clear();
    }
    g_on_theme = nullptr;
    g_on_preview_changed = nullptr;
    g_on_exit = nullptr;
    g_afv_shm.close();
    lv_tally_arb_close(&g_tally_arb_shm);
}

bool add_multicam_slot_to_current_obs_scene(uint32_t slot_index, const std::string& source_name) {
    obs_source_t* cur_scene_src = obs_frontend_get_current_scene();
    if (!cur_scene_src) return false;
    obs_scene_t* scene = obs_scene_from_source(cur_scene_src);
    if (!scene) {
        obs_source_release(cur_scene_src);
        return false;
    }

    obs_data_t* settings = obs_data_create();
    obs_data_set_int(settings, "receive_mode", 0);
    obs_data_set_int(settings, "multicam_slot", int(slot_index));
    obs_data_set_bool(settings, "auto_tally", true);

    obs_source_t* src = obs_source_create("lanvid_source", source_name.c_str(), settings, nullptr);
    obs_data_release(settings);
    if (!src) {
        obs_source_release(cur_scene_src);
        return false;
    }

    obs_scene_add(scene, src);
    obs_source_release(src);
    obs_source_release(cur_scene_src);
    sync_obs_tally_now(false);
    return true;
}

}  // namespace obs_lanvid::obs_integration
