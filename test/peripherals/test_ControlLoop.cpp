#include <gtest/gtest.h>
#include <tanh/core/Clock.h>
#include <tanh/peripherals/ControlLoop.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <thread>
#include <vector>

using thl::peripherals::ControlLoop;
using namespace std::chrono_literals;

namespace {

/// Keeps the thread busy for @p duration: a slow tick whose length does not depend on the
/// platform's sleep resolution.
void busy_wait(std::chrono::nanoseconds duration) {
    const auto end = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < end) {
        // spin
    }
}

}  // namespace

TEST(ControlLoop, HundredTicksAtFourMillisecondsTakeFourTenthsOfASecond) {
    ControlLoop loop(4ms);
    std::vector<double> times;
    times.reserve(100);
    loop.run([&](double now_s) {
        times.push_back(now_s);
        if (times.size() == 100) { loop.request_stop(); }
    });
    ASSERT_EQ(times.size(), 100u);
    for (size_t i = 1; i < times.size(); ++i) { EXPECT_GT(times[i], times[i - 1]); }
    // The first tick runs at once, the hundredth 99 periods later: 0.4 s. A wake-up that a
    // loaded machine delays past the next deadline skips that deadline (it is counted, not
    // made up), so the grid stays exact as (99 + skipped) periods, and few may be skipped.
    const uint64_t skipped = loop.overruns();
    EXPECT_LE(skipped, 10u);
    const double expected_s = (99.0 + static_cast<double>(skipped)) * 0.004;
    EXPECT_NEAR(times.back() - times.front(), expected_s, 0.1 * expected_s);
}

TEST(ControlLoop, NowIsTheUptimeClockInSeconds) {
    ControlLoop loop(1ms);
    double now_s = 0.0;
    double uptime_s = 0.0;
    loop.run([&](double now) {
        now_s = now;
        uptime_s = static_cast<double>(thl::core::uptime_ns()) * 1e-9;
        loop.request_stop();
    });
    EXPECT_LE(now_s, uptime_s);
    EXPECT_NEAR(now_s, uptime_s, 0.01);
}

TEST(ControlLoop, RequestStopFromAnotherThreadEndsRun) {
    ControlLoop loop(4ms);
    std::atomic<int> ticks{0};
    auto running =
        std::async(std::launch::async, [&] { loop.run([&](double) { ticks.fetch_add(1); }); });
    std::this_thread::sleep_for(50ms);
    EXPECT_FALSE(loop.stop_requested());
    loop.request_stop();
    EXPECT_TRUE(loop.stop_requested());
    ASSERT_EQ(running.wait_for(1s), std::future_status::ready);
    EXPECT_GT(ticks.load(), 0);
}

TEST(ControlLoop, RequestStopEndsALongPeriodEarly) {
    ControlLoop loop(10s);
    auto running = std::async(std::launch::async, [&] { loop.run([](double) {}); });
    std::this_thread::sleep_for(20ms);
    const auto requested = std::chrono::steady_clock::now();
    loop.request_stop();
    ASSERT_EQ(running.wait_for(1s), std::future_status::ready);
    EXPECT_LT(std::chrono::steady_clock::now() - requested, 200ms);
}

TEST(ControlLoop, StopBeforeRunMeansNoTick) {
    ControlLoop loop(1ms);
    loop.request_stop();
    int ticks = 0;
    loop.run([&](double) { ++ticks; });
    EXPECT_EQ(ticks, 0);
}

TEST(ControlLoop, ASlowTickCountsOverrunsAndIsNotMadeUp) {
    ControlLoop loop(2ms);
    std::vector<double> times;
    loop.run([&](double now_s) {
        times.push_back(now_s);
        if (times.size() == 3) { busy_wait(9ms); }  // past 4 deadlines
        if (times.size() == 10) { loop.request_stop(); }
    });
    const uint64_t skipped = loop.overruns();
    EXPECT_GE(skipped, 4u);
    EXPECT_LE(skipped, 10u);  // a late start of the slow tick misses more
    ASSERT_EQ(times.size(), 10u);
    EXPECT_GE(times[3] - times[2], 0.009);
    // Not made up: the skipped deadlines pass without a tick, so the ten ticks span
    // 9 + skipped periods (plus the last tick's wake-up latency). Ticks run in a burst after
    // the slow one would span fewer.
    const double periods = (times.back() - times.front()) / 0.002;
    EXPECT_GT(periods, 9.0 + static_cast<double>(skipped) - 0.25);
    EXPECT_LT(periods, 9.0 + static_cast<double>(skipped) + 5.0);
}

TEST(ControlLoop, SetPeriodAppliesFromTheNextTick) {
    ControlLoop loop(2ms);
    std::vector<double> times;
    loop.run([&](double now_s) {
        times.push_back(now_s);
        if (times.size() == 5) { loop.set_period(20ms); }
        if (times.size() == 7) { loop.request_stop(); }
    });
    ASSERT_EQ(times.size(), 7u);
    EXPECT_EQ(loop.period(), 20ms);
    // Four periods of 2 ms, then two of 20 ms (each give or take a wake-up latency).
    EXPECT_LT(times[4] - times[0], 0.025);
    EXPECT_GT(times[6] - times[4], 0.035);
}

TEST(ControlLoop, PeriodIsAtLeastAMicrosecond) {
    ControlLoop loop(0ns);
    EXPECT_EQ(loop.period(), 1us);
    loop.set_period(-5ms);
    EXPECT_EQ(loop.period(), 1us);
}
