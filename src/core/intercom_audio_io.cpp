#include "core/intercom_audio_io.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(__APPLE__)
#include <AudioToolbox/AudioQueue.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cmath>
#include <future>
#include <thread>
#elif defined(__linux__)
#include <dlfcn.h>
#include <future>
#include <thread>
#endif

namespace obs_lanvid {

namespace {
constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 480;  // 10 ms @ 48 kHz mono (exact Opus VOIP frame)
}  // namespace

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
        bool bufs_ok = true;
        for (int i = 0; i < 3; ++i) {
            if (AudioQueueAllocateBuffer(impl_->out_q, kFrameSamples * sizeof(float), &impl_->out_bufs[i]) != noErr ||
                !impl_->out_bufs[i]) {
                bufs_ok = false;
                break;
            }
            std::memset(impl_->out_bufs[i]->mAudioData, 0, kFrameSamples * sizeof(float));
            impl_->out_bufs[i]->mAudioDataByteSize = kFrameSamples * sizeof(float);
            AudioQueueEnqueueBuffer(impl_->out_q, impl_->out_bufs[i], 0, nullptr);
        }
        if (bufs_ok && AudioQueueStart(impl_->out_q, nullptr) == noErr) any_ok = true;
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
        bool bufs_ok = true;
        for (int i = 0; i < 3; ++i) {
            if (AudioQueueAllocateBuffer(impl_->in_q, kFrameSamples * sizeof(float), &impl_->in_bufs[i]) != noErr ||
                !impl_->in_bufs[i]) {
                bufs_ok = false;
                break;
            }
            AudioQueueEnqueueBuffer(impl_->in_q, impl_->in_bufs[i], 0, nullptr);
        }
        if (bufs_ok && AudioQueueStart(impl_->in_q, nullptr) == noErr) any_ok = true;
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

#elif defined(_WIN32)

namespace {

template <class T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string wide_to_utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(size_t(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::string get_device_friendly_name(IMMDevice* dev) {
    IPropertyStore* store = nullptr;
    std::string out = "Audio Device";
    if (dev && SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            out = wide_to_utf8(pv.pwszVal);
        }
        PropVariantClear(&pv);
        store->Release();
    }
    return out;
}

std::string get_device_id(IMMDevice* dev) {
    wchar_t* id = nullptr;
    std::string out;
    if (dev && SUCCEEDED(dev->GetId(&id)) && id) {
        out = wide_to_utf8(id);
        CoTaskMemFree(id);
    }
    return out;
}

struct ComScope {
    bool ok = false;
    ComScope() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComScope() {
        if (ok) CoUninitialize();
    }
};

IMMDevice* resolve_endpoint(IMMDeviceEnumerator* enumerator, EDataFlow flow, const std::string& dev_id) {
    if (!enumerator) return nullptr;
    IMMDevice* dev = nullptr;
    if (!dev_id.empty()) {
        const std::wstring wid = utf8_to_wide(dev_id);
        if (!wid.empty() && SUCCEEDED(enumerator->GetDevice(wid.c_str(), &dev)) && dev) {
            return dev;
        }
    }
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eCommunications, &dev)) && dev) {
        return dev;
    }
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &dev)) && dev) {
        return dev;
    }
    return nullptr;
}

}  // namespace

struct IntercomAudioIo::Impl {
    std::atomic<bool> active{false};
    std::thread out_thread;
    std::thread in_thread;
    HANDLE out_event = nullptr;
    MicCallback on_mic;
    PhonesCallback on_phones;
};

std::vector<AudioDeviceInfo> IntercomAudioIo::enumerate_devices() {
    std::vector<AudioDeviceInfo> out;
    out.push_back({"", "OS Default Microphone", true, true, kSampleRate, 1});
    out.push_back({"", "OS Default Headphones", true, false, kSampleRate, 2});

    ComScope com;
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) ||
        !enumerator) {
        return out;
    }

    auto collect = [&](EDataFlow flow, bool is_input) {
        std::string def_id;
        IMMDevice* def_dev = nullptr;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &def_dev)) && def_dev) {
            def_id = get_device_id(def_dev);
            def_dev->Release();
        }
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            col->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(col->Item(i, &dev)) && dev) {
                    const std::string id = get_device_id(dev);
                    const std::string name = get_device_friendly_name(dev);
                    if (!id.empty() && !name.empty()) {
                        out.push_back({id, name, !def_id.empty() && id == def_id, is_input,
                                       kSampleRate, is_input ? 1 : 2});
                    }
                    dev->Release();
                }
            }
            col->Release();
        }
    };

    collect(eCapture, true);
    collect(eRender, false);
    enumerator->Release();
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

    // 1. Director Headphones (WASAPI Render, 48 kHz mono 16-bit PCM via AUTOCONVERTPCM, event-driven 10 ms)
    bool out_ok = false;
    impl_->out_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (impl_->out_event) {
        HANDLE evt = impl_->out_event;
        std::promise<bool> p_out;
        auto f_out = p_out.get_future();
        impl_->out_thread = std::thread([this, output_device_id, evt, p = std::move(p_out)]() mutable {
            ComScope com;
            DWORD mmcss_task = 0;
            HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcss_task);

            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* device = nullptr;
            IAudioClient* client = nullptr;
            IAudioRenderClient* render = nullptr;

            auto cleanup = [&]() {
                if (client) client->Stop();
                safe_release(render);
                safe_release(client);
                safe_release(device);
                safe_release(enumerator);
                if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
            };

            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
            if (SUCCEEDED(hr) && enumerator) {
                device = resolve_endpoint(enumerator, eRender, output_device_id);
            }
            if (!device ||
                FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(&client))) ||
                !client) {
                cleanup();
                p.set_value(false);
                return;
            }

            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_PCM;
            wfx.nChannels = 1;
            wfx.nSamplesPerSec = kSampleRate;
            wfx.wBitsPerSample = 16;
            wfx.nBlockAlign = 2;
            wfx.nAvgBytesPerSec = kSampleRate * 2;

            REFERENCE_TIME def_period = 100000;
            REFERENCE_TIME min_period = 100000;
            client->GetDevicePeriod(&def_period, &min_period);
            const REFERENCE_TIME buf_dur = def_period > 0 ? def_period : 100000;

            const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buf_dur, 0, &wfx, nullptr);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(evt);
            if (SUCCEEDED(hr)) {
                hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
            }
            UINT32 buf_frames = 0;
            if (SUCCEEDED(hr)) hr = client->GetBufferSize(&buf_frames);
            if (FAILED(hr) || !render || buf_frames == 0) {
                cleanup();
                p.set_value(false);
                return;
            }

            BYTE* init_buf = nullptr;
            if (SUCCEEDED(render->GetBuffer(buf_frames, &init_buf)) && init_buf) {
                render->ReleaseBuffer(buf_frames, AUDCLNT_BUFFERFLAGS_SILENT);
            }
            if (FAILED(client->Start())) {
                cleanup();
                p.set_value(false);
                return;
            }

            p.set_value(true);
            std::vector<float> tmp_f(buf_frames, 0.0f);
            while (impl_->active.load(std::memory_order_acquire)) {
                WaitForSingleObject(evt, 20);
                if (!impl_->active.load(std::memory_order_acquire)) break;

                UINT32 padding = 0;
                if (FAILED(client->GetCurrentPadding(&padding))) break;
                if (padding >= buf_frames) continue;
                const UINT32 to_write = buf_frames - padding;
                if (tmp_f.size() < to_write) tmp_f.resize(to_write);
                std::fill(tmp_f.begin(), tmp_f.begin() + ptrdiff_t(to_write), 0.0f);
                if (impl_->on_phones) {
                    impl_->on_phones(tmp_f.data(), int(to_write));
                }
                BYTE* out_ptr = nullptr;
                if (SUCCEEDED(render->GetBuffer(to_write, &out_ptr)) && out_ptr) {
                    auto* dst = reinterpret_cast<int16_t*>(out_ptr);
                    for (UINT32 i = 0; i < to_write; ++i) {
                        const float v = std::clamp(tmp_f[i], -1.0f, 1.0f);
                        dst[i] = static_cast<int16_t>(std::lrintf(v * 32767.0f));
                    }
                    render->ReleaseBuffer(to_write, 0);
                }
            }
            cleanup();
        });
        out_ok = f_out.get();
        if (!out_ok && impl_->out_thread.joinable()) impl_->out_thread.join();
    }

    // 2. Director Mic (WASAPI Capture, 48 kHz mono 16-bit PCM via AUTOCONVERTPCM, 10 ms = 480-sample chunks)
    bool in_ok = false;
    {
        std::promise<bool> p_in;
        auto f_in = p_in.get_future();
        impl_->in_thread = std::thread([this, input_device_id, p = std::move(p_in)]() mutable {
            ComScope com;
            DWORD mmcss_task = 0;
            HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcss_task);

            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* device = nullptr;
            IAudioClient* client = nullptr;
            IAudioCaptureClient* cap = nullptr;

            auto cleanup = [&]() {
                if (client) client->Stop();
                safe_release(cap);
                safe_release(client);
                safe_release(device);
                safe_release(enumerator);
                if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
            };

            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
            if (SUCCEEDED(hr) && enumerator) {
                device = resolve_endpoint(enumerator, eCapture, input_device_id);
            }
            if (!device ||
                FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(&client))) ||
                !client) {
                cleanup();
                p.set_value(false);
                return;
            }

            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_PCM;
            wfx.nChannels = 1;
            wfx.nSamplesPerSec = kSampleRate;
            wfx.wBitsPerSample = 16;
            wfx.nBlockAlign = 2;
            wfx.nAvgBytesPerSec = kSampleRate * 2;

            const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &wfx, nullptr);
            if (SUCCEEDED(hr)) {
                hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap));
            }
            if (FAILED(hr) || !cap || FAILED(client->Start())) {
                cleanup();
                p.set_value(false);
                return;
            }

            p.set_value(true);
            std::vector<float> accum;
            accum.reserve(size_t(kFrameSamples) * 4);
            while (impl_->active.load(std::memory_order_acquire)) {
                UINT32 pkt_frames = 0;
                if (FAILED(cap->GetNextPacketSize(&pkt_frames))) break;
                if (pkt_frames == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
                }
                while (pkt_frames > 0 && impl_->active.load(std::memory_order_acquire)) {
                    BYTE* data = nullptr;
                    UINT32 frames_avail = 0;
                    DWORD buf_flags = 0;
                    if (FAILED(cap->GetBuffer(&data, &frames_avail, &buf_flags, nullptr, nullptr))) break;

                    const size_t old_sz = accum.size();
                    accum.resize(old_sz + size_t(frames_avail));
                    if ((buf_flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                        std::fill(accum.begin() + ptrdiff_t(old_sz), accum.end(), 0.0f);
                    } else {
                        const auto* src = reinterpret_cast<const int16_t*>(data);
                        for (UINT32 i = 0; i < frames_avail; ++i) {
                            accum[old_sz + size_t(i)] = float(src[i]) * (1.0f / 32768.0f);
                        }
                    }
                    cap->ReleaseBuffer(frames_avail);

                    size_t off = 0;
                    while (accum.size() - off >= size_t(kFrameSamples)) {
                        if (impl_->on_mic) {
                            impl_->on_mic(accum.data() + off, kFrameSamples);
                        }
                        off += size_t(kFrameSamples);
                    }
                    if (off > 0) {
                        accum.erase(accum.begin(), accum.begin() + ptrdiff_t(off));
                    }
                    if (FAILED(cap->GetNextPacketSize(&pkt_frames))) break;
                }
            }
            cleanup();
        });
        in_ok = f_in.get();
        if (!in_ok && impl_->in_thread.joinable()) impl_->in_thread.join();
    }

    const bool any_ok = out_ok || in_ok;
    if (!any_ok) stop();
    running_.store(any_ok, std::memory_order_release);
    return any_ok;
}

void IntercomAudioIo::stop() {
    impl_->active.store(false, std::memory_order_release);
    if (impl_->out_event) SetEvent(impl_->out_event);
    if (impl_->in_thread.joinable()) impl_->in_thread.join();
    if (impl_->out_thread.joinable()) impl_->out_thread.join();
    if (impl_->out_event) {
        CloseHandle(impl_->out_event);
        impl_->out_event = nullptr;
    }
    running_.store(false, std::memory_order_release);
}

#elif defined(__linux__)

namespace {

// Runtime-loaded PulseAudio / PipeWire-Pulse simple API (zero build-time libpulse-dev dependency).
struct PaSampleSpec {
    int format;       // PA_SAMPLE_FLOAT32LE = 5
    uint32_t rate;
    uint8_t channels;
};

struct PaBufferAttr {
    uint32_t maxlength;
    uint32_t tlength;
    uint32_t prebuf;
    uint32_t minreq;
    uint32_t fragsize;
};

constexpr int kPaSampleFloat32Le = 5;
constexpr int kPaStreamPlayback = 1;
constexpr int kPaStreamRecord = 2;

struct PulseSimpleApi {
    using NewFn = void* (*)(const char* server, const char* name, int dir, const char* dev,
                            const char* stream_name, const PaSampleSpec* ss, const void* map,
                            const PaBufferAttr* attr, int* error);
    using ReadFn = int (*)(void* s, void* data, size_t bytes, int* error);
    using WriteFn = int (*)(void* s, const void* data, size_t bytes, int* error);
    using FreeFn = void (*)(void* s);

    void* lib = nullptr;
    NewFn pa_new = nullptr;
    ReadFn pa_read = nullptr;
    WriteFn pa_write = nullptr;
    FreeFn pa_free = nullptr;

    PulseSimpleApi() {
        lib = dlopen("libpulse-simple.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!lib) lib = dlopen("libpulse-simple.so", RTLD_LAZY | RTLD_LOCAL);
        if (!lib) return;
        pa_new = reinterpret_cast<NewFn>(dlsym(lib, "pa_simple_new"));
        pa_read = reinterpret_cast<ReadFn>(dlsym(lib, "pa_simple_read"));
        pa_write = reinterpret_cast<WriteFn>(dlsym(lib, "pa_simple_write"));
        pa_free = reinterpret_cast<FreeFn>(dlsym(lib, "pa_simple_free"));
    }

    bool ok() const { return lib && pa_new && pa_read && pa_write && pa_free; }
};

const PulseSimpleApi& pulse_api() {
    static const PulseSimpleApi api;
    return api;
}

}  // namespace

struct IntercomAudioIo::Impl {
    std::atomic<bool> active{false};
    std::thread out_thread;
    std::thread in_thread;
    MicCallback on_mic;
    PhonesCallback on_phones;
};

std::vector<AudioDeviceInfo> IntercomAudioIo::enumerate_devices() {
    return {
        {"", "OS Default Microphone (PipeWire / PulseAudio)", true, true, kSampleRate, 1},
        {"", "OS Default Headphones (PipeWire / PulseAudio)", true, false, kSampleRate, 2},
    };
}

IntercomAudioIo::IntercomAudioIo() : impl_(std::make_unique<Impl>()) {}
IntercomAudioIo::~IntercomAudioIo() { stop(); }

bool IntercomAudioIo::start(const std::string& input_device_id, const std::string& output_device_id,
                            MicCallback on_mic, PhonesCallback on_phones) {
    stop();
    const auto& api = pulse_api();
    if (!api.ok()) {
        running_.store(false, std::memory_order_release);
        return false;
    }

    impl_->on_mic = std::move(on_mic);
    impl_->on_phones = std::move(on_phones);
    impl_->active.store(true, std::memory_order_release);

    const PaSampleSpec ss{kPaSampleFloat32Le, uint32_t(kSampleRate), 1u};
    const uint32_t frame_bytes = uint32_t(kFrameSamples) * sizeof(float);

    bool out_ok = false;
    {
        std::promise<bool> p_out;
        auto f_out = p_out.get_future();
        impl_->out_thread = std::thread([this, &api, ss, frame_bytes, output_device_id,
                                         p = std::move(p_out)]() mutable {
            const PaBufferAttr attr{
                frame_bytes * 6u,
                frame_bytes * 3u,
                uint32_t(-1),
                frame_bytes,
                uint32_t(-1),
            };
            int err = 0;
            const char* dev = output_device_id.empty() ? nullptr : output_device_id.c_str();
            void* s = api.pa_new(nullptr, "OBS LanVid Intercom", kPaStreamPlayback, dev,
                                 "Director Headphones", &ss, nullptr, &attr, &err);
            if (!s) {
                p.set_value(false);
                return;
            }
            p.set_value(true);
            float buf[kFrameSamples];
            while (impl_->active.load(std::memory_order_acquire)) {
                std::memset(buf, 0, sizeof(buf));
                if (impl_->on_phones) {
                    impl_->on_phones(buf, kFrameSamples);
                }
                if (api.pa_write(s, buf, sizeof(buf), &err) < 0) break;
            }
            api.pa_free(s);
        });
        out_ok = f_out.get();
        if (!out_ok && impl_->out_thread.joinable()) impl_->out_thread.join();
    }

    bool in_ok = false;
    {
        std::promise<bool> p_in;
        auto f_in = p_in.get_future();
        impl_->in_thread = std::thread([this, &api, ss, frame_bytes, input_device_id,
                                        p = std::move(p_in)]() mutable {
            const PaBufferAttr attr{
                frame_bytes * 6u,
                uint32_t(-1),
                uint32_t(-1),
                uint32_t(-1),
                frame_bytes,
            };
            int err = 0;
            const char* dev = input_device_id.empty() ? nullptr : input_device_id.c_str();
            void* s = api.pa_new(nullptr, "OBS LanVid Intercom", kPaStreamRecord, dev,
                                 "Director Microphone", &ss, nullptr, &attr, &err);
            if (!s) {
                p.set_value(false);
                return;
            }
            p.set_value(true);
            float buf[kFrameSamples];
            while (impl_->active.load(std::memory_order_acquire)) {
                if (api.pa_read(s, buf, sizeof(buf), &err) < 0) break;
                if (impl_->active.load(std::memory_order_acquire) && impl_->on_mic) {
                    impl_->on_mic(buf, kFrameSamples);
                }
            }
            api.pa_free(s);
        });
        in_ok = f_in.get();
        if (!in_ok && impl_->in_thread.joinable()) impl_->in_thread.join();
    }

    const bool any_ok = out_ok || in_ok;
    if (!any_ok) stop();
    running_.store(any_ok, std::memory_order_release);
    return any_ok;
}

void IntercomAudioIo::stop() {
    impl_->active.store(false, std::memory_order_release);
    if (impl_->in_thread.joinable()) impl_->in_thread.join();
    if (impl_->out_thread.joinable()) impl_->out_thread.join();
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
