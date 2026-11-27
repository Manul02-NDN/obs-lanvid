#pragma once
// Page 1: Dashboard & Network (Overview KPIs, NICs + Dual-NIC Failover, Discovery, QR Pairing, LAN Scanner).

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>

#include "core/lanvid_backend.hpp"
#include "ui/theme/lanvid_theme.hpp"
#include "ui/theme/qr_widget.hpp"

namespace obs_lanvid::ui {

class DashboardNetworkPage : public QWidget {
    Q_OBJECT
public:
    explicit DashboardNetworkPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void refresh();
    void loadFromSettings();

signals:
    void peerSelectedForTx(const QString& ip, uint16_t port);
    void jumpToPage(int page_index);

private:
    void populateNics();
    void populatePeers(const std::vector<DiscoveredPeer>& peers);
    void saveNetworkConfig();

    ILanVidBackend& backend_;
    bool loading_ = false;

    KpiTile kpi_cams_;
    KpiTile kpi_tx_;
    KpiTile kpi_tally_;
    KpiTile kpi_iso_;

    QComboBox* primary_nic_ = nullptr;
    QComboBox* secondary_nic_ = nullptr;
    QCheckBox* show_disconnected_ = nullptr;
    QCheckBox* qos_dscp_ = nullptr;
    QLabel* failover_status_ = nullptr;

    QLineEdit* device_name_ = nullptr;
    QCheckBox* enable_udp_disc_ = nullptr;
    QSpinBox* disc_port_video_ = nullptr;
    QSpinBox* disc_port_legacy_ = nullptr;
    QCheckBox* enable_mdns_ = nullptr;

    QrWidget* qr_widget_ = nullptr;
    QLineEdit* qr_uri_edit_ = nullptr;

    QTableWidget* peers_table_ = nullptr;
    QLabel* peers_status_ = nullptr;
};

}  // namespace obs_lanvid::ui
