#include "ui/pages/tally_intercom_page.hpp"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"
#include "ui/theme/lanvid_theme.hpp"

namespace obs_lanvid::ui {

TallyIntercomPage::TallyIntercomPage(ILanVidBackend& backend, QWidget* parent)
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

    auto* title = new QLabel(L("Tally (PVW / PGM ON AIR) та дуплексний інтерком (:5022)",
                               "Tally (PVW / PGM ON AIR) & Full-Duplex Intercom (:5022)"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    // Server & Reliability Strip
    auto* srv_card = make_card(content, L("Сервер Tally / Інтерком та надійність Wi-Fi",
                                          "Tally / Intercom Server & Wi-Fi Reliability"));
    auto* srv_lay = qobject_cast<QVBoxLayout*>(srv_card->layout());
    auto* r1 = new QHBoxLayout();
    r1->setSpacing(10);
    server_toggle_btn_ = new QPushButton(L("Зупинити сервер", "Stop Server"), srv_card);
    server_toggle_btn_->setProperty("btn", "success");
    port_spin_ = new QSpinBox(srv_card);
    port_spin_->setRange(1024, 65535);
    port_spin_->setPrefix("UDP :");
    server_status_badge_ = make_badge("UDP :5022", "ok", srv_card);
    auto_obs_tally_chk_ = new QCheckBox(L("Авто-синхронізація Tally зі сценами OBS (PVW/PGM)",
                                          "Auto-sync Tally with OBS scenes (PVW/PGM)"), srv_card);
    high_bright_chk_ = new QCheckBox(L("Висока яскравість Tally", "High-Bright Tally"), srv_card);
    r1->addWidget(server_toggle_btn_);
    r1->addWidget(port_spin_);
    r1->addWidget(auto_obs_tally_chk_);
    r1->addWidget(high_bright_chk_);
    high_bright_chk_->setVisible(false);  // not consumed by any tally transport: hidden instead of a dead toggle
    r1->addStretch();
    srv_lay->addLayout(r1);

    auto* status_row = new QHBoxLayout();
    status_row->addWidget(server_status_badge_);
    status_row->addStretch();
    srv_lay->addLayout(status_row);

    auto* r2 = new QHBoxLayout();
    r2->setSpacing(10);
    wifi_red_chk_ = new QCheckBox(L("Wi-Fi 1+1 Redundancy (дублювання пакетів)",
                                    "Wi-Fi 1+1 Redundancy (staggered duplicate packets)"), srv_card);
    wifi_stagger_spin_ = new QSpinBox(srv_card);
    wifi_stagger_spin_->setRange(250, 10000);
    wifi_stagger_spin_->setSingleStep(250);
    wifi_stagger_spin_->setSuffix(" µs");
    codec_combo_ = new QComboBox(srv_card);
    codec_combo_->addItem("Opus 48 kHz mono (~48 kbps, 10 ms)", 1);
    codec_combo_->addItem("PCM16 48 kHz mono (fallback)", 0);
    r2->addWidget(wifi_red_chk_);
    r2->addWidget(new QLabel(L("Зсув:", "Stagger:"), srv_card));
    r2->addWidget(wifi_stagger_spin_);
    r2->addSpacing(12);
    r2->addWidget(new QLabel(L("Голосовий кодек:", "Voice Codec:"), srv_card));
    r2->addWidget(codec_combo_);
    // The intercom codec is negotiated by the SDK (Opus with PCM16 fallback): the selector had no effect.
    codec_combo_->setVisible(false);
    if (auto* lbl = r2->itemAt(r2->count() - 2) ? qobject_cast<QLabel*>(r2->itemAt(r2->count() - 2)->widget()) : nullptr) {
        lbl->setVisible(false);
    }
    r2->addStretch();
    srv_lay->addLayout(r2);

    auto* r3 = new QHBoxLayout();
    r3->setSpacing(10);
    voice_mode_combo_ = new QComboBox(srv_card);
    voice_mode_combo_->addItem(L("Вбудований в OBS (Mic + Навушники)", "Built-in OBS (Mic + Headphones)"), 1);
    voice_mode_combo_->addItem(L("Зовнішній LanVid Intercom (OBS лише Tally і оптика)",
                                 "External LanVid Intercom (OBS Tally & Optics only)"), 0);
    r3->addWidget(new QLabel(L("Маршрут голосу:", "Voice Routing:"), srv_card));
    r3->addWidget(voice_mode_combo_, 1);
    r3->addStretch();
    srv_lay->addLayout(r3);

    ext_ic_row_widget_ = new QWidget(srv_card);
    auto* r4 = new QHBoxLayout(ext_ic_row_widget_);
    r4->setContentsMargins(0, 0, 0, 0);
    r4->setSpacing(8);
    ext_ic_host_ = new QLineEdit(ext_ic_row_widget_);
    ext_ic_host_->setPlaceholderText("198.51.100.10");
    ext_ic_port_ = new QSpinBox(ext_ic_row_widget_);
    ext_ic_port_->setRange(1024, 65535);
    ext_ic_port_->setPrefix("UDP :");
    ext_ic_port_->setValue(5024);
    auto* find_ic_btn = new QPushButton(L("Знайти LanVid Intercom в LAN", "Find LanVid Intercom on LAN"), ext_ic_row_widget_);
    find_ic_btn->setProperty("compact", true);
    r4->addWidget(new QLabel(L("Приймач інтеркому (для QR):", "Intercom Receiver (for QR):"), ext_ic_row_widget_));
    r4->addWidget(ext_ic_host_, 1);
    r4->addWidget(ext_ic_port_);
    r4->addWidget(find_ic_btn);
    srv_lay->addWidget(ext_ic_row_widget_);
    root->addWidget(srv_card);

    // Director Intercom Console
    auto* dir_card = make_card(
        content,
        L("Пульт режисера · Повнодуплексний інтерком (ізольований від ефірного звуку)",
          "Director Console · Full-Duplex Intercom (isolated from program audio)"));
    auto* dir_lay = qobject_cast<QVBoxLayout*>(dir_card->layout());

    dir_external_note_ = new QLabel(
        L("Режим розділених потоків: голос іде через зовнішній LanVid Intercom (:5024). "
          "OBS не займає мікрофон/навушники й обслуговує Tally, Remote REC та керування оптикою.",
          "Split-stream mode: voice is handled by external LanVid Intercom (:5024). "
          "OBS releases Mic/Headphones and serves Tally, Remote REC, and camera optics only."),
        dir_card);
    dir_external_note_->setWordWrap(true);
    dir_external_note_->setProperty("role", "muted");
    dir_external_note_->setVisible(false);
    dir_lay->addWidget(dir_external_note_);

    auto* dev_row = new QHBoxLayout();
    mic_combo_ = new QComboBox(dir_card);
    phones_combo_ = new QComboBox(dir_card);
    dev_row->addWidget(new QLabel(L("Мікрофон режисера:", "Director Mic:"), dir_card));
    dev_row->addWidget(mic_combo_, 1);
    dev_row->addSpacing(12);
    dev_row->addWidget(new QLabel(L("Навушники (IFB RX):", "Headphones (IFB RX):"), dir_card));
    dev_row->addWidget(phones_combo_, 1);
    dir_lay->addLayout(dev_row);

    auto* talk_row = new QHBoxLayout();
    talk_row->setSpacing(10);
    ptt_btn_ = new QPushButton(L("PTT — ГОВОРИТИ (Утримувати)", "PTT — PUSH TO TALK"), dir_card);
    ptt_btn_->setMinimumHeight(42);
    ptt_btn_->setProperty("btn", "primary");

    latch_btn_ = new QPushButton(L("LATCH (Фіксація)", "LATCH"), dir_card);
    latch_btn_->setCheckable(true);
    latch_btn_->setMinimumHeight(42);

    all_call_btn_ = new QPushButton(L("ALL CALL (Усім камерам)", "ALL CALL (Partyline)"), dir_card);
    all_call_btn_->setCheckable(true);
    all_call_btn_->setMinimumHeight(42);
    all_call_btn_->setProperty("btn", "amber");

    mute_rx_btn_ = new QPushButton(L("MUTE RX", "MUTE RX"), dir_card);
    mute_rx_btn_->setCheckable(true);
    mute_rx_btn_->setMinimumHeight(42);

    talk_row->addWidget(ptt_btn_, 2);
    talk_row->addWidget(latch_btn_, 1);
    talk_row->addWidget(all_call_btn_, 2);
    talk_row->addWidget(mute_rx_btn_, 1);
    dir_lay->addLayout(talk_row);

    auto* gain_row = new QHBoxLayout();
    gain_row->setSpacing(12);
    rx_gain_slider_ = new QSlider(Qt::Horizontal, dir_card);
    rx_gain_slider_->setRange(0, 200);
    sidetone_slider_ = new QSlider(Qt::Horizontal, dir_card);
    sidetone_slider_->setRange(0, 100);
    duck_chk_ = new QCheckBox(L("Авто-приглушення ефіру у оператора (-12 dB)", "Program Ducking (-12 dB)"), dir_card);
    duck_badge_ = make_badge("Duck: 0 dB", "stby", dir_card);
    gain_row->addWidget(new QLabel(L("Гучність RX:", "RX Gain:"), dir_card));
    gain_row->addWidget(rx_gain_slider_, 1);
    gain_row->addWidget(new QLabel(L("Sidetone:", "Sidetone:"), dir_card));
    gain_row->addWidget(sidetone_slider_, 1);
    gain_row->addWidget(duck_chk_);
    duck_chk_->setVisible(false);  // OBS program ducking is not implemented: no dead checkbox (live badge stays)
    gain_row->addWidget(duck_badge_);
    dir_lay->addLayout(gain_row);

    auto* vu_row = new QHBoxLayout();
    tx_vu_ = new VuMeterWidget(dir_card);
    rx_vu_ = new VuMeterWidget(dir_card);
    pkt_stats_lbl_ = new QLabel("TX: 0 · RX: 0 · Dup drops: 0", dir_card);
    pkt_stats_lbl_->setProperty("role", "muted");
    vu_row->addWidget(new QLabel("MIC TX:", dir_card));
    vu_row->addWidget(tx_vu_, 1);
    vu_row->addSpacing(10);
    vu_row->addWidget(new QLabel("OP RX:", dir_card));
    vu_row->addWidget(rx_vu_, 1);
    vu_row->addSpacing(10);
    vu_row->addWidget(pkt_stats_lbl_);
    dir_lay->addLayout(vu_row);
    root->addWidget(dir_card);

    // Camera Tally & Intercom Routing Matrix
    auto* mat_card = make_card(
        content,
        L("Матриця камер · Tally, Remote REC, Direct Call та телеметрія",
          "Camera Matrix · Tally, Remote REC, Direct Call & Telemetry"));
    auto* mat_lay = qobject_cast<QVBoxLayout*>(mat_card->layout());
    cam_table_ = new QTableWidget(0, 8, mat_card);
    cam_table_->setAlternatingRowColors(true);
    cam_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    cam_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    cam_table_->verticalHeader()->setVisible(false);
    cam_table_->setMinimumHeight(180);
    cam_table_->setHorizontalHeaderLabels({
        L("Камера / IP", "Camera / IP"),
        L("Батарея / °C", "Bat / °C"),
        "Tally (STBY/PVW/PGM)",
        L("Запис (REC)", "Remote REC"),
        L("Яскравий", "Hi-Bright"),
        "TALK (IFB)",
        "LISTEN",
        L("Голос оператора", "Operator Voice")
    });
    cam_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c < 8; ++c) {
        cam_table_->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }
    mat_lay->addWidget(cam_table_);
    cam_table_->setColumnHidden(4, true);  // per-camera Hi-Bright has no backend effect
    root->addWidget(mat_card);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Connections
    connect(server_toggle_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.intercom_live_state().server_running) {
            backend_.stop_tally_intercom();
        } else {
            saveServerConfig();
            backend_.start_tally_intercom(backend_.settings().tally_intercom);
        }
        refresh();
    });
    connect(port_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveServerConfig(); });
    connect(auto_obs_tally_chk_, &QCheckBox::toggled, this, [this]() { saveServerConfig(); });
    connect(high_bright_chk_, &QCheckBox::toggled, this, [this]() { saveServerConfig(); });
    connect(wifi_red_chk_, &QCheckBox::toggled, this, [this]() { saveServerConfig(); });
    connect(wifi_stagger_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveServerConfig(); });
    connect(codec_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveServerConfig(); });
    connect(voice_mode_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveServerConfig(); });
    connect(ext_ic_host_, &QLineEdit::editingFinished, this, [this]() { saveServerConfig(); });
    connect(ext_ic_port_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveServerConfig(); });
    connect(find_ic_btn, &QPushButton::clicked, this, [this]() {
        const auto peers = backend_.scan_lan_peers(350);
        for (const auto& p : peers) {
            if (p.role == "intercom") {
                ext_ic_host_->setText(QString::fromStdString(p.ip));
                ext_ic_port_->setValue(p.port ? p.port : 5024);
                saveServerConfig();
                break;
            }
        }
    });
    connect(mic_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveServerConfig(); });
    connect(phones_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveServerConfig(); });
    connect(duck_chk_, &QCheckBox::toggled, this, [this]() { saveServerConfig(); });

    connect(ptt_btn_, &QPushButton::pressed, this, [this]() {
        backend_.set_director_intercom_state(true, latch_btn_->isChecked(), all_call_btn_->isChecked(),
                                             mute_rx_btn_->isChecked(),
                                             float(rx_gain_slider_->value()) / 100.0f,
                                             float(sidetone_slider_->value()) / 100.0f);
    });
    connect(ptt_btn_, &QPushButton::released, this, [this]() {
        if (!latch_btn_->isChecked()) {
            backend_.set_director_intercom_state(false, false, all_call_btn_->isChecked(),
                                                 mute_rx_btn_->isChecked(),
                                                 float(rx_gain_slider_->value()) / 100.0f,
                                                 float(sidetone_slider_->value()) / 100.0f);
        }
    });
    connect(latch_btn_, &QPushButton::toggled, this, [this](bool on) {
        backend_.set_director_intercom_state(on, on, all_call_btn_->isChecked(),
                                             mute_rx_btn_->isChecked(),
                                             float(rx_gain_slider_->value()) / 100.0f,
                                             float(sidetone_slider_->value()) / 100.0f);
    });
    connect(all_call_btn_, &QPushButton::toggled, this, [this]() { pushDirectorState(); });
    connect(mute_rx_btn_, &QPushButton::toggled, this, [this]() { pushDirectorState(); });
    connect(rx_gain_slider_, &QSlider::valueChanged, this, [this]() { pushDirectorState(); });
    connect(sidetone_slider_, &QSlider::valueChanged, this, [this]() { pushDirectorState(); });

    loadFromSettings();
    refresh();
}

void TallyIntercomPage::loadFromSettings() {
    loading_ = true;
    const auto cfg = backend_.settings().tally_intercom;
    port_spin_->setValue(cfg.bind_port);
    auto_obs_tally_chk_->setChecked(cfg.auto_sync_obs_tally);
    high_bright_chk_->setChecked(cfg.high_bright_default);
    wifi_red_chk_->setChecked(cfg.wifi_redundancy);
    wifi_stagger_spin_->setValue(int(cfg.wifi_stagger_us));
    codec_combo_->setCurrentIndex(cfg.intercom_use_opus ? 0 : 1);
    voice_mode_combo_->setCurrentIndex(cfg.enable_voice_intercom ? 0 : 1);
    ext_ic_host_->setText(QString::fromStdString(cfg.external_intercom_host));
    ext_ic_port_->setValue(cfg.external_intercom_port ? cfg.external_intercom_port : 5024);
    ext_ic_row_widget_->setVisible(!cfg.enable_voice_intercom);
    dir_external_note_->setVisible(!cfg.enable_voice_intercom);
    latch_btn_->setChecked(cfg.latch_mode);
    all_call_btn_->setChecked(cfg.all_call);
    mute_rx_btn_->setChecked(cfg.listen_muted);
    rx_gain_slider_->setValue(int(cfg.rx_gain * 100.0f));
    sidetone_slider_->setValue(int(cfg.sidetone_gain * 100.0f));
    duck_chk_->setChecked(cfg.duck_program_enabled);

    mic_combo_->clear();
    phones_combo_->clear();
    for (const auto& d : backend_.list_audio_devices()) {
        if (d.is_input) mic_combo_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
        else phones_combo_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
    }
    const int mi = mic_combo_->findData(QString::fromStdString(cfg.mic_device_id));
    if (mi >= 0) mic_combo_->setCurrentIndex(mi);
    const int pi = phones_combo_->findData(QString::fromStdString(cfg.headphones_device_id));
    if (pi >= 0) phones_combo_->setCurrentIndex(pi);

    loading_ = false;
}

void TallyIntercomPage::saveServerConfig() {
    if (loading_) return;
    auto cfg = backend_.settings().tally_intercom;
    cfg.bind_port = uint16_t(port_spin_->value());
    cfg.auto_sync_obs_tally = auto_obs_tally_chk_->isChecked();
    cfg.high_bright_default = high_bright_chk_->isChecked();
    cfg.wifi_redundancy = wifi_red_chk_->isChecked();
    cfg.wifi_stagger_us = uint32_t(wifi_stagger_spin_->value());
    cfg.intercom_use_opus = codec_combo_->currentData().toInt() != 0;
    cfg.enable_voice_intercom = voice_mode_combo_->currentData().toInt() != 0;
    cfg.external_intercom_host = ext_ic_host_->text().trimmed().toStdString();
    cfg.external_intercom_port = uint16_t(ext_ic_port_->value());
    cfg.mic_device_id = mic_combo_->currentData().toString().toStdString();
    cfg.headphones_device_id = phones_combo_->currentData().toString().toStdString();
    cfg.duck_program_enabled = duck_chk_->isChecked();
    ext_ic_row_widget_->setVisible(!cfg.enable_voice_intercom);
    dir_external_note_->setVisible(!cfg.enable_voice_intercom);
    backend_.set_tally_intercom_config(cfg);
    refresh();
}

void TallyIntercomPage::pushDirectorState() {
    if (loading_) return;
    backend_.set_director_intercom_state(
        latch_btn_->isChecked() || ptt_btn_->isDown(),
        latch_btn_->isChecked(),
        all_call_btn_->isChecked(),
        mute_rx_btn_->isChecked(),
        float(rx_gain_slider_->value()) / 100.0f,
        float(sidetone_slider_->value()) / 100.0f);
}

void TallyIntercomPage::rebuildCameraTable(const std::vector<TallyCameraState>& cams) {
    cam_table_->setRowCount(int(cams.size()));
    last_cam_ids_.clear();
    last_cam_ids_.reserve(cams.size());
    for (const auto& c : cams) last_cam_ids_.push_back(c.camera_id);
    for (int r = 0; r < int(cams.size()); ++r) {
        const auto& c = cams[size_t(r)];
        const uint32_t cid = c.camera_id;
        cam_table_->setRowHeight(r, 38);

        cam_table_->setItem(r, 0, new QTableWidgetItem(
            QString("%1 (%2)").arg(QString::fromStdString(c.label)).arg(QString::fromStdString(c.address))));
        cam_table_->setItem(r, 1, new QTableWidgetItem(QString("%1% · %2°C").arg(c.battery_pct).arg(c.temp_c)));

        auto* tally_cb = new QComboBox(cam_table_);
        tally_cb->addItem("STBY", 0);
        tally_cb->addItem("PVW", 1);
        tally_cb->addItem("PGM ON AIR", 2);
        tally_cb->setCurrentIndex(int(c.tally_state));
        connect(tally_cb, &QComboBox::currentIndexChanged, this, [this, cid](int idx) {
            for (const auto& cur : backend_.tally_cameras()) {
                if (cur.camera_id == cid) {
                    backend_.set_camera_tally(cid, TallyState(idx), cur.label, cur.rec_trigger, cur.high_bright, true);
                    break;
                }
            }
        });
        cam_table_->setCellWidget(r, 2, tally_cb);

        auto* rec_btn = new QPushButton("REC", cam_table_);
        rec_btn->setCheckable(true);
        rec_btn->setChecked(c.rec_trigger);
        connect(rec_btn, &QPushButton::toggled, this, [this, cid](bool on) {
            for (const auto& cur : backend_.tally_cameras()) {
                if (cur.camera_id == cid) {
                    backend_.set_camera_tally(cid, cur.tally_state, cur.label, on, cur.high_bright, cur.manual_override);
                    break;
                }
            }
        });
        cam_table_->setCellWidget(r, 3, rec_btn);

        auto* hb_chk = new QCheckBox(cam_table_);
        hb_chk->setChecked(c.high_bright);
        connect(hb_chk, &QCheckBox::toggled, this, [this, cid](bool on) {
            for (const auto& cur : backend_.tally_cameras()) {
                if (cur.camera_id == cid) {
                    backend_.set_camera_tally(cid, cur.tally_state, cur.label, cur.rec_trigger, on, cur.manual_override);
                    break;
                }
            }
        });
        cam_table_->setCellWidget(r, 4, hb_chk);

        auto* talk_btn = new QPushButton("TALK", cam_table_);
        talk_btn->setCheckable(true);
        talk_btn->setChecked(c.talk_to_cam);
        connect(talk_btn, &QPushButton::toggled, this, [this, cid](bool on) {
            for (const auto& cur : backend_.tally_cameras()) {
                if (cur.camera_id == cid) {
                    backend_.set_camera_intercom(cid, on, cur.listen_from_cam, all_call_btn_->isChecked());
                    break;
                }
            }
        });
        cam_table_->setCellWidget(r, 5, talk_btn);

        auto* listen_btn = new QPushButton("LISTEN", cam_table_);
        listen_btn->setCheckable(true);
        listen_btn->setChecked(c.listen_from_cam);
        connect(listen_btn, &QPushButton::toggled, this, [this, cid](bool on) {
            for (const auto& cur : backend_.tally_cameras()) {
                if (cur.camera_id == cid) {
                    backend_.set_camera_intercom(cid, cur.talk_to_cam, on, all_call_btn_->isChecked());
                    break;
                }
            }
        });
        cam_table_->setCellWidget(r, 6, listen_btn);

        auto* vu = new VuMeterWidget(cam_table_);
        vu->setLevelDbfs(c.voice_peak_dbfs);
        cam_table_->setCellWidget(r, 7, vu);
    }
}

void TallyIntercomPage::refresh() {
    const auto live = backend_.intercom_live_state();
    const auto tcfg = backend_.settings().tally_intercom;
    server_toggle_btn_->setText(live.server_running ? L("Зупинити сервер", "Stop Server")
                                                    : L("Запустити сервер", "Start Server"));
    server_toggle_btn_->setProperty("btn", live.server_running ? "danger" : "success");
    server_toggle_btn_->style()->unpolish(server_toggle_btn_);
    server_toggle_btn_->style()->polish(server_toggle_btn_);

    if (live.server_running) {
        server_status_badge_->setText(
            QString("UDP :%1 · %2")
                .arg(live.bound_port)
                .arg(tcfg.enable_voice_intercom
                         ? L("Активний (Tally + Голос)", "Listening (Tally + Voice)")
                         : L("Активний (Tally + Оптика · Зовн. інтерком)", "Listening (Tally + Optics · External Intercom)")));
        set_badge_role(server_status_badge_, "ok");
    } else if (tcfg.enabled) {
        server_status_badge_->setText(
            L("Порт :%1 зайнятий — автоповтор...",
              "Port :%1 busy — retrying...")
                .arg(tcfg.bind_port));
        set_badge_role(server_status_badge_, "pgm");
    } else {
        server_status_badge_->setText(L("Зупинено", "Stopped"));
        set_badge_role(server_status_badge_, "stby");
    }

    const bool voice_on = tcfg.enable_voice_intercom;
    ext_ic_row_widget_->setVisible(!voice_on);
    dir_external_note_->setVisible(!voice_on);
    mic_combo_->setEnabled(voice_on);
    phones_combo_->setEnabled(voice_on);
    ptt_btn_->setEnabled(voice_on);
    latch_btn_->setEnabled(voice_on);
    all_call_btn_->setEnabled(voice_on);
    mute_rx_btn_->setEnabled(voice_on);
    rx_gain_slider_->setEnabled(voice_on);
    sidetone_slider_->setEnabled(voice_on);
    duck_chk_->setEnabled(voice_on);

    if (latch_btn_->isChecked() != tcfg.latch_mode) {
        QSignalBlocker blk(latch_btn_);
        latch_btn_->setChecked(tcfg.latch_mode);
    }
    if (all_call_btn_->isChecked() != tcfg.all_call) {
        QSignalBlocker blk(all_call_btn_);
        all_call_btn_->setChecked(tcfg.all_call);
    }
    if (mute_rx_btn_->isChecked() != tcfg.listen_muted) {
        QSignalBlocker blk(mute_rx_btn_);
        mute_rx_btn_->setChecked(tcfg.listen_muted);
    }
    const int target_rx = int(tcfg.rx_gain * 100.0f + 0.5f);
    if (!rx_gain_slider_->isSliderDown() && rx_gain_slider_->value() != target_rx) {
        QSignalBlocker blk(rx_gain_slider_);
        rx_gain_slider_->setValue(target_rx);
    }
    const int target_st = int(tcfg.sidetone_gain * 100.0f + 0.5f);
    if (!sidetone_slider_->isSliderDown() && sidetone_slider_->value() != target_st) {
        QSignalBlocker blk(sidetone_slider_);
        sidetone_slider_->setValue(target_st);
    }

    tx_vu_->setLevelDbfs(live.tx_peak_dbfs);
    rx_vu_->setLevelDbfs(live.rx_peak_dbfs);
    const bool ducking = live.ducking_gain < 0.9f;
    duck_badge_->setText(ducking ? "DUCKING -12 dB" : "Duck: 0 dB");
    set_badge_role(duck_badge_, ducking ? "warn" : "stby");
    pkt_stats_lbl_->setText(QString("TX: %1 · RX: %2 · Dup drops: %3")
                                .arg(live.tx_packets)
                                .arg(live.rx_packets)
                                .arg(live.duplicates_dropped));

    const auto cams = backend_.tally_cameras();
    std::vector<uint32_t> cur_ids;
    cur_ids.reserve(cams.size());
    for (const auto& c : cams) cur_ids.push_back(c.camera_id);

    if (cur_ids != last_cam_ids_) {
        rebuildCameraTable(cams);
    } else {
        for (int r = 0; r < int(cams.size()); ++r) {
            const auto& c = cams[size_t(r)];
            if (auto* item = cam_table_->item(r, 1)) {
                item->setText(QString("%1% · %2°C").arg(c.battery_pct).arg(c.temp_c));
            }
            if (auto* cb = qobject_cast<QComboBox*>(cam_table_->cellWidget(r, 2))) {
                if (cb->currentIndex() != int(c.tally_state)) {
                    QSignalBlocker blk(cb);
                    cb->setCurrentIndex(int(c.tally_state));
                }
            }
            if (auto* rbtn = qobject_cast<QPushButton*>(cam_table_->cellWidget(r, 3))) {
                if (rbtn->isChecked() != c.rec_trigger) {
                    QSignalBlocker blk(rbtn);
                    rbtn->setChecked(c.rec_trigger);
                }
            }
            if (auto* tbtn = qobject_cast<QPushButton*>(cam_table_->cellWidget(r, 5))) {
                if (tbtn->isChecked() != c.talk_to_cam) {
                    QSignalBlocker blk(tbtn);
                    tbtn->setChecked(c.talk_to_cam);
                }
            }
            if (auto* lbtn = qobject_cast<QPushButton*>(cam_table_->cellWidget(r, 6))) {
                if (lbtn->isChecked() != c.listen_from_cam) {
                    QSignalBlocker blk(lbtn);
                    lbtn->setChecked(c.listen_from_cam);
                }
            }
            if (auto* vu = qobject_cast<VuMeterWidget*>(cam_table_->cellWidget(r, 7))) {
                vu->setLevelDbfs(c.voice_peak_dbfs);
            }
        }
    }
}

}  // namespace obs_lanvid::ui
