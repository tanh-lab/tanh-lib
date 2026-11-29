#pragma once

// The xrun counts and the late callbacks of an AudioDeviceManager's devices
// (AudioDeviceManager::xrun_counts(), late_callback_count()). Header-only and free of
// miniaudio, so the tests drive it without a backend that xruns and on a clock of their own.

#include <tanh/audio-io/AudioDeviceManager.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <thread>

namespace thl::inline THL_ABI_NAMESPACE::audio_io {

/// The side of a device an xrun was on.
enum class XrunSide {
    Playback,  ///< an underrun: the device ran out of frames to play
    Capture,   ///< an overrun: captured frames were lost
};

/// The xrun a log message of miniaudio's ALSA backend reports, if it is one. miniaudio 0.11.24
/// posts "EPIPE (read)\n" when snd_pcm_readi() fails with -EPIPE and "EPIPE (write)\n" when
/// snd_pcm_writei() does (miniaudio.h:29871 and 29926), at MA_LOG_LEVEL_DEBUG, on the device's
/// own thread, just before it recovers the PCM; that log line is all the application gets.
inline std::optional<XrunSide> alsa_xrun_from_log(const char* message) noexcept
    TANH_NONBLOCKING_FUNCTION {
    if (message == nullptr) { return std::nullopt; }
    if (std::strcmp(message, "EPIPE (write)\n") == 0) { return XrunSide::Playback; }
    if (std::strcmp(message, "EPIPE (read)\n") == 0) { return XrunSide::Capture; }
    return std::nullopt;
}

/// One side (playback or capture) of a device, as miniaudio reports it once the device is open.
struct BufferSide {
    uint32_t m_period_frames = 0;  ///< `internalPeriodSizeInFrames`
    uint32_t m_periods = 0;        ///< `internalPeriods`
    uint32_t m_sample_rate = 0;    ///< `internalSampleRate`
};

/// How long @p side's buffer plays or holds: the period times the periods, at least two, at the
/// side's rate; 0 without a period or a rate.
inline int64_t buffer_duration_ns(const BufferSide& side) noexcept {
    if (side.m_period_frames == 0 || side.m_sample_rate == 0) { return 0; }
    const uint64_t frames = uint64_t{side.m_period_frames} * std::max<uint64_t>(side.m_periods, 2);
    return static_cast<int64_t>(frames * 1'000'000'000ULL / side.m_sample_rate);
}

/// The buffer a callback of @p role is late against (AudioDeviceManager::late_callback_count()):
/// the role's side, of a duplex device the shorter of its two, or the one side that has a
/// duration; 0 when none has.
inline int64_t late_after_ns(AudioDeviceManager::DeviceRole role,
                             const BufferSide& playback,
                             const BufferSide& capture) noexcept {
    const int64_t playback_ns = buffer_duration_ns(playback);
    const int64_t capture_ns = buffer_duration_ns(capture);
    switch (role) {
        case AudioDeviceManager::DeviceRole::Playback: return playback_ns;
        case AudioDeviceManager::DeviceRole::Capture: return capture_ns;
        case AudioDeviceManager::DeviceRole::Duplex:
            if (playback_ns == 0 || capture_ns == 0) { return std::max(playback_ns, capture_ns); }
            return std::min(playback_ns, capture_ns);
    }
    return 0;
}

/// Lock-free xrun counts per device role. A backend reports an xrun on the thread of the device
/// it happened to (ALSA: the device's own thread, which miniaudio runs it on), so count() counts
/// it for the role whose device was started on the calling thread. Beside them, per role, the
/// callbacks that started more than a threshold (the device's buffer) after the previous one.
class XrunMonitor {
public:
    using DeviceRole = AudioDeviceManager::DeviceRole;
    using XrunCounts = AudioDeviceManager::XrunCounts;

    /// Every count to 0, no device on any thread and no callback late. Control thread, while no
    /// device runs.
    void reset() noexcept {
        for (Role& role : m_roles) {
            role.m_thread.store(std::thread::id{}, std::memory_order_relaxed);
            role.m_underruns.store(0, std::memory_order_relaxed);
            role.m_overruns.store(0, std::memory_order_relaxed);
            role.m_late_after_ns.store(0, std::memory_order_relaxed);
            role.m_previous_callback_ns.store(k_no_callback, std::memory_order_relaxed);
            role.m_late_callbacks.store(0, std::memory_order_relaxed);
        }
    }

    /// A callback of @p role that starts more than @p late_after_ns after the previous one is
    /// late; 0 counts none. Control thread, while the role's device is stopped.
    void set_late_threshold(DeviceRole role, int64_t late_after_ns) noexcept {
        at(role).m_late_after_ns.store(late_after_ns, std::memory_order_relaxed);
    }

    /// The next callback of @p role is its first, never late. Control thread, before the role's
    /// device starts.
    void restart(DeviceRole role) noexcept {
        at(role).m_previous_callback_ns.store(k_no_callback, std::memory_order_relaxed);
    }

    /// A callback of @p role starts at @p now_ns (core::uptime_ns()). The role's audio thread,
    /// the only one that calls it while the device runs. Real-time safe: lock-free loads and
    /// stores and at most one relaxed increment.
    void callback_started(DeviceRole role, int64_t now_ns) noexcept TANH_NONBLOCKING_FUNCTION {
        Role& timing = at(role);
        const int64_t previous = timing.m_previous_callback_ns.load(std::memory_order_relaxed);
        timing.m_previous_callback_ns.store(now_ns, std::memory_order_relaxed);
        const int64_t late_after = timing.m_late_after_ns.load(std::memory_order_relaxed);
        if (previous != k_no_callback && late_after > 0 && now_ns - previous > late_after) {
            timing.m_late_callbacks.fetch_add(1, std::memory_order_relaxed);
        }
    }

    /// The late callbacks of @p role since the last reset(). Any thread.
    [[nodiscard]] uint64_t late_callbacks(DeviceRole role) const noexcept {
        return at(role).m_late_callbacks.load(std::memory_order_relaxed);
    }

    /// The calling thread runs @p role's device. Called from miniaudio's started notification,
    /// which miniaudio posts on the device's own thread before its first read or write for a
    /// backend it runs on a thread of its own, ALSA among them (miniaudio.h:42808); that thread
    /// lives until the device is uninitialised, through every stop and start.
    void device_started(DeviceRole role) noexcept {
        at(role).m_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    }

    /// Counts an xrun on the calling thread for the role whose device runs on it; on any other
    /// thread it is not counted. Real-time safe: lock-free loads and one relaxed increment.
    void count(XrunSide side) noexcept TANH_NONBLOCKING_FUNCTION {
        const std::thread::id self = std::this_thread::get_id();
        for (Role& role : m_roles) {
            if (role.m_thread.load(std::memory_order_relaxed) != self) { continue; }
            std::atomic<uint64_t>& counter =
                side == XrunSide::Playback ? role.m_underruns : role.m_overruns;
            counter.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    /// The counts of @p role since the last reset(). Any thread.
    [[nodiscard]] XrunCounts xruns(DeviceRole role) const noexcept {
        const Role& counts = at(role);
        return XrunCounts{
            .m_underruns = counts.m_underruns.load(std::memory_order_relaxed),
            .m_overruns = counts.m_overruns.load(std::memory_order_relaxed),
        };
    }

private:
    // m_previous_callback_ns before a role's first callback.
    static constexpr int64_t k_no_callback = std::numeric_limits<int64_t>::min();

    struct Role {
        std::atomic<std::thread::id> m_thread{};
        std::atomic<uint64_t> m_underruns{0};
        std::atomic<uint64_t> m_overruns{0};
        // Atomic, though only one thread at a time writes each: the control thread before the
        // device starts, the audio thread while it runs.
        std::atomic<int64_t> m_late_after_ns{0};
        std::atomic<int64_t> m_previous_callback_ns{k_no_callback};
        std::atomic<uint64_t> m_late_callbacks{0};
    };
    static_assert(std::atomic<std::thread::id>::is_always_lock_free,
                  "count() runs on the audio thread: the thread ids must be lock-free");
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "count() runs on the audio thread: the counts must be lock-free");

    static constexpr size_t k_roles = 3;  // DeviceRole::Playback, Capture, Duplex

    Role& at(DeviceRole role) noexcept { return m_roles[static_cast<size_t>(role)]; }
    [[nodiscard]] const Role& at(DeviceRole role) const noexcept {
        return m_roles[static_cast<size_t>(role)];
    }

    std::array<Role, k_roles> m_roles{};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::audio_io
