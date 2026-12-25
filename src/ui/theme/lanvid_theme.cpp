#include "ui/theme/lanvid_theme.hpp"

#include <QHBoxLayout>
#include <QStyle>

namespace obs_lanvid::ui {

QString build_studio_stylesheet(bool dark) {
    if (dark) {
        return QStringLiteral(R"(
QWidget#LanVidRoot, QDialog#LanVidRoot {
    background-color: #1F1F1F;
    color: #F2F2F7;
    font-size: 13px;
}
QLabel, QCheckBox, QRadioButton {
    color: #F2F2F7;
    background: transparent;
}
QCheckBox {
    spacing: 7px;
}
QCheckBox::indicator {
    width: 16px;
    height: 16px;
    border-radius: 4px;
    border: 1px solid #343438;
    background-color: #18181A;
}
QCheckBox::indicator:hover {
    border-color: #88B2FF;
}
QCheckBox::indicator:checked {
    background-color: #6490E2;
    border-color: #6490E2;
}
QFrame#LanVidHeader {
    background-color: #1F1F1F;
    border-bottom: 1px solid #343438;
}
QFrame#LanVidSidebar {
    background-color: #1F1F1F;
    border-right: 1px solid #343438;
}
QFrame#LanVidFooter {
    background-color: #1F1F1F;
    border-top: 1px solid #343438;
}
QFrame#LanVidFooter QLabel {
    color: #A8A8AC;
    font-size: 12px;
}
QScrollBar:vertical {
    background: #1F1F1F;
    width: 8px;
    margin: 0;
}
QScrollBar::handle:vertical {
    background: #3B3B40;
    min-height: 28px;
    border-radius: 4px;
}
QScrollBar::handle:vertical:hover {
    background: #343438;
}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
    background: none;
    height: 0px;
}
QScrollBar:horizontal {
    background: #1F1F1F;
    height: 8px;
}
QScrollBar::handle:horizontal {
    background: #3B3B40;
    min-width: 28px;
    border-radius: 4px;
}
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {
    background: none;
    width: 0px;
}
QScrollArea {
    background: transparent;
    border: none;
}
QWidget#LanVidPageContent {
    background: transparent;
}
QFrame[card="true"] {
    background-color: #262626;
    border: 1px solid #343438;
    border-radius: 12px;
}
QFrame[card="true"][tally="pgm"] {
    border: 2px solid #F25F5C;
    background-color: #251c20;
}
QFrame[card="true"][tally="pvw"] {
    border: 2px solid #68CE67;
    background-color: #1b2621;
}
QFrame[card="true"][selected="true"] {
    border: 2px solid #6490E2;
}
QFrame[kpi="true"] {
    background-color: #262626;
    border: 1px solid #343438;
    border-radius: 8px;
}
QLabel[role="cardTitle"] {
    font-size: 14px;
    font-weight: 600;
    color: #F2F2F7;
}
QLabel[role="pageTitle"] {
    font-size: 19px;
    font-weight: 700;
    color: #F2F2F7;
}
QLabel[role="muted"] {
    color: #A8A8AC;
    font-size: 12px;
}
QLabel[role="kpiValue"] {
    font-size: 20px;
    font-weight: 700;
    color: #F2F2F7;
}
QLabel[role="timecode"] {
    font-family: Menlo, Consolas, "SF Mono", monospace;
    font-size: 24px;
    font-weight: 700;
    color: #F2F2F7;
    background-color: #18181A;
    border: 1px solid #343438;
    border-radius: 8px;
    padding: 6px 14px;
}
QLabel[badge="true"] {
    border-radius: 9px;
    padding: 2px 8px;
    font-size: 11px;
    font-weight: 600;
}
QLabel[badge="true"][brole="info"] { background-color: #263248; color: #93c5fd; }
QLabel[badge="true"][brole="hw"]   { background-color: #1e3a5f; color: #88B2FF; }
QLabel[badge="true"][brole="ok"]   { background-color: #173626; color: #4ade80; }
QLabel[badge="true"][brole="pvw"]  { background-color: #15803d; color: #ffffff; }
QLabel[badge="true"][brole="pgm"]  { background-color: #dc2626; color: #ffffff; }
QLabel[badge="true"][brole="rec"]  { background-color: #b91c1c; color: #ffffff; }
QLabel[badge="true"][brole="live"] { background-color: #6490E2; color: #ffffff; }
QLabel[badge="true"][brole="warn"] { background-color: #4a3415; color: #fbbf24; }
QLabel[badge="true"][brole="stby"] { background-color: #343438; color: #A8A8AC; }

QPushButton {
    background-color: #282d38;
    color: #F2F2F7;
    border: 1px solid #383f4f;
    border-radius: 6px;
    padding: 6px 12px;
    font-weight: 500;
}
QPushButton:hover {
    background-color: #323947;
    border-color: #4b5568;
}
QPushButton:pressed {
    background-color: #222731;
}
QPushButton:checked {
    background-color: #6490E2;
    border-color: #6490E2;
    color: #ffffff;
}
QPushButton[compact="true"] {
    padding: 4px 8px;
    font-size: 12px;
}
QPushButton[btn="primary"] {
    background-color: #6490E2;
    border-color: #6490E2;
    color: #ffffff;
    font-weight: 600;
}
QPushButton[btn="primary"]:hover { background-color: #1d4ed8; }
QPushButton[btn="success"] {
    background-color: #15803d;
    border-color: #68CE67;
    color: #ffffff;
    font-weight: 600;
}
QPushButton[btn="success"]:hover { background-color: #166534; }
QPushButton[btn="danger"] {
    background-color: #dc2626;
    border-color: #F25F5C;
    color: #ffffff;
    font-weight: 600;
}
QPushButton[btn="danger"]:hover { background-color: #b91c1c; }
QPushButton[btn="amber"] {
    background-color: #b45309;
    border-color: #E5A043;
    color: #ffffff;
    font-weight: 600;
}
QPushButton[btn="nav"] {
    text-align: left;
    background-color: transparent;
    border: 1px solid transparent;
    border-radius: 8px;
    padding: 9px 12px;
    font-size: 13px;
    color: #DCDCE2;
}
QPushButton[btn="nav"]:hover {
    background-color: #232833;
    color: #ffffff;
}
QPushButton[btn="nav"]:checked {
    background-color: #22304a;
    border-color: #6490E2;
    color: #ffffff;
    font-weight: 600;
}

QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {
    background-color: #18181A;
    color: #F2F2F7;
    border: 1px solid #333a49;
    border-radius: 6px;
    padding: 5px 8px;
    min-height: 22px;
}
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus {
    border-color: #6490E2;
}
QComboBox QAbstractItemView {
    background-color: #1c2029;
    color: #F2F2F7;
    selection-background-color: #6490E2;
    border: 1px solid #333a49;
}
QTableWidget {
    background-color: #161920;
    alternate-background-color: #1b1f28;
    color: #F2F2F7;
    gridline-color: #282e3b;
    border: 1px solid #343438;
    border-radius: 6px;
    selection-background-color: #223556;
}
QHeaderView::section {
    background-color: #1e232d;
    color: #A8A8AC;
    border: none;
    border-bottom: 1px solid #343438;
    padding: 6px 8px;
    font-weight: 600;
    font-size: 12px;
}
QGroupBox {
    border: 1px solid #343438;
    border-radius: 8px;
    margin-top: 10px;
    padding-top: 10px;
    font-weight: 600;
    color: #DCDCE2;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 10px;
    padding: 0 6px;
}
QTabWidget::pane {
    border: 1px solid #343438;
    border-radius: 8px;
    background-color: #262626;
}
QTabBar::tab {
    background-color: #181b22;
    color: #A8A8AC;
    border: 1px solid #343438;
    border-bottom: none;
    border-top-left-radius: 6px;
    border-top-right-radius: 6px;
    padding: 7px 14px;
    margin-right: 4px;
}
QTabBar::tab:selected {
    background-color: #262626;
    color: #ffffff;
    font-weight: 600;
}
QSlider::groove:horizontal {
    height: 6px;
    background: #2b313f;
    border-radius: 3px;
}
QSlider::sub-page:horizontal {
    background: #6490E2;
    border-radius: 3px;
}
QSlider::handle:horizontal {
    width: 14px;
    height: 14px;
    margin: -4px 0;
    border-radius: 7px;
    background: #F2F2F7;
    border: 2px solid #6490E2;
}
QPlainTextEdit {
    background-color: #12151b;
    color: #DCDCE2;
    border: 1px solid #2b313f;
    border-radius: 6px;
    font-family: Menlo, Consolas, "SF Mono", monospace;
    font-size: 11px;
}
)");
    }

    return QStringLiteral(R"(
QWidget#LanVidRoot, QDialog#LanVidRoot {
    background-color: #f3f5f9;
    color: #1e293b;
    font-size: 13px;
}
QLabel, QCheckBox, QRadioButton {
    color: #1e293b;
    background: transparent;
}
QCheckBox {
    spacing: 7px;
}
QCheckBox::indicator {
    width: 16px;
    height: 16px;
    border-radius: 4px;
    border: 1px solid #A8A8AC;
    background-color: #ffffff;
}
QCheckBox::indicator:checked {
    background-color: #6490E2;
    border-color: #6490E2;
}
QFrame#LanVidHeader {
    background-color: #ffffff;
    border-bottom: 1px solid #dbe2ec;
}
QFrame#LanVidSidebar {
    background-color: #F2F2F7;
    border-right: 1px solid #dbe2ec;
}
QFrame#LanVidFooter {
    background-color: #ffffff;
    border-top: 1px solid #dbe2ec;
}
QFrame#LanVidFooter QLabel {
    color: #64748b;
    font-size: 12px;
}
QScrollBar:vertical { background: #f3f5f9; width: 8px; }
QScrollBar::handle:vertical { background: #DCDCE2; min-height: 28px; border-radius: 4px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; height: 0px; }
QScrollArea { background: transparent; border: none; }
QWidget#LanVidPageContent { background: transparent; }
QFrame[card="true"] {
    background-color: #ffffff;
    border: 1px solid #dce3ee;
    border-radius: 12px;
}
QFrame[card="true"][tally="pgm"] {
    border: 2px solid #dc2626;
    background-color: #fef2f2;
}
QFrame[card="true"][tally="pvw"] {
    border: 2px solid #16a34a;
    background-color: #f0fdf4;
}
QFrame[card="true"][selected="true"] {
    border: 2px solid #6490E2;
}
QFrame[kpi="true"] {
    background-color: #F2F2F7;
    border: 1px solid #dce3ee;
    border-radius: 8px;
}
QLabel[role="cardTitle"] { font-size: 14px; font-weight: 600; color: #0f172a; }
QLabel[role="pageTitle"] { font-size: 19px; font-weight: 700; color: #0f172a; }
QLabel[role="muted"] { color: #64748b; font-size: 12px; }
QLabel[role="kpiValue"] { font-size: 20px; font-weight: 700; color: #0f172a; }
QLabel[role="timecode"] {
    font-family: Menlo, Consolas, "SF Mono", monospace;
    font-size: 24px;
    font-weight: 700;
    color: #0f172a;
    background-color: #F2F2F7;
    border: 1px solid #DCDCE2;
    border-radius: 8px;
    padding: 6px 14px;
}
QLabel[badge="true"] { border-radius: 9px; padding: 2px 8px; font-size: 11px; font-weight: 600; }
QLabel[badge="true"][brole="info"] { background-color: #dbeafe; color: #1d4ed8; }
QLabel[badge="true"][brole="hw"]   { background-color: #e0f2fe; color: #0369a1; }
QLabel[badge="true"][brole="ok"]   { background-color: #dcfce7; color: #15803d; }
QLabel[badge="true"][brole="pvw"]  { background-color: #16a34a; color: #ffffff; }
QLabel[badge="true"][brole="pgm"]  { background-color: #dc2626; color: #ffffff; }
QLabel[badge="true"][brole="rec"]  { background-color: #b91c1c; color: #ffffff; }
QLabel[badge="true"][brole="live"] { background-color: #6490E2; color: #ffffff; }
QLabel[badge="true"][brole="warn"] { background-color: #fef3c7; color: #b45309; }
QLabel[badge="true"][brole="stby"] { background-color: #F2F2F7; color: #343438; }

QPushButton {
    background-color: #ffffff;
    color: #1e293b;
    border: 1px solid #DCDCE2;
    border-radius: 6px;
    padding: 6px 12px;
    font-weight: 500;
}
QPushButton:hover { background-color: #F2F2F7; }
QPushButton:checked { background-color: #6490E2; border-color: #6490E2; color: #ffffff; }
QPushButton[compact="true"] {
    padding: 4px 8px;
    font-size: 12px;
}
QPushButton[btn="primary"] { background-color: #6490E2; border-color: #6490E2; color: #ffffff; font-weight: 600; }
QPushButton[btn="success"] { background-color: #16a34a; border-color: #16a34a; color: #ffffff; font-weight: 600; }
QPushButton[btn="danger"]  { background-color: #dc2626; border-color: #dc2626; color: #ffffff; font-weight: 600; }
QPushButton[btn="amber"]   { background-color: #d97706; border-color: #d97706; color: #ffffff; font-weight: 600; }
QPushButton[btn="nav"] {
    text-align: left;
    background-color: transparent;
    border: 1px solid transparent;
    border-radius: 8px;
    padding: 9px 12px;
    color: #334155;
}
QPushButton[btn="nav"]:hover { background-color: #F2F2F7; color: #0f172a; }
QPushButton[btn="nav"]:checked { background-color: #dbeafe; border-color: #6490E2; color: #1d4ed8; font-weight: 600; }

QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {
    background-color: #ffffff;
    color: #0f172a;
    border: 1px solid #DCDCE2;
    border-radius: 6px;
    padding: 5px 8px;
    min-height: 22px;
}
QTableWidget {
    background-color: #ffffff;
    alternate-background-color: #F2F2F7;
    color: #1e293b;
    gridline-color: #F2F2F7;
    border: 1px solid #dce3ee;
    border-radius: 6px;
    selection-background-color: #dbeafe;
    selection-color: #0f172a;
}
QHeaderView::section {
    background-color: #F2F2F7;
    color: #343438;
    border: none;
    border-bottom: 1px solid #dce3ee;
    padding: 6px 8px;
    font-weight: 600;
    font-size: 12px;
}
QPlainTextEdit {
    background-color: #F2F2F7;
    color: #1e293b;
    border: 1px solid #DCDCE2;
    border-radius: 6px;
    font-family: Menlo, Consolas, "SF Mono", monospace;
    font-size: 11px;
}
)");
}

QFrame* make_card(QWidget* parent, const QString& title, const QString& subtitle) {
    auto* card = new QFrame(parent);
    card->setProperty("card", true);
    auto* lay = new QVBoxLayout(card);
    lay->setContentsMargins(14, 12, 14, 12);
    lay->setSpacing(10);

    if (!title.isEmpty()) {
        auto* hdr = new QVBoxLayout();
        hdr->setSpacing(2);
        auto* t = new QLabel(title, card);
        t->setProperty("role", "cardTitle");
        hdr->addWidget(t);
        if (!subtitle.isEmpty()) {
            auto* s = new QLabel(subtitle, card);
            s->setProperty("role", "muted");
            s->setWordWrap(true);
            hdr->addWidget(s);
        }
        lay->addLayout(hdr);
    }
    return card;
}

QLabel* make_badge(const QString& text, const QString& role, QWidget* parent) {
    auto* lbl = new QLabel(text, parent);
    lbl->setProperty("badge", true);
    lbl->setProperty("brole", role);
    lbl->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return lbl;
}

void set_badge_role(QLabel* badge, const QString& role) {
    if (!badge) return;
    badge->setProperty("brole", role);
    badge->style()->unpolish(badge);
    badge->style()->polish(badge);
}

KpiTile make_kpi_tile(const QString& title, const QString& initial_value,
                      const QString& sub, QWidget* parent) {
    KpiTile tile;
    tile.frame = new QFrame(parent);
    tile.frame->setProperty("kpi", true);
    auto* lay = new QVBoxLayout(tile.frame);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(3);

    tile.title = new QLabel(title, tile.frame);
    tile.title->setProperty("role", "muted");
    tile.title->setWordWrap(true);
    tile.value = new QLabel(initial_value, tile.frame);
    tile.value->setProperty("role", "kpiValue");
    lay->addWidget(tile.title);
    lay->addWidget(tile.value);
    if (!sub.isEmpty()) {
        tile.sub = new QLabel(sub, tile.frame);
        tile.sub->setProperty("role", "muted");
        tile.sub->setWordWrap(true);
        lay->addWidget(tile.sub);
    } else {
        tile.sub = new QLabel("", tile.frame);
        tile.sub->setProperty("role", "muted");
        tile.sub->setWordWrap(true);
        tile.sub->setVisible(false);
        lay->addWidget(tile.sub);
    }
    return tile;
}

}  // namespace obs_lanvid::ui
