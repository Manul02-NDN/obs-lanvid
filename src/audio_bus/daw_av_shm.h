/*
 * BroadcastDAW v4.3 — ChronoAnchor Universal Shared-Memory Video & OBS Bridge ("BroadcastDAW_ChronoAV_v1").
 *
 * Zero-copy IPC contract between BroadcastDAW and video receivers (OBS Studio, LanVid / ULLC muxers, daw_av_probe):
 *   - 20 interleaved float32 broadcast channels in a 32,768-frame lock-free circular ring:
 *       ch 0..1   : Program Master (PGM L/R) — post 4-Band Finalizer, post 4x True-Peak Limiter, post A/V Master Delay
 *       ch 2..3   : Clean Feed / M&E (L/R)   — post 4-Band Finalizer, post 4x True-Peak Limiter, post A/V Master Delay
 *       ch 4..19  : 8 x Stereo Stems (Drums, Band, Vocals, Hosts, Ambience, SFX, Playback, Spare)
 *   - SeqLock telemetry snapshot (audio_pts_ns, sample_seq_64, total_audio_latency_ns, EBU R128 M/S/I/LRA, dBTP, on_air).
 *   - Reverse atomic video pipeline fields (video_pipeline_latency_ns, video_pts_ns) enabling automatic millisecond-exact
 *     Auto Lip-Sync inside BroadcastDAW while Cue Bus and Aux/IEM stay at 0 samples of A/V delay.
 */
#ifndef DAW_AV_SHM_H
#define DAW_AV_SHM_H

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace daw::av {

constexpr uint64_t kChronoAvMagic      = 0x434841565F444157ULL; /* "CHAV_DAW" */
constexpr uint32_t kChronoAvAfvMagic   = 0x31564641u;           /* "AFV1" */
constexpr uint32_t kChronoAvVersion    = 1u;
constexpr uint32_t kChronoAvChannels   = 20u;    /* PGM L/R (2) + Clean L/R (2) + 8 Stereo Stems (16) */
constexpr uint32_t kChronoAvRingFrames = 32768u; /* power-of-two (~682.7 ms @ 48 kHz) */
constexpr const char *kChronoAvDefaultSlot = "BroadcastDAW_ChronoAV_v1";

struct ChronoAvTelemetry {
    uint64_t sample_seq_64 = 0u;
    int64_t  audio_pts_ns = 0;
    int64_t  base_audio_latency_ns = 0;  /* limiter lookahead + engine base latency */
    int64_t  av_delay_ns = 0;            /* A/V Master Lip-Sync Delay contribution */
    int64_t  total_audio_latency_ns = 0; /* base_audio_latency_ns + av_delay_ns */
    uint32_t av_delay_samples = 0u;
    uint32_t sample_rate = 48000u;
    uint32_t on_air = 0u;
    uint32_t auto_lip_sync = 0u;

    /* Program Master (PGM) ITU-R BS.1770-4 / EBU R128 + 4x True-Peak */
    float pgm_lufs_m = -120.0f;
    float pgm_lufs_s = -120.0f;
    float pgm_lufs_i = -120.0f;
    float pgm_lra_lu = 0.0f;
    float pgm_true_peak_dbtp = -120.0f;
    float pgm_max_true_peak_dbtp = -120.0f;
    float pgm_corr = 0.0f;
    float pgm_limiter_gr_db = 0.0f;

    /* Clean Feed (M&E) ITU-R BS.1770-4 / EBU R128 + 4x True-Peak */
    float clean_lufs_m = -120.0f;
    float clean_lufs_s = -120.0f;
    float clean_lufs_i = -120.0f;
    float clean_lra_lu = 0.0f;
    float clean_true_peak_dbtp = -120.0f;
    float clean_max_true_peak_dbtp = -120.0f;
    float clean_corr = 0.0f;
    float clean_limiter_gr_db = 0.0f;

    float target_lufs = -14.0f;
    float ceiling_dbtp = -1.0f;
};

struct alignas(64) ChronoAvShmBlock {
    /* Cache line 0: identity & producer liveness */
    uint64_t magic;
    uint32_t version;
    uint32_t channels;
    uint32_t ring_frames;
    uint32_t reserved0;
    uint64_t total_bytes;
    std::atomic<uint32_t> sample_rate;
    std::atomic<uint32_t> producer_pid;
    std::atomic<int64_t>  producer_heartbeat_ns;

    /* Cache line 1: lock-free audio ring write cursor */
    alignas(64) std::atomic<uint64_t> write_pos;

    /* Cache line 2+: SeqLock telemetry (odd seq = write in progress, even = coherent) */
    alignas(64) std::atomic<uint64_t> telem_seq;
    ChronoAvTelemetry telem;

    /* Reverse video receiver feedback line (written by OBS / video engine / daw_av_probe) */
    alignas(64) std::atomic<int64_t> video_pipeline_latency_ns;
    std::atomic<int64_t>  video_pts_ns;
    std::atomic<int64_t>  video_heartbeat_ns;
    std::atomic<uint32_t> video_stream_id;

    /* v4.6 AFV1 (Audio Follows Video) Tally cache line (written by OBS / LanVid Studio) */
    alignas(64) std::atomic<uint32_t> afv_magic;
    std::atomic<uint32_t> afv_active_scene_id;
    std::atomic<uint64_t> afv_pgm_tally_mask;
    std::atomic<uint64_t> afv_pvw_tally_mask;
    std::atomic<uint64_t> afv_tally_seq;
    std::atomic<int64_t>  afv_heartbeat_ns;

    /* Interleaved float32 ring: pcm[frame & (kChronoAvRingFrames - 1)][kChronoAvChannels] */
    alignas(64) float pcm[kChronoAvRingFrames][kChronoAvChannels];
};

inline void chrono_av_format(ChronoAvShmBlock *b) {
    std::memset(static_cast<void *>(b), 0, sizeof(ChronoAvShmBlock));
    b->magic = kChronoAvMagic;
    b->version = kChronoAvVersion;
    b->channels = kChronoAvChannels;
    b->ring_frames = kChronoAvRingFrames;
    b->total_bytes = sizeof(ChronoAvShmBlock);
    b->sample_rate.store(48000u, std::memory_order_relaxed);
    b->telem = ChronoAvTelemetry{};
    b->telem_seq.store(0u, std::memory_order_release);
}

inline bool chrono_av_valid(const ChronoAvShmBlock *b, uint64_t mapped_bytes) {
    return b != nullptr && mapped_bytes >= sizeof(ChronoAvShmBlock) &&
           b->magic == kChronoAvMagic && b->version == kChronoAvVersion &&
           b->channels == kChronoAvChannels && b->ring_frames == kChronoAvRingFrames;
}

inline void chrono_av_publish_telem(ChronoAvShmBlock *b, const ChronoAvTelemetry &t) {
    const uint64_t s0 = b->telem_seq.load(std::memory_order_relaxed);
    b->telem_seq.store(s0 + 1u, std::memory_order_release);
    std::atomic_signal_fence(std::memory_order_acq_rel);
    b->telem = t;
    std::atomic_signal_fence(std::memory_order_acq_rel);
    b->telem_seq.store(s0 + 2u, std::memory_order_release);
}

inline bool chrono_av_read_telem(const ChronoAvShmBlock *b, ChronoAvTelemetry &out) {
    for (int tries = 0; tries < 8; ++tries) {
        const uint64_t s0 = b->telem_seq.load(std::memory_order_acquire);
        if ((s0 & 1u) != 0u) continue;
        const ChronoAvTelemetry snap = b->telem;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s1 = b->telem_seq.load(std::memory_order_acquire);
        if (s0 == s1) {
            out = snap;
            return true;
        }
    }
    return false;
}

inline void chrono_av_publish_afv_tally(ChronoAvShmBlock *b,
                                        uint64_t pgm_mask,
                                        uint64_t pvw_mask,
                                        uint32_t active_scene_id,
                                        int64_t heartbeat_ns) {
    if (b == nullptr) return;
    const uint64_t s0 = b->afv_tally_seq.load(std::memory_order_relaxed);
    b->afv_tally_seq.store((s0 & ~1ull) + 1ull, std::memory_order_release);
    std::atomic_signal_fence(std::memory_order_acq_rel);
    b->afv_pgm_tally_mask.store(pgm_mask, std::memory_order_relaxed);
    b->afv_pvw_tally_mask.store(pvw_mask, std::memory_order_relaxed);
    b->afv_active_scene_id.store(active_scene_id, std::memory_order_relaxed);
    b->afv_heartbeat_ns.store(heartbeat_ns, std::memory_order_relaxed);
    b->afv_magic.store(kChronoAvAfvMagic, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_acq_rel);
    b->afv_tally_seq.store((s0 & ~1ull) + 2ull, std::memory_order_release);
}

inline bool chrono_av_read_afv_tally(const ChronoAvShmBlock *b,
                                     uint64_t &pgm_mask_out,
                                     uint64_t &pvw_mask_out,
                                     uint32_t &scene_id_out,
                                     int64_t  &heartbeat_ns_out) {
    if (b == nullptr) return false;
    if (b->afv_magic.load(std::memory_order_acquire) != kChronoAvAfvMagic) return false;
    for (int tries = 0; tries < 8; ++tries) {
        const uint64_t s0 = b->afv_tally_seq.load(std::memory_order_acquire);
        if ((s0 & 1ull) != 0ull) continue;
        const uint64_t pm = b->afv_pgm_tally_mask.load(std::memory_order_relaxed);
        const uint64_t vm = b->afv_pvw_tally_mask.load(std::memory_order_relaxed);
        const uint32_t sc = b->afv_active_scene_id.load(std::memory_order_relaxed);
        const int64_t  hb = b->afv_heartbeat_ns.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s1 = b->afv_tally_seq.load(std::memory_order_acquire);
        if (s0 == s1) {
            pgm_mask_out = pm;
            pvw_mask_out = vm;
            scene_id_out = sc;
            heartbeat_ns_out = hb;
            return true;
        }
    }
    return false;
}

inline bool chrono_av_platform_name(const char *logical, char *dst, size_t cap) {
    const char *nm = (logical != nullptr && logical[0] != '\0') ? logical : kChronoAvDefaultSlot;
    while (*nm == '/') ++nm;
    if (*nm == '\0' || cap < 34u) return false;
#if defined(_WIN32)
    const int w = std::snprintf(dst, cap, "Local\\%s", nm);
#else
    /* macOS Darwin PSHMNAMLEN limits shm_open names (including leading '/') to 31 chars.
       Preserve <=30-char names (such as BroadcastDAW_ChronoAV_v1) verbatim; deterministically
       fold longer names into "/<21-char-prefix>_<8-hex-fnv1a>" (31 chars total). */
    const size_t len = std::strlen(nm);
    int w = 0;
    if (len <= 30u) {
        w = std::snprintf(dst, cap, "/%s", nm);
    } else {
        uint32_t h = 2166136261u;
        for (size_t i = 0u; i < len; ++i) {
            h ^= static_cast<uint8_t>(nm[i]);
            h *= 16777619u;
        }
        w = std::snprintf(dst, cap, "/%.21s_%08x", nm, h);
    }
#endif
    return w > 0 && static_cast<size_t>(w) < cap;
}

class ChronoAvShmMapping {
public:
    ChronoAvShmMapping() = default;
    ChronoAvShmMapping(const ChronoAvShmMapping &) = delete;
    ChronoAvShmMapping &operator=(const ChronoAvShmMapping &) = delete;
    ~ChronoAvShmMapping() { close(); }

    bool open_slot(const char *logical, bool create) {
        close();
        char nm[96]{};
        if (!chrono_av_platform_name(logical, nm, sizeof(nm))) return false;
        constexpr uint64_t kSize = sizeof(ChronoAvShmBlock);
#if defined(_WIN32)
        bool ro = false;
        HANDLE h = create ? CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                               static_cast<DWORD>(kSize >> 32), static_cast<DWORD>(kSize & 0xFFFFFFFFu), nm)
                          : OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, nm);
        if (h == nullptr && !create) {
            h = OpenFileMappingA(FILE_MAP_READ, FALSE, nm);
            ro = (h != nullptr);
        }
        if (h == nullptr) return false;
        const bool existed = create && (GetLastError() == ERROR_ALREADY_EXISTS);
        void *m = MapViewOfFile(h, ro ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(kSize));
        if (m == nullptr) { CloseHandle(h); return false; }
        handle_ = h;
        block_ = static_cast<ChronoAvShmBlock *>(m);
        size_ = kSize;
        read_only_ = ro;
        if (create && (!existed || block_->magic != kChronoAvMagic)) chrono_av_format(block_);
        created_ = create && !existed;
#else
        std::snprintf(posix_name_, sizeof(posix_name_), "%s", nm);
        bool made = false;
        int fd = -1;
        if (create) {
            fd = shm_open(nm, O_RDWR | O_CREAT | O_EXCL, 0666);
            if (fd >= 0) {
                made = true;
                (void)fchmod(fd, 0666);
                if (ftruncate(fd, static_cast<off_t>(kSize)) != 0) {
                    ::close(fd);
                    shm_unlink(nm);
                    return false;
                }
            }
        }
        if (fd < 0) fd = shm_open(nm, O_RDWR, 0666);
        if (fd < 0) return false;
        struct stat st {};
        if (fstat(fd, &st) != 0 || static_cast<uint64_t>(st.st_size) < kSize) {
            if (create && ftruncate(fd, static_cast<off_t>(kSize)) == 0) {
                made = true;
            } else {
                ::close(fd);
                return false;
            }
        }
        void *m = mmap(nullptr, static_cast<size_t>(kSize), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (m == MAP_FAILED) return false;
        block_ = static_cast<ChronoAvShmBlock *>(m);
        size_ = kSize;
        if (made || (create && block_->magic != kChronoAvMagic)) chrono_av_format(block_);
        created_ = made;
#endif
        if (!chrono_av_valid(block_, size_)) {
            close();
            return false;
        }
        return true;
    }

    void close() {
#if defined(_WIN32)
        if (block_ != nullptr) UnmapViewOfFile(block_);
        if (handle_ != nullptr) CloseHandle(handle_);
        handle_ = nullptr;
#else
        if (block_ != nullptr) munmap(block_, static_cast<size_t>(size_));
#endif
        block_ = nullptr;
        size_ = 0u;
    }

    void unlink() {
#if !defined(_WIN32)
        if (posix_name_[0] != '\0') shm_unlink(posix_name_);
#endif
    }

    bool is_open() const { return block_ != nullptr; }
    bool is_read_only() const { return read_only_; }
    ChronoAvShmBlock *block() const { return block_; }

private:
    ChronoAvShmBlock *block_ = nullptr;
    uint64_t size_ = 0u;
    bool created_ = false;
    bool read_only_ = false;
#if defined(_WIN32)
    HANDLE handle_ = nullptr;
#else
    char posix_name_[96] = {};
#endif
};

} /* namespace daw::av */
#endif /* DAW_AV_SHM_H */
