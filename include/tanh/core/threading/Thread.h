// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "tanh/core/Exports.h"
#include "tanh/utils/RealtimeSanitizer.h"

namespace thl::inline THL_ABI_NAMESPACE::core {

/// The portable level of a ThreadPolicy, from the least to the most urgent. A level is a
/// request, never a requirement: the platform may refuse it (SCHED_FIFO without rtprio rights,
/// a lower nice without the rights to it); the refusal is logged as a Warning under the
/// `thl.thread` group, and Thread::current_state() reads back what the thread got.
///
/// | | Linux / Android | macOS / iOS | Windows |
/// |---|---|---|---|
/// | RealTime | 1 ns timer slack, SCHED_FIFO 4 | time-constraint policy | TIME_CRITICAL |
/// | VeryHigh | SCHED_OTHER, nice -10 | QOS_CLASS_USER_INTERACTIVE | HIGHEST |
/// | High | SCHED_OTHER, nice -5 | QOS_CLASS_USER_INITIATED | ABOVE_NORMAL |
/// | Normal | SCHED_OTHER, nice 0 | QOS_CLASS_DEFAULT | NORMAL |
/// | Low | SCHED_OTHER, nice 10 | QOS_CLASS_UTILITY | BELOW_NORMAL |
/// | Background | SCHED_IDLE (refused: nice 19) | QOS_CLASS_BACKGROUND | background mode |
///
/// Every level sets the thread's scheduling, Normal included: a thread created from a
/// SCHED_FIFO thread inherits SCHED_FIFO on Linux, and Normal puts it back to SCHED_OTHER at
/// nice 0. Two things stay: on Linux the 1 ns timer slack of a thread that ran RealTime at its
/// fallback, or got SCHED_FIFO before Linux 6.12 (from 6.12 on, leaving SCHED_FIFO restores the
/// default slack), and the threads it creates inherit it; and on macOS and iOS the
/// time-constraint policy, which no QoS class replaces, so a thread that got it stays RealTime
/// and a request for another level is refused. LinuxThreadPolicy and AppleThreadPolicy change the
/// values the levels use; Windows has no fields of its own.
///
/// **The one fallback:** a RealTime the platform refuses runs at VeryHigh, on every OS, with a
/// Warning that says so: nice -10 (LinuxThreadPolicy::m_nice) beside SCHED_OTHER on Linux and
/// Android, where SCHED_FIFO needs rtprio rights (CI runners and many desktops have none);
/// QOS_CLASS_USER_INTERACTIVE on macOS and iOS when the time-constraint policy is refused;
/// HIGHEST on Windows. No other level falls back to another; Background's nice 19 on Linux is its
/// own. On macOS and iOS a thread that already has a time constraint keeps it when a new one is
/// refused: it stays RealTime. On Linux and Android the fallback is SCHED_OTHER even for a thread
/// that already ran SCHED_FIFO: when a SCHED_FIFO thread's RealTime request asks for a higher
/// priority and is refused, it leaves SCHED_FIFO for VeryHigh (up to 0.8.0 it stayed
/// SCHED_FIFO). Such a thread is one created from a SCHED_FIFO thread that does not carry
/// SCHED_RESET_ON_FORK (a thread created from one that does starts at SCHED_OTHER; RTKit's and
/// Android's real-time threads carry it), or a host's audio thread asked for RealTime, which no
/// caller should do (Thread::set_current_policy).
///
/// Linux and Android, what the kernel lets an unprivileged thread do (without CAP_SYS_NICE):
/// - A nice below the thread's own, and so VeryHigh, High and the fallback, needs RLIMIT_NICE
///   (`ulimit -e`); without it the thread keeps its nice, with a Warning. The same holds for
///   Normal in a process started at a nice above 0: Normal is nice 0, not the process's nice.
/// - Leaving SCHED_IDLE needs the same right to the thread's nice, so without it a Background
///   thread stays Background, and a thread created from one cannot take another level.
/// - A thread that carries SCHED_RESET_ON_FORK (RTKit and PipeWire's module-rt grant real-time
///   only with it) keeps it: every level passes it on, since only CAP_SYS_NICE may clear it.
/// - A nice orders threads within their scheduling group only (the session's autogroup, a cgroup
///   with a cpu controller): VeryHigh does not put a thread ahead of other processes' threads
///   the way SCHED_FIFO does.
/// - A SCHED_FIFO thread must block regularly as well: under RLIMIT_RTTIME (set by RTKit setups
///   and systemd's LimitRTTIME) one that runs past the limit without blocking gets SIGXCPU, then
///   SIGKILL, which ends the whole process.
/// - The read-back uses the C library's sched_getscheduler() and sched_getparam() (glibc,
///   bionic); musl implements them as stubs.
///
/// On Windows TIME_CRITICAL is priority 15 in every priority class but REALTIME: below MMCSS's
/// Pro Audio threads, level with a host's audio thread that is itself TIME_CRITICAL, which then
/// shares its core in turns with a busy RealTime worker.
///
/// On Linux and Android, a RealTime thread gets a 1 ns timer slack (`PR_SET_TIMERSLACK`) before
/// it asks for SCHED_FIFO, and keeps it in the fallback. A thread has the kernel's default slack
/// of 50 µs, by which the kernel may end each of its timed sleeps and waits late to batch
/// wake-ups; at 1 ns it adds no such delay. The fallback needs it for every timed sleep and wait.
/// A SCHED_FIFO thread's sleeps never had a slack, but before Linux 6.12 its futex timed waits
/// (condition variables, semaphores) did; from 6.12 on, the switch to SCHED_FIFO sets the slack
/// to 0.
enum class ThreadPriority { Background, Low, Normal, High, VeryHigh, RealTime };

/// The Mach time-constraint policy a ThreadPriority::RealTime thread asks for on macOS and iOS
/// (`thread_policy_set`, `THREAD_TIME_CONSTRAINT_POLICY`), as AppleThreadPolicy::m_time_constraint.
/// It puts the thread in the kernel's real-time band, above every QoS class; it is the policy
/// Core Audio's I/O threads run under and the one a thread needs before it may join an audio
/// workgroup. Linux, Android and Windows do not read it.
///
/// The thread first takes QOS_CLASS_USER_INTERACTIVE, then asks for this policy. If the kernel
/// refuses it, or a value does not fit the kernel's 32-bit fields, the thread keeps
/// QOS_CLASS_USER_INTERACTIVE, which is VeryHigh, the one fallback: the failure is logged under
/// `thl.thread`, and start() still runs the body. A granted policy replaces the QoS class:
/// qos_class_self() then reads QOS_CLASS_UNSPECIFIED, and a later QoS request on that thread is
/// refused by the system. So a thread that already has the policy takes no QoS class: a new
/// RealTime request replaces the policy's values, a refused one leaves the old values in place
/// (the thread stays RealTime), and a request for another level is refused by this library.
///
/// The three values are milliseconds, converted to Mach absolute time with
/// `mach_timebase_info`:
/// - `m_computation_ms`: the CPU time the thread needs per wake-up. The kernel uses it as the
///   thread's real-time quantum: past it the thread may be preempted by another real-time
///   thread. The kernel raises it to half the constraint (at most 50 ms) when it is lower, so
///   Thread::current_state() can read back more than was asked for.
/// - `m_constraint_ms`: the deadline, the longest real time from wake-up to the end of the
///   computation.
/// - `m_period_ms`: the nominal time between wake-ups; 0 means aperiodic.
///
/// Accepted ranges, from the XNU sources (`osfmk/kern/sched_rt.c`, `thread_policy.c`) and
/// checked on macOS 26.6 (M3 Max): 0.05 ms <= computation <= 50 ms and constraint >=
/// computation; the kernel refuses anything else with KERN_INVALID_ARGUMENT (constraints of 100
/// and 1000 ms were accepted; a period shorter than the constraint was accepted). Values outside
/// these ranges, values that are not finite and a negative period are **refused, never
/// clamped**, on every OS, as every fault of a ThreadPolicy: the thread keeps its scheduling and
/// the warning names the values. Clamping would hand the thread a policy nobody asked for.
///
/// Defaults, for a caller that says only RealTime and knows nothing of the work:
/// - constraint 10 ms: JUCE's default deadline for a realtime thread with no options
///   (`juce_Threads_mac.mm`: 10 ms when no processing time or period is given). Ten
///   milliseconds is a hop of 480 samples at 48 kHz, and longer than the deadline of an audio
///   I/O thread at host buffers up to about 480 samples, so the default does not claim more
///   urgency than a host's audio thread at common buffer sizes.
/// - computation 5 ms, half the constraint: the value the kernel would raise any smaller
///   request to, so the read-back equals the request (JUCE passes 10 ms for both).
/// - period 0 (aperiodic): tanh-lib does not know the thread's cadence, and a worker that serves
///   several streams has none.
///
/// **The kernel's fail-safe.** A real-time thread must block regularly. One that runs without
/// blocking for about one second (100 scheduler quanta of 10 ms; system calls that do not block
/// do not count) is demoted to the timeshare band at priority 0 and promoted back about two
/// seconds later (XNU `sched_prim.c`, `MAX_UNSAFE_RT_QUANTA`, `SAFE_RT_MULTIPLIER`; seen here
/// after 1.0 to 1.25 s of spinning). A spin-wait, a polling loop or a yield loop must therefore
/// never run on a RealTime thread: wait by blocking (a semaphore, a condition variable), and
/// keep any spin phase short and followed by a block. thread_policy_get still reports the policy
/// while the thread is demoted; AppleThreadState::m_running_realtime is what shows it.
struct RealtimeConstraint {
    double m_period_ms = 0.0;
    double m_computation_ms = 5.0;
    double m_constraint_ms = 10.0;

    friend constexpr bool operator==(const RealtimeConstraint&,
                                     const RealtimeConstraint&) = default;
};

/// The Linux and Android fields of a ThreadPolicy. Every field's default means "the ladder's
/// value" (ThreadPriority); a field the policy's level does not read must keep its default.
struct LinuxThreadPolicy {
    /// The SCHED_FIFO priority a RealTime thread asks for when m_fifo_priority is 0: the highest
    /// value below JACK2's client threads (SCHED_FIFO 5 at its defaults), so below the audio
    /// threads of the hosts that run real-time and below the kernel's threaded interrupt
    /// handlers (SCHED_FIFO 50), and above every thread that is not real-time. A host whose
    /// audio thread is not real-time (SCHED_OTHER) is served by no SCHED_FIFO value; run the
    /// work below RealTime there. That reasoning is desktop Linux's: on Android, where SCHED_FIFO
    /// 4 is granted (an app is normally refused it and runs at the fallback), it sits above
    /// every thread Android's SchedulingPolicyService makes real-time (SCHED_FIFO 1 to 3, with
    /// SCHED_RESET_ON_FORK), an app's audio callback threads among them.
    static constexpr int k_default_fifo_priority = 4;

    /// RealTime only: the SCHED_FIFO priority, 1 to 99; 0 asks for k_default_fifo_priority.
    int m_fifo_priority = 0;
    /// The nice value, -20 to 19, in place of the level's: VeryHigh's -10, High's -5, Normal's 0,
    /// Low's 10, and the nice of a fallback: RealTime's (VeryHigh's -10) and Background's when
    /// SCHED_IDLE is refused (19). Empty: the level's own.
    std::optional<int> m_nice;

    friend constexpr bool operator==(const LinuxThreadPolicy&, const LinuxThreadPolicy&) = default;
};

/// The macOS and iOS fields of a ThreadPolicy. Every field's default means "the ladder's value"
/// (ThreadPriority); a field the policy's level does not read must keep its default.
struct AppleThreadPolicy {
    /// RealTime only: the time-constraint policy it asks for (see RealtimeConstraint).
    RealtimeConstraint m_time_constraint{};
    /// Every level below RealTime: the relative priority within the level's QoS class,
    /// 0 (the class's own) down to -15 (`QOS_MIN_RELATIVE_PRIORITY`), as
    /// `pthread_set_qos_class_self_np()` takes it.
    int m_relative_priority = 0;

    friend constexpr bool operator==(const AppleThreadPolicy&, const AppleThreadPolicy&) = default;
};

/// What a thread runs under: a portable level and the fields of each OS that change its
/// values. A plain value: copyable, comparable, printable (to_string()).
///
/// The whole policy is checked on every OS before anything is applied, whichever OS reads a
/// field. A value out of its range (m_linux.m_fifo_priority 1 to 99, m_linux.m_nice -20 to 19,
/// m_apple.m_relative_priority -15 to 0, m_apple.m_time_constraint within the kernel's ranges of
/// RealtimeConstraint) or a field set that the level does not read (m_linux.m_fifo_priority or
/// m_apple.m_time_constraint on a level other than RealTime, m_apple.m_relative_priority on
/// RealTime) refuses the request: a Warning names each fault, the thread keeps the scheduling
/// it had, and nothing is clamped.
///
/// ```cpp
/// using thl::core::ThreadPriority;
/// thl::core::ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
/// policy.m_linux.m_fifo_priority = 10;                // instead of 4
/// policy.m_apple.m_time_constraint.m_constraint_ms = 15.0;
/// thl::core::Thread::set_current_policy(policy);
/// ```
struct ThreadPolicy {
    /// The portable level; its mapping on each OS is ThreadPriority's.
    ThreadPriority m_priority = ThreadPriority::Normal;
    /// What Linux and Android read in place of the ladder's values.
    LinuxThreadPolicy m_linux{};
    /// What macOS and iOS read in place of the ladder's values.
    AppleThreadPolicy m_apple{};

    friend constexpr bool operator==(const ThreadPolicy&, const ThreadPolicy&) = default;
};

/// What the calling thread runs under on Linux and Android, read back from the kernel.
struct LinuxThreadState {
    /// The scheduling policy, as `sched_getscheduler()` gives it (`<sched.h>`: SCHED_OTHER 0,
    /// SCHED_FIFO 1, SCHED_RR 2, SCHED_BATCH 3, SCHED_IDLE 5).
    int m_policy = 0;
    /// The real-time priority of a SCHED_FIFO or SCHED_RR thread, 1 to 99; 0 otherwise.
    int m_fifo_priority = 0;
    /// The thread's nice value, -20 to 19.
    int m_nice = 0;

    friend constexpr bool operator==(const LinuxThreadState&, const LinuxThreadState&) = default;
};

/// What the calling thread runs under on macOS and iOS, read back from the kernel.
struct AppleThreadState {
    /// The time-constraint policy is the thread's policy (thread_policy_get). Stays true while
    /// the kernel's fail-safe has demoted the thread.
    bool m_time_constraint_set = false;
    /// The thread is scheduled in the real-time band right now (thread_info reports
    /// POLICY_RR). False while the fail-safe has demoted it.
    bool m_running_realtime = false;
    /// The policy as the kernel holds it, in milliseconds (computation as raised by the
    /// kernel). Zero when m_time_constraint_set is false.
    RealtimeConstraint m_time_constraint{.m_period_ms = 0.0,
                                         .m_computation_ms = 0.0,
                                         .m_constraint_ms = 0.0};
    /// The QoS class the thread requested (`qos_class_t`, from `pthread_get_qos_class_np()`;
    /// not the class an override may lift it to); QOS_CLASS_UNSPECIFIED (0) under the
    /// time-constraint policy.
    unsigned m_qos_class = 0;
    /// The relative priority within the QoS class, 0 to -15.
    int m_relative_priority = 0;

    friend constexpr bool operator==(const AppleThreadState&, const AppleThreadState&) = default;
};

/// What the calling thread runs under, read back by Thread::current_state(): the level in
/// effect and the fields of the OS it runs on (the other OS's block keeps its defaults).
///
/// The level is the ladder's (ThreadPriority) that the OS state matches, so a refused RealTime
/// reads VeryHigh where its fallback was granted:
/// - Linux and Android: SCHED_FIFO, SCHED_RR and SCHED_DEADLINE read RealTime and SCHED_IDLE
///   reads Background. Any other policy reads the level this library last gave the thread, as
///   long as the thread still runs at the nice it set (so a LinuxThreadPolicy::m_nice of one's
///   own keeps its level); else its nice: -20 to -10 VeryHigh, -9 to -1 High, 0 Normal, 1 to 18
///   Low, 19 Background. A fallback the kernel refused too reads the nice the thread kept.
/// - macOS and iOS: the time-constraint policy reads RealTime (demoted by the fail-safe or not);
///   otherwise the QoS class: user-interactive VeryHigh, user-initiated High, default and
///   unspecified (or any other class) Normal, utility Low, background Background.
/// - Windows: the thread priority, TIME_CRITICAL RealTime to BELOW_NORMAL Low; background mode,
///   LOWEST and IDLE read Background.
/// - Elsewhere (Emscripten): always Normal.
struct ThreadState {
    /// The level in effect.
    ThreadPriority m_priority = ThreadPriority::Normal;
    /// Linux and Android: the kernel's values (defaults elsewhere).
    LinuxThreadState m_linux{};
    /// macOS and iOS: the kernel's values (defaults elsewhere).
    AppleThreadState m_apple{};

    friend constexpr bool operator==(const ThreadState&, const ThreadState&) = default;
};

/// "Background", "Low", "Normal", "High", "VeryHigh", "RealTime"; "unknown" for any other value.
TANH_API const char* to_string(ThreadPriority priority) noexcept;

/// The level, then every field that differs from its default, e.g. "Normal" or
/// "RealTime (Linux: SCHED_FIFO 10, nice -12; Apple: computation 2 ms, constraint 4 ms,
/// period 0 ms)".
TANH_API std::string to_string(const ThreadPolicy& policy);

/// The level, then the fields of the OS this was built for, e.g. "RealTime (SCHED_FIFO 4)",
/// "VeryHigh (SCHED_OTHER, nice -10)", "VeryHigh (QoS user-interactive, relative priority 0)" or
/// "RealTime (time constraint: computation 5 ms, constraint 10 ms, period 0 ms)"; on Windows and
/// Emscripten the level alone.
TANH_API std::string to_string(const ThreadState& state);

/// Options for Thread::start().
struct ThreadOptions {
    /// What the new thread runs under; applied on it before the body runs. Normal by default,
    /// which on Linux is SCHED_OTHER at nice 0 whatever the creating thread runs under.
    ThreadPolicy m_policy{};
    /// Thread name as shown by debuggers and profilers (truncated to the platform
    /// limit, 15 characters on Linux). nullptr leaves the default.
    const char* m_name = nullptr;
};

/// @brief A joinable OS thread with a requested thread policy and a stop flag.
///
/// Composition, not inheritance: the body is a callable that polls
/// `should_stop()` and returns. `start()` applies the policy and name on the
/// new thread before running the body; the destructor requests a stop and
/// joins. Not real-time safe except where noted.
///
/// ```cpp
/// thl::core::Thread worker;
/// worker.start({.m_policy = {.m_priority = thl::core::ThreadPriority::Low}, .m_name = "drain"},
///              [](const thl::core::Thread& self) {
///                  while (!self.should_stop()) { work(); }
///              });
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
    /// running or the OS refused to create a thread. A policy that is refused does not stop
    /// the body from running (see ThreadPolicy).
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

    /// Apply a thread policy to the calling thread (one we did not create: a benchmark's main
    /// thread, a host's worker). Never apply RealTime to a host's audio thread. On Linux it sets
    /// its own SCHED_FIFO priority whatever the thread ran at: a thread at SCHED_FIFO 70 drops to
    /// 4 unless the policy names 70, and one below 4 without rtprio rights (an Android app's audio
    /// callback, at 1 to 3) is refused the raise and leaves SCHED_FIFO for the fallback. On macOS
    /// and iOS a RealTime request on a thread that already has a time constraint (a Core Audio
    /// I/O thread) replaces that constraint with the policy's m_time_constraint. A thread that
    /// should keep an inherited SCHED_FIFO without rtprio rights asks for RealTime at or below its
    /// priority (LinuxThreadPolicy::m_fifo_priority), which the kernel grants without rights.
    /// Returns whether the policy was granted as asked: false for a policy refused whole (a
    /// fault, see ThreadPolicy), for a RealTime that runs at its fallback, and for any level the
    /// OS refused, or this library on a time-constrained Apple thread. current_state() says
    /// what the thread got.
    static bool set_current_policy(const ThreadPolicy& policy) noexcept;

    /// The scheduling the calling thread runs under, read back from the OS (see ThreadState).
    /// Not real-time safe: system calls, and on Linux and Windows a thread_local that the first
    /// access may allocate in a library loaded with dlopen. For tests and diagnostics.
    [[nodiscard]] static ThreadState current_state() noexcept;

    /// Name the calling thread for debuggers and profilers.
    static bool set_current_name(const char* name) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::core
