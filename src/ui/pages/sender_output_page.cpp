#include "ui/pages/sender_output_page.hpp"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"
#include "ui/theme/lanvid_theme.hpp"

namespace obs_lanvid::ui {

SenderChannelEditor::SenderChannelEditor(ILanVidBackend& backend, bool is_preview, QWidget* parent)
    : QWidget(parent), backend_(backend), is_preview_(is_preview) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(12);

    // Action Bar
    auto* top_card = make_card(this);
    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(10);
    toggle_tx_btn_ = new QPushButton(L("Почати передачу LanVid", "Start LanVid Output"), top_card);
    toggle_tx_btn_->setProperty("btn", "success");
    live_badge_ = make_badge(L("Зупинено", "Stopped"), "stby", top_card);
    force_idr_btn_ = new QPushButton(L("Примусовий IDR-кадр", "Force IDR Keyframe"), top_card);

    top_row->addWidget(toggle_tx_btn_);
    top_row->addWidget(live_badge_);
    top_row->addStretch();
    top_row->addWidget(force_idr_btn_);
    qobject_cast<QVBoxLayout*>(top_card->layout())->addLayout(top_row);
    root->addWidget(top_card);

    // Grid of cards: Destination & NIC | Video & Codec
    auto* row1 = new QHBoxLayout();
    row1->setSpacing(12);

    auto* dst_card = make_card(this, L("Призначення та мережа (TX)", "Destination & Network (TX)"));
    auto* dst_form = new QFormLayout();
    dst_form->setSpacing(8);

    dest_ip_ = new QLineEdit(dst_card);
    dest_port_ = new QSpinBox(dst_card);
    dest_port_->setRange(1, 65535);
    dest_port_->setPrefix("UDP :");

    auto* peer_row = new QHBoxLayout();
    lan_peer_combo_ = new QComboBox(dst_card);
    lan_peer_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    lan_peer_combo_->setMinimumContentsLength(8);
    auto* apply_peer_btn = new QPushButton(L("Обрати", "Pick"), dst_card);
    apply_peer_btn->setProperty("compact", true);
    auto* add_fanout_btn = new QPushButton("+ Fan-Out", dst_card);
    add_fanout_btn->setProperty("compact", true);
    peer_row->addWidget(lan_peer_combo_, 1);
    peer_row->addWidget(apply_peer_btn);
    peer_row->addWidget(add_fanout_btn);

    auto* extra_row = new QHBoxLayout();
    extra_dsts_edit_ = new QLineEdit(dst_card);
    extra_dsts_edit_->setPlaceholderText("198.51.100.10:5008, 239.255.42.1:5006");
    extra_dsts_edit_->setToolTip(
        L("Одночасна передача на кілька приймачів без повторного кодування (ip:port через кому або multicast 239.x.x.x)",
          "Zero-re-encode simultaneous UDP fan-out to additional receivers (comma-separated ip:port or multicast 239.x.x.x)"));
    auto* apply_extra_btn = new QPushButton(L("Заст.", "Apply"), dst_card);
    apply_extra_btn->setProperty("compact", true);
    extra_row->addWidget(extra_dsts_edit_, 1);
    extra_row->addWidget(apply_extra_btn);

    primary_nic_ = new QComboBox(dst_card);
    primary_nic_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    primary_nic_->setMinimumContentsLength(8);
    secondary_nic_ = new QComboBox(dst_card);
    secondary_nic_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    secondary_nic_->setMinimumContentsLength(8);

    dst_form->addRow(L("IP одержувача:", "Destination IP:"), dest_ip_);
    dst_form->addRow(L("UDP-порт:", "Destination Port:"), dest_port_);
    dst_form->addRow(L("Швидкий вибір з LAN:", "Pick from LAN:"), peer_row);
    dst_form->addRow(L("Дод. приймачі (Fan-Out):", "Extra Receivers (Fan-Out):"), extra_row);
    dst_form->addRow(L("Основний NIC:", "Primary NIC:"), primary_nic_);
    dst_form->addRow(L("Резервний NIC (1+1):", "Secondary NIC (1+1):"), secondary_nic_);
    qobject_cast<QVBoxLayout*>(dst_card->layout())->addLayout(dst_form);

    auto* vid_card = make_card(this, L("Кодек та параметри відео", "Codec & Video Parameters"));
    auto* vid_lay = qobject_cast<QVBoxLayout*>(vid_card->layout());
    auto* vid_form = new QFormLayout();
    vid_form->setSpacing(8);

    auto* codec_row = new QHBoxLayout();
    codec_combo_ = new QComboBox(vid_card);
    codec_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    codec_combo_->setMinimumContentsLength(10);
    codec_combo_->addItem("LanVid DCT (LVC · <2 ms)", int(CodecType::LanVidDct));
    codec_combo_->addItem("H.264 / AVC (Zero-Latency)", int(CodecType::H264));
    codec_combo_->addItem("H.265 / HEVC (Zero-Latency)", int(CodecType::H265));
    hw_badge_ = make_badge("SIMD", "hw", vid_card);
    codec_row->addWidget(codec_combo_, 1);
    codec_row->addWidget(hw_badge_);

    match_obs_chk_ = new QCheckBox(L("Як у виході OBS (розмір і FPS)",
                                     "Match OBS output resolution & FPS"), vid_card);
    auto* res_row = new QHBoxLayout();
    res_row->setSpacing(4);
    width_spin_ = new QSpinBox(vid_card);
    width_spin_->setRange(320, 7680);
    height_spin_ = new QSpinBox(vid_card);
    height_spin_->setRange(240, 4320);
    fps_spin_ = new QDoubleSpinBox(vid_card);
    fps_spin_->setRange(1.0, 240.0);
    fps_spin_->setDecimals(1);
    fps_spin_->setSuffix(" fps");
    res_row->addWidget(width_spin_, 1);
    res_row->addWidget(new QLabel("×", vid_card));
    res_row->addWidget(height_spin_, 1);
    res_row->addWidget(fps_spin_, 1);

    input_fmt_combo_ = new QComboBox(vid_card);
    input_fmt_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    input_fmt_combo_->setMinimumContentsLength(10);
    input_fmt_combo_->addItem("NV12 (Zero-Copy GPU)", int(PixelFormat::Nv12));
    input_fmt_combo_->addItem("I420 (Zero-RGB 4:2:0)", int(PixelFormat::I420));
    input_fmt_combo_->addItem("BGRA8888", int(PixelFormat::Bgra8888));
    input_fmt_combo_->addItem("RGBA8888", int(PixelFormat::Rgba8888));

    vid_form->addRow(L("Кодек:", "Codec:"), codec_row);
    vid_form->addRow("", match_obs_chk_);
    vid_form->addRow(L("Розмір / FPS:", "Size / FPS:"), res_row);
    vid_form->addRow(L("Вхідний формат:", "Input Pixel Path:"), input_fmt_combo_);
    vid_lay->addLayout(vid_form);

    // Dynamic LVC DCT params
    dct_group_ = new QWidget(vid_card);
    auto* dct_form = new QFormLayout(dct_group_);
    dct_form->setContentsMargins(0, 4, 0, 0);
    auto* q_row = new QHBoxLayout();
    quality_slider_ = new QSlider(Qt::Horizontal, dct_group_);
    quality_slider_->setRange(1, 100);
    quality_val_ = new QLabel("80", dct_group_);
    quality_val_->setMinimumWidth(34);
    q_row->addWidget(quality_slider_, 1);
    q_row->addWidget(quality_val_);
    chroma_combo_ = new QComboBox(dct_group_);
    chroma_combo_->addItem("4:2:0 (YCbCr)", int(ChromaFormat::Yuv420));
    chroma_combo_->addItem("4:2:2 (Studio)", int(ChromaFormat::Yuv422));
    chroma_combo_->addItem("4:4:4 (Full Chroma)", int(ChromaFormat::Yuv444));
    slice_h_combo_ = new QComboBox(dct_group_);
    for (int sh : {8, 16, 32}) slice_h_combo_->addItem(QString("%1 px").arg(sh), sh);
    dct_form->addRow(L("Якість LVC (1–100, live):", "LVC Quality (1–100, live):"), q_row);
    dct_form->addRow(L("Субдискретизація:", "Chroma Subsampling:"), chroma_combo_);
    dct_form->addRow(L("Висота слайсу:", "Slice Height:"), slice_h_combo_);
    vid_lay->addWidget(dct_group_);

    // Dynamic H.264 / H.265 params
    hw_group_ = new QWidget(vid_card);
    auto* hw_form = new QFormLayout(hw_group_);
    hw_form->setContentsMargins(0, 4, 0, 0);
    bitrate_spin_ = new QSpinBox(hw_group_);
    bitrate_spin_->setRange(250, 150000);
    bitrate_spin_->setSingleStep(500);
    bitrate_spin_->setSuffix(" kbps");
    keyint_spin_ = new QSpinBox(hw_group_);
    keyint_spin_->setRange(1, 600);
    keyint_spin_->setSuffix(L(" кадрів", " frames"));
    hw_form->addRow(L("Цільовий бітрейт (live):", "Target Bitrate (live):"), bitrate_spin_);
    hw_form->addRow(L("Інтервал IDR:", "Keyframe Interval:"), keyint_spin_);
    vid_lay->addWidget(hw_group_);

    row1->addWidget(dst_card, 1);
    row1->addWidget(vid_card, 1);
    root->addLayout(row1);

    // Row 2: AIMD & Transport | Stereo Audio TX
    auto* row2 = new QHBoxLayout();
    row2->setSpacing(12);

    auto* tr_card = make_card(this, L("AIMD, XOR FEC та транспорт (LVSP v1)", "AIMD, XOR FEC & Transport (LVSP v1)"));
    auto* tr_form = new QFormLayout();
    tr_form->setSpacing(8);

    aimd_chk_ = new QCheckBox(L("Увімкнути адаптивну якість / бітрейт (AIMD)", "Enable Adaptive Quality / Bitrate (AIMD)"), tr_card);
    auto* qrange = new QHBoxLayout();
    q_min_spin_ = new QSpinBox(tr_card);
    q_min_spin_->setRange(1, 100);
    q_min_spin_->setPrefix("Q min: ");
    q_max_spin_ = new QSpinBox(tr_card);
    q_max_spin_->setRange(1, 100);
    q_max_spin_->setPrefix("Q max: ");
    qrange->addWidget(q_min_spin_);
    qrange->addWidget(q_max_spin_);

    fec_spin_ = new QSpinBox(tr_card);
    fec_spin_->setRange(0, 16);
    fec_spin_->setSpecialValueText(L("0 (Вимкнено)", "0 (Off)"));
    fec_spin_->setToolTip(L("1 XOR-пакет парності на групу; 6–8 рекомендовано для Wi-Fi",
                            "1 XOR parity packet per group; 6–8 recommended for Wi-Fi"));

    mtu_spin_ = new QSpinBox(tr_card);
    mtu_spin_->setRange(256, 9000);
    mtu_spin_->setSuffix(" B");

    crc_chk_ = new QCheckBox(L("Перевірка цілісності CRC32C (Castagnoli)", "CRC32C Integrity Checksum"), tr_card);

    pace_spin_ = new QDoubleSpinBox(tr_card);
    pace_spin_->setRange(0.0, 2000.0);
    pace_spin_->setSuffix(" Mbps");
    pace_spin_->setSpecialValueText(L("0 (Без ліміту)", "0 (Unpaced)"));

    threads_spin_ = new QSpinBox(tr_card);
    threads_spin_->setRange(0, 64);
    threads_spin_->setSpecialValueText(L("0 (Авто)", "0 (Auto)"));

    tr_form->addRow("", aimd_chk_);
    tr_form->addRow(L("Діапазон AIMD:", "AIMD Range:"), qrange);
    tr_form->addRow(L("Група XOR FEC (live):", "XOR FEC Group (live):"), fec_spin_);
    tr_form->addRow("MTU:", mtu_spin_);
    tr_form->addRow("", crc_chk_);
    tr_form->addRow(L("Pacing (ліміт):", "Bitrate Pacing:"), pace_spin_);
    tr_form->addRow(L("Потоки кодування:", "Encode Threads:"), threads_spin_);
    qobject_cast<QVBoxLayout*>(tr_card->layout())->addLayout(tr_form);

    auto* aud_card = make_card(this, L("Стереоаудіо TX (kAudio · 1–2 канали)", "Stereo Audio TX (kAudio · 1–2 ch)"),
                               L("Передається в тому ж UDP-потоці синхронно з відео (48 кГц).",
                                 "Carried on the same UDP socket synchronized with video (48 kHz)."));
    auto* aud_form = new QFormLayout();
    aud_form->setSpacing(8);
    audio_en_chk_ = new QCheckBox(L("Надсилати стереоаудіо разом із відео", "Transmit stereo audio alongside video"), aud_card);
    audio_track_combo_ = new QComboBox(aud_card);
    audio_track_combo_->addItem(L("OBS Program Mix (Трек 1)", "OBS Program Mix (Track 1)"), 0);
    for (int t = 1; t <= 6; ++t) {
        audio_track_combo_->addItem(QString("%1 %2").arg(L("Аудіотрек OBS", "OBS Audio Track")).arg(t), t);
    }
    audio_ch_combo_ = new QComboBox(aud_card);
    audio_ch_combo_->addItem(L("Стерео (2 канали)", "Stereo (2 ch)"), 2);
    audio_ch_combo_->addItem(L("Моно (1 канал)", "Mono (1 ch)"), 1);
    audio_fmt_combo_ = new QComboBox(aud_card);
    audio_fmt_combo_->addItem("PCM16 (16-bit LE, 1536 kbps)", int(AudioFormat::Pcm16));
    audio_fmt_combo_->addItem("Float32 (IEEE 32-bit, 3072 kbps)", int(AudioFormat::Float32));

    aud_form->addRow("", audio_en_chk_);
    aud_form->addRow(L("Джерело аудіо OBS:", "OBS Audio Source:"), audio_track_combo_);
    aud_form->addRow(L("Канали:", "Channels:"), audio_ch_combo_);
    aud_form->addRow(L("Формат семплів:", "Sample Format:"), audio_fmt_combo_);
    qobject_cast<QVBoxLayout*>(aud_card->layout())->addLayout(aud_form);
    qobject_cast<QVBoxLayout*>(aud_card->layout())->addStretch();

    row2->addWidget(tr_card, 1);
    row2->addWidget(aud_card, 1);
    aud_card->setVisible(!is_preview_);  // OBS Preview TX is video-only
    root->addLayout(row2);
    root->addStretch();

    // Connections
    connect(toggle_tx_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.is_sender_running(is_preview_)) {
            backend_.stop_sender(is_preview_);
        } else {
            backend_.start_sender(is_preview_, gatherConfig());
        }
        refresh();
    });
    connect(force_idr_btn_, &QPushButton::clicked, this, [this]() {
        backend_.force_sender_keyframe(is_preview_);
    });
    connect(apply_peer_btn, &QPushButton::clicked, this, [this]() {
        const QString data = lan_peer_combo_->currentData().toString();
        const auto parts = data.split(':');
        if (parts.size() == 2) {
            dest_ip_->setText(parts[0]);
            dest_port_->setValue(parts[1].toInt());
            saveChannelConfig();
        }
    });
    auto push_extra_dsts = [this]() {
        std::vector<std::string> targets;
        const auto parts = extra_dsts_edit_->text().split(',', Qt::SkipEmptyParts);
        for (const auto& p : parts) {
            const QString t = p.trimmed();
            if (!t.isEmpty()) targets.push_back(t.toStdString());
        }
        backend_.set_sender_extra_destinations(is_preview_, targets);
        saveChannelConfig();
    };
    connect(add_fanout_btn, &QPushButton::clicked, this, [this, push_extra_dsts]() {
        const QString data = lan_peer_combo_->currentData().toString().trimmed();
        if (data.isEmpty()) return;
        const QString cur = extra_dsts_edit_->text().trimmed();
        if (!cur.contains(data)) {
            extra_dsts_edit_->setText(cur.isEmpty() ? data : (cur + ", " + data));
        }
        push_extra_dsts();
    });
    connect(apply_extra_btn, &QPushButton::clicked, this, push_extra_dsts);
    connect(dest_ip_, &QLineEdit::editingFinished, this, [this]() { saveChannelConfig(); });
    connect(dest_port_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(extra_dsts_edit_, &QLineEdit::editingFinished, this, push_extra_dsts);
    connect(primary_nic_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(secondary_nic_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(codec_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        updateCodecVisibility();
        saveChannelConfig();
    });
    connect(match_obs_chk_, &QCheckBox::toggled, this, [this](bool match) {
        width_spin_->setEnabled(!match);
        height_spin_->setEnabled(!match);
        fps_spin_->setEnabled(!match);
        saveChannelConfig();
    });
    connect(width_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(height_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(fps_spin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(input_fmt_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(chroma_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(slice_h_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(keyint_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(mtu_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(crc_chk_, &QCheckBox::toggled, this, [this]() { saveChannelConfig(); });
    connect(pace_spin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(threads_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveChannelConfig(); });
    connect(audio_en_chk_, &QCheckBox::toggled, this, [this]() { saveChannelConfig(); });
    connect(audio_track_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(audio_ch_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(audio_fmt_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveChannelConfig(); });
    connect(quality_slider_, &QSlider::valueChanged, this, [this](int v) {
        quality_val_->setText(QString::number(v));
        pushLiveChanges();
    });
    connect(bitrate_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { pushLiveChanges(); });
    connect(fec_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { pushLiveChanges(); });
    connect(aimd_chk_, &QCheckBox::toggled, this, [this]() { pushLiveChanges(); });
    connect(q_min_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { pushLiveChanges(); });
    connect(q_max_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { pushLiveChanges(); });

    loadFromSettings();
}

void SenderChannelEditor::loadFromSettings() {
    loading_ = true;
    const auto s = backend_.settings();
    const auto& c = is_preview_ ? s.preview_output : s.main_output;

    dest_ip_->setText(QString::fromStdString(c.dest_ip));
    dest_port_->setValue(c.dest_port);
    QStringList extras;
    for (const auto& e : c.extra_destinations) extras << QString::fromStdString(e);
    extra_dsts_edit_->setText(extras.join(", "));

    lan_peer_combo_->clear();
    for (const auto& p : backend_.last_discovered_peers()) {
        if (p.role == "intercom") continue;
        lan_peer_combo_->addItem(
            QString("%1 (%2:%3)").arg(QString::fromStdString(p.name))
                .arg(QString::fromStdString(p.ip)).arg(p.port),
            QString("%1:%2").arg(QString::fromStdString(p.ip)).arg(p.port));
    }

    primary_nic_->clear();
    primary_nic_->addItem(L("Авто (маршрут ОС)", "Auto (OS route)"), "0.0.0.0");
    secondary_nic_->clear();
    secondary_nic_->addItem(L("Вимкнено", "Disabled"), "");
    for (const auto& n : backend_.list_network_interfaces(false)) {
        const QString lbl = QString("%1 (%2)").arg(QString::fromStdString(n.friendly_name)).arg(QString::fromStdString(n.ipv4));
        primary_nic_->addItem(lbl, QString::fromStdString(n.ipv4));
        secondary_nic_->addItem(lbl, QString::fromStdString(n.ipv4));
    }
    const int pi = primary_nic_->findData(QString::fromStdString(c.primary_nic_ip));
    primary_nic_->setCurrentIndex(pi >= 0 ? pi : 0);
    const int si = secondary_nic_->findData(QString::fromStdString(c.secondary_nic_ip));
    secondary_nic_->setCurrentIndex(si >= 0 ? si : 0);

    codec_combo_->setCurrentIndex(int(c.codec));
    match_obs_chk_->setChecked(c.match_obs_video);
    width_spin_->setValue(c.width);
    height_spin_->setValue(c.height);
    fps_spin_->setValue(c.fps);
    width_spin_->setEnabled(!c.match_obs_video);
    height_spin_->setEnabled(!c.match_obs_video);
    fps_spin_->setEnabled(!c.match_obs_video);

    const int fi = input_fmt_combo_->findData(int(c.input_format));
    input_fmt_combo_->setCurrentIndex(fi >= 0 ? fi : 0);

    quality_slider_->setValue(c.quality);
    quality_val_->setText(QString::number(c.quality));
    chroma_combo_->setCurrentIndex(int(c.chroma));
    const int sh_i = slice_h_combo_->findData(c.slice_height);
    slice_h_combo_->setCurrentIndex(sh_i >= 0 ? sh_i : 1);

    bitrate_spin_->setValue(int(c.bitrate_kbps));
    keyint_spin_->setValue(int(c.keyframe_interval));

    aimd_chk_->setChecked(c.adaptive_quality);
    q_min_spin_->setValue(c.q_min);
    q_max_spin_->setValue(c.q_max);
    mtu_spin_->setValue(c.mtu);
    crc_chk_->setChecked(c.enable_crc);
    fec_spin_->setValue(c.fec_group_size);
    pace_spin_->setValue(c.pace_mbps);
    threads_spin_->setValue(c.threads);

    audio_en_chk_->setChecked(c.audio_enabled);
    audio_track_combo_->setCurrentIndex(c.audio_track);
    audio_ch_combo_->setCurrentIndex(c.audio_channels == 1 ? 1 : 0);
    audio_fmt_combo_->setCurrentIndex(int(c.audio_format));

    updateCodecVisibility();
    loading_ = false;
    refresh();
}

void SenderChannelEditor::setDestination(const QString& ip, uint16_t port) {
    dest_ip_->setText(ip);
    dest_port_->setValue(port);
    saveChannelConfig();
}

SenderChannelConfig SenderChannelEditor::gatherConfig() const {
    SenderChannelConfig c;
    c.enabled = backend_.is_sender_running(is_preview_);
    c.dest_ip = dest_ip_->text().trimmed().toStdString();
    c.dest_port = uint16_t(dest_port_->value());
    for (const auto& part : extra_dsts_edit_->text().split(',', Qt::SkipEmptyParts)) {
        const QString t = part.trimmed();
        if (!t.isEmpty()) c.extra_destinations.push_back(t.toStdString());
    }
    c.primary_nic_ip = primary_nic_->currentData().toString().toStdString();
    c.secondary_nic_ip = secondary_nic_->currentData().toString().toStdString();
    c.match_obs_video = match_obs_chk_->isChecked();
    c.width = width_spin_->value();
    c.height = height_spin_->value();
    c.fps = fps_spin_->value();
    c.input_format = PixelFormat(input_fmt_combo_->currentData().toInt());
    c.codec = CodecType(codec_combo_->currentData().toInt());
    c.quality = quality_slider_->value();
    c.chroma = ChromaFormat(chroma_combo_->currentData().toInt());
    c.slice_height = slice_h_combo_->currentData().toInt();
    c.bitrate_kbps = uint32_t(bitrate_spin_->value());
    c.keyframe_interval = uint32_t(keyint_spin_->value());
    c.adaptive_quality = aimd_chk_->isChecked();
    c.q_min = q_min_spin_->value();
    c.q_max = std::max(c.q_min, q_max_spin_->value());
    c.mtu = mtu_spin_->value();
    c.enable_crc = crc_chk_->isChecked();
    c.fec_group_size = fec_spin_->value();
    c.pace_mbps = pace_spin_->value();
    c.threads = threads_spin_->value();
    c.audio_enabled = audio_en_chk_->isChecked();
    c.audio_track = audio_track_combo_->currentData().toInt();
    c.audio_channels = audio_ch_combo_->currentData().toInt();
    c.audio_sample_rate = 48000;
    c.audio_format = AudioFormat(audio_fmt_combo_->currentData().toInt());
    return c;
}

void SenderChannelEditor::updateCodecVisibility() {
    const auto codec = CodecType(codec_combo_->currentData().toInt());
    const bool is_dct = (codec == CodecType::LanVidDct);
    dct_group_->setVisible(is_dct);
    hw_group_->setVisible(!is_dct);
    hw_badge_->setText(is_dct ? "SIMD NEON/AVX2" : "HW Zero-Latency");
    set_badge_role(hw_badge_, is_dct ? "info" : "hw");
}

void SenderChannelEditor::saveChannelConfig() {
    if (loading_) return;
    backend_.set_sender_config(is_preview_, gatherConfig());
}

void SenderChannelEditor::pushLiveChanges() {
    if (loading_) return;
    saveChannelConfig();
    backend_.update_sender_live(is_preview_, quality_slider_->value(), uint32_t(bitrate_spin_->value()),
                                fec_spin_->value(), aimd_chk_->isChecked(),
                                q_min_spin_->value(), q_max_spin_->value());
}

void SenderChannelEditor::refresh() {
    const bool on = backend_.is_sender_running(is_preview_);
    toggle_tx_btn_->setText(on ? L("Зупинити передачу", "Stop Transmission")
                               : L("Почати передачу LanVid", "Start LanVid Output"));
    toggle_tx_btn_->setProperty("btn", on ? "danger" : "success");
    toggle_tx_btn_->style()->unpolish(toggle_tx_btn_);
    toggle_tx_btn_->style()->polish(toggle_tx_btn_);

    QString status = on ? L("ПЕРЕДАЧА АКТИВНА", "LIVE TX") : L("Зупинено", "Stopped");
    if (on) {
        const std::string key = is_preview_ ? "tx_preview" : "tx_main";
        for (const auto& t : backend_.all_stream_telemetry()) {
            if (t.stream_key == key) {
                status = QString("LIVE · %1 fps · %2 Mbps · enc %3 ms")
                             .arg(t.fps, 0, 'f', 1)
                             .arg(t.bitrate_mbps, 0, 'f', 1)
                             .arg(t.encode_decode_ms, 0, 'f', 1);
                break;
            }
        }
    }
    live_badge_->setText(status);
    set_badge_role(live_badge_, on ? "live" : "stby");
}

SenderOutputPage::SenderOutputPage(ILanVidBackend& backend, QWidget* parent) : QWidget(parent) {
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

    auto* title = new QLabel(L("Вихід LanVid (Sender / TX з OBS)", "LanVid Output (Sender / TX from OBS)"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    tabs_ = new QTabWidget(content);
    main_editor_ = new SenderChannelEditor(backend, false, tabs_);
    preview_editor_ = new SenderChannelEditor(backend, true, tabs_);
    tabs_->addTab(main_editor_, L("Основний вихід (OBS Program / PGM)", "Main Output (OBS Program / PGM)"));
    tabs_->addTab(preview_editor_, L("Вихід прев'ю (OBS Preview / PVW)", "Preview Output (OBS Preview / PVW)"));
    root->addWidget(tabs_);

    scroll->setWidget(content);
    outer->addWidget(scroll);
}

void SenderOutputPage::loadFromSettings() {
    main_editor_->loadFromSettings();
    preview_editor_->loadFromSettings();
}

void SenderOutputPage::setMainDestination(const QString& ip, uint16_t port) {
    tabs_->setCurrentIndex(0);
    main_editor_->setDestination(ip, port);
}

void SenderOutputPage::refresh() {
    main_editor_->refresh();
    preview_editor_->refresh();
}

}  // namespace obs_lanvid::ui
