#include "ui/control_center_dialog.hpp"

#include <algorithm>
#include <QApplication>
#include <QClipboard>
#include <QFrame>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QTimer>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"
#include "ui/pages/camera_control_page.hpp"
#include "ui/pages/dashboard_network_page.hpp"
#include "ui/pages/iso_videobus_page.hpp"
#include "ui/pages/multicam_page.hpp"
#include "ui/pages/sender_output_page.hpp"
#include "ui/pages/tally_intercom_page.hpp"
#include "ui/pages/telemetry_system_page.hpp"
#include "ui/theme/lanvid_theme.hpp"
#include "ui/theme/qr_widget.hpp"

namespace obs_lanvid::ui {

ControlCenterDialog::ControlCenterDialog(ILanVidBackend& backend, bool dark_theme, QWidget* parent)
    : QDialog(parent), backend_(backend), dark_theme_(dark_theme) {
    setObjectName("LanVidRoot");
    setWindowTitle(L("LanVid — Центр керування OBS Studio", "LanVid — OBS Studio Control Center"));
    resize(1160, 760);
    setMinimumSize(940, 620);

    cfx_preview_chain_ = std::make_unique<obs_lanvid::cfx::ObsCfxFilterChain>(0u, 48000u);
    cfx_preview_chain_->set_slot_plugin(0u, "VoicePure-RXLive");
    cfx_preview_chain_->set_slot_plugin(1u, "SplitEsser-BreathControl");
    cfx_preview_chain_->set_slot_plugin(2u, "CompStress-VCAPro");
    cfx_preview_chain_->set_slot_plugin(3u, "TruePeak-MaximizerIRC5");
    cfx_preview_editor_ = std::make_unique<obs_lanvid::cfx::ObsCfxEditorWindow>(*cfx_preview_chain_);

    buildUi();
    setDarkTheme(dark_theme_);

    timer_ = new QTimer(this);
    timer_->setInterval(250);
    connect(timer_, &QTimer::timeout, this, [this]() {
        backend_.tick();
        refreshAll();
    });
    timer_->start();
}

ControlCenterDialog::~ControlCenterDialog() {
    if (cfx_preview_editor_) cfx_preview_editor_->close();
}

void ControlCenterDialog::openCfxEditor() {
    if (cfx_preview_editor_) {
        cfx_preview_editor_->open(true);
    }
}

void ControlCenterDialog::buildUi() {
    if (layout()) {
        while (auto* item = layout()->takeAt(0)) {
            // deleteLater: the language combo that triggered the rebuild is still on the call stack.
            if (auto* w = item->widget()) {
                w->hide();
                w->deleteLater();
            }
            delete item;
        }
        delete layout();
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- Top Studio Header ----
    auto* header = new QFrame(this);
    header->setObjectName("LanVidHeader");
    auto* hlay = new QHBoxLayout(header);
    hlay->setContentsMargins(16, 10, 16, 10);
    hlay->setSpacing(10);

    auto* brand = new QLabel("● LanVid", header);
    brand->setStyleSheet("font-size: 16px; font-weight: 800; color: #3b82f6;");
    auto* proto_badge = make_badge(QString("v%1 · LVSP v1").arg(OBS_LANVID_VERSION), "info", header);
    hub_status_badge_ = make_badge("ACTIVE", "ok", header);

    preset_combo_ = new QComboBox(header);
    preset_combo_->addItem(L("Пресет: Обрати сценарій...", "Preset: Choose workflow..."), -1);
    preset_combo_->addItem(L("Ultra-Low-Latency LAN (LVC DCT <2 мс)", "Ultra-Low-Latency LAN (LVC DCT <2 ms)"),
                           int(WorkflowPreset::UltraLowLatencyLanDct));
    preset_combo_->addItem(L("Wi-Fi Broadcast (H.264 + FEC 6 + Adaptive)", "Wi-Fi Broadcast (H.264 + FEC 6 + Adaptive)"),
                           int(WorkflowPreset::WifiBroadcastH264));
    preset_combo_->addItem(L("4K Studio Ethernet (HEVC + Fixed 33 мс)", "4K Studio Ethernet (HEVC + Fixed 33 ms)"),
                           int(WorkflowPreset::Studio4kEthernetHevc));

    auto* cfx_btn = new QPushButton(L("ChronoFX (.cfx)", "ChronoFX (.cfx)"), header);
    auto* qr_btn = new QPushButton(L("QR-підключення", "QR Pairing"), header);
    qr_btn->setProperty("btn", "primary");

    lang_combo_ = new QComboBox(header);
    lang_combo_->addItem("UA", "uk-UA");
    lang_combo_->addItem("EN", "en-US");
    lang_combo_->setCurrentIndex(is_ukrainian() ? 0 : 1);
    lang_combo_->setFixedWidth(64);

    theme_btn_ = new QPushButton(dark_theme_ ? L("Світла", "Light") : L("Темна", "Dark"), header);

    hlay->addWidget(brand);
    hlay->addWidget(proto_badge);
    hlay->addWidget(hub_status_badge_);
    hlay->addStretch();
    hlay->addWidget(preset_combo_);
    hlay->addWidget(cfx_btn);
    hlay->addWidget(qr_btn);
    hlay->addWidget(lang_combo_);
    hlay->addWidget(theme_btn_);
    root->addWidget(header);

    // ---- Body: Left Sidebar + Stacked Pages ----
    auto* body = new QHBoxLayout();
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);

    auto* sidebar = new QFrame(this);
    sidebar->setObjectName("LanVidSidebar");
    sidebar->setFixedWidth(228);
    auto* slay = new QVBoxLayout(sidebar);
    slay->setContentsMargins(10, 12, 10, 12);
    slay->setSpacing(4);

    const QString nav_labels[7] = {
        L("1. Огляд і Мережа", "1. Overview && Network"),
        L("2. Камери (Multi-Cam)", "2. Cameras (Multi-Cam)"),
        L("3. Керування камерою", "3. Camera Control"),
        L("4. Вихід (Sender / TX)", "4. Output (Sender / TX)"),
        L("5. Tally та Інтерком", "5. Tally && Intercom"),
        L("6. ISO і VideoBus", "6. ISO && VideoBus"),
        L("7. Телеметрія і Система", "7. Telemetry && System")
    };
    for (int i = 0; i < 7; ++i) {
        nav_btns_[size_t(i)] = new QPushButton(nav_labels[i], sidebar);
        nav_btns_[size_t(i)]->setProperty("btn", "nav");
        nav_btns_[size_t(i)]->setCheckable(true);
        connect(nav_btns_[size_t(i)], &QPushButton::clicked, this, [this, i]() { selectPage(i); });
        slay->addWidget(nav_btns_[size_t(i)]);
    }
    slay->addStretch();

    auto* mode_note = new QLabel(
        L("Протокол: LanVid Video\n(відео + 2-кан. стереоаудіо)", "Protocol: LanVid Video\n(video + 2-ch stereo audio)"),
        sidebar);
    mode_note->setProperty("role", "muted");
    mode_note->setContentsMargins(8, 8, 8, 4);
    slay->addWidget(mode_note);

    body->addWidget(sidebar);

    stack_ = new QStackedWidget(this);
    page_dashboard_ = new DashboardNetworkPage(backend_, stack_);
    page_multicam_ = new MultiCamPage(backend_, stack_);
    page_cam_ctrl_ = new CameraControlPage(backend_, stack_);
    page_sender_ = new SenderOutputPage(backend_, stack_);
    page_tally_ = new TallyIntercomPage(backend_, stack_);
    page_iso_ = new IsoVideoBusPage(backend_, stack_);
    page_telemetry_ = new TelemetrySystemPage(backend_, stack_);

    stack_->addWidget(page_dashboard_);
    stack_->addWidget(page_multicam_);
    stack_->addWidget(page_cam_ctrl_);
    stack_->addWidget(page_sender_);
    stack_->addWidget(page_tally_);
    stack_->addWidget(page_iso_);
    stack_->addWidget(page_telemetry_);
    body->addWidget(stack_, 1);
    root->addLayout(body, 1);

    // ---- Compact Persistent Status Footer ----
    auto* footer = new QFrame(this);
    footer->setObjectName("LanVidFooter");
    auto* flay = new QHBoxLayout(footer);
    flay->setContentsMargins(16, 6, 16, 6);
    footer_lbl_ = new QLabel("", footer);
    flay->addWidget(footer_lbl_);
    flay->addStretch();
    root->addWidget(footer);

    // Cross-page & Header Signals
    connect(page_dashboard_, &DashboardNetworkPage::peerSelectedForTx, this,
            [this](const QString& ip, uint16_t port) {
                page_sender_->setMainDestination(ip, port);
                selectPage(3);
            });
    connect(page_multicam_, &MultiCamPage::openCameraControl, this, [this](uint32_t cam_id) {
        page_cam_ctrl_->selectCamera(cam_id);
        selectPage(2);
    });
    connect(page_telemetry_, &TelemetrySystemPage::settingsImportedOrReset, this, [this]() {
        page_dashboard_->loadFromSettings();
        page_multicam_->loadFromSettings();
        page_sender_->loadFromSettings();
        page_tally_->loadFromSettings();
        page_iso_->loadFromSettings();
        refreshAll();
    });

    connect(preset_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        const int val = preset_combo_->itemData(idx).toInt();
        if (val < 0) return;
        backend_.apply_workflow_preset(WorkflowPreset(val));
        page_multicam_->loadFromSettings();
        page_sender_->loadFromSettings();
        page_tally_->loadFromSettings();
        refreshAll();
        QSignalBlocker blk(preset_combo_);
        preset_combo_->setCurrentIndex(0);
    });

    connect(cfx_btn, &QPushButton::clicked, this, [this]() { openCfxEditor(); });
    connect(qr_btn, &QPushButton::clicked, this, [this]() { showQrModal(); });

    connect(lang_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        const std::string pref = lang_combo_->currentData().toString().toStdString();
        auto cfg = backend_.settings().network;
        cfg.ui_language = pref;
        backend_.set_network_config(cfg);
        // Defer: rebuilding synchronously would destroy lang_combo_ inside its own signal (use-after-free).
        QTimer::singleShot(0, this, [this]() { rebuildForLanguage(); });
    });

    connect(theme_btn_, &QPushButton::clicked, this, [this]() {
        setDarkTheme(!dark_theme_);
        theme_btn_->setText(dark_theme_ ? L("Світла", "Light") : L("Темна", "Dark"));
    });

    selectPage(current_page_);
    refreshAll();
}

void ControlCenterDialog::rebuildForLanguage() {
    setWindowTitle(L("LanVid — Центр керування OBS Studio", "LanVid — OBS Studio Control Center"));
    buildUi();
    setDarkTheme(dark_theme_);
}

void ControlCenterDialog::setDarkTheme(bool dark) {
    dark_theme_ = dark;
    setStyleSheet(build_studio_stylesheet(dark_theme_));
}

void ControlCenterDialog::selectPage(int index) {
    current_page_ = std::clamp(index, 0, 6);
    stack_->setCurrentIndex(current_page_);
    for (int i = 0; i < 7; ++i) {
        nav_btns_[size_t(i)]->setChecked(i == current_page_);
    }
    refreshAll();
}

void ControlCenterDialog::showQrModal() {
    QDialog dlg(this);
    dlg.setObjectName("LanVidRoot");
    dlg.setStyleSheet(build_studio_stylesheet(dark_theme_));
    dlg.setWindowTitle(L("QR-підключення LanVid Camera", "LanVid Camera QR Pairing"));
    dlg.setFixedWidth(360);

    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(20, 18, 20, 18);
    lay->setSpacing(12);

    auto* heading = new QLabel(L("Відскануйте у додатку LanVid Camera (iOS / Android)",
                                 "Scan in LanVid Camera app (iOS / Android)"), &dlg);
    heading->setProperty("role", "cardTitle");
    heading->setWordWrap(true);
    heading->setAlignment(Qt::AlignCenter);
    lay->addWidget(heading);

    auto* qr = new QrWidget(&dlg);
    qr->setFixedSize(220, 220);
    const QString uri = QString::fromStdString(backend_.build_connection_qr_uri());
    qr->setUri(uri);
    lay->addWidget(qr, 0, Qt::AlignHCenter);

    auto* uri_box = new QLineEdit(uri, &dlg);
    uri_box->setReadOnly(true);
    lay->addWidget(uri_box);

    auto* row = new QHBoxLayout();
    auto* copy_btn = new QPushButton(L("Копіювати URI", "Copy URI"), &dlg);
    copy_btn->setProperty("btn", "primary");
    auto* close_btn = new QPushButton(L("Закрити", "Close"), &dlg);
    row->addWidget(copy_btn);
    row->addStretch();
    row->addWidget(close_btn);
    lay->addLayout(row);

    connect(copy_btn, &QPushButton::clicked, &dlg, [uri]() {
        if (auto* cb = QApplication::clipboard()) cb->setText(uri);
    });
    connect(close_btn, &QPushButton::clicked, &dlg, &QDialog::accept);
    dlg.exec();
}

void ControlCenterDialog::refreshAll() {
    const auto s = backend_.settings();
    const auto cam_slots = backend_.multicam_slots();
    int online = 0;
    for (const auto& sl : cam_slots) {
        if (sl.streaming) ++online;
    }

    const bool hub_on = backend_.is_multicam_running();
    const bool tx_on = backend_.is_sender_running(false) || backend_.is_sender_running(true);
    const auto iso = backend_.iso_videobus_state();
    const auto ic = backend_.intercom_live_state();

    hub_status_badge_->setText(hub_on ? QString("HUB :%1 (%2/%3)")
                                            .arg(backend_.multicam_bound_port()).arg(online).arg(s.multicam.max_slots)
                                      : L("HUB ЗУПИНЕНО", "HUB STOPPED"));
    set_badge_role(hub_status_badge_, hub_on ? "ok" : "stby");

    nav_btns_[1]->setText(QString("%1  [%2/%3]")
                              .arg(L("2. Камери (Multi-Cam)", "2. Cameras (Multi-Cam)"))
                              .arg(online).arg(s.multicam.max_slots));
    nav_btns_[3]->setText(tx_on ? (L("4. Вихід (Sender / TX)", "4. Output (Sender / TX)") + "  ● LIVE")
                                : L("4. Вихід (Sender / TX)", "4. Output (Sender / TX)"));
    nav_btns_[5]->setText(iso.recording_any ? (L("6. ISO і VideoBus", "6. ISO && VideoBus") + "  ● REC")
                                            : L("6. ISO і VideoBus", "6. ISO && VideoBus"));

    // Refresh only visible page for low CPU overhead
    switch (current_page_) {
        case 0: page_dashboard_->refresh(); break;
        case 1: page_multicam_->refresh(); break;
        case 2: page_cam_ctrl_->refresh(); break;
        case 3: page_sender_->refresh(); break;
        case 4: page_tally_->refresh(); break;
        case 5: page_iso_->refresh(); break;
        case 6: page_telemetry_->refresh(); break;
        default: break;
    }

    double sum_mbps = 0.0, avg_p50 = 0.0;
    int active_n = 0;
    for (const auto& t : backend_.all_stream_telemetry()) {
        if (t.state == StreamState::Connected) {
            sum_mbps += t.bitrate_mbps;
            avg_p50 += t.latency_p50_ms;
            ++active_n;
        }
    }
    if (active_n > 0) avg_p50 /= double(active_n);

    const QString tally_status =
        ic.server_running
            ? QString(":%1 (ON)").arg(ic.bound_port)
            : (s.tally_intercom.enabled
                   ? QString(":%1 (%2)").arg(s.tally_intercom.bind_port).arg(L("ПОРТ ЗАЙНЯТИЙ!", "PORT BUSY!"))
                   : QString(":%1 (OFF)").arg(s.tally_intercom.bind_port));

    footer_lbl_->setText(
        QString("LanVid v%1 · %2 :%3 (%4 %5) · TX: %6 · Tally %7 · ISO: %8 · Σ %9 Mbps · P50: %10 ms")
            .arg(OBS_LANVID_VERSION)
            .arg(L("Хаб", "Hub"))
            .arg(backend_.multicam_bound_port())
            .arg(online)
            .arg(L("кам.", "cams"))
            .arg(tx_on ? "LIVE" : "OFF")
            .arg(tally_status)
            .arg(iso.recording_any ? QString::fromStdString(iso.session_timecode) : "IDLE")
            .arg(sum_mbps, 0, 'f', 1)
            .arg(avg_p50, 0, 'f', 1));
}

}  // namespace obs_lanvid::ui
