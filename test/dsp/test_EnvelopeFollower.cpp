#include <gtest/gtest.h>
#include <tanh/dsp/utils/EnvelopeFollower.h>

#include <cmath>
#include <cstddef>
#include <limits>

using thl::dsp::utils::EnvelopeFollower;

namespace {

constexpr double k_sample_rate = 48000.0;

/// The envelope after @p samples of a constant @p power.
float after(EnvelopeFollower& follower, float power, size_t samples) {
    float envelope = 0.0f;
    for (size_t i = 0; i < samples; ++i) { envelope = follower.process(power); }
    return envelope;
}

}  // namespace

TEST(EnvelopeFollower, AttackAndReleaseAreOnePoleTimeConstants) {
    EnvelopeFollower follower;
    follower.prepare(k_sample_rate);
    follower.set_times(10.0f, 100.0f);
    // A step up covers 1 - 1/e of the way in one attack time (480 samples) ...
    EXPECT_NEAR(after(follower, 1.0f, 480), 1.0f - std::exp(-1.0f), 1e-3f);
    follower.reset(1.0f);
    // ... and a step down 1 - 1/e in one release time (4800 samples).
    EXPECT_NEAR(after(follower, 0.0f, 4800), std::exp(-1.0f), 1e-3f);
}

TEST(EnvelopeFollower, ZeroTimesFollowAtOnce) {
    EnvelopeFollower follower;
    follower.prepare(k_sample_rate);
    follower.set_times(0.0f, 0.0f);
    EXPECT_FLOAT_EQ(follower.process(0.25f), 0.25f);
    EXPECT_NEAR(follower.process(0.01f), 0.01f, 1e-7f);  // slope(): x + (y - x), rounded
}

TEST(EnvelopeFollower, SilenceFlushesToZeroAndNonFiniteReadsAsSilence) {
    EnvelopeFollower follower;
    follower.prepare(k_sample_rate);
    follower.set_times(1.0f, 1.0f);
    after(follower, 1.0f, 480);
    EXPECT_EQ(after(follower, 0.0f, 48000), 0.0f);  // not a subnormal
    EXPECT_EQ(follower.process(std::numeric_limits<float>::infinity()), 0.0f);
    EXPECT_EQ(follower.process(std::numeric_limits<float>::quiet_NaN()), 0.0f);
    EXPECT_GT(follower.process(1.0f), 0.0f);
}

TEST(EnvelopeFollower, PrepareKeepsTheTimesAtANewSampleRate) {
    EnvelopeFollower follower;
    follower.set_times(10.0f, 100.0f);
    follower.prepare(2.0 * k_sample_rate);
    EXPECT_NEAR(after(follower, 1.0f, 960), 1.0f - std::exp(-1.0f), 1e-3f);
}

TEST(EnvelopeFollower, PerSampleCoefficientsAreTheShareCoveredPerSample) {
    // set_coefficients() as analysis::Follower uses it: 0.5 covers half the distance per sample.
    EnvelopeFollower follower;
    follower.set_coefficients(0.5f, 0.25f);
    EXPECT_FLOAT_EQ(follower.process(1.0f), 0.5f);
    EXPECT_FLOAT_EQ(follower.process(1.0f), 0.75f);
    EXPECT_FLOAT_EQ(follower.process(0.0f), 0.5625f);  // down by a quarter
}
