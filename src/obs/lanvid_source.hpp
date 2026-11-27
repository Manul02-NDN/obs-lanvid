#pragma once
// OBS Studio Source registration for "LanVid Source" (video + 2-ch stereo audio receiver).

#include <functional>

namespace obs_lanvid::obs_integration {

void set_open_control_center_callback(std::function<void()> cb);
void register_lanvid_source();

}  // namespace obs_lanvid::obs_integration
