#pragma once
// Cross-platform LanVid LAN Auto-Discovery Responder (UDP :5023 ROLE=video + :5099 legacy)
// and mDNS (_lanvid._udp) studio advertiser so LanVid Camera iOS/Android discovers OBS automatically.

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace obs_lanvid {

class LanAdvertiser {
public:
    LanAdvertiser() = default;
    ~LanAdvertiser();

    LanAdvertiser(const LanAdvertiser&) = delete;
    LanAdvertiser& operator=(const LanAdvertiser&) = delete;

    bool start(uint16_t video_stream_port, const std::string& device_name,
               uint16_t video_discovery_port, uint16_t legacy_discovery_port,
               const std::string& bind_ip, bool enable_mdns, const std::string& simd_info,
               uint16_t tally_port = 5022, const std::string& advertise_ip = "");
    void stop();
    bool is_running() const { return running_.load(std::memory_order_acquire); }

private:
    void start_mdns(uint16_t video_stream_port, uint16_t tally_port, const std::string& device_name,
                    const std::string& advertise_ip);
    void stop_mdns();

    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::atomic<bool> mdns_stop_{false};
    std::thread mdns_thread_;
    void* mdns_handle_ = nullptr;
};

}  // namespace obs_lanvid
