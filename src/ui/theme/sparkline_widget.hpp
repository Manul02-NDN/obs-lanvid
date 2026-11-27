#pragma once
// Real-time mini-sparkline telemetry chart widget (Latency / Bitrate / Loss).

#include <QColor>
#include <QWidget>
#include <deque>

namespace obs_lanvid::ui {

class SparklineWidget : public QWidget {
    Q_OBJECT
public:
    explicit SparklineWidget(const QString& title, const QString& unit,
                             const QColor& accent, QWidget* parent = nullptr);
    void setTitle(const QString& title);
    void setSamples(const std::deque<double>& samples, double fixed_max = 0.0);
    QSize sizeHint() const override { return {220, 88}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString title_;
    QString unit_;
    QColor accent_;
    std::deque<double> samples_;
    double fixed_max_ = 0.0;
};

}  // namespace obs_lanvid::ui
