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
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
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

// The ranges ThreadPolicy's fields take; checked on every OS (check_policy).
constexpr int k_min_fifo_priority = 1;
constexpr int k_max_fifo_priority = 99;
constexpr int k_min_nice = -20;
constexpr int k_max_nice = 19;
constexpr int k_min_relative_priority = -15;  // QOS_MIN_RELATIVE_PRIORITY

bool is_level(ThreadPriority priority) noexcept {
    const auto value = static_cast<int>(priority);
    return value >= static_cast<int>(ThreadPriority::Background) &&
           value <= static_cast<int>(ThreadPriority::RealTime);
}

// The whole policy, checked before anything is applied: a value out of its range, or a field
// set that the level does not read, refuses the request. One Warning per fault.
bool check_policy(const ThreadPolicy& policy) noexcept {
    const ThreadPriority level = policy.m_priority;
    if (!is_level(level)) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: ThreadPriority %d is not a level; the thread "
                        "keeps its scheduling",
                        static_cast<int>(level));
        return false;
    }
    const char* name = to_string(level);
    bool valid = true;
    const int fifo = policy.m_linux.m_fifo_priority;
    if (fifo != 0 && level != ThreadPriority::RealTime) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: m_linux.m_fifo_priority %d is read by RealTime "
                        "only, the level is %s; the thread keeps its scheduling",
                        fifo,
                        name);
        valid = false;
    } else if (fifo != 0 && (fifo < k_min_fifo_priority || fifo > k_max_fifo_priority)) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: m_linux.m_fifo_priority %d is outside 1 to 99 "
                        "(0 for the default, %d); the thread keeps its scheduling",
                        fifo,
                        LinuxThreadPolicy::k_default_fifo_priority);
        valid = false;
    }
    if (const std::optional<int> nice = policy.m_linux.m_nice) {
        if (level == ThreadPriority::Background) {
            THL_LOG_WARNING(k_group,
                            "thread policy refused: m_linux.m_nice %d is not read by Background; "
                            "the thread keeps its scheduling",
                            *nice);
            valid = false;
        } else if (*nice < k_min_nice || *nice > k_max_nice) {
            THL_LOG_WARNING(k_group,
                            "thread policy refused: m_linux.m_nice %d is outside -20 to 19; the "
                            "thread keeps its scheduling",
                            *nice);
            valid = false;
        }
    }
    const int relative = policy.m_apple.m_relative_priority;
    if (relative != 0 && level == ThreadPriority::RealTime) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: m_apple.m_relative_priority %d is not read by "
                        "RealTime; the thread keeps its scheduling",
                        relative);
        valid = false;
    } else if (relative < k_min_relative_priority || relative > 0) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: m_apple.m_relative_priority %d is outside -15 to "
                        "0; the thread keeps its scheduling",
                        relative);
        valid = false;
    }
    if (level != ThreadPriority::RealTime &&
        !(policy.m_apple.m_time_constraint == RealtimeConstraint{})) {
        THL_LOG_WARNING(k_group,
                        "thread policy refused: m_apple.m_time_constraint is read by RealTime "
                        "only, the level is %s; the thread keeps its scheduling",
                        name);
        valid = false;
    }
    return valid;
}

#if defined(_WIN32)

// Whether this library put the calling thread into background mode: Windows has no call that
// reads it back, and THREAD_MODE_BACKGROUND_END fails on a thread that is not in it.
bool& background_mode() noexcept {
    static thread_local bool on = false;
    return on;
}

int native_priority(ThreadPriority priority) noexcept {
    switch (priority) {
        case ThreadPriority::RealTime: return THREAD_PRIORITY_TIME_CRITICAL;
        case ThreadPriority::VeryHigh: return THREAD_PRIORITY_HIGHEST;
        case ThreadPriority::High: return THREAD_PRIORITY_ABOVE_NORMAL;
        case ThreadPriority::Low: return THREAD_PRIORITY_BELOW_NORMAL;
        case ThreadPriority::Normal:
        case ThreadPriority::Background: break;
    }
    return THREAD_PRIORITY_NORMAL;
}

bool apply_policy(const ThreadPolicy& policy) noexcept {
    const ThreadPriority priority = policy.m_priority;
    if (priority == ThreadPriority::Background) {
        if (background_mode()) { return true; }
        if (SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != 0) {
            background_mode() = true;
            return true;
        }
        THL_LOG_WARNING(k_group, "background mode refused, error %lu", GetLastError());
        return false;
    }
    if (background_mode()) {
        if (SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END) == 0) {
            THL_LOG_WARNING(k_group, "leaving background mode refused, error %lu", GetLastError());
            return false;
        }
        background_mode() = false;
    }
    const int native = native_priority(priority);
    if (SetThreadPriority(GetCurrentThread(), native) != 0) { return true; }
    const DWORD error = GetLastError();
    if (priority != ThreadPriority::RealTime) {
        THL_LOG_WARNING(k_group, "thread priority %d refused, error %lu", native, error);
        return false;
    }
    // The one fallback: VeryHigh.
    const bool fallback = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0;
    THL_LOG_WARNING(k_group,
                    "TIME_CRITICAL refused, error %lu: %s",
                    error,
                    fallback ? "running at VeryHigh (HIGHEST)"
                             : "HIGHEST refused too, the thread keeps its priority");
    return false;
}

bool apply_name(const char* name) noexcept {
    // SetThreadDescription needs a wide string; names are ASCII in practice.
    wchar_t wide[64] = {};
    std::size_t i = 0;
    for (; i < 63 && name[i] != '\0'; ++i) { wide[i] = static_cast<wchar_t>(name[i]); }
    return SUCCEEDED(SetThreadDescription(GetCurrentThread(), wide));
}

ThreadState read_state() noexcept {
    ThreadState state;
    if (background_mode()) {
        state.m_priority = ThreadPriority::Background;
        return state;
    }
    const int native = GetThreadPriority(GetCurrentThread());
    if (native == THREAD_PRIORITY_ERROR_RETURN) { return state; }
    if (native >= THREAD_PRIORITY_TIME_CRITICAL) {
        state.m_priority = ThreadPriority::RealTime;
    } else if (native >= THREAD_PRIORITY_HIGHEST) {
        state.m_priority = ThreadPriority::VeryHigh;
    } else if (native >= THREAD_PRIORITY_ABOVE_NORMAL) {
        state.m_priority = ThreadPriority::High;
    } else if (native >= THREAD_PRIORITY_NORMAL) {
        state.m_priority = ThreadPriority::Normal;
    } else if (native >= THREAD_PRIORITY_BELOW_NORMAL) {
        state.m_priority = ThreadPriority::Low;
    } else {
        state.m_priority = ThreadPriority::Background;
    }
    return state;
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
                        "constraint >= computation, period >= 0 — running at VeryHigh (QoS "
                        "user-interactive)",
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
                    "%.3f ms) refused, error %d — running at VeryHigh (QoS user-interactive)",
                    realtime.m_period_ms,
                    realtime.m_computation_ms,
                    realtime.m_constraint_ms,
                    ret);
    return false;
}

qos_class_t qos_class_of(ThreadPriority priority) noexcept {
    switch (priority) {
        case ThreadPriority::Background: return QOS_CLASS_BACKGROUND;
        case ThreadPriority::Low: return QOS_CLASS_UTILITY;
        case ThreadPriority::High: return QOS_CLASS_USER_INITIATED;
        case ThreadPriority::VeryHigh:
        case ThreadPriority::RealTime: return QOS_CLASS_USER_INTERACTIVE;
        case ThreadPriority::Normal: break;
    }
    return QOS_CLASS_DEFAULT;
}

bool apply_policy(const ThreadPolicy& policy) noexcept {
    const ThreadPriority priority = policy.m_priority;
    const qos_class_t qos = qos_class_of(priority);
    // RealTime reads no relative priority (check_policy): its QoS class is the fallback's.
    const int relative =
        priority == ThreadPriority::RealTime ? 0 : policy.m_apple.m_relative_priority;
    // The QoS class first, also for RealTime: it is what the thread keeps when the
    // time-constraint request below is refused (a refused request leaves it in place).
    const int ret = pthread_set_qos_class_self_np(qos, relative);
    if (ret != 0) {
        THL_LOG_WARNING(k_group,
                        "QoS class %u (relative priority %d) refused, error %d",
                        static_cast<unsigned>(qos),
                        relative,
                        ret);
    }
    if (priority == ThreadPriority::RealTime) {
        return apply_time_constraint(policy.m_apple.m_time_constraint);
    }
    return ret == 0;
}

bool apply_name(const char* name) noexcept {
    return pthread_setname_np(name) == 0;
}

ThreadPriority level_of_qos_class(qos_class_t qos) noexcept {
    switch (qos) {
        case QOS_CLASS_USER_INTERACTIVE: return ThreadPriority::VeryHigh;
        case QOS_CLASS_USER_INITIATED: return ThreadPriority::High;
        case QOS_CLASS_UTILITY: return ThreadPriority::Low;
        case QOS_CLASS_BACKGROUND:
        case QOS_CLASS_MAINTENANCE: return ThreadPriority::Background;
        default: break;
    }
    return ThreadPriority::Normal;
}

ThreadState read_state() noexcept {
    ThreadState state;
    AppleThreadState& apple = state.m_apple;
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
        apple.m_time_constraint_set = true;
        if (per_ms > 0.0) {
            apple.m_time_constraint.m_period_ms = static_cast<double>(policy.period) / per_ms;
            apple.m_time_constraint.m_computation_ms =
                static_cast<double>(policy.computation) / per_ms;
            apple.m_time_constraint.m_constraint_ms =
                static_cast<double>(policy.constraint) / per_ms;
        }
    }
    thread_basic_info_data_t info{};
    mach_msg_type_number_t info_count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(self, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &info_count) ==
        KERN_SUCCESS) {
        // POLICY_RR is what the kernel reports for a thread in the real-time band; a
        // fail-safe demotion turns it to POLICY_TIMESHARE while the policy above stays set.
        apple.m_running_realtime = info.policy == POLICY_RR;
    }
    qos_class_t qos = QOS_CLASS_UNSPECIFIED;
    int relative = 0;
    if (pthread_get_qos_class_np(pthread_self(), &qos, &relative) == 0) {
        apple.m_qos_class = static_cast<unsigned>(qos);
        apple.m_relative_priority = relative;
    }
    state.m_priority =
        apple.m_time_constraint_set ? ThreadPriority::RealTime : level_of_qos_class(qos);
    return state;
}

#elif defined(__linux__)

// The nice value of each level that runs SCHED_OTHER (ThreadPriority's table).
constexpr int k_very_high_nice = -10;
constexpr int k_high_nice = -5;
constexpr int k_low_nice = 10;
constexpr int k_background_fallback_nice = 19;

bool set_nice(int value) noexcept {
    // On Linux, who == 0 with PRIO_PROCESS addresses the calling thread.
    if (setpriority(PRIO_PROCESS, 0, value) == 0) { return true; }
    THL_LOG_WARNING(k_group, "nice %d refused, errno %d", value, errno);
    return false;
}

// SCHED_OTHER at `nice`. The policy is set too, not assumed: a thread created from a SCHED_FIFO
// or SCHED_IDLE thread inherits that policy.
bool set_fair(int nice) noexcept {
    // sched_param comes portably from <sched.h>, not the glibc-internal <bits/...>
    // NOLINTNEXTLINE(misc-include-cleaner)
    const sched_param params{};
    const int error = pthread_setschedparam(pthread_self(), SCHED_OTHER, &params);
    if (error != 0) {
        THL_LOG_WARNING(k_group, "SCHED_OTHER refused, error %d", error);
        return false;
    }
    return set_nice(nice);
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

bool apply_policy(const ThreadPolicy& policy) noexcept {
    const std::optional<int> nice = policy.m_linux.m_nice;
    switch (policy.m_priority) {
        case ThreadPriority::Low: return set_fair(nice.value_or(k_low_nice));
        case ThreadPriority::Normal: return set_fair(nice.value_or(0));
        case ThreadPriority::High: return set_fair(nice.value_or(k_high_nice));
        case ThreadPriority::VeryHigh: return set_fair(nice.value_or(k_very_high_nice));
        case ThreadPriority::Background: {
            // NOLINTNEXTLINE(misc-include-cleaner) see set_fair
            const sched_param params{};
            const int error = pthread_setschedparam(pthread_self(), SCHED_IDLE, &params);
            if (error == 0) { return true; }
            THL_LOG_WARNING(k_group, "SCHED_IDLE refused, error %d", error);
            set_fair(k_background_fallback_nice);
            return false;
        }
        case ThreadPriority::RealTime: {
            // Before the SCHED_FIFO request, so it holds on both paths. The fallback below
            // needs it for every timed sleep and wait. A granted SCHED_FIFO thread's sleeps
            // never had a slack, but before Linux 6.12 (ed4fb6d7ef68, backported to some
            // stable kernels) its futex timed waits (condition variables, semaphores) still
            // did; since then the switch to SCHED_FIFO sets the slack to 0, so this is harmless.
            set_minimal_timer_slack();
            // NOLINTNEXTLINE(misc-include-cleaner) see set_fair
            sched_param params{};
            // 4 by default: below JACK2's clients (5) and every host audio thread that runs
            // real-time, above every thread that does not (LinuxThreadPolicy).
            params.sched_priority = policy.m_linux.m_fifo_priority != 0
                                        ? policy.m_linux.m_fifo_priority
                                        : LinuxThreadPolicy::k_default_fifo_priority;
            const int error = pthread_setschedparam(pthread_self(), SCHED_FIFO, &params);
            if (error == 0) { return true; }
            // The one fallback: VeryHigh.
            const int fallback = nice.value_or(k_very_high_nice);
            THL_LOG_WARNING(k_group,
                            "SCHED_FIFO %d refused (error %d): give the user rtprio rights "
                            "(realtime/audio group) — running at VeryHigh, nice %d",
                            params.sched_priority,
                            error,
                            fallback);
            set_fair(fallback);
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

// The level a thread that runs neither SCHED_FIFO / SCHED_RR nor SCHED_IDLE reads back, by its
// nice (ThreadState).
ThreadPriority level_of_nice(int nice) noexcept {
    if (nice <= k_very_high_nice) { return ThreadPriority::VeryHigh; }
    if (nice < 0) { return ThreadPriority::High; }
    if (nice == 0) { return ThreadPriority::Normal; }
    if (nice < k_background_fallback_nice) { return ThreadPriority::Low; }
    return ThreadPriority::Background;
}

// Read from the kernel (pid 0: the calling thread), not with pthread_getschedparam(): glibc
// answers that from the values its own pthread calls cached, which a change made any other way
// (sched_setscheduler(), chrt, another library) leaves stale.
ThreadState read_state() noexcept {
    ThreadState state;
    LinuxThreadState& linux_state = state.m_linux;
    int policy = sched_getscheduler(0);
    if (policy < 0) { policy = SCHED_OTHER; }
#if defined(SCHED_RESET_ON_FORK)
    policy &= ~SCHED_RESET_ON_FORK;  // the kernel ORs the flag into the policy it reports
#endif
    linux_state.m_policy = policy;
    // NOLINTNEXTLINE(misc-include-cleaner) see set_fair
    sched_param params{};
    if ((policy == SCHED_FIFO || policy == SCHED_RR) && sched_getparam(0, &params) == 0) {
        linux_state.m_fifo_priority = params.sched_priority;
    }
    errno = 0;
    const int nice = getpriority(PRIO_PROCESS, 0);
    if (errno == 0) { linux_state.m_nice = nice; }
    if (policy == SCHED_FIFO || policy == SCHED_RR) {
        state.m_priority = ThreadPriority::RealTime;
    } else if (policy == SCHED_IDLE) {
        state.m_priority = ThreadPriority::Background;
    } else {
        state.m_priority = level_of_nice(linux_state.m_nice);
    }
    return state;
}

#else  // Emscripten and anything else: no scheduling control.

bool apply_policy(const ThreadPolicy&) noexcept {
    return false;
}
bool apply_name(const char*) noexcept {
    return false;
}
ThreadState read_state() noexcept {
    return {};
}

#endif

// "%g" of a millisecond value, for to_string().
std::string milliseconds(double value) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%g", value);
    return text.data();
}

std::string constraint_text(const RealtimeConstraint& constraint) {
    return "computation " + milliseconds(constraint.m_computation_ms) + " ms, constraint " +
           milliseconds(constraint.m_constraint_ms) + " ms, period " +
           milliseconds(constraint.m_period_ms) + " ms";
}

}  // namespace

const char* to_string(ThreadPriority priority) noexcept {
    switch (priority) {
        case ThreadPriority::Background: return "Background";
        case ThreadPriority::Low: return "Low";
        case ThreadPriority::Normal: return "Normal";
        case ThreadPriority::High: return "High";
        case ThreadPriority::VeryHigh: return "VeryHigh";
        case ThreadPriority::RealTime: return "RealTime";
    }
    return "unknown";
}

std::string to_string(const ThreadPolicy& policy) {
    std::string linux_text;
    const auto add = [](std::string& text, const std::string& field) {
        text += text.empty() ? field : ", " + field;
    };
    if (policy.m_linux.m_fifo_priority != 0) {
        add(linux_text, "SCHED_FIFO " + std::to_string(policy.m_linux.m_fifo_priority));
    }
    if (policy.m_linux.m_nice) {
        add(linux_text, "nice " + std::to_string(*policy.m_linux.m_nice));
    }
    std::string apple_text;
    if (!(policy.m_apple.m_time_constraint == RealtimeConstraint{})) {
        add(apple_text, constraint_text(policy.m_apple.m_time_constraint));
    }
    if (policy.m_apple.m_relative_priority != 0) {
        add(apple_text, "relative priority " + std::to_string(policy.m_apple.m_relative_priority));
    }
    std::string text = to_string(policy.m_priority);
    if (linux_text.empty() && apple_text.empty()) { return text; }
    text += " (";
    if (!linux_text.empty()) { text += "Linux: " + linux_text; }
    if (!linux_text.empty() && !apple_text.empty()) { text += "; "; }
    if (!apple_text.empty()) { text += "Apple: " + apple_text; }
    return text + ")";
}

std::string to_string(const ThreadState& state) {
    std::string text = to_string(state.m_priority);
#if defined(__APPLE__)
    const AppleThreadState& apple = state.m_apple;
    if (apple.m_time_constraint_set) {
        text += " (time constraint: " + constraint_text(apple.m_time_constraint);
        if (!apple.m_running_realtime) { text += ", demoted by the fail-safe"; }
        return text + ")";
    }
    const char* qos = "unspecified";
    switch (static_cast<qos_class_t>(apple.m_qos_class)) {
        case QOS_CLASS_USER_INTERACTIVE: qos = "user-interactive"; break;
        case QOS_CLASS_USER_INITIATED: qos = "user-initiated"; break;
        case QOS_CLASS_DEFAULT: qos = "default"; break;
        case QOS_CLASS_UTILITY: qos = "utility"; break;
        case QOS_CLASS_BACKGROUND: qos = "background"; break;
        case QOS_CLASS_MAINTENANCE: qos = "maintenance"; break;
        default: break;
    }
    return text + " (QoS " + qos + ", relative priority " +
           std::to_string(apple.m_relative_priority) + ")";
#elif defined(__linux__)
    const LinuxThreadState& linux_state = state.m_linux;
    switch (linux_state.m_policy) {
        case SCHED_FIFO:
            return text + " (SCHED_FIFO " + std::to_string(linux_state.m_fifo_priority) + ")";
        case SCHED_RR:
            return text + " (SCHED_RR " + std::to_string(linux_state.m_fifo_priority) + ")";
        case SCHED_IDLE: return text + " (SCHED_IDLE)";
        case SCHED_BATCH:
            return text + " (SCHED_BATCH, nice " + std::to_string(linux_state.m_nice) + ")";
        default: break;
    }
    return text + " (SCHED_OTHER, nice " + std::to_string(linux_state.m_nice) + ")";
#else
    return text;
#endif
}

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
        const ThreadPolicy policy = options.m_policy;
        // NOLINTNEXTLINE(bugprone-exception-escape) only the error log itself could throw
        m_impl->m_thread = std::thread([this, name, policy, body = std::move(body)]() {
            if (!name.empty()) { apply_name(name.c_str()); }
            set_current_policy(policy);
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

bool Thread::set_current_policy(const ThreadPolicy& policy) noexcept {
    return check_policy(policy) && apply_policy(policy);
}

ThreadState Thread::current_state() noexcept {
    return read_state();
}

bool Thread::set_current_name(const char* name) noexcept {
    return name != nullptr && apply_name(name);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::core
