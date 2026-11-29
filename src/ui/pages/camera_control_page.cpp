#include "ui/pages/camera_control_page.hpp"

#include <QColorDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QVBoxLayout>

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
    sync_bitrate_kbps_->setRange(5000, 150000);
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
}

}  // namespace obs_lanvid::ui
