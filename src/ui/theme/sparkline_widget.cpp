#include "ui/theme/sparkline_widget.hpp"

#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>

namespace obs_lanvid::ui {

SparklineWidget::SparklineWidget(const QString& title, const QString& unit,
                                 const QColor& accent, QWidget* parent)
    : QWidget(parent), title_(title), unit_(unit), accent_(accent) {
    setMinimumSize(130, 84);
}

void SparklineWidget::setTitle(const QString& title) {
    title_ = title;
    update();
}

void SparklineWidget::setSamples(const std::deque<double>& samples, double fixed_max) {
    samples_ = samples;
    fixed_max_ = fixed_max;
    update();
}

void SparklineWidget::paintEvent(QPaintEvent* /*event*/) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setBrush(QColor(22, 26, 34));
    p.setPen(QPen(QColor(45, 51, 64), 1.0));
    p.drawRoundedRect(box, 8.0, 8.0);

    // Header text
    const double cur = samples_.empty() ? 0.0 : samples_.back();
    QFont f = font();
    f.setPointSize(11);
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    p.setPen(QColor(148, 163, 184));
    p.drawText(QRectF(box.left() + 10, box.top() + 6, box.width() - 20, 18), Qt::AlignLeft, title_);

    p.setPen(QColor(248, 250, 252));
    p.drawText(QRectF(box.left() + 10, box.top() + 6, box.width() - 20, 18), Qt::AlignRight,
               QString::number(cur, 'f', cur < 10.0 ? 2 : 1) + " " + unit_);

    const QRectF plot = box.adjusted(10, 28, -10, -10);
    // Subtle horizontal grid
    p.setPen(QPen(QColor(40, 47, 60), 1.0, Qt::DashLine));
    p.drawLine(QPointF(plot.left(), plot.top() + plot.height() * 0.5),
               QPointF(plot.right(), plot.top() + plot.height() * 0.5));

    if (samples_.size() < 2) return;

    double hi = fixed_max_;
    if (hi <= 0.0) {
        hi = 1.0;
        for (double v : samples_) hi = std::max(hi, v * 1.2);
    }

    QPainterPath line;
    QPainterPath fill;
    const size_t n = samples_.size();
    for (size_t i = 0; i < n; ++i) {
        const double nx = double(i) / double(n - 1);
        const double ny = std::clamp(samples_[i] / hi, 0.0, 1.0);
        const QPointF pt(plot.left() + nx * plot.width(), plot.bottom() - ny * plot.height());
        if (i == 0) {
            line.moveTo(pt);
            fill.moveTo(QPointF(pt.x(), plot.bottom()));
            fill.lineTo(pt);
        } else {
            line.lineTo(pt);
            fill.lineTo(pt);
        }
    }
    fill.lineTo(QPointF(plot.right(), plot.bottom()));
    fill.closeSubpath();

    QLinearGradient grad(plot.topLeft(), plot.bottomLeft());
    QColor top_c = accent_;
    top_c.setAlpha(90);
    QColor bot_c = accent_;
    bot_c.setAlpha(8);
    grad.setColorAt(0.0, top_c);
    grad.setColorAt(1.0, bot_c);

    p.fillPath(fill, grad);
    p.setPen(QPen(accent_, 2.0));
    p.drawPath(line);
}

}  // namespace obs_lanvid::ui
