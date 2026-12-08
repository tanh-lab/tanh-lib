#include <gtest/gtest.h>
#include <tanh/core/Logger.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "FirstCallbackPeriod.h"

using thl::audio_io::note_first_callback_period;
using thl::Logger::LogLevel;
using thl::Logger::LogRecord;
namespace rt = thl::Logger::rt;

namespace {

/// Collects the period warnings that reach the logger's callback sink. The real-time queue
/// is drained by the test (no drain thread), so a warning that shows up before the drain was
/// logged synchronously, on the calling thread: what the audio thread must never do.
///
/// Only the period warning is kept. When the whole test executable runs as one process (on
/// Android, in an iOS bundle), set_callback() first replays what earlier tests logged while
/// no callback was set.
class FirstCallbackPeriod : public ::testing::Test {
protected:
    void SetUp() override {
        m_config = thl::Logger::get_config();
        thl::Logger::LoggerConfig config = m_config;
        config.m_platform_enabled = false;
        config.m_console_enabled = false;
        config.m_file_enabled = false;
        config.m_callback_enabled = true;
        thl::Logger::set_config(config);
        rt::stop();
        rt::enable_manual_drain(true);
        rt::drain();  // what earlier tests left in the queue
        thl::Logger::set_callback([this](const LogRecord& record) {
            if (record.m_message.find("first callback frameCount") == std::string::npos) { return; }
            const std::scoped_lock lock(m_mutex);
            m_records.push_back(record);
        });
    }

    void TearDown() override {
        rt::drain();
        thl::Logger::clear_callback();
        rt::enable_manual_drain(false);
        thl::Logger::set_config(m_config);  // restarts the drain thread when it ran before
    }

    std::vector<LogRecord> records() {
        const std::scoped_lock lock(m_mutex);
        return m_records;
    }

    thl::Logger::LoggerConfig m_config;
    std::mutex m_mutex;
    std::vector<LogRecord> m_records;
};

}  // namespace

TEST_F(FirstCallbackPeriod, AMismatchIsLoggedThroughTheRealTimeQueueOnly) {
    std::atomic<uint32_t> actual{0};
    EXPECT_TRUE(note_first_callback_period(actual, 480, 512, 2));
    EXPECT_EQ(actual.load(), 480u);
    EXPECT_TRUE(records().empty()) << "logged synchronously, on the calling thread";

    EXPECT_EQ(rt::drain(), 1u);
    const auto got = records();
    ASSERT_EQ(got.size(), 1u);
    EXPECT_NE(got[0].m_flags & thl::Logger::k_flag_realtime, 0u);
    EXPECT_EQ(got[0].m_level, static_cast<uint32_t>(LogLevel::Warning));
    EXPECT_NE(got[0].m_message.find("480"), std::string::npos) << got[0].m_message;
    EXPECT_NE(got[0].m_message.find("512"), std::string::npos) << got[0].m_message;
    EXPECT_NE(got[0].m_message.find("role 2"), std::string::npos) << got[0].m_message;
}

TEST_F(FirstCallbackPeriod, TheExpectedPeriodLogsNothing) {
    std::atomic<uint32_t> actual{0};
    EXPECT_TRUE(note_first_callback_period(actual, 256, 256, 0));
    EXPECT_EQ(actual.load(), 256u);
    EXPECT_EQ(rt::drain(), 0u);
    EXPECT_TRUE(records().empty());
}

TEST_F(FirstCallbackPeriod, OnlyTheFirstCallbackIsRecorded) {
    std::atomic<uint32_t> actual{0};
    EXPECT_TRUE(note_first_callback_period(actual, 480, 512, 0));
    EXPECT_EQ(rt::drain(), 1u);

    // Later callbacks of another size (a device that varies its buffers) change nothing.
    EXPECT_FALSE(note_first_callback_period(actual, 128, 512, 0));
    EXPECT_FALSE(note_first_callback_period(actual, 512, 512, 0));
    EXPECT_EQ(actual.load(), 480u);
    EXPECT_EQ(rt::drain(), 0u);
    EXPECT_EQ(records().size(), 1u);
}
