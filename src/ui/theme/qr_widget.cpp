#include "ui/theme/qr_widget.hpp"

#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace obs_lanvid::ui {

namespace {

// QR Version 1..10 ECC Level M tables (byte mode)
struct VersionM {
    int ec_per_block;
    int g1_blocks;
    int g1_data;
    int g2_blocks;
    int g2_data;
    int align_count;
    int align[3];
};

constexpr VersionM kVerM[11] = {
    {0, 0, 0, 0, 0, 0, {0, 0, 0}},
    {10, 1, 16, 0, 0, 0, {0, 0, 0}},           // v1:  16 bytes
    {16, 1, 28, 0, 0, 2, {6, 18, 0}},          // v2:  28 bytes
    {26, 1, 44, 0, 0, 2, {6, 22, 0}},          // v3:  44 bytes
    {18, 2, 32, 0, 0, 2, {6, 26, 0}},          // v4:  64 bytes
    {24, 2, 43, 0, 0, 2, {6, 30, 0}},          // v5:  86 bytes
    {16, 4, 27, 0, 0, 2, {6, 34, 0}},          // v6: 108 bytes
    {18, 4, 31, 0, 0, 3, {6, 22, 38}},         // v7: 124 bytes
    {22, 2, 38, 2, 39, 3, {6, 24, 42}},        // v8: 154 bytes
    {22, 3, 36, 2, 37, 3, {6, 26, 46}},        // v9: 182 bytes
    {26, 4, 43, 1, 44, 3, {6, 28, 50}},        // v10: 216 bytes
};

uint8_t gf_mul(uint8_t x, uint8_t y) {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return uint8_t(z);
}

std::vector<uint8_t> rs_divisor(int degree) {
    std::vector<uint8_t> r(size_t(degree), 0);
    r[size_t(degree) - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            r[size_t(j)] = gf_mul(r[size_t(j)], root);
            if (j + 1 < degree) r[size_t(j)] ^= r[size_t(j) + 1];
        }
        root = gf_mul(root, 0x02);
    }
    return r;
}

std::vector<uint8_t> rs_remainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& div) {
    std::vector<uint8_t> r(div.size(), 0);
    for (uint8_t b : data) {
        const uint8_t factor = b ^ r[0];
        r.erase(r.begin());
        r.push_back(0);
        for (size_t i = 0; i < r.size(); ++i) r[i] ^= gf_mul(div[i], factor);
    }
    return r;
}

struct Grid {
    int size;
    std::vector<uint8_t> dark;
    std::vector<uint8_t> func;
    explicit Grid(int s) : size(s), dark(size_t(s) * size_t(s), 0), func(size_t(s) * size_t(s), 0) {}
    void set(int x, int y, bool d) {
        if (x < 0 || y < 0 || x >= size || y >= size) return;
        dark[size_t(y) * size_t(size) + size_t(x)] = d ? 1 : 0;
        func[size_t(y) * size_t(size) + size_t(x)] = 1;
    }
    bool is_func(int x, int y) const { return func[size_t(y) * size_t(size) + size_t(x)] != 0; }
};

void finder(Grid& g, int cx, int cy) {
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            const int d = std::max(std::abs(dx), std::abs(dy));
            g.set(cx + dx, cy + dy, d != 2 && d != 4);
        }
    }
}

void alignment(Grid& g, int cx, int cy) {
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            g.set(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }
}

void format_bits(Grid& g, int mask) {
    const int data = (0 << 3) | mask;  // ECC M = 00
    int rem = data;
    for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    const int bits = ((data << 10) | rem) ^ 0x5412;
    auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
    const int s = g.size;
    for (int i = 0; i <= 5; ++i) g.set(8, i, bit(i));
    g.set(8, 7, bit(6));
    g.set(8, 8, bit(7));
    g.set(7, 8, bit(8));
    for (int i = 9; i < 15; ++i) g.set(14 - i, 8, bit(i));
    for (int i = 0; i < 8; ++i) g.set(s - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; ++i) g.set(8, s - 15 + i, bit(i));
    g.set(8, s - 8, true);
}

void version_bits(Grid& g, int ver) {
    if (ver < 7) return;
    int rem = ver;
    for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    const int bits = (ver << 12) | rem;
    const int s = g.size;
    for (int i = 0; i < 18; ++i) {
        const bool b = ((bits >> i) & 1) != 0;
        const int a = s - 11 + (i % 3);
        const int c = i / 3;
        g.set(a, c, b);
        g.set(c, a, b);
    }
}

}  // namespace

QrMatrix encode_qr_code(const std::string& text) {
    QrMatrix out;
    const size_t n = text.size();
    int ver = 0;
    for (int v = 1; v <= 10; ++v) {
        const int total_data = kVerM[v].g1_blocks * kVerM[v].g1_data + kVerM[v].g2_blocks * kVerM[v].g2_data;
        const size_t count_bits = (v >= 10) ? 16u : 8u;
        if (4u + count_bits + n * 8u <= size_t(total_data) * 8u) {
            ver = v;
            break;
        }
    }
    if (!ver) return out;
    const VersionM& vi = kVerM[ver];
    const size_t data_cw = size_t(vi.g1_blocks * vi.g1_data + vi.g2_blocks * vi.g2_data);

    std::vector<uint8_t> bits;
    auto put = [&](uint32_t v, int nb) {
        for (int i = nb - 1; i >= 0; --i) bits.push_back(uint8_t((v >> i) & 1));
    };
    put(0x4, 4);  // Byte mode
    put(uint32_t(n), ver >= 10 ? 16 : 8);
    for (unsigned char c : text) put(c, 8);
    const size_t cap = data_cw * 8u;
    for (int i = 0; i < 4 && bits.size() < cap; ++i) bits.push_back(0);
    while (bits.size() % 8 != 0) bits.push_back(0);

    std::vector<uint8_t> data;
    data.reserve(data_cw);
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t b = 0;
        for (int k = 0; k < 8; ++k) b = uint8_t((b << 1) | bits[i + size_t(k)]);
        data.push_back(b);
    }
    for (uint8_t pad = 0xEC; data.size() < data_cw; pad ^= (0xEC ^ 0x11)) data.push_back(pad);

    const auto div = rs_divisor(vi.ec_per_block);
    std::vector<std::vector<uint8_t>> dblocks, eblocks;
    size_t off = 0;
    for (int b = 0; b < vi.g1_blocks; ++b) {
        std::vector<uint8_t> blk(data.begin() + ptrdiff_t(off), data.begin() + ptrdiff_t(off + size_t(vi.g1_data)));
        off += size_t(vi.g1_data);
        eblocks.push_back(rs_remainder(blk, div));
        dblocks.push_back(std::move(blk));
    }
    for (int b = 0; b < vi.g2_blocks; ++b) {
        std::vector<uint8_t> blk(data.begin() + ptrdiff_t(off), data.begin() + ptrdiff_t(off + size_t(vi.g2_data)));
        off += size_t(vi.g2_data);
        eblocks.push_back(rs_remainder(blk, div));
        dblocks.push_back(std::move(blk));
    }

    const int max_d = std::max(vi.g1_data, vi.g2_data);
    std::vector<uint8_t> cw;
    for (int i = 0; i < max_d; ++i) {
        for (const auto& blk : dblocks) {
            if (i < int(blk.size())) cw.push_back(blk[size_t(i)]);
        }
    }
    for (int i = 0; i < vi.ec_per_block; ++i) {
        for (const auto& eb : eblocks) cw.push_back(eb[size_t(i)]);
    }

    const int size = 17 + 4 * ver;
    Grid g(size);
    for (int i = 0; i < size; ++i) {
        g.set(6, i, i % 2 == 0);
        g.set(i, 6, i % 2 == 0);
    }
    finder(g, 3, 3);
    finder(g, size - 4, 3);
    finder(g, 3, size - 4);
    for (int i = 0; i < vi.align_count; ++i) {
        for (int j = 0; j < vi.align_count; ++j) {
            const int ax = vi.align[i];
            const int ay = vi.align[j];
            if ((ax == 6 && ay == 6) || (ax == 6 && ay == size - 7) || (ax == size - 7 && ay == 6)) continue;
            alignment(g, ax, ay);
        }
    }
    format_bits(g, 0);
    version_bits(g, ver);

    size_t bi = 0;
    const size_t total_bits = cw.size() * 8u;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? size - 1 - vert : vert;
                if (g.is_func(x, y)) continue;
                bool d = false;
                if (bi < total_bits) d = ((cw[bi >> 3] >> (7 - (bi & 7))) & 1) != 0;
                ++bi;
                if ((x + y) % 2 == 0) d = !d;
                g.dark[size_t(y) * size_t(size) + size_t(x)] = d ? 1 : 0;
            }
        }
    }

    out.size = size;
    out.version = ver;
    out.modules = std::move(g.dark);
    return out;
}

QrWidget::QrWidget(QWidget* parent) : QWidget(parent) {
    setMinimumSize(140, 140);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void QrWidget::setUri(const QString& uri) {
    if (uri_ == uri) return;
    uri_ = uri;
    matrix_ = encode_qr_code(uri_.toStdString());
    setToolTip(uri_);
    update();
}

void QrWidget::paintEvent(QPaintEvent* /*event*/) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int side = std::min(width(), height());
    const QRectF card((width() - side) * 0.5, (height() - side) * 0.5, side, side);

    QPainterPath path;
    path.addRoundedRect(card, 12.0, 12.0);
    p.fillPath(path, QColor(255, 255, 255));
    p.setPen(QPen(QColor(210, 218, 230), 1.0));
    p.drawPath(path);

    if (matrix_.size <= 0) {
        p.setPen(QColor(100, 116, 139));
        p.drawText(card, Qt::AlignCenter, "QR");
        return;
    }

    p.setRenderHint(QPainter::Antialiasing, false);
    const double quiet = std::max(10.0, side * 0.08);
    const double cell = (side - 2.0 * quiet) / double(matrix_.size);
    const QColor ink(15, 23, 42);
    for (int y = 0; y < matrix_.size; ++y) {
        for (int x = 0; x < matrix_.size; ++x) {
            if (!matrix_.dark(x, y)) continue;
            const QRectF r(card.left() + quiet + x * cell,
                           card.top() + quiet + y * cell,
                           cell + 0.35, cell + 0.35);
            p.fillRect(r, ink);
        }
    }
}

}  // namespace obs_lanvid::ui
