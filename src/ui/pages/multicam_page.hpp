#pragma once
// Page 2: Multi-Cam Hub (1..16 slots, Multiview cards / Table view, Playout Buffer, Audio, Concealment, 1-click Add to OBS).

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QWidget>
#include <vector>

#include "core/lanvid_backend.hpp"
#include "ui/theme/vu_meter_widget.hpp"

namespace obs_lanvid::ui {

class MultiCamPage : public QWidget {
    Q_OBJECT
public:
    explicit MultiCamPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void refresh();
    void loadFromSettings();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    void openCameraControl(uint32_t camera_id);

private:
    struct SlotCardUi {
        QFrame* frame = nullptr;
        QLabel* badge_cam = nullptr;
        QLabel* badge_tally = nullptr;
        QLabel* title = nullptr;
        QLabel* sub_ip = nullptr;
        QLabel* tech_line = nullptr;
        QLabel* health_line = nullptr;
        VuMeterWidget* vu = nullptr;
        QPushButton* add_obs_btn = nullptr;
        QPushButton* pgm_btn = nullptr;
        QPushButton* pvw_btn = nullptr;
        QPushButton* idr_btn = nullptr;
        QPushButton* ctrl_btn = nullptr;
        uint32_t slot_index = 0;
    };

    void rebuildGrid(size_t count);
    void selectSlot(int slot_idx);
    void populateInspector(const MultiCamSlotState& slot);
    void applyHubConfig();

    ILanVidBackend& backend_;
    bool loading_ = false;
    int selected_slot_ = 0;

    QPushButton* hub_toggle_btn_ = nullptr;
    QLabel* hub_port_badge_ = nullptr;
    QComboBox* port_mode_combo_ = nullptr;
    QSpinBox* base_port_spin_ = nullptr;
    QSpinBox* max_slots_spin_ = nullptr;
    QCheckBox* auto_assign_chk_ = nullptr;
    QPushButton* view_cards_btn_ = nullptr;
    QPushButton* view_table_btn_ = nullptr;

    QStackedWidget* view_stack_ = nullptr;
    QWidget* grid_host_ = nullptr;
    QGridLayout* grid_layout_ = nullptr;
    std::vector<SlotCardUi> cards_;
    QTableWidget* table_ = nullptr;

    // Selected slot inspector
    QLabel* insp_header_ = nullptr;
    QLineEdit* insp_label_ = nullptr;
    QLineEdit* insp_pin_ip_ = nullptr;
    QLineEdit* insp_relay_edit_ = nullptr;
    QComboBox* insp_playout_mode_ = nullptr;
    QSlider* insp_delay_slider_ = nullptr;
    QLabel* insp_delay_val_ = nullptr;
    QLabel* insp_playout_stats_ = nullptr;
    QDoubleSpinBox* insp_audio_ms_ = nullptr;
    QSlider* insp_audio_vol_ = nullptr;
    QComboBox* insp_conceal_ = nullptr;
    QComboBox* insp_pixfmt_ = nullptr;
    QDoubleSpinBox* insp_timeout_ms_ = nullptr;
    QSpinBox* insp_threads_ = nullptr;
};

}  // namespace obs_lanvid::ui
