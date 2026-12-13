#include "ui/pages/multicam_page.hpp"

#include <algorithm>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"
#include "ui/theme/lanvid_theme.hpp"

namespace obs_lanvid::ui {

MultiCamPage::MultiCamPage(ILanVidBackend& backend, QWidget* parent)
    : QWidget(parent), backend_(backend) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    content->setObjectName("LanVidPageContent");
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(18, 16, 18, 18);
    root->setSpacing(12);

    // Header
    auto* hdr_row = new QHBoxLayout();
    auto* title = new QLabel(L("Камери (Multi-Cam Хаб · до 16 слотів)", "Cameras (Multi-Cam Hub · up to 16 slots)"), content);
    title->setProperty("role", "pageTitle");
    hdr_row->addWidget(title);
    hdr_row->addStretch();

    view_cards_btn_ = new QPushButton(L("Картки", "Cards"), content);
    view_cards_btn_->setCheckable(true);
    view_cards_btn_->setChecked(true);
    view_table_btn_ = new QPushButton(L("Таблиця", "Table"), content);
    view_table_btn_->setCheckable(true);
    hdr_row->addWidget(view_cards_btn_);
    hdr_row->addWidget(view_table_btn_);
    root->addLayout(hdr_row);

    // Hub configuration strip
    auto* hub_card = make_card(content);
    auto* hub_lay = qobject_cast<QVBoxLayout*>(hub_card->layout());
    auto* bar1 = new QHBoxLayout();
    bar1->setSpacing(10);

    hub_toggle_btn_ = new QPushButton(L("Зупинити хаб", "Stop Hub"), hub_card);
    hub_toggle_btn_->setProperty("btn", "success");
    hub_port_badge_ = make_badge("UDP :5006", "ok", hub_card);
    port_mode_combo_ = new QComboBox(hub_card);
    port_mode_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    port_mode_combo_->setMinimumContentsLength(10);
    port_mode_combo_->addItem(L("Demux (:5006)", "Single Demux (:5006)"), 0);
    port_mode_combo_->addItem(L("Послідовні (+2·N)", "Sequential (+2·N)"), 1);

    base_port_spin_ = new QSpinBox(hub_card);
    base_port_spin_->setRange(1024, 65500);
    base_port_spin_->setPrefix("UDP :");

    max_slots_spin_ = new QSpinBox(hub_card);
    max_slots_spin_->setRange(1, 16);
    max_slots_spin_->setPrefix(L("Слотів: ", "Slots: "));

    auto_assign_chk_ = new QCheckBox(L("Автопризначення", "Auto-assign"), hub_card);

    bar1->addWidget(hub_toggle_btn_);
    bar1->addWidget(hub_port_badge_);
    bar1->addWidget(port_mode_combo_, 1);
    bar1->addWidget(base_port_spin_);
    bar1->addWidget(max_slots_spin_);
    bar1->addWidget(auto_assign_chk_);
    hub_lay->addLayout(bar1);
    root->addWidget(hub_card);

    // Multiview Grid OR Table View
    view_stack_ = new QStackedWidget(content);
    grid_host_ = new QWidget(view_stack_);
    grid_layout_ = new QGridLayout(grid_host_);
    grid_layout_->setContentsMargins(0, 0, 0, 0);
    grid_layout_->setSpacing(10);
    view_stack_->addWidget(grid_host_);

    table_ = new QTableWidget(0, 9, view_stack_);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->setVisible(false);
    table_->setMinimumHeight(220);
    table_->setHorizontalHeaderLabels({
        L("Слот", "Slot"), L("Назва", "Label"), L("Джерело / IP", "Source / IP"),
        L("Відео", "Video"), L("Кодек", "Codec"), L("Бітрейт", "Bitrate"),
        L("Затримка", "Latency"), L("Батарея / °C", "Bat / °C"), "Tally"
    });
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    view_stack_->addWidget(table_);
    root->addWidget(view_stack_);

    // Selected Slot Inspector (Playout Buffer, Audio, Concealment, Pin/Label)
    auto* insp_card = make_card(
        content,
        L("Інспектор вибраного слота · Буфер відтворення (VideoPlayoutBuffer) та декодування",
          "Selected Slot Inspector · VideoPlayoutBuffer & Decoding"));
    auto* insp_lay = qobject_cast<QVBoxLayout*>(insp_card->layout());

    auto* insp_top = new QHBoxLayout();
    insp_header_ = make_badge("CAM 1", "live", insp_card);
    auto* shot_btn = new QPushButton(L("Скріншот (PPM)", "Screenshot (PPM)"), insp_card);
    auto* release_btn = new QPushButton(L("Звільнити слот", "Release Slot"), insp_card);
    insp_top->addWidget(insp_header_);
    insp_top->addStretch();
    insp_top->addWidget(shot_btn);
    insp_top->addWidget(release_btn);
    insp_lay->addLayout(insp_top);

    auto* insp_cols = new QGridLayout();
    insp_cols->setHorizontalSpacing(18);
    insp_cols->setVerticalSpacing(10);

    // Col 1: Slot identity + Pin IP + Decode
    auto* col1 = new QFormLayout();
    col1->setSpacing(8);
    insp_label_ = new QLineEdit(insp_card);
    auto* pin_row = new QHBoxLayout();
    insp_pin_ip_ = new QLineEdit(insp_card);
    insp_pin_ip_->setPlaceholderText("198.51.100.10");
    auto* pin_btn = new QPushButton(L("Закріпити", "Pin"), insp_card);
    pin_btn->setProperty("compact", true);
    pin_row->addWidget(insp_pin_ip_, 1);
    pin_row->addWidget(pin_btn);

    auto* relay_row = new QHBoxLayout();
    insp_relay_edit_ = new QLineEdit(insp_card);
    insp_relay_edit_->setPlaceholderText("127.0.0.1:5008");
    insp_relay_edit_->setToolTip(
        L("Нульова перекодировка: ретрансляція сирого UDP-потоку камери в інші локальні/LAN застосунки (через кому)",
          "Zero-transcode raw UDP packet relay of this camera to other local/LAN apps (comma-separated ip:port)"));
    auto* relay_btn = new QPushButton(L("Релей", "Relay"), insp_card);
    relay_btn->setProperty("compact", true);
    relay_row->addWidget(insp_relay_edit_, 1);
    relay_row->addWidget(relay_btn);

    insp_pixfmt_ = new QComboBox(insp_card);
    insp_pixfmt_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    insp_pixfmt_->setMinimumContentsLength(10);
    insp_pixfmt_->addItem("BGRA8888 (macOS / Win)", int(PixelFormat::Bgra8888));
    insp_pixfmt_->addItem("RGBA8888 (Linux)", int(PixelFormat::Rgba8888));

    insp_conceal_ = new QComboBox(insp_card);
    insp_conceal_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    insp_conceal_->setMinimumContentsLength(10);
    insp_conceal_->addItem(L("Попередній кадр", "Previous Frame"), int(ConcealmentMode::PrevFrame));
    insp_conceal_->addItem(L("Сірий блок", "Gray Fill"), int(ConcealmentMode::Gray));

    insp_timeout_ms_ = new QDoubleSpinBox(insp_card);
    insp_timeout_ms_->setRange(5.0, 200.0);
    insp_timeout_ms_->setSuffix(" ms");

    insp_threads_ = new QSpinBox(insp_card);
    insp_threads_->setRange(0, 32);
    insp_threads_->setSpecialValueText(L("0 (Авто)", "0 (Auto)"));

    col1->addRow(L("Мітка слота:", "Slot Label:"), insp_label_);
    col1->addRow(L("Закріплений IP:", "Pinned IP:"), pin_row);
    col1->addRow(L("UDP Релей:", "UDP Relay:"), relay_row);
    // Pixel format / frame timeout / decode threads are not consumed by the Multi-Cam hub backend:
    // keep the values for settings round-trip but never show (or restart the hub for) dead controls.
    insp_pixfmt_->setVisible(false);
    insp_timeout_ms_->setVisible(false);
    insp_threads_->setVisible(false);
    col1->addRow(L("Маскування втрат:", "Concealment:"), insp_conceal_);

    // Col 2: VideoPlayoutBuffer & Stereo Audio
    auto* col2 = new QFormLayout();
    col2->setSpacing(8);
    insp_playout_mode_ = new QComboBox(insp_card);
    insp_playout_mode_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    insp_playout_mode_->setMinimumContentsLength(10);
    insp_playout_mode_->addItem(L("Фіксована затримка (Ethernet)", "Fixed Delay (Ethernet)"), 1);
    insp_playout_mode_->addItem(L("Адаптивний буфер (Wi-Fi)", "Adaptive Buffer (Wi-Fi)"), 0);

    auto* delay_row = new QHBoxLayout();
    insp_delay_slider_ = new QSlider(Qt::Horizontal, insp_card);
    insp_delay_slider_->setRange(5, 500);
    insp_delay_val_ = new QLabel("33 ms", insp_card);
    insp_delay_val_->setMinimumWidth(46);
    delay_row->addWidget(insp_delay_slider_, 1);
    delay_row->addWidget(insp_delay_val_);

    auto* preset_row = new QHBoxLayout();
    preset_row->setSpacing(4);
    for (int ms : {16, 33, 50, 100, 150, 250}) {
        auto* b = new QPushButton(QString("%1 ms").arg(ms), insp_card);
        b->setProperty("compact", true);
        connect(b, &QPushButton::clicked, this, [this, ms]() {
            insp_delay_slider_->setValue(ms);
        });
        preset_row->addWidget(b);
    }
    insp_playout_stats_ = new QLabel("Jitter: 0.0 ms · Drops: 0 · Holds: 0", insp_card);
    insp_playout_stats_->setProperty("role", "muted");

    insp_audio_ms_ = new QDoubleSpinBox(insp_card);
    insp_audio_ms_->setRange(5.0, 60.0);
    insp_audio_ms_->setSuffix(" ms");
    insp_audio_ms_->setDecimals(1);

    insp_audio_vol_ = new QSlider(Qt::Horizontal, insp_card);
    insp_audio_vol_->setRange(0, 150);
    insp_audio_vol_->setValue(100);

    col2->addRow(L("Режим Playout:", "Playout Mode:"), insp_playout_mode_);
    col2->addRow(L("Затримка (5–500 мс):", "Delay (5–500 ms):"), delay_row);
    col2->addRow(L("Швидкі пресети:", "Quick Presets:"), preset_row);
    col2->addRow(L("Стан буфера:", "Buffer Health:"), insp_playout_stats_);
    col2->addRow(L("Аудіо-буфер (5–60 мс):", "Audio Buffer (5–60 ms):"), insp_audio_ms_);
    col2->addRow(L("Гучність аудіо:", "Audio Volume:"), insp_audio_vol_);

    insp_cols->addLayout(col1, 0, 0);
    insp_cols->addLayout(col2, 0, 1);
    insp_cols->setColumnStretch(0, 1);
    insp_cols->setColumnStretch(1, 1);
    insp_lay->addLayout(insp_cols);
    root->addWidget(insp_card);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Connections
    connect(view_cards_btn_, &QPushButton::clicked, this, [this]() {
        view_cards_btn_->setChecked(true);
        view_table_btn_->setChecked(false);
        view_stack_->setCurrentIndex(0);
    });
    connect(view_table_btn_, &QPushButton::clicked, this, [this]() {
        view_cards_btn_->setChecked(false);
        view_table_btn_->setChecked(true);
        view_stack_->setCurrentIndex(1);
    });

    connect(hub_toggle_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.is_multicam_running()) {
            backend_.stop_multicam();
        } else {
            applyHubConfig();
        }
        refresh();
    });
    connect(port_mode_combo_, &QComboBox::currentIndexChanged, this, [this]() { applyHubConfig(); });
    connect(base_port_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { applyHubConfig(); });
    connect(max_slots_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { applyHubConfig(); });
    connect(auto_assign_chk_, &QCheckBox::toggled, this, [this]() { applyHubConfig(); });

    connect(table_, &QTableWidget::cellClicked, this, [this](int row, int) { selectSlot(row); });

    connect(insp_label_, &QLineEdit::editingFinished, this, [this]() {
        if (loading_) return;
        backend_.set_slot_label(uint32_t(selected_slot_), insp_label_->text().toStdString());
        refresh();
    });
    connect(pin_btn, &QPushButton::clicked, this, [this]() {
        backend_.pin_slot(uint32_t(selected_slot_), insp_pin_ip_->text().trimmed().toStdString());
        refresh();
    });
    connect(relay_btn, &QPushButton::clicked, this, [this]() {
        backend_.set_slot_relay(uint32_t(selected_slot_), insp_relay_edit_->text().trimmed().toStdString());
        insp_relay_edit_->setText(QString::fromStdString(backend_.slot_relay(uint32_t(selected_slot_))));
        refresh();
    });
    connect(release_btn, &QPushButton::clicked, this, [this]() {
        backend_.release_slot(uint32_t(selected_slot_));
        refresh();
    });
    connect(shot_btn, &QPushButton::clicked, this, [this]() {
        const QString def = QDir::home().filePath(QString("LanVid_CAM%1.ppm").arg(selected_slot_ + 1));
        const QString path = QFileDialog::getSaveFileName(this, L("Зберегти скріншот", "Save Screenshot"), def, "PPM (*.ppm)");
        if (!path.isEmpty()) backend_.save_slot_screenshot(uint32_t(selected_slot_), path.toStdString());
    });

    auto push_playout = [this]() {
        if (loading_) return;
        insp_delay_val_->setText(QString("%1 ms").arg(insp_delay_slider_->value()));
        backend_.set_slot_playout(uint32_t(selected_slot_), uint32_t(insp_delay_slider_->value()),
                                  insp_playout_mode_->currentData().toInt() != 0);
    };
    connect(insp_delay_slider_, &QSlider::valueChanged, this, push_playout);
    connect(insp_playout_mode_, &QComboBox::currentIndexChanged, this, push_playout);

    auto push_audio = [this]() {
        if (loading_) return;
        backend_.set_slot_audio(uint32_t(selected_slot_), insp_audio_ms_->value(),
                                float(insp_audio_vol_->value()) / 100.0f);
    };
    connect(insp_audio_ms_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, push_audio);
    connect(insp_audio_vol_, &QSlider::valueChanged, this, push_audio);

    connect(insp_conceal_, &QComboBox::currentIndexChanged, this, [this]() {
        if (loading_) return;
        backend_.set_slot_concealment(uint32_t(selected_slot_),
                                      ConcealmentMode(insp_conceal_->currentData().toInt()));
    });

    loadFromSettings();
    refresh();
}

void MultiCamPage::loadFromSettings() {
    loading_ = true;
    const auto cfg = backend_.settings().multicam;
    port_mode_combo_->setCurrentIndex(cfg.port_mode == MultiCamPortMode::SequentialPorts ? 1 : 0);
    base_port_spin_->setValue(cfg.base_port);
    max_slots_spin_->setValue(int(cfg.max_slots));
    auto_assign_chk_->setChecked(cfg.auto_assign);
    insp_pixfmt_->setCurrentIndex(cfg.output_format == PixelFormat::Rgba8888 ? 1 : 0);
    insp_timeout_ms_->setValue(cfg.default_frame_timeout_ms);
    insp_threads_->setValue(cfg.default_decode_threads);
    loading_ = false;
    rebuildGrid(cfg.max_slots);
    selectSlot(selected_slot_);
}

void MultiCamPage::applyHubConfig() {
    if (loading_) return;
    auto cfg = backend_.settings().multicam;
    cfg.port_mode = port_mode_combo_->currentData().toInt() == 1
                        ? MultiCamPortMode::SequentialPorts
                        : MultiCamPortMode::SingleDemux;
    cfg.base_port = uint16_t(base_port_spin_->value());
    cfg.max_slots = uint32_t(max_slots_spin_->value());
    cfg.auto_assign = auto_assign_chk_->isChecked();
    cfg.output_format = PixelFormat(insp_pixfmt_->currentData().toInt());
    cfg.default_frame_timeout_ms = insp_timeout_ms_->value();
    cfg.default_decode_threads = insp_threads_->value();
    backend_.start_multicam(cfg);
    rebuildGrid(cfg.max_slots);
    refresh();
}

void MultiCamPage::rebuildGrid(size_t count) {
    if (cards_.size() == count) return;
    for (auto& c : cards_) {
        grid_layout_->removeWidget(c.frame);
        delete c.frame;
    }
    cards_.clear();

    const int cols = 2;
    for (size_t i = 0; i < count; ++i) {
        SlotCardUi ui;
        ui.slot_index = uint32_t(i);
        ui.frame = make_card(grid_host_);
        ui.frame->setCursor(Qt::PointingHandCursor);
        ui.frame->installEventFilter(this);
        auto* lay = qobject_cast<QVBoxLayout*>(ui.frame->layout());
        lay->setSpacing(6);

        auto* top = new QHBoxLayout();
        ui.badge_cam = make_badge(QString("CAM %1").arg(i + 1), "info", ui.frame);
        ui.badge_tally = make_badge("STBY", "stby", ui.frame);
        top->addWidget(ui.badge_cam);
        top->addStretch();
        top->addWidget(ui.badge_tally);
        lay->addLayout(top);

        ui.title = new QLabel(QString("CAM %1").arg(i + 1), ui.frame);
        ui.title->setProperty("role", "cardTitle");
        ui.sub_ip = new QLabel(L("Очікування підключення...", "Waiting for camera..."), ui.frame);
        ui.sub_ip->setProperty("role", "muted");
        ui.tech_line = new QLabel("—", ui.frame);
        ui.health_line = new QLabel("", ui.frame);
        ui.health_line->setProperty("role", "muted");
        ui.vu = new VuMeterWidget(ui.frame);

        lay->addWidget(ui.title);
        lay->addWidget(ui.sub_ip);
        lay->addWidget(ui.tech_line);
        lay->addWidget(ui.health_line);
        lay->addWidget(ui.vu);

        auto* btns = new QHBoxLayout();
        btns->setSpacing(4);
        ui.add_obs_btn = new QPushButton(L("+ OBS", "+ OBS"), ui.frame);
        ui.add_obs_btn->setProperty("btn", "primary");
        ui.add_obs_btn->setProperty("compact", true);
        ui.pgm_btn = new QPushButton("PGM", ui.frame);
        ui.pgm_btn->setProperty("compact", true);
        ui.pvw_btn = new QPushButton("PVW", ui.frame);
        ui.pvw_btn->setProperty("compact", true);
        ui.idr_btn = new QPushButton("IDR", ui.frame);
        ui.idr_btn->setProperty("compact", true);
        ui.ctrl_btn = new QPushButton(L("Оптика", "Ctrl"), ui.frame);
        ui.ctrl_btn->setProperty("compact", true);
        btns->addWidget(ui.add_obs_btn);
        btns->addWidget(ui.pgm_btn);
        btns->addWidget(ui.pvw_btn);
        btns->addWidget(ui.idr_btn);
        btns->addWidget(ui.ctrl_btn);
        lay->addLayout(btns);

        const uint32_t idx = uint32_t(i);
        connect(ui.add_obs_btn, &QPushButton::clicked, this, [this, idx]() {
            const auto sl = backend_.multicam_slots();
            const std::string name = idx < sl.size() ? ("LanVid · " + sl[idx].label) : ("LanVid CAM " + std::to_string(idx + 1));
            backend_.request_add_obs_source(idx, name);
            selectSlot(int(idx));
        });
        connect(ui.pgm_btn, &QPushButton::clicked, this, [this, idx]() {
            backend_.set_program_slot(int(idx));
            selectSlot(int(idx));
            refresh();
        });
        connect(ui.pvw_btn, &QPushButton::clicked, this, [this, idx]() {
            backend_.set_preview_slot(int(idx));
            selectSlot(int(idx));
            refresh();
        });
        connect(ui.idr_btn, &QPushButton::clicked, this, [this, idx]() {
            backend_.force_slot_idr(idx);
            selectSlot(int(idx));
        });
        connect(ui.ctrl_btn, &QPushButton::clicked, this, [this, idx]() {
            selectSlot(int(idx));
            const auto sl = backend_.multicam_slots();
            if (idx < sl.size() && sl[idx].camera_id != 0) {
                emit openCameraControl(sl[idx].camera_id);
            }
        });

        grid_layout_->addWidget(ui.frame, int(i) / cols, int(i) % cols);
        cards_.push_back(ui);
    }
}

bool MultiCamPage::eventFilter(QObject* watched, QEvent* event) {
    if (event && event->type() == QEvent::MouseButtonPress) {
        for (const auto& c : cards_) {
            if (c.frame == watched) {
                selectSlot(int(c.slot_index));
                break;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void MultiCamPage::selectSlot(int slot_idx) {
    const auto sl = backend_.multicam_slots();
    if (sl.empty()) return;
    selected_slot_ = std::clamp(slot_idx, 0, int(sl.size()) - 1);
    populateInspector(sl[size_t(selected_slot_)]);
    refresh();
}

void MultiCamPage::populateInspector(const MultiCamSlotState& slot) {
    loading_ = true;
    insp_header_->setText(QString("Slot %1 · %2").arg(slot.index + 1).arg(QString::fromStdString(slot.label)));
    if (!insp_label_->hasFocus()) insp_label_->setText(QString::fromStdString(slot.label));
    if (!insp_pin_ip_->hasFocus()) insp_pin_ip_->setText(QString::fromStdString(slot.pinned_ip));
    if (!insp_relay_edit_->hasFocus()) insp_relay_edit_->setText(QString::fromStdString(slot.relay_targets));
    insp_playout_mode_->setCurrentIndex(slot.playout_fixed_mode ? 0 : 1);
    insp_delay_slider_->setValue(int(slot.playout_delay_ms));
    insp_delay_val_->setText(QString("%1 ms").arg(slot.playout_delay_ms));
    insp_audio_ms_->setValue(slot.audio_target_ms);
    insp_audio_vol_->setValue(int(slot.audio_volume * 100.0f));
    insp_conceal_->setCurrentIndex(slot.conceal_mode == ConcealmentMode::Gray ? 1 : 0);
    loading_ = false;
}

void MultiCamPage::refresh() {
    const bool running = backend_.is_multicam_running();
    const uint16_t bound_port = backend_.multicam_bound_port();
    const uint16_t cfg_port = backend_.settings().multicam.base_port;
    hub_toggle_btn_->setText(running ? L("Зупинити хаб", "Stop Hub") : L("Запустити хаб", "Start Hub"));
    hub_toggle_btn_->setProperty("btn", running ? "danger" : "success");
    hub_toggle_btn_->style()->unpolish(hub_toggle_btn_);
    hub_toggle_btn_->style()->polish(hub_toggle_btn_);

    if (!running) {
        hub_port_badge_->setText(L("Зупинено", "Stopped"));
        set_badge_role(hub_port_badge_, "stby");
    } else if (bound_port != cfg_port) {
        hub_port_badge_->setText(QString("AUTO :%1").arg(bound_port));
        set_badge_role(hub_port_badge_, "warn");
    } else {
        hub_port_badge_->setText(QString("UDP :%1").arg(bound_port));
        set_badge_role(hub_port_badge_, "ok");
    }

    const auto sl = backend_.multicam_slots();
    rebuildGrid(sl.size());

    table_->setRowCount(int(sl.size()));
    for (size_t i = 0; i < sl.size(); ++i) {
        const auto& s = sl[i];
        auto& c = cards_[i];

        const QString tally_str = s.tally == TallyState::Program ? "PGM"
                                  : (s.tally == TallyState::Preview ? "PVW" : "STBY");
        const QString tally_role = s.tally == TallyState::Program ? "pgm"
                                   : (s.tally == TallyState::Preview ? "pvw" : "stby");

        c.frame->setProperty("tally", s.tally == TallyState::Program ? "pgm"
                                      : (s.tally == TallyState::Preview ? "pvw" : ""));
        c.frame->setProperty("selected", int(i) == selected_slot_);
        c.frame->style()->unpolish(c.frame);
        c.frame->style()->polish(c.frame);

        c.badge_cam->setText(QString::fromStdString(s.assigned_cam_tag.empty()
                                                        ? ("CAM " + std::to_string(i + 1))
                                                        : s.assigned_cam_tag));
        c.badge_tally->setText(s.recording ? (tally_str + " · REC") : tally_str);
        set_badge_role(c.badge_tally, s.recording ? "rec" : tally_role);

        c.title->setText(QString::fromStdString(s.label));
        if (s.streaming && running) {
            c.sub_ip->setText(QString("%1 · %2:%3%4")
                                  .arg(QString::fromStdString(s.source_name))
                                  .arg(QString::fromStdString(s.sender_ip))
                                  .arg(s.listen_port)
                                  .arg(s.pinned_ip.empty() ? "" : " [PIN]"));
            c.tech_line->setText(QString("%1×%2 · %3 fps · %4 · %5 Mbps · %6 ms")
                                     .arg(s.width).arg(s.height)
                                     .arg(s.fps, 0, 'f', 1)
                                     .arg(QString::fromStdString(s.codec))
                                     .arg(s.bitrate_mbps, 0, 'f', 1)
                                     .arg(s.latency_ms, 0, 'f', 1));
            c.health_line->setText(QString("Bat: %1% · %2°C · Playout: %3 ms (%4)%5")
                                       .arg(s.battery_pct >= 0 ? QString::number(s.battery_pct) : "—")
                                       .arg(s.temp_c > -50 ? QString::number(s.temp_c) : "—")
                                       .arg(s.playout_effective_ms, 0, 'f', 0)
                                       .arg(s.playout_fixed_mode ? "Fixed" : "Adaptive")
                                       .arg(s.vcam_active ? " · vCam" : ""));
            c.vu->setLevelDbfs(s.audio_peak_dbfs);
        } else if (s.bound && running) {
            c.badge_tally->setText("SYNC");
            set_badge_role(c.badge_tally, "warn");
            c.sub_ip->setText(QString("%1:%2 · %3")
                                  .arg(QString::fromStdString(s.sender_ip))
                                  .arg(s.listen_port)
                                  .arg(L("Підключено", "Connected")));
            c.tech_line->setText(L("Очікування ключового кадру (IDR)...", "Waiting for IDR keyframe..."));
            c.health_line->setText(s.pinned_ip.empty() ? "" : ("Pinned: " + QString::fromStdString(s.pinned_ip)));
            c.vu->setLevelDbfs(s.audio_peak_dbfs);
        } else {
            c.sub_ip->setText(QString("%1 · UDP :%2")
                                  .arg(L("Вільний слот", "Empty Slot"))
                                  .arg(s.listen_port));
            c.tech_line->setText(L("Немає сигналу", "No Signal"));
            c.health_line->setText(s.pinned_ip.empty() ? "" : ("Pinned: " + QString::fromStdString(s.pinned_ip)));
            c.vu->setLevelDbfs(-96.0f);
        }

        // Sync table row
        table_->setItem(int(i), 0, new QTableWidgetItem(QString("CAM %1").arg(i + 1)));
        table_->setItem(int(i), 1, new QTableWidgetItem(QString::fromStdString(s.label)));
        table_->setItem(int(i), 2, new QTableWidgetItem((s.streaming || s.bound) ? QString::fromStdString(s.sender_ip) : "—"));
        table_->setItem(int(i), 3, new QTableWidgetItem(
            s.streaming ? QString("%1×%2@%3").arg(s.width).arg(s.height).arg(int(s.fps + 0.5))
                        : (s.bound ? L("Очікування IDR...", "Waiting IDR...") : "—")));
        table_->setItem(int(i), 4, new QTableWidgetItem(s.streaming ? QString::fromStdString(s.codec) : "—"));
        table_->setItem(int(i), 5, new QTableWidgetItem(s.streaming ? QString("%1 Mbps").arg(s.bitrate_mbps, 0, 'f', 1) : "—"));
        table_->setItem(int(i), 6, new QTableWidgetItem(s.streaming ? QString("%1 ms").arg(s.latency_ms, 0, 'f', 1) : "—"));
        table_->setItem(int(i), 7, new QTableWidgetItem(s.battery_pct >= 0 ? QString("%1% / %2°C").arg(s.battery_pct).arg(s.temp_c) : "—"));
        table_->setItem(int(i), 8, new QTableWidgetItem(tally_str));
    }

    if (selected_slot_ >= 0 && selected_slot_ < int(sl.size())) {
        const auto& s = sl[size_t(selected_slot_)];
        insp_playout_stats_->setText(
            QString("Eff: %1 ms · Jitter: %2 ms · Drops: %3 · Holds: %4")
                .arg(s.playout_effective_ms, 0, 'f', 1)
                .arg(s.playout_jitter_ms, 0, 'f', 1)
                .arg(s.playout_drops)
                .arg(s.playout_holds));
    }
}

}  // namespace obs_lanvid::ui
