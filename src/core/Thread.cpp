// SPDX-License-Identifier: Apache-2.0
//
// The priority mapping and the SCHED_FIFO / nice fallback were ported from anira's
// HighPriorityThread (anira-project/anira, Apache-2.0).

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Logger.h>
#include <tanh/core/threading/Thread.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <array>  // IWYU pragma: keep (Linux thread name)
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/kern_return.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <mach/message.h>
#include <mach/policy.h>
#include <mach/thread_act.h>
#include <mach/thread_info.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/qos.h>

#include <cstdint>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#endif

namespace thl::inline THL_ABI_NAMESPACE::core {

namespace {

constexpr const char* k_group = "thl.thread";

#if defined(_WIN32)

bool apply_priority(ThreadPriority priority, const RealtimeConstraint& /*realtime*/) noexcept {
    if (priority == ThreadPriority::Normal) { return true; }
    if (priority == ThreadPriority::Background) {
        if (SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != 0) {
            return true;
        }
        THL_LOG_WARNING(k_group, "background mode refused, error %lu", GetLastError());
        return false;
    }
    int native = THREAD_PRIORITY_NORMAL;
    switch (priority) {
        case ThreadPriority::Low: native = THREAD_PRIORITY_BELOW_NORMAL; break;
        case ThreadPriority::High: native = THREAD_PRIORITY_HIGHEST; break;
        case ThreadPriority::RealTime: native = THREAD_PRIORITY_TIME_CRITICAL; break;
        default: break;
    }
    if (SetThreadPriority(GetCurrentThread(), native) != 0) { return true; }
    THL_LOG_WARNING(k_group, "thread priority %d refused, error %lu", native, GetLastError());
    if (priority == ThreadPriority::RealTime) {
        // Degrade one step rather than run at normal priority.
        if (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0) { return false; }
    }
    return false;
}

bool apply_name(const char* name) noexcept {
    // SetThreadDescription needs a wide string; names are ASCII in practice.
    wchar_t wide[64] = {};
    std::size_t i = 0;
    for (; i < 63 && name[i] != '\0'; ++i) { wide[i] = static_cast<wchar_t>(name[i]); }
    return SUCCEEDED(SetThreadDescription(GetCurrentThread(), wide));
}

RealtimeState read_realtime_state() noexcept {
    return {};
}

#elif defined(__APPLE__)

// The kernel's limits on the time-constraint computation (XNU sched_rt.c: min_rt_quantum,
// max_rt_quantum); see RealtimeConstraint.
constexpr double k_min_computation_ms = 0.05;
constexpr double k_max_computation_ms = 50.0;

double ticks_per_ms() noexcept {
    mach_timebase_info_data_t timebase{};
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.numer == 0) { return 0.0; }
    return 1.0e6 * static_cast<double>(timebase.denom) / static_cast<double>(timebase.numer);
}

// Milliseconds to Mach absolute time; false when the value does not fit the 32-bit field.
bool to_ticks(double ms, double ticks_per_ms, uint32_t& ticks) noexcept {
    const double value = std::round(ms * ticks_per_ms);
    if (!(value >= 0.0) || value > static_cast<double>(UINT32_MAX)) { return false; }
    ticks = static_cast<uint32_t>(value);
    return true;
}

// The time-constraint policy on the calling thread. Values outside the kernel's ranges are
// refused here (never clamped), with the same warning as a refusal by the kernel.
bool apply_time_constraint(const RealtimeConstraint& realtime) noexcept {
    const double per_ms = ticks_per_ms();
    thread_time_constraint_policy_data_t policy{};
    const bool in_range = std::isfinite(realtime.m_period_ms) &&
                          std::isfinite(realtime.m_computation_ms) &&
                          std::isfinite(realtime.m_constraint_ms) && realtime.m_period_ms >= 0.0 &&
                          realtime.m_computation_ms >= k_min_computation_ms &&
                          realtime.m_computation_ms <= k_max_computation_ms &&
                          realtime.m_constraint_ms >= realtime.m_computation_ms && per_ms > 0.0 &&
                          to_ticks(realtime.m_period_ms, per_ms, policy.period) &&
                          to_ticks(realtime.m_computation_ms, per_ms, policy.computation) &&
                          to_ticks(realtime.m_constraint_ms, per_ms, policy.constraint);
    if (!in_range) {
        THL_LOG_WARNING(k_group,
                        "time-constraint policy (period %.3f ms, computation %.3f ms, "
                        "constraint %.3f ms) refused: needs 0.05 ms <= computation <= 50 ms, "
                        "constraint >= computation, period >= 0 — staying at QoS "
                        "user-interactive",
                        realtime.m_period_ms,
                        realtime.m_computation_ms,
                        realtime.m_constraint_ms);
        return false;
    }
    policy.preemptible = 1;  // ignored by the kernel
    // kern_return_t and boolean_t come from the per-architecture <mach/machine/...> headers
    // NOLINTNEXTLINE(misc-include-cleaner)
    const kern_return_t ret = thread_policy_set(pthread_mach_thread_np(pthread_self()),
                                                THREAD_TIME_CONSTRAINT_POLICY,
                                                reinterpret_cast<thread_policy_t>(&policy),
                                                THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (ret == KERN_SUCCESS) { return true; }
    THL_LOG_WARNING(k_group,
                    "time-constraint policy (period %.3f ms, computation %.3f ms, constraint "
                    "%.3f ms) refused, error %d — staying at QoS user-interactive",
                    realtime.m_period_ms,
                    realtime.m_computation_ms,
                    realtime.m_constraint_ms,
                    ret);
    return false;
}

bool apply_priority(ThreadPriority priority, const RealtimeConstraint& realtime) noexcept {
    if (priority == ThreadPriority::Normal) { return true; }
    qos_class_t qos = QOS_CLASS_DEFAULT;
    switch (priority) {
        case ThreadPriority::Background: qos = QOS_CLASS_BACKGROUND; break;
        case ThreadPriority::Low: qos = QOS_CLASS_UTILITY; break;
        case ThreadPriority::High: qos = QOS_CLASS_USER_INITIATED; break;
        case ThreadPriority::RealTime: qos = QOS_CLASS_USER_INTERACTIVE; break;
        default: break;
    }
    // The QoS class first, also for RealTime: it is what the thread keeps when the
    // time-constraint request below is refused (a refused request leaves it in place).
    const int ret = pthread_set_qos_class_self_np(qos, 0);
    if (ret != 0) {
        THL_LOG_WARNING(k_group, "QoS class %u refused, error %d", static_cast<unsigned>(qos), ret);
    }
    if (priority == ThreadPriority::RealTime && realtime.m_enabled) {
        return apply_time_constraint(realtime);
    }
    return ret == 0;
}

bool apply_name(const char* name) noexcept {
    return pthread_setname_np(name) == 0;
}

RealtimeState read_realtime_state() noexcept {
    RealtimeState state;
    const thread_act_t self = pthread_mach_thread_np(pthread_self());
    thread_time_constraint_policy_data_t policy{};
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    // NOLINTNEXTLINE(misc-include-cleaner) see apply_time_constraint
    boolean_t get_default = 0;
    if (thread_policy_get(self,
                          THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy),
                          &count,
                          &get_default) == KERN_SUCCESS &&
        get_default == 0) {
        // The thread has the policy: the values are its own, not the flavour's defaults.
        const double per_ms = ticks_per_ms();
        state.m_policy_set = true;
        if (per_ms > 0.0) {
            state.m_period_ms = static_cast<double>(policy.period) / per_ms;
            state.m_computation_ms = static_cast<double>(policy.computation) / per_ms;
            state.m_constraint_ms = static_cast<double>(policy.constraint) / per_ms;
        }
    }
    thread_basic_info_data_t info{};
    mach_msg_type_number_t info_count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(self, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &info_count) ==
        KERN_SUCCESS) {
        // POLICY_RR is what the kernel reports for a thread in the real-time band; a
        // fail-safe demotion turns it to POLICY_TIMESHARE while the policy above stays set.
        state.m_running_realtime = info.policy == POLICY_RR;
    }
    return state;
}

#elif defined(__linux__)

bool set_nice(int value) noexcept {
    // On Linux, who == 0 with PRIO_PROCESS addresses the calling thread.
    if (setpriority(PRIO_PROCESS, 0, value) == 0) { return true; }
    THL_LOG_WARNING(k_group, "nice %d refused, errno %d", value, errno);
    return false;
}

// A thread has the kernel's default timer slack of 50 µs, by which the kernel may delay the
// end of each of its timed sleeps and waits to batch wake-ups: a RealTime thread that did not
// get SCHED_FIFO would wake up to 50 µs late. 1 ns is the smallest slack (0 would restore the
// default). Per calling thread, unprivileged.
void set_minimal_timer_slack() noexcept {
    // PR_SET_TIMERSLACK comes from <linux/prctl.h>, which <sys/prctl.h> includes
    // NOLINTNEXTLINE(misc-include-cleaner)
    if (prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL) == 0) { return; }
    THL_LOG_WARNING(k_group, "timer slack of 1 ns refused, errno %d", errno);
}

bool apply_priority(ThreadPriority priority, const RealtimeConstraint& /*realtime*/) noexcept {
    switch (priority) {
        case ThreadPriority::Normal: return true;
        case ThreadPriority::Low: return set_nice(10);
        case ThreadPriority::High: return set_nice(-5);
        case ThreadPriority::Background: {
            // sched_param comes portably from <sched.h>, not the glibc-internal <bits/...>
            // NOLINTNEXTLINE(misc-include-cleaner)
            const sched_param params{};
            if (sched_setscheduler(0, SCHED_IDLE, &params) == 0) { return true; }
            THL_LOG_WARNING(k_group, "SCHED_IDLE refused, errno %d", errno);
            set_nice(19);
            return false;
        }
        case ThreadPriority::RealTime: {
            // Before the SCHED_FIFO request, so it holds on both paths. The fallback below
            // needs it for every timed sleep and wait. A granted SCHED_FIFO thread's sleeps
            // never had a slack, but before Linux 6.12 (ed4fb6d7ef68, backported to some
            // stable kernels) its futex timed waits (condition variables, semaphores) still
            // did; since then the switch to SCHED_FIFO sets the slack to 0, so this is harmless.
            set_minimal_timer_slack();
            // NOLINTNEXTLINE(misc-include-cleaner) see above
            sched_param params{};
            // PipeWire uses SCHED_FIFO 60 and the JUCE plugin host 55: stay below both.
            params.sched_priority = 50;
            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &params) == 0) { return true; }
            THL_LOG_WARNING(k_group,
                            "SCHED_FIFO %d refused (errno %d): give the user rtprio rights "
                            "(realtime/audio group) — falling back to nice -10",
                            params.sched_priority,
                            errno);
            set_nice(-10);
            return false;
        }
    }
    return false;
}

bool apply_name(const char* name) noexcept {
    std::array<char, 16> truncated{};
    std::strncpy(truncated.data(), name, truncated.size() - 1);
    return pthread_setname_np(pthread_self(), truncated.data()) == 0;
}

RealtimeState read_realtime_state() noexcept {
    return {};
}

#else  // Emscripten and anything else: no scheduling control.

bool apply_priority(ThreadPriority, const RealtimeConstraint&) noexcept {
    return false;
}
bool apply_name(const char*) noexcept {
    return false;
}
RealtimeState read_realtime_state() noexcept {
    return {};
}

#endif

}  // namespace

struct Thread::Impl {
    std::thread m_thread;
    std::atomic<bool> m_should_stop{false};
    std::atomic<bool> m_is_running{false};
};

Thread::Thread() : m_impl(std::make_unique<Impl>()) {}

Thread::~Thread() {
    request_stop();
    join();
}

bool Thread::start(const ThreadOptions& options, Body body) {
    if (m_impl->m_thread.joinable()) { return false; }
    m_impl->m_should_stop.store(false, std::memory_order_relaxed);
    m_impl->m_is_running.store(true, std::memory_order_release);
    try {
        const std::string name = options.m_name != nullptr ? options.m_name : "";
        const ThreadPriority priority = options.m_priority;
        const RealtimeConstraint realtime = options.m_realtime;
        // NOLINTNEXTLINE(bugprone-exception-escape) only the error log itself could throw
        m_impl->m_thread = std::thread([this, name, priority, realtime, body = std::move(body)]() {
            if (!name.empty()) { apply_name(name.c_str()); }
            apply_priority(priority, realtime);
            try {
                body(*this);
            } catch (const std::exception& e) {
                THL_LOG_ERROR(k_group, "thread body threw: %s", e.what());
            } catch (...) { THL_LOG_ERROR(k_group, "thread body threw a non-std exception"); }
            m_impl->m_is_running.store(false, std::memory_order_release);
        });
    } catch (const std::exception& e) {
        m_impl->m_is_running.store(false, std::memory_order_release);
        THL_LOG_ERROR(k_group, "could not create thread: %s", e.what());
        return false;
    }
    return true;
}

void Thread::request_stop() noexcept TANH_NONBLOCKING_FUNCTION {
    m_impl->m_should_stop.store(true, std::memory_order_release);
}

void Thread::join() {
    if (m_impl->m_thread.joinable()) { m_impl->m_thread.join(); }
}

void Thread::detach() {
    if (m_impl->m_thread.joinable()) { m_impl->m_thread.detach(); }
}

bool Thread::should_stop() const noexcept TANH_NONBLOCKING_FUNCTION {
    return m_impl->m_should_stop.load(std::memory_order_acquire);
}

bool Thread::is_running() const noexcept TANH_NONBLOCKING_FUNCTION {
    return m_impl->m_is_running.load(std::memory_order_acquire);
}

bool Thread::joinable() const noexcept {
    return m_impl->m_thread.joinable();
}

bool Thread::set_current_priority(ThreadPriority priority) noexcept {
    return apply_priority(priority, RealtimeConstraint{});
}

bool Thread::set_current_priority(ThreadPriority priority,
                                  const RealtimeConstraint& realtime) noexcept {
    return apply_priority(priority, realtime);
}

RealtimeState Thread::current_realtime_state() noexcept {
    return read_realtime_state();
}

bool Thread::set_current_name(const char* name) noexcept {
    return name != nullptr && apply_name(name);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::core
