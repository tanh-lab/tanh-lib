// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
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
    bool contain(const std::string& text) {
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

TEST(Thread, CurrentThreadHelpersDoNotThrow) {
    Thread::set_current_name("thl-test-main");
    Thread::set_current_policy({.m_priority = ThreadPriority::Low});
    Thread::set_current_policy({.m_priority = ThreadPriority::Normal});
    EXPECT_FALSE(Thread::set_current_name(nullptr));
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

    // The state names its level first, on every OS.
    const ThreadState state = Thread::current_state();
    EXPECT_EQ(to_string(state).rfind(to_string(state.m_priority), 0), 0U) << to_string(state);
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
    const std::vector<Case> cases = {
        {with_linux(ThreadPriority::Low, {.m_fifo_priority = 10}), "m_linux.m_fifo_priority 10"},
        {with_linux(ThreadPriority::RealTime, {.m_fifo_priority = 100}),
         "m_linux.m_fifo_priority 100"},
        {with_linux(ThreadPriority::RealTime, {.m_fifo_priority = -1}),
         "m_linux.m_fifo_priority -1"},
        {with_linux(ThreadPriority::Normal, {.m_nice = -21}), "m_linux.m_nice -21"},
        {with_linux(ThreadPriority::High, {.m_nice = 20}), "m_linux.m_nice 20"},
        {with_linux(ThreadPriority::Background, {.m_nice = 5}), "m_linux.m_nice 5"},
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
        std::thread([&] {
            before = Thread::current_state();
            granted = Thread::set_current_policy(c.m_policy);
            after = Thread::current_state();
        }).join();
        EXPECT_FALSE(granted);
        EXPECT_EQ(before, after) << thl::core::to_string(before) << " became "
                                 << thl::core::to_string(after);
        if constexpr (k_warnings_compiled) {
            EXPECT_TRUE(warnings.contain(c.m_warning)) << warnings.all();
            EXPECT_TRUE(warnings.contain("the thread keeps its scheduling")) << warnings.all();
        }
        warnings.clear();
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

// Out of the kernel's range: refused (never clamped), the thread runs at VeryHigh
// (QOS_CLASS_USER_INTERACTIVE), the one fallback, and runs its body.
TEST(ThreadRealtime, RefusedRequestFallsBackToVeryHighAndRuns) {
    struct Case {
        double m_period_ms;
        double m_computation_ms;
        double m_constraint_ms;
        const char* m_what;
    };
    for (const auto& c : {Case{0.0, 60.0, 70.0, "computation above 50 ms"},
                          Case{0.0, 0.01, 1.0, "computation below 0.05 ms"},
                          Case{0.0, 5.0, 4.0, "constraint below computation"},
                          Case{-1.0, 5.0, 10.0, "negative period"},
                          Case{0.0, 5.0, 1.0e9, "constraint beyond the 32-bit field"}}) {
        SCOPED_TRACE(c.m_what);
        RealtimeConstraint realtime;
        realtime.m_period_ms = c.m_period_ms;
        realtime.m_computation_ms = c.m_computation_ms;
        realtime.m_constraint_ms = c.m_constraint_ms;
        const Observed observed = observe(realtime_options(realtime));
        EXPECT_TRUE(observed.m_ran);
        EXPECT_EQ(observed.m_state.m_priority, ThreadPriority::VeryHigh);
        EXPECT_FALSE(observed.m_state.m_apple.m_time_constraint_set);
        EXPECT_FALSE(observed.m_state.m_apple.m_running_realtime);
        EXPECT_EQ(observed.m_qos, static_cast<unsigned>(QOS_CLASS_USER_INTERACTIVE));
    }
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

bool kernel_grants_fifo(int priority) {
    bool granted = false;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = priority;
        granted = pthread_setschedparam(pthread_self(), SCHED_FIFO, &params) == 0;
    }).join();
    return granted;
}

bool kernel_grants_nice(int nice) {
    bool granted = false;
    std::thread([&] { granted = setpriority(PRIO_PROCESS, 0, nice) == 0; }).join();
    return granted;
}

// ThreadState's table for a thread that runs neither a real-time policy nor SCHED_IDLE.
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

// What a Thread started with `policy` reads back, from the kernel and from current_state().
LinuxReadBack read_back(const ThreadPolicy& policy) {
    LinuxReadBack read;
    Thread thread;
    const auto body = [&](const Thread&) {
        read.m_policy = sched_getscheduler(0);
        sched_param params{};
        sched_getparam(0, &params);
        read.m_fifo_priority = params.sched_priority;
        read.m_nice = nice_of_this_thread();
        read.m_state = Thread::current_state();
    };
    EXPECT_TRUE(thread.start({.m_policy = policy, .m_name = "thl-test-policy"}, body));
    thread.join();
    return read;
}

// A level that runs SCHED_OTHER at `nice`: that nice if the kernel grants it, else the one the
// thread inherits from this thread.
LinuxReadBack expected_fair(int nice) {
    LinuxReadBack expected;
    expected.m_policy = SCHED_OTHER;
    expected.m_fifo_priority = 0;
    expected.m_nice = kernel_grants_nice(nice) ? nice : nice_of_this_thread();
    expected.m_state.m_priority = level_of_nice(expected.m_nice);
    return expected;
}

void expect_read_back(const ThreadPolicy& policy, const LinuxReadBack& expected) {
    SCOPED_TRACE(thl::core::to_string(policy));
    const LinuxReadBack read = read_back(policy);
    EXPECT_EQ(read.m_policy, expected.m_policy);
    EXPECT_EQ(read.m_fifo_priority, expected.m_fifo_priority);
    EXPECT_EQ(read.m_nice, expected.m_nice);
    // current_state() reads the same and names the level the table gives.
    EXPECT_EQ(read.m_state.m_priority, expected.m_state.m_priority)
        << thl::core::to_string(read.m_state);
    EXPECT_EQ(read.m_state.m_linux.m_policy, read.m_policy);
    EXPECT_EQ(read.m_state.m_linux.m_fifo_priority, read.m_fifo_priority);
    EXPECT_EQ(read.m_state.m_linux.m_nice, read.m_nice);
}

// RLIMIT_RTPRIO's soft limit lowered for the scope, the hard limit kept so it can be raised back.
class SoftRtprioLimit {
public:
    explicit SoftRtprioLimit(rlim_t soft) {
        getrlimit(RLIMIT_RTPRIO, &m_saved);
        rlimit lowered = m_saved;
        lowered.rlim_cur = soft;
        setrlimit(RLIMIT_RTPRIO, &lowered);
    }
    ~SoftRtprioLimit() { setrlimit(RLIMIT_RTPRIO, &m_saved); }
    SoftRtprioLimit(const SoftRtprioLimit&) = delete;
    SoftRtprioLimit& operator=(const SoftRtprioLimit&) = delete;
    SoftRtprioLimit(SoftRtprioLimit&&) = delete;
    SoftRtprioLimit& operator=(SoftRtprioLimit&&) = delete;

private:
    rlimit m_saved{};
};

}  // namespace

TEST(ThreadPolicyLinux, EachLevelReadsBackItsMapping) {
    const int inherited = nice_of_this_thread();
    {
        // SCHED_IDLE needs no rights; its nice is the inherited one.
        LinuxReadBack expected;
        expected.m_policy = SCHED_IDLE;
        expected.m_fifo_priority = 0;
        expected.m_nice = inherited;
        expected.m_state.m_priority = ThreadPriority::Background;
        expect_read_back({.m_priority = ThreadPriority::Background}, expected);
    }
    expect_read_back({.m_priority = ThreadPriority::Low}, expected_fair(10));
    expect_read_back({.m_priority = ThreadPriority::Normal}, expected_fair(0));
    expect_read_back({.m_priority = ThreadPriority::High}, expected_fair(-5));
    expect_read_back({.m_priority = ThreadPriority::VeryHigh}, expected_fair(-10));
    if (kernel_grants_fifo(LinuxThreadPolicy::k_default_fifo_priority)) {
        LinuxReadBack expected;
        expected.m_policy = SCHED_FIFO;
        expected.m_fifo_priority = LinuxThreadPolicy::k_default_fifo_priority;
        expected.m_nice = inherited;
        expected.m_state.m_priority = ThreadPriority::RealTime;
        expect_read_back({.m_priority = ThreadPriority::RealTime}, expected);
    } else {
        // The one fallback: VeryHigh.
        expect_read_back({.m_priority = ThreadPriority::RealTime}, expected_fair(-10));
    }
}

TEST(ThreadPolicyLinux, TheFieldsReplaceTheLaddersValues) {
    const int inherited = nice_of_this_thread();
    ThreadPolicy realtime{.m_priority = ThreadPriority::RealTime};
    realtime.m_linux = {.m_fifo_priority = 10, .m_nice = -3};
    if (kernel_grants_fifo(10)) {
        LinuxReadBack expected;
        expected.m_policy = SCHED_FIFO;
        expected.m_fifo_priority = 10;
        expected.m_nice = inherited;
        expected.m_state.m_priority = ThreadPriority::RealTime;
        expect_read_back(realtime, expected);
    } else {
        // The fallback runs at the policy's nice, and reads back the level it lies in.
        expect_read_back(realtime, expected_fair(-3));
    }
    for (const int nice : {-7, 3, 15}) {
        ThreadPolicy policy{.m_priority = ThreadPriority::Normal};
        policy.m_linux.m_nice = nice;
        expect_read_back(policy, expected_fair(nice));
    }
}

// Acceptance of tanh-lab/tanh-lib#186: Normal is set, not inherited. A thread created from a
// SCHED_FIFO thread inherits SCHED_FIFO (the control below); a Normal Thread created there runs
// SCHED_OTHER. Needs SCHED_FIFO for the parent: skipped without rtprio rights.
TEST(ThreadPolicyLinux, ANormalThreadCreatedFromASchedFifoThreadRunsSchedOther) {
    bool parent_fifo = false;
    int inherited_policy = -1;
    LinuxReadBack read;
    std::thread([&] {
        sched_param params{};
        params.sched_priority = 1;
        parent_fifo = pthread_setschedparam(pthread_self(), SCHED_FIFO, &params) == 0;
        if (!parent_fifo) { return; }
        std::thread([&] { inherited_policy = sched_getscheduler(0); }).join();
        read = read_back({.m_priority = ThreadPriority::Normal});
    }).join();
    if (!parent_fifo) {
        GTEST_SKIP() << "SCHED_FIFO refused here (no rtprio rights); the build_test workflow's "
                        "thread policy job runs this test with them";
    }
    EXPECT_EQ(inherited_policy, SCHED_FIFO);
    EXPECT_EQ(read.m_policy, SCHED_OTHER);
    EXPECT_EQ(read.m_fifo_priority, 0);
    EXPECT_EQ(read.m_nice, expected_fair(0).m_nice);
    EXPECT_EQ(read.m_state.m_priority, level_of_nice(read.m_nice));
}

// The same without rights: a thread created from a SCHED_BATCH thread inherits SCHED_BATCH, a
// Normal Thread created there runs SCHED_OTHER.
TEST(ThreadPolicyLinux, ANormalThreadCreatedFromASchedBatchThreadRunsSchedOther) {
    bool parent_batch = false;
    int inherited_policy = -1;
    LinuxReadBack read;
    std::thread([&] {
        const sched_param params{};
        parent_batch = pthread_setschedparam(pthread_self(), SCHED_BATCH, &params) == 0;
        if (!parent_batch) { return; }
        std::thread([&] { inherited_policy = sched_getscheduler(0); }).join();
        read = read_back({.m_priority = ThreadPriority::Normal});
    }).join();
    ASSERT_TRUE(parent_batch);
    EXPECT_EQ(inherited_policy, SCHED_BATCH);
    EXPECT_EQ(read.m_policy, SCHED_OTHER);
    EXPECT_EQ(read.m_state.m_linux.m_policy, SCHED_OTHER);
}

// Acceptance of tanh-lab/tanh-lib#186: a refused RealTime runs at VeryHigh and the Warning says
// so. RLIMIT_RTPRIO is lowered to 0 for the test, so SCHED_FIFO is refused even where the test
// runs with rtprio rights (not under CAP_SYS_NICE: skipped). VeryHigh's nice -10 is granted where
// the test has the rights to it (the thread policy job); without them the thread keeps the nice
// it inherits, with a second Warning.
TEST(ThreadPolicyLinux, ARefusedRealTimeRunsAtVeryHighAndTheWarningSaysSo) {
    const SoftRtprioLimit no_rtprio(0);
    if (kernel_grants_fifo(1)) {
        GTEST_SKIP() << "SCHED_FIFO is granted whatever RLIMIT_RTPRIO says (CAP_SYS_NICE)";
    }
    ThreadWarnings warnings;
    const LinuxReadBack read = read_back({.m_priority = ThreadPriority::RealTime});
    const LinuxReadBack expected = expected_fair(-10);
    EXPECT_EQ(read.m_policy, SCHED_OTHER);
    EXPECT_EQ(read.m_nice, expected.m_nice);
    EXPECT_EQ(read.m_state.m_priority, expected.m_state.m_priority);
    if (kernel_grants_nice(-10)) { EXPECT_EQ(read.m_state.m_priority, ThreadPriority::VeryHigh); }
    if constexpr (k_warnings_compiled) {
        EXPECT_TRUE(warnings.contain("SCHED_FIFO 4 refused")) << warnings.all();
        EXPECT_TRUE(warnings.contain("running at VeryHigh, nice -10")) << warnings.all();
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
