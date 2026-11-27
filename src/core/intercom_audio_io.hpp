#pragma once
// Cross-platform 48 kHz mono float32 full-duplex audio I/O for LanVid Director Intercom.
// Feeds lv_intercom_push_mic_pcm() on capture and pulls lv_intercom_pull_rx_pcm() on playback.

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/lanvid_backend.hpp"

namespace obs_lanvid {

class IntercomAudioIo {
public:
    using MicCallback = std::function<void(const float* samples, int frames)>;
    using PhonesCallback = std::function<int(float* out_samples, int frames)>;

    IntercomAudioIo();
    ~IntercomAudioIo();

    IntercomAudioIo(const IntercomAudioIo&) = delete;
    IntercomAudioIo& operator=(const IntercomAudioIo&) = delete;

    static std::vector<AudioDeviceInfo> enumerate_devices();

    bool start(const std::string& input_device_id, const std::string& output_device_id,
               MicCallback on_mic, PhonesCallback on_phones);
    void stop();
    bool is_running() const { return running_.load(std::memory_order_acquire); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> running_{false};
};

}  // namespace obs_lanvid
