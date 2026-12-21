// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>

#include <cstddef>
#include <functional>
#include <memory>

#include "tanh/core/Exports.h"
#include "tanh/utils/RealtimeSanitizer.h"

namespace thl::inline THL_ABI_NAMESPACE::core {

/// Scheduling class requested for a thread. A priority is a request, never a
/// requirement: the platform may deny it (e.g. SCHED_FIFO without rtprio rights),
/// in which case the thread runs at the closest class that was granted and the
/// failure is logged once under the `thl.thread` group.
///
/// | | Windows | Linux / Android | macOS / iOS |
/// |---|---|---|---|
/// | Background | THREAD_MODE_BACKGROUND | SCHED_IDLE | QOS_CLASS_BACKGROUND |
/// | Low | BELOW_NORMAL | nice +10 | QOS_CLASS_UTILITY |
/// | Normal | (unchanged) | (unchanged) | (unchanged) |
/// | High | HIGHEST | nice -5 | QOS_CLASS_USER_INITIATED |
/// | RealTime | TIME_CRITICAL | 1 ns slack, SCHED_FIFO 50, else nice -10 | time constraint |
///
/// On Linux and Android, a RealTime thread gets a 1 ns timer slack (`PR_SET_TIMERSLACK`)
/// before it asks for SCHED_FIFO, and falls back to nice -10 when SCHED_FIFO is refused (no
/// rtprio rights: CI runners, many desktops). A thread has the kernel's default slack of
/// 50 µs, by which the kernel may end each of its timed sleeps and waits late to batch
/// wake-ups; at 1 ns it adds no such delay. The fallback needs it for every timed sleep and
/// wait. A SCHED_FIFO thread's sleeps never had a slack, but before Linux 6.12 its futex timed
/// waits (condition variables, semaphores) did; from 6.12 on, the switch to SCHED_FIFO sets
/// the slack to 0.
///
/// On macOS and iOS, RealTime asks for the Mach time-constraint policy
/// (RealtimeConstraint, ThreadOptions::m_realtime) and runs at QOS_CLASS_USER_INTERACTIVE
/// when that is refused or switched off.
enum class ThreadPriority { Background, Low, Normal, High, RealTime };

/// The Mach time-constraint policy a ThreadPriority::RealTime thread asks for on
/// macOS and iOS (`thread_policy_set`, `THREAD_TIME_CONSTRAINT_POLICY`). It puts the
/// thread in the kernel's real-time band, above every QoS class; it is the policy
/// Core Audio's I/O threads run under and the one a thread needs before it may join
/// an audio workgroup. Read only for RealTime and only on Apple platforms; Windows,
/// Linux and Android ignore it.
///
/// The thread first takes QOS_CLASS_USER_INTERACTIVE, then asks for this policy. If
/// the request is refused (by the kernel, or here because a value is out of range)
/// the thread keeps QOS_CLASS_USER_INTERACTIVE, the failure is logged once under
/// `thl.thread`, and start() still runs the body. A granted policy replaces the QoS
/// class: qos_class_self() then reads QOS_CLASS_UNSPECIFIED, and a later QoS request
/// on that thread is refused by the system.
///
/// The three values are milliseconds, converted to Mach absolute time with
/// `mach_timebase_info`:
/// - `m_computation_ms`: the CPU time the thread needs per wake-up. The kernel uses it
///   as the thread's real-time quantum: past it the thread may be preempted by
///   another real-time thread. The kernel raises it to half the constraint (at most
///   50 ms) when it is lower, so current_realtime_state() can read back more than
///   was asked for.
/// - `m_constraint_ms`: the deadline, the longest real time from wake-up to the end
///   of the computation.
/// - `m_period_ms`: the nominal time between wake-ups; 0 means aperiodic.
///
/// Accepted ranges, from the XNU sources (`osfmk/kern/sched_rt.c`, `thread_policy.c`)
/// and checked on macOS 26.6 (M3 Max): 0.05 ms <= computation <= 50 ms and
/// constraint >= computation; the kernel refuses anything else with
/// KERN_INVALID_ARGUMENT (constraints of 100 and 1000 ms were accepted; a period
/// shorter than the constraint was accepted). Values outside these ranges, values that
/// are not finite, a negative period and values that do not fit the kernel's 32-bit
/// fields are **refused here, never clamped**: the thread falls back as above and the
/// warning names the values. Clamping would hand the thread a policy nobody asked for.
///
/// Defaults, for a caller that says only RealTime and knows nothing of the work:
/// - constraint 10 ms: JUCE's default deadline for a realtime thread with no options
///   (`juce_Threads_mac.mm`: 10 ms when no processing time or period is given). Ten
///   milliseconds is a hop of 480 samples at 48 kHz, and longer than the deadline of an
///   audio I/O thread at host buffers up to about 480 samples, so the default does not
///   claim more urgency than a host's audio thread at common buffer sizes.
/// - computation 5 ms, half the constraint: the value the kernel would raise any
///   smaller request to, so the read-back equals the request (JUCE passes 10 ms for
///   both).
/// - period 0 (aperiodic): tanh-lib does not know the thread's cadence, and a worker
///   that serves several streams has none.
///
/// **The kernel's fail-safe.** A real-time thread must block regularly. One that runs
/// without blocking for about one second (100 scheduler quanta of 10 ms; system calls
/// that do not block do not count) is demoted to the timeshare band at priority 0 and
/// promoted back about two seconds later (XNU `sched_prim.c`, `MAX_UNSAFE_RT_QUANTA`,
/// `SAFE_RT_MULTIPLIER`; seen here after 1.0 to 1.25 s of spinning). A spin-wait, a
/// polling loop or a yield loop must therefore never run on a RealTime thread: wait by
/// blocking (a semaphore, a condition variable), and keep any spin phase short and
/// followed by a block. thread_policy_get still reports the policy while the thread
/// is demoted; RealtimeState::m_running_realtime is what shows it.
struct RealtimeConstraint {
    /// False: RealTime is QOS_CLASS_USER_INTERACTIVE only, as before this option existed.
    bool m_enabled = true;
    double m_period_ms = 0.0;
    double m_computation_ms = 5.0;
    double m_constraint_ms = 10.0;
};

/// What a thread runs under, read by Thread::current_realtime_state() for tests and
/// diagnostics.
struct RealtimeState {
    /// The time-constraint policy is the thread's policy (thread_policy_get). Stays true
    /// while the kernel's fail-safe has demoted the thread.
    bool m_policy_set = false;
    /// The thread is scheduled in the real-time band right now (thread_info reports
    /// POLICY_RR). False while the fail-safe has demoted it.
    bool m_running_realtime = false;
    /// The policy as the kernel holds it, in milliseconds (computation as raised by
    /// the kernel). Zero when m_policy_set is false.
    double m_period_ms = 0.0;
    double m_computation_ms = 0.0;
    double m_constraint_ms = 0.0;
};

/// Options for Thread::start().
struct ThreadOptions {
    ThreadPriority m_priority = ThreadPriority::Normal;
    /// Thread name as shown by debuggers and profilers (truncated to the platform
    /// limit, 15 characters on Linux). nullptr leaves the default.
    const char* m_name = nullptr;
    /// The time-constraint policy of a RealTime thread on Apple platforms.
    RealtimeConstraint m_realtime{};
};

/// @brief A joinable OS thread with a requested scheduling class and a stop flag.
///
/// Composition, not inheritance: the body is a callable that polls
/// `should_stop()` and returns. `start()` applies the priority and name on the
/// new thread before running the body; the destructor requests a stop and
/// joins. Not real-time safe except where noted.
///
/// ```cpp
/// thl::core::Thread worker;
/// worker.start({ThreadPriority::Low, "drain"}, [](const thl::core::Thread& self) {
///     while (!self.should_stop()) { work(); }
/// });
/// ```
class TANH_API Thread {
public:
    using Body = std::function<void(const Thread&)>;

    Thread();
    ~Thread();  ///< request_stop() + join().

    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    Thread(Thread&&) = delete;
    Thread& operator=(Thread&&) = delete;

    /// Start the thread. Returns false (and does nothing) if it is already
    /// running or the OS refused to create a thread.
    bool start(const ThreadOptions& options, Body body);

    /// Ask the body to return. Real-time safe (one atomic store).
    void request_stop() noexcept TANH_NONBLOCKING_FUNCTION;

    /// Wait for the body to return. Safe to call when not running.
    void join();

    /// Give up ownership of the OS thread without waiting for it. For the one
    /// case join() cannot serve: tearing the Thread down from its own body.
    void detach();

    /// True after request_stop() (or ~Thread). Real-time safe.
    [[nodiscard]] bool should_stop() const noexcept TANH_NONBLOCKING_FUNCTION;

    /// True from start() until the body has returned. Real-time safe.
    [[nodiscard]] bool is_running() const noexcept TANH_NONBLOCKING_FUNCTION;

    /// True while the OS thread exists (started and not yet joined).
    [[nodiscard]] bool joinable() const noexcept;

    /// Apply a scheduling class to the calling thread (one we did not create:
    /// a host's audio thread, a benchmark's main thread). Returns whether the
    /// request was granted as asked.
    static bool set_current_priority(ThreadPriority priority) noexcept;

    /// As above, with the time-constraint policy a RealTime request asks for on Apple
    /// platforms (RealtimeConstraint). For RealTime there, true only when the policy
    /// was granted.
    static bool set_current_priority(ThreadPriority priority,
                                     const RealtimeConstraint& realtime) noexcept;

    /// The scheduling the calling thread runs under (Apple platforms; elsewhere every
    /// field is false or zero). Not real-time safe in the strict sense: two Mach calls
    /// that neither block nor allocate. For tests and diagnostics.
    [[nodiscard]] static RealtimeState current_realtime_state() noexcept;

    /// Name the calling thread for debuggers and profilers.
    static bool set_current_name(const char* name) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::core
