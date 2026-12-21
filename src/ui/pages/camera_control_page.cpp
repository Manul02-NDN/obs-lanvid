#include "ui/pages/camera_control_page.hpp"

#include <QColorDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <cmath>

#include "core/lanvid_i18n.hpp"
#include "ui/theme/lanvid_theme.hpp"

namespace obs_lanvid::ui {

CameraControlPage::CameraControlPage(ILanVidBackend& backend, QWidget* parent)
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
    root->setSpacing(14);

    auto* title = new QLabel(L("Віддалене керування камерами та Video Config Sync",
                               "Remote Camera Control & Video Config Sync"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    // ---- Studio Auto Camera Match Card ----
    auto* cm_card = make_card(
        content,
        L("Автозведення камер (Studio Auto Camera Match)", "Studio Auto Camera Match"),
        L("Гібридне фізичне (ISP/UVC експозиція + баланс білого) та віртуальне GPU Oklab зведення всіх камер під обрану еталонну камеру.",
          "Hybrid physical (ISP/UVC exposure + white balance) and virtual GPU Oklab matching of all cameras to a chosen Reference camera."));
    auto* cm_lay = qobject_cast<QVBoxLayout*>(cm_card->layout());

    auto* cm_top_row = new QHBoxLayout();
    cm_top_row->setSpacing(8);
    cm_mode_combo_ = new QComboBox(cm_card);
    cm_mode_combo_->addItem(L("Вимк.", "Off"), 0);
    cm_mode_combo_->addItem(L("Звести 1 раз (Match & Lock)", "One-Shot Match & Lock"), 1);
    cm_mode_combo_->addItem(L("Безперервно (Live)", "Continuous Live"), 2);
    cm_mode_combo_->addItem(L("Авто-нормалізація", "Neutral Auto"), 3);

    cm_master_combo_ = new QComboBox(cm_card);
    cm_master_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cm_master_combo_->setMinimumContentsLength(14);

    cm_match_now_btn_ = new QPushButton(L("⚡ Звести всі під еталон", "⚡ Match & Lock All"), cm_card);
    cm_match_now_btn_->setProperty("btn", "primary");
    cm_reset_all_btn_ = new QPushButton(L("Скинути всі", "Reset All"), cm_card);
    cm_leader_badge_ = make_badge(L("Вимк.", "Off"), "stby", cm_card);

    cm_top_row->addWidget(new QLabel(L("Режим:", "Mode:"), cm_card));
    cm_top_row->addWidget(cm_mode_combo_);
    cm_top_row->addWidget(new QLabel(L("★ Еталон:", "★ Master:"), cm_card));
    cm_top_row->addWidget(cm_master_combo_, 1);
    cm_top_row->addWidget(cm_match_now_btn_);
    cm_top_row->addWidget(cm_reset_all_btn_);
    cm_top_row->addWidget(cm_leader_badge_);
    cm_lay->addLayout(cm_top_row);

    cm_allow_phys_chk_ = new QCheckBox(
        L("Фізичне керування ISP/UVC (Експозиція EV + Баланс білого 50 Гц) + точне доведення GPU Oklab",
          "Physical ISP/UVC control (Exposure EV + 50 Hz White Balance) + virtual GPU Oklab refinement"),
        cm_card);
    cm_allow_phys_chk_->setChecked(true);
    cm_lay->addWidget(cm_allow_phys_chk_);

    auto* cm_insp_row = new QHBoxLayout();
    cm_insp_row->setSpacing(8);
    cm_stream_combo_ = new QComboBox(cm_card);
    cm_stream_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cm_stream_combo_->setMinimumContentsLength(14);
    cm_roi_combo_ = new QComboBox(cm_card);
    cm_roi_combo_->addItem(L("ROI: Весь кадр (100%)", "ROI: Full Frame (100%)"), 0);
    cm_roi_combo_->addItem(L("ROI: Центр 50%", "ROI: Center 50%"), 1);
    cm_roi_combo_->addItem(L("ROI: Портрет / Обличчя", "ROI: Portrait / Face"), 2);
    cm_roi_combo_->addItem(L("ROI: Нижня половина", "ROI: Lower Half"), 3);
    cm_roi_combo_->addItem(L("ROI: Власна рамка (Монітор)", "ROI: Custom Rect (Monitor)"), 4);
    cm_stream_info_lbl_ = new QLabel(L("Очікування активних потоків ULLC / LVSP...", "Waiting for active ULLC / LVSP streams..."), cm_card);
    cm_stream_info_lbl_->setProperty("role", "muted");
    cm_reset_cam_btn_ = new QPushButton(L("Скинути камеру", "Reset Camera"), cm_card);
    cm_reset_cam_btn_->setProperty("compact", true);

    cm_insp_row->addWidget(new QLabel(L("Інспектор камери:", "Camera Inspector:"), cm_card));
    cm_insp_row->addWidget(cm_stream_combo_, 1);
    cm_insp_row->addWidget(cm_roi_combo_);
    cm_insp_row->addWidget(cm_stream_info_lbl_, 1);
    cm_insp_row->addWidget(cm_reset_cam_btn_);
    cm_lay->addLayout(cm_insp_row);

    auto make_trim_slider = [&](int min_v, int max_v, int def_v, QSlider*& out_s, QLabel*& out_l) {
        auto* row = new QHBoxLayout();
        row->setSpacing(6);
        out_s = new QSlider(Qt::Horizontal, cm_card);
        out_s->setRange(min_v, max_v);
        out_s->setValue(def_v);
        out_l = new QLabel("0", cm_card);
        out_l->setMinimumWidth(52);
        row->addWidget(out_s, 1);
        row->addWidget(out_l);
        return row;
    };

    auto* cm_grid = new QGridLayout();
    cm_grid->setHorizontalSpacing(14);
    cm_grid->setVerticalSpacing(6);
    cm_grid->addWidget(new QLabel(L("Сила зведення:", "Match Strength:"), cm_card), 0, 0);
    cm_grid->addLayout(make_trim_slider(0, 100, 100, cm_strength_slider_, cm_strength_val_), 0, 1);
    cm_grid->addWidget(new QLabel(L("Поправка EV:", "EV Trim:"), cm_card), 0, 2);
    cm_grid->addLayout(make_trim_slider(-150, 150, 0, cm_ev_slider_, cm_ev_val_), 0, 3);

    cm_grid->addWidget(new QLabel(L("Теплота (ББ):", "Warmth Trim:"), cm_card), 1, 0);
    cm_grid->addLayout(make_trim_slider(-100, 100, 0, cm_temp_slider_, cm_temp_val_), 1, 1);
    cm_grid->addWidget(new QLabel(L("Відтінок (Tint):", "Tint Trim:"), cm_card), 1, 2);
    cm_grid->addLayout(make_trim_slider(-100, 100, 0, cm_tint_slider_, cm_tint_val_), 1, 3);

    cm_grid->addWidget(new QLabel(L("Контраст:", "Contrast Trim:"), cm_card), 2, 0);
    cm_grid->addLayout(make_trim_slider(-50, 50, 0, cm_contrast_slider_, cm_contrast_val_), 2, 1);
    cm_grid->addWidget(new QLabel(L("Насиченість:", "Saturation Trim:"), cm_card), 2, 2);
    cm_grid->addLayout(make_trim_slider(-50, 50, 0, cm_sat_slider_, cm_sat_val_), 2, 3);
    cm_lay->addLayout(cm_grid);

    auto* cm_flags_row = new QHBoxLayout();
    cm_flags_row->setSpacing(14);
    cm_virtual_only_chk_ = new QCheckBox(L("Лише віртуальний GPU (без команд ISP/UVC)", "Virtual GPU Only (no ISP/UVC commands)"), cm_card);
    cm_split_chk_ = new QCheckBox(L("До / Після (Split-Screen — лише поза ефіром PVW)", "Before / After Split (PVW off-air only)"), cm_card);
    cm_bypass_chk_ = new QCheckBox(L("Тимчасово вимкнути для камери (Bypass)", "Bypass for this camera"), cm_card);
    cm_flags_row->addWidget(cm_virtual_only_chk_);
    cm_flags_row->addWidget(cm_split_chk_);
    cm_flags_row->addWidget(cm_bypass_chk_);
    cm_flags_row->addStretch();
    cm_lay->addLayout(cm_flags_row);

    root->addWidget(cm_card);

    // Camera target selector bar
    auto* sel_card = make_card(content);
    auto* sel_lay = new QHBoxLayout();
    sel_lay->setSpacing(10);
    cam_selector_ = new QComboBox(sel_card);
    cam_selector_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cam_selector_->setMinimumContentsLength(14);
    sync_badge_ = make_badge("SyncAck · Rev 1", "ok", sel_card);
    auto* idr_btn = new QPushButton(L("Запит IDR", "Request IDR"), sel_card);
    idr_btn->setProperty("btn", "primary");

    sel_lay->addWidget(new QLabel(L("Цільова камера:", "Target Camera:"), sel_card));
    sel_lay->addWidget(cam_selector_, 1);
    sel_lay->addWidget(sync_badge_);
    sel_lay->addWidget(idr_btn);
    qobject_cast<QVBoxLayout*>(sel_card->layout())->addLayout(sel_lay);
    root->addWidget(sel_card);

    // Two side-by-side protocol cards
    auto* cols = new QHBoxLayout();
    cols->setSpacing(14);

    // Left Card: kCameraControl (Optics, Focus, Zoom, Torch, AE Lock)
    auto* opt_card = make_card(
        content,
        L("Оптика та зйомка (kCameraControl)", "Optics & Shooting (kCameraControl)"),
        L("Дистанційне керування об'єктивом, фокусом, зумом, ліхтариком і експозицією.",
          "Remote control of lens, autofocus/manual focus, zoom, torch, and exposure lock."));
    opt_card->setMinimumWidth(0);
    auto* opt_lay = qobject_cast<QVBoxLayout*>(opt_card->layout());

    auto* lens_row = new QHBoxLayout();
    lens_row->setSpacing(6);
    const QString lens_names[4] = {
        L("Wide", "Wide"),
        L("Ultra Wide", "Ultra Wide"),
        L("Tele", "Tele"),
        L("Front", "Front")
    };
    for (int i = 0; i < 4; ++i) {
        lens_btns_[i] = new QPushButton(lens_names[i], opt_card);
        lens_btns_[i]->setCheckable(true);
        lens_btns_[i]->setProperty("compact", true);
        connect(lens_btns_[i], &QPushButton::clicked, this, [this, i]() {
            for (int k = 0; k < 4; ++k) lens_btns_[k]->setChecked(k == i);
            sendOpticalControl();
        });
        lens_row->addWidget(lens_btns_[i]);
    }
    opt_lay->addLayout(lens_row);

    auto* opt_form = new QFormLayout();
    opt_form->setSpacing(10);

    af_chk_ = new QCheckBox(L("Безперервний автофокус (AF)", "Continuous Auto Focus (AF)"), opt_card);
    auto* foc_row = new QHBoxLayout();
    focus_slider_ = new QSlider(Qt::Horizontal, opt_card);
    focus_slider_->setRange(0, 1000);
    focus_val_ = new QLabel("500", opt_card);
    focus_val_->setMinimumWidth(42);
    foc_row->addWidget(focus_slider_, 1);
    foc_row->addWidget(focus_val_);

    auto* zoom_row = new QHBoxLayout();
    zoom_slider_ = new QSlider(Qt::Horizontal, opt_card);
    zoom_slider_->setRange(100, 1000);
    zoom_val_ = new QLabel("1.00×", opt_card);
    zoom_val_->setMinimumWidth(48);
    zoom_row->addWidget(zoom_slider_, 1);
    zoom_row->addWidget(zoom_val_);

    auto* zoom_presets = new QHBoxLayout();
    zoom_presets->setSpacing(4);
    for (int zx : {100, 200, 300, 500, 1000}) {
        auto* zb = new QPushButton(QString("%1×").arg(zx / 100), opt_card);
        zb->setProperty("compact", true);
        connect(zb, &QPushButton::clicked, this, [this, zx]() { zoom_slider_->setValue(zx); });
        zoom_presets->addWidget(zb);
    }

    quick_quality_ = new QComboBox(opt_card);
    quick_quality_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    quick_quality_->setMinimumContentsLength(8);
    quick_quality_->addItem("360p (Proxy)", 0);
    quick_quality_->addItem("720p HD", 1);
    quick_quality_->addItem("1080p Full HD", 2);
    quick_quality_->addItem("4K UHD (2160p)", 3);

    torch_chk_ = new QCheckBox(L("Ліхтарик / Підсвітка (Torch)", "Torch / LED Light"), opt_card);
    ae_lock_chk_ = new QCheckBox(L("Блокування експозиції (AE Lock)", "Exposure Lock (AE Lock)"), opt_card);

    opt_form->addRow(L("Фокус:", "Focus:"), af_chk_);
    opt_form->addRow(L("Ручний фокус (0..1000):", "Manual Focus (0..1000):"), foc_row);
    opt_form->addRow(L("Зум (1.0×–10.0×):", "Zoom (1.0×–10.0×):"), zoom_row);
    opt_form->addRow("", zoom_presets);
    opt_form->addRow(L("Швидкий пресет якості:", "Quality Preset:"), quick_quality_);
    opt_form->addRow(L("Флаги камери:", "Camera Flags:"), torch_chk_);
    opt_form->addRow("", ae_lock_chk_);
    opt_lay->addLayout(opt_form);
    opt_lay->addStretch();

    // Right Card: Bidirectional kVideoConfigSync
    auto* sync_card = make_card(
        content,
        L("Синхронізація відео (kVideoConfigSync)", "Video Config Sync (kVideoConfigSync)"),
        L("Бейдж камери, колір, кодек, FPS, бітрейт і затримка з Echo-Guard.",
          "Camera badge, accent color, codec, FPS, bitrate, and playout delay with Echo-Guard."));
    sync_card->setMinimumWidth(0);
    auto* sync_lay = qobject_cast<QVBoxLayout*>(sync_card->layout());
    auto* sync_form = new QFormLayout();
    sync_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    sync_form->setSpacing(9);

    auto* badge_row = new QHBoxLayout();
    badge_row->setSpacing(6);
    cam_num_spin_ = new QSpinBox(sync_card);
    cam_num_spin_->setRange(0, 16);
    cam_num_spin_->setSpecialValueText("—");
    cam_num_spin_->setMaximumWidth(56);
    cam_tag_edit_ = new QLineEdit(sync_card);
    cam_tag_edit_->setMaxLength(15);
    cam_tag_edit_->setMinimumWidth(48);
    cam_tag_edit_->setPlaceholderText("CAM 1");
    color_btn_ = new QPushButton(L("Колір", "Color"), sync_card);
    color_btn_->setProperty("compact", true);
    badge_row->addWidget(cam_num_spin_);
    badge_row->addWidget(cam_tag_edit_, 1);
    badge_row->addWidget(color_btn_);

    sync_res_ = new QComboBox(sync_card);
    sync_res_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sync_res_->setMinimumContentsLength(6);
    sync_res_->addItem("360p", 0);
    sync_res_->addItem("720p", 1);
    sync_res_->addItem("1080p", 2);
    sync_res_->addItem("4K (2160p)", 3);

    sync_fps_ = new QComboBox(sync_card);
    sync_fps_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sync_fps_->setMinimumContentsLength(6);
    for (int f : {24, 25, 30, 50, 60}) sync_fps_->addItem(QString("%1 fps").arg(f), f);

    sync_codec_ = new QComboBox(sync_card);
    sync_codec_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sync_codec_->setMinimumContentsLength(6);
    sync_codec_->addItem("LanVid DCT (LVC)", int(CodecType::LanVidDct));
    sync_codec_->addItem("H.264 / AVC", int(CodecType::H264));
    sync_codec_->addItem("H.265 / HEVC", int(CodecType::H265));

    sync_bitrate_kbps_ = new QSpinBox(sync_card);
    sync_bitrate_kbps_->setRange(3000, 150000);
    sync_bitrate_kbps_->setSingleStep(1000);
    sync_bitrate_kbps_->setSuffix(" kbps");

    sync_delay_ms_ = new QSpinBox(sync_card);
    sync_delay_ms_->setRange(5, 500);
    sync_delay_ms_->setSuffix(" ms");

    sync_delay_mode_ = new QComboBox(sync_card);
    sync_delay_mode_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sync_delay_mode_->setMinimumContentsLength(6);
    sync_delay_mode_->addItem(L("Фіксована (Ethernet)", "Fixed (Ethernet)"), 1);
    sync_delay_mode_->addItem(L("Адаптивний (Wi-Fi)", "Adaptive (Wi-Fi)"), 0);

    sync_form->addRow(L("Бейдж:", "Badge:"), badge_row);
    sync_form->addRow(L("Роздільність:", "Resolution:"), sync_res_);
    sync_form->addRow("FPS:", sync_fps_);
    sync_form->addRow(L("Кодек:", "Codec:"), sync_codec_);
    sync_form->addRow(L("Бітрейт:", "Bitrate:"), sync_bitrate_kbps_);
    sync_form->addRow(L("Затримка:", "Playout Delay:"), sync_delay_ms_);
    sync_form->addRow(L("Буфер:", "Delay Mode:"), sync_delay_mode_);
    sync_lay->addLayout(sync_form);

    auto* sync_btns = new QHBoxLayout();
    rev_label_ = new QLabel("Rev 1 · Origin 1", sync_card);
    rev_label_->setProperty("role", "muted");
    auto* apply_sync_btn = new QPushButton(L("Синхронізувати", "Apply & Sync"), sync_card);
    apply_sync_btn->setProperty("btn", "primary");
    sync_btns->addWidget(rev_label_);
    sync_btns->addStretch();
    sync_btns->addWidget(apply_sync_btn);
    sync_lay->addLayout(sync_btns);
    sync_lay->addStretch();

    cols->addWidget(opt_card, 1);
    cols->addWidget(sync_card, 1);
    root->addLayout(cols);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Signals
    connect(cam_selector_, &QComboBox::currentIndexChanged, this, [this]() {
        if (loading_) return;
        loadCameraState(currentCameraId());
    });
    connect(idr_btn, &QPushButton::clicked, this, [this]() {
        backend_.request_camera_keyframe(currentCameraId());
    });
    connect(af_chk_, &QCheckBox::toggled, this, [this](bool on) {
        focus_slider_->setEnabled(!on);
        sendOpticalControl();
    });
    connect(focus_slider_, &QSlider::valueChanged, this, [this](int v) {
        focus_val_->setText(QString::number(v));
        sendOpticalControl();
    });
    connect(zoom_slider_, &QSlider::valueChanged, this, [this](int v) {
        zoom_val_->setText(QString("%1×").arg(double(v) / 100.0, 0, 'f', 2));
        sendOpticalControl();
    });
    connect(quick_quality_, &QComboBox::currentIndexChanged, this, [this]() { sendOpticalControl(); });
    connect(torch_chk_, &QCheckBox::toggled, this, [this]() { sendOpticalControl(); });
    connect(ae_lock_chk_, &QCheckBox::toggled, this, [this]() { sendOpticalControl(); });

    connect(color_btn_, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(badge_color_, this, L("Колір бейджа камери", "Camera Badge Accent Color"));
        if (c.isValid()) {
            badge_color_ = c;
            updateColorButton();
        }
    });
    connect(apply_sync_btn, &QPushButton::clicked, this, [this]() { sendVideoConfigSync(); });

    // Studio Auto Camera Match signals
    connect(cm_mode_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (cm_loading_) return;
        global_color_match_bridge().set_mode(cm_mode_combo_->currentData().toInt());
        persistAutoColorGlobals();
        refreshAutoColorMatchUi();
    });
    connect(cm_master_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (cm_loading_) return;
        const uint16_t msid = uint16_t(cm_master_combo_->currentData().toUInt());
        if (msid != 0u) {
            global_color_match_bridge().set_master_stream_id(msid);
            persistAutoColorGlobals();
            refreshAutoColorMatchUi();
        }
    });
    connect(cm_match_now_btn_, &QPushButton::clicked, this, [this]() {
        global_color_match_bridge().trigger_one_shot();
        persistAutoColorGlobals();
        refreshAutoColorMatchUi();
    });
    connect(cm_reset_all_btn_, &QPushButton::clicked, this, [this]() {
        global_color_match_bridge().trigger_reset_all();
        persistAutoColorGlobals();
        refreshAutoColorMatchUi();
    });
    connect(cm_allow_phys_chk_, &QCheckBox::toggled, this, [this](bool on) {
        if (cm_loading_) return;
        global_color_match_bridge().set_allow_physical(on);
        persistAutoColorGlobals();
    });
    connect(cm_stream_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (cm_loading_) return;
        const uint16_t sid = uint16_t(cm_stream_combo_->currentData().toUInt());
        cm_loaded_sid_ = 0u;
        loadSelectedAutoColorTrim(sid);
    });
    connect(cm_roi_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (cm_loading_) return;
        pushAutoColorTrim();
    });
    for (QSlider* sl : {cm_strength_slider_, cm_ev_slider_, cm_temp_slider_,
                        cm_tint_slider_, cm_contrast_slider_, cm_sat_slider_}) {
        connect(sl, &QSlider::valueChanged, this, [this]() { pushAutoColorTrim(); });
    }
    connect(cm_virtual_only_chk_, &QCheckBox::toggled, this, [this]() { pushAutoColorTrim(); });
    connect(cm_split_chk_, &QCheckBox::toggled, this, [this]() { pushAutoColorTrim(); });
    connect(cm_bypass_chk_, &QCheckBox::toggled, this, [this]() { pushAutoColorTrim(); });
    connect(cm_reset_cam_btn_, &QPushButton::clicked, this, [this]() {
        const uint16_t sid = uint16_t(cm_stream_combo_->currentData().toUInt());
        if (sid != 0u) {
            global_color_match_bridge().reset_stream(sid);
            cm_loaded_sid_ = 0u;
            loadSelectedAutoColorTrim(sid);
            refreshAutoColorMatchUi();
        }
    });

    cm_timer_ = new QTimer(this);
    cm_timer_->setInterval(300);
    connect(cm_timer_, &QTimer::timeout, this, [this]() {
        if (!backend_.is_live_sdk()) {
            global_color_match_bridge().tick_service();
        }
        if (isVisible()) {
            refreshAutoColorMatchUi();
        }
    });
    cm_timer_->start();

    refresh();
}

uint32_t CameraControlPage::currentCameraId() const {
    return uint32_t(cam_selector_->currentData().toUInt());
}

void CameraControlPage::selectCamera(uint32_t camera_id) {
    refresh();
    const int idx = cam_selector_->findData(camera_id);
    if (idx >= 0) {
        cam_selector_->setCurrentIndex(idx);
        loadCameraState(camera_id);
    }
}

void CameraControlPage::updateColorButton() {
    color_btn_->setStyleSheet(QString("background-color: %1; color: #ffffff; font-weight: 600;")
                                  .arg(badge_color_.name()));
}

void CameraControlPage::loadCameraState(uint32_t camera_id) {
    if (camera_id == 0) return;
    loading_ = true;

    const auto ctl = backend_.camera_control_state(camera_id);
    for (int i = 0; i < 4; ++i) lens_btns_[i]->setChecked(int(ctl.lens) == i);
    af_chk_->setChecked(ctl.focus_auto);
    focus_slider_->setEnabled(!ctl.focus_auto);
    focus_slider_->setValue(ctl.focus_pos);
    focus_val_->setText(QString::number(ctl.focus_pos));
    zoom_slider_->setValue(ctl.zoom_x100);
    zoom_val_->setText(QString("%1×").arg(double(ctl.zoom_x100) / 100.0, 0, 'f', 2));
    quick_quality_->setCurrentIndex(int(ctl.quality));
    torch_chk_->setChecked(ctl.torch_enabled);
    ae_lock_chk_->setChecked(ctl.exposure_locked);

    const auto vcs = backend_.video_config_sync_state(camera_id);
    cam_num_spin_->setValue(vcs.assigned_cam_number);
    cam_tag_edit_->setText(QString::fromStdString(vcs.assigned_cam_tag));
    badge_color_ = QColor(vcs.badge_accent_rgba[0], vcs.badge_accent_rgba[1],
                          vcs.badge_accent_rgba[2], vcs.badge_accent_rgba[3]);
    updateColorButton();
    sync_res_->setCurrentIndex(int(vcs.resolution_preset));
    const int fidx = sync_fps_->findData(int(vcs.target_fps));
    sync_fps_->setCurrentIndex(fidx >= 0 ? fidx : 4);
    sync_codec_->setCurrentIndex(int(vcs.codec));
    sync_bitrate_kbps_->setValue(int(vcs.bitrate_kbps));
    sync_delay_ms_->setValue(vcs.video_delay_ms);
    sync_delay_mode_->setCurrentIndex(vcs.fixed_delay_mode ? 0 : 1);

    rev_label_->setText(QString("Revision: %1 · Origin: %2").arg(vcs.config_revision).arg(vcs.origin_id));
    sync_badge_->setText(vcs.sync_ack ? QString("SyncAck · Rev %1").arg(vcs.config_revision)
                                      : L("Очікує SyncAck", "Pending SyncAck"));
    set_badge_role(sync_badge_, vcs.sync_ack ? "ok" : "warn");

    loading_ = false;
}

void CameraControlPage::sendOpticalControl() {
    if (loading_) return;
    const uint32_t cid = currentCameraId();
    if (cid == 0) return;
    CameraControlState ctl = backend_.camera_control_state(cid);
    for (int i = 0; i < 4; ++i) {
        if (lens_btns_[i]->isChecked()) ctl.lens = CameraLens(i);
    }
    ctl.focus_auto = af_chk_->isChecked();
    ctl.focus_pos = uint16_t(focus_slider_->value());
    ctl.zoom_x100 = uint16_t(zoom_slider_->value());
    ctl.quality = QualityPreset(quick_quality_->currentData().toInt());
    ctl.torch_enabled = torch_chk_->isChecked();
    ctl.exposure_locked = ae_lock_chk_->isChecked();
    backend_.send_camera_control(ctl);
}

void CameraControlPage::sendVideoConfigSync() {
    const uint32_t cid = currentCameraId();
    if (cid == 0) return;
    VideoConfigSyncState vcs = backend_.video_config_sync_state(cid);
    vcs.camera_id = cid;
    vcs.assigned_cam_number = uint8_t(cam_num_spin_->value());
    vcs.assigned_cam_tag = cam_tag_edit_->text().trimmed().toStdString();
    vcs.has_badge_color = true;
    vcs.badge_accent_rgba = {uint8_t(badge_color_.red()), uint8_t(badge_color_.green()),
                             uint8_t(badge_color_.blue()), 255};
    vcs.resolution_preset = QualityPreset(sync_res_->currentData().toInt());
    vcs.target_fps = uint8_t(sync_fps_->currentData().toInt());
    vcs.codec = CodecType(sync_codec_->currentData().toInt());
    vcs.bitrate_kbps = uint32_t(sync_bitrate_kbps_->value());
    vcs.video_delay_ms = uint16_t(sync_delay_ms_->value());
    vcs.fixed_delay_mode = sync_delay_mode_->currentData().toInt() != 0;
    for (int i = 0; i < 4; ++i) {
        if (lens_btns_[i]->isChecked()) vcs.camera_lens = CameraLens(i);
    }
    backend_.send_video_config_sync(vcs);
    loadCameraState(cid);
}

void CameraControlPage::refresh() {
    const auto cams = backend_.tally_cameras();
    const uint32_t prev_id = currentCameraId();

    bool list_changed = (cam_selector_->count() != int(cams.size()));
    if (!list_changed) {
        for (int i = 0; i < int(cams.size()); ++i) {
            if (cam_selector_->itemData(i).toUInt() != cams[size_t(i)].camera_id) {
                list_changed = true;
                break;
            }
        }
    }

    if (list_changed) {
        loading_ = true;
        cam_selector_->clear();
        for (const auto& c : cams) {
            cam_selector_->addItem(
                QString("%1 (%2 · ID %3)").arg(QString::fromStdString(c.label))
                    .arg(QString::fromStdString(c.address))
                    .arg(c.camera_id),
                c.camera_id);
        }
        int idx = cam_selector_->findData(prev_id);
        if (idx < 0 && cam_selector_->count() > 0) idx = 0;
        if (idx >= 0) cam_selector_->setCurrentIndex(idx);
        loading_ = false;
        if (idx >= 0) loadCameraState(currentCameraId());
    }

    if (cams.empty()) {
        const auto ic = backend_.intercom_live_state();
        const auto tcfg = backend_.settings().tally_intercom;
        if (!ic.server_running && tcfg.enabled) {
            sync_badge_->setText(L("Порт :%1 зайнятий (LanVid Intercom?)", "Port :%1 busy (LanVid Intercom?)")
                                     .arg(tcfg.bind_port));
            set_badge_role(sync_badge_, "pgm");
        } else {
            sync_badge_->setText(L("Немає камер (Tally :%1)", "No cameras (Tally :%1)")
                                     .arg(ic.bound_port ? ic.bound_port : tcfg.bind_port));
            set_badge_role(sync_badge_, "stby");
        }
    }

    refreshAutoColorMatchUi();
}

void CameraControlPage::persistAutoColorGlobals() {
    const auto gs = global_color_match_bridge().global_snapshot();
    auto s = backend_.settings();
    s.auto_color_match.mode = gs.mode;
    if (gs.master_stream_id != 0u) {
        s.auto_color_match.master_stream_id = gs.master_stream_id;
    }
    s.auto_color_match.allow_physical_ctrl = gs.allow_physical;
    backend_.apply_settings(s);
}

void CameraControlPage::loadSelectedAutoColorTrim(uint16_t stream_id) {
    if (stream_id == 0u) return;
    const auto streams = global_color_match_bridge().list_streams();
    const AutoColorStreamSnapshot* found = nullptr;
    for (const auto& s : streams) {
        if (s.stream_id == stream_id) {
            found = &s;
            break;
        }
    }
    if (!found) return;
    cm_loading_ = true;
    cm_loaded_sid_ = stream_id;
    for (int k = 0; k < 4; ++k) cm_custom_roi_[k] = found->trim.roi_rect[k];

    auto near_rect = [&](float x0, float y0, float x1, float y1) {
        return std::fabs(found->trim.roi_rect[0] - x0) < 0.02f &&
               std::fabs(found->trim.roi_rect[1] - y0) < 0.02f &&
               std::fabs(found->trim.roi_rect[2] - x1) < 0.02f &&
               std::fabs(found->trim.roi_rect[3] - y1) < 0.02f;
    };
    int roi_idx = 4;
    if (near_rect(0.0f, 0.0f, 1.0f, 1.0f)) roi_idx = 0;
    else if (near_rect(0.25f, 0.25f, 0.75f, 0.75f)) roi_idx = 1;
    else if (near_rect(0.30f, 0.15f, 0.70f, 0.80f)) roi_idx = 2;
    else if (near_rect(0.15f, 0.45f, 0.85f, 0.95f)) roi_idx = 3;
    cm_roi_combo_->setCurrentIndex(roi_idx);

    cm_strength_slider_->setValue(int(std::round(found->trim.strength * 100.0f)));
    cm_strength_val_->setText(QString("%1%").arg(cm_strength_slider_->value()));
    cm_ev_slider_->setValue(int(std::round(found->trim.ev_trim * 100.0f)));
    cm_ev_val_->setText(QString("%1%2 EV").arg(found->trim.ev_trim >= 0.0f ? "+" : "")
                            .arg(double(found->trim.ev_trim), 0, 'f', 2));
    cm_temp_slider_->setValue(int(std::round(found->trim.temp_trim * 100.0f)));
    cm_temp_val_->setText(QString::number(double(found->trim.temp_trim), 'f', 2));
    cm_tint_slider_->setValue(int(std::round(found->trim.tint_trim * 100.0f)));
    cm_tint_val_->setText(QString::number(double(found->trim.tint_trim), 'f', 2));
    cm_contrast_slider_->setValue(int(std::round(found->trim.contrast_trim * 100.0f)));
    cm_contrast_val_->setText(QString::number(double(found->trim.contrast_trim), 'f', 2));
    cm_sat_slider_->setValue(int(std::round(found->trim.saturation_trim * 100.0f)));
    cm_sat_val_->setText(QString::number(double(found->trim.saturation_trim), 'f', 2));

    cm_virtual_only_chk_->setChecked(found->trim.virtual_only);
    cm_split_chk_->setEnabled(!found->is_on_air_pgm);
    cm_split_chk_->setChecked(!found->is_on_air_pgm && found->trim.preview_split);
    cm_bypass_chk_->setChecked(found->trim.bypass);
    cm_loading_ = false;
}

void CameraControlPage::pushAutoColorTrim() {
    if (cm_loading_) return;
    const uint16_t sid = uint16_t(cm_stream_combo_->currentData().toUInt());
    if (sid == 0u) return;

    AutoColorStreamTrim tr{};
    switch (cm_roi_combo_->currentData().toInt()) {
        case 0: tr.roi_rect[0] = 0.0f;  tr.roi_rect[1] = 0.0f;  tr.roi_rect[2] = 1.0f;  tr.roi_rect[3] = 1.0f;  break;
        case 1: tr.roi_rect[0] = 0.25f; tr.roi_rect[1] = 0.25f; tr.roi_rect[2] = 0.75f; tr.roi_rect[3] = 0.75f; break;
        case 2: tr.roi_rect[0] = 0.30f; tr.roi_rect[1] = 0.15f; tr.roi_rect[2] = 0.70f; tr.roi_rect[3] = 0.80f; break;
        case 3: tr.roi_rect[0] = 0.15f; tr.roi_rect[1] = 0.45f; tr.roi_rect[2] = 0.85f; tr.roi_rect[3] = 0.95f; break;
        default:
            for (int k = 0; k < 4; ++k) tr.roi_rect[k] = cm_custom_roi_[k];
            break;
    }
    for (int k = 0; k < 4; ++k) cm_custom_roi_[k] = tr.roi_rect[k];

    tr.strength        = float(cm_strength_slider_->value()) * 0.01f;
    tr.ev_trim         = float(cm_ev_slider_->value()) * 0.01f;
    tr.temp_trim       = float(cm_temp_slider_->value()) * 0.01f;
    tr.tint_trim       = float(cm_tint_slider_->value()) * 0.01f;
    tr.contrast_trim   = float(cm_contrast_slider_->value()) * 0.01f;
    tr.saturation_trim = float(cm_sat_slider_->value()) * 0.01f;
    tr.virtual_only    = cm_virtual_only_chk_->isChecked();
    tr.preview_split   = cm_split_chk_->isEnabled() && cm_split_chk_->isChecked();
    tr.bypass          = cm_bypass_chk_->isChecked();

    cm_strength_val_->setText(QString("%1%").arg(cm_strength_slider_->value()));
    cm_ev_val_->setText(QString("%1%2 EV").arg(tr.ev_trim >= 0.0f ? "+" : "").arg(double(tr.ev_trim), 0, 'f', 2));
    cm_temp_val_->setText(QString::number(double(tr.temp_trim), 'f', 2));
    cm_tint_val_->setText(QString::number(double(tr.tint_trim), 'f', 2));
    cm_contrast_val_->setText(QString::number(double(tr.contrast_trim), 'f', 2));
    cm_sat_val_->setText(QString::number(double(tr.saturation_trim), 'f', 2));

    global_color_match_bridge().write_stream_trim(sid, tr);
}

void CameraControlPage::refreshAutoColorMatchUi() {
    const auto gs = global_color_match_bridge().global_snapshot();
    const auto streams = global_color_match_bridge().list_streams();

    cm_loading_ = true;
    const int midx = cm_mode_combo_->findData(gs.mode);
    if (midx >= 0 && cm_mode_combo_->currentIndex() != midx) {
        cm_mode_combo_->setCurrentIndex(midx);
    }
    if (cm_allow_phys_chk_->isChecked() != gs.allow_physical) {
        cm_allow_phys_chk_->setChecked(gs.allow_physical);
    }

    if (gs.mode == 0) {
        cm_leader_badge_->setText(L("Вимк.", "Off"));
        set_badge_role(cm_leader_badge_, "stby");
    } else if (gs.reference_hold) {
        cm_leader_badge_->setText(L("Утримання еталона", "Reference Hold"));
        set_badge_role(cm_leader_badge_, "warn");
    } else if (gs.mode == 1 && gs.one_shot_stage == 2u) {
        cm_leader_badge_->setText(L("Зафіксовано (Locked)", "Locked"));
        set_badge_role(cm_leader_badge_, "ok");
    } else if (gs.mode == 1 && gs.one_shot_stage == 1u) {
        cm_leader_badge_->setText(L("Зведення ISP...", "Settling ISP..."));
        set_badge_role(cm_leader_badge_, "warn");
    } else {
        cm_leader_badge_->setText(gs.self_is_leader
                                      ? L("Активно · Лідер OBS", "Active · OBS Leader")
                                      : L("Активно · Лідер Monitor", "Active · Monitor Leader"));
        set_badge_role(cm_leader_badge_, "ok");
    }

    bool list_diff = (cm_master_combo_->count() != int(streams.size()));
    if (!list_diff) {
        for (int i = 0; i < int(streams.size()); ++i) {
            if (cm_master_combo_->itemData(i).toUInt() != streams[size_t(i)].stream_id) {
                list_diff = true;
                break;
            }
        }
    }

    const uint16_t prev_insp_sid = uint16_t(cm_stream_combo_->currentData().toUInt());
    if (list_diff) {
        cm_master_combo_->clear();
        cm_stream_combo_->clear();
        for (const auto& s : streams) {
            const QString label = QString("%1%2 (#%3)")
                                      .arg(s.is_master ? "★ " : "")
                                      .arg(QString::fromStdString(s.name))
                                      .arg(s.stream_id);
            cm_master_combo_->addItem(label, uint(s.stream_id));
            cm_stream_combo_->addItem(label, uint(s.stream_id));
        }
        int sidx = cm_stream_combo_->findData(uint(prev_insp_sid));
        if (sidx < 0 && cm_stream_combo_->count() > 0) sidx = 0;
        if (sidx >= 0) cm_stream_combo_->setCurrentIndex(sidx);
    } else {
        for (int i = 0; i < int(streams.size()); ++i) {
            const auto& s = streams[size_t(i)];
            const QString label = QString("%1%2 (#%3)")
                                      .arg(s.is_master ? "★ " : "")
                                      .arg(QString::fromStdString(s.name))
                                      .arg(s.stream_id);
            if (cm_master_combo_->itemText(i) != label) cm_master_combo_->setItemText(i, label);
            if (cm_stream_combo_->itemText(i) != label) cm_stream_combo_->setItemText(i, label);
        }
    }

    const int master_idx = cm_master_combo_->findData(uint(gs.master_stream_id));
    if (master_idx >= 0 && cm_master_combo_->currentIndex() != master_idx) {
        cm_master_combo_->setCurrentIndex(master_idx);
    }
    cm_master_combo_->setEnabled(gs.mode != 3 && !streams.empty());

    const uint16_t cur_sid = uint16_t(cm_stream_combo_->currentData().toUInt());
    cm_loading_ = false;

    if (cur_sid == 0u || streams.empty()) {
        cm_stream_info_lbl_->setText(L("Немає активних потоків камер у SHM", "No active camera streams in SHM"));
        return;
    }

    if (cm_loaded_sid_ != cur_sid) {
        loadSelectedAutoColorTrim(cur_sid);
    }

    for (const auto& s : streams) {
        if (s.stream_id != cur_sid) continue;
        // Enforce PGM Live Broadcast guard on Split-Screen checkbox in real time
        if (s.is_on_air_pgm) {
            if (cm_split_chk_->isChecked() || cm_split_chk_->isEnabled()) {
                QSignalBlocker blk(cm_split_chk_);
                cm_split_chk_->setChecked(false);
                cm_split_chk_->setEnabled(false);
            }
        } else if (!cm_split_chk_->isEnabled()) {
            cm_split_chk_->setEnabled(true);
        }

        QString info;
        if (s.is_master) {
            info = L("★ ЕТАЛОННА КАМЕРА (0.000 dE)", "★ MASTER CAMERA (0.000 dE)");
        } else if (s.hdmi_raw_only) {
            info = QString("HDMI Raw → 100% GPU | dE: %1 → %2")
                       .arg(double(s.raw_delta_e_ok), 0, 'f', 3)
                       .arg(double(s.delta_e_ok), 0, 'f', 3);
        } else {
            info = QString("ISP EV %1%2 · %3K | dE: %4 → %5")
                       .arg(s.applied_ev_x100 >= 0 ? "+" : "")
                       .arg(double(s.applied_ev_x100) * 0.01, 0, 'f', 2)
                       .arg(s.applied_wb_k ? s.applied_wb_k : 5500u)
                       .arg(double(s.raw_delta_e_ok), 0, 'f', 3)
                       .arg(double(s.delta_e_ok), 0, 'f', 3);
        }
        if (s.is_on_air_pgm) info += " · [PGM ON AIR]";
        cm_stream_info_lbl_->setText(info);
        break;
    }
}

}  // namespace obs_lanvid::ui
