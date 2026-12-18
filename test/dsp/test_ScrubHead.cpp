#include <gtest/gtest.h>
#include <tanh/dsp/sampler/SamplePlayer.h>
#include <tanh/dsp/sampler/ScrubHead.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace {
using namespace thl::dsp::sampler;
class ScrubTest : public testing::Test {
protected:
    SamplePlayer m_player;
    ScrubHead m_scrub;
    std::vector<float> m_data = std::vector<float>(48001);
    std::vector<float> m_out = std::vector<float>(48000);
    ScrubTest() {
        m_player.prepare(48000);
        m_player.prepare_scrubbing();
        m_scrub.prepare(48000);
        for (size_t i = 0; i < m_data.size(); ++i) {
            m_data[i] = static_cast<float>(std::sin(.0576 * i));
        }
    }
    float render(size_t count = 4096) {
        const float* input = m_data.data();
        float* output = m_out.data();
        auto view = SampleView::of(&input, 1, m_data.size());
        m_player.render({&view, 1}, 0, &output, 1, count, &m_scrub);
        float peak = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!std::isfinite(m_out[i])) {
                ADD_FAILURE() << "Non-finite audio";
                return 0;
            }
            peak = std::max(peak, std::abs(m_out[i]));
        }
        return peak;
    }
};

TEST_F(ScrubTest, FollowsAndReversesThenStopsWithoutDC) {
    m_scrub.begin(.25);
    m_scrub.move(.5, 12000);
    EXPECT_GT(render(12000), .9f);
    EXPECT_NEAR(m_scrub.speed(), 1, .001);
    m_scrub.move(.25, 12000);
    EXPECT_GT(render(12000), .9f);
    EXPECT_NEAR(m_scrub.speed(), -1, .001);
    render(32000);
    EXPECT_EQ(render(), 0);
    EXPECT_NEAR(m_scrub.position(), 12000, .001);
}
TEST_F(ScrubTest, TransportResumesFromHeldFrame) {
    render(512);
    auto last = m_out[511];
    m_scrub.begin(.25);
    render(512);
    EXPECT_FLOAT_EQ(last, m_out[0]);
    m_scrub.end();
    render(512);
    EXPECT_FLOAT_EQ(m_out[0], 0);
    EXPECT_NEAR(m_out[511], m_data[12511], .0001);
}
TEST_F(ScrubTest, OneShotDoesNotFinishWhileHeldOrRestartAfterEnd) {
    m_player.set_loop(false);
    m_scrub.begin(1);
    render(1024);
    EXPECT_FALSE(m_player.finished());
    m_scrub.end();
    render();
    EXPECT_TRUE(m_player.finished());
    m_scrub.begin(.2);
    m_scrub.move(.3, 4800);
    EXPECT_EQ(render(), 0);
    EXPECT_TRUE(m_player.finished());
}
TEST_F(ScrubTest, WrappedReverseWindowResumesInPlayingDirection) {
    m_player.set_region(LoopRegion::from_window_frames(6000, 12000, true, 0, 48001));
    m_scrub.begin(.025);
    render();
    EXPECT_NEAR(m_player.normalized_position(), .025, .0001);
    m_scrub.end();
    render(1800);
    EXPECT_NEAR(m_out[1799], m_data[48001 + 1200 - 1799], .0001);
}
TEST_F(ScrubTest, PhysicalDragSoundsTheSameInEitherWindowDirection) {
    auto region = LoopRegion::from_window_frames(6000, 12000, true, 0, m_data.size());
    m_player.set_region(region);
    m_scrub.begin(.01);
    m_scrub.move(.1, 6000);
    EXPECT_GT(render(6000), .9f);
    auto reference = m_out;
    m_player.reset();
    region.m_reverse = false;
    m_player.set_region(region);
    m_scrub.begin(.01);
    m_scrub.move(.1, 6000);
    render(6000);
    for (size_t i = 0; i < 6000; ++i) { ASSERT_NEAR(m_out[i], reference[i], .0003f); }
}
TEST_F(ScrubTest, BoundedReadsNeverLeakAdjacentAudio) {
    std::fill(m_data.begin(), m_data.end(), 1);
    std::fill_n(m_data.begin() + 1000, 256, 0);
    m_player.set_region({.m_start = 1000, .m_end = 1256, .m_loop_point = 1000});
    m_scrub.begin(0);
    m_scrub.move(1, 256);
    EXPECT_EQ(render(8192), 0);
    EXPECT_LE(m_scrub.position(), 1255);
}
TEST_F(ScrubTest, LongSeekAndNonFiniteTargets) {
    m_scrub.begin(.05);
    m_scrub.move(.15, 4800);
    render(4800);
    float previous = m_out[4799];
    m_scrub.move(.95, 1);
    render(512);
    EXPECT_FLOAT_EQ(previous, m_out[0]);
    EXPECT_NEAR(m_scrub.position(), 45600, 1e-5);
    EXPECT_EQ(m_out[511], 0);
    m_scrub.move(std::numeric_limits<double>::quiet_NaN(), 1);
    EXPECT_EQ(render(), 0);
}
TEST_F(ScrubTest, FastDragRejectsAboveFoldingFrequency) {
    for (size_t i = 0; i < m_data.size(); ++i) {
        m_data[i] = static_cast<float>(std::sin(1.7 * i));
    }
    m_scrub.begin(.1);
    m_scrub.move(.9, 9600);
    render(4800);
    EXPECT_LT(render(4800), .001f);
}
TEST_F(ScrubTest, MarkerModulationPreservesMotionInsideTheWindow) {
    for (bool reverse : {false, true}) {
        for (size_t block : {32u, 64u, 128u}) {
            auto region = LoopRegion::full(m_data.size());
            region.m_reverse = reverse;
            m_player.reset();
            m_player.set_region(region);
            m_scrub.begin(.2);
            m_scrub.move(.45, 12000);
            render(8192);
            auto const reference = m_out;
            m_player.reset();
            m_scrub.begin(.2);
            m_scrub.move(.45, 12000);
            for (size_t done = 0; done < 8192; done += block) {
                // Move both the length and the centre of the window.
                region.m_end -= 2;
                ++region.m_start;
                region.m_loop_point += 2;
                m_player.set_region(region);
                render(block);
                for (size_t i = 0; i < block; ++i) {
                    ASSERT_NEAR(m_out[i], reference[done + i], .0003f);
                }
            }
        }
    }
}

TEST_F(ScrubTest, RampDoesNotDependOnBlockSize) {
    m_scrub.begin(.2);
    m_scrub.move(.45, 12000);
    render(12000);
    auto reference = m_out;
    m_player.reset();
    m_scrub.begin(.2);
    m_scrub.move(.45, 12000);
    for (size_t i = 0; i < 12000; i += 120) {
        render(120);
        EXPECT_TRUE(std::equal(m_out.begin(), m_out.begin() + 120, reference.data() + i));
    }
}
}  // namespace
