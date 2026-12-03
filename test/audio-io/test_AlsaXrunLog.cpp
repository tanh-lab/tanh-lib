// The ALSA xrun hook (src/audio-io/AlsaXrunLog.h), which AudioDeviceManager registers on an ALSA
// context's log: which lines are xruns, and the hook on a ma_log of the test's own, posted to as
// miniaudio's ALSA backend posts (ma_log_postf() at MA_LOG_LEVEL_DEBUG, on the device's thread,
// which the started notification marked). No device and no ALSA: the threads stand in for the
// devices' threads.
#include <gtest/gtest.h>
#include <tanh/audio-io/AudioDeviceManager.h>

#include <optional>
#include <thread>

#include "AlsaXrunLog.h"
#include "XrunMonitor.h"
#include "miniaudio.h"

using thl::AudioDeviceManager;
using thl::audio_io::alsa_xrun_from_log;
using thl::audio_io::register_alsa_xrun_counter;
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

namespace {

/// A ma_log with the hook on it, as an ALSA context's log has.
class AlsaXrunHook : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(ma_log_init(nullptr, &m_log), MA_SUCCESS);
        m_log_initialised = true;
        ASSERT_EQ(register_alsa_xrun_counter(m_log, m_monitor), MA_SUCCESS);
    }

    void TearDown() override {
        if (m_log_initialised) { ma_log_uninit(&m_log); }
    }

    ma_log m_log{};
    bool m_log_initialised = false;
    XrunMonitor m_monitor;
};

}  // namespace

TEST_F(AlsaXrunHook, CountsWhatMiniaudioLogsOnADevicesThreadForItsRole) {
    std::thread capture([this] {
        m_monitor.device_started(DeviceRole::Capture);
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (read)\n");
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (read)\n");
    });
    std::thread duplex([this] {
        m_monitor.device_started(DeviceRole::Duplex);
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (write)\n");
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (read)\n");
    });
    capture.join();
    duplex.join();

    EXPECT_EQ(m_monitor.xruns(DeviceRole::Capture),
              (XrunCounts{.m_underruns = 0, .m_overruns = 2}));
    EXPECT_EQ(m_monitor.xruns(DeviceRole::Duplex), (XrunCounts{.m_underruns = 1, .m_overruns = 1}));
    EXPECT_EQ(m_monitor.xruns(DeviceRole::Playback), XrunCounts{});
}

TEST_F(AlsaXrunHook, CountsOnlyAtTheDebugLevel) {
    std::thread playback([this] {
        m_monitor.device_started(DeviceRole::Playback);
        ma_log_postf(&m_log, MA_LOG_LEVEL_INFO, "EPIPE (write)\n");
        ma_log_postf(&m_log, MA_LOG_LEVEL_WARNING, "EPIPE (write)\n");
        ma_log_postf(&m_log, MA_LOG_LEVEL_ERROR, "EPIPE (write)\n");
    });
    playback.join();
    EXPECT_EQ(m_monitor.xruns(DeviceRole::Playback), XrunCounts{});

    std::thread again([this] {
        m_monitor.device_started(DeviceRole::Playback);
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (write)\n");
    });
    again.join();
    EXPECT_EQ(m_monitor.xruns(DeviceRole::Playback),
              (XrunCounts{.m_underruns = 1, .m_overruns = 0}));
}

TEST_F(AlsaXrunHook, CountsNothingFromAThreadWithoutADevice) {
    std::thread capture([this] { m_monitor.device_started(DeviceRole::Capture); });
    capture.join();
    // This thread runs no device: the log line of another thread, a control thread's.
    ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (read)\n");
    ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "EPIPE (write)\n");
    for (const DeviceRole role : {DeviceRole::Playback, DeviceRole::Capture, DeviceRole::Duplex}) {
        EXPECT_EQ(m_monitor.xruns(role), XrunCounts{});
    }
}

TEST_F(AlsaXrunHook, CountsNoOtherLine) {
    std::thread duplex([this] {
        m_monitor.device_started(DeviceRole::Duplex);
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "[ALSA] POLLIN set for wakeupfd\n");
        ma_log_post(&m_log, MA_LOG_LEVEL_DEBUG, "[ALSA] Failed to recover device after underrun.");
        ma_log_postf(&m_log, MA_LOG_LEVEL_DEBUG, "[ALSA] Dropping playback device...\n");
    });
    duplex.join();
    EXPECT_EQ(m_monitor.xruns(DeviceRole::Duplex), XrunCounts{});
}
