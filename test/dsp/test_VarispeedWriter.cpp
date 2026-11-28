// sampler::VarispeedWriter: recording onto a tape at a moving position, read
// back through sampler::VarispeedHead.

#include <gtest/gtest.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/VarispeedFollower.h>
#include <tanh/dsp/sampler/VarispeedHead.h>
#include <tanh/dsp/sampler/VarispeedSettings.h>
#include <tanh/dsp/sampler/VarispeedWriter.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

using thl::dsp::sampler::k_varispeed_max_speed;
using thl::dsp::sampler::k_varispeed_max_zero_crossings;
using thl::dsp::sampler::k_varispeed_min_sample_rate;
using thl::dsp::sampler::SampleView;
using thl::dsp::sampler::VarispeedFollower;
using thl::dsp::sampler::VarispeedHead;
using thl::dsp::sampler::VarispeedMode;
using thl::dsp::sampler::VarispeedWriter;

constexpr double k_sample_rate = 48000.0;
constexpr size_t k_block_size = 192;  // 4 ms, the phonograph's control period

std::vector<float> sine(double frequency, size_t count, float amplitude = 0.5f) {
    std::vector<float> out(count);
    for (size_t n = 0; n < count; ++n) {
        out[n] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * frequency *
                                                         static_cast<double>(n) / k_sample_rate));
    }
    return out;
}

std::vector<float> noise(size_t count, unsigned seed = 1) {
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> distribution(-1.0f, 1.0f);
    std::vector<float> out(count);
    for (float& sample : out) { sample = distribution(generator); }
    return out;
}

double rms(std::span<const float> x) {
    double sum = 0.0;
    for (const float v : x) { sum += static_cast<double>(v) * v; }
    return x.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(x.size()));
}

// Amplitude of the `frequency` component of `x` (one DFT bin; exact over whole periods).
double amplitude_at(std::span<const float> x, double frequency) {
    double const w = 2.0 * std::numbers::pi * frequency / k_sample_rate;
    std::complex<double> sum = 0.0;
    for (size_t n = 0; n < x.size(); ++n) {
        sum += static_cast<double>(x[n]) * std::polar(1.0, -w * static_cast<double>(n));
    }
    return 2.0 * std::abs(sum) / static_cast<double>(x.size());
}

// A writer at a constant speed from position 0: Speed mode without smoothing.
VarispeedWriter constant_speed_writer(double speed) {
    VarispeedWriter writer;
    writer.prepare(k_sample_rate);
    writer.set_mode(VarispeedMode::Speed);
    writer.set_speed_smoothing_ms(0.0);
    writer.set_target_speed(speed);
    return writer;
}

// Writes `input` in blocks of k_block_size; returns the end after the last block.
size_t write(VarispeedWriter& writer, std::span<const float> input, std::span<float> tape) {
    size_t end = 0;
    for (size_t start = 0; start < input.size(); start += k_block_size) {
        auto const block = input.subspan(start, std::min(k_block_size, input.size() - start));
        end = writer.process(block, tape);
    }
    return end;
}

// Reads `num_frames` of `tape` from position 0 at a constant speed.
std::vector<float> read_at_constant_speed(const std::vector<float>& tape,
                                          double speed,
                                          size_t num_frames) {
    VarispeedHead head;
    head.prepare(k_sample_rate);
    head.set_mode(VarispeedMode::Speed);
    head.set_speed_smoothing_ms(0.0);
    head.set_target_speed(speed);
    const std::array<const float*, 1> channels{tape.data()};
    const std::array sources{SampleView::of(channels.data(), 1, tape.size())};
    std::vector<float> out(num_frames);
    const std::array<float*, 1> outputs{out.data()};
    head.process(sources, outputs.data(), num_frames);
    return out;
}

TEST(VarispeedWriter, SpeedOneCopiesTheInputDelayedByTheLatency) {
    auto writer = constant_speed_writer(1.0);
    const size_t latency = writer.latency();
    EXPECT_EQ(latency, 76u);  // ceil(8 zero crossings * stretch 8 / 0.85)

    const auto input = noise(4096);
    std::vector<float> tape(8192, 0.0f);
    EXPECT_EQ(write(writer, input, tape), 4096u);
    EXPECT_DOUBLE_EQ(writer.position(), 4096.0);
    EXPECT_DOUBLE_EQ(writer.speed(), 1.0);

    for (size_t k = 0; k < latency; ++k) { ASSERT_EQ(tape[k], 0.0f) << k; }  // history cleared
    for (size_t k = latency; k < input.size(); ++k) { ASSERT_EQ(tape[k], input[k - latency]) << k; }
    for (size_t k = input.size(); k < tape.size(); ++k) { ASSERT_EQ(tape[k], 0.0f) << k; }
}

// ceil(m_zero_crossings * SincKernel::stretch_for_speed(m_max_speed)): the stretch is the max
// speed over the cutoff margin 0.85 from speed 1.25 on, ramped in from speed 1.
TEST(VarispeedWriter, LatencyIsTheKernelsWidestHalfLength) {
    VarispeedWriter writer;
    writer.prepare(k_sample_rate, {.m_max_speed = 4.0, .m_zero_crossings = 8});
    EXPECT_EQ(writer.latency(), 38u);  // ceil(37.6)
    writer.prepare(k_sample_rate, {.m_max_speed = 2.5, .m_zero_crossings = 5});
    EXPECT_EQ(writer.latency(), 15u);  // ceil(14.7)
    writer.prepare(k_sample_rate, {.m_max_speed = 1.1, .m_zero_crossings = 8});
    EXPECT_EQ(writer.latency(), 10u);  // ceil(8 * 1.1 / 0.94) = ceil(9.4)
    writer.prepare(k_sample_rate, {.m_max_speed = 1.0, .m_zero_crossings = 8});
    EXPECT_EQ(writer.latency(), 8u);  // no stretch
}

TEST(VarispeedWriter, HalfSpeedPlaysAnOctaveHigherAndTwiceAsFast) {
    auto writer = constant_speed_writer(0.5);
    const auto input = sine(1000.0, 48000);
    std::vector<float> tape(48000, 0.0f);
    const size_t end = write(writer, input, tape);
    EXPECT_EQ(end, 24000u);  // half the frames

    const auto out = read_at_constant_speed(tape, 1.0, end);
    const auto window = std::span<const float>(out).subspan(4800, 9600);  // whole periods
    EXPECT_NEAR(amplitude_at(window, 2000.0), 0.5, 1e-3);                 // an octave higher
    EXPECT_LT(amplitude_at(window, 1000.0), 1e-4);
}

TEST(VarispeedWriter, HalfSpeedFiltersWhatWouldAlias) {
    // At speed 0.5 a sine at f lands on the tape at 2 f; above half Nyquist that folds back to
    // 48 kHz - 2 f (18 kHz -> 12 kHz at full level) unless the writer low-passes it first. The
    // cutoff sits at 0.85 of the folding frequency, so everything that would fold below
    // 0.83 of the tape's Nyquist frequency (20 kHz, from an input of 14 kHz up) is in the
    // kernel's stopband. Between 12 and 14 kHz, folding to 20 to 24 kHz, it is only partly.
    for (const double frequency : {14000.0, 15000.0, 16000.0, 18000.0, 20000.0, 22000.0}) {
        auto writer = constant_speed_writer(0.5);
        const auto input = sine(frequency, 48000);
        std::vector<float> tape(24000, 0.0f);
        const size_t end = write(writer, input, tape);

        const auto out = read_at_constant_speed(tape, 1.0, end);
        const auto window = std::span<const float>(out).subspan(4800, 9600);
        const double level = 20.0 * std::log10(rms(window) / rms(input));
        EXPECT_LT(level, -80.0) << frequency << " Hz";
    }
}

TEST(VarispeedWriter, DoubleSpeedPlaysAnOctaveLowerAndHalfAsFast) {
    auto writer = constant_speed_writer(2.0);
    const auto input = sine(2000.0, 24000);
    std::vector<float> tape(48000, 0.0f);
    const size_t end = write(writer, input, tape);
    EXPECT_EQ(end, 48000u);  // twice the frames

    const auto out = read_at_constant_speed(tape, 1.0, end);
    const auto window = std::span<const float>(out).subspan(4800, 9600);
    EXPECT_NEAR(amplitude_at(window, 1000.0), 0.5, 1e-3);  // an octave lower
    EXPECT_LT(amplitude_at(window, 2000.0), 1e-4);
}

// The crank: still, up to 1.5 over 1 s, held for 1 s, down to still over 1 s, still.
constexpr double k_curve_still_s = 0.1;
constexpr double k_curve_ramp_s = 1.0;
constexpr double k_curve_hold_s = 1.0;
constexpr double k_curve_top = 1.5;
constexpr size_t k_curve_frames = 158400;  // 3.3 s

double curve_speed(double seconds) {
    double const t = seconds - k_curve_still_s;
    if (t <= 0.0) { return 0.0; }
    if (t < k_curve_ramp_s) { return k_curve_top * t / k_curve_ramp_s; }
    if (t < k_curve_ramp_s + k_curve_hold_s) { return k_curve_top; }
    double const down = t - k_curve_ramp_s - k_curve_hold_s;
    return std::max(0.0, k_curve_top * (1.0 - down / k_curve_ramp_s));
}

// Steers a writer, a head or a follower for the block from `start`: the crank's position at
// the block's end (Position mode) or its speed at the block's start (Speed mode).
template <typename Device>
void steer(Device& device, VarispeedMode mode, size_t start, std::span<const double> positions) {
    if (mode == VarispeedMode::Position) {
        device.set_target_position(positions[std::min(start + k_block_size, k_curve_frames)]);
    } else {
        device.set_target_speed(curve_speed(static_cast<double>(start) / k_sample_rate));
    }
}

// Writes a band-limited signal with the crank curve, reads it back through VarispeedHead with
// the same curve and returns the SNR of the output against the delayed input wherever
// |speed| >= 0.3 (away from the stops), in dB.
double round_trip_snr(VarispeedMode mode) {
    std::vector<double> positions(k_curve_frames + 1);
    for (size_t n = 0; n < k_curve_frames; ++n) {
        positions[n + 1] = positions[n] + curve_speed(static_cast<double>(n) / k_sample_rate);
    }

    const auto low = sine(220.0, k_curve_frames, 0.3f);
    const auto mid = sine(1100.0, k_curve_frames, 0.2f);
    const auto high = sine(2700.0, k_curve_frames, 0.1f);
    std::vector<float> input(k_curve_frames);
    for (size_t n = 0; n < k_curve_frames; ++n) { input[n] = low[n] + mid[n] + high[n]; }

    VarispeedWriter writer;
    writer.prepare(k_sample_rate);
    writer.set_mode(mode);
    VarispeedHead head;
    head.prepare(k_sample_rate);
    head.set_mode(mode);
    VarispeedFollower follower;  // the trajectory both share, to find the stops
    follower.prepare(k_sample_rate, head.settings().m_max_speed);
    follower.set_mode(mode);

    std::vector<float> tape(static_cast<size_t>(positions.back()) + 4096, 0.0f);
    for (size_t start = 0; start < k_curve_frames; start += k_block_size) {
        size_t const count = std::min(k_block_size, k_curve_frames - start);
        steer(writer, mode, start, positions);
        writer.process(std::span<const float>(input).subspan(start, count), tape);
    }

    const std::array<const float*, 1> channels{tape.data()};
    const std::array sources{SampleView::of(channels.data(), 1, tape.size())};
    std::vector<float> out(k_curve_frames);
    std::vector<double> speeds(k_curve_frames);
    for (size_t start = 0; start < k_curve_frames; start += k_block_size) {
        size_t const count = std::min(k_block_size, k_curve_frames - start);
        steer(head, mode, start, positions);
        const std::array<float*, 1> outputs{out.data() + start};
        head.process(sources, outputs.data(), count);

        steer(follower, mode, start, positions);
        for (size_t n = start; n < start + count; ++n) {
            follower.step();
            speeds[n] = follower.speed();  // the step the head made from frame n
        }
    }
    EXPECT_DOUBLE_EQ(head.position(), follower.position());

    size_t const latency = writer.latency();
    double signal = 0.0;
    double error = 0.0;
    size_t compared = 0;
    for (size_t n = latency; n < k_curve_frames; ++n) {
        if (std::abs(speeds[n]) < 0.3) { continue; }
        double const reference = input[n - latency];
        double const difference = static_cast<double>(out[n]) - reference;
        signal += reference * reference;
        error += difference * difference;
        ++compared;
    }
    EXPECT_GT(compared, static_cast<size_t>(2.0 * k_sample_rate));  // most of the curve
    return 10.0 * std::log10(signal / error);
}

TEST(VarispeedWriter, SpeedCurveRoundTripsThroughVarispeedHeadInPositionMode) {
    EXPECT_GT(round_trip_snr(VarispeedMode::Position), 50.0);
}

TEST(VarispeedWriter, SpeedCurveRoundTripsThroughVarispeedHeadInSpeedMode) {
    EXPECT_GT(round_trip_snr(VarispeedMode::Speed), 50.0);
}

TEST(VarispeedWriter, StillWritesNothing) {
    const auto input = noise(4096);

    // Position mode right after reset(): the target is where the writer stands.
    VarispeedWriter writer;
    writer.prepare(k_sample_rate);
    std::vector<float> tape(4096, 7.0f);
    EXPECT_EQ(write(writer, input, tape), 0u);
    EXPECT_TRUE(std::ranges::all_of(tape, [](float x) { return x == 7.0f; }));
    EXPECT_DOUBLE_EQ(writer.position(), 0.0);

    // Stopped after moving: what was written stays, nothing more is.
    auto moving = constant_speed_writer(1.0);
    EXPECT_EQ(write(moving, std::span(input).first(1000), tape), 1000u);
    const auto written = tape;
    moving.set_target_speed(0.0);
    EXPECT_EQ(write(moving, input, tape), 1000u);
    EXPECT_EQ(tape, written);
    EXPECT_DOUBLE_EQ(moving.position(), 1000.0);
}

TEST(VarispeedWriter, ComesToRestExactlyInPositionMode) {
    // The crank stops half a frame past frame 1000: the follower lands on the target with speed
    // exactly 0, and from then on the writer writes nothing at all (no creeping crossings).
    VarispeedWriter writer;
    writer.prepare(k_sample_rate);
    writer.set_target_position(1000.5);
    const auto input = noise(48000);
    std::vector<float> tape(4096, 7.0f);
    EXPECT_EQ(write(writer, input, tape), 1001u);
    EXPECT_EQ(writer.speed(), 0.0);
    EXPECT_EQ(writer.position(), 1000.5);
    EXPECT_EQ(tape[1001], 7.0f);

    const auto written = tape;
    EXPECT_EQ(write(writer, input, tape), 1001u);
    EXPECT_EQ(tape, written);
    EXPECT_EQ(writer.position(), 1000.5);
}

TEST(VarispeedWriter, HugePositionsWriteNothingAndStaySafe) {
    const auto input = noise(1000);
    std::vector<float> tape(1024, 7.0f);
    const auto untouched = tape;

    // reset() clamps to +-2^52 frames, far past any tape, forwards and backwards at full speed.
    auto writer = constant_speed_writer(1.0);
    writer.reset(1e300);
    EXPECT_EQ(writer.position(), VarispeedFollower::k_max_position);
    writer.set_target_speed(8.0);
    EXPECT_EQ(write(writer, input, tape), 0u);
    writer.reset(-1e300);
    EXPECT_EQ(writer.position(), -VarispeedFollower::k_max_position);
    writer.set_target_speed(-8.0);
    EXPECT_EQ(write(writer, input, tape), 0u);
    EXPECT_EQ(tape, untouched);

    // A non-finite reset position counts as 0 and a non-finite target is ignored, so the
    // writer carries on writing from frame 0 at speed 1.
    writer.reset(std::numeric_limits<double>::quiet_NaN());
    writer.set_target_speed(1.0);
    writer.set_target_speed(std::numeric_limits<double>::infinity());
    EXPECT_EQ(write(writer, input, tape), 1000u);
    EXPECT_EQ(writer.position(), 1000.0);
}

TEST(VarispeedWriter, BackwardsOverwritesAndTheEndStays) {
    auto writer = constant_speed_writer(1.0);
    const size_t latency = writer.latency();
    std::vector<float> tape(4096, 0.0f);
    const std::vector<float> forward(2000, 0.5f);
    EXPECT_EQ(write(writer, forward, tape), 2000u);

    // The turn on frame 2000 writes it once, so the end moves to 2001; writing backwards
    // from there never lowers it.
    writer.set_target_speed(-1.0);
    const std::vector<float> backward(1000, -0.25f);
    for (size_t start = 0; start < backward.size(); start += k_block_size) {
        auto const block =
            std::span(backward).subspan(start, std::min(k_block_size, backward.size() - start));
        EXPECT_EQ(writer.process(block, tape), 2001u);
    }
    EXPECT_DOUBLE_EQ(writer.position(), 1000.0);

    // Frame 2000 - j is cut at input frame 2000 + j with the input from `latency` frames
    // before: still the forward signal for j < latency, the backward one from there on.
    for (size_t j = 0; j < latency; ++j) { ASSERT_EQ(tape[2000 - j], 0.5f) << j; }
    for (size_t j = latency; j < 1000; ++j) { ASSERT_EQ(tape[2000 - j], -0.25f) << j; }
    // Below where the backward pass stopped, the forward take is untouched.
    for (size_t k = latency; k <= 1000; ++k) { ASSERT_EQ(tape[k], 0.5f) << k; }
}

TEST(VarispeedWriter, WritesOnlyTheFramesOnTheTape) {
    auto writer = constant_speed_writer(1.0);
    const size_t latency = writer.latency();
    writer.reset(-500.0);
    writer.set_target_speed(1.0);  // reset() stops the writer

    const auto input = noise(2000);
    std::vector<float> tape(1000, 0.0f);
    EXPECT_EQ(write(writer, input, tape), 1000u);
    EXPECT_DOUBLE_EQ(writer.position(), 1500.0);
    // Frame k is crossed at input frame k + 500.
    for (size_t k = 0; k < tape.size(); ++k) { ASSERT_EQ(tape[k], input[k + 500 - latency]) << k; }

    std::vector<float> empty;
    EXPECT_EQ(writer.process(input, empty), 1000u);
}

TEST(VarispeedWriter, ResetStartsANewTake) {
    auto writer = constant_speed_writer(1.0);
    const size_t latency = writer.latency();
    std::vector<float> tape(2048, 0.0f);
    const std::vector<float> first(1024, 0.5f);
    EXPECT_EQ(write(writer, first, tape), 1024u);

    writer.reset(0.0);
    writer.set_target_speed(1.0);
    const std::vector<float> second(512, -0.25f);
    EXPECT_EQ(write(writer, second, tape), 512u);                            // the end starts again
    for (size_t k = 0; k < latency; ++k) { ASSERT_EQ(tape[k], 0.0f) << k; }  // silence first
    for (size_t k = latency; k < 512; ++k) { ASSERT_EQ(tape[k], -0.25f) << k; }
    for (size_t k = 512; k < 1024; ++k) { ASSERT_EQ(tape[k], 0.5f) << k; }
}

TEST(VarispeedWriter, FastSpeedIsClampedToTheMaximum) {
    VarispeedWriter writer;
    writer.prepare(k_sample_rate, {.m_max_speed = 4.0});
    writer.set_mode(VarispeedMode::Speed);
    writer.set_speed_smoothing_ms(0.0);
    writer.set_target_speed(10.0);
    const auto input = sine(500.0, 4800);
    std::vector<float> tape(4 * input.size(), 0.0f);
    EXPECT_EQ(write(writer, input, tape), tape.size());
    EXPECT_DOUBLE_EQ(writer.speed(), 4.0);
}

TEST(VarispeedWriter, DoesNothingBeforePrepare) {
    VarispeedWriter writer;
    std::vector<float> tape(16, 7.0f);
    const std::vector<float> input(16, 1.0f);
    EXPECT_EQ(writer.process(input, tape), 0u);
    EXPECT_TRUE(std::ranges::all_of(tape, [](float x) { return x == 7.0f; }));
    EXPECT_DOUBLE_EQ(writer.position(), 0.0);
}

TEST(VarispeedWriter, RejectsSettingsOutsideTheLimits) {
    VarispeedWriter writer;
    double const nan = std::numeric_limits<double>::quiet_NaN();
    double const inf = std::numeric_limits<double>::infinity();
    EXPECT_THROW(writer.prepare(0.0), std::invalid_argument);
    EXPECT_THROW(writer.prepare(nan), std::invalid_argument);
    EXPECT_THROW(writer.prepare(inf), std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_varispeed_min_sample_rate - 1.0), std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_sample_rate, {.m_max_speed = 0.0}), std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_sample_rate, {.m_max_speed = nan}), std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_sample_rate, {.m_max_speed = inf}), std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_sample_rate, {.m_max_speed = k_varispeed_max_speed + 1.0}),
                 std::invalid_argument);
    EXPECT_THROW(writer.prepare(k_sample_rate, {.m_zero_crossings = 0}), std::invalid_argument);
    EXPECT_THROW(
        writer.prepare(k_sample_rate, {.m_zero_crossings = k_varispeed_max_zero_crossings + 1}),
        std::invalid_argument);
    EXPECT_NO_THROW(writer.prepare(k_sample_rate, {}));
    // The limits themselves are accepted.
    EXPECT_NO_THROW(writer.prepare(k_varispeed_min_sample_rate,
                                   {.m_max_speed = k_varispeed_max_speed,
                                    .m_zero_crossings = k_varispeed_max_zero_crossings}));
}

}  // namespace
