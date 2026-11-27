#pragma once
// Page 7: Live Telemetry Dashboard (Sparklines, Packet Health, Audio Meters) + System Diagnostics & JSON Config.

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QWidget>

#include "core/lanvid_backend.hpp"
#include "ui/theme/lanvid_theme.hpp"
#include "ui/theme/sparkline_widget.hpp"
#include "ui/theme/vu_meter_widget.hpp"

namespace obs_lanvid::ui {

class TelemetrySystemPage : public QWidget {
    Q_OBJECT
public:
    explicit TelemetrySystemPage(ILanVidBackend& backend, QWidget* parent = nullptr);
    void refresh();

signals:
    void settingsImportedOrReset();

private:
    ILanVidBackend& backend_;

    QComboBox* stream_selector_ = nullptr;
    KpiTile kpi_lat_;
    KpiTile kpi_fps_;
    KpiTile kpi_bitrate_;
    KpiTile kpi_health_;

    SparklineWidget* sp_latency_ = nullptr;
    SparklineWidget* sp_bitrate_ = nullptr;
    SparklineWidget* sp_loss_ = nullptr;

    VuMeterWidget* aud_l_vu_ = nullptr;
    VuMeterWidget* aud_r_vu_ = nullptr;
    QLabel* detail_stats_lbl_ = nullptr;

    QLabel* runtime_info_lbl_ = nullptr;
    QCheckBox* simd_chk_ = nullptr;
    QTableWidget* codecs_table_ = nullptr;
    QPlainTextEdit* log_view_ = nullptr;
};

}  // namespace obs_lanvid::ui
