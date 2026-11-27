#pragma once
// Self-contained ISO/IEC 18004 QR Code Qt6 widget (versions 1..10, ECC M) for lanvid:// pairing.

#include <QWidget>
#include <cstdint>
#include <string>
#include <vector>

namespace obs_lanvid::ui {

struct QrMatrix {
    int size = 0;
    int version = 0;
    std::vector<uint8_t> modules;
    bool dark(int x, int y) const noexcept {
        return x >= 0 && y >= 0 && x < size && y < size &&
               modules[size_t(y) * size_t(size) + size_t(x)] != 0;
    }
};

QrMatrix encode_qr_code(const std::string& text);

class QrWidget : public QWidget {
    Q_OBJECT
public:
    explicit QrWidget(QWidget* parent = nullptr);
    void setUri(const QString& uri);
    QString uri() const { return uri_; }
    QSize sizeHint() const override { return {180, 180}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString uri_;
    QrMatrix matrix_;
};

}  // namespace obs_lanvid::ui
