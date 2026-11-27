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
#include <QWidget>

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

    ILanVidBackend& backend_;
    bool loading_ = false;
    QColor badge_color_{59, 130, 246};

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
