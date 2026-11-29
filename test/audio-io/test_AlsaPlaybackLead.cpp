// The playback lead (src/audio-io/AlsaPlaybackLead.h), which AudioDeviceManager keeps on ALSA
// playback and duplex devices (#156): on a PCM of the test's own that does ALSA's ring arithmetic
// (avail = ring - (appl - hw); snd_pcm_writei() advances appl by what it writes, never more than
// avail), driven as miniaudio drives a duplex device: each callback, then its frames written. No
// device and no ALSA.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "AlsaPlaybackLead.h"

using thl::audio_io::AlsaPcmCalls;
using thl::audio_io::AlsaPlaybackLead;
using thl::audio_io::LeadStep;
using thl::audio_io::silence_to_lead;

namespace {

constexpr uint64_t k_ring = 192;           // the phonograph's: 3 periods of 64 frames
constexpr uint32_t k_period = 64;          // a callback's frames
constexpr uint32_t k_bytes_per_frame = 8;  // S32, 2 channels

// A playback PCM as alsa-lib reports it with the stop threshold at the boundary: the hardware
// pointer runs on whatever was written; the ring holds the frame most recently written to each
// slot, and what the hardware reads is recorded.
struct FakePcm {
    int64_t m_hw = 0;
    int64_t m_appl = 0;
    long m_writei_error = 0;           // non-zero: snd_pcm_writei() fails with it
    unsigned long m_writei_limit = 0;  // non-zero: it writes at most this many frames at a time
    int m_writei_calls = 0;
    int m_avail_calls = 0;
    uint64_t m_silence_frames = 0;  // frames the lead wrote
    bool m_silence_was_silent = true;
    uint8_t m_silence_byte = 0;

    [[nodiscard]] int64_t avail() const { return static_cast<int64_t>(k_ring) - (m_appl - m_hw); }
    [[nodiscard]] int64_t lead() const { return m_appl - m_hw; }
    // The application writes @p frames (miniaudio's write after the callback): as alsa-lib in
    // blocking mode, it waits for room, which here means the hardware moves on until there is.
    void write(uint32_t frames) {
        if (avail() < static_cast<int64_t>(frames)) {
            m_hw += static_cast<int64_t>(frames) - avail();
        }
        m_appl += frames;
    }
};

long fake_avail(void* pcm) {
    auto* fake = static_cast<FakePcm*>(pcm);
    ++fake->m_avail_calls;
    return static_cast<long>(fake->avail());
}

long fake_writei(void* pcm, const void* buffer, unsigned long frames) {
    auto* fake = static_cast<FakePcm*>(pcm);
    ++fake->m_writei_calls;
    if (fake->m_writei_error != 0) { return fake->m_writei_error; }
    // Never more than the room: a blocking write of more would wait, which the lead must not.
    EXPECT_LE(static_cast<int64_t>(frames), fake->avail()) << "a write that would wait";
    const auto* bytes = static_cast<const uint8_t*>(buffer);
    for (unsigned long i = 0; i < frames * k_bytes_per_frame; ++i) {
        if (bytes[i] != fake->m_silence_byte) { fake->m_silence_was_silent = false; }
    }
    unsigned long const written =
        fake->m_writei_limit != 0 ? std::min(frames, fake->m_writei_limit) : frames;
    fake->m_appl += static_cast<int64_t>(written);
    fake->m_silence_frames += written;
    return static_cast<long>(written);
}

constexpr AlsaPcmCalls k_calls{.m_avail = &fake_avail, .m_writei = &fake_writei};

class AlsaPlaybackLeadTest : public ::testing::Test {
protected:
    void SetUp() override { m_lead.prepare(&m_pcm, k_calls, k_ring, k_bytes_per_frame, 0); }

    // One period of a duplex device: the hardware plays a period, the callback runs, its frames
    // are written.
    LeadStep period() {
        m_pcm.m_hw += k_period;
        LeadStep const step = m_lead.keep_lead(k_period);
        m_pcm.write(k_period);
        return step;
    }

    FakePcm m_pcm;
    AlsaPlaybackLead m_lead;
};

}  // namespace

TEST(AlsaPlaybackLead, NoSilenceWhileTheWritesAreAhead) {
    EXPECT_EQ(silence_to_lead(0, k_ring, k_period), 0U);
    EXPECT_EQ(silence_to_lead(64, k_ring, k_period), 0U);
    EXPECT_EQ(silence_to_lead(static_cast<int64_t>(k_ring), k_ring, k_period), 0U);  // empty, not
                                                                                     // behind
    EXPECT_EQ(silence_to_lead(-32, k_ring, k_period), 0U);  // -EPIPE: the write handles it
    EXPECT_EQ(silence_to_lead(500, 0, k_period), 0U);       // no ring
}

TEST(AlsaPlaybackLead, SilenceLeavesRoomForTheCallbacksFramesOnly) {
    // The bad run on the phonograph's Pi: 66 to 194 frames behind.
    EXPECT_EQ(silence_to_lead(258, k_ring, k_period), 258U - 64U);
    EXPECT_EQ(silence_to_lead(386, k_ring, k_period), 386U - 64U);
    // Many rings behind; a callback longer than the ring leaves the ring's room.
    EXPECT_EQ(silence_to_lead(48000, k_ring, k_period), 48000U - 64U);
    EXPECT_EQ(silence_to_lead(500, k_ring, 1000), 500U - k_ring);
}

TEST_F(AlsaPlaybackLeadTest, TheEmptyStartIsPutAheadWithoutAnUnderrun) {
    // miniaudio started the PCM on an empty ring; the hardware ran 36 frames before the first
    // callback (the Pi's capture-to-playback start offset).
    m_pcm.m_hw = 36 - static_cast<int64_t>(k_period);  // period() adds one period
    EXPECT_EQ(period(), LeadStep::Started);
    EXPECT_EQ(m_pcm.lead(), static_cast<int64_t>(k_ring)) << "full after the callback's frames";
    EXPECT_TRUE(m_pcm.m_silence_was_silent);
    // From then on ahead in every period, and nothing more to write.
    uint64_t const silence = m_pcm.m_silence_frames;
    for (int i = 0; i < 1000; ++i) {
        EXPECT_EQ(period(), LeadStep::None);
        EXPECT_GT(m_pcm.lead(), 0);
    }
    EXPECT_EQ(m_pcm.m_silence_frames, silence);
}

TEST_F(AlsaPlaybackLeadTest, AStartThatFallsBehindLateInItsFirstRingsIsStillTheStarts) {
    // A USB driver that reports its progress in steps: behind only at the third callback.
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::None);
    m_pcm.write(k_period);
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::None);
    m_pcm.write(k_period);
    m_pcm.m_hw += 300;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Started);
    m_pcm.write(k_period);
    EXPECT_EQ(m_pcm.lead(), static_cast<int64_t>(k_ring));
}

TEST_F(AlsaPlaybackLeadTest, ASecondCorrectionInTheStartsWindowIsAnUnderrun) {
    EXPECT_EQ(period(), LeadStep::Started);  // behind at the first callback, as every start
    // Behind again in the next callback, still within the start's two rings: no second start.
    m_pcm.m_hw += m_pcm.lead() + 100;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Underrun);
}

TEST_F(AlsaPlaybackLeadTest, AStartsCorrectionInTheLastCallbackOfItsWindowIsTheStarts) {
    // A start the hardware passes late: ahead for five callbacks (320 frames delivered), behind
    // at the sixth, whose frames are the last of the window's two rings (384).
    m_pcm.m_appl = 128;
    for (int i = 0; i < 5; ++i) { ASSERT_EQ(period(), LeadStep::None); }
    m_pcm.m_hw += m_pcm.lead() + 50;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Started);
}

TEST_F(AlsaPlaybackLeadTest, ACorrectionJustPastTheStartsWindowIsAnUnderrun) {
    // Ahead for six callbacks (the window's 384 frames), behind at the seventh.
    m_pcm.m_appl = 128;
    for (int i = 0; i < 6; ++i) { ASSERT_EQ(period(), LeadStep::None); }
    m_pcm.m_hw += m_pcm.lead() + 50;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Underrun);
}

TEST_F(AlsaPlaybackLeadTest, APartialWriteGoesOnUntilTheRingIsFull) {
    // snd_pcm_writei() may write fewer frames than asked: the lead writes on until done.
    m_pcm.m_writei_limit = 50;
    m_pcm.m_hw = 300;  // avail 492: 428 frames of silence
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Started);
    EXPECT_EQ(m_pcm.avail(), static_cast<int64_t>(k_period)) << "room for the callback's frames";
    EXPECT_EQ(m_pcm.m_writei_calls, (428 + 49) / 50);
}

TEST_F(AlsaPlaybackLeadTest, FallingBehindLaterIsAnUnderrun) {
    for (int i = 0; i < 10; ++i) { period(); }  // started, ahead
    ASSERT_GT(m_pcm.lead(), 0);
    // A stall: the hardware runs a ring and a half past the writes.
    m_pcm.m_hw += m_pcm.lead() + static_cast<int64_t>(k_ring) + 96;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Underrun);
    m_pcm.write(k_period);
    EXPECT_EQ(m_pcm.lead(), static_cast<int64_t>(k_ring));
    EXPECT_EQ(period(), LeadStep::None);
}

TEST_F(AlsaPlaybackLeadTest, ManyRingsBehindIsWrittenARingAtATime) {
    for (int i = 0; i < 10; ++i) { period(); }
    int const calls = m_pcm.m_writei_calls;
    m_pcm.m_hw += 48000;  // a second's stall
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Underrun);
    m_pcm.write(k_period);
    EXPECT_EQ(m_pcm.lead(), static_cast<int64_t>(k_ring));
    // At most a ring per write: the silence buffer is one ring long.
    int const writes = m_pcm.m_writei_calls - calls;
    EXPECT_GE(writes, static_cast<int>((48000 + k_ring) / k_ring) - 1);
}

TEST_F(AlsaPlaybackLeadTest, AFailingWriteIsLeftToTheCallbacksOwnWrite) {
    m_pcm.m_hw = 300;
    m_pcm.m_writei_error = -11;  // -EAGAIN
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Started);
    EXPECT_EQ(m_pcm.m_writei_calls, 1) << "no retry: miniaudio's write meets the error";
}

TEST_F(AlsaPlaybackLeadTest, ARestartMakesTheNextCorrectionTheStartsAgain) {
    for (int i = 0; i < 10; ++i) { period(); }
    // The device is stopped and started: miniaudio starts the PCM on an empty ring again.
    m_lead.restart();
    m_pcm.m_hw = m_pcm.m_appl + 40;
    EXPECT_EQ(m_lead.keep_lead(k_period), LeadStep::Started);
}

TEST_F(AlsaPlaybackLeadTest, TheSilenceOfUnsignedSamples) {
    FakePcm pcm;
    pcm.m_silence_byte = 0x80;
    AlsaPlaybackLead lead;
    lead.prepare(&pcm, k_calls, k_ring, k_bytes_per_frame, 0x80);
    pcm.m_hw = 100;
    EXPECT_EQ(lead.keep_lead(k_period), LeadStep::Started);
    EXPECT_GT(pcm.m_silence_frames, 0U);
    EXPECT_TRUE(pcm.m_silence_was_silent);
}

TEST(AlsaPlaybackLead, WithoutAPcmItDoesNothing) {
    AlsaPlaybackLead lead;
    EXPECT_FALSE(lead.active());
    EXPECT_EQ(lead.keep_lead(k_period), LeadStep::None);

    FakePcm pcm;
    pcm.m_hw = 300;
    lead.prepare(&pcm, k_calls, k_ring, k_bytes_per_frame, 0);
    EXPECT_TRUE(lead.active());
    lead.release();
    EXPECT_FALSE(lead.active());
    EXPECT_EQ(lead.keep_lead(k_period), LeadStep::None);
    EXPECT_EQ(pcm.m_avail_calls, 0);
    EXPECT_EQ(pcm.m_writei_calls, 0);
}

TEST(AlsaPlaybackLead, TheDacPlaysEveryFrameOnceAfterTheStart) {
    // The whole effect, on a ring that records which frame each slot holds: without the lead,
    // the empty start leaves the writes behind and the hardware plays stale frames; with it, it
    // plays every frame the callbacks wrote, in order, after a gap of silence.
    for (bool const with_lead : {false, true}) {
        FakePcm pcm;
        std::vector<int64_t> slots(k_ring, -1);  // the frame each slot holds; -1 silence
        AlsaPlaybackLead lead;
        if (with_lead) { lead.prepare(&pcm, k_calls, k_ring, k_bytes_per_frame, 0); }
        int64_t next_frame = 0;
        std::vector<int64_t> played;
        for (int i = 0; i < 64; ++i) {
            // The hardware plays a period (reading what each slot holds now); before the first
            // callback, the 36 frames between the start and it (the Pi's offset).
            uint32_t const play = i == 0 ? 36 : k_period;
            for (uint32_t k = 0; k < play; ++k) {
                played.push_back(
                    slots[static_cast<size_t>(pcm.m_hw % static_cast<int64_t>(k_ring))]);
                ++pcm.m_hw;
            }
            int64_t const appl_before = pcm.m_appl;
            lead.keep_lead(k_period);
            for (int64_t p = appl_before; p < pcm.m_appl; ++p) {
                slots[static_cast<size_t>(p % static_cast<int64_t>(k_ring))] = -1;  // silence
            }
            for (uint32_t k = 0; k < k_period; ++k) {
                slots[static_cast<size_t>(pcm.m_appl % static_cast<int64_t>(k_ring))] =
                    next_frame++;
                pcm.write(1);
            }
        }
        // From the first frame played on, each frame once and in order.
        size_t first = 0;
        while (first < played.size() && played[first] < 0) { ++first; }
        ASSERT_LT(first, played.size());
        bool in_order = true;
        for (size_t i = first + 1; i < played.size(); ++i) {
            if (played[i] != played[i - 1] + 1) { in_order = false; }
        }
        EXPECT_EQ(in_order, with_lead) << (with_lead ? "with" : "without") << " the lead";
    }
}
