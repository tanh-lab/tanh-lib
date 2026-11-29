// The xrun counts behind AudioDeviceManager::xrun_counts() (src/audio-io/XrunMonitor.h): which
// of miniaudio's ALSA log messages are xruns, and that an xrun is counted for the role whose
// device runs on the thread that reports it. No backend here xruns on demand, so the threads
// stand in for the devices' threads. Then the late callbacks behind late_callback_count().
#include <gtest/gtest.h>
#include <tanh/audio-io/AudioDeviceManager.h>

#include <cstdint>
#include <optional>
#include <thread>

#include "XrunMonitor.h"

using thl::AudioDeviceManager;
using thl::audio_io::alsa_xrun_from_log;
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

TEST(XrunMonitor, ACallbackMoreThanTheThresholdAfterThePreviousIsLate) {
    XrunMonitor monitor;
    monitor.set_late_threshold(DeviceRole::Duplex, 10 * k_ms);
    monitor.restart(DeviceRole::Duplex);
    monitor.callback_started(DeviceRole::Duplex, 1000 * k_ms);  // the first: never late
    monitor.callback_started(DeviceRole::Duplex, 1005 * k_ms);
    monitor.callback_started(DeviceRole::Duplex, 1015 * k_ms);  // exactly the threshold: on time
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Duplex), 0u);
    monitor.callback_started(DeviceRole::Duplex, 1026 * k_ms);  // 11 ms
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Duplex), 1u);
    monitor.callback_started(DeviceRole::Duplex, 1030 * k_ms);
    monitor.callback_started(DeviceRole::Duplex, 1100 * k_ms);  // 70 ms: one late callback
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Duplex), 2u);
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Playback), 0u);
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Capture), 0u);
    // Timing is not an xrun the backend reported.
    EXPECT_EQ(monitor.xruns(DeviceRole::Duplex), XrunCounts{});
}

TEST(XrunMonitor, TheFirstCallbackAfterAStartIsNeverLate) {
    XrunMonitor monitor;
    monitor.set_late_threshold(DeviceRole::Playback, 10 * k_ms);
    monitor.restart(DeviceRole::Playback);
    monitor.callback_started(DeviceRole::Playback, 0);
    monitor.callback_started(DeviceRole::Playback, 5 * k_ms);
    monitor.restart(DeviceRole::Playback);  // stopped for a second and started again
    monitor.callback_started(DeviceRole::Playback, 1005 * k_ms);
    monitor.callback_started(DeviceRole::Playback, 1010 * k_ms);
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Playback), 0u);
}

TEST(XrunMonitor, NoThresholdCountsNoLateCallback) {
    XrunMonitor monitor;
    monitor.restart(DeviceRole::Capture);
    monitor.callback_started(DeviceRole::Capture, 0);
    monitor.callback_started(DeviceRole::Capture, 1000 * k_ms);
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Capture), 0u);
}

TEST(XrunMonitor, ResetClearsTheLateCallbacksAndTheThreshold) {
    XrunMonitor monitor;
    monitor.set_late_threshold(DeviceRole::Capture, 10 * k_ms);
    monitor.restart(DeviceRole::Capture);
    monitor.callback_started(DeviceRole::Capture, 0);
    monitor.callback_started(DeviceRole::Capture, 100 * k_ms);
    ASSERT_EQ(monitor.late_callbacks(DeviceRole::Capture), 1u);

    monitor.reset();
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Capture), 0u);
    monitor.callback_started(DeviceRole::Capture, 200 * k_ms);  // a first callback again
    monitor.callback_started(DeviceRole::Capture, 300 * k_ms);  // and no threshold
    EXPECT_EQ(monitor.late_callbacks(DeviceRole::Capture), 0u);
}
