#include "ui/pages/telemetry_system_page.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"

namespace obs_lanvid::ui {

TelemetrySystemPage::TelemetrySystemPage(ILanVidBackend& backend, QWidget* parent)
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

    auto* title = new QLabel(L("Телеметрія в реальному часі та діагностика системи",
                               "Real-Time Telemetry & System Diagnostics"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    // Telemetry Card
    auto* tel_card = make_card(content, L("Потокова телеметрія (LV_StreamStats)", "Stream Telemetry (LV_StreamStats)"));
    auto* tel_lay = qobject_cast<QVBoxLayout*>(tel_card->layout());

    auto* sel_row = new QHBoxLayout();
    stream_selector_ = new QComboBox(tel_card);
    sel_row->addWidget(new QLabel(L("Активний потік:", "Inspect Stream:"), tel_card));
    sel_row->addWidget(stream_selector_, 1);
    tel_lay->addLayout(sel_row);

    auto* kpi_row = new QHBoxLayout();
    kpi_row->setSpacing(10);
    kpi_lat_ = make_kpi_tile(L("Затримка P50 / P99", "Latency P50 / P99"), "0.0 ms", "Jitter: 0.0 ms", tel_card);
    kpi_fps_ = make_kpi_tile(L("Відео / FPS", "Video / FPS"), "—", "Codec", tel_card);
    kpi_bitrate_ = make_kpi_tile(L("Бітрейт (Відео / Аудіо)", "Bitrate (Video / Audio)"), "0.0 Mbps", "0 kbps", tel_card);
    kpi_health_ = make_kpi_tile(L("Втрати / FEC / CRC", "Loss / FEC / CRC"), "0.00%", "Failover: 0", tel_card);
    kpi_row->addWidget(kpi_lat_.frame, 1);
    kpi_row->addWidget(kpi_fps_.frame, 1);
    kpi_row->addWidget(kpi_bitrate_.frame, 1);
    kpi_row->addWidget(kpi_health_.frame, 1);
    tel_lay->addLayout(kpi_row);

    auto* sp_row = new QHBoxLayout();
    sp_row->setSpacing(10);
    sp_latency_ = new SparklineWidget(L("Затримка P50", "Latency P50"), "ms", QColor(59, 130, 246), tel_card);
    sp_bitrate_ = new SparklineWidget(L("Бітрейт", "Bitrate"), "Mbps", QColor(34, 197, 94), tel_card);
    sp_loss_ = new SparklineWidget(L("Втрати пакетів", "Packet Loss"), "%", QColor(245, 158, 11), tel_card);
    sp_row->addWidget(sp_latency_, 1);
    sp_row->addWidget(sp_bitrate_, 1);
    sp_row->addWidget(sp_loss_, 1);
    tel_lay->addLayout(sp_row);

    auto* aud_row = new QHBoxLayout();
    aud_l_vu_ = new VuMeterWidget(tel_card);
    aud_r_vu_ = new VuMeterWidget(tel_card);
    aud_row->addWidget(new QLabel("Audio L:", tel_card));
    aud_row->addWidget(aud_l_vu_, 1);
    aud_row->addSpacing(10);
    aud_row->addWidget(new QLabel("Audio R:", tel_card));
    aud_row->addWidget(aud_r_vu_, 1);
    tel_lay->addLayout(aud_row);

    detail_stats_lbl_ = new QLabel("", tel_card);
    detail_stats_lbl_->setProperty("role", "muted");
    detail_stats_lbl_->setWordWrap(true);
    tel_lay->addWidget(detail_stats_lbl_);
    root->addWidget(tel_card);

    // System, SIMD, HW Codecs & Config Card
    auto* sys_card = make_card(content, L("Система, SIMD, апаратні кодеки та профілі",
                                          "System, SIMD, Hardware Codecs & Profiles"));
    auto* sys_lay = qobject_cast<QVBoxLayout*>(sys_card->layout());

    runtime_info_lbl_ = new QLabel("", sys_card);
    runtime_info_lbl_->setWordWrap(true);
    simd_chk_ = new QCheckBox(L("Увімкнути CPU SIMD (AVX2 / ARM64 NEON)", "Enable CPU SIMD (AVX2 / ARM64 NEON)"), sys_card);
    sys_lay->addWidget(runtime_info_lbl_);
    sys_lay->addWidget(simd_chk_);

    codecs_table_ = new QTableWidget(0, 4, sys_card);
    codecs_table_->setAlternatingRowColors(true);
    codecs_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    codecs_table_->verticalHeader()->setVisible(false);
    codecs_table_->setMaximumHeight(130);
    codecs_table_->setHorizontalHeaderLabels({
        L("Кодек", "Codec"),
        L("Кодер (TX)", "Encoder (TX)"),
        L("Декодер (RX)", "Decoder (RX)"),
        L("Прискорення", "Acceleration")
    });
    codecs_table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    sys_lay->addWidget(codecs_table_);

    auto* cfg_btns = new QHBoxLayout();
    auto* export_btn = new QPushButton(L("Експорт JSON...", "Export JSON..."), sys_card);
    auto* import_btn = new QPushButton(L("Імпорт JSON...", "Import JSON..."), sys_card);
    auto* reset_btn = new QPushButton(L("Скинути за замовчуванням", "Reset Defaults"), sys_card);
    auto* copy_diag_btn = new QPushButton(L("Скопіювати діагностику", "Copy Diagnostics"), sys_card);
    cfg_btns->addWidget(export_btn);
    cfg_btns->addWidget(import_btn);
    cfg_btns->addWidget(reset_btn);
    cfg_btns->addStretch();
    cfg_btns->addWidget(copy_diag_btn);
    sys_lay->addLayout(cfg_btns);
    root->addWidget(sys_card);

    // Event Log Card
    auto* log_card = make_card(content, L("Журнал подій плагіна", "Plugin Event Log"));
    log_view_ = new QPlainTextEdit(log_card);
    log_view_->setReadOnly(true);
    log_view_->setMinimumHeight(130);
    qobject_cast<QVBoxLayout*>(log_card->layout())->addWidget(log_view_);
    root->addWidget(log_card);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Signals
    connect(simd_chk_, &QCheckBox::toggled, this, [this](bool on) {
        auto cfg = backend_.settings().network;
        if (cfg.enable_simd != on) {
            cfg.enable_simd = on;
            backend_.set_network_config(cfg);
            refresh();
        }
    });
    connect(export_btn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, L("Експорт налаштувань LanVid", "Export LanVid Settings"),
            QDir::home().filePath("obs-lanvid-settings.json"), "JSON (*.json)");
        if (!path.isEmpty()) backend_.export_settings_json(path.toStdString());
    });
    connect(import_btn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            this, L("Імпорт налаштувань LanVid", "Import LanVid Settings"),
            QDir::homePath(), "JSON (*.json)");
        if (!path.isEmpty() && backend_.import_settings_json(path.toStdString())) {
            emit settingsImportedOrReset();
        }
    });
    connect(reset_btn, &QPushButton::clicked, this, [this]() {
        backend_.reset_defaults();
        emit settingsImportedOrReset();
    });
    connect(copy_diag_btn, &QPushButton::clicked, this, [this]() {
        if (auto* cb = QApplication::clipboard()) {
            const auto d = backend_.runtime_diagnostics();
            cb->setText(QString("obs-lanvid %1 | LanVid SDK %2 (%3) | OS: %4 | SIMD: %5 | Threads: %6\n%7")
                            .arg(QString::fromStdString(d.plugin_version))
                            .arg(QString::fromStdString(d.sdk_version))
                            .arg(QString::fromStdString(d.protocol_version))
                            .arg(QString::fromStdString(d.platform_os))
                            .arg(QString::fromStdString(d.cpu_simd))
                            .arg(d.hw_threads)
                            .arg(log_view_->toPlainText()));
        }
    });

    refresh();
}

void TelemetrySystemPage::refresh() {
    const auto streams = backend_.all_stream_telemetry();
    const QString prev_key = stream_selector_->currentData().toString();
    if (stream_selector_->count() != int(streams.size())) {
        QSignalBlocker blk(stream_selector_);
        stream_selector_->clear();
        for (const auto& st : streams) {
            stream_selector_->addItem(QString::fromStdString(st.display_name),
                                      QString::fromStdString(st.stream_key));
        }
        const int idx = stream_selector_->findData(prev_key);
        if (idx >= 0) stream_selector_->setCurrentIndex(idx);
    } else {
        for (int i = 0; i < int(streams.size()); ++i) {
            const QString nm = QString::fromStdString(streams[size_t(i)].display_name);
            if (stream_selector_->itemText(i) != nm) {
                stream_selector_->setItemText(i, nm);
            }
        }
    }

    const QString cur_key = stream_selector_->currentData().toString();
    const StreamTelemetry* active = nullptr;
    for (const auto& st : streams) {
        if (QString::fromStdString(st.stream_key) == cur_key) {
            active = &st;
            break;
        }
    }
    if (!active && !streams.empty()) active = &streams.front();

    if (active) {
        kpi_lat_.value->setText(QString("%1 / %2 ms")
                                    .arg(active->latency_p50_ms, 0, 'f', 1)
                                    .arg(active->latency_p99_ms, 0, 'f', 1));
        kpi_lat_.sub->setText(QString("Jitter: %1 ms · Enc/Dec: %2 ms")
                                  .arg(active->jitter_ms, 0, 'f', 1)
                                  .arg(active->encode_decode_ms, 0, 'f', 1));

        kpi_fps_.value->setText(QString("%1 fps").arg(active->fps, 0, 'f', 1));
        kpi_fps_.sub->setText(QString("%1×%2 · %3")
                                  .arg(active->width).arg(active->height)
                                  .arg(QString::fromStdString(active->codec_backend)));

        kpi_bitrate_.value->setText(QString("%1 Mbps").arg(active->bitrate_mbps, 0, 'f', 1));
        kpi_bitrate_.sub->setText(QString("Audio: %1 kbps · Buf: %2 ms")
                                      .arg(active->audio_kbps, 0, 'f', 0)
                                      .arg(active->audio_buffer_ms, 0, 'f', 1));

        kpi_health_.value->setText(QString("%1%").arg(active->packet_loss_pct, 0, 'f', 2));
        kpi_health_.sub->setText(QString("FEC: %1 · CRC: %2 · Failover: %3")
                                     .arg(active->fec_recovered)
                                     .arg(active->crc_errors)
                                     .arg(active->failover_packets));

        sp_latency_->setSamples(active->latency_history);
        sp_bitrate_->setSamples(active->bitrate_history);
        sp_loss_->setSamples(active->loss_history, 2.0);
        aud_l_vu_->setLevelDbfs(active->audio_peak_l_dbfs);
        aud_r_vu_->setLevelDbfs(active->audio_peak_r_dbfs);

        detail_stats_lbl_->setText(
            QString("Frames: %1 (Concealed: %2) · Packets: %3 · Late: %4 · Active Q: %5 · Target Bitrate: %6 kbps · Secondary Failover Bytes: %7")
                .arg(active->frames_total)
                .arg(active->frames_concealed)
                .arg(active->packets_total)
                .arg(active->late_packets)
                .arg(active->active_quality)
                .arg(active->target_bitrate_kbps)
                .arg(active->secondary_bytes));
    }

    const auto d = backend_.runtime_diagnostics();
    runtime_info_lbl_->setText(
        QString("<b>obs-lanvid %1</b> · SDK <b>%2</b> (%3) · %4<br/>OS: %5 · Host: %6 · CPU SIMD: <b>%7</b> · Threads: %8")
            .arg(QString::fromStdString(d.plugin_version))
            .arg(QString::fromStdString(d.sdk_version))
            .arg(QString::fromStdString(d.protocol_version))
            .arg(QString::fromStdString(d.backend_mode))
            .arg(QString::fromStdString(d.platform_os))
            .arg(QString::fromStdString(d.hostname))
            .arg(QString::fromStdString(d.cpu_simd))
            .arg(d.hw_threads));
    {
        QSignalBlocker blk(simd_chk_);
        simd_chk_->setChecked(d.simd_enabled);
    }

    codecs_table_->setRowCount(int(d.codecs.size()));
    for (int r = 0; r < int(d.codecs.size()); ++r) {
        const auto& c = d.codecs[size_t(r)];
        codecs_table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(c.name)));
        codecs_table_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(c.encode_backend)));
        codecs_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(c.decode_backend)));
        codecs_table_->setItem(r, 3, new QTableWidgetItem(c.encode_hw ? "HW Accelerated" : "CPU SIMD"));
    }

    const auto logs = backend_.recent_logs();
    QStringList lines;
    lines.reserve(int(logs.size()));
    for (const auto& l : logs) lines.push_back(QString::fromStdString(l));
    const QString joined = lines.join('\n');
    if (log_view_->toPlainText() != joined) {
        log_view_->setPlainText(joined);
        log_view_->moveCursor(QTextCursor::End);
    }
}

}  // namespace obs_lanvid::ui
