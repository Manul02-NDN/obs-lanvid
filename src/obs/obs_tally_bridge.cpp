#include "obs/obs_tally_bridge.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <cstring>
#include <set>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::obs_integration {

namespace {

std::function<void(bool)> g_on_theme;
std::function<void()> g_on_preview_changed;
std::function<void()> g_on_exit;

void collect_lanvid_slots_in_scene(obs_source_t* scene_src, std::set<int>& out_slots) {
    if (!scene_src) return;
    obs_scene_t* scene = obs_scene_from_source(scene_src);
    if (!scene) return;

    obs_scene_enum_items(
        scene,
        [](obs_scene_t*, obs_sceneitem_t* item, void* param) -> bool {
            if (!obs_sceneitem_visible(item)) return true;
            obs_source_t* src = obs_sceneitem_get_source(item);
            if (!src) return true;
            const char* id = obs_source_get_id(src);
            if (id && std::strcmp(id, "lanvid_source") == 0) {
                obs_data_t* st = obs_source_get_settings(src);
                if (st) {
                    if (obs_data_get_bool(st, "auto_tally") && obs_data_get_int(st, "receive_mode") == 0) {
                        const int slot = int(obs_data_get_int(st, "multicam_slot"));
                        if (slot >= 0) {
                            static_cast<std::set<int>*>(param)->insert(slot);
                        }
                    }
                    obs_data_release(st);
                }
            }
            return true;
        },
        &out_slots);
}

void sync_obs_tally_now() {
    const auto cfg = global_backend().settings().tally_intercom;
    if (!cfg.enabled || !cfg.auto_sync_obs_tally) return;

    std::set<int> pgm_slots;
    std::set<int> pvw_slots;

    if (obs_source_t* pgm = obs_frontend_get_current_scene()) {
        collect_lanvid_slots_in_scene(pgm, pgm_slots);
        obs_source_release(pgm);
    }
    if (obs_frontend_preview_program_mode_active()) {
        if (obs_source_t* pvw = obs_frontend_get_current_preview_scene()) {
            collect_lanvid_slots_in_scene(pvw, pvw_slots);
            obs_source_release(pvw);
        }
    }

    if (pgm_slots.empty() && pvw_slots.empty()) return;

    const auto slots = global_backend().multicam_slots();
    for (const auto& s : slots) {
        if (s.camera_id == 0) continue;
        TallyState ts = TallyState::Standby;
        if (pgm_slots.count(s.index) > 0) ts = TallyState::Program;
        else if (pvw_slots.count(s.index) > 0) ts = TallyState::Preview;
        global_backend().set_camera_tally(s.camera_id, ts, s.label, false, cfg.high_bright_default, false);
    }
}

void on_frontend_event(enum obs_frontend_event event, void* /*private_data*/) {
    switch (event) {
        case OBS_FRONTEND_EVENT_SCENE_CHANGED:
        case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
        case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
        case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
            sync_obs_tally_now();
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
}

void shutdown_frontend_bridge() {
    obs_frontend_remove_event_callback(on_frontend_event, nullptr);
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
    return true;
}

}  // namespace obs_lanvid::obs_integration
