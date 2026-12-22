// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tanh/core/Logger.h"
#include "tanh/core/threading/Thread.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#endif

using thl::core::AppleThreadState;
using thl::core::LinuxThreadPolicy;
using thl::core::RealtimeConstraint;
using thl::core::Thread;
using thl::core::ThreadOptions;
using thl::core::ThreadPolicy;
using thl::core::ThreadPriority;
using thl::core::ThreadState;

namespace {

bool wait_until(const std::atomic<bool>& flag) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!flag.load()) {
        if (std::chrono::steady_clock::now() > deadline) { return false; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// The Warnings of the thl.thread group, as the logger's callback sink receives them (on the
// logging thread, synchronously). Records from before it was made are dropped.
class ThreadWarnings {
public:
    ThreadWarnings() {
        thl::Logger::set_callback([this](const thl::Logger::LogRecord& record) {
            if (record.m_group != "thl.thread" ||
                record.m_level != static_cast<std::uint32_t>(thl::Logger::LogLevel::Warning)) {
                return;
            }
            const std::scoped_lock lock(m_mutex);
            m_messages.push_back(record.m_message);
        });
        clear();  // set_callback() replays the records buffered before it
    }
    ~ThreadWarnings() { thl::Logger::clear_callback(); }
    ThreadWarnings(const ThreadWarnings&) = delete;
    ThreadWarnings& operator=(const ThreadWarnings&) = delete;
    ThreadWarnings(ThreadWarnings&&) = delete;
    ThreadWarnings& operator=(ThreadWarnings&&) = delete;

    /// True when one Warning contains `text`.
    bool contains(const std::string& text) {
        const std::scoped_lock lock(m_mutex);
        for (const std::string& message : m_messages) {
            if (message.find(text) != std::string::npos) { return true; }
        }
        return false;
    }

    std::string all() {
        const std::scoped_lock lock(m_mutex);
        std::string text;
        for (const std::string& message : m_messages) { text += message + "\n"; }
        return text;
    }

    void clear() {
        const std::scoped_lock lock(m_mutex);
        m_messages.clear();
    }

private:
    std::mutex m_mutex;
    std::vector<std::string> m_messages;
};

// A value of the enum that is no level, on purpose.
// NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
constexpr ThreadPriority k_not_a_level = static_cast<ThreadPriority>(42);

// The Warnings exist only where the logger compiles them in (not in a Release build's default).
constexpr bool k_warnings_compiled = THL_LOG_COMPILED_MAX_LEVEL >= 2;

}  // namespace

TEST(Thread, RunsBodyUntilStopRequested) {
    std::atomic<bool> entered{false};
    std::atomic<bool> left{false};
    Thread thread;
    EXPECT_FALSE(thread.is_running());
    ASSERT_TRUE(thread.start({}, [&](const Thread& self) {
        entered = true;
        while (!self.should_stop()) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        left = true;
    }));
    EXPECT_TRUE(thread.is_running());
    EXPECT_TRUE(thread.joinable());
    ASSERT_TRUE(wait_until(entered));
    EXPECT_FALSE(left);
    thread.request_stop();
    thread.join();
    EXPECT_TRUE(left);
    EXPECT_FALSE(thread.is_running());
    EXPECT_FALSE(thread.joinable());
}

TEST(Thread, DestructorStopsAndJoins) {
    std::atomic<bool> left{false};
    {
        Thread thread;
        thread.start({}, [&](const Thread& self) {
            while (!self.should_stop()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            left = true;
        });
    }
    EXPECT_TRUE(left);
}

TEST(Thread, StartTwiceIsRefused) {
    Thread thread;
    ASSERT_TRUE(thread.start({}, [](const Thread& self) {
        while (!self.should_stop()) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    }));
    EXPECT_FALSE(thread.start({}, [](const Thread&) {}));
}

TEST(Thread, IsRunningClearsWhenBodyReturns) {
    std::atomic<bool> done{false};
    Thread thread;
    thread.start({}, [&](const Thread&) { done = true; });
    ASSERT_TRUE(wait_until(done));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (thread.is_running() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_FALSE(thread.is_running());
    EXPECT_TRUE(thread.joinable());  // still needs a join; the destructor does it
}

// A priority is a request: whatever the platform grants, the thread must run.
//
// The body is waited for with join(), not with a deadline. A deadline asserts
// scheduling latency, which is neither the contract nor ours to promise:
// Background is QOS_CLASS_BACKGROUND on Apple and SCHED_IDLE on Linux, both of
// which a loaded machine may hold off for seconds. The iOS simulator on a shared
// CI runner is that machine — this failed there at the 5 s mark while passing
// locally in 56 ms. join() waits exactly as long as the platform takes; if a
// platform never runs the body at all, ctest's timeout is what says so.
TEST(Thread, EveryPriorityRunsTheBody) {
    struct Case {
        ThreadPriority m_priority;
        const char* m_name;
    };
    for (const auto& [priority, name] : {Case{ThreadPriority::Background, "Background"},
                                         Case{ThreadPriority::Low, "Low"},
                                         Case{ThreadPriority::Normal, "Normal"},
                                         Case{ThreadPriority::High, "High"},
                                         Case{ThreadPriority::VeryHigh, "VeryHigh"},
                                         Case{ThreadPriority::RealTime, "RealTime"}}) {
        SCOPED_TRACE(name);  // the old failure never said which priority it was
        std::atomic<bool> ran{false};
        Thread thread;
        ThreadOptions options;
        options.m_policy.m_priority = priority;
        options.m_name = "thl-test";
        ASSERT_TRUE(thread.start(options, [&](const Thread&) { ran = true; }));
        thread.join();
        EXPECT_TRUE(ran.load());
    }
}

// On a thread of its own: Low, then a Normal the kernel may refuse (a nice below the thread's
// own needs RLIMIT_NICE), must not leave the test's main thread at nice 10 for the tests after
// it when they run in one process.
TEST(Thread, CurrentThreadHelpersDoNotThrow) {
    std::thread([] {
        Thread::set_current_name("thl-test-main");
        Thread::set_current_policy({.m_priority = ThreadPriority::Low});
        Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        EXPECT_FALSE(Thread::set_current_name(nullptr));
    }).join();
}

TEST(ThreadPolicy, IsAPlainValue) {
    const ThreadPolicy realtime{.m_priority = ThreadPriority::RealTime};
    ThreadPolicy copy = realtime;
    EXPECT_EQ(copy, realtime);
    EXPECT_EQ(ThreadPolicy{}.m_priority, ThreadPriority::Normal);
    EXPECT_EQ(LinuxThreadPolicy::k_default_fifo_priority, 4);
    EXPECT_EQ(RealtimeConstraint{}, (RealtimeConstraint{0.0, 5.0, 10.0}));

    copy.m_linux.m_fifo_priority = 10;
    EXPECT_NE(copy, realtime);
    copy = realtime;
    copy.m_linux.m_nice = -12;
    EXPECT_NE(copy, realtime);
    copy = realtime;
    copy.m_apple.m_time_constraint.m_constraint_ms = 4.0;
    EXPECT_NE(copy, realtime);
    copy = realtime;
    copy.m_apple.m_relative_priority = -2;
    EXPECT_NE(copy, realtime);
    copy = realtime;
    copy.m_priority = ThreadPriority::VeryHigh;
    EXPECT_NE(copy, realtime);
}

TEST(ThreadPolicy, PrintsTheLevelAndTheFieldsThatAreSet) {
    using thl::core::to_string;
    EXPECT_STREQ(to_string(ThreadPriority::Background), "Background");
    EXPECT_STREQ(to_string(ThreadPriority::Low), "Low");
    EXPECT_STREQ(to_string(ThreadPriority::Normal), "Normal");
    EXPECT_STREQ(to_string(ThreadPriority::High), "High");
    EXPECT_STREQ(to_string(ThreadPriority::VeryHigh), "VeryHigh");
    EXPECT_STREQ(to_string(ThreadPriority::RealTime), "RealTime");
    EXPECT_STREQ(to_string(k_not_a_level), "unknown");

    EXPECT_EQ(to_string(ThreadPolicy{}), "Normal");
    ThreadPolicy realtime{.m_priority = ThreadPriority::RealTime};
    realtime.m_linux = {.m_fifo_priority = 10, .m_nice = -12};
    realtime.m_apple.m_time_constraint = {.m_period_ms = 0.0,
                                          .m_computation_ms = 2.0,
                                          .m_constraint_ms = 4.0};
    EXPECT_EQ(to_string(realtime),
              "RealTime (Linux: SCHED_FIFO 10, nice -12; Apple: computation 2 ms, constraint 4 "
              "ms, period 0 ms)");
    ThreadPolicy low{.m_priority = ThreadPriority::Low};
    low.m_apple.m_relative_priority = -3;
    EXPECT_EQ(to_string(low), "Low (Apple: relative priority -3)");
    ThreadPolicy high{.m_priority = ThreadPriority::High};
    high.m_linux.m_nice = -7;
    EXPECT_EQ(to_string(high), "High (Linux: nice -7)");

    // The state: its level, then the fields of the OS this was built for.
    const auto state = [](ThreadPriority level) { return ThreadState{.m_priority = level}; };
#if defined(__linux__)
    const auto linux_state = [](ThreadPriority level, int policy, int fifo, int nice) {
        ThreadState read{.m_priority = level};
        read.m_linux = {.m_policy = policy, .m_fifo_priority = fifo, .m_nice = nice};
        return read;
    };
    EXPECT_EQ(to_string(linux_state(ThreadPriority::RealTime, SCHED_FIFO, 4, 0)),
              "RealTime (SCHED_FIFO 4)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::RealTime, SCHED_RR, 7, 0)),
              "RealTime (SCHED_RR 7)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::RealTime, 6, 0, 0)),
              "RealTime (SCHED_DEADLINE)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::Background, SCHED_IDLE, 0, 0)),
              "Background (SCHED_IDLE)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::Low, SCHED_BATCH, 0, 10)),
              "Low (SCHED_BATCH, nice 10)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::VeryHigh, SCHED_OTHER, 0, -10)),
              "VeryHigh (SCHED_OTHER, nice -10)");
    EXPECT_EQ(to_string(linux_state(ThreadPriority::Normal, 7, 0, 0)), "Normal (policy 7, nice 0)");
#elif defined(__APPLE__)
    ThreadState realtime_state{.m_priority = ThreadPriority::RealTime};
    realtime_state.m_apple.m_time_constraint_set = true;
    realtime_state.m_apple.m_running_realtime = true;
    realtime_state.m_apple.m_time_constraint = {.m_period_ms = 0.0,
                                                .m_computation_ms = 5.0,
                                                .m_constraint_ms = 10.0};
    EXPECT_EQ(to_string(realtime_state),
              "RealTime (time constraint: computation 5 ms, constraint 10 ms, period 0 ms)");
    realtime_state.m_apple.m_running_realtime = false;
    EXPECT_EQ(to_string(realtime_state),
              "RealTime (time constraint: computation 5 ms, constraint 10 ms, period 0 ms, "
              "demoted by the fail-safe)");
    ThreadState qos_state{.m_priority = ThreadPriority::VeryHigh};
    qos_state.m_apple.m_qos_class = static_cast<unsigned>(QOS_CLASS_USER_INTERACTIVE);
    qos_state.m_apple.m_relative_priority = -3;
    EXPECT_EQ(to_string(qos_state), "VeryHigh (QoS user-interactive, relative priority -3)");
    EXPECT_EQ(to_string(state(ThreadPriority::Normal)),
              "Normal (QoS unspecified, relative priority 0)");
#else
    EXPECT_EQ(to_string(state(ThreadPriority::High)), "High");
#endif
    // The calling thread's own, whatever it runs under: the level first.
    const ThreadState current = Thread::current_state();
    EXPECT_EQ(to_string(current).rfind(to_string(current.m_priority), 0), 0U) << to_string(current);
    EXPECT_EQ(to_string(state(ThreadPriority::Low)).rfind("Low", 0), 0U);
}

// A fault refuses the whole request on every OS, whatever the OS would grant: the call returns
// false, a Warning names the field, and the thread keeps the scheduling it had.
TEST(ThreadPolicy, AFaultRefusesTheRequestAndTheThreadKeepsItsScheduling) {
    struct Case {
        ThreadPolicy m_policy;
        const char* m_warning;
    };
    const auto with_linux = [](ThreadPriority level, thl::core::LinuxThreadPolicy linux_fields) {
        ThreadPolicy policy{.m_priority = level};
        policy.m_linux = linux_fields;
        return policy;
    };
    const auto with_relative = [](ThreadPriority level, int relative) {
        ThreadPolicy policy{.m_priority = level};
        policy.m_apple.m_relative_priority = relative;
        return policy;
    };
    ThreadPolicy normal_with_constraint{.m_priority = ThreadPriority::Normal};
    normal_with_constraint.m_apple.m_time_constraint.m_computation_ms = 2.0;
    // The kernel's ranges of the time constraint, checked on every OS.
    const auto with_constraint = [](double period, double computation, double constraint) {
        ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
        policy.m_apple.m_time_constraint = {.m_period_ms = period,
                                            .m_computation_ms = computation,
                                            .m_constraint_ms = constraint};
        return policy;
    };
    const std::vector<Case> cases = {
        {with_constraint(0.0, 60.0, 70.0), "computation 60.000 ms"},
        {with_constraint(0.0, 0.01, 1.0), "computation 0.010 ms"},
        {with_constraint(0.0, 5.0, 4.0), "constraint 4.000 ms) is outside"},
        {with_constraint(-1.0, 5.0, 10.0), "period -1.000 ms"},
        {with_constraint(0.0, std::numeric_limits<double>::quiet_NaN(), 10.0),
         "m_apple.m_time_constraint (period"},
        {with_linux(ThreadPriority::Low, {.m_fifo_priority = 10}), "m_linux.m_fifo_priority 10"},
        {with_linux(ThreadPriority::RealTime, {.m_fifo_priority = 100}),
         "m_linux.m_fifo_priority 100"},
        {with_linux(ThreadPriority::RealTime, {.m_fifo_priority = -1}),
         "m_linux.m_fifo_priority -1"},
        {with_linux(ThreadPriority::Normal, {.m_nice = -21}), "m_linux.m_nice -21"},
        {with_linux(ThreadPriority::High, {.m_nice = 20}), "m_linux.m_nice 20"},
        {with_linux(ThreadPriority::Background, {.m_nice = -21}), "m_linux.m_nice -21"},
        {with_relative(ThreadPriority::VeryHigh, -16), "m_apple.m_relative_priority -16"},
        {with_relative(ThreadPriority::Low, 1), "m_apple.m_relative_priority 1"},
        {with_relative(ThreadPriority::RealTime, -1), "m_apple.m_relative_priority -1"},
        {normal_with_constraint, "m_apple.m_time_constraint"},
        {ThreadPolicy{.m_priority = k_not_a_level}, "ThreadPriority 42"},
    };
    ThreadWarnings warnings;
    for (const Case& c : cases) {
        SCOPED_TRACE(c.m_warning);
        bool granted = true;
        ThreadState before;
        ThreadState after;
        int slack_before = 0;
        int slack_after = 0;
        std::thread([&] {
            before = Thread::current_state();
#if defined(__linux__)
            // A RealTime that got past the check would show here too: its apply sets the
            // 1 ns timer slack first, even where the kernel then refuses its scheduling. The
            // thread starts from 50 µs, so an inherited 1 ns cannot hide it.
            prctl(PR_SET_TIMERSLACK, 50000UL, 0UL, 0UL, 0UL);
            slack_before = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
#endif
            granted = Thread::set_current_policy(c.m_policy);
            after = Thread::current_state();
#if defined(__linux__)
            slack_after = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
#endif
        }).join();
        EXPECT_FALSE(granted);
        EXPECT_EQ(slack_before, slack_after);
        EXPECT_EQ(before, after) << thl::core::to_string(before) << " became "
                                 << thl::core::to_string(after);
        if constexpr (k_warnings_compiled) {
            EXPECT_TRUE(warnings.contains(c.m_warning)) << warnings.all();
            EXPECT_TRUE(warnings.contains("the thread keeps its scheduling")) << warnings.all();
        }
        warnings.clear();
    }
}

// A refused policy does not stop the body from running.
TEST(ThreadPolicy, StartRunsTheBodyOfAThreadWhosePolicyIsRefused) {
    ThreadPolicy policy{.m_priority = ThreadPriority::Low};
    policy.m_linux.m_fifo_priority = 10;
    std::atomic<bool> ran{false};
    Thread thread;
    ASSERT_TRUE(thread.start({.m_policy = policy, .m_name = "thl-test-refused"},
                             [&](const Thread&) { ran = true; }));
    thread.join();
    EXPECT_TRUE(ran.load());
}

// Every fault of a policy has its Warning, not only the first.
TEST(ThreadPolicy, EachFaultHasItsWarning) {
    ThreadPolicy policy{.m_priority = ThreadPriority::Low};
    policy.m_linux.m_fifo_priority = 10;
    policy.m_apple.m_relative_priority = -16;
    ThreadWarnings warnings;
    bool granted = true;
    std::thread([&] { granted = Thread::set_current_policy(policy); }).join();
    EXPECT_FALSE(granted);
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("m_linux.m_fifo_priority 10")) << warnings.all();
        EXPECT_TRUE(warnings.contains("m_apple.m_relative_priority -16")) << warnings.all();
    }
}

// What a thread started with `options` runs under, read on that thread.
namespace {

struct Observed {
    ThreadState m_state;
    unsigned m_qos = 0;
    bool m_ran = false;
};

Observed observe(const ThreadOptions& options) {
    Observed observed;
    Thread thread;
    // (the body is not written inside EXPECT_TRUE: a preprocessor directive in a macro's
    // arguments is not portable)
    const auto body = [&](const Thread&) {
        observed.m_state = Thread::current_state();
#if defined(__APPLE__)
        observed.m_qos = static_cast<unsigned>(qos_class_self());
#endif
        observed.m_ran = true;
    };
    EXPECT_TRUE(thread.start(options, body));
    thread.join();
    return observed;
}

ThreadOptions realtime_options(RealtimeConstraint realtime) {
    ThreadOptions options;
    options.m_policy.m_priority = ThreadPriority::RealTime;
    options.m_policy.m_apple.m_time_constraint = realtime;
    options.m_name = "thl-test-rt";
    return options;
}

}  // namespace

#if defined(__APPLE__)

// The body blocks right after reading its state, so the kernel's fail-safe (about a
// second of running without blocking) cannot interfere.
TEST(ThreadRealtime, RealTimeHasTheTimeConstraintPolicyWithTheDefaults) {
    const Observed observed = observe(realtime_options({}));
    ASSERT_TRUE(observed.m_ran);
    const AppleThreadState& apple = observed.m_state.m_apple;
    EXPECT_EQ(observed.m_state.m_priority, ThreadPriority::RealTime);
    EXPECT_TRUE(apple.m_time_constraint_set);
    EXPECT_TRUE(apple.m_running_realtime);
    EXPECT_NEAR(apple.m_time_constraint.m_period_ms, 0.0, 1e-3);
    EXPECT_NEAR(apple.m_time_constraint.m_computation_ms, 5.0, 1e-3);
    EXPECT_NEAR(apple.m_time_constraint.m_constraint_ms, 10.0, 1e-3);
    // The policy replaces the QoS class.
    EXPECT_EQ(observed.m_qos, static_cast<unsigned>(QOS_CLASS_UNSPECIFIED));
}

TEST(ThreadRealtime, RealTimeHasTheRequestedValues) {
    RealtimeConstraint realtime;
    realtime.m_period_ms = 10.0;
    realtime.m_computation_ms = 8.0;
    realtime.m_constraint_ms = 15.0;
    const Observed observed = observe(realtime_options(realtime));
    ASSERT_TRUE(observed.m_ran);
    const AppleThreadState& apple = observed.m_state.m_apple;
    EXPECT_TRUE(apple.m_time_constraint_set);
    EXPECT_TRUE(apple.m_running_realtime);
    EXPECT_NEAR(apple.m_time_constraint.m_period_ms, 10.0, 1e-3);
    EXPECT_NEAR(apple.m_time_constraint.m_computation_ms, 8.0, 1e-3);
    EXPECT_NEAR(apple.m_time_constraint.m_constraint_ms, 15.0, 1e-3);
}

TEST(ThreadRealtime, KernelRaisesComputationToHalfTheConstraint) {
    RealtimeConstraint realtime;
    realtime.m_computation_ms = 3.0;
    realtime.m_constraint_ms = 15.0;
    const Observed observed = observe(realtime_options(realtime));
    const AppleThreadState& apple = observed.m_state.m_apple;
    EXPECT_TRUE(apple.m_time_constraint_set);
    EXPECT_NEAR(apple.m_time_constraint.m_computation_ms, 7.5, 1e-3);
    EXPECT_NEAR(apple.m_time_constraint.m_constraint_ms, 15.0, 1e-3);
}

// A constraint within the kernel's ranges that does not fit its 32-bit fields: refused at
// apply time (never clamped), the thread runs at VeryHigh (QOS_CLASS_USER_INTERACTIVE), the one
// fallback, and runs its body. Values outside the ranges refuse the whole policy instead
// (ThreadPolicy.AFaultRefusesTheRequestAndTheThreadKeepsItsScheduling).
TEST(ThreadRealtime, AConstraintBeyondTheKernelsFieldsFallsBackToVeryHighAndRuns) {
    RealtimeConstraint realtime;
    realtime.m_computation_ms = 5.0;
    realtime.m_constraint_ms = 1.0e9;
    ThreadWarnings warnings;
    const Observed observed = observe(realtime_options(realtime));
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("does not fit the kernel's 32-bit fields")) << warnings.all();
        EXPECT_TRUE(warnings.contains("running at VeryHigh (QoS user-interactive)"))
            << warnings.all();
    }
    EXPECT_TRUE(observed.m_ran);
    EXPECT_EQ(observed.m_state.m_priority, ThreadPriority::VeryHigh);
    EXPECT_FALSE(observed.m_state.m_apple.m_time_constraint_set);
    EXPECT_FALSE(observed.m_state.m_apple.m_running_realtime);
    EXPECT_EQ(observed.m_qos, static_cast<unsigned>(QOS_CLASS_USER_INTERACTIVE));
}

// What RealtimeConstraint::m_enabled = false was: the QoS class without the time constraint.
TEST(ThreadRealtime, VeryHighIsUserInteractiveOnly) {
    ThreadOptions options;
    options.m_policy.m_priority = ThreadPriority::VeryHigh;
    const Observed observed = observe(options);
    EXPECT_TRUE(observed.m_ran);
    EXPECT_EQ(observed.m_state.m_priority, ThreadPriority::VeryHigh);
    EXPECT_FALSE(observed.m_state.m_apple.m_time_constraint_set);
    EXPECT_FALSE(observed.m_state.m_apple.m_running_realtime);
    EXPECT_EQ(observed.m_qos, static_cast<unsigned>(QOS_CLASS_USER_INTERACTIVE));
}

TEST(ThreadRealtime, NormalIsTheDefaultClassAndHighIsUserInitiated) {
    ThreadOptions options;
    options.m_policy.m_priority = ThreadPriority::Normal;
    const Observed normal = observe(options);
    EXPECT_EQ(normal.m_state.m_priority, ThreadPriority::Normal);
    EXPECT_FALSE(normal.m_state.m_apple.m_time_constraint_set);
    EXPECT_FALSE(normal.m_state.m_apple.m_running_realtime);
    EXPECT_EQ(normal.m_qos, static_cast<unsigned>(QOS_CLASS_DEFAULT));

    options.m_policy.m_priority = ThreadPriority::High;
    const Observed high = observe(options);
    EXPECT_EQ(high.m_state.m_priority, ThreadPriority::High);
    EXPECT_FALSE(high.m_state.m_apple.m_time_constraint_set);
    EXPECT_FALSE(high.m_state.m_apple.m_running_realtime);
    EXPECT_EQ(high.m_qos, static_cast<unsigned>(QOS_CLASS_USER_INITIATED));
}

// The system refuses a QoS class to a thread under the time-constraint policy: another level
// is refused with a Warning and the thread stays RealTime.
TEST(ThreadRealtime, ATimeConstrainedThreadStaysRealTime) {
    bool realtime = false;
    bool normal = true;
    ThreadState state;
    ThreadWarnings warnings;
    std::thread([&] {
        realtime = Thread::set_current_policy({.m_priority = ThreadPriority::RealTime});
        normal = Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        state = Thread::current_state();
    }).join();
    ASSERT_TRUE(realtime);
    EXPECT_FALSE(normal);
    EXPECT_EQ(state.m_priority, ThreadPriority::RealTime);
    EXPECT_TRUE(state.m_apple.m_time_constraint_set);
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("Normal refused: the thread runs under the time-constraint"))
            << warnings.all();
    }
}

// On a thread that already has the time-constraint policy (a Core Audio I/O thread), a RealTime
// request replaces its values, and a refused one leaves them in place: the thread stays RealTime.
TEST(ThreadRealtime, ARealTimeRequestReplacesTheConstraintOfATimeConstrainedThread) {
    bool first = false;
    bool second = false;
    bool refused = true;
    ThreadState after_second;
    ThreadState after_refused;
    ThreadWarnings warnings;
    std::thread([&] {
        first = Thread::set_current_policy({.m_priority = ThreadPriority::RealTime});
        ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
        policy.m_apple.m_time_constraint = {.m_period_ms = 0.0,
                                            .m_computation_ms = 8.0,
                                            .m_constraint_ms = 15.0};
        second = Thread::set_current_policy(policy);
        after_second = Thread::current_state();
        policy.m_apple.m_time_constraint.m_constraint_ms = 1.0e9;  // beyond the 32-bit field
        refused = Thread::set_current_policy(policy);
        after_refused = Thread::current_state();
    }).join();
    ASSERT_TRUE(first);
    EXPECT_TRUE(second);
    EXPECT_TRUE(after_second.m_apple.m_time_constraint_set);
    EXPECT_NEAR(after_second.m_apple.m_time_constraint.m_computation_ms, 8.0, 1e-3);
    EXPECT_NEAR(after_second.m_apple.m_time_constraint.m_constraint_ms, 15.0, 1e-3);
    EXPECT_FALSE(refused);
    EXPECT_EQ(after_refused.m_priority, ThreadPriority::RealTime);
    EXPECT_NEAR(after_refused.m_apple.m_time_constraint.m_constraint_ms, 15.0, 1e-3);
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("the thread keeps its time-constraint policy"))
            << warnings.all();
    }
}

TEST(ThreadRealtime, SetCurrentPolicyReportsTheGrant) {
    bool granted = false;
    bool refused = true;
    ThreadState state;
    // On fresh threads: a granted policy cannot be taken back to a QoS class.
    std::thread([&] {
        granted = Thread::set_current_policy({.m_priority = ThreadPriority::RealTime});
        state = Thread::current_state();
    }).join();
    std::thread([&] {
        ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
        policy.m_apple.m_time_constraint.m_computation_ms = 60.0;
        policy.m_apple.m_time_constraint.m_constraint_ms = 60.0;
        refused = Thread::set_current_policy(policy);
    }).join();
    EXPECT_TRUE(granted);
    EXPECT_TRUE(state.m_apple.m_time_constraint_set);
    EXPECT_FALSE(refused);
}

#else

TEST(ThreadRealtime, AppleReadBackIsEmptyOffApple) {
    const Observed observed = observe(realtime_options({}));
    EXPECT_TRUE(observed.m_ran);
    EXPECT_EQ(observed.m_state.m_apple, AppleThreadState{});
}

#endif

#if defined(__linux__)

// A RealTime thread sets a 1 ns timer slack before it asks for SCHED_FIFO, so its timed sleeps
// and waits do not end up to 50 µs late (the kernel's default slack). Without rtprio rights (CI
// runners, most desktops) it runs at VeryHigh and keeps the 1 ns. With SCHED_FIFO, a
// kernel from 6.12 on sets the slack to 0 at the switch, an older one keeps the 1 ns.
TEST(ThreadRealtime, RealTimeHasATimerSlackOfAtMostOneNanosecond) {
    int policy = -1;
    int slack = -1;
    Thread thread;
    const auto body = [&](const Thread&) {
        policy = sched_getscheduler(0);
        slack = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
    };
    ASSERT_TRUE(thread.start(realtime_options({}), body));
    thread.join();
    if (policy == SCHED_FIFO || policy == SCHED_RR) {
        EXPECT_TRUE(slack == 0 || slack == 1) << "slack " << slack;
    } else {
        EXPECT_EQ(slack, 1);
    }
}

#endif

#if defined(__linux__)

// Each level's mapping, read back from the kernel. What the kernel grants depends on the rights
// the test runs with (RLIMIT_RTPRIO and RLIMIT_NICE, or CAP_SYS_NICE): a hosted CI runner and
// most desktops have neither, the build_test workflow's "thread policy with rtprio" job runs
// these tests with both. The expectation is therefore taken from the kernel itself, by asking
// on a plain std::thread started from this one (the starting point of a Thread too), never from
// the library.
namespace {

// The calling thread's nice.
int nice_of_this_thread() {
    errno = 0;
    const int nice = getpriority(PRIO_PROCESS, 0);
    return errno == 0 ? nice : 0;
}

bool kernel_grants(int policy, int priority) {
    bool granted = false;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = priority;
        granted = pthread_setschedparam(pthread_self(), policy, &params) == 0;
    }).join();
    return granted;
}

bool kernel_grants_fifo(int priority) {
    return kernel_grants(SCHED_FIFO, priority);
}

bool kernel_grants_nice(int nice) {
    bool granted = false;
    std::thread([&] { granted = setpriority(PRIO_PROCESS, 0, nice) == 0; }).join();
    return granted;
}

// ThreadState's table for a thread at a nice the library did not set.
ThreadPriority level_of_nice(int nice) {
    if (nice <= -10) { return ThreadPriority::VeryHigh; }
    if (nice < 0) { return ThreadPriority::High; }
    if (nice == 0) { return ThreadPriority::Normal; }
    if (nice < 19) { return ThreadPriority::Low; }
    return ThreadPriority::Background;
}

struct LinuxReadBack {
    int m_policy = -1;
    int m_fifo_priority = -1;
    int m_nice = 99;
    ThreadState m_state;
};

// What the calling thread runs under, from the kernel and from current_state().
LinuxReadBack read_this_thread() {
    LinuxReadBack read;
    read.m_policy = sched_getscheduler(0);
    sched_param params{};
    sched_getparam(0, &params);
    read.m_fifo_priority = params.sched_priority;
    read.m_nice = nice_of_this_thread();
    read.m_state = Thread::current_state();
    return read;
}

// What a Thread started with `policy` reads back.
LinuxReadBack read_back(const ThreadPolicy& policy) {
    LinuxReadBack read;
    Thread thread;
    EXPECT_TRUE(thread.start({.m_policy = policy, .m_name = "thl-test-policy"},
                             [&](const Thread&) { read = read_this_thread(); }));
    thread.join();
    return read;
}

// `level` at SCHED_OTHER and `nice`: that nice and level if the kernel grants the nice, else
// the nice the thread inherits from this thread and the level the table gives it.
LinuxReadBack expected_sched_other(ThreadPriority level, int nice) {
    LinuxReadBack expected;
    expected.m_policy = SCHED_OTHER;
    expected.m_fifo_priority = 0;
    if (kernel_grants_nice(nice)) {
        expected.m_nice = nice;
        expected.m_state.m_priority = level;
    } else {
        expected.m_nice = nice_of_this_thread();
        expected.m_state.m_priority = level_of_nice(expected.m_nice);
    }
    return expected;
}

LinuxReadBack expected_fifo(int priority) {
    LinuxReadBack expected;
    expected.m_policy = SCHED_FIFO;
    expected.m_fifo_priority = priority;
    expected.m_nice = nice_of_this_thread();
    expected.m_state.m_priority = ThreadPriority::RealTime;
    return expected;
}

void expect_read(const LinuxReadBack& read, const LinuxReadBack& expected) {
    EXPECT_EQ(read.m_policy, expected.m_policy);
    EXPECT_EQ(read.m_fifo_priority, expected.m_fifo_priority);
    EXPECT_EQ(read.m_nice, expected.m_nice);
    // current_state() reads the same, and names the level.
    EXPECT_EQ(read.m_state.m_priority, expected.m_state.m_priority)
        << thl::core::to_string(read.m_state);
    EXPECT_EQ(read.m_state.m_linux.m_policy, read.m_policy);
    EXPECT_EQ(read.m_state.m_linux.m_fifo_priority, read.m_fifo_priority);
    EXPECT_EQ(read.m_state.m_linux.m_nice, read.m_nice);
}

void expect_read_back(const ThreadPolicy& policy, const LinuxReadBack& expected) {
    SCOPED_TRACE(thl::core::to_string(policy));
    expect_read(read_back(policy), expected);
}

// A resource limit's soft value lowered for the scope, the hard limit kept so it can be raised
// back.
class SoftLimit {
public:
    SoftLimit(int resource, rlim_t soft) : m_resource(resource) {
        getrlimit(m_resource, &m_saved);
        rlimit lowered = m_saved;
        lowered.rlim_cur = soft;
        setrlimit(m_resource, &lowered);
    }
    ~SoftLimit() { setrlimit(m_resource, &m_saved); }
    SoftLimit(const SoftLimit&) = delete;
    SoftLimit& operator=(const SoftLimit&) = delete;
    SoftLimit(SoftLimit&&) = delete;
    SoftLimit& operator=(SoftLimit&&) = delete;

private:
    int m_resource;
    rlimit m_saved{};
};

// A Normal Thread created from a thread that took `policy` at `priority` first (on a thread of
// its own), with a plain thread beside it as the control of what a thread created there inherits.
struct CreatedFrom {
    bool m_parent_granted = false;
    int m_inherited_policy = -1;
    LinuxReadBack m_normal;
};

CreatedFrom normal_created_from(int policy, int priority) {
    CreatedFrom created;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = priority;
        created.m_parent_granted = pthread_setschedparam(pthread_self(), policy, &params) == 0;
        if (!created.m_parent_granted) { return; }
        std::thread([&] { created.m_inherited_policy = sched_getscheduler(0); }).join();
        created.m_normal = read_back({.m_priority = ThreadPriority::Normal});
    }).join();
    return created;
}

}  // namespace

TEST(ThreadPolicyLinux, EachLevelReadsBackItsMapping) {
    {
        // SCHED_IDLE needs no rights; its nice is the inherited one.
        LinuxReadBack expected;
        expected.m_policy = SCHED_IDLE;
        expected.m_fifo_priority = 0;
        expected.m_nice = nice_of_this_thread();
        expected.m_state.m_priority = ThreadPriority::Background;
        expect_read_back({.m_priority = ThreadPriority::Background}, expected);
    }
    expect_read_back({.m_priority = ThreadPriority::Low},
                     expected_sched_other(ThreadPriority::Low, 10));
    expect_read_back({.m_priority = ThreadPriority::Normal},
                     expected_sched_other(ThreadPriority::Normal, 0));
    expect_read_back({.m_priority = ThreadPriority::High},
                     expected_sched_other(ThreadPriority::High, -5));
    expect_read_back({.m_priority = ThreadPriority::VeryHigh},
                     expected_sched_other(ThreadPriority::VeryHigh, -10));
    expect_read_back({.m_priority = ThreadPriority::RealTime},
                     kernel_grants_fifo(LinuxThreadPolicy::k_default_fifo_priority)
                         ? expected_fifo(LinuxThreadPolicy::k_default_fifo_priority)
                         // The one fallback: VeryHigh.
                         : expected_sched_other(ThreadPriority::VeryHigh, -10));
}

// A nice of the policy's own keeps the level it was asked for: Normal at nice 3 reads Normal,
// not Low, and a refused RealTime at nice -3 reads VeryHigh.
TEST(ThreadPolicyLinux, TheFieldsReplaceTheLaddersValuesAndKeepTheLevel) {
    ThreadPolicy realtime{.m_priority = ThreadPriority::RealTime};
    realtime.m_linux = {.m_fifo_priority = 10, .m_nice = -3};
    expect_read_back(realtime,
                     kernel_grants_fifo(10) ? expected_fifo(10)
                                            : expected_sched_other(ThreadPriority::VeryHigh, -3));
    for (const int nice : {-7, 3, 15}) {
        ThreadPolicy policy{.m_priority = ThreadPriority::Normal};
        policy.m_linux.m_nice = nice;
        expect_read_back(policy, expected_sched_other(ThreadPriority::Normal, nice));
    }
    // Background reads m_nice only for its fallback; SCHED_IDLE is granted.
    ThreadPolicy background{.m_priority = ThreadPriority::Background};
    background.m_linux.m_nice = 5;
    LinuxReadBack idle;
    idle.m_policy = SCHED_IDLE;
    idle.m_fifo_priority = 0;
    idle.m_nice = nice_of_this_thread();
    idle.m_state.m_priority = ThreadPriority::Background;
    expect_read_back(background, idle);
}

// set_current_policy() returns whether the level was granted as asked, as the kernel grants it.
TEST(ThreadPolicyLinux, SetCurrentPolicyReportsTheGrant) {
    struct Case {
        ThreadPriority m_level;
        bool m_granted;
    };
    for (const Case& c : {Case{ThreadPriority::Background, kernel_grants(SCHED_IDLE, 0)},
                          Case{ThreadPriority::Low, kernel_grants_nice(10)},
                          Case{ThreadPriority::Normal, kernel_grants_nice(0)},
                          Case{ThreadPriority::High, kernel_grants_nice(-5)},
                          Case{ThreadPriority::VeryHigh, kernel_grants_nice(-10)},
                          Case{ThreadPriority::RealTime,
                               kernel_grants_fifo(LinuxThreadPolicy::k_default_fifo_priority)}}) {
        SCOPED_TRACE(thl::core::to_string(c.m_level));
        bool granted = !c.m_granted;
        std::thread([&] {
            granted = Thread::set_current_policy({.m_priority = c.m_level});
        }).join();
        EXPECT_EQ(granted, c.m_granted);
    }
}

// Acceptance of tanh-lab/tanh-lib#186: Normal is set, not inherited. A thread created from a
// SCHED_FIFO thread inherits SCHED_FIFO (the control); a Normal Thread created there runs
// SCHED_OTHER. Needs SCHED_FIFO for the parent: skipped without rtprio rights.
TEST(ThreadPolicyLinux, ANormalThreadCreatedFromASchedFifoThreadRunsSchedOther) {
    const CreatedFrom created = normal_created_from(SCHED_FIFO, 1);
    if (!created.m_parent_granted) {
        GTEST_SKIP() << "SCHED_FIFO refused here (no rtprio rights); the build_test workflow's "
                        "thread policy job runs this test with them";
    }
    EXPECT_EQ(created.m_inherited_policy, SCHED_FIFO);
    expect_read(created.m_normal, expected_sched_other(ThreadPriority::Normal, 0));
}

// The same without rights: a thread created from a SCHED_BATCH thread inherits SCHED_BATCH, a
// Normal Thread created there runs SCHED_OTHER.
TEST(ThreadPolicyLinux, ANormalThreadCreatedFromASchedBatchThreadRunsSchedOther) {
    const CreatedFrom created = normal_created_from(SCHED_BATCH, 0);
    ASSERT_TRUE(created.m_parent_granted);
    EXPECT_EQ(created.m_inherited_policy, SCHED_BATCH);
    expect_read(created.m_normal, expected_sched_other(ThreadPriority::Normal, 0));
}

// A SCHED_FIFO or SCHED_RR thread, however it got there, reads RealTime with its priority.
// Needs rtprio rights: skipped without.
TEST(ThreadPolicyLinux, ASchedRrThreadReadsRealTime) {
    bool granted = false;
    ThreadState state;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = 1;
        granted = pthread_setschedparam(pthread_self(), SCHED_RR, &params) == 0;
        state = Thread::current_state();
    }).join();
    if (!granted) { GTEST_SKIP() << "SCHED_RR refused here (no rtprio rights)"; }
    EXPECT_EQ(state.m_priority, ThreadPriority::RealTime);
    EXPECT_EQ(state.m_linux.m_policy, SCHED_RR);
    EXPECT_EQ(state.m_linux.m_fifo_priority, 1);
    EXPECT_EQ(thl::core::to_string(state), "RealTime (SCHED_RR 1)");
}

// A thread that carries SCHED_RESET_ON_FORK (as RTKit's threads do) keeps it, and still takes
// every level: an unprivileged request that dropped the flag would be refused.
TEST(ThreadPolicyLinux, AThreadWithSchedResetOnForkTakesItsLevelAndKeepsTheFlag) {
    bool flagged = false;
    LinuxReadBack read;
    int policy_with_flag = -1;
    std::thread([&] {
        const sched_param params{};
        flagged = sched_setscheduler(0, SCHED_BATCH | SCHED_RESET_ON_FORK, &params) == 0;
        if (!flagged) { return; }
        Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        policy_with_flag = sched_getscheduler(0);
        read = read_this_thread();
    }).join();
    ASSERT_TRUE(flagged);
    EXPECT_EQ(policy_with_flag, SCHED_OTHER | SCHED_RESET_ON_FORK);
    EXPECT_EQ(read.m_state.m_linux.m_policy, SCHED_OTHER);  // the flag masked
    EXPECT_EQ(read.m_state.m_priority,
              expected_sched_other(ThreadPriority::Normal, 0).m_state.m_priority);
}

// Leaving SCHED_IDLE needs the right to the thread's nice (RLIMIT_NICE): with it, a Background
// thread takes Normal; without it, the request is refused and the thread stays Background.
TEST(ThreadPolicyLinux, BackgroundIsLeftOnlyWithTheRightToTheNice) {
    bool kernel_leaves_idle = false;
    std::thread([&] {
        const sched_param params{};
        if (pthread_setschedparam(pthread_self(), SCHED_IDLE, &params) != 0) { return; }
        kernel_leaves_idle = pthread_setschedparam(pthread_self(), SCHED_OTHER, &params) == 0;
    }).join();
    bool background = false;
    bool normal = true;
    LinuxReadBack read;
    std::thread([&] {
        background = Thread::set_current_policy({.m_priority = ThreadPriority::Background});
        normal = Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        read = read_this_thread();
    }).join();
    EXPECT_TRUE(background);
    if (kernel_leaves_idle) {
        EXPECT_EQ(normal, kernel_grants_nice(0));
        EXPECT_EQ(read.m_policy, SCHED_OTHER);
    } else {
        EXPECT_FALSE(normal);
        EXPECT_EQ(read.m_policy, SCHED_IDLE);
        EXPECT_EQ(read.m_state.m_priority, ThreadPriority::Background);
    }
}

// Normal is nice 0, not the process's nice: a thread at a nice above 0 without the right to
// lower it (RLIMIT_NICE lowered to 0 for the test) keeps its nice, reads the level of that nice,
// and the Warning says so. Skipped under CAP_SYS_NICE.
TEST(ThreadPolicyLinux, ANormalThreadThatMayNotLowerItsNiceKeepsItAndWarns) {
    const int raised = nice_of_this_thread() + 5;
    if (raised > 18 || raised <= 0) {
        GTEST_SKIP() << "the test runs at nice " << raised - 5 << ", it needs -4 to 13";
    }
    const SoftLimit no_nice(RLIMIT_NICE, 0);
    ThreadWarnings warnings;
    bool lowered = true;
    bool granted = true;
    LinuxReadBack read;
    std::thread([&] {
        if (setpriority(PRIO_PROCESS, 0, raised) != 0) { return; }
        lowered = setpriority(PRIO_PROCESS, 0, raised - 1) == 0;
        if (lowered) { return; }
        granted = Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        read = read_this_thread();
    }).join();
    if (lowered) {
        GTEST_SKIP() << "the nice was lowered whatever RLIMIT_NICE says (CAP_SYS_NICE)";
    }
    EXPECT_FALSE(granted);
    EXPECT_EQ(read.m_policy, SCHED_OTHER);
    EXPECT_EQ(read.m_nice, raised);
    EXPECT_EQ(read.m_state.m_priority, ThreadPriority::Low);
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("nice 0 refused")) << warnings.all();
    }
}

// The level the library set holds only while the thread keeps the nice it set: a nice changed
// behind it reads the level of that nice.
TEST(ThreadPolicyLinux, TheReadBackFollowsANiceChangedBehindTheLibrary) {
    // Nice values above this thread's own, which every thread may take.
    const int own = nice_of_this_thread() + 1;
    const int changed_nice = own + 2;
    if (own < 1 || changed_nice > 18) { GTEST_SKIP() << "the test runs at nice " << own - 1; }
    ThreadState set;
    ThreadState changed;
    bool raised = false;
    std::thread([&] {
        ThreadPolicy policy{.m_priority = ThreadPriority::Normal};
        policy.m_linux.m_nice = own;
        Thread::set_current_policy(policy);
        set = Thread::current_state();
        raised = setpriority(PRIO_PROCESS, 0, changed_nice) == 0;
        changed = Thread::current_state();
    }).join();
    ASSERT_TRUE(raised);
    EXPECT_EQ(set.m_priority, ThreadPriority::Normal);  // the level set, at a nice of its own
    EXPECT_EQ(set.m_linux.m_nice, own);
    EXPECT_EQ(changed.m_priority, ThreadPriority::Low);  // the nice alone
    EXPECT_EQ(changed.m_linux.m_nice, changed_nice);
}

// A SCHED_FIFO thread that is refused a higher priority (RLIMIT_RTPRIO lowered to its own) falls
// back to VeryHigh with the 1 ns slack: from Linux 6.12 on, leaving a real-time policy restores
// the default slack, so the fallback sets it again. Needs rtprio rights: skipped without. Only a
// kernel from 6.12 on fails it without the second set_minimal_timer_slack(); before 6.12 the
// slack set before the request survives.
TEST(ThreadPolicyLinux, ASchedFifoThreadRefusedAHigherPriorityFallsBackWithTheMinimalSlack) {
    if (!kernel_grants_fifo(2)) { GTEST_SKIP() << "SCHED_FIFO refused here (no rtprio rights)"; }
    const SoftLimit at_most_one(RLIMIT_RTPRIO, 1);
    bool parent_fifo = false;
    bool granted = true;
    int slack = -1;
    LinuxReadBack read;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = 1;
        parent_fifo = pthread_setschedparam(pthread_self(), SCHED_FIFO, &params) == 0;
        if (!parent_fifo) { return; }
        ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
        policy.m_linux.m_fifo_priority = 2;
        granted = Thread::set_current_policy(policy);
        slack = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
        read = read_this_thread();
    }).join();
    ASSERT_TRUE(parent_fifo);
    if (kernel_grants_fifo(2)) { GTEST_SKIP() << "SCHED_FIFO 2 granted over RLIMIT_RTPRIO 1"; }
    EXPECT_FALSE(granted);
    EXPECT_EQ(read.m_policy, SCHED_OTHER);
    EXPECT_EQ(slack, 1);
}

// A SCHED_FIFO thread without rtprio rights keeps SCHED_FIFO when its RealTime asks for its own
// priority or a lower one: the kernel grants that without rights (the CHANGELOG's migration for
// an inherited SCHED_FIFO). Needs rtprio rights to start at SCHED_FIFO 2: skipped without.
TEST(ThreadPolicyLinux, ASchedFifoThreadWithoutRtprioKeepsItAtOrBelowItsPriority) {
    if (!kernel_grants_fifo(2)) { GTEST_SKIP() << "SCHED_FIFO refused here (no rtprio rights)"; }
    bool parent_fifo = false;
    bool same = false;
    bool lower = false;
    LinuxReadBack at_same;
    LinuxReadBack at_lower;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = 2;
        parent_fifo = pthread_setschedparam(pthread_self(), SCHED_FIFO, &params) == 0;
        if (!parent_fifo) { return; }
        const SoftLimit no_rtprio(RLIMIT_RTPRIO, 0);
        ThreadPolicy policy{.m_priority = ThreadPriority::RealTime};
        policy.m_linux.m_fifo_priority = 2;
        same = Thread::set_current_policy(policy);
        at_same = read_this_thread();
        policy.m_linux.m_fifo_priority = 1;
        lower = Thread::set_current_policy(policy);
        at_lower = read_this_thread();
    }).join();
    ASSERT_TRUE(parent_fifo);
    EXPECT_TRUE(same);
    EXPECT_EQ(at_same.m_policy, SCHED_FIFO);
    EXPECT_EQ(at_same.m_fifo_priority, 2);
    EXPECT_TRUE(lower);
    EXPECT_EQ(at_lower.m_policy, SCHED_FIFO);
    EXPECT_EQ(at_lower.m_fifo_priority, 1);
    EXPECT_EQ(at_lower.m_state.m_priority, ThreadPriority::RealTime);
}

// Acceptance of tanh-lab/tanh-lib#186: a refused RealTime runs at VeryHigh and the Warning says
// so. RLIMIT_RTPRIO is lowered to 0 for the test, so SCHED_FIFO is refused even where the test
// runs with rtprio rights (not under CAP_SYS_NICE: skipped). VeryHigh's nice -10 is granted where
// the test has the rights to it (the thread policy job); without them the thread keeps the nice
// it inherits, and the Warning says that the fallback was refused too.
TEST(ThreadPolicyLinux, ARefusedRealTimeRunsAtVeryHighAndTheWarningSaysSo) {
    const SoftLimit no_rtprio(RLIMIT_RTPRIO, 0);
    if (kernel_grants_fifo(1)) {
        GTEST_SKIP() << "SCHED_FIFO is granted whatever RLIMIT_RTPRIO says (CAP_SYS_NICE)";
    }
    ThreadWarnings warnings;
    const LinuxReadBack read = read_back({.m_priority = ThreadPriority::RealTime});
    expect_read(read, expected_sched_other(ThreadPriority::VeryHigh, -10));
    const bool fallback_granted = kernel_grants_nice(-10);
    if (fallback_granted) { EXPECT_EQ(read.m_state.m_priority, ThreadPriority::VeryHigh); }
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contains("SCHED_FIFO 4 refused")) << warnings.all();
        EXPECT_TRUE(warnings.contains(fallback_granted
                                          ? "running at VeryHigh, nice -10"
                                          : "the fallback, VeryHigh at nice -10, was refused too"))
            << warnings.all();
    }
}

#endif

#if defined(_WIN32)

TEST(ThreadPolicyWindows, EachLevelHasItsThreadPriority) {
    struct Case {
        ThreadPriority m_level;
        int m_native;
    };
    for (const Case& c : {Case{ThreadPriority::RealTime, THREAD_PRIORITY_TIME_CRITICAL},
                          Case{ThreadPriority::VeryHigh, THREAD_PRIORITY_HIGHEST},
                          Case{ThreadPriority::High, THREAD_PRIORITY_ABOVE_NORMAL},
                          Case{ThreadPriority::Normal, THREAD_PRIORITY_NORMAL},
                          Case{ThreadPriority::Low, THREAD_PRIORITY_BELOW_NORMAL}}) {
        SCOPED_TRACE(thl::core::to_string(c.m_level));
        int native = 0;
        ThreadState state;
        Thread thread;
        ASSERT_TRUE(thread.start({.m_policy = {.m_priority = c.m_level}}, [&](const Thread&) {
            native = GetThreadPriority(GetCurrentThread());
            state = Thread::current_state();
        }));
        thread.join();
        EXPECT_EQ(native, c.m_native);
        EXPECT_EQ(state.m_priority, c.m_level);
    }
}

// Background is background mode, which the next level leaves.
TEST(ThreadPolicyWindows, BackgroundModeIsLeftForTheNextLevel) {
    bool background_granted = false;
    bool normal_granted = false;
    ThreadState background;
    ThreadState normal;
    int native = 0;
    std::thread([&] {
        // Twice: the second call finds the thread in background mode already.
        Thread::set_current_policy({.m_priority = ThreadPriority::Background});
        background_granted = Thread::set_current_policy({.m_priority = ThreadPriority::Background});
        background = Thread::current_state();
        normal_granted = Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
        normal = Thread::current_state();
        native = GetThreadPriority(GetCurrentThread());
    }).join();
    EXPECT_TRUE(background_granted);
    EXPECT_EQ(background.m_priority, ThreadPriority::Background);
    EXPECT_TRUE(normal_granted);
    EXPECT_EQ(normal.m_priority, ThreadPriority::Normal);
    EXPECT_EQ(native, THREAD_PRIORITY_NORMAL);
}

// A thread priority below every level's, set some other way, reads Background.
TEST(ThreadPolicyWindows, LowestAndIdleReadBackground) {
    for (const int native : {THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_IDLE}) {
        SCOPED_TRACE(native);
        bool set = false;
        ThreadState state;
        std::thread([&] {
            set = SetThreadPriority(GetCurrentThread(), native) != 0;
            state = Thread::current_state();
        }).join();
        ASSERT_TRUE(set);
        EXPECT_EQ(state.m_priority, ThreadPriority::Background);
    }
}

#endif

#if defined(__APPLE__)

TEST(ThreadPolicyApple, EachLevelBelowRealTimeHasItsQosClass) {
    struct Case {
        ThreadPriority m_level;
        qos_class_t m_qos;
    };
    for (const Case& c : {Case{ThreadPriority::VeryHigh, QOS_CLASS_USER_INTERACTIVE},
                          Case{ThreadPriority::High, QOS_CLASS_USER_INITIATED},
                          Case{ThreadPriority::Normal, QOS_CLASS_DEFAULT},
                          Case{ThreadPriority::Low, QOS_CLASS_UTILITY},
                          Case{ThreadPriority::Background, QOS_CLASS_BACKGROUND}}) {
        SCOPED_TRACE(thl::core::to_string(c.m_level));
        ThreadOptions options;
        options.m_policy.m_priority = c.m_level;
        const Observed observed = observe(options);
        EXPECT_EQ(observed.m_qos, static_cast<unsigned>(c.m_qos));
        EXPECT_EQ(observed.m_state.m_priority, c.m_level);
        EXPECT_EQ(observed.m_state.m_apple.m_qos_class, static_cast<unsigned>(c.m_qos));
        EXPECT_EQ(observed.m_state.m_apple.m_relative_priority, 0);
        EXPECT_FALSE(observed.m_state.m_apple.m_time_constraint_set);
    }
}

TEST(ThreadPolicyApple, TheRelativePriorityIsReadBack) {
    ThreadOptions options;
    options.m_policy.m_priority = ThreadPriority::Low;
    options.m_policy.m_apple.m_relative_priority = -4;
    const Observed observed = observe(options);
    EXPECT_EQ(observed.m_state.m_priority, ThreadPriority::Low);
    EXPECT_EQ(observed.m_state.m_apple.m_qos_class, static_cast<unsigned>(QOS_CLASS_UTILITY));
    EXPECT_EQ(observed.m_state.m_apple.m_relative_priority, -4);
}

#endif
