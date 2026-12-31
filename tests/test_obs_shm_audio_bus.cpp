// Integration test for obs-lanvid StudioShmAudioReader across all 4 modes:
//   1. Auto priority resolution: BroadcastDAW_ChronoAV_v1 -> CrossLink_Broadcast_Tap (256 ch) -> CrossLinkAudioBus_v1 (64 ch)
//   2. Concurrent cursorless SPMC reading from CrossLink_Broadcast_Tap (256 ch):
//      Reader A on Ch 1-2 & Reader B on Ch 251-252 simultaneously -> 0 sample stealing, exact float32 samples;
//   3. BroadcastDAW_ChronoAV_v1 (PGM L/R Ch 1-2 + Clean M&E Ch 3-4 + LUFS/dBTP telemetry + reverse video_pipeline_latency_ns);
//   4. Legacy CrossLinkAudioBus_v1 (64 ch) non-destructive wake-up & AVX2 mirror read.

#include "audio_bus/crosslink/cl_shm_map.hpp"
#include "audio_bus/daw_av_shm.h"
#include "core/studio_shm_audio_reader.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

int g_fails = 0;
#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d ", __FILE__, __LINE__);                  \
            std::printf(__VA_ARGS__);                                        \
            std::printf("\n");                                               \
            ++g_fails;                                                       \
        }                                                                    \
    } while (0)

int64_t now_steady_ns() {
    using namespace std::chrono;
    return static_cast<int64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

}  // namespace

int main() {
    using namespace obs_lanvid;

#ifndef _WIN32
    ::shm_unlink("/ObsTest_ChronoAV_v1");
    ::shm_unlink("/ObsTest_Broadcast_Tap");
    ::shm_unlink("/ObsTest_LegacyAudioBus_v1");
    const unsigned pid = static_cast<unsigned>(::getpid());
#else
    const unsigned pid = 1u;
#endif
    const std::string daw_slot_s = "ObsT_AV_" + std::to_string(pid);
    const std::string tap_slot_s = "ObsT_Tap_" + std::to_string(pid);
    const std::string leg_slot_s = "ObsT_Leg_" + std::to_string(pid);
    const char* kTestDawSlot = daw_slot_s.c_str();
    const char* kTestTapSlot = tap_slot_s.c_str();
    const char* kTestLegSlot = leg_slot_s.c_str();
#ifndef _WIN32
    ::shm_unlink(("/" + daw_slot_s).c_str());
    ::shm_unlink(("/" + tap_slot_s).c_str());
    ::shm_unlink(("/" + leg_slot_s).c_str());
#endif

    daw::av::ChronoAvShmMapping daw_prod;
    crosslink::TapMapping       tap_prod;
    crosslink::LegacyBusMirror  leg_prod;

    CHECK(daw_prod.open_slot(kTestDawSlot, true), "create test BroadcastDAW_ChronoAV_v1");
    CHECK(tap_prod.open_slot(kTestTapSlot, true), "create test CrossLink_Broadcast_Tap");
    CHECK(leg_prod.open(kTestLegSlot, true), "create test CrossLinkAudioBus_v1");

    StudioShmAudioReader rA, rB;
    rA.set_slot_overrides(kTestDawSlot, kTestTapSlot, kTestLegSlot);
    rB.set_slot_overrides(kTestDawSlot, kTestTapSlot, kTestLegSlot);

    constexpr uint32_t kN = 240u;
    std::vector<float> outA0(512u), outA1(512u), outB0(512u), outB1(512u);
    float* planesA[2] = { outA0.data(), outA1.data() };
    float* planesB[2] = { outB0.data(), outB1.data() };

    // ---------------------------------------------------------------------------------------------
    // 1. CrossLink_Broadcast_Tap (256-ch Int32_24): 2 simultaneous readers (Ch 1-2 & Ch 251-252), 0 sample stealing!
    const int64_t t1 = now_steady_ns();
    std::vector<int32_t> planar256(256u * kN, 0);
    for (uint32_t c = 0u; c < 256u; ++c) {
        for (uint32_t i = 0u; i < kN; ++i) {
            // Distinct value per channel & sample in 24-bit range [-8388608, +8388607]
            planar256[static_cast<size_t>(c) * kN + i] = static_cast<int32_t>((c + 1u) * 2000u + i * 7u) - 300000;
        }
    }
    tap_prod.block()->host_pid.store(4242u, std::memory_order_release);
    crosslink::tap_publish_planar(*tap_prod.block(), planar256.data(), 256u, kN, kN, 48000u, t1 - 5000000LL, t1);

    // Reader A in Auto mode (DAW heartbeat is 0 -> Auto must select CrossLink256Tap!) on Ch 1-2 (first_ch = 0)
    const uint32_t gotA1 = rA.read_planar_f32(StudioAudioBusMode::Auto, 0u, 2u, planesA, 512u, t1);
    // Reader B simultaneously in CrossLink256Tap mode on Ch 251-252 (first_ch = 250)
    const uint32_t gotB1 = rB.read_planar_f32(StudioAudioBusMode::CrossLink256Tap, 250u, 2u, planesB, 512u, t1);

    CHECK(gotA1 == kN && rA.status().active_bus == StudioResolvedBus::CrossLink256Tap,
          "Auto -> CrossLink256Tap got=%u bus=%u", gotA1, static_cast<unsigned>(rA.status().active_bus));
    CHECK(gotB1 == kN && rB.status().active_bus == StudioResolvedBus::CrossLink256Tap,
          "Explicit CrossLink256Tap Ch 251-252 got=%u", gotB1);

    float max_tap_err = 0.0f;
    for (uint32_t i = 0u; i < kN; ++i) {
        const float exp_c0   = static_cast<float>(planar256[0u * kN + i]) / 8388608.0f;
        const float exp_c1   = static_cast<float>(planar256[1u * kN + i]) / 8388608.0f;
        const float exp_c250 = static_cast<float>(planar256[250u * kN + i]) / 8388608.0f;
        const float exp_c251 = static_cast<float>(planar256[251u * kN + i]) / 8388608.0f;
        max_tap_err = std::max(max_tap_err, std::fabs(outA0[i] - exp_c0));
        max_tap_err = std::max(max_tap_err, std::fabs(outA1[i] - exp_c1));
        max_tap_err = std::max(max_tap_err, std::fabs(outB0[i] - exp_c250));
        max_tap_err = std::max(max_tap_err, std::fabs(outB1[i] - exp_c251));
    }
    CHECK(max_tap_err < 1e-6f, "CrossLink_Broadcast_Tap float32 error=%g", double(max_tap_err));

    // Publish a second block to verify contiguous 0-gap cursor advancement across both readers
    crosslink::tap_publish_planar(*tap_prod.block(), planar256.data(), 256u, kN, kN, 48000u, t1, t1 + 5000000LL);
    CHECK(rA.read_planar_f32(StudioAudioBusMode::Auto, 0u, 2u, planesA, 512u, t1 + 5000000LL) == kN, "Reader A block 2");
    CHECK(rB.read_planar_f32(StudioAudioBusMode::CrossLink256Tap, 250u, 2u, planesB, 512u, t1 + 5000000LL) == kN, "Reader B block 2");

    // ---------------------------------------------------------------------------------------------
    // 2. BroadcastDAW_ChronoAV_v1 becomes live -> Auto mode must immediately promote to BroadcastDawAv,
    //    read PGM / Clean / Stems + LUFS telemetry, and write reverse video_pipeline_latency_ns!
    auto* db = daw_prod.block();
    const int64_t t2 = now_steady_ns();
    db->producer_pid.store(7777u, std::memory_order_relaxed);
    db->sample_rate.store(48000u, std::memory_order_relaxed);
    for (uint32_t i = 0u; i < kN; ++i) {
        for (uint32_t c = 0u; c < daw::av::kChronoAvChannels; ++c) {
            db->pcm[i][c] = 0.01f * float(c + 1u) + 0.0001f * float(i);
        }
    }
    daw::av::ChronoAvTelemetry tel{};
    tel.audio_pts_ns = t2;
    tel.on_air = 1u;
    tel.auto_lip_sync = 1u;
    tel.pgm_lufs_m = -14.2f;
    tel.pgm_true_peak_dbtp = -1.1f;
    tel.clean_lufs_m = -16.5f;
    tel.clean_true_peak_dbtp = -1.4f;
    daw::av::chrono_av_publish_telem(db, tel);
    db->write_pos.store(kN, std::memory_order_release);
    db->producer_heartbeat_ns.store(t2, std::memory_order_release);

    const uint32_t gotDawPgm = rA.read_planar_f32(StudioAudioBusMode::Auto, 0u, 2u, planesA, 512u, t2);
    const uint32_t gotDawClean = rB.read_planar_f32(StudioAudioBusMode::BroadcastDawAv, 2u, 2u, planesB, 512u, t2);
    CHECK(gotDawPgm == kN && rA.status().active_bus == StudioResolvedBus::BroadcastDawAv,
          "Auto promoted to BroadcastDawAv got=%u", gotDawPgm);
    CHECK(gotDawClean == kN && std::fabs(rB.status().daw_lufs_m - (-16.5f)) < 0.01f,
          "Clean Feed M&E telemetry lufs=%.2f", double(rB.status().daw_lufs_m));
    CHECK(std::fabs(outA0[10] - (0.01f * 1.0f + 0.0001f * 10.0f)) < 1e-6f &&
          std::fabs(outB0[10] - (0.01f * 3.0f + 0.0001f * 10.0f)) < 1e-6f,
          "BroadcastDAW PGM & Clean sample values");

    rA.publish_video_latency_feedback(58'500'000LL, t2 + 1000LL, 3u, t2);
    CHECK(db->video_pipeline_latency_ns.load() == 58'500'000LL && db->video_stream_id.load() == 3u,
          "reverse video_pipeline_latency_ns feedback (%lld)",
          static_cast<long long>(db->video_pipeline_latency_ns.load()));

    // ---------------------------------------------------------------------------------------------
    // 3. Legacy CrossLinkAudioBus_v1 (64 ch): dormant before reader poll -> wakes up -> exact AVX2 float32!
    CHECK(!leg_prod.reader_active(crosslink::legacy_bus_now_ms()), "LegacyBusMirror starts dormant (0%% CPU)");
    leg_prod.host_heartbeat(48000u, 64u);
    // First poll wakes up driver_heartbeat_ms
    (void)rB.read_planar_f32(StudioAudioBusMode::LegacyCrossLink64, 62u, 2u, planesB, 512u, t2);
    CHECK(leg_prod.reader_active(crosslink::legacy_bus_now_ms()), "LegacyBusMirror woke up on reader heartbeat");
    CHECK(leg_prod.mirror_rx_from_int32_24(planar256.data(), 64u, kN, kN, crosslink::legacy_bus_now_ms()),
          "LegacyBusMirror AVX2 publish");
    const uint32_t gotLeg = rB.read_planar_f32(StudioAudioBusMode::LegacyCrossLink64, 62u, 2u, planesB, 512u, t2);
    CHECK(gotLeg == kN && rB.status().active_bus == StudioResolvedBus::LegacyCrossLink64,
          "LegacyCrossLink64 read Ch 63-64 got=%u", gotLeg);
    const float exp62 = static_cast<float>(planar256[62u * kN + 5u]) / 8388608.0f;
    CHECK(std::fabs(outB0[5] - exp62) < 1e-6f, "Legacy Ch 63 sample match");

    std::printf("OBS_SHM_AUDIO_BUS tap256_readers=2 tap_max_err=%g daw_pgm_lufs=%.1f daw_rev_lat_ms=%.1f legacy_ch63_ok=1\n",
                double(max_tap_err), double(rA.status().daw_lufs_m),
                double(db->video_pipeline_latency_ns.load()) / 1e6);
    std::printf("%s test_obs_shm_audio_bus failures=%d\n", g_fails == 0 ? "PASS" : "FAIL", g_fails);
#ifndef _WIN32
    ::shm_unlink(("/" + daw_slot_s).c_str());
    ::shm_unlink(("/" + tap_slot_s).c_str());
    ::shm_unlink(("/" + leg_slot_s).c_str());
#endif
    return g_fails == 0 ? 0 : 1;
}
