// Standalone Qt6 UI Preview & Live Studio Launcher for obs-lanvid.
// Usage:
//   ./lanvid_obs_ui_preview                    -> interactive UI (Demo Mock mode by default)
//   ./lanvid_obs_ui_preview --live             -> live LanVid Video SDK v3.0.0 mode
//   ./lanvid_obs_ui_preview --screenshot-dir D -> renders all 7 pages + Dock to PNGs and exits

#include <QApplication>
#include <QDir>
#include <iostream>
#include <memory>

#include "core/lanvid_backend.hpp"
#include "core/lanvid_i18n.hpp"
#ifdef OBS_LANVID_HAS_SDK
#include "core/sdk_backend.hpp"
#endif
#include "ui/control_center_dialog.hpp"
#include "ui/dock/live_dock_widget.hpp"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("LanVid for OBS Studio — UI Preview");

    QString screenshot_dir;
    bool light_mode = false;
    bool live_sdk = false;
    std::string lang_override;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromUtf8(argv[i]);
        if (arg == "--screenshot-dir" && i + 1 < argc) {
            screenshot_dir = QString::fromUtf8(argv[++i]);
        } else if (arg == "--light") {
            light_mode = true;
        } else if (arg == "--live") {
            live_sdk = true;
        } else if (arg == "--en") {
            lang_override = "en-US";
        } else if (arg == "--uk") {
            lang_override = "uk-UA";
        }
    }

#ifdef OBS_LANVID_HAS_SDK
    if (live_sdk) {
        obs_lanvid::set_global_backend(std::make_shared<obs_lanvid::SdkLanVidBackend>());
    }
#else
    (void)live_sdk;
#endif

    auto& backend = obs_lanvid::global_backend();
    if (!lang_override.empty()) {
        obs_lanvid::set_language_preference(lang_override);
    }
    if (!backend.is_live_sdk()) {
        for (int i = 0; i < 20; ++i) backend.tick();
    }

    int rc = 0;
    {
        obs_lanvid::ui::ControlCenterDialog cc(backend, !light_mode);
        obs_lanvid::ui::LiveDockWidget dock(backend);
        dock.applyTheme(!light_mode);
        dock.setWindowTitle("LanVid Live Panel (OBS Dock)");
        dock.resize(300, 560);

        QObject::connect(&dock, &obs_lanvid::ui::LiveDockWidget::openControlCenterRequested, &cc, [&cc]() {
            cc.show();
            cc.raise();
            cc.activateWindow();
        });
        QObject::connect(&dock, &obs_lanvid::ui::LiveDockWidget::openQrRequested, &cc, [&cc]() {
            cc.showQrModal();
        });

        if (!screenshot_dir.isEmpty()) {
            QDir().mkpath(screenshot_dir);
            cc.resize(1200, 780);
            cc.show();
            dock.show();
            QApplication::processEvents();

            for (int page = 0; page < 7; ++page) {
                cc.selectPage(page);
                QApplication::processEvents();
                const QString file = QDir(screenshot_dir).filePath(QString("page_%1.png").arg(page + 1));
                cc.grab().save(file);
                std::cout << "Saved " << file.toStdString() << "\n";
            }
            const QString dock_file = QDir(screenshot_dir).filePath("live_dock.png");
            dock.grab().save(dock_file);
            std::cout << "Saved " << dock_file.toStdString() << "\n";
        } else {
            cc.show();
            dock.move(cc.x() + cc.width() + 16, cc.y());
            dock.show();
            rc = app.exec();
        }
    }
    obs_lanvid::set_global_backend(nullptr);
    return rc;
}
