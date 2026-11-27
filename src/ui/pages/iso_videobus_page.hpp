#pragma once
// Page 6: Multi-Cam ISO Recording (MP4/MKV/MOV + SMPTE Timecode) & OS Virtual Camera VideoBus.

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::ui {

class IsoVideoBusPage : public QWidget {
    Q_OBJECT
public:
    explicit IsoVideoBusPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void loadFromSettings();
    void refresh();

private:
    IsoSessionConfig gatherIsoConfig() const;
    void saveIsoConfig();
    void saveVideoBusConfig();

    ILanVidBackend& backend_;
    bool loading_ = false;

    QLineEdit* output_dir_ = nullptr;
    QLabel* disk_free_lbl_ = nullptr;
    QLineEdit* session_name_ = nullptr;
    QComboBox* container_combo_ = nullptr;
    QCheckBox* rec_pgm_chk_ = nullptr;
    QCheckBox* sync_obs_rec_chk_ = nullptr;
    QPushButton* rec_all_btn_ = nullptr;
    QLabel* timecode_lbl_ = nullptr;
    QTableWidget* iso_table_ = nullptr;

    QCheckBox* publish_bus_chk_ = nullptr;
    QSpinBox* vcam_count_spin_ = nullptr;
    QCheckBox* placeholder_chk_ = nullptr;
    QLineEdit* bus_name_edit_ = nullptr;
    QLabel* bus_status_badge_ = nullptr;
};

}  // namespace obs_lanvid::ui
