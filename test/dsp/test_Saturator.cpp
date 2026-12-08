#include <gtest/gtest.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/fft/RealFft.h>
#include <tanh/dsp/fx/Saturator.h>
#include <tanh/dsp/utils/Oversampler.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

#include "SaturatorTestHelpers.h"

using thl::core::BufferView;
using thl::dsp::fft::RealFft;
using thl::dsp::fx::SaturatorImpl;
using Factor = thl::dsp::utils::Oversampler::Factor;
using Filter = thl::dsp::utils::Oversampler::Filter;
using saturator_test::amplitude_at;
using saturator_test::db;
using saturator_test::k_rate;
using saturator_test::sine;
using saturator_test::TestSaturator;

namespace {

constexpr double k_minus_12_dbfs = 0.25;

std::vector<float> noise(size_t frames, float amplitude, unsigned seed = 1) {
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> distribution(-amplitude, amplitude);
    std::vector<float> signal(frames);
    for (float& sample : signal) { sample = distribution(generator); }
    return signal;
}

/// @p input through a mono @p saturator in blocks of @p block frames.
std::vector<float> render(TestSaturator& saturator, std::vector<float> input, size_t block = 256) {
    for (size_t start = 0; start < input.size(); start += block) {
        float* channel = input.data() + start;
        saturator.process(BufferView(channel, std::min(block, input.size() - start)));
    }
    return input;
}

/// A prepared mono saturator at @p drive_db and @p asymmetry, settled.
TestSaturator settled(float drive_db,
                      float asymmetry,
                      Factor factor = Factor::Four,
                      bool antialiasing = true,
                      Filter filter = Filter::LinearPhase) {
    TestSaturator saturator(factor, filter);
    saturator.set_drive_db(drive_db);
    saturator.set_asymmetry(asymmetry);
    saturator.set_antialiasing(antialiasing);
    saturator.prepare(k_rate, 256, 1);
    return saturator;
}

/// The RMS of @p signal's last second without its mean (the DC asymmetry rectifies).
double ac_rms(std::span<const float> signal) {
    const std::span<const float> second = signal.last(static_cast<size_t>(k_rate));
    double sum = 0.0;
    for (const float s : second) { sum += s; }
    const double mean = sum / static_cast<double>(second.size());
    double squares = 0.0;
    for (const float s : second) { squares += (s - mean) * (s - mean); }
    return std::sqrt(squares / static_cast<double>(second.size()));
}

/// Harmonics 1 to @p count of a 1 kHz sine of @p amplitude through the saturator.
std::vector<double> harmonics(float drive_db, float asymmetry, double amplitude, size_t count) {
    TestSaturator saturator = settled(drive_db, asymmetry);
    const std::vector<float> output = render(saturator, sine(72000, 1000.0, amplitude));
    std::vector<double> levels;
    for (size_t k = 1; k <= count; ++k) {
        levels.push_back(amplitude_at(output, 1000.0 * static_cast<double>(k)));
    }
    return levels;
}

/// THD: the RMS sum of harmonics 2 to 19 against the fundamental.
double thd(const std::vector<double>& levels) {
    double sum = 0.0;
    for (size_t k = 1; k < levels.size(); ++k) { sum += levels[k] * levels[k]; }
    return std::sqrt(sum) / levels[0];
}

/// A sine of @p amplitude at @p frequency through a saturator settled at @p drive_db and
/// @p asymmetry. Returns the loudest component below 20 kHz that is neither DC, the sine nor
/// one of its harmonics below 24 kHz, against the sine, in dB. 2^14 frames at 48 kHz put 9 and
/// 15 kHz on whole bins (3072, 5120), and every alias with them, since at 2x and 4x the aliases
/// are multiples of 3 kHz (1024 bins).
double worst_alias_db(double frequency,
                      float drive_db,
                      float asymmetry,
                      double amplitude,
                      Factor factor,
                      bool antialiasing,
                      Filter filter = Filter::LinearPhase) {
    TestSaturator saturator = settled(drive_db, asymmetry, factor, antialiasing, filter);
    constexpr size_t k_size = 16384;
    const std::vector<float> output = render(saturator, sine(k_size + 4096, frequency, amplitude));
    RealFft fft;
    EXPECT_TRUE(fft.prepare(k_size));
    std::vector<std::complex<float>> bins(fft.num_bins());
    fft.forward(std::span<const float>(output).last(k_size), bins);
    const double hz_per_bin = k_rate / k_size;
    const auto signal = static_cast<size_t>(std::lround(frequency / hz_per_bin));
    const auto last = static_cast<size_t>(20000.0 / hz_per_bin);
    double worst = 0.0;
    for (size_t k = 1; k <= last; ++k) {
        const bool harmonic = k % signal == 0 && static_cast<double>(k) * hz_per_bin < 24000.0;
        if (!harmonic) { worst = std::max(worst, static_cast<double>(std::abs(bins[k]))); }
    }
    return db(worst / std::abs(bins[signal]));
}

/// The loudest component below 20 kHz of @p output's last 2^14 frames that is more than 12 bins
/// from DC and every harmonic of @p frequency, against the sine, in dB: the noise floor between
/// the harmonics. A Kaiser window (beta 20, sidelobes far below float's resolution) keeps the
/// sine's leakage out, so @p frequency need not sit on a bin and the signal need not repeat
/// within the frames (a repeating one would put any noise it carries on the harmonics).
double noise_floor_db(std::span<const float> output, double frequency) {
    constexpr size_t k_size = 16384;
    constexpr double k_beta = 20.0;
    const auto bessel_i0 = [](double x) {
        double term = 1.0;
        double sum = 1.0;
        for (int k = 1; k < 200 && term > sum * 1e-18; ++k) {
            term *= (x * x / 4.0) / static_cast<double>(k * k);
            sum += term;
        }
        return sum;
    };
    const std::span<const float> frames = output.last(k_size);
    std::vector<float> windowed(k_size);
    for (size_t n = 0; n < k_size; ++n) {
        const double r = (2.0 * static_cast<double>(n) / (k_size - 1)) - 1.0;
        const double window = bessel_i0(k_beta * std::sqrt(1.0 - (r * r))) / bessel_i0(k_beta);
        windowed[n] = static_cast<float>(window * frames[n]);
    }
    RealFft fft;
    EXPECT_TRUE(fft.prepare(k_size));
    std::vector<std::complex<float>> bins(fft.num_bins());
    fft.forward(windowed, bins);
    const double hz_per_bin = k_rate / k_size;
    const auto signal = static_cast<size_t>(std::lround(frequency / hz_per_bin));
    double peak = 0.0;
    for (size_t k = signal - 2; k <= signal + 2; ++k) {
        peak = std::max(peak, static_cast<double>(std::abs(bins[k])));
    }
    double worst = 0.0;
    for (size_t k = 1; static_cast<double>(k) * hz_per_bin < 20000.0; ++k) {
        const double harmonic = std::round(static_cast<double>(k) * hz_per_bin / frequency);
        const double distance =
            std::abs(static_cast<double>(k) - (harmonic * frequency / hz_per_bin));
        if (distance > 12.0) { worst = std::max(worst, static_cast<double>(std::abs(bins[k]))); }
    }
    return db(worst / peak);
}

/// The largest step from one sample to the next over @p signal from frame @p from on.
float largest_step(std::span<const float> signal, size_t from = 1) {
    float worst = 0.0f;
    for (size_t n = std::max<size_t>(from, 1); n < signal.size(); ++n) {
        worst = std::max(worst, std::abs(signal[n] - signal[n - 1]));
    }
    return worst;
}

}  // namespace

TEST(Saturator, DriveZeroIsABitExactBypass) {
    TestSaturator saturator;
    saturator.set_asymmetry(0.8f);
    saturator.prepare(k_rate, 256, 2);
    EXPECT_TRUE(saturator.is_bypassed());

    const std::vector<float> left = noise(1000, 1.0f, 1);
    const std::vector<float> right = noise(1000, 1.0f, 2);
    std::vector<float> l = left;
    std::vector<float> r = right;
    std::array<float*, 2> channels{l.data(), r.data()};
    saturator.process(BufferView(channels.data(), 2, l.size()));
    EXPECT_EQ(std::memcmp(l.data(), left.data(), l.size() * sizeof(float)), 0);
    EXPECT_EQ(std::memcmp(r.data(), right.data(), r.size() * sizeof(float)), 0);

    // Into the curve and out of it again: once the crossfade has ended, the bypass is back.
    saturator.set_drive_db(12.0f);
    (void)render(saturator, noise(24000, 0.5f, 3));
    EXPECT_FALSE(saturator.is_bypassed());
    saturator.set_drive_db(0.0f);
    (void)render(saturator, noise(1024, 0.5f, 4));
    EXPECT_TRUE(saturator.is_bypassed());
    const std::vector<float> after = noise(1000, 1.0f, 5);
    const std::vector<float> through = render(saturator, after);
    EXPECT_EQ(std::memcmp(through.data(), after.data(), after.size() * sizeof(float)), 0);
}

// Quiet and band-limited, so the curve is all but linear: the output is the input through the
// oversampler (a delay of latency() frames, LinearPhase) and the curve's two-point evaluation
// (half an oversampled sample more, and cos(pi f / (factor fs)) in level), with ADAA and without.
TEST(Saturator, OutputLagsTheInputByTheLatencyAndHalfAnOversampledSample) {
    struct Component {
        double m_frequency;
        double m_amplitude;
    };
    const std::array components{Component{300.0, 0.004},
                                Component{2100.0, 0.003},
                                Component{7300.0, 0.003}};
    std::vector<float> input(9600, 0.0f);
    for (const Component& c : components) {
        const std::vector<float> part = sine(input.size(), c.m_frequency, c.m_amplitude);
        for (size_t n = 0; n < input.size(); ++n) { input[n] += part[n]; }
    }
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        for (const bool antialiasing : {false, true}) {
            TestSaturator saturator = settled(1.0f, 0.0f, factor, antialiasing);
            const std::vector<float> output = render(saturator, input);
            const double f = static_cast<double>(factor == Factor::Two ? 2 : 4);
            const double delay = static_cast<double>(saturator.latency()) + (0.5 / f);
            double worst = 0.0;
            for (size_t n = 2000; n < output.size(); ++n) {
                double expected = 0.0;
                for (const Component& c : components) {
                    const double w = 2.0 * std::numbers::pi * c.m_frequency / k_rate;
                    expected += c.m_amplitude * std::cos(0.5 * w / f) *
                                std::sin(w * (static_cast<double>(n) - delay));
                }
                worst = std::max(worst, std::abs(output[n] - expected));
            }
            EXPECT_LT(worst, 1e-6) << "factor " << f << ", antialiasing " << antialiasing;
        }
    }
}

// The two-point evaluation's level at 20 kHz, with ADAA and without: cos(pi 20 kHz / (factor fs)),
// -0.47 dB at 4x and -2.0 dB at 2x (the filters add nothing measurable there).
TEST(Saturator, TwoPointEvaluationLowers20kHzTheSameWithAndWithoutAntialiasing) {
    const std::vector<float> input = sine(72000, 20000.0, 0.001);
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        const double f = factor == Factor::Two ? 2.0 : 4.0;
        const double expected = db(std::cos(std::numbers::pi * 20000.0 / (f * k_rate)));
        for (const bool antialiasing : {false, true}) {
            TestSaturator saturator = settled(1.0f, 0.0f, factor, antialiasing);
            const double gain = db(amplitude_at(render(saturator, input), 20000.0) / 0.001);
            EXPECT_NEAR(gain, expected, 0.01)
                << "factor " << f << ", antialiasing " << antialiasing;
            RecordProperty(std::string("gain_dB_20kHz_") + (f == 2.0 ? "2x" : "4x") +
                               (antialiasing ? "_adaa_on" : "_adaa_off"),
                           std::to_string(gain));
        }
    }
}

TEST(Saturator, SymmetricCurveMakesOnlyOddHarmonics) {
    const std::vector<double> levels = harmonics(12.0f, 0.0f, k_minus_12_dbfs, 5);
    const double h1 = levels[0];
    EXPECT_LT(db(levels[1] / h1), -100.0);  // H2
    EXPECT_LT(db(levels[3] / h1), -100.0);  // H4
    EXPECT_GT(db(levels[2] / h1), -30.0);   // H3
    RecordProperty("H3_dB", std::to_string(db(levels[2] / h1)));
}

TEST(Saturator, AsymmetryAddsEvenHarmonics) {
    double previous_h2 = -1000.0;
    for (const float asymmetry : {0.25f, 0.5f, 1.0f}) {
        const std::vector<double> levels = harmonics(12.0f, asymmetry, k_minus_12_dbfs, 4);
        const double h2 = db(levels[1] / levels[0]);
        const double h3 = db(levels[2] / levels[0]);
        EXPECT_GT(h2, previous_h2) << "asymmetry " << asymmetry;
        previous_h2 = h2;
        if (asymmetry == 1.0f) { EXPECT_GT(h2, h3); }
        RecordProperty("H2_dB_at_" + std::to_string(asymmetry), std::to_string(h2));
        RecordProperty("H3_dB_at_" + std::to_string(asymmetry), std::to_string(h3));
    }
    EXPECT_GT(previous_h2, -20.0);
}

// THD and the even/odd balance of a -12 dBFS 1 kHz sine at drives 6 / 12 / 24 dB and
// asymmetries 0 / 0.3 / 1, against the measured table (H2, H3 in dB re the fundamental, THD in
// %) with margins of 1 dB and 5 % of the THD. Asymmetry 0 makes no H2 (below -100 dB).
TEST(Saturator, HarmonicsAgainstDriveAndAsymmetry) {
    struct Expected {
        float m_drive_db;
        float m_asymmetry;
        double m_h2_db;  // NaN: below -100 dB
        double m_h3_db;
        double m_thd_percent;
    };
    constexpr double k_none = std::numeric_limits<double>::quiet_NaN();
    const std::array expected{
        Expected{6.0f, 0.0f, k_none, -34.2, 1.95},
        Expected{6.0f, 0.3f, -29.5, -34.7, 3.83},
        Expected{6.0f, 1.0f, -19.5, -41.7, 10.57},
        Expected{12.0f, 0.0f, k_none, -23.6, 6.65},
        Expected{12.0f, 0.3f, -22.2, -24.5, 9.90},
        Expected{12.0f, 1.0f, -12.5, -45.0, 23.9},
        Expected{24.0f, 0.0f, k_none, -11.4, 29.9},
        Expected{24.0f, 0.3f, -23.6, -11.5, 30.4},
        Expected{24.0f, 1.0f, -13.1, -13.7, 34.7},
    };
    for (const Expected& e : expected) {
        const std::vector<double> levels =
            harmonics(e.m_drive_db, e.m_asymmetry, k_minus_12_dbfs, 19);
        const double h2 = db(levels[1] / levels[0]);
        const double h3 = db(levels[2] / levels[0]);
        const double thd_percent = 100.0 * thd(levels);
        const std::string name = std::to_string(static_cast<int>(e.m_drive_db)) + "dB_asym_" +
                                 std::to_string(e.m_asymmetry);
        RecordProperty("H2_dB_" + name, std::to_string(h2));
        RecordProperty("H3_dB_" + name, std::to_string(h3));
        RecordProperty("THD_percent_" + name, std::to_string(thd_percent));
        if (std::isnan(e.m_h2_db)) {
            EXPECT_LT(h2, -100.0) << name;
        } else {
            EXPECT_NEAR(h2, e.m_h2_db, 1.0) << name;
        }
        EXPECT_NEAR(h3, e.m_h3_db, 1.0) << name;
        EXPECT_NEAR(thd_percent, e.m_thd_percent, 0.05 * e.m_thd_percent) << name;
    }
}

TEST(Saturator, DistortionGrowsWithDrive) {
    double previous = 0.0;
    for (const float drive_db : {3.0f, 6.0f, 12.0f, 18.0f, 24.0f}) {
        const double distortion = thd(harmonics(drive_db, 0.0f, k_minus_12_dbfs, 19));
        EXPECT_GT(distortion, previous) << drive_db << " dB";
        previous = distortion;
        RecordProperty("THD_percent_at_" + std::to_string(drive_db) + "dB",
                       std::to_string(100.0 * distortion));
    }
    EXPECT_LT(thd(harmonics(3.0f, 0.0f, k_minus_12_dbfs, 19)), 0.02);
}

// The output gain is 1 over the curve's slope at rest, so what stays in its linear part keeps
// its level whatever the drive and asymmetry.
TEST(Saturator, QuietSignalsKeepTheirLevel) {
    const std::vector<float> input = sine(72000, 1000.0, 0.01);  // -40 dBFS
    const double rms_in = ac_rms(input);
    for (const float drive_db : {1.0f, 6.0f, 12.0f, 18.0f, 24.0f}) {
        for (const float asymmetry : {0.0f, 0.3f, 1.0f}) {
            TestSaturator saturator = settled(drive_db, asymmetry);
            const double change = db(ac_rms(render(saturator, input)) / rms_in);
            // The curve's third-order term at 24 dB, asymmetry 0: -0.055 dB.
            EXPECT_NEAR(change, 0.0, 0.06) << drive_db << " dB, asymmetry " << asymmetry;
            if (asymmetry == 0.3f) {
                RecordProperty("change_dB_minus40dBFS_drive_" + std::to_string(drive_db),
                               std::to_string(change));
            }
        }
    }
}

// Up to asymmetry 0.6 no level comes out louder than it went in, at any drive. Above that the
// curve's steeper side (its slope peaks at u = -b, cosh(b)^2 times the slope at rest) lifts a
// sine around -25 dBFS at high drive, by up to 1.3 dB at asymmetry 1 and 24 dB.
TEST(Saturator, NoLevelComesOutLouderUpToAsymmetry0_6) {
    for (const float asymmetry : {0.0f, 0.3f, 0.6f}) {
        for (const float drive_db : {6.0f, 12.0f, 24.0f}) {
            for (const double level_db : {-60.0, -40.0, -30.0, -24.0, -18.0, -12.0, -6.0, 0.0}) {
                const double amplitude = std::pow(10.0, level_db / 20.0);
                const std::vector<float> input = sine(72000, 1000.0, amplitude);
                TestSaturator saturator = settled(drive_db, asymmetry);
                const double change = db(ac_rms(render(saturator, input)) / ac_rms(input));
                EXPECT_LE(change, 0.01)
                    << level_db << " dBFS, " << drive_db << " dB, asymmetry " << asymmetry;
            }
        }
    }
}

// Louder signals reach the curve's knee: the more drive, the more their peaks are compressed.
TEST(Saturator, LouderSignalsAreCompressedWithDrive) {
    for (const double amplitude : {k_minus_12_dbfs, 1.0}) {
        const std::vector<float> input = sine(72000, 1000.0, amplitude);
        const double rms_in = ac_rms(input);
        double previous = 0.0;
        for (const float drive_db : {6.0f, 12.0f, 18.0f, 24.0f}) {
            TestSaturator saturator = settled(drive_db, 0.3f);
            const double change = db(ac_rms(render(saturator, input)) / rms_in);
            EXPECT_LT(change, previous) << db(amplitude) << " dBFS, " << drive_db << " dB";
            previous = change;
            RecordProperty("change_dB_at_" + std::to_string(db(amplitude)) + "dBFS_drive_" +
                               std::to_string(drive_db),
                           std::to_string(change));
        }
    }
}

// The worst alias below 20 kHz of full-scale 9 and 15 kHz sines against the drive, at 2x and
// 4x, with ADAA on and off. What is left at 4x without ADAA is the curve's own folding of the
// harmonics above 96 kHz; ADAA removes most of it.
TEST(Saturator, AliasesAgainstDriveFactorAndAntialiasing) {
    for (const double frequency : {9000.0, 15000.0}) {
        for (const float asymmetry : {0.0f, 0.3f}) {
            for (const float drive_db : {6.0f, 12.0f, 20.0f, SaturatorImpl::k_max_drive_db}) {
                for (const Factor factor : {Factor::Two, Factor::Four}) {
                    const double off =
                        worst_alias_db(frequency, drive_db, asymmetry, 1.0, factor, false);
                    const double on =
                        worst_alias_db(frequency, drive_db, asymmetry, 1.0, factor, true);
                    const std::string name = std::to_string(static_cast<int>(frequency)) + "Hz_" +
                                             (factor == Factor::Two ? "2x" : "4x") + "_asym_" +
                                             std::to_string(asymmetry) + "_drive_" +
                                             std::to_string(static_cast<int>(drive_db));
                    RecordProperty("alias_dB_" + name + "_adaa_off", std::to_string(off));
                    RecordProperty("alias_dB_" + name + "_adaa_on", std::to_string(on));
                    EXPECT_LT(on, off + 1.0) << name;  // ADAA never makes it worse
                    if (drive_db == SaturatorImpl::k_max_drive_db && factor == Factor::Four) {
                        // The bound at the range's end: 4x with ADAA.
                        EXPECT_LT(on, -50.0) << name;
                        EXPECT_LT(on, off - 15.0) << name;
                        EXPECT_LT(off, -20.0) << name;
                    }
                }
            }
        }
    }
}

// The same table with the LowLatency (IIR) filters at 4x: their stopbands (112 and 103 dB)
// leave the aliases to the curve as the FIRs do.
TEST(Saturator, AliasesWithTheLowLatencyFilters) {
    for (const double frequency : {9000.0, 15000.0}) {
        for (const float drive_db : {6.0f, 12.0f, 20.0f, SaturatorImpl::k_max_drive_db}) {
            const double off = worst_alias_db(frequency,
                                              drive_db,
                                              0.0f,
                                              1.0,
                                              Factor::Four,
                                              false,
                                              Filter::LowLatency);
            const double on = worst_alias_db(frequency,
                                             drive_db,
                                             0.0f,
                                             1.0,
                                             Factor::Four,
                                             true,
                                             Filter::LowLatency);
            const double linear_phase =
                worst_alias_db(frequency, drive_db, 0.0f, 1.0, Factor::Four, true);
            const std::string name = std::to_string(static_cast<int>(frequency)) + "Hz_drive_" +
                                     std::to_string(static_cast<int>(drive_db));
            RecordProperty("low_latency_alias_dB_" + name + "_adaa_off", std::to_string(off));
            RecordProperty("low_latency_alias_dB_" + name + "_adaa_on", std::to_string(on));
            // Below about -100 dBc what is left is the filters' own stopband, not the curve's
            // aliases: compare only above it.
            if (off > -100.0) {
                EXPECT_LT(on, off + 1.0) << name;
                EXPECT_NEAR(on, linear_phase, 3.0) << name;
            }
            if (drive_db == SaturatorImpl::k_max_drive_db) {
                EXPECT_LT(on, -50.0) << name;
                EXPECT_LT(on, off - 15.0) << name;
            }
        }
    }
}

// A -12 dBFS 9 kHz sine at full drive: what stays of the aliases at a common level.
TEST(Saturator, AliasesOfAQuieter9kHzSineAtFullDrive) {
    const float drive_db = SaturatorImpl::k_max_drive_db;
    const double plain_4x =
        worst_alias_db(9000.0, drive_db, 0.0f, k_minus_12_dbfs, Factor::Four, false);
    const double plain_2x =
        worst_alias_db(9000.0, drive_db, 0.0f, k_minus_12_dbfs, Factor::Two, false);
    const double adaa_4x =
        worst_alias_db(9000.0, drive_db, 0.0f, k_minus_12_dbfs, Factor::Four, true);
    RecordProperty("alias_dB_9000Hz_minus12dBFS_4x_adaa_off", std::to_string(plain_4x));
    RecordProperty("alias_dB_9000Hz_minus12dBFS_2x_adaa_off", std::to_string(plain_2x));
    RecordProperty("alias_dB_9000Hz_minus12dBFS_4x_adaa_on", std::to_string(adaa_4x));
    EXPECT_LT(plain_4x, -65.0);
    EXPECT_LT(plain_4x, plain_2x - 20.0);
    EXPECT_LT(adaa_4x, -90.0);
}

// ADAA takes a difference of log cosh values that are much larger than the difference; in float
// that cancellation would add noise (-52 dBc here, measured). A quiet sine through it shows the
// floor between the harmonics.
TEST(Saturator, AntialiasingAddsNoCancellationNoise) {
    for (const bool antialiasing : {false, true}) {
        TestSaturator saturator =
            settled(SaturatorImpl::k_max_drive_db, 0.3f, Factor::Four, antialiasing);
        const std::vector<float> output = render(saturator, sine(16384 + 4096, 1001.3, 0.001));
        const double floor = noise_floor_db(output, 1001.3);
        RecordProperty(
            std::string("noise_floor_dB_minus60dBFS_adaa_") + (antialiasing ? "on" : "off"),
            std::to_string(floor));
        EXPECT_LT(floor, -110.0) << "antialiasing " << antialiasing;
    }
}

// ADAA delays by half an oversampled sample; switching it crossfades the two, so the output
// does not step.
TEST(Saturator, SwitchingAntialiasingDoesNotStep) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        const std::vector<float> input = sine(48000, 200.0, 1.0);
        float steady = 0.0f;
        for (const bool antialiasing : {false, true}) {
            TestSaturator saturator =
                settled(SaturatorImpl::k_max_drive_db, 0.3f, Factor::Four, antialiasing, filter);
            steady = std::max(steady, largest_step(render(saturator, input), 4800));
        }
        TestSaturator saturator =
            settled(SaturatorImpl::k_max_drive_db, 0.3f, Factor::Four, true, filter);
        std::vector<float> output = input;
        for (size_t start = 0; start < output.size(); start += 256) {
            if (start == 9984 || start == 30208) { saturator.set_antialiasing(false); }
            if (start == 19968 || start == 40192) { saturator.set_antialiasing(true); }
            float* channel = output.data() + start;
            saturator.process(BufferView(channel, std::min<size_t>(256, output.size() - start)));
        }
        EXPECT_LE(largest_step(output, 4800), 1.1f * steady) << static_cast<int>(filter);

        // Switched on, ADAA starts from the state it kept: the output is the one of a saturator
        // that had it on all along (after the crossfade).
        TestSaturator always =
            settled(SaturatorImpl::k_max_drive_db, 0.3f, Factor::Four, true, filter);
        const std::vector<float> reference = render(always, input);
        float worst = 0.0f;
        for (size_t n = 40192 + 960; n < output.size(); ++n) {
            worst = std::max(worst, std::abs(output[n] - reference[n]));
        }
        EXPECT_LT(worst, 1e-4f) << static_cast<int>(filter);
    }
}

// Switching ADAA crossfades the two paths over k_crossfade_ms: halfway through the crossfade the
// output lies halfway between a saturator that had ADAA off all along and one that had it on,
// away from both by about half their difference. A hard switch is all of one there (0 from it):
// this test fails without the crossfade. A -6 dBFS 3 kHz sine at 12 dB, where the two differ
// by their aliases. The crossfade reaches 1/2 about 240 frames into the block that switches
// (4x: 0.533 per 256-frame block), seen at the output the decimator's delay (latency() / 2)
// later.
TEST(Saturator, SwitchingAntialiasingCrossfadesBetweenTheTwoPaths) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        const std::vector<float> input = sine(48128, 3000.0, 0.5);  // 188 blocks of 256
        TestSaturator off = settled(12.0f, 0.0f, Factor::Four, false, filter);
        TestSaturator on = settled(12.0f, 0.0f, Factor::Four, true, filter);
        const std::vector<float> without = render(off, input);
        const std::vector<float> with = render(on, input);

        TestSaturator saturator = settled(12.0f, 0.0f, Factor::Four, false, filter);
        constexpr size_t k_switch_on = 9984;
        constexpr size_t k_switch_off = 30208;
        std::vector<float> output = input;
        for (size_t start = 0; start < output.size(); start += 256) {
            if (start == k_switch_on) { saturator.set_antialiasing(true); }
            if (start == k_switch_off) { saturator.set_antialiasing(false); }
            float* channel = output.data() + start;
            saturator.process(BufferView(channel, 256));
        }

        for (const size_t switch_at : {k_switch_on, k_switch_off}) {
            const size_t middle = switch_at + 240 + (saturator.latency() / 2);
            double from_off = 0.0;
            double from_on = 0.0;
            double apart = 0.0;
            for (size_t n = middle - 16; n <= middle + 16; ++n) {
                from_off += std::pow(output[n] - without[n], 2.0);
                from_on += std::pow(output[n] - with[n], 2.0);
                apart += std::pow(with[n] - without[n], 2.0);
            }
            ASSERT_GT(std::sqrt(apart / 33.0), 1e-6);  // the paths differ measurably here
            const double to_off = std::sqrt(from_off / apart);
            const double to_on = std::sqrt(from_on / apart);
            EXPECT_GT(to_off, 0.3) << "filter " << static_cast<int>(filter) << ", at " << switch_at;
            EXPECT_LT(to_off, 0.7) << "filter " << static_cast<int>(filter) << ", at " << switch_at;
            EXPECT_GT(to_on, 0.3) << "filter " << static_cast<int>(filter) << ", at " << switch_at;
            EXPECT_LT(to_on, 0.7) << "filter " << static_cast<int>(filter) << ", at " << switch_at;
        }
        // Long after each switch it is the one or the other, sample for sample.
        float worst_on = 0.0f;
        float worst_off = 0.0f;
        for (size_t n = k_switch_on + 2048; n < k_switch_off; ++n) {
            worst_on = std::max(worst_on, std::abs(output[n] - with[n]));
        }
        for (size_t n = k_switch_off + 2048; n < output.size(); ++n) {
            worst_off = std::max(worst_off, std::abs(output[n] - without[n]));
        }
        EXPECT_LT(worst_on, 1e-6f) << static_cast<int>(filter);
        EXPECT_LT(worst_off, 1e-6f) << static_cast<int>(filter);
    }
}

TEST(Saturator, ParameterStepsDoNotClick) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        const std::vector<float> input = sine(48000 * 3 / 2, 200.0, k_minus_12_dbfs);

        // The largest sample-to-sample step of the output, settled, at each setting the run passes.
        float steady = 0.0f;
        for (const auto [drive_db, asymmetry] : {std::pair{0.0f, 0.0f},
                                                 std::pair{24.0f, 0.0f},
                                                 std::pair{24.0f, 1.0f},
                                                 std::pair{6.0f, 1.0f}}) {
            TestSaturator saturator = settled(drive_db, asymmetry, Factor::Four, true, filter);
            steady = std::max(steady, largest_step(render(saturator, input), 4800));
        }

        // Each step lands mid-period, at the steepest part of the sine.
        TestSaturator saturator = settled(0.0f, 0.0f, Factor::Four, true, filter);
        std::vector<float> output = input;
        const auto block = [&](size_t start) {
            float* channel = output.data() + start;
            saturator.process(BufferView(channel, std::min<size_t>(256, output.size() - start)));
        };
        for (size_t start = 0; start < output.size(); start += 256) {
            if (start == 12000) { saturator.set_drive_db(24.0f); }  // out of the bypass
            if (start == 24000) { saturator.set_asymmetry(1.0f); }
            if (start == 36000) { saturator.set_drive_db(6.0f); }
            if (start == 48000) { saturator.set_drive_db(0.0f); }  // back into it
            if (start == 60000) { saturator.set_drive_db(24.0f); }
            block(start);
        }
        EXPECT_LE(largest_step(output), 1.1f * steady) << static_cast<int>(filter);
    }
}

TEST(Saturator, ChannelsAreIndependentAndExtraOnesPass) {
    const std::vector<float> a = sine(4096, 440.0, 0.5);
    const std::vector<float> b = noise(4096, 0.3f);
    const std::vector<float> c = noise(4096, 0.7f, 9);
    TestSaturator mono_a = settled(12.0f, 0.5f);
    TestSaturator mono_b = settled(12.0f, 0.5f);
    const std::vector<float> a_alone = render(mono_a, a);
    const std::vector<float> b_alone = render(mono_b, b);

    TestSaturator stereo;
    stereo.set_drive_db(12.0f);
    stereo.set_asymmetry(0.5f);
    stereo.prepare(k_rate, 256, 2);
    std::vector<float> x = a;
    std::vector<float> y = b;
    std::vector<float> z = c;
    for (size_t start = 0; start < x.size(); start += 256) {
        std::array<float*, 3> channels{x.data() + start, y.data() + start, z.data() + start};
        stereo.process(BufferView(channels.data(), 3, 256));
    }
    EXPECT_EQ(x, a_alone);
    EXPECT_EQ(y, b_alone);
    EXPECT_EQ(z, c);
}

TEST(Saturator, BlockSizeDoesNotChangeASettledOutput) {
    const std::vector<float> input = noise(10000, 0.8f);
    TestSaturator at_64 = settled(18.0f, 0.3f);
    TestSaturator at_256 = settled(18.0f, 0.3f);
    TestSaturator at_1000 = settled(18.0f, 0.3f);  // longer than max_block: split inside
    const std::vector<float> reference = render(at_256, input, 256);
    EXPECT_EQ(render(at_64, input, 64), reference);
    EXPECT_EQ(render(at_1000, input, 1000), reference);
}

TEST(Saturator, ShapeIsTheCompensatedCurve) {
    EXPECT_EQ(SaturatorImpl::shape(0.37f, 0.0f, 1.0f), 0.37f);  // drive 0: the identity
    EXPECT_EQ(SaturatorImpl::shape(0.0f, 18.0f, 1.0f), 0.0f);   // silence stays silent
    float previous = SaturatorImpl::shape(-1.0f, 12.0f, 0.5f);
    for (int i = -99; i <= 100; ++i) {
        const float value = SaturatorImpl::shape(static_cast<float>(i) / 100.0f, 12.0f, 0.5f);
        EXPECT_GT(value, previous);
        previous = value;
    }
    // The curve's slope at 0 is 1, which is what compensation() makes it.
    for (const float drive_db : {0.5f, 12.0f, 24.0f}) {
        for (const float asymmetry : {0.0f, 0.3f, 1.0f}) {
            constexpr float k_step = 1e-4f;
            const float slope = (SaturatorImpl::shape(k_step, drive_db, asymmetry) -
                                 SaturatorImpl::shape(-k_step, drive_db, asymmetry)) /
                                (2.0f * k_step);
            EXPECT_NEAR(slope, 1.0f, 1e-3f) << drive_db << " dB, asymmetry " << asymmetry;
        }
    }
}

TEST(Saturator, CompensationIsOneOverTheSlopeAtRest) {
    for (const float drive_db : {0.0f, 0.5f, 6.0f, 12.0f, 24.0f}) {
        for (const float asymmetry : {0.0f, 0.3f, 1.0f}) {
            const double g = std::pow(10.0, drive_db / 20.0);
            const double tb = std::tanh(asymmetry * SaturatorImpl::k_max_bias * (1.0 - (1.0 / g)));
            const double expected = 1.0 / (g * (1.0 - (tb * tb)));
            EXPECT_NEAR(SaturatorImpl::compensation(drive_db, asymmetry), expected, 1e-6 * expected)
                << drive_db << " dB, asymmetry " << asymmetry;
        }
    }
}

// reset() clears what the processed audio left: afterwards the output is a fresh saturator's.
TEST(Saturator, ResetIsAFreshStart) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        const std::vector<float> input = noise(4096, 0.7f, 3);
        TestSaturator used = settled(18.0f, 0.4f, Factor::Four, true, filter);
        (void)render(used, noise(8192, 0.9f, 4));
        used.reset();
        TestSaturator fresh = settled(18.0f, 0.4f, Factor::Four, true, filter);
        EXPECT_EQ(render(used, input), render(fresh, input)) << static_cast<int>(filter);
    }
}

// The parameters are read at the start of every process() call, at its modulation_offset, so
// process_modulated() reads them at each change point.
TEST(Saturator, ParametersAreReadAtTheModulationOffset) {
    TestSaturator saturator = settled(12.0f, 0.0f);
    saturator.m_read_offsets.clear();
    saturator.m_read_offsets.reserve(8);
    std::vector<float> block = noise(256, 0.5f);
    const std::array<uint32_t, 2> change_points{64, 192};
    saturator.process_modulated(BufferView(block.data(), block.size()), change_points);
    EXPECT_EQ(saturator.m_read_offsets, (std::vector<uint32_t>{0, 64, 192}));
}

TEST(Saturator, ProcessBeforePrepareLeavesTheSamples) {
    TestSaturator saturator;
    saturator.set_drive_db(12.0f);
    const std::vector<float> input = noise(512, 0.5f);
    std::vector<float> samples = input;
    saturator.process(BufferView(samples.data(), samples.size()));
    EXPECT_EQ(samples, input);
    std::vector<float> dry(samples.size(), 0.0f);
    saturator.process_with_dry(BufferView(samples.data(), samples.size()),
                               0,
                               BufferView(dry.data(), dry.size()));
    EXPECT_EQ(samples, input);
    EXPECT_EQ(dry, input);
}

// A constant input reaches the curve as a constant: consecutive arguments are equal and ADAA's
// quotient would be 0/0. The midpoint branch takes the curve there instead, so the output is
// the curve's value, finite and steady.
TEST(Saturator, AntialiasingTakesTheMidpointForEqualSamples) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        TestSaturator saturator = settled(12.0f, 0.3f, Factor::Four, true, filter);
        const std::vector<float> output = render(saturator, std::vector<float>(48000, 0.3f));
        const float expected = SaturatorImpl::shape(0.3f, 12.0f, 0.3f);
        for (size_t n = 24000; n < output.size(); ++n) {
            ASSERT_TRUE(std::isfinite(output[n])) << n;
            ASSERT_NEAR(output[n], expected, 1e-5f) << n << ", filter " << static_cast<int>(filter);
        }
    }
}

TEST(Saturator, ParametersAreClamped) {
    const std::vector<float> input = noise(4096, 0.8f);
    // A negative or NaN drive is 0: the bypass.
    for (const float drive_db : {-3.0f, std::nanf("")}) {
        TestSaturator saturator = settled(drive_db, 0.5f);
        EXPECT_TRUE(saturator.is_bypassed());
        EXPECT_EQ(render(saturator, input), input);
    }
    // Above the range, the range's end.
    TestSaturator loud = settled(99.0f, 7.0f);
    TestSaturator full = settled(SaturatorImpl::k_max_drive_db, 1.0f);
    EXPECT_EQ(render(loud, input), render(full, input));
    TestSaturator below = settled(12.0f, -0.5f);
    TestSaturator symmetric = settled(12.0f, 0.0f);
    EXPECT_EQ(render(below, input), render(symmetric, input));
    // A NaN asymmetry is 0.
    TestSaturator nan_asymmetry = settled(12.0f, std::nanf(""));
    TestSaturator zero_asymmetry = settled(12.0f, 0.0f);
    EXPECT_EQ(render(nan_asymmetry, input), render(zero_asymmetry, input));
    EXPECT_EQ(SaturatorImpl::shape(0.4f, 12.0f, std::nanf("")),
              SaturatorImpl::shape(0.4f, 12.0f, 0.0f));
}

TEST(Saturator, LatencyIsReportedWhileTheCurveRuns) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        for (const Factor factor : {Factor::Two, Factor::Four}) {
            TestSaturator saturator(factor, filter);
            EXPECT_EQ(saturator.filter(), filter);
            saturator.prepare(k_rate, 256, 1);
            const auto latency = static_cast<uint32_t>(saturator.latency());
            // LowLatency's delay is a phase response, reported as none (and the dry follows it).
            const uint32_t reported = filter == Filter::LinearPhase ? latency : 0u;
            if (filter == Filter::LinearPhase) {
                EXPECT_EQ(latency, factor == Factor::Two ? 39u : 48u);
            } else {
                EXPECT_EQ(latency, factor == Factor::Two ? 4u : 5u);
            }
            EXPECT_EQ(saturator.max_latency_samples(), reported);
            EXPECT_EQ(saturator.latency_samples(), 0u);  // drive 0: the bypass
            saturator.set_drive_db(6.0f);
            (void)render(saturator, noise(256, 0.5f));
            EXPECT_EQ(saturator.latency_samples(), reported);
            saturator.set_drive_db(0.0f);
            (void)render(saturator, noise(1024, 0.5f));  // past the crossfade
            EXPECT_EQ(saturator.latency_samples(), 0u);
        }
    }
}

// A quiet signal comes out of the curve as it goes in, so the wet and the dry of
// process_with_dry() line up: with LowLatency the dry goes through the same filters and is the
// wet sample for sample, through the bypass, its crossfades and the curve; with LinearPhase the
// dry is the input and lines up with the wet latency_samples() later (up to the curve's half
// oversampled sample, which the tolerance allows for).
TEST(Saturator, DryLinesUpWithTheWetOfAQuietSignal) {
    std::vector<float> input = sine(24000, 300.0, 0.0005);
    const std::vector<float> mid = sine(24000, 1000.0, 0.0005);
    for (size_t n = 0; n < input.size(); ++n) { input[n] += mid[n]; }
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        TestSaturator saturator = settled(0.0f, 0.0f, Factor::Four, true, filter);
        std::vector<float> wet = input;
        std::vector<float> dry(input.size(), 0.0f);
        // 24000 frames are not a whole number of blocks: the last one is the 192 that are left.
        for (size_t start = 0; start < wet.size(); start += 256) {
            if (start == 4096) { saturator.set_drive_db(6.0f); }   // out of the bypass
            if (start == 16384) { saturator.set_drive_db(0.0f); }  // back into it
            const size_t frames = std::min<size_t>(256, wet.size() - start);
            float* w = wet.data() + start;
            float* d = dry.data() + start;
            saturator.process_with_dry(BufferView(w, frames), 0, BufferView(d, frames));
        }
        // LowLatency: everywhere. LinearPhase: while the curve runs, past the crossfade in and
        // before the one out (the bypass is undelayed, the Graph's delay of the dry is not).
        const bool linear_phase = filter == Filter::LinearPhase;
        const size_t lag = linear_phase ? saturator.latency() : 0;
        const size_t first = linear_phase ? 4096 + 480 + 256 : 1024;
        const size_t last = linear_phase ? 16384 : wet.size();
        float worst = 0.0f;
        size_t worst_at = 0;
        for (size_t n = first; n < last; ++n) {
            if (std::abs(wet[n] - dry[n - lag]) > worst) {
                worst = std::abs(wet[n] - dry[n - lag]);
                worst_at = n;
            }
        }
        // LowLatency: 1e-9 where the drive is settled (the curve's cubic term), 7e-8 while it
        // ramps (-83 dB of the signal: the two-point evaluation takes the previous argument at
        // the previous gain); LinearPhase: also the eighth of a frame between the wet and the
        // dry, at 1 kHz 1.6 % of it.
        EXPECT_LT(worst, filter == Filter::LowLatency ? 1e-7f : 2e-5f)
            << "filter " << static_cast<int>(filter) << ", at frame " << worst_at;
    }
}

// LowLatency's output lags a quiet, band-limited input by latency() frames at its lowest
// component and a little more at its highest: the correlation peaks within a frame of it.
TEST(Saturator, LowLatencyOutputLagsByAboutTheLatency) {
    std::vector<float> input = sine(9600, 300.0, 0.004);
    const std::vector<float> mid = sine(9600, 1000.0, 0.003);
    for (size_t n = 0; n < input.size(); ++n) { input[n] += mid[n]; }
    TestSaturator saturator = settled(1.0f, 0.0f, Factor::Four, false, Filter::LowLatency);
    const std::vector<float> output = render(saturator, input);
    size_t best_lag = 0;
    double best = -1e30;
    for (size_t lag = 0; lag < 20; ++lag) {
        double ab = 0.0;
        for (size_t n = 2000; n < input.size(); ++n) {
            ab += static_cast<double>(output[n]) * input[n - lag];
        }
        if (ab > best) {
            best = ab;
            best_lag = lag;
        }
    }
    EXPECT_LE(std::abs(static_cast<int>(best_lag) - static_cast<int>(saturator.latency())), 1);
}

TEST(Saturator, PrepareRejectsBadArguments) {
    TestSaturator saturator;
    EXPECT_THROW(saturator.prepare(0.0, 256, 1), std::invalid_argument);
    EXPECT_THROW(saturator.prepare(std::nan(""), 256, 1), std::invalid_argument);
    EXPECT_THROW(saturator.prepare(k_rate, 0, 1), std::invalid_argument);
}

namespace {

float rt_block(TestSaturator& saturator,
               float* const* channels,
               float* const* dry,
               size_t frames,
               float drive_db,
               float asymmetry,
               bool antialiasing) TANH_NONBLOCKING_FUNCTION {
    saturator.set_drive_db(drive_db);
    saturator.set_asymmetry(asymmetry);
    saturator.set_antialiasing(antialiasing);
    if (dry != nullptr) {
        saturator.process_with_dry(BufferView(channels, 2, frames), 0, BufferView(dry, 2, frames));
    } else {
        saturator.process(BufferView(channels, 2, frames));
    }
    return channels[0][frames - 1] + channels[1][frames - 1];
}

}  // namespace

// Under -DTANH_WITH_RTSAN=ON this aborts on any allocation or lock in the audio path, through
// the bypass, both crossfades, the ramps and switching ADAA.
TEST(Saturator, AudioPathIsRealtimeSafe) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        TestSaturator saturator(Factor::Four, filter);
        saturator.prepare(k_rate, 256, 2);
        std::vector<float> left = noise(256, 0.5f, 1);
        std::vector<float> right = noise(256, 0.5f, 2);
        std::array<float*, 2> channels{left.data(), right.data()};
        std::vector<float> dry_left(256);
        std::vector<float> dry_right(256);
        std::array<float*, 2> dry{dry_left.data(), dry_right.data()};
        float acc = 0.0f;
        for (size_t block = 0; block < 200; ++block) {
            const float drive_db = (block / 50) % 2 == 1 ? 18.0f : 0.0f;
            const float asymmetry = block > 100 ? 1.0f : 0.0f;
            const bool antialiasing = (block / 25) % 2 == 0;
            // Every other block with the dry, so both paths run.
            float* const* with_dry = block % 2 == 0 ? dry.data() : nullptr;
            acc += std::abs(rt_block(saturator,
                                     channels.data(),
                                     with_dry,
                                     256,
                                     drive_db,
                                     asymmetry,
                                     antialiasing));
        }
        EXPECT_GT(acc, 0.0f);
    }
}
