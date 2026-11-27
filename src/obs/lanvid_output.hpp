#pragma once
// Live OBS Program & Preview Video + Stereo Audio Output bridge to LanVid Sender TX.

#include "core/lanvid_backend.hpp"

namespace obs_lanvid::obs_integration {

class ObsOutputBridge {
public:
    ObsOutputBridge();
    ~ObsOutputBridge();

    ObsOutputBridge(const ObsOutputBridge&) = delete;
    ObsOutputBridge& operator=(const ObsOutputBridge&) = delete;

    void on_sender_lifecycle(bool is_preview, bool running, const SenderChannelConfig& cfg);
    void on_preview_scene_changed();
    void stop_all();

private:
    struct Channel;
    void start_channel(bool is_preview, const SenderChannelConfig& cfg);
    void stop_channel(bool is_preview);

    Channel* main_ = nullptr;
    Channel* preview_ = nullptr;
};

}  // namespace obs_lanvid::obs_integration
