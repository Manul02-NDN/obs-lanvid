#include "ui/theme/vu_meter_widget.hpp"

#include <QPainter>
#include <algorithm>

namespace obs_lanvid::ui {

VuMeterWidget::VuMeterWidget(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(10);
    setMaximumHeight(14);
    setMinimumWidth(64);
}

void VuMeterWidget::setLevelDbfs(float dbfs) {
    dbfs_ = std::clamp(dbfs, -96.0f, 0.0f);
    update();
}

void VuMeterWidget::paintEvent(QPaintEvent* /*event*/) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF bg = QRectF(rect()).adjusted(0.5, 1.0, -0.5, -1.0);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(25, 30, 39));
    p.drawRoundedRect(bg, 3.0, 3.0);

    const float norm = std::clamp((dbfs_ + 60.0f) / 60.0f, 0.0f, 1.0f);
    const int segments = 20;
    const int lit = int(std::round(norm * float(segments)));
    const double pad = 2.0;
    const double seg_w = (bg.width() - pad * 2.0 - (segments - 1) * 1.5) / double(segments);
    if (seg_w <= 0.5) return;

    for (int i = 0; i < segments; ++i) {
        const double x = bg.left() + pad + i * (seg_w + 1.5);
        const QRectF r(x, bg.top() + 2.0, seg_w, bg.height() - 4.0);
        QColor c(42, 48, 60);
        if (i < lit) {
            if (i >= 17) c = QColor(239, 68, 68);
            else if (i >= 13) c = QColor(245, 158, 11);
            else c = QColor(34, 197, 94);
        }
        p.setBrush(c);
        p.drawRoundedRect(r, 1.2, 1.2);
    }
}

}  // namespace obs_lanvid::ui
