#pragma once
// Page 3: Remote Camera Control (kCameraControl) + Bidirectional VideoConfigSync (kVideoConfigSync).

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QWidget>

#include "core/color_match_bridge.hpp"
#include "core/lanvid_backend.hpp"

namespace obs_lanvid::ui {

class CameraControlPage : public QWidget {
    Q_OBJECT
public:
    explicit CameraControlPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void refresh();
    void selectCamera(uint32_t camera_id);

private:
    uint32_t currentCameraId() const;
    void loadCameraState(uint32_t camera_id);
    void sendOpticalControl();
    void sendVideoConfigSync();
    void updateColorButton();
    void refreshAutoColorMatchUi();
    void loadSelectedAutoColorTrim(uint16_t stream_id);
    void pushAutoColorTrim();
    void persistAutoColorGlobals();

    ILanVidBackend& backend_;
    bool loading_ = false;
    bool cm_loading_ = false;
    QColor badge_color_{59, 130, 246};
    QTimer* cm_timer_ = nullptr;

    // Studio Auto Camera Match controls
    QComboBox* cm_mode_combo_ = nullptr;
    QComboBox* cm_master_combo_ = nullptr;
    QPushButton* cm_match_now_btn_ = nullptr;
    QPushButton* cm_reset_all_btn_ = nullptr;
    QLabel* cm_leader_badge_ = nullptr;
    QCheckBox* cm_allow_phys_chk_ = nullptr;

    QComboBox* cm_stream_combo_ = nullptr;
    QLabel* cm_stream_info_lbl_ = nullptr;
    QComboBox* cm_roi_combo_ = nullptr;
    float cm_custom_roi_[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    QSlider* cm_strength_slider_ = nullptr;
    QLabel* cm_strength_val_ = nullptr;
    QSlider* cm_ev_slider_ = nullptr;
    QLabel* cm_ev_val_ = nullptr;
    QSlider* cm_temp_slider_ = nullptr;
    QLabel* cm_temp_val_ = nullptr;
    QSlider* cm_tint_slider_ = nullptr;
    QLabel* cm_tint_val_ = nullptr;
    QSlider* cm_contrast_slider_ = nullptr;
    QLabel* cm_contrast_val_ = nullptr;
    QSlider* cm_sat_slider_ = nullptr;
    QLabel* cm_sat_val_ = nullptr;
    QCheckBox* cm_virtual_only_chk_ = nullptr;
    QCheckBox* cm_split_chk_ = nullptr;
    QCheckBox* cm_bypass_chk_ = nullptr;
    QPushButton* cm_reset_cam_btn_ = nullptr;
    uint16_t cm_loaded_sid_ = 0u;

    QComboBox* cam_selector_ = nullptr;
    QLabel* sync_badge_ = nullptr;

    // kCameraControl
    QPushButton* lens_btns_[4]{};
    QCheckBox* af_chk_ = nullptr;
    QSlider* focus_slider_ = nullptr;
    QLabel* focus_val_ = nullptr;
    QSlider* zoom_slider_ = nullptr;
    QLabel* zoom_val_ = nullptr;
    QComboBox* quick_quality_ = nullptr;
    QCheckBox* torch_chk_ = nullptr;
    QCheckBox* ae_lock_chk_ = nullptr;

    // kVideoConfigSync
    QSpinBox* cam_num_spin_ = nullptr;
    QLineEdit* cam_tag_edit_ = nullptr;
    QPushButton* color_btn_ = nullptr;
    QComboBox* sync_res_ = nullptr;
    QComboBox* sync_fps_ = nullptr;
    QComboBox* sync_codec_ = nullptr;
    QSpinBox* sync_bitrate_kbps_ = nullptr;
    QSpinBox* sync_delay_ms_ = nullptr;
    QComboBox* sync_delay_mode_ = nullptr;
    QLabel* rev_label_ = nullptr;
};

}  // namespace obs_lanvid::ui
