#pragma once
// OBS-harmonized Dark / Light Qt6 stylesheet and reusable studio card/badge builders.

#include <QFrame>
#include <QLabel>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

namespace obs_lanvid::ui {

QString build_studio_stylesheet(bool dark);

// Creates a visually crisp elevated card frame with optional header title & subtitle.
QFrame* make_card(QWidget* parent = nullptr, const QString& title = {}, const QString& subtitle = {});

// Creates a semantic pill badge (role: "pgm", "pvw", "stby", "rec", "live", "hw", "ok", "warn", "info").
QLabel* make_badge(const QString& text, const QString& role = "info", QWidget* parent = nullptr);
void set_badge_role(QLabel* badge, const QString& role);

// Creates a compact KPI metric box (label + large tabular value + subtext).
struct KpiTile {
    QFrame* frame = nullptr;
    QLabel* title = nullptr;
    QLabel* value = nullptr;
    QLabel* sub = nullptr;
};
KpiTile make_kpi_tile(const QString& title, const QString& initial_value,
                      const QString& sub = {}, QWidget* parent = nullptr);

}  // namespace obs_lanvid::ui
