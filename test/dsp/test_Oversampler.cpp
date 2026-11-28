#include <gtest/gtest.h>
#include <tanh/dsp/fft/RealFft.h>
#include <tanh/dsp/utils/Oversampler.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

using thl::dsp::fft::RealFft;
using thl::dsp::utils::Oversampler;
using Factor = thl::dsp::utils::Oversampler::Factor;
using Filter = thl::dsp::utils::Oversampler::Filter;

namespace {

constexpr double k_rate = 48000.0;

/// @p amplitude sin(2 pi @p frequency n / @p rate) for n in [0, @p frames).
std::vector<float> sine(size_t frames, double frequency, double amplitude, double rate = k_rate) {
    std::vector<float> signal(frames);
    for (size_t n = 0; n < frames; ++n) {
        signal[n] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                            static_cast<double>(n) / rate));
    }
    return signal;
}

/// up() then down() over @p input in blocks of @p block frames, channel 0.
std::vector<float> round_trip(Oversampler& oversampler,
                              const std::vector<float>& input,
                              size_t block) {
    std::vector<float> output(input.size());
    std::vector<float> high(block * oversampler.factor());
    for (size_t start = 0; start < input.size(); start += block) {
        const size_t length = std::min(block, input.size() - start);
        const std::span<float> block_high(high.data(), length * oversampler.factor());
        oversampler.up(0, std::span(input).subspan(start, length), block_high);
        oversampler.down(0, block_high, std::span(output).subspan(start, length));
    }
    return output;
}

/// The amplitude of @p signal at @p frequency over @p signal's last @p rate samples (one second,
/// so a whole number of periods for a whole number of Hz).
double amplitude_at(std::span<const float> signal, double frequency, double rate = k_rate) {
    const auto frames = static_cast<size_t>(rate);
    const std::span<const float> second = signal.last(frames);
    const double w = 2.0 * std::numbers::pi * frequency / rate;
    std::complex<double> sum = 0.0;
    for (size_t n = 0; n < frames; ++n) {
        sum += static_cast<double>(second[n]) * std::polar(1.0, -w * static_cast<double>(n));
    }
    return 2.0 * std::abs(sum) / static_cast<double>(frames);
}

/// The amplitude in every bin of the FFT of @p signal (a power-of-two size).
std::vector<double> spectrum(std::span<const float> signal) {
    RealFft fft;
    EXPECT_TRUE(fft.prepare(signal.size()));
    std::vector<std::complex<float>> bins(fft.num_bins());
    fft.forward(signal, bins);
    std::vector<double> amplitudes(bins.size());
    for (size_t k = 0; k < bins.size(); ++k) {
        amplitudes[k] = 2.0 * std::abs(bins[k]) / static_cast<double>(signal.size());
    }
    return amplitudes;
}

double db(double ratio) {
    return 20.0 * std::log10(ratio);
}

}  // namespace

TEST(Oversampler, LatencyIsAWholeNumberOfFrames) {
    Oversampler oversampler;
    oversampler.prepare(Factor::Two, 1, 64);
    EXPECT_EQ(oversampler.factor(), 2u);
    EXPECT_EQ(oversampler.latency(), 39u);
    oversampler.prepare(Factor::Four, 1, 64);
    EXPECT_EQ(oversampler.factor(), 4u);
    EXPECT_EQ(oversampler.latency(), 48u);
}

// LowLatency is not linear-phase: latency() is the round trip's group delay at 1 kHz (of a
// 48 kHz base), rounded. A 1 kHz sine's phase delay there is the group delay to well within a
// frame, and it rises towards 20 kHz.
TEST(Oversampler, LowLatencyLatencyIsTheGroupDelayAt1kHz) {
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        Oversampler oversampler;
        oversampler.prepare(factor, 1, 256, Filter::LowLatency);
        EXPECT_EQ(oversampler.filter(), Filter::LowLatency);
        const double at_1k = oversampler.group_delay(1000.0 / k_rate);
        EXPECT_EQ(oversampler.latency(), factor == Factor::Two ? 4u : 5u);
        EXPECT_LE(std::abs(at_1k - static_cast<double>(oversampler.latency())), 0.5);
        EXPECT_GT(oversampler.group_delay(19000.0 / k_rate), at_1k);
        RecordProperty(
            std::string("group_delay_frames_1kHz_") + (factor == Factor::Two ? "2x" : "4x"),
            std::to_string(at_1k));
        RecordProperty(
            std::string("group_delay_frames_19kHz_") + (factor == Factor::Two ? "2x" : "4x"),
            std::to_string(oversampler.group_delay(19000.0 / k_rate)));

        // The measured phase delay of a 1 kHz sine through the round trip.
        const std::vector<float> input = sine(60000, 1000.0, 0.5);
        const std::vector<float> output = round_trip(oversampler, input, 256);
        const auto second = std::span<const float>(output).last(48000);
        std::complex<double> sum = 0.0;
        for (size_t n = 0; n < second.size(); ++n) {
            const double w = 2.0 * std::numbers::pi * 1000.0 / k_rate;
            sum += static_cast<double>(second[n]) *
                   std::polar(1.0, -w * static_cast<double>(n + (output.size() - 48000)));
        }
        // sin's phase is -pi/2 at the origin: what the output adds is the delay.
        const double phase = std::arg(sum) + (std::numbers::pi / 2.0);
        double delay = -phase / (2.0 * std::numbers::pi * 1000.0 / k_rate);
        while (delay < 0.0) { delay += k_rate / 1000.0; }
        EXPECT_NEAR(delay, at_1k, 0.05) << "factor " << oversampler.factor();
    }
}

TEST(Oversampler, RoundTripIsTheInputDelayedByTheLatency) {
    std::vector<float> input = sine(8192, 1000.0, 0.3);
    const std::vector<float> high = sine(8192, 7000.0, 0.3);
    const std::vector<float> top = sine(8192, 15000.0, 0.2);
    for (size_t n = 0; n < input.size(); ++n) { input[n] += high[n] + top[n]; }

    for (const Factor factor : {Factor::Two, Factor::Four}) {
        Oversampler oversampler;
        oversampler.prepare(factor, 1, 100);
        // Blocks of an odd length, so the filters' history crosses every kind of boundary.
        const std::vector<float> output = round_trip(oversampler, input, 97);
        const size_t latency = oversampler.latency();
        float worst = 0.0f;
        for (size_t n = 400; n < input.size(); ++n) {
            worst = std::max(worst, std::abs(output[n] - input[n - latency]));
        }
        EXPECT_LT(worst, 1e-4f) << "factor " << oversampler.factor();
    }
}

// The spec's passband: within 0.01 dB up to 20.0 kHz, both filters.
TEST(Oversampler, PassbandIsFlatTo20kHz) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        for (const Factor factor : {Factor::Two, Factor::Four}) {
            for (const double frequency :
                 {100.0, 1000.0, 5000.0, 10000.0, 15000.0, 19500.0, 20000.0}) {
                Oversampler oversampler;
                oversampler.prepare(factor, 1, 256, filter);
                const std::vector<float> input = sine(60000, frequency, 0.5);
                const std::vector<float> output = round_trip(oversampler, input, 256);
                const double gain = amplitude_at(output, frequency) / 0.5;
                EXPECT_NEAR(db(gain), 0.0, 0.01)
                    << "factor " << oversampler.factor() << ", " << frequency << " Hz, filter "
                    << static_cast<int>(filter);
            }
        }
    }
}

// A 9 kHz sine and its images (48 kHz - 9 kHz, ...) all sit on whole bins of a 2^n FFT at the
// oversampled rate, so the spectrum shows them without leakage.
// The spec's stopband: images at least 96 dB down, both filters.
TEST(Oversampler, UpsamplingLeavesNoImages) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        for (const Factor factor : {Factor::Two, Factor::Four}) {
            Oversampler oversampler;
            oversampler.prepare(factor, 1, 512, filter);
            const size_t f = oversampler.factor();
            const std::vector<float> input = sine(16384, 9000.0, 0.5);
            std::vector<float> high(input.size() * f);
            for (size_t start = 0; start < input.size(); start += 512) {
                oversampler.up(0,
                               std::span(input).subspan(start, 512),
                               std::span(high).subspan(start * f, 512 * f));
            }
            const size_t size = 16384;
            const std::vector<double> amplitudes =
                spectrum(std::span<const float>(high).last(size));
            const double rate = k_rate * static_cast<double>(f);
            const auto signal_bin = static_cast<size_t>(9000.0 * static_cast<double>(size) / rate);
            double worst = 0.0;
            for (size_t k = 0; k < amplitudes.size(); ++k) {
                if (k != signal_bin) { worst = std::max(worst, amplitudes[k]); }
            }
            EXPECT_NEAR(amplitudes[signal_bin], 0.5, 1e-3);
            EXPECT_LT(db(worst / amplitudes[signal_bin]), -96.0)
                << "factor " << f << ", filter " << static_cast<int>(filter);
        }
    }
}

// Whatever lies above 28 kHz at the oversampled rate would fold into the band; down() removes
// it, so the output of such a sine is (nearly) silence.
TEST(Oversampler, DownsamplingRemovesWhatWouldFold) {
    struct Case {
        Factor m_factor;
        double m_frequency;
    };
    for (const Case c : {Case{Factor::Two, 29000.0},
                         Case{Factor::Two, 38000.0},
                         Case{Factor::Two, 47000.0},
                         Case{Factor::Four, 29000.0},
                         Case{Factor::Four, 45000.0},
                         Case{Factor::Four, 60000.0},
                         Case{Factor::Four, 75000.0},
                         Case{Factor::Four, 95000.0}}) {
        for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
            Oversampler oversampler;
            oversampler.prepare(c.m_factor, 1, 512, filter);
            const size_t f = oversampler.factor();
            const std::vector<float> high =
                sine(16384 * f, c.m_frequency, 0.5, k_rate * static_cast<double>(f));
            std::vector<float> output(16384);
            for (size_t start = 0; start < output.size(); start += 512) {
                oversampler.down(0,
                                 std::span(high).subspan(start * f, 512 * f),
                                 std::span(output).subspan(start, 512));
            }
            float peak = 0.0f;
            for (size_t n = 1024; n < output.size(); ++n) {
                peak = std::max(peak, std::abs(output[n]));
            }
            EXPECT_LT(db(peak / 0.5), -96.0) << "factor " << f << ", " << c.m_frequency
                                             << " Hz, filter " << static_cast<int>(filter);
        }
    }
}

TEST(Oversampler, ChannelsKeepTheirOwnState) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        const std::vector<float> a = sine(4096, 440.0, 0.5);
        const std::vector<float> b = sine(4096, 3000.0, 0.3);
        Oversampler alone;
        alone.prepare(Factor::Four, 1, 128, filter);
        const std::vector<float> a_alone = round_trip(alone, a, 128);

        Oversampler both;
        both.prepare(Factor::Four, 2, 128, filter);
        std::vector<float> a_out(a.size());
        std::vector<float> b_out(b.size());
        std::vector<float> high(128 * 4);
        for (size_t start = 0; start < a.size(); start += 128) {
            // Channel 1 first and interleaved, so shared state would show.
            both.up(1, std::span(b).subspan(start, 128), high);
            both.down(1, high, std::span(b_out).subspan(start, 128));
            both.up(0, std::span(a).subspan(start, 128), high);
            both.down(0, high, std::span(a_out).subspan(start, 128));
        }
        EXPECT_EQ(a_out, a_alone);
    }
}

TEST(Oversampler, ResetStartsFromSilence) {
    for (const Filter filter : {Filter::LinearPhase, Filter::LowLatency}) {
        Oversampler oversampler;
        oversampler.prepare(Factor::Four, 1, 256, filter);
        const std::vector<float> loud = sine(1024, 5000.0, 0.9);
        (void)round_trip(oversampler, loud, 256);
        oversampler.reset();
        const std::vector<float> silence(1024, 0.0f);
        const std::vector<float> output = round_trip(oversampler, silence, 256);
        EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](float s) { return s == 0.0f; }));
    }
}

// LowLatency's allpass states decay after a signal; the oversampler sets them to 0 before they
// turn subnormal, so neither direction ever puts out a subnormal sample and silence becomes
// exact zeros.
TEST(Oversampler, LowLatencyStatesNeverTurnSubnormal) {
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        Oversampler oversampler;
        oversampler.prepare(factor, 1, 256, Filter::LowLatency);
        std::vector<float> input = sine(48128, 3000.0, 0.9);  // 188 blocks of 256
        std::fill(input.begin() + 2048, input.end(), 0.0f);
        std::vector<float> high(256 * oversampler.factor());
        std::vector<float> output(input.size());
        size_t subnormal = 0;
        for (size_t start = 0; start < input.size(); start += 256) {
            const std::span<float> block_high(high);
            oversampler.up(0, std::span(input).subspan(start, 256), block_high);
            for (const float s : block_high) {
                if (std::fpclassify(s) == FP_SUBNORMAL) { ++subnormal; }
            }
            oversampler.down(0, block_high, std::span(output).subspan(start, 256));
        }
        for (const float s : output) {
            if (std::fpclassify(s) == FP_SUBNORMAL) { ++subnormal; }
        }
        EXPECT_EQ(subnormal, 0u) << "factor " << oversampler.factor();
        const auto tail = std::span<const float>(output).last(24000);
        EXPECT_TRUE(std::all_of(tail.begin(), tail.end(), [](float s) { return s == 0.0f; }));
    }
}

TEST(Oversampler, GroupDelayIsTheLatencyForLinearPhaseAndZeroBeforePrepare) {
    Oversampler unprepared;
    EXPECT_EQ(unprepared.latency(), 0u);
    EXPECT_EQ(unprepared.group_delay(1000.0 / k_rate), 0.0);
    for (const Factor factor : {Factor::Two, Factor::Four}) {
        Oversampler oversampler;
        oversampler.prepare(factor, 1, 64);
        for (const double frequency : {100.0, 1000.0, 19000.0}) {
            EXPECT_EQ(oversampler.group_delay(frequency / k_rate),
                      static_cast<double>(oversampler.latency()));
        }
    }
}

// Not tested: the release-only fallback of up() and down() for spans of the wrong size (they
// process only what fits); a debug build, which runs these tests, asserts the sizes instead.

TEST(Oversampler, PrepareRejectsAnEmptyBlock) {
    Oversampler oversampler;
    EXPECT_THROW(oversampler.prepare(Factor::Two, 1, 0), std::invalid_argument);
}
