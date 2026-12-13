#pragma once
// Page 4: LanVid Output (Sender / TX) for OBS Program (Main) and OBS Preview channels.

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QWidget>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::ui {

class SenderChannelEditor : public QWidget {
    Q_OBJECT
public:
    SenderChannelEditor(ILanVidBackend& backend, bool is_preview, QWidget* parent = nullptr);
    void loadFromSettings();
    void setDestination(const QString& ip, uint16_t port);
    void refresh();

private:
    SenderChannelConfig gatherConfig() const;
    void saveChannelConfig();
    void updateCodecVisibility();
    void pushLiveChanges();

    ILanVidBackend& backend_;
    bool is_preview_ = false;
    bool loading_ = false;

    QPushButton* toggle_tx_btn_ = nullptr;
    QLabel* live_badge_ = nullptr;
    QLineEdit* dest_ip_ = nullptr;
    QSpinBox* dest_port_ = nullptr;
    QLineEdit* extra_dsts_edit_ = nullptr;
    QComboBox* lan_peer_combo_ = nullptr;
    QComboBox* primary_nic_ = nullptr;
    QComboBox* secondary_nic_ = nullptr;

    QComboBox* codec_combo_ = nullptr;
    QLabel* hw_badge_ = nullptr;
    QCheckBox* match_obs_chk_ = nullptr;
    QSpinBox* width_spin_ = nullptr;
    QSpinBox* height_spin_ = nullptr;
    QDoubleSpinBox* fps_spin_ = nullptr;
    QComboBox* input_fmt_combo_ = nullptr;

    // LVC DCT group
    QWidget* dct_group_ = nullptr;
    QSlider* quality_slider_ = nullptr;
    QLabel* quality_val_ = nullptr;
    QComboBox* chroma_combo_ = nullptr;
    QComboBox* slice_h_combo_ = nullptr;

    // H.264 / H.265 group
    QWidget* hw_group_ = nullptr;
    QSpinBox* bitrate_spin_ = nullptr;
    QSpinBox* keyint_spin_ = nullptr;
    QPushButton* force_idr_btn_ = nullptr;

    // AIMD Adaptive Quality
    QCheckBox* aimd_chk_ = nullptr;
    QSpinBox* q_min_spin_ = nullptr;
    QSpinBox* q_max_spin_ = nullptr;

    // Transport & Reliability
    QSpinBox* mtu_spin_ = nullptr;
    QCheckBox* crc_chk_ = nullptr;
    QSpinBox* fec_spin_ = nullptr;
    QDoubleSpinBox* pace_spin_ = nullptr;
    QSpinBox* threads_spin_ = nullptr;

    // 1-2ch Stereo Audio TX
    QCheckBox* audio_en_chk_ = nullptr;
    QComboBox* audio_track_combo_ = nullptr;
    QComboBox* audio_ch_combo_ = nullptr;
    QComboBox* audio_fmt_combo_ = nullptr;
};

class SenderOutputPage : public QWidget {
    Q_OBJECT
public:
    explicit SenderOutputPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void loadFromSettings();
    void setMainDestination(const QString& ip, uint16_t port);
    void refresh();

private:
    QTabWidget* tabs_ = nullptr;
    SenderChannelEditor* main_editor_ = nullptr;
    SenderChannelEditor* preview_editor_ = nullptr;
};

}  // namespace obs_lanvid::ui
