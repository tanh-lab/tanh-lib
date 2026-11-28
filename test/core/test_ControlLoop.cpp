#include <gtest/gtest.h>
#include <tanh/core/Clock.h>
#include <tanh/core/ControlLoop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <thread>
#include <vector>

using thl::core::ControlLoop;
using namespace std::chrono_literals;

// How late a tick starts after its deadline is the machine's wake-up latency: well under a
// millisecond on an idle machine, but several periods on a loaded one (on a macOS CI runner,
// 4 to 12 ms behind a 4 ms grid, skipping two deadlines a tick). So these tests check every
// tick against the loop's grid of absolute deadlines, which holds however late the wake-ups
// come, and compare the latency with the platform's own sleep instead of a fixed bound.

namespace {

/// What one tick saw.
struct Tick {
    int64_t m_start_ns = 0;         ///< The loop's now_s, in nanoseconds.
    int64_t m_end_ns = 0;           ///< thl::core::uptime_ns() as the tick returns.
    uint64_t m_skipped_before = 0;  ///< overruns() during the tick.
};

/// The slack of comparisons with a deadline: now_s comes as a double.
constexpr int64_t k_rounding_ns = 1000;

/// Keeps the thread busy for @p duration: a slow tick whose length does not depend on the
/// platform's sleep resolution.
void busy_wait(std::chrono::nanoseconds duration) {
    const auto end = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < end) {
        // spin
    }
}

/// Runs @p loop for @p count ticks and records them. @p body(index) runs inside each tick.
std::vector<Tick> run_ticks(ControlLoop& loop,
                            size_t count,
                            const std::function<void(size_t)>& body = {}) {
    std::vector<Tick> ticks;
    ticks.reserve(count);
    loop.run([&](double now_s) {
        Tick tick;
        tick.m_start_ns = std::llround(now_s * 1e9);
        tick.m_skipped_before = loop.overruns();
        if (body) { body(ticks.size()); }
        if (ticks.size() + 1 == count) { loop.request_stop(); }
        ticks.push_back(tick);
        ticks.back().m_end_ns = thl::core::uptime_ns();  // last, right before run() reads the clock
    });
    return ticks;
}

/// The deadline of tick @p k on the grid @p origin_ns + n * @p period that starts at tick
/// @p first: n counts the ticks since @p first and the deadlines skipped since.
int64_t deadline_of(const std::vector<Tick>& ticks,
                    size_t first,
                    size_t k,
                    int64_t origin_ns,
                    std::chrono::nanoseconds period) {
    const auto n = static_cast<int64_t>(k - first) +
                   static_cast<int64_t>(ticks[k].m_skipped_before - ticks[first].m_skipped_before);
    return origin_ns + n * period.count();
}

/// Checks ticks @p first .. @p last against the grid that starts at tick @p first:
/// - no tick starts before its deadline;
/// - a deadline that passes while a tick runs is skipped, not made up: the next deadline lies
///   after the end of the tick;
/// - a deadline is skipped only once it has passed: the last one skipped lies before the end
///   of the tick, give or take a quarter period for the instructions between the end of the
///   tick and run() reading the clock.
void expect_on_grid(const std::vector<Tick>& ticks,
                    size_t first,
                    size_t last,
                    int64_t origin_ns,
                    std::chrono::nanoseconds period) {
    const int64_t period_ns = period.count();
    for (size_t k = first; k <= last; ++k) {
        const int64_t deadline = deadline_of(ticks, first, k, origin_ns, period);
        EXPECT_GE(ticks[k].m_start_ns + k_rounding_ns, deadline)
            << "tick " << k << " starts before its deadline";
        if (k == last) { break; }
        const int64_t next = deadline_of(ticks, first, k + 1, origin_ns, period);
        EXPECT_GT(next + k_rounding_ns, ticks[k].m_end_ns)
            << "tick " << k + 1 << " makes up a deadline that passed during tick " << k;
        EXPECT_LE(next - period_ns, ticks[k].m_end_ns + period_ns / 4)
            << "a deadline after tick " << k << " is skipped before it passed";
    }
}

int64_t median(std::vector<int64_t> values) {
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

}  // namespace

TEST(ControlLoop, HundredTicksFallOnTheDeadlineGrid) {
    ControlLoop loop(4ms);
    const auto ticks = run_ticks(loop, 100);
    ASSERT_EQ(ticks.size(), 100u);
    for (size_t i = 1; i < ticks.size(); ++i) {
        EXPECT_GT(ticks[i].m_start_ns, ticks[i - 1].m_start_ns);
    }
    // The first tick runs at once and starts the grid; the hundredth is 99 periods later plus
    // one for every deadline skipped, each of which had passed.
    expect_on_grid(ticks, 0, ticks.size() - 1, ticks.front().m_start_ns, 4ms);
    EXPECT_EQ(ticks.front().m_skipped_before, 0u);
    EXPECT_EQ(loop.overruns(), ticks.back().m_skipped_before);  // none after the last tick
}

TEST(ControlLoop, WakesAsPromptlyAsThePlatformsSleep) {
    // The loop's ticks against plain sleep_for() of one period on a second thread at the same
    // time, on the same machine under the same load: the median lateness of the ticks may not
    // be much worse. (On Windows, where sleep_for() waits for the 15.6 ms system timer and the
    // loop on a high-resolution timer, it is much better.)
    constexpr auto k_period = 4ms;
    std::vector<int64_t> sleep_lateness;
    sleep_lateness.reserve(400);
    std::atomic<bool> loop_done{false};
    auto sleeping = std::async(std::launch::async, [&] {
        while (!loop_done.load() && sleep_lateness.size() < sleep_lateness.capacity()) {
            const auto before = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(k_period);
            const auto slept = std::chrono::steady_clock::now() - before;
            sleep_lateness.push_back(
                std::chrono::duration_cast<std::chrono::nanoseconds>(slept - k_period).count());
        }
    });

    ControlLoop loop(k_period);
    const auto ticks = run_ticks(loop, 100);
    loop_done = true;
    sleeping.get();

    ASSERT_EQ(ticks.size(), 100u);
    ASSERT_FALSE(sleep_lateness.empty());
    std::vector<int64_t> tick_lateness;
    for (size_t k = 1; k < ticks.size(); ++k) {
        tick_lateness.push_back(ticks[k].m_start_ns -
                                deadline_of(ticks, 0, k, ticks.front().m_start_ns, k_period));
    }
    const int64_t loop_median = median(tick_lateness);
    const int64_t sleep_median = median(sleep_lateness);
    EXPECT_LE(loop_median, 2 * sleep_median + 1'000'000)
        << "median lateness: ticks " << loop_median << " ns, sleep_for() " << sleep_median << " ns";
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
    // Until the loop runs, which a loaded machine may delay by far more than a period.
    const auto give_up = std::chrono::steady_clock::now() + 5s;
    while (ticks.load() < 3 && std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(1ms);
    }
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
    const auto ticks = run_ticks(loop, 10, [](size_t index) {
        if (index == 2) { busy_wait(9ms); }  // past 4 deadlines
    });
    ASSERT_EQ(ticks.size(), 10u);
    EXPECT_GE(ticks[3].m_start_ns - ticks[2].m_start_ns, 9'000'000);
    // The slow tick ends at least 9 ms after its deadline: the 4 deadlines in between are
    // skipped (more if it started late), and the next tick runs on the grid after them.
    EXPECT_GE(ticks[3].m_skipped_before - ticks[2].m_skipped_before, 4u);
    expect_on_grid(ticks, 0, ticks.size() - 1, ticks.front().m_start_ns, 2ms);
    EXPECT_EQ(loop.overruns(), ticks.back().m_skipped_before);
}

TEST(ControlLoop, SetPeriodAppliesFromTheNextTick) {
    ControlLoop loop(2ms);
    const auto ticks = run_ticks(loop, 7, [&](size_t index) {
        if (index == 4) { loop.set_period(20ms); }
    });
    ASSERT_EQ(ticks.size(), 7u);
    EXPECT_EQ(loop.period(), 20ms);
    // Ticks 0 to 4 on the 2 ms grid; from tick 4's deadline on, the grid is 20 ms apart.
    expect_on_grid(ticks, 0, 4, ticks.front().m_start_ns, 2ms);
    const int64_t fifth_deadline = deadline_of(ticks, 0, 4, ticks.front().m_start_ns, 2ms);
    expect_on_grid(ticks, 4, 6, fifth_deadline, 20ms);
}

TEST(ControlLoop, PeriodIsAtLeastAMicrosecond) {
    ControlLoop loop(0ns);
    EXPECT_EQ(loop.period(), 1us);
    loop.set_period(-5ms);
    EXPECT_EQ(loop.period(), 1us);
}
