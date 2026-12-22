// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "tanh/core/threading/Thread.h"

#if defined(__APPLE__)
#include <pthread/qos.h>
#elif defined(__linux__)
#include <sched.h>
#include <sys/prctl.h>
#endif

using thl::core::AppleThreadState;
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
