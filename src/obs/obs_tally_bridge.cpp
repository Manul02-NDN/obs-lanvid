#include "obs/obs_tally_bridge.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <cstring>
#include <map>
#include <set>

#include "core/lanvid_backend.hpp"
#include "obs/lanvid_source.hpp"
#include "obs/lanvid_ullc_source.hpp"

namespace obs_lanvid::obs_integration {

namespace {

std::function<void(bool)> g_on_theme;
std::function<void()> g_on_preview_changed;
std::function<void()> g_on_exit;
QPointer<QTimer> g_tally_sync_timer;

struct CollectContext {
    std::set<int>* out_slots = nullptr;
    std::set<obs_source_t*>* out_ullc_sources = nullptr;
    std::set<obs_scene_t*>* visited = nullptr;
    int auto_slot_index = 0;
};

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
    }
    return true;
}

void collect_lanvid_slots_in_scene_impl(obs_scene_t* scene, CollectContext& ctx) {
    if (!scene || !ctx.visited || !ctx.visited->insert(scene).second) return;
    obs_scene_enum_items(scene, collect_scene_item_cb, &ctx);
}

void collect_lanvid_slots_in_scene(obs_source_t* scene_src, std::set<int>& out_slots,
                                   std::set<obs_source_t*>& out_ullc_sources, int auto_slot_index) {
    if (!scene_src) return;
    obs_scene_t* scene = obs_scene_from_source(scene_src);
    if (!scene) return;
    std::set<obs_scene_t*> visited;
    CollectContext ctx{&out_slots, &out_ullc_sources, &visited, auto_slot_index};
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
    std::set<obs_source_t*> pgm_ullc;
    std::set<obs_source_t*> pvw_ullc;

    if (obs_source_t* pgm = obs_frontend_get_current_scene()) {
        collect_lanvid_slots_in_scene(pgm, pgm_slots, pgm_ullc, first_streaming_slot);
        obs_source_release(pgm);
    }
    if (obs_frontend_preview_program_mode_active()) {
        if (obs_source_t* pvw = obs_frontend_get_current_preview_scene()) {
            collect_lanvid_slots_in_scene(pvw, pvw_slots, pvw_ullc, first_streaming_slot);
            obs_source_release(pvw);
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

    // Lightweight 500 ms reconciliation timer on OBS UI thread:
    // automatically sends PGM/PVW Tally when a camera connects AFTER OBS is already on a scene,
    // or when the user toggles a source's visibility eye icon or slot assignment!
    if (auto* main_win = static_cast<QMainWindow*>(obs_frontend_get_main_window())) {
        QMetaObject::invokeMethod(main_win, [main_win]() {
            if (!g_tally_sync_timer) {
                g_tally_sync_timer = new QTimer(main_win);
                g_tally_sync_timer->setInterval(500);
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
