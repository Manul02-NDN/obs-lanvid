#include "core/intercom_audio_io.hpp"

#include <cstring>

#if defined(__APPLE__)
#include <AudioToolbox/AudioQueue.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace obs_lanvid {

namespace {
constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 480;  // 10 ms @ 48 kHz mono (exact Opus VOIP frame)
}

#if defined(__APPLE__)

namespace {

std::string cf_to_std(CFStringRef s) {
    if (!s) return {};
    char buf[256]{};
    if (CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8)) {
        return std::string(buf);
    }
    return {};
}

uint32_t device_channels(AudioDeviceID id, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyStreamConfiguration, scope,
                                    kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(id, &addr, 0, nullptr, &sz) != noErr || sz == 0) return 0;
    std::vector<uint8_t> raw(sz);
    auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &sz, abl) != noErr) return 0;
    uint32_t ch = 0;
    for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) ch += abl->mBuffers[i].mNumberChannels;
    return ch;
}

std::string device_string_prop(AudioDeviceID id, AudioObjectPropertySelector sel) {
    AudioObjectPropertyAddress addr{sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    CFStringRef str = nullptr;
    UInt32 sz = sizeof(str);
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &sz, &str) != noErr || !str) return {};
    std::string out = cf_to_std(str);
    CFRelease(str);
    return out;
}

AudioDeviceID default_device_id(bool is_input) {
    AudioObjectPropertyAddress addr{
        is_input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioDeviceID id = kAudioObjectUnknown;
    UInt32 sz = sizeof(id);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &sz, &id);
    return id;
}

}  // namespace

struct IntercomAudioIo::Impl {
    AudioQueueRef in_q = nullptr;
    AudioQueueRef out_q = nullptr;
    AudioQueueBufferRef in_bufs[3]{};
    AudioQueueBufferRef out_bufs[3]{};
    MicCallback on_mic;
    PhonesCallback on_phones;
    std::atomic<bool> active{false};

    static void input_cb(void* ud, AudioQueueRef aq, AudioQueueBufferRef buf,
                         const AudioTimeStamp*, UInt32, const AudioStreamPacketDescription*) {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->active.load(std::memory_order_acquire)) return;
        const int frames = int(buf->mAudioDataByteSize / sizeof(float));
        if (frames > 0 && self->on_mic) {
            self->on_mic(static_cast<const float*>(buf->mAudioData), frames);
        }
        AudioQueueEnqueueBuffer(aq, buf, 0, nullptr);
    }

    static void output_cb(void* ud, AudioQueueRef aq, AudioQueueBufferRef buf) {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->active.load(std::memory_order_acquire)) return;
        auto* dst = static_cast<float*>(buf->mAudioData);
        std::memset(dst, 0, kFrameSamples * sizeof(float));
        if (self->on_phones) {
            self->on_phones(dst, kFrameSamples);
        }
        buf->mAudioDataByteSize = kFrameSamples * sizeof(float);
        AudioQueueEnqueueBuffer(aq, buf, 0, nullptr);
    }
};

std::vector<AudioDeviceInfo> IntercomAudioIo::enumerate_devices() {
    std::vector<AudioDeviceInfo> out;
    out.push_back({"", "OS Default Microphone", true, true, kSampleRate, 1});
    out.push_back({"", "OS Default Headphones", true, false, kSampleRate, 2});

    AudioObjectPropertyAddress addr{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &sz) != noErr || sz == 0) {
        return out;
    }
    std::vector<AudioDeviceID> ids(sz / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &sz, ids.data()) != noErr) {
        return out;
    }

    const AudioDeviceID def_in = default_device_id(true);
    const AudioDeviceID def_out = default_device_id(false);

    for (AudioDeviceID id : ids) {
        const std::string uid = device_string_prop(id, kAudioDevicePropertyDeviceUID);
        const std::string name = device_string_prop(id, kAudioObjectPropertyName);
        if (uid.empty() || name.empty()) continue;

        const uint32_t in_ch = device_channels(id, kAudioObjectPropertyScopeInput);
        if (in_ch > 0) {
            out.push_back({uid, name, id == def_in, true, kSampleRate, int32_t(in_ch)});
        }
        const uint32_t out_ch = device_channels(id, kAudioObjectPropertyScopeOutput);
        if (out_ch > 0) {
            out.push_back({uid, name, id == def_out, false, kSampleRate, int32_t(out_ch)});
        }
    }
    return out;
}

IntercomAudioIo::IntercomAudioIo() : impl_(std::make_unique<Impl>()) {}
IntercomAudioIo::~IntercomAudioIo() { stop(); }

bool IntercomAudioIo::start(const std::string& input_device_id, const std::string& output_device_id,
                            MicCallback on_mic, PhonesCallback on_phones) {
    stop();
    impl_->on_mic = std::move(on_mic);
    impl_->on_phones = std::move(on_phones);
    impl_->active.store(true, std::memory_order_release);

    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = double(kSampleRate);
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    fmt.mFramesPerPacket = 1;
    fmt.mChannelsPerFrame = 1;
    fmt.mBitsPerChannel = 32;
    fmt.mBytesPerFrame = 4;
    fmt.mBytesPerPacket = 4;

    bool any_ok = false;

    // Output (Director Headphones IFB RX)
    if (AudioQueueNewOutput(&fmt, &Impl::output_cb, impl_.get(), nullptr, nullptr, 0, &impl_->out_q) == noErr) {
        if (!output_device_id.empty()) {
            CFStringRef uid = CFStringCreateWithCString(nullptr, output_device_id.c_str(), kCFStringEncodingUTF8);
            if (uid) {
                AudioQueueSetProperty(impl_->out_q, kAudioQueueProperty_CurrentDevice, &uid, sizeof(uid));
                CFRelease(uid);
            }
        }
        for (int i = 0; i < 3; ++i) {
            AudioQueueAllocateBuffer(impl_->out_q, kFrameSamples * sizeof(float), &impl_->out_bufs[i]);
            std::memset(impl_->out_bufs[i]->mAudioData, 0, kFrameSamples * sizeof(float));
            impl_->out_bufs[i]->mAudioDataByteSize = kFrameSamples * sizeof(float);
            AudioQueueEnqueueBuffer(impl_->out_q, impl_->out_bufs[i], 0, nullptr);
        }
        if (AudioQueueStart(impl_->out_q, nullptr) == noErr) any_ok = true;
    }

    // Input (Director Mic TX — may be denied if macOS mic permission is not granted; playback still works)
    if (AudioQueueNewInput(&fmt, &Impl::input_cb, impl_.get(), nullptr, nullptr, 0, &impl_->in_q) == noErr) {
        if (!input_device_id.empty()) {
            CFStringRef uid = CFStringCreateWithCString(nullptr, input_device_id.c_str(), kCFStringEncodingUTF8);
            if (uid) {
                AudioQueueSetProperty(impl_->in_q, kAudioQueueProperty_CurrentDevice, &uid, sizeof(uid));
                CFRelease(uid);
            }
        }
        for (int i = 0; i < 3; ++i) {
            AudioQueueAllocateBuffer(impl_->in_q, kFrameSamples * sizeof(float), &impl_->in_bufs[i]);
            AudioQueueEnqueueBuffer(impl_->in_q, impl_->in_bufs[i], 0, nullptr);
        }
        if (AudioQueueStart(impl_->in_q, nullptr) == noErr) any_ok = true;
    }

    running_.store(any_ok, std::memory_order_release);
    return any_ok;
}

void IntercomAudioIo::stop() {
    impl_->active.store(false, std::memory_order_release);
    if (impl_->in_q) {
        AudioQueueStop(impl_->in_q, true);
        AudioQueueDispose(impl_->in_q, true);
        impl_->in_q = nullptr;
    }
    if (impl_->out_q) {
        AudioQueueStop(impl_->out_q, true);
        AudioQueueDispose(impl_->out_q, true);
        impl_->out_q = nullptr;
    }
    running_.store(false, std::memory_order_release);
}

#else

struct IntercomAudioIo::Impl {};
IntercomAudioIo::IntercomAudioIo() : impl_(std::make_unique<Impl>()) {}
IntercomAudioIo::~IntercomAudioIo() { stop(); }

std::vector<AudioDeviceInfo> IntercomAudioIo::enumerate_devices() {
    return {
        {"", "OS Default Microphone", true, true, kSampleRate, 1},
        {"", "OS Default Headphones", true, false, kSampleRate, 2},
    };
}

bool IntercomAudioIo::start(const std::string&, const std::string&, MicCallback, PhonesCallback) {
    running_.store(false, std::memory_order_release);
    return false;
}

void IntercomAudioIo::stop() {
    running_.store(false, std::memory_order_release);
}

#endif

}  // namespace obs_lanvid
