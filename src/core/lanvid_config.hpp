#pragma once
// Cross-platform JSON persistence and workflow presets for obs-lanvid PluginSettings.

#include <string>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid {

PluginSettings default_plugin_settings();
void apply_preset_to_settings(PluginSettings& s, WorkflowPreset preset);

std::string default_config_file_path();
std::string default_iso_output_dir();

bool load_settings_from_file(const std::string& path, PluginSettings& out);
bool save_settings_to_file(const std::string& path, const PluginSettings& s);

}  // namespace obs_lanvid
