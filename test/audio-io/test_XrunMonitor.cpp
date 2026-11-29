// The xrun counts behind AudioDeviceManager::xrun_counts() (src/audio-io/XrunMonitor.h): which
// of miniaudio's ALSA log messages are xruns, and that an xrun is counted for the role whose
// device runs on the thread that reports it. No backend here xruns on demand, so the threads
// stand in for the devices' threads.
#include <gtest/gtest.h>
#include <tanh/audio-io/AudioDeviceManager.h>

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
