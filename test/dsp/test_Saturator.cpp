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
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

using thl::core::BufferView;
using thl::dsp::fft::RealFft;
using thl::dsp::fx::SaturatorImpl;
using Factor = thl::dsp::utils::Oversampler::Factor;
using Filter = thl::dsp::utils::Oversampler::Filter;

/// A saturator with plain settable parameters.
class TestSaturator : public SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;

    float m_drive_db = 0.0f;
    float m_asymmetry = 0.0f;
    float m_antialiasing = 1.0f;

    void set_drive_db(float drive_db) TANH_NONBLOCKING_FUNCTION { m_drive_db = drive_db; }
    void set_asymmetry(float asymmetry) TANH_NONBLOCKING_FUNCTION { m_asymmetry = asymmetry; }
    void set_antialiasing(bool on) TANH_NONBLOCKING_FUNCTION { m_antialiasing = on ? 1.0f : 0.0f; }

protected:
    float get_parameter_float(Parameter parameter, uint32_t /*modulation_offset*/) override {
        switch (parameter) {
            case Drive: return m_drive_db;
            case Asymmetry: return m_asymmetry;
            case Antialiasing: return m_antialiasing;
            default: return 0.0f;
        }
    }
};

namespace {

constexpr double k_rate = 48000.0;
constexpr double k_minus_12_dbfs = 0.25;

std::vector<float> sine(size_t frames, double frequency, double amplitude) {
    std::vector<float> signal(frames);
    for (size_t n = 0; n < frames; ++n) {
        signal[n] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                            static_cast<double>(n) / k_rate));
    }
    return signal;
}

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

/// The amplitude of @p signal at @p frequency over its last second (a whole number of periods
/// for a whole number of Hz, so no window is needed).
double amplitude_at(std::span<const float> signal, double frequency) {
    const auto frames = static_cast<size_t>(k_rate);
    const std::span<const float> second = signal.last(frames);
    const double w = 2.0 * std::numbers::pi * frequency / k_rate;
    std::complex<double> sum = 0.0;
    for (size_t n = 0; n < frames; ++n) {
        sum += static_cast<double>(second[n]) * std::polar(1.0, -w * static_cast<double>(n));
    }
    return 2.0 * std::abs(sum) / static_cast<double>(frames);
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

double db(double ratio) {
    return 20.0 * std::log10(ratio);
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

TEST(Saturator, OutputLagsTheInputByTheLatency) {
    // Quiet and band-limited, so the curve is all but linear: the output is the input delayed.
    std::vector<float> input = sine(9600, 300.0, 0.004);
    const std::vector<float> mid = sine(9600, 2100.0, 0.003);
    const std::vector<float> top = sine(9600, 7300.0, 0.003);
    for (size_t n = 0; n < input.size(); ++n) { input[n] += mid[n] + top[n]; }

    for (const Factor factor : {Factor::Two, Factor::Four}) {
        TestSaturator saturator = settled(1.0f, 0.0f, factor, false);
        const std::vector<float> output = render(saturator, input);
        size_t best_lag = 0;
        double best = -1.0;
        for (size_t lag = 0; lag < 100; ++lag) {
            double ab = 0.0;
            double aa = 0.0;
            double bb = 0.0;
            for (size_t n = 2000; n < input.size(); ++n) {
                ab += static_cast<double>(output[n]) * input[n - lag];
                aa += static_cast<double>(output[n]) * output[n];
                bb += static_cast<double>(input[n - lag]) * input[n - lag];
            }
            const double correlation = ab / std::sqrt(aa * bb);
            if (correlation > best) {
                best = correlation;
                best_lag = lag;
            }
        }
        EXPECT_EQ(best_lag, saturator.latency());
        EXPECT_GT(best, 0.9999);
    }
    // ADAA lags half an oversampled sample more, which the whole frames leave out.
    TestSaturator antialiased = settled(1.0f, 0.0f, Factor::Four, true);
    const std::vector<float> output = render(antialiased, input);
    double best = -1.0;
    size_t best_lag = 0;
    for (size_t lag = 0; lag < 100; ++lag) {
        double ab = 0.0;
        for (size_t n = 2000; n < input.size(); ++n) {
            ab += static_cast<double>(output[n]) * input[n - lag];
        }
        if (ab > best) {
            best = ab;
            best_lag = lag;
        }
    }
    EXPECT_EQ(best_lag, antialiased.latency());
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
    // compensation() is 1 over the slope at rest: the curve's slope at 0 is 1.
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
}

TEST(Saturator, LatencyIsReportedWhileTheCurveRuns) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        for (const Factor factor : {Factor::Two, Factor::Four}) {
            TestSaturator saturator(factor, filter);
            EXPECT_EQ(saturator.filter(), filter);
            saturator.prepare(k_rate, 256, 1);
            const auto latency = static_cast<uint32_t>(saturator.latency());
            if (filter == Filter::LinearPhase) {
                EXPECT_EQ(latency, factor == Factor::Two ? 39u : 48u);
            } else {
                EXPECT_EQ(latency, factor == Factor::Two ? 4u : 5u);
            }
            EXPECT_EQ(saturator.max_latency_samples(), latency);
            EXPECT_EQ(saturator.latency_samples(), 0u);  // drive 0: the bypass
            saturator.set_drive_db(6.0f);
            (void)render(saturator, noise(256, 0.5f));
            EXPECT_EQ(saturator.latency_samples(), latency);
            saturator.set_drive_db(0.0f);
            (void)render(saturator, noise(1024, 0.5f));  // past the crossfade
            EXPECT_EQ(saturator.latency_samples(), 0u);
        }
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
               size_t frames,
               float drive_db,
               float asymmetry,
               bool antialiasing) TANH_NONBLOCKING_FUNCTION {
    saturator.set_drive_db(drive_db);
    saturator.set_asymmetry(asymmetry);
    saturator.set_antialiasing(antialiasing);
    saturator.process(BufferView(channels, 2, frames));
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
        float acc = 0.0f;
        for (size_t block = 0; block < 200; ++block) {
            const float drive_db = (block / 50) % 2 == 1 ? 18.0f : 0.0f;
            const float asymmetry = block > 100 ? 1.0f : 0.0f;
            const bool antialiasing = (block / 25) % 2 == 0;
            acc += std::abs(
                rt_block(saturator, channels.data(), 256, drive_db, asymmetry, antialiasing));
        }
        EXPECT_GT(acc, 0.0f);
    }
}
