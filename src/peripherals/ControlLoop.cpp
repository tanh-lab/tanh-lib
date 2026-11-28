#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Clock.h>
#include <tanh/peripherals/ControlLoop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

namespace {

constexpr int64_t k_min_period_ns = 1000;
// The longest single sleep: how late run() can notice a stop requested between ticks.
constexpr int64_t k_stop_check_ns = 10'000'000;

int64_t clamp_period(std::chrono::nanoseconds period) {
    return std::max<int64_t>(period.count(), k_min_period_ns);
}

}  // namespace

ControlLoop::ControlLoop(std::chrono::nanoseconds period) : m_period_ns(clamp_period(period)) {}

void ControlLoop::set_period(std::chrono::nanoseconds period) {
    m_period_ns.store(clamp_period(period), std::memory_order_relaxed);
}

void ControlLoop::run(const std::function<void(double now_s)>& tick) {
    int64_t deadline_ns = core::uptime_ns();
    while (!stop_requested()) {
        tick(static_cast<double>(core::uptime_ns()) * 1e-9);
        if (stop_requested()) { break; }

        const int64_t period_ns = m_period_ns.load(std::memory_order_relaxed);
        deadline_ns += period_ns;
        int64_t now_ns = core::uptime_ns();
        if (now_ns >= deadline_ns) {
            // The tick ran past the next deadline: skip every deadline that has passed.
            const int64_t missed = (now_ns - deadline_ns) / period_ns + 1;
            deadline_ns += missed * period_ns;
            m_overruns.fetch_add(static_cast<uint64_t>(missed), std::memory_order_relaxed);
        }

        // Sleep in slices, so that a stop requested from a signal handler (which cannot wake
        // us) ends a long period early.
        while (!stop_requested() && now_ns < deadline_ns) {
            std::this_thread::sleep_for(
                std::chrono::nanoseconds(std::min(deadline_ns - now_ns, k_stop_check_ns)));
            now_ns = core::uptime_ns();
        }
    }
}

void ControlLoop::request_stop() noexcept {
    m_stop.store(true, std::memory_order_release);
}

bool ControlLoop::stop_requested() const noexcept {
    return m_stop.load(std::memory_order_acquire);
}

uint64_t ControlLoop::overruns() const noexcept {
    return m_overruns.load(std::memory_order_relaxed);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
