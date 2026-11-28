// sampler::VarispeedHead and VarispeedFollower: exact reads at speed 1,
// reverse, through zero, band limiting when fast, the position follower's step
// response and stop tail, circular sources, level following speed, the speed
// limit. Measured values are recorded as test properties (--gtest_output=xml).

#include <gtest/gtest.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/VarispeedFollower.h>
#include <tanh/dsp/sampler/VarispeedHead.h>
#include <tanh/dsp/sampler/detail/SincKernel.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using thl::dsp::sampler::SampleView;
using thl::dsp::sampler::VarispeedFollower;
using thl::dsp::sampler::VarispeedHead;
using thl::dsp::sampler::VarispeedMode;
using thl::dsp::sampler::VarispeedSettings;

constexpr double k_sr = 48000.0;
constexpr double k_pi = std::numbers::pi;

std::vector<float> sine(double frequency, size_t frames, float amplitude = 0.5f) {
    std::vector<float> out(frames);
    for (size_t n = 0; n < frames; ++n) {
        out[n] = amplitude * static_cast<float>(
                                 std::sin(2.0 * k_pi * frequency * static_cast<double>(n) / k_sr));
    }
    return out;
}

std::vector<float> noise(size_t frames, unsigned seed = 7) {
    std::mt19937 generator(seed);
    std::uniform_real_distribution<float> distribution(-0.5f, 0.5f);
    std::vector<float> out(frames);
    for (float& v : out) { v = distribution(generator); }
    return out;
}

/// A measurement for RecordProperty(), six significant digits.
std::string text(double value) {
    std::array<char, 32> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%.6g", value);
    return buffer.data();
}

SampleView view_of(const std::vector<float>& data) {
    const float* channel = data.data();
    return SampleView::of(&channel, 1, data.size());
}

/// A head in Speed mode that moves at `speed` from its first frame on.
void start_at_speed(VarispeedHead& head, double position, double speed) {
    head.reset(position);
    head.set_mode(VarispeedMode::Speed);
    head.set_speed_smoothing_ms(0.0);
    head.set_target_speed(speed);
}

/// Renders `frames` of every source in blocks of `block`.
std::vector<std::vector<float>> render(VarispeedHead& head,
                                       std::span<const SampleView> sources,
                                       size_t frames,
                                       size_t block = 64) {
    std::vector<std::vector<float>> out(sources.size(), std::vector<float>(frames));
    std::vector<float*> channels(sources.size());
    for (size_t start = 0; start < frames; start += block) {
        const size_t count = std::min(block, frames - start);
        for (size_t i = 0; i < sources.size(); ++i) { channels[i] = out[i].data() + start; }
        head.process(sources, channels.data(), count);
    }
    return out;
}

std::vector<float> render_one(VarispeedHead& head, const SampleView& source, size_t frames) {
    return render(head, {&source, 1}, frames)[0];
}

double rms(std::span<const float> x) {
    double sum = 0.0;
    for (const float v : x) { sum += static_cast<double>(v) * v; }
    return x.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(x.size()));
}

double correlation(std::span<const float> a, std::span<const double> b) {
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (size_t n = 0; n < a.size(); ++n) {
        ab += static_cast<double>(a[n]) * b[n];
        aa += static_cast<double>(a[n]) * a[n];
        bb += b[n] * b[n];
    }
    return ab / std::sqrt(aa * bb);
}

/// Largest |out[n] - 0.5 sin(2 pi cycles_per_frame p_n)| along p_n = start + speed n: the
/// error against the sine a head at a constant speed reads.
double max_sine_error(std::span<const float> out,
                      double start,
                      double speed,
                      double cycles_per_frame) {
    double worst = 0.0;
    for (size_t n = 0; n < out.size(); ++n) {
        double const position = start + speed * static_cast<double>(n);
        double const expected = 0.5 * std::sin(2.0 * k_pi * cycles_per_frame * position);
        worst = std::max(worst, std::abs(static_cast<double>(out[n]) - expected));
    }
    return worst;
}

/// Level of a sine at `frequency` (whole periods in one second) played at a constant `speed`
/// from `start`, against a linear interpolator on the same path and against the sine itself.
struct AliasLevel {
    double m_vs_linear_db{0.0};
    double m_vs_source_db{0.0};
};

AliasLevel alias_level(double frequency, double speed, double start, size_t zero_crossings = 8) {
    const auto source = sine(frequency, 48000);
    VarispeedHead head;
    head.prepare(k_sr, {.m_zero_crossings = zero_crossings});
    start_at_speed(head, start, speed);
    const auto out = render_one(head, view_of(source), 8192);
    std::vector<float> linear(out.size());
    for (size_t n = 0; n < linear.size(); ++n) {
        linear[n] = thl::dsp::sampler::interpolate_wrapped(
            source.data(),
            source.size(),
            static_cast<float>(start + speed * static_cast<double>(n)));
    }
    return {.m_vs_linear_db = 20.0 * std::log10(rms(out) / rms(linear)),
            .m_vs_source_db = 20.0 * std::log10(rms(out) / (0.5 / std::numbers::sqrt2))};
}

/// Per-frame position and speed of a head driven by `drive(frame)` before each frame.
struct Trajectory {
    std::vector<double> m_position;
    std::vector<double> m_speed;
};

template <typename Drive>
Trajectory trace(VarispeedHead& head, size_t frames, Drive&& drive) {
    Trajectory t;
    t.m_position.reserve(frames);
    t.m_speed.reserve(frames);
    for (size_t n = 0; n < frames; ++n) {
        drive(n);
        head.process({}, nullptr, 1);
        t.m_position.push_back(head.position());
        t.m_speed.push_back(head.speed());
    }
    return t;
}

/// Seconds from `from` until |speed| stays below `limit` for good.
double time_to_rest(const Trajectory& t, size_t from, double limit) {
    size_t last_above = from;
    for (size_t n = from; n < t.m_speed.size(); ++n) {
        if (std::abs(t.m_speed[n]) >= limit) { last_above = n + 1; }
    }
    return static_cast<double>(last_above - from) / k_sr;
}

/// A crank turning at `speed` for one second, its position sent every 4 ms, then still.
struct StopTail {
    double m_speed_before{0.0};  // the head's speed when the crank stopped
    double m_seconds{0.0};       // from then until |speed| < 0.05 for good
};

StopTail stop_tail(double speed, double follow_hz) {
    VarispeedHead head;
    head.prepare(k_sr);
    head.set_follow_hz(follow_hz);
    constexpr size_t k_control_period = 192;  // 4 ms
    const size_t moving = static_cast<size_t>(k_sr);
    const auto t = trace(head, moving + static_cast<size_t>(k_sr), [&](size_t n) {
        if (n % k_control_period == 0 && n <= moving) {
            head.set_target_position(speed * static_cast<double>(n));
        }
    });
    return {.m_speed_before = t.m_speed[moving - 1], .m_seconds = time_to_rest(t, moving, 0.05)};
}

}  // namespace

TEST(VarispeedHead, SpeedOneFromAWholeFrameIsExact) {
    const auto source = noise(4800);
    VarispeedHead head;
    head.prepare(k_sr);
    start_at_speed(head, 100.0, 1.0);
    const auto out = render_one(head, view_of(source), 4000);
    for (size_t n = 0; n < out.size(); ++n) {
        ASSERT_EQ(out[n], source[(100 + n) % source.size()]) << "n=" << n;
    }
    EXPECT_DOUBLE_EQ(head.position(), 4100.0);
    EXPECT_DOUBLE_EQ(head.speed(), 1.0);
}

TEST(VarispeedHead, SpeedMinusOneReversesAChirp) {
    // Linear chirp 100 Hz -> 10 kHz, read backwards from a fractional position: the output is
    // the chirp itself at those positions, time-reversed.
    constexpr size_t k_frames = 9600;
    constexpr double k_f0 = 100.0;
    constexpr double k_f1 = 10000.0;
    constexpr double k_duration = static_cast<double>(k_frames) / k_sr;
    auto const chirp_at = [](double frame) {
        double const t = frame / k_sr;
        return 0.5 * std::sin(2.0 * k_pi * (k_f0 * t + (k_f1 - k_f0) * t * t / (2.0 * k_duration)));
    };
    std::vector<float> source(k_frames);
    for (size_t n = 0; n < k_frames; ++n) {
        source[n] = static_cast<float>(chirp_at(static_cast<double>(n)));
    }

    VarispeedHead head;
    head.prepare(k_sr);
    const double start = static_cast<double>(k_frames) - 1.25;
    start_at_speed(head, start, -1.0);
    const auto out = render_one(head, view_of(source), k_frames - 2);

    // Away from the buffer's ends, where the kernel reads across the (non-periodic) join.
    constexpr size_t k_edge = 32;
    std::vector<double> expected;
    for (size_t n = k_edge; n < out.size() - k_edge; ++n) {
        expected.push_back(chirp_at(start - static_cast<double>(n)));
    }
    const auto played = std::span(out).subspan(k_edge, expected.size());
    double const r = correlation(played, expected);
    RecordProperty("one_minus_correlation", text(1.0 - r));
    EXPECT_GT(r, 0.999);
}

TEST(VarispeedHead, SweepThroughZeroHasNoStep) {
    // +1 -> 0 -> -1 over one second through the speed smoother: the output never changes
    // faster from one frame to the next than the source does, and is the sine itself along
    // the trajectory (a second follower with the same controls gives the positions).
    const auto source = sine(440.0, 48000);
    float max_source_step = 0.0f;
    for (size_t n = 1; n < source.size(); ++n) {
        max_source_step = std::max(max_source_step, std::abs(source[n] - source[n - 1]));
    }

    VarispeedHead head;
    head.prepare(k_sr);
    head.reset(1000.0);
    head.set_mode(VarispeedMode::Speed);
    head.set_target_speed(1.0);
    VarispeedFollower twin;
    twin.prepare(k_sr, VarispeedSettings{}.m_max_speed);
    twin.reset(1000.0);
    twin.set_mode(VarispeedMode::Speed);
    const SampleView view = view_of(source);
    std::vector<float> out;
    constexpr size_t k_block = 32;
    constexpr size_t k_blocks = 3000;  // 2 s
    std::array<float, k_block> buffer{};
    float* channel = buffer.data();
    bool crossed_zero = false;
    bool went_back = false;
    double worst = 0.0;
    for (size_t b = 0; b < k_blocks; ++b) {
        double const phase = std::clamp((static_cast<double>(b) - 500.0) / 1500.0, 0.0, 1.0);
        head.set_target_speed(1.0 - 2.0 * phase);
        twin.set_target_speed(1.0 - 2.0 * phase);
        head.process({&view, 1}, &channel, k_block);
        for (const float v : buffer) {
            double const expected = 0.5 * std::sin(2.0 * k_pi * 440.0 * twin.position() / k_sr);
            worst = std::max(worst, std::abs(static_cast<double>(v) - expected));
            twin.step();
        }
        out.insert(out.end(), buffer.begin(), buffer.end());
        crossed_zero = crossed_zero || std::abs(head.speed()) < 1e-3;
        went_back = went_back || head.speed() < -0.99;
    }
    EXPECT_TRUE(crossed_zero);
    EXPECT_TRUE(went_back);
    RecordProperty("max_error", text(worst));
    EXPECT_LT(worst, 1e-4);

    float max_step = 0.0f;
    for (size_t n = 1; n < out.size(); ++n) {
        max_step = std::max(max_step, std::abs(out[n] - out[n - 1]));
    }
    RecordProperty("max_step", text(max_step));
    RecordProperty("max_source_step", text(max_source_step));
    EXPECT_LE(max_step, max_source_step * 1.001f);
    EXPECT_GT(rms(out), 0.2);  // it did play
}

TEST(VarispeedHead, FastPlaybackDoesNotAlias) {
    // A 9 kHz sine at speed 4 lands at 36 kHz: all of it folds (to 12 kHz). Compared with a
    // linear interpolator on the same path, the band-limited head is at least 60 dB quieter.
    for (const double start : {0.0, 0.3}) {
        auto const level = alias_level(9000.0, 4.0, start);
        RecordProperty("rejection_db_start_" + text(start), text(level.m_vs_linear_db));
        EXPECT_LT(level.m_vs_linear_db, -60.0) << "start " << start;
    }
}

TEST(VarispeedHead, FastPlaybackDoesNotAliasFromTheTransitionBand) {
    // Just above the folding frequency: a sine at 1.25 x the folding frequency lands at
    // 18 kHz at every speed (30 kHz / speed). With the cutoff on the folding frequency the
    // kernel's transition band would pass it at about -42 dB; the cutoff margin puts it in
    // the stopband.
    for (const double speed : {1.5, 2.0, 4.0}) {
        auto const level = alias_level(30000.0 / speed, speed, 0.3);
        RecordProperty("transition_rejection_db_speed_" + text(speed), text(level.m_vs_linear_db));
        RecordProperty("transition_level_db_speed_" + text(speed), text(level.m_vs_source_db));
        EXPECT_LT(level.m_vs_linear_db, -60.0) << "speed " << speed;
        EXPECT_LT(level.m_vs_source_db, -60.0) << "speed " << speed;
    }
}

TEST(VarispeedHead, FewerZeroCrossingsWidenTheTransitionBand) {
    // The margin is sized for the default 8 zero crossings. With 4 the transition band is
    // twice as wide: 1.5 x the folding frequency (9 kHz at speed 4) is still in the stopband,
    // 1.25 x (7.5 kHz at speed 4, landing at 18 kHz) is only partly attenuated. Bounded at the
    // measured levels, so a change shows.
    auto const far = alias_level(9000.0, 4.0, 0.3, 4);
    auto const near = alias_level(7500.0, 4.0, 0.3, 4);
    RecordProperty("z4_level_db_1_5x", text(far.m_vs_source_db));
    RecordProperty("z4_level_db_1_25x", text(near.m_vs_source_db));
    EXPECT_LT(far.m_vs_source_db, -60.0);
    EXPECT_LT(near.m_vs_source_db, -35.0);
}

TEST(VarispeedHead, FastPlaybackKeepsThePassband) {
    // Below the lowered cutoff the level is kept: 1 kHz at speed 4 plays at 4 kHz.
    const auto source = sine(1000.0, 48000);
    VarispeedHead head;
    head.prepare(k_sr);
    start_at_speed(head, 0.6, 4.0);
    const auto out = render_one(head, view_of(source), 8192);
    EXPECT_NEAR(rms(out), 0.5 / std::numbers::sqrt2, 0.005);
}

TEST(VarispeedHead, DcPassesAtUnityAtAnySpeed) {
    const std::vector<float> source(1000, 0.5f);
    for (const double speed : {-7.9, -2.7, -1.0, -0.3, 0.0, 0.3, 1.0, 2.7, 7.9}) {
        VarispeedHead head;
        head.prepare(k_sr);
        start_at_speed(head, 123.456, speed);
        const auto out = render_one(head, view_of(source), 2000);
        for (const float v : out) { ASSERT_NEAR(v, 0.5f, 1e-6f) << "speed " << speed; }
    }
}

TEST(VarispeedHead, PositionStepHasNoOvershootAndSettles) {
    // A target step of 0.1 s: no overshoot beyond 1 %, within 5 % of the step from
    // 5 / (2 pi follow_hz) on.
    for (const double hz : {4.0, 8.0, 16.0}) {
        VarispeedHead head;
        head.prepare(k_sr);
        head.set_follow_hz(hz);
        constexpr double k_step = 4800.0;
        head.set_target_position(k_step);
        const auto t = trace(head, static_cast<size_t>(k_sr), [](size_t) {});

        double const peak = *std::ranges::max_element(t.m_position);
        double const overshoot = peak / k_step - 1.0;
        const auto settle_frame = static_cast<size_t>(std::ceil(5.0 / (2.0 * k_pi * hz) * k_sr));
        double worst_after = 0.0;
        for (size_t n = settle_frame; n < t.m_position.size(); ++n) {
            worst_after = std::max(worst_after, std::abs(t.m_position[n] - k_step) / k_step);
        }
        size_t settled = t.m_position.size();
        while (settled > 0 && std::abs(t.m_position[settled - 1] - k_step) <= 0.05 * k_step) {
            --settled;
        }
        std::string const tag = text(hz) + "hz";
        RecordProperty("overshoot_" + tag, text(overshoot));
        RecordProperty("settle_5pct_s_" + tag, text(static_cast<double>(settled) / k_sr));
        RecordProperty("error_at_5_over_w_" + tag, text(worst_after));
        EXPECT_LE(overshoot, 0.01) << hz << " Hz";
        EXPECT_LE(worst_after, 0.05) << hz << " Hz";
    }
}

TEST(VarispeedHead, StopTailIsShort) {
    // The crank's position arrives every 4 ms; once it stops, the head is at rest
    // (|speed| < 0.05) within 0.12 s at 8 Hz from |speed| <= 2 (0.113 s from 2). From speed 4
    // it has further to come down: 0.129 s, bounded at 0.135 s.
    constexpr std::array<std::pair<double, double>, 5> k_cases{
        {{0.5, 0.12}, {1.0, 0.12}, {-1.0, 0.12}, {2.0, 0.12}, {4.0, 0.135}}};
    for (const auto& [speed, limit] : k_cases) {
        auto const tail = stop_tail(speed, 8.0);
        RecordProperty("stop_tail_s_speed_" + text(speed), text(tail.m_seconds));
        EXPECT_NEAR(tail.m_speed_before, speed, 0.01 * std::abs(speed)) << "it was moving";
        EXPECT_LT(tail.m_seconds, limit) << "speed " << speed;
    }
}

TEST(VarispeedHead, FollowsAControlRateTargetSmoothly) {
    // A crank at speed 1 sent as a staircase every 4 ms: the head's speed ripples by well
    // under 1 % around 1 once it has caught up.
    VarispeedHead head;
    head.prepare(k_sr);
    const auto t = trace(head, static_cast<size_t>(k_sr), [&](size_t n) {
        if (n % 192 == 0) { head.set_target_position(static_cast<double>(n)); }
    });
    double ripple = 0.0;
    for (size_t n = t.m_speed.size() / 2; n < t.m_speed.size(); ++n) {
        ripple = std::max(ripple, std::abs(t.m_speed[n] - 1.0));
    }
    RecordProperty("speed_ripple", text(ripple));
    EXPECT_LT(ripple, 0.01);
}

TEST(VarispeedHead, WrapsAcrossTheEndWithoutASeam) {
    // 480 Hz: 100 frames per period, so 4800 frames are 48 whole periods. Played forwards
    // and backwards across the end at a fractional position, the output is the sine itself.
    const auto source = sine(480.0, 4800);
    const SampleView view = view_of(source);
    for (const double speed : {1.25, -1.25, 3.3}) {
        VarispeedHead head;
        head.prepare(k_sr);
        double const start = speed > 0.0 ? 4700.37 : 100.37;
        start_at_speed(head, start, speed);
        const auto out = render_one(head, view, 400);
        double const worst = max_sine_error(out, start, speed, 480.0 / k_sr);
        RecordProperty("wrap_error_speed_" + text(speed), text(worst));
        EXPECT_LT(worst, 1e-4) << "speed " << speed;
    }
}

TEST(VarispeedHead, SourcesOfDifferentLengthsStayInStep) {
    // Noise in 4801 frames and a 480 Hz sine in 7200 (72 periods), read together by one head
    // over many wraps of each: each output is what a head with the same controls reads from
    // that source alone, and the sine is the sine at the head's position.
    const auto noise_source = noise(4801);
    const auto sine_source = sine(480.0, 7200);
    const std::array sources{view_of(noise_source), view_of(sine_source)};
    auto const play = [](std::span<const SampleView> views) {
        VarispeedHead head;
        head.prepare(k_sr);
        start_at_speed(head, 0.25, 1.7);
        return render(head, views, 48000);
    };
    const auto together = play(sources);
    const auto noise_alone = play({&sources[0], 1});
    const auto sine_alone = play({&sources[1], 1});
    EXPECT_EQ(together[0], noise_alone[0]);
    EXPECT_EQ(together[1], sine_alone[0]);
    EXPECT_GT(rms(together[0]), 0.1);  // noise, band-limited to 0.5 of the band
    EXPECT_GT(rms(together[1]), 0.3);
    EXPECT_LT(max_sine_error(together[1], 0.25, 1.7, 480.0 / k_sr), 1e-4);
}

TEST(VarispeedHead, ShortSourceWrapsInsideTheKernel) {
    // One period of a sine in a buffer much shorter than the kernel (30 taps at speed 1.5,
    // 76 at speed 4) still reads circularly: the output is the sine at the head's position.
    for (const auto& [period, speed] : {std::pair{8.0, 1.5}, std::pair{16.0, 4.0}}) {
        std::vector<float> source(static_cast<size_t>(period));
        for (size_t n = 0; n < source.size(); ++n) {
            source[n] =
                0.5f * static_cast<float>(std::sin(2.0 * k_pi * static_cast<double>(n) / period));
        }
        VarispeedHead head;
        head.prepare(k_sr);
        start_at_speed(head, -3.5, speed);
        const auto out = render_one(head, view_of(source), 256);
        EXPECT_LT(max_sine_error(out, -3.5, speed, 1.0 / period), 1e-3) << "period " << period;
    }
}

TEST(VarispeedHead, InvalidSourceIsSilent) {
    const auto source = sine(440.0, 4800);
    const std::array sources{SampleView{}, view_of(source)};
    VarispeedHead head;
    head.prepare(k_sr);
    start_at_speed(head, 0.0, 1.0);
    const auto out = render(head, sources, 512);
    EXPECT_TRUE(std::ranges::all_of(out[0], [](float v) { return v == 0.0f; }));
    EXPECT_GT(rms(out[1]), 0.3);
}

TEST(VarispeedHead, UnpreparedHeadIsSilent) {
    const auto source = sine(440.0, 4800);
    VarispeedHead head;
    std::vector<float> out(64, 1.0f);
    float* channel = out.data();
    const SampleView view = view_of(source);
    head.process({&view, 1}, &channel, out.size());
    EXPECT_TRUE(std::ranges::all_of(out, [](float v) { return v == 0.0f; }));
}

TEST(VarispeedHead, LevelFollowsSpeed) {
    const auto source = sine(100.0, 48000);
    const SampleView view = view_of(source);
    auto const level_at = [&](double speed) {
        VarispeedHead head;
        head.prepare(k_sr);
        head.set_level_follows_speed(true, 1.5f);
        start_at_speed(head, 0.0, speed);
        return render_one(head, view, 9600);
    };
    const auto still = level_at(0.0);
    EXPECT_TRUE(std::ranges::all_of(still, [](float v) { return v == 0.0f; }));
    double const full = rms(level_at(1.0));
    EXPECT_NEAR(rms(level_at(0.5)) / full, 0.5, 0.01);
    EXPECT_NEAR(rms(level_at(-0.5)) / full, 0.5, 0.01);
    EXPECT_NEAR(rms(level_at(3.0)) / full, 1.5, 0.01);  // capped at max_gain

    // A head at rest in Position mode fades to silence instead of holding a DC value.
    VarispeedHead head;
    head.prepare(k_sr);
    head.set_level_follows_speed(true);
    head.reset(1234.5);
    head.set_target_position(6000.0);
    auto out = render_one(head, view, 96000);
    EXPECT_EQ(head.speed(), 0.0);  // exactly at rest: no subnormal gains
    EXPECT_TRUE(
        std::ranges::all_of(std::span(out).subspan(90000), [](float v) { return v == 0.0f; }));

    // The same in Speed mode, through the smoother.
    head.set_mode(VarispeedMode::Speed);
    head.set_target_speed(1.0);
    head.process({}, nullptr, 9600);
    head.set_target_speed(0.0);
    out = render_one(head, view, 96000);
    EXPECT_EQ(head.speed(), 0.0);
    EXPECT_TRUE(
        std::ranges::all_of(std::span(out).subspan(90000), [](float v) { return v == 0.0f; }));

    // A negative or non-finite max gain keeps the previous one.
    VarispeedHead capped;
    capped.prepare(k_sr);
    capped.set_level_follows_speed(true, 1.5f);
    capped.set_level_follows_speed(true, -1.0f);
    capped.set_level_follows_speed(true, std::numeric_limits<float>::quiet_NaN());
    start_at_speed(capped, 0.0, 3.0);
    EXPECT_NEAR(rms(render_one(capped, view, 9600)) / full, 1.5, 0.01);
}

TEST(VarispeedHead, SpeedNeverExceedsTheLimit) {
    VarispeedHead head;
    head.prepare(k_sr, {.m_max_speed = 4.0});
    head.set_mode(VarispeedMode::Speed);
    head.set_target_speed(20.0);
    auto t = trace(head, 48000, [](size_t) {});
    EXPECT_TRUE(std::ranges::all_of(t.m_speed, [](double v) { return std::abs(v) <= 4.0; }));
    EXPECT_NEAR(t.m_speed.back(), 4.0, 1e-9);

    head.reset(0.0);
    head.set_mode(VarispeedMode::Position);
    head.set_target_position(-1e7);
    t = trace(head, 48000, [](size_t) {});
    EXPECT_TRUE(std::ranges::all_of(t.m_speed, [](double v) { return std::abs(v) <= 4.0; }));
    EXPECT_DOUBLE_EQ(t.m_speed.back(), -4.0);
}

TEST(VarispeedHead, NonFiniteControlsAreIgnored) {
    // A NaN from the control side must not reach the read position.
    const auto source = sine(440.0, 4800);
    VarispeedHead head;
    head.prepare(k_sr);
    head.set_target_position(2400.0);
    head.set_target_position(std::nan(""));
    head.set_follow_hz(std::numeric_limits<double>::infinity());
    head.set_speed_smoothing_ms(std::nan(""));
    head.set_target_speed(std::nan(""));
    const auto out = render_one(head, view_of(source), 48000);
    EXPECT_TRUE(std::ranges::all_of(out, [](float v) { return std::isfinite(v); }));
    EXPECT_NEAR(head.position(), 2400.0, 1e-3);

    head.reset(std::nan(""));
    EXPECT_EQ(head.position(), 0.0);

    // Speed mode: a NaN or infinite target speed keeps the one before.
    start_at_speed(head, 0.0, 1.0);
    head.process({}, nullptr, 100);
    head.set_target_speed(std::nan(""));
    head.set_target_speed(std::numeric_limits<double>::infinity());
    const auto rolling = render_one(head, view_of(source), 4800);
    EXPECT_EQ(head.speed(), 1.0);
    EXPECT_DOUBLE_EQ(head.position(), 4900.0);
    EXPECT_TRUE(std::ranges::all_of(rolling, [](float v) { return std::isfinite(v); }));
}

TEST(VarispeedHead, HugePositionsAreClamped) {
    // Finite but beyond what a frame index holds: clamped to +-2^52, read without overflow.
    const auto source = sine(480.0, 4800);
    constexpr double k_limit = VarispeedFollower::k_max_position;
    VarispeedHead head;
    head.prepare(k_sr);
    head.reset(1e300);
    EXPECT_EQ(head.position(), k_limit);
    auto out = render_one(head, view_of(source), 256);
    EXPECT_TRUE(std::ranges::all_of(out, [](float v) { return std::isfinite(v); }));

    head.set_target_position(-1e300);
    out = render_one(head, view_of(source), 48000);
    EXPECT_TRUE(std::ranges::all_of(out, [](float v) { return std::isfinite(v); }));
    EXPECT_GE(head.position(), -k_limit);
    EXPECT_DOUBLE_EQ(head.speed(), -VarispeedSettings{}.m_max_speed);  // on its way down
}

TEST(VarispeedHead, ModeSwitchKeepsPositionAndSpeed) {
    VarispeedHead head;
    head.prepare(k_sr);
    start_at_speed(head, 0.0, 1.0);
    head.process({}, nullptr, 4800);

    // Speed -> Position with no new target: the head keeps its motion and comes to rest ahead
    // without turning back.
    head.set_mode(VarispeedMode::Position);
    const auto t = trace(head, static_cast<size_t>(k_sr), [](size_t) {});
    EXPECT_NEAR(t.m_speed.front(), 1.0, 1e-3);
    EXPECT_NEAR(t.m_position.front(), 4801.0, 1e-3);
    EXPECT_TRUE(std::ranges::all_of(t.m_speed, [](double v) { return v >= 0.0; }));
    EXPECT_LT(std::abs(t.m_speed.back()), 1e-6);

    // Position -> Speed: the speed the follower had is the new target until one is set.
    head.set_target_position(head.position() + 48000.0);
    head.process({}, nullptr, 2400);
    double const before = head.speed();
    head.set_mode(VarispeedMode::Speed);
    head.process({}, nullptr, 1);
    EXPECT_NEAR(head.speed(), before, 1e-9);
}

TEST(VarispeedHead, PrepareRejectsBadSettings) {
    VarispeedHead head;
    EXPECT_THROW(head.prepare(0.0), std::invalid_argument);
    EXPECT_THROW(head.prepare(500.0), std::invalid_argument);
    EXPECT_THROW(head.prepare(std::numeric_limits<double>::infinity()), std::invalid_argument);
    EXPECT_THROW(head.prepare(k_sr, {.m_max_speed = 0.0}), std::invalid_argument);
    EXPECT_THROW(head.prepare(k_sr, {.m_max_speed = 65.0}), std::invalid_argument);
    EXPECT_THROW(head.prepare(k_sr, {.m_max_speed = std::nan("")}), std::invalid_argument);
    EXPECT_THROW(head.prepare(k_sr, {.m_zero_crossings = 0}), std::invalid_argument);
    EXPECT_THROW(head.prepare(k_sr, {.m_zero_crossings = 65}), std::invalid_argument);
    EXPECT_NO_THROW(head.prepare(k_sr, {.m_max_speed = 0.5, .m_zero_crossings = 4}));
    EXPECT_NO_THROW(head.prepare(k_sr, {.m_max_speed = 64.0, .m_zero_crossings = 64}));
}

TEST(SincKernel, WeightsSumToOneAndCoverTheStretchedKernel) {
    thl::dsp::sampler::detail::SincKernel kernel;
    kernel.prepare(8, 4.0);
    EXPECT_EQ(kernel.max_taps(), 64u);
    std::vector<float> weights(kernel.max_taps());
    for (const double stretch : {1.0, 1.5, 4.0, 10.0}) {
        for (const double fraction : {0.0, 0.25, 0.999}) {
            const auto taps = kernel.compute(fraction, stretch, weights);
            const size_t half = static_cast<size_t>(std::ceil(8.0 * std::min(stretch, 4.0)));
            EXPECT_EQ(taps.m_count, 2 * half);
            EXPECT_EQ(taps.m_first, -static_cast<std::int64_t>(half - 1));
            float sum = 0.0f;
            for (size_t j = 0; j < taps.m_count; ++j) { sum += weights[j]; }
            EXPECT_NEAR(sum, 1.0f, 1e-6f);
        }
    }
    const auto taps = kernel.compute(0.0, 1.0, weights);
    for (size_t j = 0; j < taps.m_count; ++j) {
        bool const centre = static_cast<std::int64_t>(j) + taps.m_first == 0;
        EXPECT_EQ(weights[j], centre ? 1.0f : 0.0f);
    }
}

TEST(SincKernel, StretchForSpeedKeepsSpeedOneExactAndRampsTheMargin) {
    using thl::dsp::sampler::detail::SincKernel;
    EXPECT_EQ(SincKernel::stretch_for_speed(0.0), 1.0);
    EXPECT_EQ(SincKernel::stretch_for_speed(-0.7), 1.0);
    EXPECT_EQ(SincKernel::stretch_for_speed(1.0), 1.0);
    EXPECT_EQ(SincKernel::stretch_for_speed(std::nan("")), 1.0);
    EXPECT_NEAR(SincKernel::stretch_for_speed(1.0 + 1e-9), 1.0, 1e-8);  // continuous at 1
    EXPECT_DOUBLE_EQ(SincKernel::stretch_for_speed(-4.0), 4.0 / SincKernel::k_cutoff_margin);
    EXPECT_DOUBLE_EQ(SincKernel::stretch_for_speed(1.25), 1.25 / SincKernel::k_cutoff_margin);
    double previous = 1.0;
    for (int step = 0; step <= 700; ++step) {
        double const speed = 1.0 + 0.01 * static_cast<double>(step);
        double const stretch = SincKernel::stretch_for_speed(speed);
        EXPECT_GE(stretch, previous);
        EXPECT_GE(stretch, speed);
        previous = stretch;
    }
}

TEST(VarispeedFollower, FollowHzSetsTheTimeScale) {
    // Twice the frequency, half the time to cover the same step.
    auto const time_to_half = [](double hz) {
        VarispeedFollower follower;
        follower.prepare(k_sr, 8.0);
        follower.set_follow_hz(hz);
        follower.set_target_position(1000.0);
        size_t n = 0;
        while (follower.step() < 500.0 && n < 10 * static_cast<size_t>(k_sr)) { ++n; }
        return static_cast<double>(n);
    };
    EXPECT_NEAR(time_to_half(4.0) / time_to_half(8.0), 2.0, 0.01);
    EXPECT_NEAR(time_to_half(8.0) / time_to_half(16.0), 2.0, 0.01);
}

TEST(VarispeedFollower, FollowHzIsClampedToTheStableRange) {
    // follow_hz is kept within [0.01 Hz, sample_rate / 32], where the per-frame integration
    // stays overdamped: beyond either end the follower moves exactly as at that end, finite
    // and without overshoot.
    auto const run = [](double hz) {
        VarispeedFollower follower;
        follower.prepare(k_sr, 8.0);
        follower.set_follow_hz(hz);
        follower.set_target_position(100.0);
        std::vector<double> positions(48000);
        for (double& x : positions) { x = follower.step(); }
        return positions;
    };
    auto const monotonic_below_target = [](const std::vector<double>& positions) {
        double previous = 0.0;
        for (const double x : positions) {
            if (!std::isfinite(x) || x < previous || x > 100.0) { return false; }
            previous = x;
        }
        return true;
    };

    const auto fastest = run(k_sr / 32.0);
    EXPECT_EQ(run(1e6), fastest);
    EXPECT_EQ(run(k_sr), fastest);
    EXPECT_TRUE(monotonic_below_target(fastest));
    EXPECT_EQ(fastest.back(), 100.0);  // at rest on the target

    const auto slowest = run(0.01);
    EXPECT_EQ(run(0.0), slowest);
    EXPECT_EQ(run(-5.0), slowest);
    EXPECT_TRUE(monotonic_below_target(slowest));
    EXPECT_GT(slowest.back(), 0.0);  // it moves, slowly: 0.19 frames in the first second
    EXPECT_LT(slowest.back(), 1.0);
}

TEST(VarispeedFollower, PrepareRejectsBadSettings) {
    // The same limits as VarispeedHead::prepare(); a rejected prepare() changes nothing.
    VarispeedFollower follower;
    follower.prepare(k_sr, 2.0);
    EXPECT_THROW(follower.prepare(0.0, 8.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(500.0, 8.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(std::nan(""), 8.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(k_sr, 0.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(k_sr, -1.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(k_sr, 65.0), std::invalid_argument);
    EXPECT_THROW(follower.prepare(k_sr, std::nan("")), std::invalid_argument);
    follower.set_mode(VarispeedMode::Speed);
    follower.set_speed_smoothing_ms(0.0);
    follower.set_target_speed(10.0);
    follower.step();
    EXPECT_EQ(follower.speed(), 2.0);  // still the limit of the last good prepare()
    EXPECT_NO_THROW(follower.prepare(k_sr, 64.0));
}

TEST(VarispeedFollower, SpeedSmoothingIsAOnePole) {
    VarispeedFollower follower;
    follower.prepare(k_sr, 8.0);
    follower.set_mode(VarispeedMode::Speed);
    follower.set_speed_smoothing_ms(20.0);
    follower.set_target_speed(1.0);
    for (size_t n = 0; n < 960; ++n) { follower.step(); }  // one time constant
    EXPECT_NEAR(follower.speed(), 1.0 - std::exp(-1.0), 1e-3);
}

namespace {

float rt_render(VarispeedHead& head,
                std::span<const SampleView> sources,
                float* const* out,
                size_t frames,
                double target) TANH_NONBLOCKING_FUNCTION {
    head.set_target_position(target);
    head.process(sources, out, frames);
    return out[0][frames - 1] + out[1][frames - 1];
}

}  // namespace

// Under -DTANH_WITH_RTSAN=ON this aborts on any allocation or lock in process().
TEST(VarispeedHead, AudioPathIsRealtimeSafe) {
    const auto take = sine(440.0, 48000);
    const auto surface = noise(30000);
    const std::array sources{view_of(take), view_of(surface)};
    VarispeedHead head;
    head.prepare(k_sr, {.m_max_speed = 4.0});
    head.set_level_follows_speed(true, 1.5f);
    std::array<float, 256> a{};
    std::array<float, 256> b{};
    std::array<float*, 2> out{a.data(), b.data()};
    float acc = 0.0f;
    for (size_t block = 0; block < 400; ++block) {
        // Forwards fast, then backwards past zero.
        double const target = 3.0 * 256.0 * static_cast<double>(std::min<size_t>(block, 200)) -
                              4.0 * 256.0 * static_cast<double>(block > 200 ? block - 200 : 0);
        acc += std::abs(rt_render(head, sources, out.data(), a.size(), target));
    }
    EXPECT_GT(acc, 0.0f);
    EXPECT_LT(head.position(), 0.0);
}
