// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>

namespace thl::inline THL_ABI_NAMESPACE::core {

/// A fixed-rate loop for control code (reading sensors, running a state machine) on the
/// calling thread.
///
/// Ticks fall on a grid of absolute deadlines, so the rate does not drift with the tick's own
/// duration or the scheduler's wake-up latency. A tick that runs past the next deadline is not
/// made up: the deadlines it missed are skipped and counted in overruns(), and the next tick
/// starts on the grid again.
///
/// Sleeping is as precise as the platform's timer: well under a millisecond on Linux and
/// macOS when the machine is idle. On a loaded one a wake-up can come several periods late,
/// and the deadlines it misses are skipped and counted as a slow tick's are. On Windows, run()
/// waits on a high-resolution waitable timer (Windows 10 1803 and later, about 0.5 ms) instead
/// of the 15.6 ms default system timer, without changing the system-wide timer resolution;
/// older Windows falls back to that default timer.
class TANH_API ControlLoop {
public:
    /// @p period is at least 1 µs.
    explicit ControlLoop(std::chrono::nanoseconds period);

    ControlLoop(const ControlLoop&) = delete;
    ControlLoop& operator=(const ControlLoop&) = delete;
    ControlLoop(ControlLoop&&) = delete;
    ControlLoop& operator=(ControlLoop&&) = delete;

    /// Changes the period from the next tick on; from any thread. At least 1 µs.
    void set_period(std::chrono::nanoseconds period);

    /// The period the next deadline is set with. From any thread.
    [[nodiscard]] std::chrono::nanoseconds period() const noexcept {
        return std::chrono::nanoseconds(m_period_ns.load(std::memory_order_relaxed));
    }

    /// Calls @p tick every period until request_stop(); the first tick at once. @p now_s is
    /// thl::core::uptime_ns() in seconds when the tick starts. Returns after the tick in which
    /// the stop was requested, or within 10 ms of a request between ticks. An exception thrown
    /// by @p tick leaves run() as it is.
    void run(const std::function<void(double now_s)>& tick);

    /// Ends run(). Async-signal-safe (one lock-free atomic store): call it from a SIGINT /
    /// SIGTERM handler. A stop requested before run() makes run() return without a tick.
    void request_stop() noexcept;

    /// True once request_stop() was called. From any thread, async-signal-safe.
    [[nodiscard]] bool stop_requested() const noexcept;

    /// Deadlines skipped because a tick ran past them, since construction.
    [[nodiscard]] uint64_t overruns() const noexcept;

private:
    std::atomic<int64_t> m_period_ns;
    std::atomic<bool> m_stop{false};
    std::atomic<uint64_t> m_overruns{0};

    static_assert(std::atomic<bool>::is_always_lock_free,
                  "request_stop() must be a lock-free store to be async-signal-safe");
};

}  // namespace thl::inline THL_ABI_NAMESPACE::core
