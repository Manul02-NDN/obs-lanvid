#include "ui/pages/dashboard_network_page.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QScrollArea>
#include <QVBoxLayout>

#include "core/lanvid_i18n.hpp"

namespace obs_lanvid::ui {

DashboardNetworkPage::DashboardNetworkPage(ILanVidBackend& backend, QWidget* parent)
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

    // Page title
    auto* title = new QLabel(L("Огляд студії та мережа LAN", "Studio Overview & LAN Network"), content);
    title->setProperty("role", "pageTitle");
    root->addWidget(title);

    // Row 1: 4 live KPI cards
    auto* kpi_row = new QHBoxLayout();
    kpi_row->setSpacing(10);
    kpi_cams_ = make_kpi_tile(L("Активні камери", "Active Cameras"), "0 / 8", "Multi-Cam :5006", content);
    kpi_tx_ = make_kpi_tile(L("Вихід LanVid (TX)", "LanVid Output (TX)"), L("Зупинено", "Stopped"), "PGM / PVW", content);
    kpi_tally_ = make_kpi_tile(L("Tally та Інтерком", "Tally & Intercom"), ":5022", L("Готово", "Ready"), content);
    kpi_iso_ = make_kpi_tile(L("ISO Запис / VideoBus", "ISO Rec / VideoBus"), L("Очікування", "Idle"), "00:00:00:00", content);
    kpi_row->addWidget(kpi_cams_.frame, 1);
    kpi_row->addWidget(kpi_tx_.frame, 1);
    kpi_row->addWidget(kpi_tally_.frame, 1);
    kpi_row->addWidget(kpi_iso_.frame, 1);
    root->addLayout(kpi_row);

    // Row 2: Two side-by-side cards (Network + Dual-NIC Failover | Discovery + QR Pairing)
    auto* mid_row = new QHBoxLayout();
    mid_row->setSpacing(14);

    // Card A: Network Interfaces & Dual-NIC 1+1 Failover
    auto* nic_card = make_card(
        content,
        L("Мережеві інтерфейси та Dual-NIC 1+1 Failover", "Network Interfaces & Dual-NIC 1+1 Failover"),
        L("Оберіть основний адаптер LAN та опційний резервний інтерфейс для безперервного резервування.",
          "Select the primary LAN adapter and an optional secondary NIC for seamless 1+1 failover."));
    auto* nic_lay = qobject_cast<QVBoxLayout*>(nic_card->layout());
    auto* nic_form = new QFormLayout();
    nic_form->setSpacing(8);

    primary_nic_ = new QComboBox(nic_card);
    primary_nic_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    primary_nic_->setMinimumContentsLength(10);
    secondary_nic_ = new QComboBox(nic_card);
    secondary_nic_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    secondary_nic_->setMinimumContentsLength(10);
    show_disconnected_ = new QCheckBox(
        L("Показати відключені / віртуальні NIC", "Show disconnected / virtual NICs"), nic_card);
    qos_dscp_ = new QCheckBox(
        L("QoS DSCP 46 EF (IP_TOS 0xB8)", "QoS DSCP 46 EF (IP_TOS 0xB8)"), nic_card);

    nic_form->addRow(L("Основний NIC:", "Primary NIC:"), primary_nic_);
    nic_form->addRow(L("Резервний (1+1):", "Failover (1+1):"), secondary_nic_);
    nic_lay->addLayout(nic_form);
    nic_lay->addWidget(show_disconnected_);
    nic_lay->addWidget(qos_dscp_);

    auto* nic_btn_row = new QHBoxLayout();
    auto* refresh_nic_btn = new QPushButton(L("Оновити NIC", "Refresh NICs"), nic_card);
    failover_status_ = make_badge(L("Dual-NIC: Вимк", "Dual-NIC: Off"), "stby", nic_card);
    nic_btn_row->addWidget(refresh_nic_btn);
    nic_btn_row->addStretch();
    nic_btn_row->addWidget(failover_status_);
    nic_lay->addLayout(nic_btn_row);
    nic_lay->addStretch();

    // Card B: Discovery & QR Pairing
    auto* disc_card = make_card(
        content,
        L("Автовиявлення в LAN та QR-підключення", "LAN Auto-Discovery & QR Pairing"),
        L("Смартфони LanVid Camera автоматично знаходять OBS через UDP :5023 / :5099, mDNS або QR-код.",
          "LanVid Camera phones discover OBS automatically via UDP :5023 / :5099, mDNS, or QR scan."));
    auto* disc_lay = qobject_cast<QVBoxLayout*>(disc_card->layout());
    auto* disc_split = new QHBoxLayout();
    disc_split->setSpacing(14);

    auto* disc_left = new QFormLayout();
    disc_left->setSpacing(8);
    device_name_ = new QLineEdit(disc_card);
    device_name_->setMinimumWidth(110);
    enable_udp_disc_ = new QCheckBox(L("UDP Discovery", "UDP Discovery"), disc_card);
    disc_port_video_ = new QSpinBox(disc_card);
    disc_port_video_->setRange(0, 65535);
    disc_port_legacy_ = new QSpinBox(disc_card);
    disc_port_legacy_->setRange(0, 65535);
    enable_mdns_ = new QCheckBox(L("mDNS (_lanvid._udp)", "mDNS (_lanvid._udp)"), disc_card);

    disc_left->addRow(L("Ім'я в LAN:", "LAN Name:"), device_name_);
    disc_left->addRow("", enable_udp_disc_);
    disc_left->addRow(L("Порт відео:", "Video Port:"), disc_port_video_);
    disc_left->addRow(L("Legacy порт:", "Legacy Port:"), disc_port_legacy_);
    disc_left->addRow("", enable_mdns_);
    disc_split->addLayout(disc_left, 1);

    auto* qr_col = new QVBoxLayout();
    qr_col->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    qr_widget_ = new QrWidget(disc_card);
    qr_widget_->setFixedSize(118, 118);
    qr_col->addWidget(qr_widget_, 0, Qt::AlignHCenter);
    auto* qr_hint = new QLabel(L("LanVid Camera QR", "LanVid Camera QR"), disc_card);
    qr_hint->setProperty("role", "muted");
    qr_hint->setAlignment(Qt::AlignCenter);
    qr_col->addWidget(qr_hint);
    disc_split->addLayout(qr_col);
    disc_lay->addLayout(disc_split);

    auto* uri_row = new QHBoxLayout();
    qr_uri_edit_ = new QLineEdit(disc_card);
    qr_uri_edit_->setReadOnly(true);
    qr_uri_edit_->setMinimumWidth(100);
    auto* copy_qr_btn = new QPushButton(L("Копіювати", "Copy"), disc_card);
    copy_qr_btn->setProperty("compact", true);
    uri_row->addWidget(qr_uri_edit_, 1);
    uri_row->addWidget(copy_qr_btn);
    disc_lay->addLayout(uri_row);

    mid_row->addWidget(nic_card, 10);
    mid_row->addWidget(disc_card, 11);
    root->addLayout(mid_row);

    // Row 3: Active LAN Peer Scanner
    auto* scan_card = make_card(
        content,
        L("Виявлені вузли LanVid у локальній мережі", "Discovered LanVid Peers on LAN"),
        L("Приймачі LanVid Monitor, студійні вузли або інші інстанси OBS, готові приймати відеопотік.",
          "LanVid Monitor receivers, studio nodes, or other OBS instances ready to receive video."));
    auto* scan_lay = qobject_cast<QVBoxLayout*>(scan_card->layout());

    auto* scan_bar = new QHBoxLayout();
    auto* scan_btn = new QPushButton(L("Сканувати LAN зараз", "Scan LAN Now"), scan_card);
    scan_btn->setProperty("btn", "primary");
    peers_status_ = new QLabel("", scan_card);
    peers_status_->setProperty("role", "muted");
    scan_bar->addWidget(scan_btn);
    scan_bar->addWidget(peers_status_);
    scan_bar->addStretch();
    scan_lay->addLayout(scan_bar);

    peers_table_ = new QTableWidget(0, 6, scan_card);
    peers_table_->setAlternatingRowColors(true);
    peers_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    peers_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    peers_table_->verticalHeader()->setVisible(false);
    peers_table_->setMinimumHeight(140);
    peers_table_->setHorizontalHeaderLabels({
        L("Назва пристрою", "Device Name"),
        L("IP : Порт", "IP : Port"),
        L("ОС", "OS"),
        "SIMD",
        "RTT",
        L("Дія", "Action")
    });
    peers_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    peers_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    peers_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    peers_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    peers_table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    peers_table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    scan_lay->addWidget(peers_table_);
    root->addWidget(scan_card);
    root->addStretch();

    scroll->setWidget(content);
    outer->addWidget(scroll);

    // Signals
    connect(refresh_nic_btn, &QPushButton::clicked, this, [this]() { populateNics(); });
    connect(show_disconnected_, &QCheckBox::toggled, this, [this]() {
        saveNetworkConfig();
        populateNics();
    });
    connect(primary_nic_, &QComboBox::currentIndexChanged, this, [this]() { saveNetworkConfig(); });
    connect(secondary_nic_, &QComboBox::currentIndexChanged, this, [this]() { saveNetworkConfig(); });
    connect(qos_dscp_, &QCheckBox::toggled, this, [this]() { saveNetworkConfig(); });
    connect(device_name_, &QLineEdit::editingFinished, this, [this]() { saveNetworkConfig(); });
    connect(enable_udp_disc_, &QCheckBox::toggled, this, [this]() { saveNetworkConfig(); });
    connect(disc_port_video_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveNetworkConfig(); });
    connect(disc_port_legacy_, qOverload<int>(&QSpinBox::valueChanged), this, [this]() { saveNetworkConfig(); });
    connect(enable_mdns_, &QCheckBox::toggled, this, [this]() { saveNetworkConfig(); });

    connect(copy_qr_btn, &QPushButton::clicked, this, [this]() {
        if (auto* cb = QApplication::clipboard()) {
            cb->setText(qr_uri_edit_->text());
        }
    });
    connect(scan_btn, &QPushButton::clicked, this, [this]() {
        const auto peers = backend_.scan_lan_peers(400);
        populatePeers(peers);
    });

    loadFromSettings();
    populatePeers(backend_.last_discovered_peers());
    refresh();
}

void DashboardNetworkPage::populateNics() {
    const bool prev_loading = loading_;
    loading_ = true;

    const auto cfg = backend_.settings().network;
    const auto nics = backend_.list_network_interfaces(cfg.show_disconnected_nics);

    primary_nic_->clear();
    primary_nic_->addItem(L("Авто (усі інтерфейси · 0.0.0.0)", "Auto (All Interfaces · 0.0.0.0)"), "0.0.0.0");

    secondary_nic_->clear();
    secondary_nic_->addItem(L("Вимкнено (один інтерфейс)", "Disabled (Single NIC)"), "");

    for (const auto& n : nics) {
        const QString text = QString("%1 — %2 (%3 Mbps%4)")
                                 .arg(QString::fromStdString(n.friendly_name))
                                 .arg(QString::fromStdString(n.ipv4))
                                 .arg(n.link_speed_mbps)
                                 .arg(n.is_up ? "" : ", DOWN");
        primary_nic_->addItem(text, QString::fromStdString(n.ipv4));
        secondary_nic_->addItem(text, QString::fromStdString(n.ipv4));
    }

    const int p_idx = primary_nic_->findData(QString::fromStdString(cfg.primary_nic_ip));
    primary_nic_->setCurrentIndex(p_idx >= 0 ? p_idx : 0);

    const int s_idx = secondary_nic_->findData(QString::fromStdString(cfg.secondary_nic_ip));
    secondary_nic_->setCurrentIndex(s_idx >= 0 ? s_idx : 0);

    loading_ = prev_loading;
}

void DashboardNetworkPage::loadFromSettings() {
    loading_ = true;
    const auto cfg = backend_.settings().network;
    show_disconnected_->setChecked(cfg.show_disconnected_nics);
    qos_dscp_->setChecked(cfg.enable_qos_dscp);
    device_name_->setText(QString::fromStdString(cfg.device_name));
    enable_udp_disc_->setChecked(cfg.enable_udp_discovery);
    disc_port_video_->setValue(cfg.discovery_port_video);
    disc_port_legacy_->setValue(cfg.discovery_port_legacy);
    enable_mdns_->setChecked(cfg.enable_mdns);
    populateNics();
    loading_ = false;
    refresh();
}

void DashboardNetworkPage::saveNetworkConfig() {
    if (loading_) return;
    auto cfg = backend_.settings().network;
    cfg.primary_nic_ip = primary_nic_->currentData().toString().toStdString();
    cfg.secondary_nic_ip = secondary_nic_->currentData().toString().toStdString();
    cfg.show_disconnected_nics = show_disconnected_->isChecked();
    cfg.enable_qos_dscp = qos_dscp_->isChecked();
    cfg.device_name = device_name_->text().trimmed().toStdString();
    cfg.enable_udp_discovery = enable_udp_disc_->isChecked();
    cfg.discovery_port_video = uint16_t(disc_port_video_->value());
    cfg.discovery_port_legacy = uint16_t(disc_port_legacy_->value());
    cfg.enable_mdns = enable_mdns_->isChecked();
    backend_.set_network_config(cfg);
    refresh();
}

void DashboardNetworkPage::populatePeers(const std::vector<DiscoveredPeer>& peers) {
    peers_table_->setRowCount(int(peers.size()));
    for (int r = 0; r < int(peers.size()); ++r) {
        const auto& p = peers[size_t(r)];
        const QString role_tag = p.role.empty() ? "" : QString(" [%1]").arg(QString::fromStdString(p.role));
        peers_table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(p.name) + role_tag));
        peers_table_->setItem(r, 1, new QTableWidgetItem(
            QString("%1:%2").arg(QString::fromStdString(p.ip)).arg(p.port)));
        peers_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(p.os)));
        peers_table_->setItem(r, 3, new QTableWidgetItem(QString::fromStdString(p.simd)));
        peers_table_->setItem(r, 4, new QTableWidgetItem(QString("%1 ms").arg(p.rtt_ms)));

        if (p.role == "intercom") {
            auto* lbl = new QLabel(L("Інтерком", "Intercom"), peers_table_);
            lbl->setAlignment(Qt::AlignCenter);
            lbl->setProperty("role", "muted");
            peers_table_->setCellWidget(r, 5, lbl);
        } else {
            auto* use_btn = new QPushButton(L("Обрати для TX", "Use for TX"), peers_table_);
            const QString ip = QString::fromStdString(p.ip);
            const uint16_t port = p.port;
            connect(use_btn, &QPushButton::clicked, this, [this, ip, port]() {
                emit peerSelectedForTx(ip, port);
            });
            peers_table_->setCellWidget(r, 5, use_btn);
        }
    }
    peers_status_->setText(QString("%1 %2").arg(peers.size()).arg(L("пристроїв знайдено", "peers found")));
}

void DashboardNetworkPage::refresh() {
    const auto s = backend_.settings();
    const auto cam_slots = backend_.multicam_slots();
    int online = 0;
    for (const auto& sl : cam_slots) {
        if (sl.streaming) ++online;
    }

    kpi_cams_.value->setText(QString("%1 / %2").arg(online).arg(s.multicam.max_slots));
    kpi_cams_.sub->setText(QString("%1 · UDP :%2")
                               .arg(backend_.is_multicam_running() ? L("Хаб активний", "Hub Running")
                                                                   : L("Зупинено", "Stopped"))
                               .arg(backend_.multicam_bound_port()));

    const bool main_on = backend_.is_sender_running(false);
    const bool pvw_on = backend_.is_sender_running(true);
    kpi_tx_.value->setText((main_on || pvw_on) ? L("В ЕФІРІ", "LIVE") : L("Зупинено", "Stopped"));
    kpi_tx_.sub->setText(QString("PGM: %1 · PVW: %2")
                             .arg(main_on ? "ON" : "OFF")
                             .arg(pvw_on ? "ON" : "OFF"));

    const auto ic = backend_.intercom_live_state();
    if (ic.server_running) {
        kpi_tally_.value->setText(QString("UDP :%1").arg(ic.bound_port));
        if (!s.tally_intercom.enable_voice_intercom) {
            kpi_tally_.sub->setText(L("Tally+Оптика · Зовн. інтерком", "Tally+Optics · Ext. Intercom"));
        } else {
            kpi_tally_.sub->setText(s.tally_intercom.auto_sync_obs_tally
                                        ? L("Auto-Tally OBS: Увімк", "Auto-Tally OBS: On")
                                        : L("Ручний Tally", "Manual Tally"));
        }
    } else if (s.tally_intercom.enabled) {
        kpi_tally_.value->setText(L("Порт :%1 зайнятий!", "Port :%1 busy!").arg(s.tally_intercom.bind_port));
        kpi_tally_.sub->setText(L("Закрийте LanVid Intercom або змініть порт",
                                  "Close LanVid Intercom or change port"));
    } else {
        kpi_tally_.value->setText(L("Вимк", "Off"));
        kpi_tally_.sub->setText(L("Сервер зупинено", "Server stopped"));
    }

    const auto iso = backend_.iso_videobus_state();
    kpi_iso_.value->setText(iso.recording_any ? "REC " + QString::fromStdString(iso.session_timecode)
                                              : (iso.video_bus_open ? "VideoBus ON" : L("Очікування", "Idle")));
    kpi_iso_.sub->setText(QString("vCam: %1 · %2")
                              .arg(s.videobus.publish_video_bus ? QString::number(s.videobus.vcam_count) : "0")
                              .arg(QString::fromStdString(s.videobus.video_bus_name)));

    const bool failover_on = !s.network.secondary_nic_ip.empty();
    failover_status_->setText(failover_on ? L("Dual-NIC 1+1: Активний", "Dual-NIC 1+1: Armed")
                                          : L("Dual-NIC: Вимкнено", "Dual-NIC: Off"));
    set_badge_role(failover_status_, failover_on ? "ok" : "stby");

    const QString uri = QString::fromStdString(backend_.build_connection_qr_uri());
    qr_widget_->setUri(uri);
    if (qr_uri_edit_->text() != uri) qr_uri_edit_->setText(uri);
}

}  // namespace obs_lanvid::ui
