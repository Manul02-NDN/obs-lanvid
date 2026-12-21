#include "core/lanvid_config.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>

namespace obs_lanvid {

namespace {

QJsonObject serialize_sender(const SenderChannelConfig& c) {
    QJsonObject o;
    o["enabled"] = c.enabled;
    o["dest_ip"] = QString::fromStdString(c.dest_ip);
    o["dest_port"] = int(c.dest_port);
    QJsonArray extra_arr;
    for (const auto& ep : c.extra_destinations) {
        if (!ep.empty()) extra_arr.append(QString::fromStdString(ep));
    }
    o["extra_destinations"] = extra_arr;
    o["primary_nic_ip"] = QString::fromStdString(c.primary_nic_ip);
    o["secondary_nic_ip"] = QString::fromStdString(c.secondary_nic_ip);
    o["match_obs_video"] = c.match_obs_video;
    o["width"] = c.width;
    o["height"] = c.height;
    o["fps"] = c.fps;
    o["input_format"] = int(c.input_format);
    o["codec"] = int(c.codec);
    o["quality"] = c.quality;
    o["chroma"] = int(c.chroma);
    o["slice_height"] = c.slice_height;
    o["bitrate_kbps"] = int(c.bitrate_kbps);
    o["keyframe_interval"] = int(c.keyframe_interval);
    o["adaptive_quality"] = c.adaptive_quality;
    o["q_min"] = c.q_min;
    o["q_max"] = c.q_max;
    o["mtu"] = c.mtu;
    o["enable_crc"] = c.enable_crc;
    o["fec_group_size"] = c.fec_group_size;
    o["pace_mbps"] = c.pace_mbps;
    o["threads"] = c.threads;
    o["audio_enabled"] = c.audio_enabled;
    o["audio_track"] = c.audio_track;
    o["audio_channels"] = c.audio_channels;
    o["audio_sample_rate"] = c.audio_sample_rate;
    o["audio_format"] = int(c.audio_format);
    return o;
}

void deserialize_sender(const QJsonObject& o, SenderChannelConfig& c) {
    if (o.isEmpty()) return;
    c.enabled = o.value("enabled").toBool(c.enabled);
    c.dest_ip = o.value("dest_ip").toString(QString::fromStdString(c.dest_ip)).toStdString();
    c.dest_port = uint16_t(std::clamp(o.value("dest_port").toInt(c.dest_port), 1, 65535));
    c.extra_destinations.clear();
    if (o.value("extra_destinations").isArray()) {
        for (const auto& v : o.value("extra_destinations").toArray()) {
            const std::string ep = v.toString().trimmed().toStdString();
            if (!ep.empty()) c.extra_destinations.push_back(ep);
        }
    }
    c.primary_nic_ip = o.value("primary_nic_ip").toString(QString::fromStdString(c.primary_nic_ip)).toStdString();
    c.secondary_nic_ip = o.value("secondary_nic_ip").toString(QString::fromStdString(c.secondary_nic_ip)).toStdString();
    c.match_obs_video = o.value("match_obs_video").toBool(c.match_obs_video);
    c.width = std::clamp(o.value("width").toInt(c.width), 320, 7680);
    c.height = std::clamp(o.value("height").toInt(c.height), 240, 4320);
    c.fps = std::clamp(o.value("fps").toDouble(c.fps), 1.0, 240.0);
    c.input_format = PixelFormat(std::clamp(o.value("input_format").toInt(int(c.input_format)), 0, 4));
    c.codec = CodecType(std::clamp(o.value("codec").toInt(int(c.codec)), 0, 2));
    c.quality = std::clamp(o.value("quality").toInt(c.quality), 1, 100);
    c.chroma = ChromaFormat(std::clamp(o.value("chroma").toInt(int(c.chroma)), 0, 2));
    c.slice_height = std::clamp(o.value("slice_height").toInt(c.slice_height), 8, 64);
    c.bitrate_kbps = uint32_t(std::clamp(o.value("bitrate_kbps").toInt(int(c.bitrate_kbps)), 250, 150000));
    c.keyframe_interval = uint32_t(std::clamp(o.value("keyframe_interval").toInt(int(c.keyframe_interval)), 1, 600));
    c.adaptive_quality = o.value("adaptive_quality").toBool(c.adaptive_quality);
    c.q_min = std::clamp(o.value("q_min").toInt(c.q_min), 1, 100);
    c.q_max = std::clamp(o.value("q_max").toInt(c.q_max), c.q_min, 100);
    c.mtu = std::clamp(o.value("mtu").toInt(c.mtu), 256, 9000);
    c.enable_crc = o.value("enable_crc").toBool(c.enable_crc);
    c.fec_group_size = std::clamp(o.value("fec_group_size").toInt(c.fec_group_size), 0, 16);
    c.pace_mbps = std::clamp(o.value("pace_mbps").toDouble(c.pace_mbps), 0.0, 2000.0);
    c.threads = std::clamp(o.value("threads").toInt(c.threads), 0, 64);
    c.audio_enabled = o.value("audio_enabled").toBool(c.audio_enabled);
    c.audio_track = std::clamp(o.value("audio_track").toInt(c.audio_track), 0, 6);
    c.audio_channels = std::clamp(o.value("audio_channels").toInt(c.audio_channels), 1, 2);
    c.audio_sample_rate = o.value("audio_sample_rate").toInt(c.audio_sample_rate);
    c.audio_format = AudioFormat(std::clamp(o.value("audio_format").toInt(int(c.audio_format)), 0, 1));
}

}  // namespace

std::string default_iso_output_dir() {
    QString movies = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (movies.isEmpty()) movies = QDir::homePath();
    return QDir(movies).filePath("LanVid_ISO").toStdString();
}

std::string default_config_file_path() {
    QString cfg_dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (cfg_dir.isEmpty()) cfg_dir = QDir::homePath() + "/.config";
    return QDir(cfg_dir).filePath("obs-lanvid/settings.json").toStdString();
}

PluginSettings default_plugin_settings() {
    PluginSettings s;
    s.network.primary_nic_ip = "0.0.0.0";
    s.network.device_name = "OBS Studio - LanVid";
    s.network.enable_udp_discovery = true;
    s.network.discovery_port_video = 5023;
    s.network.discovery_port_legacy = 5099;
    s.network.enable_mdns = true;
    s.network.enable_qos_dscp = true;
    s.network.enable_simd = true;
    s.network.ui_language = "auto";

    s.multicam.bind_ip = "0.0.0.0";
    s.multicam.base_port = 5006;
    s.multicam.port_mode = MultiCamPortMode::SingleDemux;
    s.multicam.max_slots = 8;
    s.multicam.auto_assign = true;
    s.multicam.default_playout_delay_ms = 33;
    s.multicam.default_playout_fixed = true;
    s.multicam.default_audio_target_ms = 12.0;
    s.multicam.default_conceal_mode = ConcealmentMode::PrevFrame;
    s.multicam.default_frame_timeout_ms = 25.0;
    s.multicam.default_decode_threads = 0;
#if defined(__linux__)
    s.multicam.output_format = PixelFormat::Rgba8888;
#else
    s.multicam.output_format = PixelFormat::Bgra8888;
#endif

    s.main_output.dest_ip = "127.0.0.1";
    s.main_output.dest_port = 5000;
    s.main_output.codec = CodecType::LanVidDct;
    s.main_output.quality = 80;
    s.main_output.bitrate_kbps = 15000;
    s.main_output.fec_group_size = 6;

    s.preview_output = s.main_output;
    s.preview_output.dest_port = 5002;
    s.preview_output.codec = CodecType::H264;
    s.preview_output.bitrate_kbps = 8000;

    s.tally_intercom.enabled = true;
    s.tally_intercom.bind_port = 5022;
    s.tally_intercom.auto_sync_obs_tally = true;
    s.tally_intercom.rx_gain = 1.0f;
    s.tally_intercom.sidetone_gain = 0.0f;
    s.tally_intercom.duck_program_enabled = true;
    s.tally_intercom.intercom_use_opus = true;

    s.iso.output_dir = default_iso_output_dir();
    s.iso.session_name = "LanVid_OBS";
    s.iso.container = IsoContainer::Mp4;
    s.iso.record_program = true;
    s.iso.slot_mask = 0xFFFFu;

    s.videobus.publish_video_bus = false;
    s.videobus.vcam_count = 4;
    s.videobus.vcam_placeholder = true;
    s.videobus.video_bus_name = "LanVidVideoBus_v1";

    return s;
}

void apply_preset_to_settings(PluginSettings& s, WorkflowPreset preset) {
    switch (preset) {
        case WorkflowPreset::UltraLowLatencyLanDct:
            s.multicam.default_playout_fixed = true;
            s.multicam.default_playout_delay_ms = 16;
            s.multicam.default_audio_target_ms = 8.0;
            s.main_output.codec = CodecType::LanVidDct;
            s.main_output.quality = 82;
            s.main_output.chroma = ChromaFormat::Yuv420;
            s.main_output.slice_height = 16;
            s.main_output.fec_group_size = 0;
            s.main_output.adaptive_quality = false;
            s.main_output.enable_crc = true;
            s.tally_intercom.wifi_redundancy = false;
            break;

        case WorkflowPreset::WifiBroadcastH264:
            s.multicam.default_playout_fixed = false;
            s.multicam.default_playout_delay_ms = 50;
            s.multicam.default_audio_target_ms = 20.0;
            s.main_output.codec = CodecType::H264;
            s.main_output.bitrate_kbps = 15000;
            s.main_output.keyframe_interval = 60;
            s.main_output.fec_group_size = 6;
            s.main_output.adaptive_quality = true;
            s.main_output.q_min = 40;
            s.main_output.q_max = 85;
            s.main_output.enable_crc = true;
            s.tally_intercom.wifi_redundancy = true;
            s.tally_intercom.wifi_stagger_us = 1500;
            break;

        case WorkflowPreset::Studio4kEthernetHevc:
            s.multicam.default_playout_fixed = true;
            s.multicam.default_playout_delay_ms = 33;
            s.multicam.default_audio_target_ms = 12.0;
            s.main_output.codec = CodecType::H265;
            s.main_output.bitrate_kbps = 45000;
            s.main_output.keyframe_interval = 120;
            s.main_output.fec_group_size = 4;
            s.main_output.adaptive_quality = false;
            s.main_output.enable_crc = true;
            s.tally_intercom.wifi_redundancy = false;
            break;
    }
}

bool save_settings_to_file(const std::string& path, const PluginSettings& s) {
    QFileInfo fi(QString::fromStdString(path));
    QDir().mkpath(fi.absolutePath());

    QJsonObject root;
    root["schema_version"] = 1;

    QJsonObject net;
    net["primary_nic_ip"] = QString::fromStdString(s.network.primary_nic_ip);
    net["secondary_nic_ip"] = QString::fromStdString(s.network.secondary_nic_ip);
    net["device_name"] = QString::fromStdString(s.network.device_name);
    net["enable_udp_discovery"] = s.network.enable_udp_discovery;
    net["discovery_port_video"] = int(s.network.discovery_port_video);
    net["discovery_port_legacy"] = int(s.network.discovery_port_legacy);
    net["enable_mdns"] = s.network.enable_mdns;
    net["enable_qos_dscp"] = s.network.enable_qos_dscp;
    net["enable_simd"] = s.network.enable_simd;
    net["show_disconnected_nics"] = s.network.show_disconnected_nics;
    net["ui_language"] = QString::fromStdString(s.network.ui_language);
    root["network"] = net;

    QJsonObject mc;
    mc["bind_ip"] = QString::fromStdString(s.multicam.bind_ip);
    mc["base_port"] = int(s.multicam.base_port);
    mc["port_mode"] = int(s.multicam.port_mode);
    mc["max_slots"] = int(s.multicam.max_slots);
    mc["auto_assign"] = s.multicam.auto_assign;
    mc["default_playout_delay_ms"] = int(s.multicam.default_playout_delay_ms);
    mc["default_playout_fixed"] = s.multicam.default_playout_fixed;
    mc["default_audio_target_ms"] = s.multicam.default_audio_target_ms;
    mc["default_conceal_mode"] = int(s.multicam.default_conceal_mode);
    mc["default_frame_timeout_ms"] = s.multicam.default_frame_timeout_ms;
    mc["default_decode_threads"] = s.multicam.default_decode_threads;
    mc["output_format"] = int(s.multicam.output_format);
    root["multicam"] = mc;

    root["main_output"] = serialize_sender(s.main_output);
    root["preview_output"] = serialize_sender(s.preview_output);

    QJsonObject ti;
    ti["enabled"] = s.tally_intercom.enabled;
    ti["bind_port"] = int(s.tally_intercom.bind_port);
    ti["auto_sync_obs_tally"] = s.tally_intercom.auto_sync_obs_tally;
    ti["high_bright_default"] = s.tally_intercom.high_bright_default;
    ti["wifi_redundancy"] = s.tally_intercom.wifi_redundancy;
    ti["wifi_stagger_us"] = int(s.tally_intercom.wifi_stagger_us);
    ti["mic_device_id"] = QString::fromStdString(s.tally_intercom.mic_device_id);
    ti["headphones_device_id"] = QString::fromStdString(s.tally_intercom.headphones_device_id);
    ti["latch_mode"] = s.tally_intercom.latch_mode;
    ti["rx_gain"] = double(s.tally_intercom.rx_gain);
    ti["sidetone_gain"] = double(s.tally_intercom.sidetone_gain);
    ti["duck_program_enabled"] = s.tally_intercom.duck_program_enabled;
    ti["intercom_use_opus"] = s.tally_intercom.intercom_use_opus;
    ti["enable_voice_intercom"] = s.tally_intercom.enable_voice_intercom;
    ti["external_intercom_host"] = QString::fromStdString(s.tally_intercom.external_intercom_host);
    ti["external_intercom_port"] = int(s.tally_intercom.external_intercom_port);
    root["tally_intercom"] = ti;

    QJsonObject iso;
    iso["output_dir"] = QString::fromStdString(s.iso.output_dir);
    iso["session_name"] = QString::fromStdString(s.iso.session_name);
    iso["container"] = int(s.iso.container);
    iso["record_program"] = s.iso.record_program;
    iso["sync_with_obs_recording"] = s.iso.sync_with_obs_recording;
    iso["slot_mask"] = int(s.iso.slot_mask);
    root["iso"] = iso;

    QJsonObject vb;
    vb["publish_video_bus"] = s.videobus.publish_video_bus;
    vb["vcam_count"] = int(s.videobus.vcam_count);
    vb["vcam_placeholder"] = s.videobus.vcam_placeholder;
    vb["video_bus_name"] = QString::fromStdString(s.videobus.video_bus_name);
    root["videobus"] = vb;

    QJsonObject acm;
    acm["mode"] = s.auto_color_match.mode;
    acm["master_stream_id"] = int(s.auto_color_match.master_stream_id);
    acm["allow_physical_ctrl"] = s.auto_color_match.allow_physical_ctrl;
    root["auto_color_match"] = acm;

    QSaveFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return f.commit();
}

bool load_settings_from_file(const std::string& path, PluginSettings& out) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    const QJsonObject root = doc.object();

    out = default_plugin_settings();

    const QJsonObject net = root.value("network").toObject();
    if (!net.isEmpty()) {
        out.network.primary_nic_ip = net.value("primary_nic_ip").toString("0.0.0.0").toStdString();
        out.network.secondary_nic_ip = net.value("secondary_nic_ip").toString("").toStdString();
        out.network.device_name = net.value("device_name").toString("OBS Studio — LanVid").toStdString();
        out.network.enable_udp_discovery = net.value("enable_udp_discovery").toBool(true);
        out.network.discovery_port_video = uint16_t(net.value("discovery_port_video").toInt(5023));
        out.network.discovery_port_legacy = uint16_t(net.value("discovery_port_legacy").toInt(5099));
        out.network.enable_mdns = net.value("enable_mdns").toBool(true);
        out.network.enable_qos_dscp = net.value("enable_qos_dscp").toBool(true);
        out.network.enable_simd = net.value("enable_simd").toBool(true);
        out.network.show_disconnected_nics = net.value("show_disconnected_nics").toBool(false);
        out.network.ui_language = net.value("ui_language").toString("auto").toStdString();
    }

    const QJsonObject mc = root.value("multicam").toObject();
    if (!mc.isEmpty()) {
        out.multicam.bind_ip = mc.value("bind_ip").toString("0.0.0.0").toStdString();
        out.multicam.base_port = uint16_t(mc.value("base_port").toInt(5006));
        out.multicam.port_mode = MultiCamPortMode(std::clamp(mc.value("port_mode").toInt(0), 0, 1));
        out.multicam.max_slots = uint32_t(std::clamp(mc.value("max_slots").toInt(8), 1, 16));
        out.multicam.auto_assign = mc.value("auto_assign").toBool(true);
        out.multicam.default_playout_delay_ms = uint32_t(std::clamp(mc.value("default_playout_delay_ms").toInt(33), 5, 500));
        out.multicam.default_playout_fixed = mc.value("default_playout_fixed").toBool(true);
        out.multicam.default_audio_target_ms = std::clamp(mc.value("default_audio_target_ms").toDouble(12.0), 5.0, 60.0);
        out.multicam.default_conceal_mode = ConcealmentMode(std::clamp(mc.value("default_conceal_mode").toInt(1), 0, 1));
        out.multicam.default_frame_timeout_ms = std::clamp(mc.value("default_frame_timeout_ms").toDouble(25.0), 5.0, 200.0);
        out.multicam.default_decode_threads = std::clamp(mc.value("default_decode_threads").toInt(0), 0, 64);
        out.multicam.output_format = PixelFormat(std::clamp(mc.value("output_format").toInt(int(out.multicam.output_format)), 0, 1));
    }

    deserialize_sender(root.value("main_output").toObject(), out.main_output);
    deserialize_sender(root.value("preview_output").toObject(), out.preview_output);

    const QJsonObject ti = root.value("tally_intercom").toObject();
    if (!ti.isEmpty()) {
        out.tally_intercom.enabled = ti.value("enabled").toBool(true);
        out.tally_intercom.bind_port = uint16_t(ti.value("bind_port").toInt(5022));
        out.tally_intercom.auto_sync_obs_tally = ti.value("auto_sync_obs_tally").toBool(true);
        out.tally_intercom.high_bright_default = ti.value("high_bright_default").toBool(false);
        out.tally_intercom.wifi_redundancy = ti.value("wifi_redundancy").toBool(false);
        out.tally_intercom.wifi_stagger_us = uint32_t(std::clamp(ti.value("wifi_stagger_us").toInt(1500), 250, 10000));
        out.tally_intercom.mic_device_id = ti.value("mic_device_id").toString("").toStdString();
        out.tally_intercom.headphones_device_id = ti.value("headphones_device_id").toString("").toStdString();
        out.tally_intercom.latch_mode = ti.value("latch_mode").toBool(false);
        out.tally_intercom.rx_gain = float(std::clamp(ti.value("rx_gain").toDouble(1.0), 0.0, 2.0));
        out.tally_intercom.sidetone_gain = float(std::clamp(ti.value("sidetone_gain").toDouble(0.15), 0.0, 1.0));
        out.tally_intercom.duck_program_enabled = ti.value("duck_program_enabled").toBool(true);
        out.tally_intercom.intercom_use_opus = ti.value("intercom_use_opus").toBool(true);
        out.tally_intercom.enable_voice_intercom = ti.value("enable_voice_intercom").toBool(true);
        out.tally_intercom.external_intercom_host = ti.value("external_intercom_host").toString("").toStdString();
        out.tally_intercom.external_intercom_port =
            uint16_t(std::clamp(ti.value("external_intercom_port").toInt(5024), 1, 65535));
    }

    const QJsonObject iso = root.value("iso").toObject();
    if (!iso.isEmpty()) {
        out.iso.output_dir = iso.value("output_dir").toString(QString::fromStdString(out.iso.output_dir)).toStdString();
        out.iso.session_name = iso.value("session_name").toString("LanVid_OBS").toStdString();
        out.iso.container = IsoContainer(std::clamp(iso.value("container").toInt(0), 0, 2));
        out.iso.record_program = iso.value("record_program").toBool(true);
        out.iso.sync_with_obs_recording = iso.value("sync_with_obs_recording").toBool(false);
        out.iso.slot_mask = uint32_t(iso.value("slot_mask").toInt(0xFFFF));
    }

    const QJsonObject vb = root.value("videobus").toObject();
    if (!vb.isEmpty()) {
        out.videobus.publish_video_bus = vb.value("publish_video_bus").toBool(false);
        out.videobus.vcam_count = uint32_t(std::clamp(vb.value("vcam_count").toInt(4), 0, 8));
        out.videobus.vcam_placeholder = vb.value("vcam_placeholder").toBool(true);
        out.videobus.video_bus_name = vb.value("video_bus_name").toString("LanVidVideoBus_v1").toStdString();
    }

    const QJsonObject acm = root.value("auto_color_match").toObject();
    if (!acm.isEmpty()) {
        out.auto_color_match.mode = std::clamp(acm.value("mode").toInt(0), 0, 3);
        out.auto_color_match.master_stream_id =
            uint16_t(std::clamp(acm.value("master_stream_id").toInt(0), 0, 65535));
        out.auto_color_match.allow_physical_ctrl = acm.value("allow_physical_ctrl").toBool(true);
    }

    return true;
}

}  // namespace obs_lanvid
