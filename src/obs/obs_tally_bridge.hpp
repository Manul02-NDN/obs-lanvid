#pragma once
// OBS Frontend Event Bridge: Auto-Tally (PVW/PGM scene sync), ISO Recording sync,
// OBS theme change sync, and 1-click "Add Multi-Cam Slot as OBS Source".

#include <cstdint>
#include <functional>
#include <string>

namespace obs_lanvid::obs_integration {

void init_frontend_bridge(std::function<void(bool dark)> on_theme_changed,
                          std::function<void()> on_preview_changed,
                          std::function<void()> on_exit);
void shutdown_frontend_bridge();

// Adds a new "lanvid_source" bound to `slot_index` into the currently active OBS scene.
bool add_multicam_slot_to_current_obs_scene(uint32_t slot_index, const std::string& source_name);

}  // namespace obs_lanvid::obs_integration
