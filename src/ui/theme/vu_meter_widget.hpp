#pragma once
// Compact horizontal broadcast VU peak meter (-60..0 dBFS) for stereo/intercom levels.

#include <QWidget>

namespace obs_lanvid::ui {

class VuMeterWidget : public QWidget {
    Q_OBJECT
public:
    explicit VuMeterWidget(QWidget* parent = nullptr);
    void setLevelDbfs(float dbfs);
    float levelDbfs() const { return dbfs_; }
    QSize sizeHint() const override { return {120, 12}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    float dbfs_ = -96.0f;
};

}  // namespace obs_lanvid::ui
