#pragma once
// Page 5: Tally (Standby / Preview / Program ON AIR + Remote REC) & Full-Duplex Intercom (:5022).

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>
#include <vector>

#include "core/lanvid_backend.hpp"
#include "ui/theme/vu_meter_widget.hpp"

namespace obs_lanvid::ui {

class TallyIntercomPage : public QWidget {
    Q_OBJECT
public:
    explicit TallyIntercomPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void loadFromSettings();
    void refresh();

private:
    void saveServerConfig();
    void pushDirectorState();
    void rebuildCameraTable(const std::vector<TallyCameraState>& cams);

    ILanVidBackend& backend_;
    bool loading_ = false;
    std::vector<uint32_t> last_cam_ids_;

    QPushButton* server_toggle_btn_ = nullptr;
    QSpinBox* port_spin_ = nullptr;
    QLabel* server_status_badge_ = nullptr;
    QCheckBox* auto_obs_tally_chk_ = nullptr;
    QCheckBox* high_bright_chk_ = nullptr;
    QCheckBox* wifi_red_chk_ = nullptr;
    QSpinBox* wifi_stagger_spin_ = nullptr;
    QComboBox* codec_combo_ = nullptr;
    QComboBox* voice_mode_combo_ = nullptr;
    QWidget* ext_ic_row_widget_ = nullptr;
    QLineEdit* ext_ic_host_ = nullptr;
    QSpinBox* ext_ic_port_ = nullptr;
    QLabel* dir_external_note_ = nullptr;

    QComboBox* mic_combo_ = nullptr;
    QComboBox* phones_combo_ = nullptr;
    QPushButton* ptt_btn_ = nullptr;
    QPushButton* latch_btn_ = nullptr;
    QPushButton* all_call_btn_ = nullptr;
    QPushButton* mute_rx_btn_ = nullptr;
    QSlider* rx_gain_slider_ = nullptr;
    QSlider* sidetone_slider_ = nullptr;
    QCheckBox* duck_chk_ = nullptr;
    QLabel* duck_badge_ = nullptr;
    VuMeterWidget* tx_vu_ = nullptr;
    VuMeterWidget* rx_vu_ = nullptr;
    QLabel* pkt_stats_lbl_ = nullptr;

    QTableWidget* cam_table_ = nullptr;
};

}  // namespace obs_lanvid::ui
