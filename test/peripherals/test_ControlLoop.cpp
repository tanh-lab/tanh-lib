#include <gtest/gtest.h>
#include <tanh/core/Clock.h>
#include <tanh/peripherals/ControlLoop.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <thread>
#include <vector>

using thl::peripherals::ControlLoop;
using namespace std::chrono_literals;

TEST(ControlLoop, HundredTicksAtFourMillisecondsTakeFourTenthsOfASecond) {
    ControlLoop loop(4ms);
    std::vector<double> times;
    times.reserve(100);
    const auto started = std::chrono::steady_clock::now();
    loop.run([&](double now_s) {
        times.push_back(now_s);
        if (times.size() == 100) { loop.request_stop(); }
    });
    const double elapsed_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    ASSERT_EQ(times.size(), 100u);
    // The first tick runs at once, the hundredth 99 periods later.
    EXPECT_NEAR(times.back() - times.front(), 0.396, 0.04);
    EXPECT_NEAR(elapsed_s, 0.4, 0.04);
    for (size_t i = 1; i < times.size(); ++i) { EXPECT_GT(times[i], times[i - 1]); }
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
        if (times.size() == 3) { std::this_thread::sleep_for(9ms); }  // past 4 deadlines
        if (times.size() == 10) { loop.request_stop(); }
    });
    EXPECT_GE(loop.overruns(), 4u);
    EXPECT_LE(loop.overruns(), 8u);  // slack for a loaded machine
    // No burst after the slow tick: the next one waits for the grid.
    ASSERT_EQ(times.size(), 10u);
    EXPECT_GE(times[3] - times[2], 0.009);
    EXPECT_GE(times[4] - times[3], 0.0015);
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
    EXPECT_LT(times[4] - times[3], 0.015);
    EXPECT_GE(times[5] - times[4], 0.019);
    EXPECT_GE(times[6] - times[5], 0.019);
}

TEST(ControlLoop, PeriodIsAtLeastAMicrosecond) {
    ControlLoop loop(0ns);
    EXPECT_EQ(loop.period(), 1us);
    loop.set_period(-5ms);
    EXPECT_EQ(loop.period(), 1us);
}
