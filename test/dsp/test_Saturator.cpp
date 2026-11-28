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

/// A saturator with plain settable parameters.
class TestSaturator : public SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;

    float m_drive_db = 0.0f;
    float m_asymmetry = 0.0f;

    void set_drive_db(float drive_db) TANH_NONBLOCKING_FUNCTION { m_drive_db = drive_db; }
    void set_asymmetry(float asymmetry) TANH_NONBLOCKING_FUNCTION { m_asymmetry = asymmetry; }

protected:
    float get_parameter_float(Parameter parameter, uint32_t /*modulation_offset*/) override {
        switch (parameter) {
            case Drive: return m_drive_db;
            case Asymmetry: return m_asymmetry;
            default: return 0.0f;
        }
    }
};

namespace {

constexpr double k_rate = 48000.0;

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
TestSaturator settled(float drive_db, float asymmetry, Factor factor = Factor::Four) {
    TestSaturator saturator(factor);
    saturator.set_drive_db(drive_db);
    saturator.set_asymmetry(asymmetry);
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

/// The loudest component below 20 kHz of a 9 kHz sine of @p amplitude at full drive that is
/// neither the sine, its second harmonic nor DC, against the sine, in dB. 2^14 frames at 48 kHz
/// put 9 kHz on bin 3072 and every alias (a multiple of 3 kHz at 2x and 4x) on a whole bin.
double worst_alias_db(float asymmetry, double amplitude, Factor factor) {
    TestSaturator saturator = settled(SaturatorImpl::k_max_drive_db, asymmetry, factor);
    constexpr size_t k_size = 16384;
    const std::vector<float> output = render(saturator, sine(k_size + 4096, 9000.0, amplitude));
    RealFft fft;
    EXPECT_TRUE(fft.prepare(k_size));
    std::vector<std::complex<float>> bins(fft.num_bins());
    fft.forward(std::span<const float>(output).last(k_size), bins);
    constexpr size_t k_signal = 3072;
    constexpr size_t k_second = 6144;
    const auto last = static_cast<size_t>(20000.0 * k_size / k_rate);
    double worst = 0.0;
    for (size_t k = 1; k <= last; ++k) {
        if (k != k_signal && k != k_second) {
            worst = std::max(worst, static_cast<double>(std::abs(bins[k])));
        }
    }
    return db(worst / std::abs(bins[k_signal]));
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
        TestSaturator saturator = settled(1.0f, 0.0f, factor);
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
}

TEST(Saturator, SymmetricCurveMakesOnlyOddHarmonics) {
    const std::vector<double> levels = harmonics(12.0f, 0.0f, SaturatorImpl::k_reference_level, 5);
    const double h1 = levels[0];
    EXPECT_LT(db(levels[1] / h1), -100.0);  // H2
    EXPECT_LT(db(levels[3] / h1), -100.0);  // H4
    EXPECT_GT(db(levels[2] / h1), -30.0);   // H3
    RecordProperty("H3_dB", std::to_string(db(levels[2] / h1)));
}

TEST(Saturator, AsymmetryAddsEvenHarmonics) {
    double previous_h2 = -1000.0;
    for (const float asymmetry : {0.25f, 0.5f, 1.0f}) {
        const std::vector<double> levels =
            harmonics(12.0f, asymmetry, SaturatorImpl::k_reference_level, 4);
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
        const double distortion =
            thd(harmonics(drive_db, 0.0f, SaturatorImpl::k_reference_level, 19));
        EXPECT_GT(distortion, previous) << drive_db << " dB";
        previous = distortion;
        RecordProperty("THD_percent_at_" + std::to_string(drive_db) + "dB",
                       std::to_string(100.0 * distortion));
    }
    EXPECT_LT(thd(harmonics(3.0f, 0.0f, SaturatorImpl::k_reference_level, 19)), 0.02);
}

TEST(Saturator, LevelStaysWithDriveAtTheReferenceLevel) {
    const std::vector<float> input = sine(72000, 1000.0, SaturatorImpl::k_reference_level);
    const double rms_in = ac_rms(input);
    for (const float drive_db : {1.0f, 6.0f, 12.0f, 18.0f, 24.0f}) {
        for (const float asymmetry : {0.0f, 0.5f, 1.0f}) {
            TestSaturator saturator = settled(drive_db, asymmetry);
            const double change = db(ac_rms(render(saturator, input)) / rms_in);
            EXPECT_NEAR(change, 0.0, 0.2) << drive_db << " dB, asymmetry " << asymmetry;
        }
    }
}

// Away from the reference level the curve compresses: quieter sines come out louder, louder
// ones quieter, the more so the higher the drive. Bounded here at 12 dB of drive.
TEST(Saturator, LevelAwayFromTheReferenceFollowsTheCompression) {
    for (const double amplitude : {0.0625, 0.5}) {  // -24 and -6 dBFS
        const std::vector<float> input = sine(72000, 1000.0, amplitude);
        const double rms_in = ac_rms(input);
        double previous = 0.0;
        for (const float drive_db : {6.0f, 12.0f, 24.0f}) {
            TestSaturator saturator = settled(drive_db, 0.0f);
            const double change = db(ac_rms(render(saturator, input)) / rms_in);
            RecordProperty("change_dB_at_" + std::to_string(db(amplitude)) + "dBFS_drive_" +
                               std::to_string(drive_db),
                           std::to_string(change));
            if (amplitude < SaturatorImpl::k_reference_level) {
                EXPECT_GT(change, previous);
            } else {
                EXPECT_LT(change, previous);
            }
            if (drive_db == 12.0f) { EXPECT_LT(std::abs(change), 6.0); }
            previous = change;
        }
    }
}

TEST(Saturator, AliasesOfA9kHzSineAtFullDrive) {
    const double reference = worst_alias_db(0.0f, SaturatorImpl::k_reference_level, Factor::Four);
    const double reference_asymmetric =
        worst_alias_db(1.0f, SaturatorImpl::k_reference_level, Factor::Four);
    const double full_scale = worst_alias_db(0.0f, 1.0, Factor::Four);
    const double full_scale_asymmetric = worst_alias_db(1.0f, 1.0, Factor::Four);
    const double reference_2x = worst_alias_db(0.0f, SaturatorImpl::k_reference_level, Factor::Two);
    RecordProperty("worst_alias_dB_4x_minus12dBFS", std::to_string(reference));
    RecordProperty("worst_alias_dB_4x_minus12dBFS_asymmetric",
                   std::to_string(reference_asymmetric));
    RecordProperty("worst_alias_dB_4x_0dBFS", std::to_string(full_scale));
    RecordProperty("worst_alias_dB_4x_0dBFS_asymmetric", std::to_string(full_scale_asymmetric));
    RecordProperty("worst_alias_dB_2x_minus12dBFS", std::to_string(reference_2x));
    EXPECT_LT(reference, -65.0);
    EXPECT_LT(reference_asymmetric, -65.0);
    EXPECT_LT(full_scale, -28.0);
    EXPECT_LT(full_scale_asymmetric, -28.0);
    EXPECT_LT(reference, reference_2x - 20.0);
}

TEST(Saturator, ParameterStepsDoNotClick) {
    const std::vector<float> input = sine(48000 * 3 / 2, 200.0, SaturatorImpl::k_reference_level);

    // The largest sample-to-sample step of the output, settled, at each setting the run passes.
    float steady = 0.0f;
    for (const auto [drive_db, asymmetry] : {std::pair{0.0f, 0.0f},
                                             std::pair{24.0f, 0.0f},
                                             std::pair{24.0f, 1.0f},
                                             std::pair{6.0f, 1.0f}}) {
        TestSaturator saturator = settled(drive_db, asymmetry);
        steady = std::max(steady, largest_step(render(saturator, input), 4800));
    }

    // Each step lands mid-period, at the steepest part of the sine.
    TestSaturator saturator = settled(0.0f, 0.0f);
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
    EXPECT_LE(largest_step(output), 1.1f * steady);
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
    // compensation() keeps the reference sine's AC RMS, measured here on 4096 points.
    for (const float drive_db : {0.5f, 12.0f, 24.0f}) {
        for (const float asymmetry : {0.0f, 1.0f}) {
            double sum = 0.0;
            double squares = 0.0;
            constexpr int k_points = 4096;
            for (int i = 0; i < k_points; ++i) {
                const double phase = 2.0 * std::numbers::pi * (i + 0.5) / k_points;
                const double y = SaturatorImpl::shape(
                    static_cast<float>(SaturatorImpl::k_reference_level * std::sin(phase)),
                    drive_db,
                    asymmetry);
                sum += y;
                squares += y * y;
            }
            const double mean = sum / k_points;
            const double rms = std::sqrt((squares / k_points) - (mean * mean));
            EXPECT_NEAR(db(rms / (SaturatorImpl::k_reference_level / std::numbers::sqrt2)),
                        0.0,
                        0.01)
                << drive_db << " dB, asymmetry " << asymmetry;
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
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        TestSaturator saturator(factor);
        saturator.prepare(k_rate, 256, 1);
        const auto latency = static_cast<uint32_t>(saturator.latency());
        EXPECT_EQ(latency, factor == Factor::Two ? 39u : 48u);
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
               float asymmetry) TANH_NONBLOCKING_FUNCTION {
    saturator.set_drive_db(drive_db);
    saturator.set_asymmetry(asymmetry);
    saturator.process(BufferView(channels, 2, frames));
    return channels[0][frames - 1] + channels[1][frames - 1];
}

}  // namespace

// Under -DTANH_WITH_RTSAN=ON this aborts on any allocation or lock in the audio path, through
// the bypass, both crossfades and the ramps.
TEST(Saturator, AudioPathIsRealtimeSafe) {
    TestSaturator saturator;
    saturator.prepare(k_rate, 256, 2);
    std::vector<float> left = noise(256, 0.5f, 1);
    std::vector<float> right = noise(256, 0.5f, 2);
    std::array<float*, 2> channels{left.data(), right.data()};
    float acc = 0.0f;
    for (size_t block = 0; block < 200; ++block) {
        const float drive_db = (block / 50) % 2 == 1 ? 18.0f : 0.0f;
        const float asymmetry = block > 100 ? 1.0f : 0.0f;
        acc += std::abs(rt_block(saturator, channels.data(), 256, drive_db, asymmetry));
    }
    EXPECT_GT(acc, 0.0f);
}
