/*
 * OBS Studio Audio Filter: ChronoFX Studio Rack (.cfx)
 * Registers OBS_SOURCE_TYPE_FILTER | OBS_SOURCE_AUDIO ("chronofx_studio_rack_filter")
 * Supports 4 sequential .cfx slots, cross-source CfxCrossTrackBus (Automix64 + ChronoQ-24),
 * full obs_data_t JSON scene serialization, and native [ Open ChronoFX Visual Editor (120 FPS) ].
 * 100% Sovereign MIT C++20. Zero mutexes & zero allocations inside filter_audio!
 * Copyright (c) 2026 LanVid / ChronoOS Contributors. Licensed under the MIT License.
 */
#include "cfx_obs/obs_cfx_filter.hpp"
#include "cfx_obs/obs_cfx_host.hpp"

#include <obs-module.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace obs_lanvid::obs_integration {

namespace {

constexpr const char *kPropSlotPlugin[4] = { "cfx_slot_0", "cfx_slot_1", "cfx_slot_2", "cfx_slot_3" };
constexpr const char *kPropPreset        = "cfx_preset";
constexpr const char *kPropWetMix        = "cfx_wet_mix";
constexpr const char *kPropAutoGain      = "cfx_auto_gain";
constexpr const char *kPropTrackId       = "cfx_track_id";
constexpr const char *kPropPluginsDir    = "cfx_plugins_dir";
constexpr const char *kPropStateJson     = "cfx_state_json";
constexpr const char *kPropOpenEditor    = "cfx_open_editor";

std::atomic<uint32_t> g_next_track_id{0u};

struct ObsCfxFilterData {
    obs_source_t *source = nullptr;
    std::unique_ptr<obs_lanvid::cfx::ObsCfxFilterChain> chain;
    std::unique_ptr<obs_lanvid::cfx::ObsCfxEditorWindow> editor;
};

const char *cfx_filter_get_name(void * /*type_data*/) {
    return "ChronoFX Studio Rack (.cfx)";
}

void cfx_filter_get_defaults(obs_data_t *settings) {
    obs_data_set_default_string(settings, kPropSlotPlugin[0], "VoicePure-RXLive");
    obs_data_set_default_string(settings, kPropSlotPlugin[1], "SplitEsser-BreathControl");
    obs_data_set_default_string(settings, kPropSlotPlugin[2], "CompStress-VCAPro");
    obs_data_set_default_string(settings, kPropSlotPlugin[3], "TruePeak-MaximizerIRC5");
    obs_data_set_default_string(settings, kPropPreset, "Broadcast Vocal Chain");
    obs_data_set_default_double(settings, kPropWetMix, 100.0);
    obs_data_set_default_bool(settings, kPropAutoGain, false);
    obs_data_set_default_int(settings, kPropTrackId, 0);
    obs_data_set_default_string(settings, kPropPluginsDir, "");
    obs_data_set_default_string(settings, kPropStateJson, "");
}

void cfx_filter_update(void *data, obs_data_t *settings) {
    auto *d = static_cast<ObsCfxFilterData *>(data);
    if (!d || !d->chain || !settings) return;

    const char *state_json = obs_data_get_string(settings, kPropStateJson);
    if (state_json && state_json[0] != '\0') {
        d->chain->deserialize_state_json(state_json);
    }

    for (uint32_t i = 0u; i < 4u; ++i) {
        const char *pl = obs_data_get_string(settings, kPropSlotPlugin[i]);
        d->chain->set_slot_plugin(i, pl ? pl : "");
    }
    d->chain->set_wet_mix(static_cast<float>(obs_data_get_double(settings, kPropWetMix) * 0.01));
    d->chain->set_auto_gain(obs_data_get_bool(settings, kPropAutoGain));
    d->chain->set_track_index(static_cast<uint32_t>(obs_data_get_int(settings, kPropTrackId)));
    const char *pdir = obs_data_get_string(settings, kPropPluginsDir);
    if (pdir) d->chain->set_plugins_dir(pdir);
}

void cfx_filter_save(void *data, obs_data_t *settings) {
    auto *d = static_cast<ObsCfxFilterData *>(data);
    if (!d || !d->chain || !settings) return;
    const std::string json = d->chain->serialize_state_json();
    obs_data_set_string(settings, kPropStateJson, json.c_str());
}

void *cfx_filter_create(obs_data_t *settings, obs_source_t *source) {
    auto *d = new ObsCfxFilterData();
    d->source = source;
    const uint32_t tid = g_next_track_id.fetch_add(1u, std::memory_order_relaxed) % CFX_MAX_BUS_TRACKS;
    const uint32_t sr = audio_output_get_sample_rate(obs_get_audio());
    d->chain = std::make_unique<obs_lanvid::cfx::ObsCfxFilterChain>(tid, sr > 0u ? sr : 48000u);
    d->editor = std::make_unique<obs_lanvid::cfx::ObsCfxEditorWindow>(*d->chain);
    cfx_filter_update(d, settings);
    return d;
}

void cfx_filter_destroy(void *data) {
    auto *d = static_cast<ObsCfxFilterData *>(data);
    if (!d) return;
    if (d->editor) d->editor->close();
    delete d;
}

bool on_open_editor_clicked(obs_properties_t * /*props*/, obs_property_t * /*p*/, void *data) {
    auto *d = static_cast<ObsCfxFilterData *>(data);
    if (d && d->editor) {
        d->editor->open(true);
    }
    return false;
}

obs_properties_t *cfx_filter_get_properties(void *data) {
    (void)data;
    obs_properties_t *props = obs_properties_create();
    const auto &names = obs_lanvid::cfx::ObsCfxSharedContext::builtin_plugin_names();

    for (uint32_t i = 0u; i < 4u; ++i) {
        char label[48];
        std::snprintf(label, sizeof(label), "Slot %u (.cfx)", i + 1u);
        obs_property_t *lst = obs_properties_add_list(props, kPropSlotPlugin[i], label,
                                                      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
        obs_property_list_add_string(lst, "(None)", "");
        for (const auto &n : names) {
            obs_property_list_add_string(lst, n.c_str(), n.c_str());
        }
    }

    obs_property_t *pre = obs_properties_add_list(props, kPropPreset, "Preset",
                                                  OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(pre, "Broadcast Vocal Chain", "Broadcast Vocal Chain");
    obs_property_list_add_string(pre, "Podcast 4-Mic Dugan Automix", "Podcast 4-Mic Dugan Automix");
    obs_property_list_add_string(pre, "Master Stream Loudness", "Master Stream Loudness");

    obs_properties_add_float_slider(props, kPropWetMix, "Wet / Dry Mix (%)", 0.0, 100.0, 1.0);
    obs_properties_add_bool(props, kPropAutoGain, "LUFS Auto-Gain Match");
    obs_properties_add_int(props, kPropTrackId, "Cross-Track / Automix ID (0..63)", 0, 63, 1);
    obs_properties_add_path(props, kPropPluginsDir, "PlugIns_CFX Directory (Optional)",
                            OBS_PATH_DIRECTORY, nullptr, nullptr);
    obs_properties_add_button2(props, kPropOpenEditor, "Open ChronoFX Visual Editor (120 FPS)",
                               on_open_editor_clicked, data);
    return props;
}

/* Hard-RT audio callback: strictly rt_alloc == 0, 0 mutexes */
struct obs_audio_data *cfx_filter_audio(void *data, struct obs_audio_data *audio) {
    auto *d = static_cast<ObsCfxFilterData *>(data);
    if (!d || !d->chain || !audio || audio->frames == 0u) return audio;

    float *planes[2] = {
        reinterpret_cast<float *>(audio->data[0]),
        reinterpret_cast<float *>(audio->data[1])
    };
    const uint32_t ch = (planes[1] != nullptr) ? 2u : 1u;
    if (planes[0] != nullptr) {
        d->chain->process_obs_audio_rt(planes, ch, audio->frames);
    }
    return audio;
}

} /* namespace */

void register_obs_cfx_filter() {
    obs_source_info info{};
    info.id             = "chronofx_studio_rack_filter";
    info.type           = OBS_SOURCE_TYPE_FILTER;
    info.output_flags   = OBS_SOURCE_AUDIO;
    info.get_name       = cfx_filter_get_name;
    info.create         = cfx_filter_create;
    info.destroy        = cfx_filter_destroy;
    info.get_defaults   = cfx_filter_get_defaults;
    info.get_properties = cfx_filter_get_properties;
    info.update         = cfx_filter_update;
    info.save           = cfx_filter_save;
    info.filter_audio   = cfx_filter_audio;
    obs_register_source(&info);
}

} /* namespace obs_lanvid::obs_integration */
