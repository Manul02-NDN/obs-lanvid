#pragma once
// OBS Studio Source registration for unified "LanVid Source" (ULLC v12.2 Zero-Copy D3D11 + LVSP HEVC/H.264 + 48 kHz audio).

#include <functional>
#include <set>

struct obs_source;
using obs_source_t = struct obs_source;

namespace obs_lanvid::obs_integration {

void set_open_control_center_callback(std::function<void()> cb);
void register_lanvid_source();
void sync_lanvid_unified_sources_tally(const std::set<obs_source_t*>& pgm_sources,
                                       const std::set<obs_source_t*>& pvw_sources);

}  // namespace obs_lanvid::obs_integration
