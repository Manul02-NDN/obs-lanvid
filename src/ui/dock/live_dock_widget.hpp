#pragma once
// Compact OBS Dockable Live Panel (Tally LEDs, Intercom PTT/All-Call, Quick TX/ISO/QR actions).

#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

#include "core/color_match_bridge.hpp"
#include "core/lanvid_backend.hpp"
#include "ui/theme/vu_meter_widget.hpp"

namespace obs_lanvid::ui {

class LiveDockWidget : public QWidget {
    Q_OBJECT
public:
    explicit LiveDockWidget(ILanVidBackend& backend, QWidget* parent = nullptr);
    void applyTheme(bool dark);
    void refresh();

signals:
    void openControlCenterRequested();
    void openQrRequested();

private:
    ILanVidBackend& backend_;
    QTimer* timer_ = nullptr;

    QVBoxLayout* cam_strip_layout_ = nullptr;
    std::vector<uint32_t> last_cam_ids_;

    QPushButton* all_call_btn_ = nullptr;
    QPushButton* ptt_btn_ = nullptr;
    QPushButton* mute_btn_ = nullptr;
    QSlider* vol_slider_ = nullptr;
    VuMeterWidget* tx_vu_ = nullptr;
    VuMeterWidget* rx_vu_ = nullptr;

    QPushButton* tx_btn_ = nullptr;
    QPushButton* iso_btn_ = nullptr;
    QLabel* tc_lbl_ = nullptr;
    QLabel* health_lbl_ = nullptr;

    // Studio Auto Camera Match quick dock controls
    QComboBox* cm_dock_master_ = nullptr;
    QLabel* cm_dock_badge_ = nullptr;
    QPushButton* cm_dock_match_btn_ = nullptr;
    QPushButton* cm_dock_live_btn_ = nullptr;
    QPushButton* cm_dock_off_btn_ = nullptr;
};

}  // namespace obs_lanvid::ui
