#pragma once
// Main OBS Tools Window: "LanVid Control Center" (Header + 7-Section Sidebar + Stacked Pages + Status Footer).

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <array>
#include <memory>

#include "cfx_obs/obs_cfx_host.hpp"
#include "core/lanvid_backend.hpp"

namespace obs_lanvid::ui {

class DashboardNetworkPage;
class MultiCamPage;
class CameraControlPage;
class SenderOutputPage;
class TallyIntercomPage;
class IsoVideoBusPage;
class TelemetrySystemPage;

class ControlCenterDialog : public QDialog {
    Q_OBJECT
public:
    explicit ControlCenterDialog(ILanVidBackend& backend, bool dark_theme = true, QWidget* parent = nullptr);
    ~ControlCenterDialog() override;
    void setDarkTheme(bool dark);
    void showQrModal();
    void openCfxEditor();
    void selectPage(int index);

private:
    void buildUi();
    void rebuildForLanguage();
    void refreshAll();

    ILanVidBackend& backend_;
    bool dark_theme_ = true;
    int current_page_ = 0;

    QTimer* timer_ = nullptr;

    QLabel* hub_status_badge_ = nullptr;
    QComboBox* preset_combo_ = nullptr;
    QComboBox* lang_combo_ = nullptr;
    QPushButton* theme_btn_ = nullptr;

    std::array<QPushButton*, 7> nav_btns_{};
    QStackedWidget* stack_ = nullptr;

    DashboardNetworkPage* page_dashboard_ = nullptr;
    MultiCamPage* page_multicam_ = nullptr;
    CameraControlPage* page_cam_ctrl_ = nullptr;
    SenderOutputPage* page_sender_ = nullptr;
    TallyIntercomPage* page_tally_ = nullptr;
    IsoVideoBusPage* page_iso_ = nullptr;
    TelemetrySystemPage* page_telemetry_ = nullptr;

    QLabel* footer_lbl_ = nullptr;
    std::unique_ptr<obs_lanvid::cfx::ObsCfxFilterChain> cfx_preview_chain_;
    std::unique_ptr<obs_lanvid::cfx::ObsCfxEditorWindow> cfx_preview_editor_;
};

}  // namespace obs_lanvid::ui
