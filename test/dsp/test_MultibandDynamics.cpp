#include <gtest/gtest.h>
#include <tanh/core/Buffer.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/dynamics/MultibandDynamics.h>
#include <tanh/dsp/utils/Decibels.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>

#include "TestSignals.h"

using thl::core::Buffer;
using thl::core::BufferView;
using thl::dsp::dynamics::MultibandDynamicsImpl;

namespace {

constexpr double k_sample_rate = 48000.0;
constexpr size_t k_block = 64;
constexpr size_t k_low = 0;
constexpr size_t k_mid = 1;
constexpr size_t k_high = 2;
constexpr float k_nan = std::numeric_limits<float>::quiet_NaN();

class TestMultibandDynamics : public MultibandDynamicsImpl {
public:
    using MultibandDynamicsImpl::BandParameter;
    using MultibandDynamicsImpl::Parameter;
    using enum MultibandDynamicsImpl::Parameter;
    using enum MultibandDynamicsImpl::BandParameter;

    /// The defaults, except a hard knee and equal attack and release, so a steady sine reads at
    /// its mean square and the static curves can be checked exactly.
    TestMultibandDynamics() {
        m_values.fill(k_nan);
        for (auto& band : m_band_values) { band.fill(k_nan); }
        set(Knee, 0.0f);
        for (size_t b = 0; b < k_num_bands; ++b) {
            set_band(Attack, b, 50.0f);
            set_band(Release, b, 50.0f);
        }
    }

    void set(Parameter parameter, float value) { m_values[parameter] = value; }
    void set_band(BandParameter parameter, size_t band, float value) {
        m_band_values[band][parameter] = value;
    }
    static const auto& ranges() { return k_parameter_ranges; }

    std::array<float, NumParameters> m_values{};
    std::array<std::array<float, NumBandParameters>, k_num_bands> m_band_values{};

protected:
    float get_parameter_float(Parameter parameter, uint32_t /*modulation_offset*/) override {
        return m_values[parameter];
    }
    float get_band_parameter_float(BandParameter parameter,
                                   size_t band,
                                   uint32_t /*modulation_offset*/) override {
        return m_band_values[band][parameter];
    }
};

using P = TestMultibandDynamics;
using dsp_test::db;

/// The amplitude of a sine whose mean square is @p level_db.
float sine_amplitude(float level_db) {
    return std::sqrt(2.0f) * thl::dsp::utils::db_to_gain(level_db);
}

/// A frequency in the middle of each band at the default crossovers (120 Hz, 2.5 kHz), far
/// enough from both that the other bands hold almost nothing of it.
constexpr std::array<double, 3> k_band_frequency{40.0, 600.0, 8000.0};

/// The settled gain in dB a sine at @p frequency and mean-square @p level_db goes through.
double settled_gain_db(TestMultibandDynamics& dynamics, double frequency, float level_db) {
    dynamics.prepare(k_sample_rate, k_block, 2);
    const float amplitude = sine_amplitude(level_db);
    Buffer<float> signal = dsp_test::sine(2, 48000, frequency, amplitude, k_sample_rate);
    dsp_test::process_in_blocks(dynamics, signal, k_block);
    // RMS, not the peak: a high tone has too few samples per cycle to show its peak
    return db(dsp_test::settled_rms(signal) * std::sqrt(2.0) / amplitude);
}

/// settled_gain_db() of band @p band alone (soloed), at its centre: the static curve of one band,
/// without what its neighbours make of a tone's tails (each band raises its own small part).
double band_gain_db(TestMultibandDynamics& dynamics, size_t band, float level_db) {
    dynamics.set_band(P::Solo, band, 1.0f);
    return settled_gain_db(dynamics, k_band_frequency[band], level_db);
}

}  // namespace

TEST(MultibandDynamics, AmountZeroIsTheDrySignal) {
    TestMultibandDynamics dynamics;
    dynamics.set(P::Amount, 0.0f);
    dynamics.prepare(k_sample_rate, k_block, 2);
    Buffer<float> signal = dsp_test::noise(2, 16384, 0.3f);
    Buffer<float> dry(2, signal.get_num_samples());
    dsp_test::process_in_blocks(dynamics, signal, k_block, &dry);
    float max_error = 0.0f;
    for (size_t ch = 0; ch < 2; ++ch) {
        for (size_t n = 0; n < signal.get_num_samples(); ++n) {
            max_error =
                std::max(max_error,
                         std::abs(signal.get_read_pointer(ch)[n] - dry.get_read_pointer(ch)[n]));
        }
    }
    EXPECT_LT(max_error, 1e-5f);
}

TEST(MultibandDynamics, AutoMakeupKeepsABandAtTheReferenceLevel) {
    TestMultibandDynamics dynamics;
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -18.0f), 0.0, 0.3);
    dynamics.set(P::ReferenceLevel, -30.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -30.0f), 0.0, 0.3);
}

TEST(MultibandDynamics, BelowTheBelowThresholdQuietSignalsAreRaised) {
    // Below -40 dB at 1:4 raises -50 dB by 7.5 dB; the makeup for -18 dB adds back what Above
    // (-30 dB, 8:1) takes there: 12 dB · 7/8 = 10.5 dB.
    TestMultibandDynamics dynamics;
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -50.0f), 18.0, 0.3);
}

TEST(MultibandDynamics, AboveTheAboveThresholdLoudSignalsAreLowered) {
    // -6 dB is 24 dB over -30 dB: 21 dB down at 8:1, plus the makeup of 10.5 dB.
    TestMultibandDynamics dynamics;
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -6.0f), -10.5, 0.3);
}

TEST(MultibandDynamics, BetweenTheThresholdsOnlyTheMakeupActs) {
    TestMultibandDynamics dynamics;
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -35.0f), 10.5, 0.3);
}

TEST(MultibandDynamics, RangesCapTheGain) {
    TestMultibandDynamics dynamics;
    dynamics.set(P::UpwardRange, 3.0f);
    dynamics.set(P::AutoMakeup, 0.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -58.0f), 3.0, 0.3);
    dynamics.set(P::DownwardRange, 6.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -6.0f), -6.0, 0.3);
}

TEST(MultibandDynamics, BypassingACurveDropsItAndItsMakeup) {
    TestMultibandDynamics dynamics;
    dynamics.set_band(P::BypassAbove, k_mid, 1.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -6.0f), 0.0, 0.3);
    dynamics.set_band(P::BypassBelow, k_mid, 1.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -60.0f), 0.0, 0.3);
}

TEST(MultibandDynamics, AmountScalesTheDynamicGain) {
    TestMultibandDynamics dynamics;
    dynamics.set(P::Amount, 0.5f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -50.0f), 9.0, 0.3);
}

TEST(MultibandDynamics, EachBandWorksOnItsOwn) {
    // Only the low band's Below threshold moves: a mid tone is unaffected by it.
    TestMultibandDynamics dynamics;
    dynamics.set_band(P::BelowThreshold, k_low, -20.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -50.0f), 18.0, 0.3);
    dynamics.set_band(P::BelowThreshold, k_mid, -20.0f);
    // -50 dB is now 30 dB under -20 dB: 22.5 dB up, plus the unchanged makeup of 10.5 dB
    // (-18 dB lies over -20 dB, so Below adds nothing there).
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -50.0f), 33.0, 0.3);
}

TEST(MultibandDynamics, BandGainAndOutputGainAdd) {
    TestMultibandDynamics dynamics;
    dynamics.set(P::Amount, 0.0f);
    dynamics.set_band(P::Gain, k_mid, 6.0f);
    dynamics.set(P::OutputGain, -2.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -20.0f), 4.0, 0.2);
}

TEST(MultibandDynamics, InputGainDrivesTheDetectorsAndTheOutput) {
    // +10 dB in moves -50 dB to -40 dB (no Below gain left at the threshold) and adds 10 dB.
    TestMultibandDynamics dynamics;
    dynamics.set(P::InputGain, 10.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -50.0f), 10.0 + 10.5, 0.3);
}

TEST(MultibandDynamics, SoloMutesTheOtherBands) {
    TestMultibandDynamics dynamics;
    dynamics.set_band(P::Solo, k_low, 1.0f);
    EXPECT_LT(settled_gain_db(dynamics, 8000.0, -20.0f), -60.0);
    dynamics.set_band(P::Solo, k_high, 1.0f);
    EXPECT_NEAR(settled_gain_db(dynamics, 8000.0, -18.0f), 0.0, 0.3);
}

TEST(MultibandDynamics, CrossoversComeFromTheirParameters) {
    // With the high crossover at 500 Hz, 1 kHz lies in the high band.
    TestMultibandDynamics dynamics;
    dynamics.set(P::CrossoverHigh, 500.0f);
    dynamics.set_band(P::Solo, k_high, 1.0f);
    EXPECT_NEAR(settled_gain_db(dynamics, 1000.0, -18.0f), 0.0, 0.5);
}

TEST(MultibandDynamics, MetersShowTheBandLevelAndGain) {
    TestMultibandDynamics dynamics;
    band_gain_db(dynamics, k_mid, -50.0f);
    EXPECT_NEAR(dynamics.band_level_db(k_mid), -50.0f, 0.5f);
    EXPECT_NEAR(dynamics.band_gain_db(k_mid), 18.0f, 0.5f);
    EXPECT_LT(dynamics.band_level_db(k_low), -80.0f);
}

TEST(MultibandDynamics, TimeScalesTheAttack) {
    // A step from silence to -10 dB: after 5 ms the gain has come further down with Time 1 than
    // with Time 4.
    auto gain_after_5_ms = [](float time) {
        TestMultibandDynamics dynamics;
        dynamics.set(P::Time, time);
        for (size_t b = 0; b < 3; ++b) { dynamics.set_band(P::Attack, b, 5.0f); }
        dynamics.prepare(k_sample_rate, k_block, 1);
        Buffer<float> signal =
            dsp_test::sine(1, 480, 1000.0, sine_amplitude(-10.0f), k_sample_rate);
        dsp_test::process_in_blocks(dynamics, signal, k_block);
        return dynamics.band_gain_db(k_mid);
    };
    EXPECT_LT(gain_after_5_ms(1.0f), gain_after_5_ms(4.0f) - 3.0f);
}

TEST(MultibandDynamics, SilenceStaysSilent) {
    TestMultibandDynamics dynamics;
    dynamics.prepare(k_sample_rate, k_block, 2);
    Buffer<float> signal = dsp_test::sine(2, 4800, 1000.0, 0.5f, k_sample_rate);
    dsp_test::process_in_blocks(dynamics, signal, k_block);
    Buffer<float> silence = dsp_test::constant(2, 96000, 0.0f);
    dsp_test::process_in_blocks(dynamics, silence, k_block);
    for (size_t n = 48000; n < silence.get_num_samples(); ++n) {
        ASSERT_LT(std::abs(silence.get_read_pointer(0)[n]), 1e-20f) << n;
    }
    // Under the noise floor a silent band gets no upward gain: only its makeup.
    EXPECT_NEAR(dynamics.band_gain_db(k_mid), 10.5f, 0.1f);
}

TEST(MultibandDynamics, TheNoiseFloorFadesTheUpwardGain) {
    // Default floor -72 dB, full upward gain from -60 dB. Under it only the makeup (10.5 dB)
    // is left; halfway through the fade, half of Below's gain.
    TestMultibandDynamics dynamics;
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -90.0f), 10.5, 0.3);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -66.0f), 10.5 + (0.5 * 0.75 * 26.0), 0.3);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -58.0f), 10.5 + (0.75 * 18.0), 0.3);
    dynamics.set(P::NoiseFloor, -120.0f);
    EXPECT_NEAR(band_gain_db(dynamics, k_mid, -90.0f), 10.5 + 30.0, 0.3);  // the upward range
}

TEST(MultibandDynamics, ResetClearsTheEnvelopes) {
    TestMultibandDynamics dynamics;
    for (size_t b = 0; b < 3; ++b) {
        dynamics.set_band(P::Attack, b, 1.0f);
        dynamics.set_band(P::Release, b, 2000.0f);
    }
    dynamics.prepare(k_sample_rate, k_block, 1);
    Buffer<float> loud = dsp_test::sine(1, 9600, 1000.0, 0.9f, k_sample_rate);
    dsp_test::process_in_blocks(dynamics, loud, k_block);
    EXPECT_LT(dynamics.band_gain_db(k_mid), 0.0f);
    dynamics.reset();
    EXPECT_FLOAT_EQ(dynamics.band_level_db(k_mid), thl::dsp::utils::k_min_db);
    // Right after the reset the envelope starts from silence, not from the loud signal: a quiet
    // one (-60 dB) is raised at once.
    Buffer<float> quiet = dsp_test::sine(1, 480, 600.0, sine_amplitude(-60.0f), k_sample_rate);
    dsp_test::process_in_blocks(dynamics, quiet, k_block);
    EXPECT_GT(dynamics.band_gain_db(k_mid), 20.0f);
}

TEST(MultibandDynamics, NanParametersReadAsTheirDefaults) {
    TestMultibandDynamics nan_dynamics;
    nan_dynamics.m_values.fill(k_nan);
    for (auto& band : nan_dynamics.m_band_values) { band.fill(k_nan); }
    TestMultibandDynamics default_dynamics;
    for (size_t p = 0; p < P::NumParameters; ++p) {
        default_dynamics.m_values[p] = TestMultibandDynamics::ranges()[p].m_default;
    }
    for (auto& band : default_dynamics.m_band_values) { band.fill(k_nan); }
    nan_dynamics.prepare(k_sample_rate, k_block, 2);
    default_dynamics.prepare(k_sample_rate, k_block, 2);
    Buffer<float> a = dsp_test::noise(2, 4800, 0.3f);
    Buffer<float> b = a;
    dsp_test::process_in_blocks(nan_dynamics, a, k_block);
    dsp_test::process_in_blocks(default_dynamics, b, k_block);
    for (size_t n = 0; n < a.get_num_samples(); ++n) {
        ASSERT_TRUE(std::isfinite(a.get_read_pointer(0)[n])) << n;
        ASSERT_FLOAT_EQ(a.get_read_pointer(0)[n], b.get_read_pointer(0)[n]) << n;
    }
}

TEST(MultibandDynamics, NonFiniteInputIsReadAsSilence) {
    // A NaN and an infinity in the input do not reach the crossovers: the output stays finite.
    TestMultibandDynamics dynamics;
    dynamics.prepare(k_sample_rate, k_block, 2);
    Buffer<float> signal = dsp_test::sine(2, 9600, 1000.0, 0.1f, k_sample_rate);
    signal.get_write_pointer(0)[100] = std::numeric_limits<float>::quiet_NaN();
    signal.get_write_pointer(1)[200] = std::numeric_limits<float>::infinity();
    dsp_test::process_in_blocks(dynamics, signal, k_block);
    for (size_t ch = 0; ch < 2; ++ch) {
        for (size_t n = 0; n < signal.get_num_samples(); ++n) {
            ASSERT_TRUE(std::isfinite(signal.get_read_pointer(ch)[n])) << ch << ", " << n;
        }
    }
    EXPECT_GT(dsp_test::settled_peak(signal), 0.01f);
}

TEST(MultibandDynamics, LookaheadIsTheLatencyAndTheGainLeadsTheAudio) {
    TestMultibandDynamics dynamics;
    dynamics.set(P::Lookahead, 2.0f);
    dynamics.set(P::Amount, 0.0f);
    dynamics.prepare(k_sample_rate, k_block, 1);
    EXPECT_EQ(dynamics.latency_samples(), 96u);
    EXPECT_EQ(dynamics.max_latency_samples(), 480u);  // k_max_lookahead_ms
    // With no dynamics the output is the dry signal 96 samples late.
    Buffer<float> signal = dsp_test::noise(1, 4096, 0.3f);
    Buffer<float> dry(1, signal.get_num_samples());
    dsp_test::process_in_blocks(dynamics, signal, k_block, &dry);
    for (size_t n = 96; n < signal.get_num_samples(); ++n) {
        ASSERT_NEAR(signal.get_read_pointer(0)[n], dry.get_read_pointer(0)[n - 96], 1e-5f) << n;
    }
}

TEST(MultibandDynamics, LookaheadShrinksTheOvershootOfAHit) {
    // A quiet passage, then a loud tone: its first peak against its settled peak.
    auto overshoot_db = [](float lookahead_ms) {
        TestMultibandDynamics dynamics;
        for (size_t b = 0; b < 3; ++b) {
            dynamics.set_band(P::Attack, b, 1.0f);
            dynamics.set_band(P::Release, b, 60.0f);
        }
        dynamics.set(P::Lookahead, lookahead_ms);
        dynamics.prepare(k_sample_rate, k_block, 1);
        Buffer<float> signal(1, 48000);
        const float quiet = sine_amplitude(-60.0f), loud = sine_amplitude(-6.0f);
        for (size_t n = 0; n < signal.get_num_samples(); ++n) {
            const float a = n < 24000 ? quiet : loud;
            signal.get_write_pointer(0)[n] =
                a *
                static_cast<float>(std::sin(2.0 * std::numbers::pi * 600.0 * n / k_sample_rate));
        }
        dsp_test::process_in_blocks(dynamics, signal, k_block);
        float first = 0.0f, settled = 0.0f;
        for (size_t n = 24000; n < 24000 + 1440; ++n) {
            first = std::max(first, std::abs(signal.get_read_pointer(0)[n]));
        }
        for (size_t n = 40000; n < 48000; ++n) {
            settled = std::max(settled, std::abs(signal.get_read_pointer(0)[n]));
        }
        return db(first / settled);
    };
    EXPECT_LT(overshoot_db(2.0f), overshoot_db(0.0f) - 4.0);
}

TEST(MultibandDynamics, ACurveChangeCrossfadesInsteadOfJumping) {
    // A Below threshold jumping between -40 and -15 dB every 50 ms under a steady -50 dB tone:
    // the gain moves 15 dB each time, spread over the 20 ms crossfade (about 1 dB per 64
    // samples), not at once.
    TestMultibandDynamics dynamics;
    dynamics.set_band(P::Solo, k_mid, 1.0f);
    dynamics.prepare(k_sample_rate, k_block, 1);
    Buffer<float> signal = dsp_test::sine(1, 96000, 600.0, sine_amplitude(-50.0f), k_sample_rate);
    float largest_step_db = 0.0f;
    float previous_db = 0.0f;
    for (size_t start = 0; start < signal.get_num_samples(); start += k_block) {
        const size_t block = start / k_block;
        for (size_t b = 0; b < 3; ++b) {
            dynamics.set_band(P::BelowThreshold, b, (block / 37) % 2 == 0 ? -40.0f : -15.0f);
        }
        dynamics.process(BufferView(signal).sub_block(start, k_block));
        const float gain_db = dynamics.band_gain_db(k_mid);
        if (start > 48000) {
            largest_step_db = std::max(largest_step_db, std::abs(gain_db - previous_db));
        }
        previous_db = gain_db;
    }
    EXPECT_GT(largest_step_db, 0.5f);  // it does move
    EXPECT_LT(largest_step_db, 1.5f);  // a jump: 15 dB between two blocks
}

TEST(MultibandDynamics, EveryBandHasItsOwnDefaultTimes) {
    // A step from silence to -10 dB: after 2 ms the high band (1 ms attack) has come further down
    // than the low band (15 ms).
    auto gain_after_2_ms = [](size_t band, double frequency) {
        TestMultibandDynamics dynamics;
        for (size_t b = 0; b < 3; ++b) {
            dynamics.set_band(P::Attack, b, k_nan);
            dynamics.set_band(P::Release, b, k_nan);
        }
        dynamics.set_band(P::Solo, band, 1.0f);
        dynamics.prepare(k_sample_rate, k_block, 1);
        Buffer<float> signal =
            dsp_test::sine(1, 96, frequency, sine_amplitude(-10.0f), k_sample_rate);
        dsp_test::process_in_blocks(dynamics, signal, k_block);
        return dynamics.band_gain_db(band);
    };
    EXPECT_LT(gain_after_2_ms(k_high, 8000.0), gain_after_2_ms(k_low, 40.0) - 6.0f);
}

TEST(MultibandDynamics, CurveChangesDuringAFadeStayContinuous) {
    // The Below threshold toggles every 3 blocks (4 ms), far faster than the 20 ms fade: every
    // change starts from where the gain is, so it never jumps.
    TestMultibandDynamics dynamics;
    dynamics.set_band(P::Solo, k_mid, 1.0f);
    dynamics.prepare(k_sample_rate, k_block, 1);
    Buffer<float> signal = dsp_test::sine(1, 48000, 600.0, sine_amplitude(-50.0f), k_sample_rate);
    float largest_step_db = 0.0f;
    float previous_db = 0.0f;
    for (size_t start = 0; start < signal.get_num_samples(); start += k_block) {
        const size_t block = start / k_block;
        for (size_t b = 0; b < 3; ++b) {
            dynamics.set_band(P::BelowThreshold, b, (block / 3) % 2 == 0 ? -40.0f : -15.0f);
        }
        dynamics.process(BufferView(signal).sub_block(start, k_block));
        const float gain_db = dynamics.band_gain_db(k_mid);
        if (start > 24000) {
            largest_step_db = std::max(largest_step_db, std::abs(gain_db - previous_db));
        }
        previous_db = gain_db;
    }
    EXPECT_LT(largest_step_db, 1.5f);  // a jump: 15 dB between two blocks
}

TEST(MultibandDynamics, ALookaheadChangeCrossfadesTheDelay) {
    // Lookahead 0 -> 5 ms under a steady tone, no dynamics: the output never steps further than
    // the tone itself moves per sample (a jump of the delay would step by up to twice its peak).
    TestMultibandDynamics dynamics;
    dynamics.set(P::Amount, 0.0f);
    dynamics.prepare(k_sample_rate, k_block, 1);
    const float amplitude = 0.5f;
    Buffer<float> signal = dsp_test::sine(1, 24000, 600.0, amplitude, k_sample_rate);
    for (size_t start = 0; start < signal.get_num_samples(); start += k_block) {
        if (start == 12032) { dynamics.set(P::Lookahead, 5.0f); }
        dynamics.process(BufferView(signal).sub_block(start, k_block));
    }
    EXPECT_EQ(dynamics.latency_samples(), 240u);
    const float tone_step =
        amplitude * 2.0f * static_cast<float>(std::numbers::pi * 600.0 / k_sample_rate);
    float largest_step = 0.0f;
    for (size_t n = 9600; n < signal.get_num_samples(); ++n) {
        largest_step =
            std::max(largest_step,
                     std::abs(signal.get_read_pointer(0)[n] - signal.get_read_pointer(0)[n - 1]));
    }
    EXPECT_LT(largest_step, 1.2f * tone_step);
}
