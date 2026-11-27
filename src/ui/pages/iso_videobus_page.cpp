#include "ui/pages/iso_videobus_page.hpp"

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

IsoVideoBusPage::IsoVideoBusPage(ILanVidBackend& backend, QWidget* parent)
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

    auto* title = new QLabel(L("Багатокамерний ISO-запис та OS VideoBus",
                               "Multi-Cam ISO Recording & OS VideoBus"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    // Card 1: ISO Recording
    auto* iso_card = make_card(
        content,
        L("ISO-запис кожної камери (Zero-Transcode Remux + SMPTE Timecode)",
          "Per-Camera ISO Recording (Zero-Transcode Remux + SMPTE Timecode)"),
        L("Кожна камера пишеться в окремий файл з єдиним таймкодом сесії для DaVinci Resolve / Premiere / Final Cut.",
          "Each camera records to its own file with a shared session start timecode for instant NLE multicam sync."));
    auto* iso_lay = qobject_cast<QVBoxLayout*>(iso_card->layout());

    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(12);
    rec_all_btn_ = new QPushButton(L("● REC ALL (Старт ISO)", "● REC ALL (Start ISO)"), iso_card);
    rec_all_btn_->setProperty("btn", "danger");
    rec_all_btn_->setMinimumHeight(42);
    timecode_lbl_ = new QLabel("00:00:00:00", iso_card);
    timecode_lbl_->setProperty("role", "timecode");
    disk_free_lbl_ = make_badge("Free: — GB", "info", iso_card);
    top_row->addWidget(rec_all_btn_);
    top_row->addWidget(timecode_lbl_);
    top_row->addStretch();
    top_row->addWidget(disk_free_lbl_);
    iso_lay->addLayout(top_row);

    auto* iso_form = new QFormLayout();
    iso_form->setSpacing(8);
    auto* dir_row = new QHBoxLayout();
    output_dir_ = new QLineEdit(iso_card);
    auto* browse_btn = new QPushButton(L("Огляд...", "Browse..."), iso_card);
    dir_row->addWidget(output_dir_, 1);
    dir_row->addWidget(browse_btn);

    session_name_ = new QLineEdit(iso_card);
    container_combo_ = new QComboBox(iso_card);
    container_combo_->addItem("MP4 (ISO BMFF · H.264/H.265 + tmcd)", int(IsoContainer::Mp4));
    container_combo_->addItem("MKV (Matroska · crash-resilient)", int(IsoContainer::Mkv));
    container_combo_->addItem("MOV (QuickTime · Pro NLE tmcd + PCM)", int(IsoContainer::Mov));

    rec_pgm_chk_ = new QCheckBox(L("Записувати додатковий файл PGM_Master", "Also record PGM_Master file"), iso_card);
    sync_obs_rec_chk_ = new QCheckBox(
        L("Синхронізувати старт/стоп ISO з кнопкою «Запис» в OBS",
          "Sync ISO start/stop automatically with OBS Recording"), iso_card);

    iso_form->addRow(L("Папка запису:", "Output Folder:"), dir_row);
    iso_form->addRow(L("Назва сесії:", "Session Name:"), session_name_);
    iso_form->addRow(L("Контейнер:", "Container:"), container_combo_);
    iso_form->addRow("", rec_pgm_chk_);
    iso_form->addRow("", sync_obs_rec_chk_);
    iso_lay->addLayout(iso_form);

    iso_table_ = new QTableWidget(0, 6, iso_card);
    iso_table_->setAlternatingRowColors(true);
    iso_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    iso_table_->verticalHeader()->setVisible(false);
    iso_table_->setMinimumHeight(170);
    iso_table_->setHorizontalHeaderLabels({
        L("Камера / Слот", "Camera / Slot"),
        L("Статус", "Status"),
        L("Розмір", "Size"),
        L("Кадри", "Frames"),
        L("Швидкість", "Write MB/s"),
        L("Файл", "File Path")
    });
    iso_table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    for (int c = 0; c < 5; ++c) iso_table_->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    iso_lay->addWidget(iso_table_);
    root->addWidget(iso_card);

    // Card 2: OS Virtual Camera VideoBus
    auto* vb_card = make_card(
        content,
        L("Віртуальні камери ОС (LanVidVideoBus_v1)", "OS Virtual Cameras (LanVidVideoBus_v1)"),
        L("Публікує камери в спільну пам'ять для віртуальних камер ОС («LanVid Cam 1..8» + «LanVid Program Out» — CoreMediaIO / DirectShow / v4l2loopback).",
          "Publishes frames to shared-memory VideoBus for OS virtual cameras (\"LanVid Cam 1..8\" + \"LanVid Program Out\" — CoreMediaIO / DirectShow / v4l2loopback)."));
    auto* vb_lay = qobject_cast<QVBoxLayout*>(vb_card->layout());
    auto* vb_form = new QFormLayout();
    vb_form->setSpacing(8);

    auto* vb_top = new QHBoxLayout();
    publish_bus_chk_ = new QCheckBox(L("Публікувати камери в LanVidVideoBus", "Publish cameras to LanVidVideoBus"), vb_card);
    bus_status_badge_ = make_badge("Closed", "stby", vb_card);
    vb_top->addWidget(publish_bus_chk_);
    vb_top->addStretch();
    vb_top->addWidget(bus_status_badge_);
    vb_lay->addLayout(vb_top);

    vcam_count_spin_ = new QSpinBox(vb_card);
    vcam_count_spin_->setRange(0, 8);
    vcam_count_spin_->setSuffix(L(" віртуальних камер", " virtual cameras"));
    placeholder_chk_ = new QCheckBox(
        L("Показувати картку «No Signal / Standby», коли камера відключена",
          "Render \"No Signal / Standby\" placeholder card when a camera disconnects"), vb_card);
    bus_name_edit_ = new QLineEdit(vb_card);

    vb_form->addRow(L("Кількість vCam (0–8):", "Virtual Camera Count (0–8):"), vcam_count_spin_);
    vb_form->addRow("", placeholder_chk_);
    vb_form->addRow(L("Ім'я SHM-шини:", "SHM Bus Name:"), bus_name_edit_);
    vb_lay->addLayout(vb_form);
    root->addWidget(vb_card);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Signals
    connect(browse_btn, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, L("Оберіть папку для ISO-запису", "Select ISO Output Folder"), output_dir_->text());
        if (!dir.isEmpty()) {
            output_dir_->setText(dir);
            saveIsoConfig();
        }
    });
    connect(rec_all_btn_, &QPushButton::clicked, this, [this]() {
        if (backend_.iso_videobus_state().recording_any) {
            backend_.stop_iso_all();
        } else {
            backend_.start_iso_all(gatherIsoConfig());
        }
        refresh();
    });
    connect(output_dir_, &QLineEdit::editingFinished, this, [this]() { saveIsoConfig(); });
    connect(session_name_, &QLineEdit::editingFinished, this, [this]() { saveIsoConfig(); });
    connect(container_combo_, &QComboBox::currentIndexChanged, this, [this]() { saveIsoConfig(); });
    connect(rec_pgm_chk_, &QCheckBox::toggled, this, [this]() { saveIsoConfig(); });
    connect(sync_obs_rec_chk_, &QCheckBox::toggled, this, [this]() { saveIsoConfig(); });

    connect(publish_bus_chk_, &QCheckBox::toggled, this, [this]() { saveVideoBusConfig(); });
    connect(vcam_count_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveVideoBusConfig(); });
    connect(placeholder_chk_, &QCheckBox::toggled, this, [this]() { saveVideoBusConfig(); });
    connect(bus_name_edit_, &QLineEdit::editingFinished, this, [this]() { saveVideoBusConfig(); });

    loadFromSettings();
    refresh();
}

void IsoVideoBusPage::loadFromSettings() {
    loading_ = true;
    const auto s = backend_.settings();
    output_dir_->setText(QString::fromStdString(s.iso.output_dir));
    session_name_->setText(QString::fromStdString(s.iso.session_name));
    container_combo_->setCurrentIndex(int(s.iso.container));
    rec_pgm_chk_->setChecked(s.iso.record_program);
    sync_obs_rec_chk_->setChecked(s.iso.sync_with_obs_recording);

    publish_bus_chk_->setChecked(s.videobus.publish_video_bus);
    vcam_count_spin_->setValue(int(s.videobus.vcam_count));
    placeholder_chk_->setChecked(s.videobus.vcam_placeholder);
    bus_name_edit_->setText(QString::fromStdString(s.videobus.video_bus_name));
    loading_ = false;
}

IsoSessionConfig IsoVideoBusPage::gatherIsoConfig() const {
    IsoSessionConfig c = backend_.settings().iso;
    c.output_dir = output_dir_->text().trimmed().toStdString();
    c.session_name = session_name_->text().trimmed().toStdString();
    c.container = IsoContainer(container_combo_->currentData().toInt());
    c.record_program = rec_pgm_chk_->isChecked();
    c.sync_with_obs_recording = sync_obs_rec_chk_->isChecked();
    return c;
}

void IsoVideoBusPage::saveIsoConfig() {
    if (loading_) return;
    backend_.set_iso_config(gatherIsoConfig());
}

void IsoVideoBusPage::saveVideoBusConfig() {
    if (loading_) return;
    VideoBusConfig c;
    c.publish_video_bus = publish_bus_chk_->isChecked();
    c.vcam_count = uint32_t(vcam_count_spin_->value());
    c.vcam_placeholder = placeholder_chk_->isChecked();
    c.video_bus_name = bus_name_edit_->text().trimmed().toStdString();
    if (c.video_bus_name.empty()) c.video_bus_name = "LanVidVideoBus_v1";
    backend_.set_videobus_config(c);
    refresh();
}

void IsoVideoBusPage::refresh() {
    const auto st = backend_.iso_videobus_state();
    rec_all_btn_->setText(st.recording_any ? L("■ STOP ALL (Зупинити ISO)", "■ STOP ALL (Stop ISO)")
                                           : L("● REC ALL (Старт ISO)", "● REC ALL (Start ISO)"));
    rec_all_btn_->setProperty("btn", st.recording_any ? "primary" : "danger");
    rec_all_btn_->style()->unpolish(rec_all_btn_);
    rec_all_btn_->style()->polish(rec_all_btn_);

    timecode_lbl_->setText(QString::fromStdString(st.session_timecode));
    const double free_gb = double(st.disk_free_bytes) / (1024.0 * 1024.0 * 1024.0);
    disk_free_lbl_->setText(QString("%1: %2 GB").arg(L("Вільно на диску", "Disk Free")).arg(free_gb, 0, 'f', 1));

    bus_status_badge_->setText(st.video_bus_open ? L("VideoBus: ВІДКРИТО", "VideoBus: OPEN")
                                                 : L("VideoBus: Закрито", "VideoBus: Closed"));
    set_badge_role(bus_status_badge_, st.video_bus_open ? "ok" : "stby");

    std::vector<IsoSlotState> rows = st.slot_stats;
    if (rows.empty()) {
        for (const auto& sl : backend_.multicam_slots()) {
            if (!sl.streaming) continue;
            IsoSlotState idle;
            idle.slot_index = sl.index;
            idle.label = sl.label;
            idle.recording = sl.recording;
            idle.path = backend_.settings().iso.output_dir + "/CAM" + std::to_string(sl.index + 1) + ".mp4";
            rows.push_back(idle);
        }
    }
    if (st.program_stats.recording || !st.program_stats.path.empty()) {
        rows.insert(rows.begin(), st.program_stats);
    }

    iso_table_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto& x = rows[size_t(r)];
        iso_table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(x.label)));
        iso_table_->setItem(r, 1, new QTableWidgetItem(
            x.recording ? (x.waiting_for_keyframe ? L("Очікування IDR", "Wait IDR") : "● REC")
                        : L("Зупинено", "Stopped")));
        const double mb = double(x.bytes) / (1024.0 * 1024.0);
        iso_table_->setItem(r, 2, new QTableWidgetItem(QString("%1 MB").arg(mb, 0, 'f', 1)));
        iso_table_->setItem(r, 3, new QTableWidgetItem(QString::number(x.frames)));
        iso_table_->setItem(r, 4, new QTableWidgetItem(QString("%1 MB/s").arg(x.write_mbps, 0, 'f', 2)));
        iso_table_->setItem(r, 5, new QTableWidgetItem(QString::fromStdString(x.path)));
    }
}

}  // namespace obs_lanvid::ui
