#include "ui/dock/live_dock_widget.hpp"

#include <QHBoxLayout>
#include <QStyle>

#include "core/lanvid_i18n.hpp"
#include "ui/theme/lanvid_theme.hpp"

namespace obs_lanvid::ui {

LiveDockWidget::LiveDockWidget(ILanVidBackend& backend, QWidget* parent)
    : QWidget(parent), backend_(backend) {
    setObjectName("LanVidRoot");
    setMinimumWidth(260);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);

    // Quick Broadcast Actions
    auto* act_card = make_card(this);
    auto* act_lay = qobject_cast<QVBoxLayout*>(act_card->layout());
    act_lay->setContentsMargins(10, 8, 10, 8);
    act_lay->setSpacing(6);

    auto* r1 = new QHBoxLayout();
    tx_btn_ = new QPushButton("TX PGM", act_card);
    tx_btn_->setProperty("btn", "success");
    iso_btn_ = new QPushButton("● ISO REC", act_card);
    iso_btn_->setProperty("btn", "danger");
    r1->addWidget(tx_btn_, 1);
    r1->addWidget(iso_btn_, 1);
    act_lay->addLayout(r1);

    auto* r2 = new QHBoxLayout();
    tc_lbl_ = new QLabel("00:00:00:00", act_card);
    tc_lbl_->setProperty("role", "muted");
    auto* qr_btn = new QPushButton("QR", act_card);
    auto* cc_btn = new QPushButton(L("Налаштування...", "Control Center..."), act_card);
    cc_btn->setProperty("btn", "primary");
    r2->addWidget(tc_lbl_);
    r2->addStretch();
    r2->addWidget(qr_btn);
    r2->addWidget(cc_btn);
    act_lay->addLayout(r2);
    root->addWidget(act_card);

    // Active Cameras & Tally Strip
    auto* cam_card = make_card(this, L("Камери / Tally", "Cameras / Tally"));
    auto* cam_lay = qobject_cast<QVBoxLayout*>(cam_card->layout());
    cam_lay->setContentsMargins(10, 8, 10, 8);
    cam_strip_layout_ = new QVBoxLayout();
    cam_strip_layout_->setSpacing(4);
    cam_lay->addLayout(cam_strip_layout_);
    root->addWidget(cam_card);

    // Studio Auto Camera Match Quick Bar
    auto* cm_card = make_card(this, L("Автоколір (Auto Match)", "Auto Camera Match"));
    auto* cm_lay = qobject_cast<QVBoxLayout*>(cm_card->layout());
    cm_lay->setContentsMargins(10, 8, 10, 8);
    cm_lay->setSpacing(6);

    auto* cm_r1 = new QHBoxLayout();
    cm_r1->setSpacing(6);
    cm_dock_master_ = new QComboBox(cm_card);
    cm_dock_master_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cm_dock_master_->setMinimumContentsLength(8);
    cm_dock_badge_ = make_badge(L("Вимк.", "Off"), "stby", cm_card);
    cm_r1->addWidget(cm_dock_master_, 1);
    cm_r1->addWidget(cm_dock_badge_);
    cm_lay->addLayout(cm_r1);

    auto* cm_r2 = new QHBoxLayout();
    cm_r2->setSpacing(4);
    cm_dock_match_btn_ = new QPushButton(L("⚡ Звести", "⚡ Match"), cm_card);
    cm_dock_match_btn_->setProperty("btn", "primary");
    cm_dock_match_btn_->setProperty("compact", true);
    cm_dock_live_btn_ = new QPushButton("Live", cm_card);
    cm_dock_live_btn_->setCheckable(true);
    cm_dock_live_btn_->setProperty("compact", true);
    cm_dock_off_btn_ = new QPushButton(L("Вимк.", "Off"), cm_card);
    cm_dock_off_btn_->setProperty("compact", true);
    cm_r2->addWidget(cm_dock_match_btn_, 2);
    cm_r2->addWidget(cm_dock_live_btn_, 1);
    cm_r2->addWidget(cm_dock_off_btn_, 1);
    cm_lay->addLayout(cm_r2);
    root->addWidget(cm_card);

    // Intercom Quick Bar
    auto* ic_card = make_card(this, L("Інтерком режисера", "Director Intercom"));
    auto* ic_lay = qobject_cast<QVBoxLayout*>(ic_card->layout());
    ic_lay->setContentsMargins(10, 8, 10, 8);
    ic_lay->setSpacing(6);

    auto* ic_btns = new QHBoxLayout();
    all_call_btn_ = new QPushButton("ALL CALL", ic_card);
    all_call_btn_->setCheckable(true);
    all_call_btn_->setProperty("btn", "amber");
    ptt_btn_ = new QPushButton("PTT", ic_card);
    ptt_btn_->setProperty("btn", "primary");
    mute_btn_ = new QPushButton("MUTE", ic_card);
    mute_btn_->setCheckable(true);
    ic_btns->addWidget(all_call_btn_, 2);
    ic_btns->addWidget(ptt_btn_, 2);
    ic_btns->addWidget(mute_btn_, 1);
    ic_lay->addLayout(ic_btns);

    auto* vu_row = new QHBoxLayout();
    tx_vu_ = new VuMeterWidget(ic_card);
    rx_vu_ = new VuMeterWidget(ic_card);
    vu_row->addWidget(new QLabel("TX", ic_card));
    vu_row->addWidget(tx_vu_, 1);
    vu_row->addWidget(new QLabel("RX", ic_card));
    vu_row->addWidget(rx_vu_, 1);
    ic_lay->addLayout(vu_row);

    vol_slider_ = new QSlider(Qt::Horizontal, ic_card);
    vol_slider_->setRange(0, 200);
    vol_slider_->setValue(100);
    ic_lay->addWidget(vol_slider_);
    root->addWidget(ic_card);

    health_lbl_ = new QLabel("LanVid · P50: 0.0 ms", this);
    health_lbl_->setProperty("role", "muted");
    root->addWidget(health_lbl_);
    root->addStretch();

    // Signals
    connect(tx_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.is_sender_running(false)) backend_.stop_sender(false);
        else backend_.start_sender(false, backend_.settings().main_output);
        refresh();
    });
    connect(iso_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.iso_videobus_state().recording_any) backend_.stop_iso_all();
        else backend_.start_iso_all(backend_.settings().iso);
        refresh();
    });
    connect(qr_btn, &QPushButton::clicked, this, [this]() { emit openQrRequested(); });
    connect(cc_btn, &QPushButton::clicked, this, [this]() { emit openControlCenterRequested(); });

    auto save_cm_dock = [this]() {
        const auto gs = global_color_match_bridge().global_snapshot();
        auto s = backend_.settings();
        s.auto_color_match.mode = gs.mode;
        if (gs.master_stream_id != 0u) s.auto_color_match.master_stream_id = gs.master_stream_id;
        s.auto_color_match.allow_physical_ctrl = gs.allow_physical;
        backend_.apply_settings(s);
    };
    connect(cm_dock_master_, &QComboBox::currentIndexChanged, this, [this, save_cm_dock]() {
        const uint16_t msid = uint16_t(cm_dock_master_->currentData().toUInt());
        if (msid != 0u) {
            global_color_match_bridge().set_master_stream_id(msid);
            save_cm_dock();
            refresh();
        }
    });
    connect(cm_dock_match_btn_, &QPushButton::clicked, this, [this, save_cm_dock]() {
        global_color_match_bridge().trigger_one_shot();
        save_cm_dock();
        refresh();
    });
    connect(cm_dock_live_btn_, &QPushButton::clicked, this, [this, save_cm_dock](bool checked) {
        global_color_match_bridge().set_mode(checked ? 2 : 0);
        save_cm_dock();
        refresh();
    });
    connect(cm_dock_off_btn_, &QPushButton::clicked, this, [this, save_cm_dock]() {
        global_color_match_bridge().set_mode(0);
        save_cm_dock();
        refresh();
    });

    auto push_ic = [this](bool talk) {
        const auto cur = backend_.settings().tally_intercom;
        backend_.set_director_intercom_state(talk, cur.latch_mode, all_call_btn_->isChecked(),
                                             mute_btn_->isChecked(),
                                             float(vol_slider_->value()) / 100.0f, cur.sidetone_gain);
    };
    connect(ptt_btn_, &QPushButton::pressed, this, [push_ic]() { push_ic(true); });
    connect(ptt_btn_, &QPushButton::released, this, [this, push_ic]() {
        if (!backend_.settings().tally_intercom.latch_mode) {
            push_ic(false);
        }
    });
    connect(all_call_btn_, &QPushButton::toggled, this, [this, push_ic]() {
        push_ic(backend_.settings().tally_intercom.latch_mode || ptt_btn_->isDown());
    });
    connect(mute_btn_, &QPushButton::toggled, this, [this, push_ic]() {
        push_ic(backend_.settings().tally_intercom.latch_mode || ptt_btn_->isDown());
    });
    connect(vol_slider_, &QSlider::valueChanged, this, [this, push_ic]() {
        push_ic(backend_.settings().tally_intercom.latch_mode || ptt_btn_->isDown());
    });

    applyTheme(true);

    timer_ = new QTimer(this);
    timer_->setInterval(300);
    connect(timer_, &QTimer::timeout, this, [this]() {
        backend_.tick();
        if (!backend_.is_live_sdk()) {
            global_color_match_bridge().tick_service();
        }
        refresh();
    });
    timer_->start();
    refresh();
}

void LiveDockWidget::applyTheme(bool dark) {
    setStyleSheet(build_studio_stylesheet(dark));
}

void LiveDockWidget::refresh() {
    const bool tx_on = backend_.is_sender_running(false);
    tx_btn_->setText(tx_on ? L("TX PGM: LIVE", "TX PGM: LIVE") : L("TX PGM: OFF", "TX PGM: OFF"));
    tx_btn_->setProperty("btn", tx_on ? "primary" : "success");
    tx_btn_->style()->unpolish(tx_btn_);
    tx_btn_->style()->polish(tx_btn_);

    const auto iso = backend_.iso_videobus_state();
    iso_btn_->setText(iso.recording_any ? "■ STOP ISO" : "● ISO REC");
    tc_lbl_->setText(QString::fromStdString(iso.session_timecode));

    const auto ic = backend_.intercom_live_state();
    const auto tcfg = backend_.settings().tally_intercom;
    tx_vu_->setLevelDbfs(ic.tx_peak_dbfs);
    rx_vu_->setLevelDbfs(ic.rx_peak_dbfs);
    if (all_call_btn_->isChecked() != tcfg.all_call) {
        QSignalBlocker blk(all_call_btn_);
        all_call_btn_->setChecked(tcfg.all_call);
    }
    if (mute_btn_->isChecked() != tcfg.listen_muted) {
        QSignalBlocker blk(mute_btn_);
        mute_btn_->setChecked(tcfg.listen_muted);
    }
    const int target_vol = int(tcfg.rx_gain * 100.0f + 0.5f);
    if (!vol_slider_->isSliderDown() && vol_slider_->value() != target_vol) {
        QSignalBlocker blk(vol_slider_);
        vol_slider_->setValue(target_vol);
    }

    const auto cams = backend_.tally_cameras();
    std::vector<uint32_t> cur_ids;
    cur_ids.reserve(cams.size());
    for (const auto& c : cams) cur_ids.push_back(c.camera_id);

    if (cur_ids != last_cam_ids_) {
        while (auto* item = cam_strip_layout_->takeAt(0)) {
            if (item->widget()) delete item->widget();
            delete item;
        }
        last_cam_ids_ = cur_ids;
        for (const auto& c : cams) {
            auto* row_w = new QWidget(this);
            auto* row = new QHBoxLayout(row_w);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(6);

            const QString role = c.tally_state == TallyState::Program ? "pgm"
                                 : (c.tally_state == TallyState::Preview ? "pvw" : "stby");
            const QString ttxt = c.tally_state == TallyState::Program ? "PGM"
                                 : (c.tally_state == TallyState::Preview ? "PVW" : "STBY");
            auto* badge = make_badge(ttxt, role, row_w);
            badge->setObjectName(QString("badge_%1").arg(c.camera_id));
            auto* lbl = new QLabel(QString::fromStdString(c.label), row_w);
            auto* bat = new QLabel(QString("%1%").arg(c.battery_pct), row_w);
            bat->setObjectName(QString("bat_%1").arg(c.camera_id));
            bat->setProperty("role", "muted");
            auto* tbtn = new QPushButton("Talk", row_w);
            tbtn->setObjectName(QString("talk_%1").arg(c.camera_id));
            tbtn->setCheckable(true);
            tbtn->setChecked(c.talk_to_cam);
            tbtn->setProperty("compact", true);
            tbtn->setFixedWidth(48);
            const uint32_t cid = c.camera_id;
            connect(tbtn, &QPushButton::toggled, this, [this, cid](bool on) {
                for (const auto& cur : backend_.tally_cameras()) {
                    if (cur.camera_id == cid) {
                        backend_.set_camera_intercom(cid, on, cur.listen_from_cam, all_call_btn_->isChecked());
                        break;
                    }
                }
            });

            row->addWidget(badge);
            row->addWidget(lbl, 1);
            row->addWidget(bat);
            row->addWidget(tbtn);
            cam_strip_layout_->addWidget(row_w);
        }
    } else {
        for (const auto& c : cams) {
            if (auto* badge = findChild<QLabel*>(QString("badge_%1").arg(c.camera_id))) {
                const QString role = c.tally_state == TallyState::Program ? "pgm"
                                     : (c.tally_state == TallyState::Preview ? "pvw" : "stby");
                badge->setText(c.tally_state == TallyState::Program ? "PGM"
                               : (c.tally_state == TallyState::Preview ? "PVW" : "STBY"));
                set_badge_role(badge, role);
            }
            if (auto* bat = findChild<QLabel*>(QString("bat_%1").arg(c.camera_id))) {
                bat->setText(QString("%1%").arg(c.battery_pct));
            }
            if (auto* tbtn = findChild<QPushButton*>(QString("talk_%1").arg(c.camera_id))) {
                if (tbtn->isChecked() != c.talk_to_cam) {
                    QSignalBlocker blk(tbtn);
                    tbtn->setChecked(c.talk_to_cam);
                }
            }
        }
    }

    double sum_mbps = 0.0, best_lat = 0.0;
    for (const auto& t : backend_.all_stream_telemetry()) {
        if (t.state == StreamState::Connected) {
            sum_mbps += t.bitrate_mbps;
            if (best_lat == 0.0 || t.latency_p50_ms < best_lat) best_lat = t.latency_p50_ms;
        }
    }
    health_lbl_->setText(QString("LanVid · P50: %1 ms · Σ %2 Mbps")
                             .arg(best_lat, 0, 'f', 1)
                             .arg(sum_mbps, 0, 'f', 1));

    // Sync Studio Auto Camera Match Dock controls
    const auto cm_gs = global_color_match_bridge().global_snapshot();
    const auto cm_streams = global_color_match_bridge().list_streams();
    {
        QSignalBlocker blk_live(cm_dock_live_btn_);
        cm_dock_live_btn_->setChecked(cm_gs.mode == 2);
    }
    if (cm_gs.mode == 0) {
        cm_dock_badge_->setText(L("Вимк.", "Off"));
        set_badge_role(cm_dock_badge_, "stby");
    } else if (cm_gs.mode == 1 && cm_gs.one_shot_stage == 2u) {
        cm_dock_badge_->setText("Lock");
        set_badge_role(cm_dock_badge_, "ok");
    } else if (cm_gs.mode == 1 && cm_gs.one_shot_stage == 1u) {
        cm_dock_badge_->setText("ISP...");
        set_badge_role(cm_dock_badge_, "warn");
    } else {
        cm_dock_badge_->setText(cm_gs.mode == 2 ? "Live" : "Auto");
        set_badge_role(cm_dock_badge_, "ok");
    }
    {
        QSignalBlocker blk_m(cm_dock_master_);
        bool diff = (cm_dock_master_->count() != int(cm_streams.size()));
        if (!diff) {
            for (int i = 0; i < int(cm_streams.size()); ++i) {
                if (cm_dock_master_->itemData(i).toUInt() != cm_streams[size_t(i)].stream_id) {
                    diff = true;
                    break;
                }
            }
        }
        if (diff) {
            cm_dock_master_->clear();
            for (const auto& s : cm_streams) {
                cm_dock_master_->addItem(
                    QString("%1%2").arg(s.is_master ? "★ " : "").arg(QString::fromStdString(s.name)),
                    uint(s.stream_id));
            }
        } else {
            for (int i = 0; i < int(cm_streams.size()); ++i) {
                const auto& s = cm_streams[size_t(i)];
                const QString lbl = QString("%1%2").arg(s.is_master ? "★ " : "").arg(QString::fromStdString(s.name));
                if (cm_dock_master_->itemText(i) != lbl) cm_dock_master_->setItemText(i, lbl);
            }
        }
        const int midx = cm_dock_master_->findData(uint(cm_gs.master_stream_id));
        if (midx >= 0 && cm_dock_master_->currentIndex() != midx) {
            cm_dock_master_->setCurrentIndex(midx);
        }
    }
}

}  // namespace obs_lanvid::ui
