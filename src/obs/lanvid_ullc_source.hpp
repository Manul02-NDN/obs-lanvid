#pragma once
// lanvid_ullc_source: Zero-Copy D3D11 GPU source for ULLC v12.2 cameras in OBS Studio (Windows x64).
// Opens the 3-slot BGRA8 KMT shared texture ring directly via gs_texture_open_shared() on OBS's
// discrete GPU (publishing obs_required_luid) and synchronizes OBS Program/Preview Tally to
// Local\LanVidTdmaTable and QoS2 CS6 C(t) feedback.

#include <obs-module.h>
#include <set>

namespace obs_lanvid::obs_integration {

void register_lanvid_ullc_source();

// Called by obs_tally_bridge whenever OBS Program / Preview scenes change.
void sync_ullc_sources_tally(const std::set<obs_source_t*>& pgm_sources,
                             const std::set<obs_source_t*>& pvw_sources);

}  // namespace obs_lanvid::obs_integration
