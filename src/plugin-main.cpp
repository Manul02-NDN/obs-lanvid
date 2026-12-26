// obs-lanvid: Cross-platform OBS Studio plugin for the LanVid Video Protocol (v3.0.0).
// Registers:
//   - Source: LanVid Source (Multi-Cam Hub Slot :5006 + Direct UDP Receiver :5000, video + 2ch stereo audio)
//   - Output: OBS Program & Preview live TX bridge (zero-copy NV12/I420/BGRA + 48 kHz stereo audio)
//   - Filter: LanVid Dedicated Output (per-source/scene GPU readback TX)
//   - Tool:   Tools -> LanVid Control Center (Qt 6 non-modal studio window)
//   - Dock:   Docks -> LanVid Live Panel (compact broadcast panel)
//   - Hotkeys: Intercom PTT, Intercom All-Call, Toggle Main TX, Toggle ISO REC, Force IDR

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <memory>

#include "core/lanvid_backend.hpp"
#include "core/lanvid_i18n.hpp"
#ifdef OBS_LANVID_HAS_SDK
#include "core/sdk_backend.hpp"
#endif
#include "cfx_obs/obs_cfx_filter.hpp"
#include "obs/lanvid_filter.hpp"
#include "obs/lanvid_output.hpp"
#include "obs/lanvid_source.hpp"
#include "obs/lanvid_studio_audio_source.hpp"
#include "obs/lanvid_ullc_source.hpp"
#include "obs/obs_tally_bridge.hpp"
#include "ui/control_center_dialog.hpp"
#include "ui/dock/live_dock_widget.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-lanvid", "en-US")

namespace {

QPointer<obs_lanvid::ui::ControlCenterDialog> g_control_center;
QPointer<obs_lanvid::ui::LiveDockWidget> g_live_dock;
std::unique_ptr<obs_lanvid::obs_integration::ObsOutputBridge> g_output_bridge;

obs_hotkey_id g_hk_ptt = OBS_INVALID_HOTKEY_ID;
obs_hotkey_id g_hk_all_call = OBS_INVALID_HOTKEY_ID;
obs_hotkey_id g_hk_toggle_tx = OBS_INVALID_HOTKEY_ID;
obs_hotkey_id g_hk_toggle_iso = OBS_INVALID_HOTKEY_ID;
obs_hotkey_id g_hk_force_idr = OBS_INVALID_HOTKEY_ID;

void open_control_center_ui() {
    auto* main_win = static_cast<QMainWindow*>(obs_frontend_get_main_window());
    if (!main_win) return;
    QMetaObject::invokeMethod(main_win, [main_win]() {
        if (!g_control_center) {
            g_control_center = new obs_lanvid::ui::ControlCenterDialog(
                obs_lanvid::global_backend(), obs_frontend_is_theme_dark(), main_win);
        }
        g_control_center->show();
        g_control_center->raise();
        g_control_center->activateWindow();
    }, Qt::QueuedConnection);
}

void open_qr_modal_ui() {
    auto* main_win = static_cast<QMainWindow*>(obs_frontend_get_main_window());
    if (!main_win) return;
    QMetaObject::invokeMethod(main_win, [main_win]() {
        if (!g_control_center) {
            g_control_center = new obs_lanvid::ui::ControlCenterDialog(
                obs_lanvid::global_backend(), obs_frontend_is_theme_dark(), main_win);
        }
        g_control_center->showQrModal();
    }, Qt::QueuedConnection);
}

void on_tools_menu_clicked(void* /*private_data*/) {
    open_control_center_ui();
}

void on_hk_ptt(void* /*data*/, obs_hotkey_id /*id*/, obs_hotkey_t* /*key*/, bool pressed) {
    auto& b = obs_lanvid::global_backend();
    const auto cfg = b.settings().tally_intercom;
    b.set_director_intercom_state(pressed, cfg.latch_mode, cfg.all_call, cfg.listen_muted,
                                  cfg.rx_gain, cfg.sidetone_gain);
}

void on_hk_all_call(void* /*data*/, obs_hotkey_id /*id*/, obs_hotkey_t* /*key*/, bool pressed) {
    if (!pressed) return;
    auto& b = obs_lanvid::global_backend();
    const auto cfg = b.settings().tally_intercom;
    b.set_director_intercom_state(cfg.talk_active, cfg.latch_mode, !cfg.all_call, cfg.listen_muted,
                                  cfg.rx_gain, cfg.sidetone_gain);
}

void on_hk_toggle_tx(void* /*data*/, obs_hotkey_id /*id*/, obs_hotkey_t* /*key*/, bool pressed) {
    if (!pressed) return;
    auto& b = obs_lanvid::global_backend();
    if (b.is_sender_running(false)) b.stop_sender(false);
    else b.start_sender(false, b.settings().main_output);
}

void on_hk_toggle_iso(void* /*data*/, obs_hotkey_id /*id*/, obs_hotkey_t* /*key*/, bool pressed) {
    if (!pressed) return;
    auto& b = obs_lanvid::global_backend();
    if (b.iso_videobus_state().recording_any) b.stop_iso_all();
    else b.start_iso_all(b.settings().iso);
}

void on_hk_force_idr(void* /*data*/, obs_hotkey_id /*id*/, obs_hotkey_t* /*key*/, bool pressed) {
    if (!pressed) return;
    auto& b = obs_lanvid::global_backend();
    const auto cam_slots = b.multicam_slots();
    for (const auto& s : cam_slots) {
        if (s.streaming) b.force_slot_idr(uint32_t(s.index));
    }
    if (b.is_sender_running(false)) b.force_sender_keyframe(false);
    if (b.is_sender_running(true)) b.force_sender_keyframe(true);
}

void on_obs_save_load(obs_data_t* save_data, bool saving, void* /*private_data*/) {
    auto save_hk = [&](const char* key, obs_hotkey_id id) {
        if (id == OBS_INVALID_HOTKEY_ID) return;
        if (saving) {
            obs_data_array_t* arr = obs_hotkey_save(id);
            obs_data_set_array(save_data, key, arr);
            obs_data_array_release(arr);
        } else {
            obs_data_array_t* arr = obs_data_get_array(save_data, key);
            obs_hotkey_load(id, arr);
            obs_data_array_release(arr);
        }
    };
    save_hk("obs_lanvid_hk_ptt", g_hk_ptt);
    save_hk("obs_lanvid_hk_all_call", g_hk_all_call);
    save_hk("obs_lanvid_hk_toggle_tx", g_hk_toggle_tx);
    save_hk("obs_lanvid_hk_toggle_iso", g_hk_toggle_iso);
    save_hk("obs_lanvid_hk_force_idr", g_hk_force_idr);
}

}  // namespace

MODULE_EXPORT const char* obs_module_description(void) {
    return "LanVid Video Protocol v" OBS_LANVID_VERSION
           " — Ultra-low-latency LAN Video & Stereo Audio Source, Output, Multi-Cam, Tally/Intercom & ISO Studio Control";
}

MODULE_EXPORT bool obs_module_load(void) {
    if (const char* loc = obs_get_locale()) {
        obs_lanvid::set_obs_detected_locale(loc);
    }

#ifdef OBS_LANVID_HAS_SDK
    obs_lanvid::set_global_backend(std::make_shared<obs_lanvid::SdkLanVidBackend>());
#endif

    auto& backend = obs_lanvid::global_backend();
    g_output_bridge = std::make_unique<obs_lanvid::obs_integration::ObsOutputBridge>();

    backend.set_add_source_callback([](uint32_t slot, const std::string& name) {
        return obs_lanvid::obs_integration::add_multicam_slot_to_current_obs_scene(slot, name);
    });
    backend.set_sender_lifecycle_callback(
        [](bool is_preview, bool running, const obs_lanvid::SenderChannelConfig& cfg) {
            if (g_output_bridge) g_output_bridge->on_sender_lifecycle(is_preview, running, cfg);
        });

    obs_lanvid::obs_integration::set_open_control_center_callback(open_control_center_ui);
    obs_lanvid::obs_integration::register_lanvid_source();
    obs_lanvid::obs_integration::register_lanvid_studio_audio_source();
    obs_lanvid::obs_integration::register_lanvid_ullc_source();
    obs_lanvid::obs_integration::register_lanvid_filter();
    obs_lanvid::obs_integration::register_obs_cfx_filter();

    // Tools menu item -> LanVid Control Center
    obs_frontend_add_tools_menu_item(obs_module_text("LanVid.ToolsMenu"), on_tools_menu_clicked, nullptr);

    // Compact Broadcast Dock -> LanVid Live Panel
    if (auto* main_win = static_cast<QMainWindow*>(obs_frontend_get_main_window())) {
        g_live_dock = new obs_lanvid::ui::LiveDockWidget(backend, main_win);
        g_live_dock->applyTheme(obs_frontend_is_theme_dark());
        QObject::connect(g_live_dock, &obs_lanvid::ui::LiveDockWidget::openControlCenterRequested,
                         []() { open_control_center_ui(); });
        QObject::connect(g_live_dock, &obs_lanvid::ui::LiveDockWidget::openQrRequested,
                         []() { open_qr_modal_ui(); });
        obs_frontend_add_dock_by_id("obs_lanvid_live_dock", obs_module_text("LanVid.DockTitle"), g_live_dock);
    }

    // OBS Hotkeys
    g_hk_ptt = obs_hotkey_register_frontend("obs_lanvid.intercom_ptt",
                                            obs_module_text("LanVid.Hotkey.IntercomPtt"), on_hk_ptt, nullptr);
    g_hk_all_call = obs_hotkey_register_frontend("obs_lanvid.intercom_all_call",
                                                 obs_module_text("LanVid.Hotkey.IntercomAllCall"), on_hk_all_call, nullptr);
    g_hk_toggle_tx = obs_hotkey_register_frontend("obs_lanvid.toggle_main_tx",
                                                  obs_module_text("LanVid.Hotkey.ToggleMainOutput"), on_hk_toggle_tx, nullptr);
    g_hk_toggle_iso = obs_hotkey_register_frontend("obs_lanvid.toggle_iso_rec",
                                                   obs_module_text("LanVid.Hotkey.ToggleIsoRec"), on_hk_toggle_iso, nullptr);
    g_hk_force_idr = obs_hotkey_register_frontend("obs_lanvid.force_all_idr",
                                                  obs_module_text("LanVid.Hotkey.ForceAllIdr"), on_hk_force_idr, nullptr);
    obs_frontend_add_save_callback(on_obs_save_load, nullptr);

    obs_lanvid::obs_integration::init_frontend_bridge(
        [](bool dark) {
            if (g_control_center) g_control_center->setDarkTheme(dark);
            if (g_live_dock) g_live_dock->applyTheme(dark);
        },
        []() {
            if (g_output_bridge) g_output_bridge->on_preview_scene_changed();
        },
        []() {
            if (g_output_bridge) g_output_bridge->stop_all();
            if (g_control_center) {
                g_control_center->close();
                g_control_center.clear();
            }
        });

    const auto diag = backend.runtime_diagnostics();
    blog(LOG_INFO, "[obs-lanvid] Loaded v%s (backend=%s, SDK v%s, ULLC=KMT-sRGB-v12.2, hub=%s :%u, tally=%s :%u)",
         OBS_LANVID_VERSION,
         backend.is_live_sdk() ? "LanVidSDK LIVE" : "UI Preview Mock",
         diag.sdk_version.c_str(),
         backend.is_multicam_running() ? "ON" : "FAILED",
         backend.settings().multicam.base_port,
         backend.intercom_live_state().server_running ? "ON" : "BUSY/OFF",
         backend.settings().tally_intercom.bind_port);
    if (!backend.is_multicam_running()) {
        blog(LOG_WARNING, "[obs-lanvid] Multi-Cam Hub could not bind UDP :%u (port already in use?)",
             backend.settings().multicam.base_port);
    }
    if (backend.settings().tally_intercom.enabled && !backend.intercom_live_state().server_running) {
        blog(LOG_WARNING,
             "[obs-lanvid] Tally/Intercom server could not bind UDP :%u — another app (e.g. LanVid Intercom) is using this port; auto-retrying every 2 s.",
             backend.settings().tally_intercom.bind_port);
    }
    return true;
}

MODULE_EXPORT void obs_module_unload(void) {
    obs_lanvid::obs_integration::shutdown_frontend_bridge();
    obs_frontend_remove_save_callback(on_obs_save_load, nullptr);
    if (g_output_bridge) {
        g_output_bridge->stop_all();
        g_output_bridge.reset();
    }
    if (g_hk_ptt != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(g_hk_ptt);
    if (g_hk_all_call != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(g_hk_all_call);
    if (g_hk_toggle_tx != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(g_hk_toggle_tx);
    if (g_hk_toggle_iso != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(g_hk_toggle_iso);
    if (g_hk_force_idr != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(g_hk_force_idr);
    obs_frontend_remove_dock("obs_lanvid_live_dock");
    if (g_control_center) {
        delete g_control_center;
        g_control_center.clear();
    }
    obs_lanvid::set_global_backend(nullptr);
    blog(LOG_INFO, "[obs-lanvid] Unloaded.");
}
