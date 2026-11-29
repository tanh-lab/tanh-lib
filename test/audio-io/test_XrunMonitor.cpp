// The xrun counts behind AudioDeviceManager::xrun_counts() (src/audio-io/XrunMonitor.h): which
// of miniaudio's ALSA log messages are xruns, and that an xrun is counted for the role whose
// device runs on the thread that reports it. No backend here xruns on demand, so the threads
// stand in for the devices' threads. Then the late callbacks behind late_callback_count().
#include <gtest/gtest.h>
#include <tanh/audio-io/AudioDeviceManager.h>

#include <cstdint>
#include <optional>
#include <thread>
#include <utility>

#include "XrunMonitor.h"

using thl::AudioDeviceManager;
using thl::audio_io::alsa_xrun_from_log;
using thl::audio_io::RoleTiming;
using thl::audio_io::XrunMonitor;
using thl::audio_io::XrunSide;
using DeviceRole = AudioDeviceManager::DeviceRole;
using XrunCounts = AudioDeviceManager::XrunCounts;

TEST(AlsaXrunLog, TheTwoEpipeMessagesAreTheXruns) {
    EXPECT_EQ(alsa_xrun_from_log("EPIPE (write)\n"), std::optional(XrunSide::Playback));
    EXPECT_EQ(alsa_xrun_from_log("EPIPE (read)\n"), std::optional(XrunSide::Capture));
}

TEST(AlsaXrunLog, NothingElseIsAnXrun) {
    // What miniaudio 0.11.24 logs around them, and near misses.
    EXPECT_EQ(alsa_xrun_from_log("[ALSA] Failed to recover device after underrun."), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log("[ALSA] Failed to start device after underrun."), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log("[ALSA] POLLIN set for wakeupfd\n"), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log("EPIPE (write)"), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log("EPIPE (read)\nmore"), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log(""), std::nullopt);
    EXPECT_EQ(alsa_xrun_from_log(nullptr), std::nullopt);
}

TEST(XrunMonitor, StartsAtZero) {
    const XrunMonitor monitor;
    for (const DeviceRole role : {DeviceRole::Playback, DeviceRole::Capture, DeviceRole::Duplex}) {
        EXPECT_EQ(monitor.xruns(role), XrunCounts{});
    }
}

TEST(XrunMonitor, CountsForTheRoleWhoseDeviceRunsOnTheThread) {
    XrunMonitor monitor;
    std::thread playback([&monitor] {
        monitor.device_started(DeviceRole::Playback);
        monitor.count(XrunSide::Playback);
        monitor.count(XrunSide::Playback);
    });
    std::thread duplex([&monitor] {
        monitor.device_started(DeviceRole::Duplex);
        monitor.count(XrunSide::Capture);
        monitor.count(XrunSide::Playback);
        monitor.count(XrunSide::Capture);
    });
    playback.join();
    duplex.join();

    EXPECT_EQ(monitor.xruns(DeviceRole::Playback), (XrunCounts{.m_underruns = 2, .m_overruns = 0}));
    EXPECT_EQ(monitor.xruns(DeviceRole::Duplex), (XrunCounts{.m_underruns = 1, .m_overruns = 2}));
    EXPECT_EQ(monitor.xruns(DeviceRole::Capture), XrunCounts{});
}

TEST(XrunMonitor, AnXrunOnAThreadWithoutADeviceIsNotCounted) {
    XrunMonitor monitor;
    std::thread capture([&monitor] { monitor.device_started(DeviceRole::Capture); });
    capture.join();
    monitor.count(XrunSide::Capture);  // this thread runs no device
    monitor.count(XrunSide::Playback);
    for (const DeviceRole role : {DeviceRole::Playback, DeviceRole::Capture, DeviceRole::Duplex}) {
        EXPECT_EQ(monitor.xruns(role), XrunCounts{});
    }
}

TEST(XrunMonitor, AStartedDeviceKeepsItsThreadThroughAStopAndStart) {
    XrunMonitor monitor;
    std::thread capture([&monitor] {
        monitor.device_started(DeviceRole::Capture);
        monitor.count(XrunSide::Capture);
        monitor.device_started(DeviceRole::Capture);  // started again on the same thread
        monitor.count(XrunSide::Capture);
    });
    capture.join();
    EXPECT_EQ(monitor.xruns(DeviceRole::Capture), (XrunCounts{.m_underruns = 0, .m_overruns = 2}));
}

TEST(XrunMonitor, ResetClearsTheCountsAndTheThreads) {
    XrunMonitor monitor;
    monitor.device_started(DeviceRole::Playback);  // this thread, as the playback device's
    monitor.count(XrunSide::Playback);
    ASSERT_EQ(monitor.xruns(DeviceRole::Playback).m_underruns, 1u);

    monitor.reset();
    EXPECT_EQ(monitor.xruns(DeviceRole::Playback), XrunCounts{});
    monitor.count(XrunSide::Playback);  // no device runs on this thread any more
    EXPECT_EQ(monitor.xruns(DeviceRole::Playback), XrunCounts{});
}

// The late callbacks, on a clock of the test's own (nanoseconds).
namespace {
constexpr int64_t k_ms = 1'000'000;
}  // namespace

// The buffer they are late against.
using thl::audio_io::buffer_duration_ns;
using thl::audio_io::BufferSide;
using thl::audio_io::late_after_ns;

TEST(LateCallbackBuffer, IsThePeriodTimesThePeriodsAtTheRate) {
    // The Pi's request: 128-frame periods, miniaudio's default of 3, at 48 kHz.
    EXPECT_EQ(buffer_duration_ns({.m_period_frames = 128, .m_periods = 3, .m_sample_rate = 48000}),
              8 * k_ms);
    EXPECT_EQ(buffer_duration_ns({.m_period_frames = 480, .m_periods = 4, .m_sample_rate = 48000}),
              40 * k_ms);
}

TEST(LateCallbackBuffer, HasAtLeastTwoPeriods) {
    const BufferSide two{.m_period_frames = 480, .m_periods = 2, .m_sample_rate = 48000};
    EXPECT_EQ(buffer_duration_ns(two), 20 * k_ms);
    for (const uint32_t periods : {0u, 1u}) {
        BufferSide fewer = two;
        fewer.m_periods = periods;
        EXPECT_EQ(buffer_duration_ns(fewer), 20 * k_ms) << periods << " periods";
    }
}

TEST(LateCallbackBuffer, IsZeroWithoutAPeriodOrARate) {
    EXPECT_EQ(buffer_duration_ns({.m_period_frames = 0, .m_periods = 3, .m_sample_rate = 48000}),
              0);
    EXPECT_EQ(buffer_duration_ns({.m_period_frames = 128, .m_periods = 3, .m_sample_rate = 0}), 0);
    EXPECT_EQ(buffer_duration_ns(BufferSide{}), 0);
}

TEST(LateCallbackBuffer, IsTheRolesSideAndOfADuplexDeviceTheShorter) {
    const BufferSide eight_ms{.m_period_frames = 128, .m_periods = 3, .m_sample_rate = 48000};
    const BufferSide forty_ms{.m_period_frames = 480, .m_periods = 4, .m_sample_rate = 48000};
    EXPECT_EQ(late_after_ns(DeviceRole::Playback, forty_ms, eight_ms), 40 * k_ms);
    EXPECT_EQ(late_after_ns(DeviceRole::Capture, forty_ms, eight_ms), 8 * k_ms);
    EXPECT_EQ(late_after_ns(DeviceRole::Duplex, forty_ms, eight_ms), 8 * k_ms);
    EXPECT_EQ(late_after_ns(DeviceRole::Duplex, eight_ms, forty_ms), 8 * k_ms);
}

TEST(LateCallbackBuffer, ADuplexSideWithoutADurationLeavesTheOther) {
    const BufferSide eight_ms{.m_period_frames = 128, .m_periods = 3, .m_sample_rate = 48000};
    const BufferSide no_rate{.m_period_frames = 128, .m_periods = 3, .m_sample_rate = 0};
    EXPECT_EQ(late_after_ns(DeviceRole::Duplex, eight_ms, no_rate), 8 * k_ms);
    EXPECT_EQ(late_after_ns(DeviceRole::Duplex, no_rate, eight_ms), 8 * k_ms);
    EXPECT_EQ(late_after_ns(DeviceRole::Duplex, no_rate, no_rate), 0);
    // A playback device has no capture side: miniaudio leaves it zeroed.
    EXPECT_EQ(late_after_ns(DeviceRole::Playback, eight_ms, BufferSide{}), 8 * k_ms);
}

// The lag, on 480-frame blocks at 48 kHz (10 ms each) against a 30 ms buffer. A block may take
// 10.01 ms (k_clock_tolerance_ppm) before it adds to the lag.
namespace {

constexpr uint32_t k_rate = 48000;
constexpr uint32_t k_block = 480;
constexpr int64_t k_block_ns = 10 * k_ms;
constexpr int64_t k_buffer_ns = 30 * k_ms;

/// A monitor timing the duplex role, and a clock that its callbacks start on.
struct Timed {
    Timed() {
        m_monitor.reset({RoleTiming{},
                         RoleTiming{},
                         RoleTiming{.m_late_after_ns = k_buffer_ns, .m_sample_rate = k_rate}});
    }

    /// A callback of one block, @p gap_ns after the previous one (the first: at 0).
    void callback_after(int64_t gap_ns) {
        m_now_ns += gap_ns;
        m_monitor.callback_started(DeviceRole::Duplex, m_now_ns, k_block);
    }

    [[nodiscard]] uint64_t late() const { return m_monitor.late_callbacks(DeviceRole::Duplex); }

    XrunMonitor m_monitor;
    int64_t m_now_ns = 0;
};

}  // namespace

TEST(XrunMonitor, BlocksThatTakeLongerThanTheyLastAddUpToALateCallback) {
    // Each block takes 1.3 of its own length, 2.99 ms more than it may: the ring drains by that
    // much a block, and after 11 gaps (32.89 ms) it is more than a buffer behind. No single gap
    // comes near the buffer.
    Timed timed;
    timed.callback_after(0);
    for (int gap = 1; gap <= 10; ++gap) { timed.callback_after(13 * k_ms); }
    EXPECT_EQ(timed.late(), 0u);
    timed.callback_after(13 * k_ms);
    EXPECT_EQ(timed.late(), 1u);
    // Counted once, then from 0 again: the next after another 11.
    for (int gap = 1; gap <= 10; ++gap) { timed.callback_after(13 * k_ms); }
    EXPECT_EQ(timed.late(), 1u);
    timed.callback_after(13 * k_ms);
    EXPECT_EQ(timed.late(), 2u);
}

TEST(XrunMonitor, JitterThatEvensOutIsNeverLate) {
    // Half a block early, half a block late, by turns: the lag never passes 5 ms.
    Timed timed;
    timed.callback_after(0);
    for (int pair = 0; pair < 10000; ++pair) {
        timed.callback_after(5 * k_ms);
        timed.callback_after(15 * k_ms);
    }
    EXPECT_EQ(timed.late(), 0u);
}

TEST(XrunMonitor, OneLongGapIsOneLateCallback) {
    Timed timed;
    timed.callback_after(0);
    for (int gap = 0; gap < 100; ++gap) { timed.callback_after(k_block_ns); }
    timed.callback_after(50 * k_ms);  // 39.99 ms behind
    EXPECT_EQ(timed.late(), 1u);
    // The blocks it held back come in a burst, then the device's pace again: nothing more.
    for (int gap = 0; gap < 4; ++gap) { timed.callback_after(0); }
    for (int gap = 0; gap < 100; ++gap) { timed.callback_after(k_block_ns); }
    EXPECT_EQ(timed.late(), 1u);
}

TEST(XrunMonitor, ASingleGapCountsPastTheBufferPlusThePreviousBlock) {
    const int64_t allowed_ns = k_block_ns + k_block_ns / 1000;  // 10.01 ms
    {
        Timed timed;
        timed.callback_after(0);
        timed.callback_after(k_buffer_ns + allowed_ns);  // exactly a buffer behind: on time
        EXPECT_EQ(timed.late(), 0u);
    }
    {
        Timed timed;
        timed.callback_after(0);
        timed.callback_after(k_buffer_ns + allowed_ns + 1);
        EXPECT_EQ(timed.late(), 1u);
    }
}

TEST(XrunMonitor, ClockDriftWithinTheToleranceAddsNoLag) {
    // A device 500 ppm slower than the clock (NTP's largest slew), for 100000 blocks (17 min).
    Timed timed;
    timed.callback_after(0);
    for (int gap = 0; gap < 100000; ++gap) { timed.callback_after(k_block_ns + 5'000); }
    EXPECT_EQ(timed.late(), 0u);
}

TEST(XrunMonitor, AnOverloadPastTheToleranceIsCountedInTheEnd) {
    // Blocks 0.2 % slower than they last: 10 us of lag each past the tolerance, a buffer after
    // 3001 blocks.
    Timed timed;
    timed.callback_after(0);
    for (int gap = 0; gap < 3000; ++gap) { timed.callback_after(k_block_ns + 20'000); }
    EXPECT_EQ(timed.late(), 0u);
    timed.callback_after(k_block_ns + 20'000);
    EXPECT_EQ(timed.late(), 1u);
}

TEST(XrunMonitor, TheFirstCallbackAfterAStartIsNeverLate) {
    Timed timed;
    timed.callback_after(0);
    for (int gap = 0; gap < 8; ++gap) { timed.callback_after(13 * k_ms); }  // 26.91 ms behind
    timed.m_monitor.restart(DeviceRole::Duplex);  // stopped for a second and started again
    timed.callback_after(1000 * k_ms);
    timed.callback_after(13 * k_ms);  // the lag starts from 0 again
    EXPECT_EQ(timed.late(), 0u);
}

TEST(XrunMonitor, ARestartFromAnotherThreadMakesTheNextCallbackTheFirst) {
    // As when miniaudio's notification of a rerouted stream or of an ended interruption, on a
    // thread of the backend's, restarts the timing while the callbacks run. The null backend
    // sends neither notification, so the manager's path cannot be driven in a test.
    Timed timed;
    timed.callback_after(0);
    for (int gap = 0; gap < 8; ++gap) { timed.callback_after(13 * k_ms); }  // 23.92 ms behind
    std::thread notification([&timed] { timed.m_monitor.restart(DeviceRole::Duplex); });
    notification.join();
    timed.callback_after(1000 * k_ms);  // the stream paused while it was rerouted
    for (int gap = 0; gap < 10; ++gap) { timed.callback_after(13 * k_ms); }  // 29.9 ms
    EXPECT_EQ(timed.late(), 0u);
    timed.callback_after(13 * k_ms);
    EXPECT_EQ(timed.late(), 1u);  // timed as before from the first on
}

TEST(XrunMonitor, NoTimingCountsNoLateCallback) {
    for (const auto& [late_after_ns, sample_rate] :
         {std::pair<int64_t, uint32_t>{0, k_rate}, std::pair<int64_t, uint32_t>{k_buffer_ns, 0}}) {
        XrunMonitor monitor;
        monitor.reset({RoleTiming{},
                       RoleTiming{.m_late_after_ns = late_after_ns, .m_sample_rate = sample_rate},
                       RoleTiming{}});
        monitor.callback_started(DeviceRole::Capture, 0, k_block);
        monitor.callback_started(DeviceRole::Capture, 1000 * k_ms, k_block);
        EXPECT_EQ(monitor.late_callbacks(DeviceRole::Capture), 0u);
    }
}

TEST(XrunMonitor, ResetClearsTheLateCallbacksAndTheTiming) {
    Timed timed;
    timed.callback_after(0);
    timed.callback_after(100 * k_ms);
    ASSERT_EQ(timed.late(), 1u);
    for (int gap = 0; gap < 8; ++gap) { timed.callback_after(13 * k_ms); }  // some lag again

    timed.m_monitor.reset();
    EXPECT_EQ(timed.late(), 0u);
    timed.callback_after(0);           // a first callback again
    timed.callback_after(100 * k_ms);  // and no timing
    EXPECT_EQ(timed.late(), 0u);
    EXPECT_EQ(timed.m_monitor.late_callbacks(DeviceRole::Playback), 0u);
    EXPECT_EQ(timed.m_monitor.late_callbacks(DeviceRole::Capture), 0u);
}
