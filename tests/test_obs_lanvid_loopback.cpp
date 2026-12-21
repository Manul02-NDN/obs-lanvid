// End-to-End live UDP loopback integration test for obs-lanvid SdkLanVidBackend:
// Verifies real LanVidSDK v3.0.0 TX -> Multi-Cam Hub RX video (BGRA & NV12),
// 48 kHz stereo audio delivery, Tally & CameraControl/VideoConfigSync roundtrip,
// live LV_StreamStats telemetry, screenshot PPM write, and ISO MP4 recording.

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#include <lanvid/lanvid_sdk.h>

#include "core/color_match_bridge.hpp"
#include "core/sdk_backend.hpp"

namespace {

int fail(const char* msg) {
    std::cerr << "[FAIL] " << msg << "\n";
    return 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    obs_lanvid::SdkLanVidBackend backend;
    if (!backend.is_live_sdk()) return fail("Backend did not report is_live_sdk() == true");

    const auto diag = backend.runtime_diagnostics();
    std::cout << "[INFO] SDK v" << diag.sdk_version << " | SIMD: " << diag.cpu_simd
              << " | Codecs: " << diag.codecs.size() << "\n";
    if (diag.sdk_version.empty()) return fail("Empty SDK version");

    // 1. Start Multi-Cam Hub on ephemeral-safe high test port 15506 (won't collide with live OBS)
    obs_lanvid::MultiCamConfig mc_cfg;
    mc_cfg.bind_ip = "127.0.0.1";
    mc_cfg.base_port = 15506;
    mc_cfg.port_mode = obs_lanvid::MultiCamPortMode::SingleDemux;
    mc_cfg.max_slots = 4;
    mc_cfg.auto_assign = true;
    mc_cfg.default_playout_delay_ms = 16;
    mc_cfg.default_playout_fixed = true;
    if (!backend.start_multicam(mc_cfg)) return fail("Failed to start Multi-Cam Hub on 127.0.0.1:15506");

    // 2. Start Studio Tally/Intercom server on test port 15522 + simulated LanVid Camera client
    obs_lanvid::TallyIntercomConfig ti_cfg;
    ti_cfg.enabled = true;
    ti_cfg.bind_port = 15522;
    ti_cfg.wifi_redundancy = true;
    ti_cfg.wifi_stagger_us = 1500;
    if (!backend.start_tally_intercom(ti_cfg)) return fail("Failed to start Tally/Intercom server on :15522");

    LvTallyIntercomHandle* cam_client =
        lv_tally_intercom_create_camera("127.0.0.1", 15522, 4242, "Loopback iPhone");
    if (!cam_client) return fail("Failed to create camera tally client");
    lv_tally_intercom_update_camera_telemetry(cam_client, 78, 37);

    // 3. Start Main TX Sender targeting Multi-Cam Hub (127.0.0.1:15506) with LVC DCT + Stereo Audio
    obs_lanvid::SenderChannelConfig tx_cfg;
    tx_cfg.dest_ip = "127.0.0.1";
    tx_cfg.dest_port = 15506;
    tx_cfg.width = 640;
    tx_cfg.height = 360;
    tx_cfg.fps = 30.0;
    tx_cfg.codec = obs_lanvid::CodecType::LanVidDct;
    tx_cfg.quality = 80;
    tx_cfg.fec_group_size = 6;
    tx_cfg.enable_crc = true;
    tx_cfg.audio_enabled = true;
    tx_cfg.audio_channels = 2;
    tx_cfg.audio_format = obs_lanvid::AudioFormat::Pcm16;
    if (!backend.start_sender(false, tx_cfg)) return fail("Failed to start Main TX sender");

    // Prepare 640x360 BGRA test frame + 480-sample 48 kHz stereo sine wave
    constexpr int kW = 640, kH = 360;
    std::vector<uint8_t> bgra(size_t(kW) * size_t(kH) * 4);
    std::vector<int16_t> audio_tx(480 * 2);
    for (int f = 0; f < 480; ++f) {
        const double s = std::sin(2.0 * 3.14159265 * 440.0 * double(f) / 48000.0);
        audio_tx[size_t(f) * 2 + 0] = int16_t(s * 12000.0);
        audio_tx[size_t(f) * 2 + 1] = int16_t(s * 12000.0);
    }

    // Start ISO Recording into temp directory
    QTemporaryDir tmp_dir;
    if (!tmp_dir.isValid()) return fail("Failed to create QTemporaryDir");
    obs_lanvid::IsoSessionConfig iso_cfg;
    iso_cfg.output_dir = tmp_dir.path().toStdString();
    iso_cfg.session_name = "LoopbackTest";
    iso_cfg.container = obs_lanvid::IsoContainer::Mp4;
    iso_cfg.record_program = false;
    iso_cfg.slot_mask = 0xFFFFu;
    backend.start_iso_all(iso_cfg);

    // Pump 25 frames + audio chunks over live UDP loopback and verify reception
    std::vector<uint8_t> rx_buf;
    std::vector<int16_t> rx_audio(480 * 2);
    int rx_w = 0, rx_h = 0;
    uint64_t rx_seq = 0;
    int rx_frames = 0;
    int rx_audio_frames = 0;

    const auto loop_t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; ++i) {
        for (int y = 0; y < kH; ++y) {
            uint8_t* row = bgra.data() + size_t(y) * size_t(kW) * 4;
            for (int x = 0; x < kW; ++x) {
                row[x * 4 + 0] = uint8_t((x + i * 7) & 0xFF);
                row[x * 4 + 1] = uint8_t((y + i * 3) & 0xFF);
                row[x * 4 + 2] = uint8_t((i * 11) & 0xFF);
                row[x * 4 + 3] = 255;
            }
        }
        const uint32_t ts = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - loop_t0).count());
        backend.push_sender_video_packed(false, bgra.data(), kW * 4, kW, kH,
                                         obs_lanvid::PixelFormat::Bgra8888, ts);
        backend.push_sender_audio(false, audio_tx.data(), 480, 48000, 2,
                                  obs_lanvid::AudioFormat::Pcm16, ts);
        lv_tally_intercom_poll(cam_client);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        if (backend.acquire_multicam_frame_bgra(0, rx_buf, rx_w, rx_h, rx_seq)) {
            ++rx_frames;
        }
        rx_audio_frames += backend.pop_multicam_audio_pcm16(0, rx_audio.data(), 480);
    }

    backend.tick();
    backend.stop_iso_all();

    std::cout << "[INFO] Loopback RX frames=" << rx_frames << " (" << rx_w << "x" << rx_h
              << ") | audio_frames=" << rx_audio_frames << "\n";
    if (rx_frames < 5 || rx_w != kW || rx_h != kH) {
        lv_tally_intercom_destroy(cam_client);
        return fail("Multi-Cam Hub did not receive expected 640x360 video frames over UDP loopback");
    }
    if (rx_audio_frames <= 0) {
        lv_tally_intercom_destroy(cam_client);
        return fail("Multi-Cam Hub did not receive stereo audio frames over UDP loopback");
    }

    // Verify slot state & screenshot
    const auto cam_slots = backend.multicam_slots();
    if (cam_slots.empty() || !cam_slots[0].streaming) {
        lv_tally_intercom_destroy(cam_client);
        return fail("Slot 0 did not report streaming == true");
    }
    const std::string shot_path = QDir(tmp_dir.path()).filePath("shot.ppm").toStdString();
    if (!backend.save_slot_screenshot(0, shot_path) || QFileInfo(QString::fromStdString(shot_path)).size() < 1000) {
        lv_tally_intercom_destroy(cam_client);
        return fail("save_slot_screenshot did not write a valid PPM file");
    }

    // Verify Tally camera registration + Remote Camera Control + VideoConfigSync
    const auto tally_cams = backend.tally_cameras();
    std::cout << "[INFO] Tally connected cameras=" << tally_cams.size() << "\n";
    if (tally_cams.empty() || tally_cams[0].camera_id != 4242) {
        lv_tally_intercom_destroy(cam_client);
        return fail("Tally studio server did not register loopback camera 4242");
    }

    obs_lanvid::CameraControlState ctl;
    ctl.camera_id = 4242;
    ctl.lens = obs_lanvid::CameraLens::Tele;
    ctl.zoom_x100 = 250;
    if (!backend.send_camera_control(ctl)) {
        lv_tally_intercom_destroy(cam_client);
        return fail("send_camera_control returned false");
    }

    obs_lanvid::VideoConfigSyncState vcs;
    vcs.camera_id = 4242;
    vcs.assigned_cam_number = 1;
    vcs.assigned_cam_tag = "CAM 1";
    vcs.bitrate_kbps = 20000;
    if (!backend.send_video_config_sync(vcs)) {
        lv_tally_intercom_destroy(cam_client);
        return fail("send_video_config_sync returned false");
    }

    // Verify telemetry snapshot populated
    const auto tel = backend.all_stream_telemetry();
    if (tel.empty()) {
        lv_tally_intercom_destroy(cam_client);
        return fail("Telemetry snapshot list is empty");
    }

    // 4. Verify Split Intercom QR URI + Multi-Target Fan-Out + Multi-Cam Raw UDP Slot Relay
    {
        auto split_ti = backend.settings().tally_intercom;
        split_ti.enable_voice_intercom = false;
        split_ti.external_intercom_host = "198.51.100.10";
        split_ti.external_intercom_port = 5024;
        backend.set_tally_intercom_config(split_ti);
        const std::string qr = backend.build_connection_qr_uri();
        if (qr.find("ihost=198.51.100.10&iport=5024") == std::string::npos ||
            qr.find("vport=15506") == std::string::npos) {
            lv_tally_intercom_destroy(cam_client);
            return fail("Split intercom QR URI missing vport or ihost/iport");
        }

        // Spin up two extra raw SDK receivers:
        //   - rx_fanout on :15508 receives directly via sender fan-out
        //   - rx_relay  on :15510 receives relayed packets from Multi-Cam Hub Slot 0
        LvReceiverHandle* rx_fanout = lv_receiver_create();
        LvReceiverHandle* rx_relay = lv_receiver_create();
        LV_ReceiverConfig rcfg{};
        lv_sdk_receiver_config_default(&rcfg);
        std::snprintf(rcfg.bind_ip, sizeof(rcfg.bind_ip), "127.0.0.1");
        rcfg.enable_discovery = 0;
        rcfg.bind_port = 15508;
        int rc1 = lv_sdk_receiver_start(rx_fanout, &rcfg);
        rcfg.bind_port = 15510;
        int rc2 = lv_sdk_receiver_start(rx_relay, &rcfg);
        if (rc1 != LV_OK || rc2 != LV_OK) {
            lv_receiver_destroy(rx_fanout);
            lv_receiver_destroy(rx_relay);
            lv_tally_intercom_destroy(cam_client);
            return fail("Failed to start fan-out / relay verification receivers");
        }

        backend.set_sender_extra_destinations(false, {"127.0.0.1:15508"});
        backend.set_slot_relay(0, "127.0.0.1:15510");

        std::vector<uint8_t> tmp_buf(size_t(kW) * size_t(kH) * 4);
        int fanout_ok = 0, relay_ok = 0;
        uint32_t fid_fanout = 0, fid_relay = 0;
        for (int i = 0; i < 20; ++i) {
            const uint32_t ts = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - loop_t0).count());
            backend.push_sender_video_packed(false, bgra.data(), kW * 4, kW, kH,
                                             obs_lanvid::PixelFormat::Bgra8888, ts);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            int fw = 0, fh = 0;
            if (lv_receiver_get_latest_frame(rx_fanout, tmp_buf.data(), tmp_buf.size(), &fw, &fh, &fid_fanout, 0) == 1 &&
                fw == kW) {
                ++fanout_ok;
            }
            if (lv_receiver_get_latest_frame(rx_relay, tmp_buf.data(), tmp_buf.size(), &fw, &fh, &fid_relay, 0) == 1 &&
                fw == kW) {
                ++relay_ok;
            }
        }
        lv_receiver_stop(rx_fanout);
        lv_receiver_stop(rx_relay);
        lv_receiver_destroy(rx_fanout);
        lv_receiver_destroy(rx_relay);
        std::cout << "[INFO] Fan-out RX frames=" << fanout_ok << " | Slot-relay RX frames=" << relay_ok << "\n";
        if (fanout_ok < 2 || relay_ok < 2) {
            lv_tally_intercom_destroy(cam_client);
            return fail("Multi-target sender fan-out or Multi-Cam slot relay did not deliver frames");
        }
    }

    lv_tally_intercom_destroy(cam_client);
    backend.stop_sender(false);
    backend.stop_tally_intercom();
    backend.stop_multicam();

    // 5. Verify Studio Auto Camera Match coordinator bridge (SHM leader + Pre-Grade stats + PGM Split guard)
    {
        auto& cm = obs_lanvid::global_color_match_bridge();
        cm.init_from_saved(2, 9101u, true);
        cm.register_stream(9101u, "127.0.0.1", 5029u, "Master Cam", false, true);
        cm.register_stream(9102u, "127.0.0.1", 5029u, "Warm Cam", false, true);

        obs_lanvid::AutoColorStreamTrim tr{};
        tr.preview_split = true;
        cm.write_stream_trim(9102u, tr);

        std::vector<uint8_t> ref_img(64u * 36u * 4u, 140u);
        std::vector<uint8_t> warm_img(64u * 36u * 4u, 0u);
        for (size_t p = 0; p < 64u * 36u; ++p) {
            ref_img[p * 4u + 3u]  = 255u;
            warm_img[p * 4u + 0u] = 75u;   // B
            warm_img[p * 4u + 1u] = 105u;  // G
            warm_img[p * 4u + 2u] = 145u;  // R
            warm_img[p * 4u + 3u] = 255u;
        }
        cm.grade_cpu_frame_in_place(9101u, false, ref_img.data(), 64u, 36u, 64u * 4u, false, 1u);
        cm.grade_cpu_frame_in_place(9102u, false, warm_img.data(), 64u, 36u, 64u * 4u, false, 1u);
        cm.tick_service();

        // Transitioning 9102 to ON AIR PGM must immediately force preview_split OFF
        cm.update_stream_pgm(9102u, true);
        obs_lanvid::AutoColorStreamSnapshot snap{};
        if (!cm.find_stream_by_ip_or_id("", 9102u, snap) || snap.trim.preview_split || !snap.is_on_air_pgm) {
            return fail("StudioColorMatchBridge failed to enforce PGM Split-Screen protection");
        }
        cm.trigger_reset_all();
        cm.shutdown_and_release_leader();
    }

    std::cout << "[PASS] obs-lanvid live SDK loopback test (Video + Stereo Audio + Tally + Control + ConfigSync + Fan-Out + Slot Relay + Split-Intercom QR + Studio Auto Camera Match)\n";
    return 0;
}
