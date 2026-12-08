#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <vector>

#include "SendRetry.h"

using namespace std::chrono_literals;
using thl::net::detail::send_with_retry;
using thl::net::detail::SendAttempt;

namespace {

/// Scripted attempts and waits, and a clock the waits move.
struct Scripted {
    using Clock = std::chrono::steady_clock;

    std::vector<SendAttempt> m_attempts;  ///< one per call; the last one repeats
    bool m_room = true;                   ///< what a wait reports
    std::chrono::milliseconds m_wait_takes{0};

    size_t m_attempt_calls = 0;
    std::vector<std::chrono::milliseconds> m_waits;  ///< the time left each wait was given
    Clock::time_point m_now{};

    bool send(std::chrono::milliseconds budget) {
        return send_with_retry(
            [this] {
                const size_t index =
                    m_attempt_calls < m_attempts.size() ? m_attempt_calls : m_attempts.size() - 1;
                ++m_attempt_calls;
                return m_attempts[index];
            },
            [this](std::chrono::milliseconds left) {
                m_waits.push_back(left);
                m_now += m_wait_takes;
                return m_room;
            },
            [this] { return m_now; },
            budget);
    }
};

}  // namespace

TEST(NetUdpSendRetry, ASendThatGoesOutAtOnceNeverWaits) {
    Scripted s{.m_attempts = {SendAttempt::Sent}};
    EXPECT_TRUE(s.send(50ms));
    EXPECT_EQ(s.m_attempt_calls, 1u);
    EXPECT_TRUE(s.m_waits.empty());
}

// The case one wait alone got wrong: the wait reported room, another sender took it, and the
// next attempt would block again although the time was not up.
TEST(NetUdpSendRetry, WaitsAgainWhenTheRoomWasTakenByAnotherSender) {
    Scripted s{.m_attempts = {SendAttempt::WouldBlock,
                              SendAttempt::WouldBlock,
                              SendAttempt::WouldBlock,
                              SendAttempt::Sent},
               .m_wait_takes = 5ms};
    EXPECT_TRUE(s.send(50ms));
    EXPECT_EQ(s.m_attempt_calls, 4u);
    ASSERT_EQ(s.m_waits.size(), 3u);
    // Every wait gets what is left of the one budget.
    EXPECT_EQ(s.m_waits[0], 50ms);
    EXPECT_EQ(s.m_waits[1], 45ms);
    EXPECT_EQ(s.m_waits[2], 40ms);
}

TEST(NetUdpSendRetry, GivesUpWhenTheBudgetIsSpent) {
    Scripted s{.m_attempts = {SendAttempt::WouldBlock}, .m_wait_takes = 20ms};
    EXPECT_FALSE(s.send(50ms));
    // Waits of 50, 30 and 10 ms left; after the third the time is up and no fourth is made.
    ASSERT_EQ(s.m_waits.size(), 3u);
    EXPECT_EQ(s.m_waits[2], 10ms);
    EXPECT_EQ(s.m_attempt_calls, 4u);
}

TEST(NetUdpSendRetry, GivesUpWhenAWaitFindsNoRoom) {
    Scripted s{.m_attempts = {SendAttempt::WouldBlock}, .m_room = false, .m_wait_takes = 50ms};
    EXPECT_FALSE(s.send(50ms));
    EXPECT_EQ(s.m_attempt_calls, 1u);
    EXPECT_EQ(s.m_waits.size(), 1u);
}

TEST(NetUdpSendRetry, AnInterruptedSendIsRepeatedWithoutWaiting) {
    Scripted s{
        .m_attempts = {SendAttempt::Interrupted, SendAttempt::Interrupted, SendAttempt::Sent}};
    EXPECT_TRUE(s.send(50ms));
    EXPECT_EQ(s.m_attempt_calls, 3u);
    EXPECT_TRUE(s.m_waits.empty());
}

TEST(NetUdpSendRetry, AFailedSendIsNotRepeated) {
    Scripted s{.m_attempts = {SendAttempt::Failed, SendAttempt::Sent}};
    EXPECT_FALSE(s.send(50ms));
    EXPECT_EQ(s.m_attempt_calls, 1u);
    EXPECT_TRUE(s.m_waits.empty());
}

TEST(NetUdpSendRetry, WithoutABudgetAFullBufferFailsAtOnce) {
    Scripted s{.m_attempts = {SendAttempt::WouldBlock, SendAttempt::Sent}};
    EXPECT_FALSE(s.send(0ms));
    EXPECT_EQ(s.m_attempt_calls, 1u);
    EXPECT_TRUE(s.m_waits.empty());
}
