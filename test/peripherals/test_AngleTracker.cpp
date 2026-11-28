#include <gtest/gtest.h>
#include <tanh/peripherals/AngleTracker.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

using thl::peripherals::AngleTracker;
using thl::peripherals::AngleTrackerSettings;
using thl::peripherals::EccentricityCorrection;

namespace {

constexpr double k_tick_s = 0.004;  // the phonograph's control period
constexpr uint32_t k_per_turn = 4096;
constexpr double k_two_pi = 2.0 * std::numbers::pi;

/// A simulated AS5600: true angle in turns -> raw counts, with an off-centre magnet's error
/// (as a function of the true angle) and uniform jitter of +-jitter counts before rounding.
class SimulatedSensor {
public:
    explicit SimulatedSensor(double jitter_counts = 0.0,
                             const EccentricityCorrection& error = {},
                             uint32_t seed = 1)
        : m_jitter(-jitter_counts, jitter_counts), m_error(error), m_rng(seed) {}

    uint32_t read(double true_turns) {
        const double measured_counts =
            (true_turns + m_error.error_turns(true_turns)) * k_per_turn + m_jitter(m_rng);
        const auto counts = static_cast<int64_t>(std::lround(measured_counts));
        const int64_t wrapped = ((counts % k_per_turn) + k_per_turn) % k_per_turn;
        return static_cast<uint32_t>(wrapped);
    }

private:
    std::uniform_real_distribution<double> m_jitter;
    EccentricityCorrection m_error;
    std::mt19937 m_rng;
};

/// A first harmonic of @p degrees at @p phase: what a magnet off its axis adds.
EccentricityCorrection off_centre(double degrees, double phase = 0.7) {
    return {.m_sin1 = degrees / 360.0 * std::cos(phase),
            .m_cos1 = degrees / 360.0 * std::sin(phase),
            .m_sin2 = 0.0,
            .m_cos2 = 0.0};
}

/// True crank angle in turns as a function of time; t = 0 is the event under test.
using Profile = std::function<double(double t)>;

Profile steady_then_stop(double rpm) {
    return [rpm](double t) { return rpm / 60.0 * std::min(t, 0.0); };
}

/// A hand stop: the speed falls linearly from @p rpm to 0 over @p duration_s after t = 0.
Profile hand_stop(double rpm, double duration_s) {
    return [rpm, duration_s](double t) {
        const double turns_per_s = rpm / 60.0;
        if (t <= 0.0) { return turns_per_s * t; }
        const double tt = std::min(t, duration_s);
        return turns_per_s * (tt - tt * tt / (2.0 * duration_s));
    };
}

/// A stop, then the released crank rocks back: damped 4 Hz, +-2 degrees.
Profile stop_and_rock(double rpm) {
    return [rpm](double t) {
        const double base = rpm / 60.0 * std::min(t, 0.0);
        if (t <= 0.0) { return base; }
        return base + (2.0 / 360.0) * std::exp(-t / 0.4) * std::sin(k_two_pi * 4.0 * t);
    };
}

/// A start from rest at t = 0, reaching @p rpm after @p ramp_s (0: at once).
Profile start(double rpm, double ramp_s) {
    return [rpm, ramp_s](double t) {
        const double turns_per_s = rpm / 60.0;
        if (t <= 0.0) { return 0.0; }
        if (ramp_s <= 0.0) { return turns_per_s * t; }
        if (t < ramp_s) { return turns_per_s * t * t / (2.0 * ramp_s); }
        return turns_per_s * (t - ramp_s / 2.0);
    };
}

struct MotionTimes {
    double m_first_false_s{-1.0};  ///< after t = event_s, the first update with !is_moving()
    double m_last_true_s{-1.0};    ///< after t = event_s, the last update with is_moving()
    double m_first_true_s{-1.0};   ///< after t = event_s, the first update with is_moving()
    bool m_moving_before{false};   ///< is_moving() at any update in [-2 s, 0)
    double m_max_rpm_after_stop{0.0};
};

/// Runs @p profile from -3 s to +3 s through a simulated sensor, timing is_moving() relative
/// to @p event_s.
MotionTimes run(const Profile& profile,
                SimulatedSensor sensor,
                double event_s = 0.0,
                std::optional<uint32_t> motion_counts = std::nullopt) {
    AngleTracker tracker;
    if (motion_counts) { tracker.set_motion(tracker.settings().m_motion_window_s, *motion_counts); }
    MotionTimes times;
    for (int i = 0; i < 1500; ++i) {
        const double t = -3.0 + i * k_tick_s;
        tracker.update(sensor.read(profile(t)), 100.0 + t);
        const bool moving = tracker.is_moving();
        if (t >= -2.0 && t < 0.0 && moving) { times.m_moving_before = true; }
        if (t < event_s) { continue; }
        const double since = t - event_s;
        if (!moving && times.m_first_false_s < 0.0) { times.m_first_false_s = since; }
        if (moving && times.m_first_true_s < 0.0) { times.m_first_true_s = since; }
        if (moving) { times.m_last_true_s = since; }
        if (times.m_first_false_s >= 0.0) {
            times.m_max_rpm_after_stop =
                std::max(times.m_max_rpm_after_stop, std::abs(tracker.rpm()));
        }
    }
    return times;
}

/// Feeds @p seconds of steady cranking at @p rpm; returns the worst relative rpm() error
/// after the first @p settle_s.
double worst_rpm_error(double rpm, SimulatedSensor sensor, double seconds, double settle_s) {
    AngleTracker tracker;
    double worst = 0.0;
    for (int i = 0; i * k_tick_s < seconds; ++i) {
        const double t = i * k_tick_s;
        tracker.update(sensor.read(0.37 + rpm / 60.0 * t), t);
        if (t >= settle_s) { worst = std::max(worst, std::abs(tracker.rpm() / rpm - 1.0)); }
    }
    return worst;
}

/// The distance of @p value from the nearest integer (turns() starts at the first raw angle,
/// so it equals the true angle up to whole turns).
double fractional_distance(double value) {
    return std::abs(value - std::round(value));
}

}  // namespace

TEST(AngleTracker, StartsEmpty) {
    const AngleTracker tracker;
    EXPECT_FALSE(tracker.has_data());
    EXPECT_FALSE(tracker.is_moving());
    EXPECT_FALSE(tracker.calibrating());
    EXPECT_EQ(tracker.counts(), 0);
    EXPECT_DOUBLE_EQ(tracker.turns(), 0.0);
    EXPECT_DOUBLE_EQ(tracker.rpm(), 0.0);
}

TEST(AngleTracker, CountsStartAtTheFirstRawAngle) {
    AngleTracker tracker;
    tracker.update(1234, 0.0);
    EXPECT_TRUE(tracker.has_data());
    EXPECT_EQ(tracker.raw(), 1234u);
    EXPECT_EQ(tracker.counts(), 1234);
    EXPECT_DOUBLE_EQ(tracker.turns(), 1234.0 / k_per_turn);
    EXPECT_FALSE(tracker.is_moving());
}

TEST(AngleTracker, UnwrapsForwardAcrossZero) {
    AngleTracker tracker;
    tracker.update(4090, 0.000);
    tracker.update(4095, 0.004);
    tracker.update(3, 0.008);
    tracker.update(10, 0.012);
    EXPECT_EQ(tracker.raw(), 10u);
    EXPECT_EQ(tracker.counts(), 4096 + 10);
    EXPECT_DOUBLE_EQ(tracker.turns(), (4096.0 + 10.0) / k_per_turn);
}

TEST(AngleTracker, UnwrapsBackwardAcrossZero) {
    AngleTracker tracker;
    tracker.update(5, 0.000);
    tracker.update(0, 0.004);
    tracker.update(4093, 0.008);
    tracker.update(4000, 0.012);
    EXPECT_EQ(tracker.raw(), 4000u);
    EXPECT_EQ(tracker.counts(), -96);
    EXPECT_DOUBLE_EQ(tracker.turns(), -96.0 / k_per_turn);
}

TEST(AngleTracker, TakesTheShorterWayRound) {
    AngleTracker tracker;
    tracker.update(0, 0.000);
    tracker.update(2047, 0.004);  // forward 2047
    EXPECT_EQ(tracker.counts(), 2047);
    tracker.update(0, 0.008);  // back 2047
    EXPECT_EQ(tracker.counts(), 0);
    tracker.update(2049, 0.012);  // 2049 forward is longer than 2047 back
    EXPECT_EQ(tracker.counts(), -2047);
}

TEST(AngleTracker, RawAnglesAreTakenModuloATurn) {
    AngleTracker tracker;
    tracker.update(4096 + 7, 0.0);
    EXPECT_EQ(tracker.raw(), 7u);
    EXPECT_EQ(tracker.counts(), 7);
}

TEST(AngleTracker, FollowsDirectionOverManyTurns) {
    AngleTracker tracker;
    SimulatedSensor sensor(1.0);
    double t = 0.0;
    double angle = 0.25;
    for (int i = 0; i < 1000; ++i, t += k_tick_s) {  // 4 s forward at 90 rpm: 6 turns
        angle += 1.5 * k_tick_s;
        tracker.update(sensor.read(angle), t);
    }
    EXPECT_NEAR(tracker.turns(), angle, 2.0 / k_per_turn);
    EXPECT_GT(tracker.rpm(), 89.0);
    for (int i = 0; i < 1000; ++i, t += k_tick_s) {  // and 4 s back
        angle -= 1.5 * k_tick_s;
        tracker.update(sensor.read(angle), t);
    }
    EXPECT_NEAR(tracker.turns(), angle, 2.0 / k_per_turn);
    EXPECT_LT(tracker.rpm(), -89.0);
    EXPECT_TRUE(tracker.is_moving());
}

TEST(AngleTracker, RpmAt30And90) {
    for (const double rpm : {30.0, 90.0}) {
        SCOPED_TRACE(rpm);
        // After one full turn (2 s at 30 rpm) the average is over exactly one turn.
        EXPECT_LT(worst_rpm_error(rpm, SimulatedSensor(1.0), 8.0, 2.5), 0.005);
    }
}

TEST(AngleTracker, RpmWithAnOffCentreMagnetStaysWithinOnePercent) {
    for (const double rpm : {30.0, 90.0}) {
        SCOPED_TRACE(rpm);
        const double worst = worst_rpm_error(rpm, SimulatedSensor(1.0, off_centre(20.0)), 8.0, 2.5);
        EXPECT_LT(worst, 0.01);
    }
}

TEST(AngleTracker, RpmIsZeroOnceStopped) {
    const MotionTimes times = run(steady_then_stop(90.0), SimulatedSensor(5.0));
    ASSERT_GE(times.m_first_false_s, 0.0);
    EXPECT_DOUBLE_EQ(times.m_max_rpm_after_stop, 0.0);
}

TEST(AngleTracker, IsMovingEndsWithinATenthOfASecondOfAStop) {
    struct Case {
        const char* m_name;
        Profile m_profile;
        double m_jitter;
        EccentricityCorrection m_error;
        double m_stop_s;
    };
    const std::vector<Case> cases{
        {"90 rpm, instant stop, +-1 count", steady_then_stop(90.0), 1.0, {}, 0.0},
        {"45 rpm, instant stop, +-1 count", steady_then_stop(45.0), 1.0, {}, 0.0},
        {"90 rpm, instant stop, +-5 counts", steady_then_stop(90.0), 5.0, {}, 0.0},
        {"90 rpm, hand stop over 0.25 s, +-1 count", hand_stop(90.0, 0.25), 1.0, {}, 0.25},
        {"90 rpm, hand stop over 0.25 s, +-5 counts", hand_stop(90.0, 0.25), 5.0, {}, 0.25},
        {"90 rpm, instant stop, 20 degree magnet",
         steady_then_stop(90.0),
         1.0,
         off_centre(20.0),
         0.0},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.m_name);
        const MotionTimes times =
            run(c.m_profile, SimulatedSensor(c.m_jitter, c.m_error), c.m_stop_s);
        ASSERT_GE(times.m_first_false_s, 0.0);
        EXPECT_LE(times.m_first_false_s, 0.1);
        // ... and stays false: the jitter at rest is not movement.
        EXPECT_LT(times.m_last_true_s, times.m_first_false_s);
    }
}

TEST(AngleTracker, IsMovingEndsWithinATenthOfASecondWhileTheCrankRocks) {
    for (const double jitter : {1.0, 5.0}) {
        SCOPED_TRACE(jitter);
        const MotionTimes times = run(stop_and_rock(90.0), SimulatedSensor(jitter));
        ASSERT_GE(times.m_first_false_s, 0.0);
        EXPECT_LE(times.m_first_false_s, 0.1);
        // The rocking moves 25 counts in a window at first, which is movement, slow movement:
        // rpm() does not average across the stop.
        EXPECT_LT(times.m_max_rpm_after_stop, 10.0);
        // Once it has died down (2 degrees, decaying with 0.4 s), the crank is still.
        EXPECT_LT(times.m_last_true_s, 1.0);
    }
}

TEST(AngleTracker, MoreMotionCountsIgnoreTheRocking) {
    const MotionTimes times = run(stop_and_rock(90.0), SimulatedSensor(5.0), 0.0, 40u);
    ASSERT_GE(times.m_first_false_s, 0.0);
    EXPECT_LE(times.m_first_false_s, 0.1);
    EXPECT_LT(times.m_last_true_s, times.m_first_false_s);
}

TEST(AngleTracker, IsMovingStartsWithinATenthOfASecond) {
    for (const double ramp_s : {0.0, 0.25}) {
        for (const double jitter : {1.0, 5.0}) {
            SCOPED_TRACE(testing::Message() << "ramp " << ramp_s << " s, jitter " << jitter);
            const MotionTimes times = run(start(90.0, ramp_s), SimulatedSensor(jitter));
            EXPECT_FALSE(times.m_moving_before);  // 2 s at rest with jitter
            ASSERT_GE(times.m_first_true_s, 0.0);
            EXPECT_LE(times.m_first_true_s, 0.1);
        }
    }
}

TEST(AngleTracker, SetMotionAppliesFromTheNextUpdate) {
    AngleTracker tracker;
    tracker.update(0, 0.000);
    tracker.update(20, 0.004);  // 20 counts in 4 ms: moving with the default 8 counts
    EXPECT_TRUE(tracker.is_moving());
    tracker.set_motion(0.06, 100);
    EXPECT_TRUE(tracker.is_moving());
    tracker.update(30, 0.008);
    EXPECT_FALSE(tracker.is_moving());
    EXPECT_EQ(tracker.settings().m_motion_counts, 100u);
    tracker.set_motion(0.0, 0);  // clamped
    EXPECT_GE(tracker.settings().m_motion_window_s, 1e-3);
    EXPECT_EQ(tracker.settings().m_motion_counts, 1u);
}

TEST(AngleTracker, ResetForgetsTheHistoryButKeepsTheCorrection) {
    AngleTracker tracker;
    const EccentricityCorrection correction = off_centre(5.0);
    tracker.set_correction(correction);
    tracker.update(100, 0.000);
    tracker.update(300, 0.004);
    tracker.begin_calibration();
    tracker.reset();
    EXPECT_FALSE(tracker.has_data());
    EXPECT_FALSE(tracker.is_moving());
    EXPECT_FALSE(tracker.calibrating());
    EXPECT_DOUBLE_EQ(tracker.correction().m_sin1, correction.m_sin1);
    tracker.update(4000, 1.0);
    EXPECT_EQ(tracker.counts(), 4000);  // no step from the angle before the reset
}

TEST(AngleTracker, TurnsRemovesTheCorrectionAtTheTrueAngle) {
    // A 20 degree first and a 3 degree second harmonic: 20 degrees is a contraction of 0.35
    // per fixed-point pass, so this needs the iteration to converge, not two passes.
    const EccentricityCorrection error{.m_sin1 = 0.042,
                                       .m_cos1 = 0.036,
                                       .m_sin2 = -0.0027,
                                       .m_cos2 = -0.0079};
    AngleTracker tracker(AngleTrackerSettings{.m_counts_per_turn = 1u << 20});
    tracker.set_correction(error);
    for (int i = 0; i < 64; ++i) {
        const double true_turns = i / 64.0 + 0.001;
        const double measured = true_turns + error.error_turns(true_turns);
        tracker.reset();
        tracker.update(static_cast<uint32_t>(std::lround(measured * (1u << 20))) % (1u << 20), 0.0);
        EXPECT_LT(fractional_distance(tracker.turns() - true_turns), 2e-6) << true_turns;
    }
}

TEST(AngleTracker, CalibrationRecoversAFirstAndSecondHarmonicError) {
    // A hand at about 60 rpm, uneven by +-15 % at 1.5 Hz, for 10 s, with a magnet error of
    // 20 degrees (first harmonic) and 3 degrees (second), +-1 count of jitter.
    const EccentricityCorrection error{.m_sin1 = 20.0 / 360.0 * std::cos(0.7),
                                       .m_cos1 = 20.0 / 360.0 * std::sin(0.7),
                                       .m_sin2 = 3.0 / 360.0 * std::cos(-1.9),
                                       .m_cos2 = 3.0 / 360.0 * std::sin(-1.9)};
    SimulatedSensor sensor(1.0, error);
    AngleTracker tracker;
    tracker.begin_calibration();
    EXPECT_TRUE(tracker.calibrating());
    double angle = 0.3;
    double t = 0.0;
    for (int i = 0; i < 2500; ++i) {  // 10 s
        t = i * k_tick_s;
        angle += (1.0 + 0.15 * std::sin(k_two_pi * 1.5 * t)) * k_tick_s;
        tracker.update(sensor.read(angle), t);
    }
    const std::optional<EccentricityCorrection> fitted = tracker.end_calibration();
    EXPECT_FALSE(tracker.calibrating());
    ASSERT_TRUE(fitted.has_value());
    constexpr double k_coefficient_tolerance = 3e-4;  // turns, 0.1 degree
    EXPECT_NEAR(fitted->m_sin1, error.m_sin1, k_coefficient_tolerance);
    EXPECT_NEAR(fitted->m_cos1, error.m_cos1, k_coefficient_tolerance);
    EXPECT_NEAR(fitted->m_sin2, error.m_sin2, k_coefficient_tolerance);
    EXPECT_NEAR(fitted->m_cos2, error.m_cos2, k_coefficient_tolerance);
    // Not applied by end_calibration().
    EXPECT_DOUBLE_EQ(tracker.correction().m_sin1, 0.0);

    // Playback at 90 rpm: without the correction turns() is off by up to 20 degrees, with it
    // within 0.002 turns of the truth.
    double worst_uncorrected = 0.0;
    double worst_corrected = 0.0;
    tracker.set_correction(*fitted);
    for (int i = 1; i <= 1500; ++i) {  // 6 s
        t += k_tick_s;
        angle += 1.5 * k_tick_s;
        tracker.update(sensor.read(angle), t);
        worst_corrected = std::max(worst_corrected, fractional_distance(tracker.turns() - angle));
        worst_uncorrected = std::max(
            worst_uncorrected,
            fractional_distance(static_cast<double>(tracker.counts()) / k_per_turn - angle));
    }
    EXPECT_GT(worst_uncorrected, 0.05);
    EXPECT_LT(worst_corrected, 0.002);
}

TEST(AngleTracker, CalibrationNeedsThreeTurns) {
    AngleTracker tracker;
    SimulatedSensor sensor(1.0, off_centre(10.0));
    tracker.begin_calibration();
    for (int i = 0; i < 500; ++i) {  // 2 s
        const double t = i * k_tick_s;
        tracker.update(sensor.read(1.4 * t), t);
    }
    EXPECT_FALSE(tracker.end_calibration().has_value());  // 2.8 turns
    EXPECT_FALSE(tracker.calibrating());
}

TEST(AngleTracker, EndCalibrationWithoutBeginGivesNothing) {
    AngleTracker tracker;
    SimulatedSensor sensor;
    for (int i = 0; i < 2500; ++i) {  // 10 turns
        const double t = i * k_tick_s;
        tracker.update(sensor.read(t), t);
    }
    EXPECT_FALSE(tracker.end_calibration().has_value());
}

TEST(AngleTracker, CalibrationStopsRecordingWhenFull) {
    AngleTracker tracker(AngleTrackerSettings{.m_calibration_capacity = 1000});
    SimulatedSensor sensor(1.0, off_centre(10.0));
    tracker.begin_calibration();
    // 4 s of data fit (1000 updates, 4 turns); the 6 s after them are not recorded.
    for (int i = 0; i < 2500; ++i) {
        const double t = i * k_tick_s;
        tracker.update(sensor.read(t), t);
    }
    const std::optional<EccentricityCorrection> fitted = tracker.end_calibration();
    ASSERT_TRUE(fitted.has_value());
    EXPECT_NEAR(std::hypot(fitted->m_sin1, fitted->m_cos1), 10.0 / 360.0, 1e-3);
}

namespace {

/// 10 s of a hand at about 60 rpm, uneven by ±15 % at 1.5 Hz, through a sensor with @p error.
std::optional<EccentricityCorrection> calibrate(const EccentricityCorrection& error,
                                                double jitter_counts = 1.0) {
    SimulatedSensor sensor(jitter_counts, error);
    AngleTracker tracker;
    tracker.begin_calibration();
    double angle = 0.3;
    for (int i = 0; i < 2500; ++i) {
        const double t = i * k_tick_s;
        angle += (1.0 + 0.15 * std::sin(k_two_pi * 1.5 * t)) * k_tick_s;
        tracker.update(sensor.read(angle), t);
    }
    return tracker.end_calibration();
}

}  // namespace

TEST(AngleTracker, RpmBelowTwentyIsTheAverageOverTheWindow) {
    // Below 20 rpm a full turn takes longer than rpm_window_s (3 s): the average over the
    // window, not over a turn.
    for (const double rpm : {10.0, 15.0}) {
        SCOPED_TRACE(rpm);
        EXPECT_LT(worst_rpm_error(rpm, SimulatedSensor(1.0), 8.0, 3.5), 0.01);
    }
}

TEST(AngleTracker, RpmJustAfterAStartAveragesSinceTheStart) {
    AngleTracker tracker;
    SimulatedSensor sensor(1.0);
    const Profile crank = start(30.0, 0.0);
    double rpm_after_20_ms = 0.0;
    double worst_after_100_ms = 0.0;
    for (int i = 0; i < 750; ++i) {  // 2 s at rest, then 1 s at 30 rpm
        const double t = -2.0 + i * k_tick_s;
        tracker.update(sensor.read(0.2 + crank(t)), 10.0 + t);
        if (std::abs(t - 0.02) < 1e-9) { rpm_after_20_ms = tracker.rpm(); }
        if (t >= 0.1) {
            worst_after_100_ms = std::max(worst_after_100_ms, std::abs(tracker.rpm() / 30.0 - 1.0));
        }
    }
    // Within the first motion window the average spans the whole window (60 ms), a third of
    // which is motion: about 10 rpm, not the jump of the dead band's first step.
    EXPECT_NEAR(rpm_after_20_ms, 10.0, 2.0);
    // From then on it averages over the motion since the start, long before a full turn (2 s).
    EXPECT_LT(worst_after_100_ms, 0.02);
}

TEST(AngleTracker, CalibrationRecoversALargeError) {
    // 43 degrees: the rounds alternate around the result and need their half steps to settle.
    const std::optional<EccentricityCorrection> fitted = calibrate(off_centre(0.12 * 360.0));
    ASSERT_TRUE(fitted.has_value());
    EXPECT_NEAR(std::hypot(fitted->m_sin1, fitted->m_cos1), 0.12, 1e-3);
}

TEST(AngleTracker, CalibrationRejectsAnErrorTooLargeToRemove) {
    // 72 degrees (slope bound 1.26): the measured angle runs backwards for part of the turn.
    EXPECT_FALSE(calibrate(off_centre(0.2 * 360.0)).has_value());
    // A first harmonic of 0.10 turns and a second of 0.025: slope bound 0.94.
    const EccentricityCorrection error{.m_sin1 = 0.10 * std::cos(0.7),
                                       .m_cos1 = 0.10 * std::sin(0.7),
                                       .m_sin2 = 0.025 * std::cos(-1.9),
                                       .m_cos2 = 0.025 * std::sin(-1.9)};
    EXPECT_GE(error.max_slope(), 0.9);
    EXPECT_FALSE(calibrate(error).has_value());
}

TEST(AngleTracker, CalibrationRejectsASingularFit) {
    // Steps of exactly half a turn: every update lands on 0 or 180 degrees, so sin θ and
    // sin 2θ are zero and cos 2θ is the constant: three turns and more, but no fit.
    AngleTracker tracker;
    tracker.begin_calibration();
    for (int i = 0; i < 40; ++i) {
        tracker.update(static_cast<uint32_t>((i % 2) * 2048), i * k_tick_s);
    }
    EXPECT_GE(static_cast<double>(tracker.counts()) / k_per_turn, 3.0);
    EXPECT_FALSE(tracker.end_calibration().has_value());
}

TEST(AngleTracker, MaxSlopeBoundsTheErrorsSlope) {
    const EccentricityCorrection error{.m_sin1 = 0.03,
                                       .m_cos1 = -0.04,
                                       .m_sin2 = 0.006,
                                       .m_cos2 = 0.008};
    EXPECT_NEAR(error.max_slope(), k_two_pi * (0.05 + 2.0 * 0.01), 1e-12);
    double steepest = 0.0;
    for (int i = 0; i < 4096; ++i) {
        const double a = i / 4096.0;
        const double slope = (error.error_turns(a + 1e-6) - error.error_turns(a - 1e-6)) / 2e-6;
        steepest = std::max(steepest, std::abs(slope));
    }
    EXPECT_LE(steepest, error.max_slope() + 1e-6);
    EXPECT_DOUBLE_EQ(EccentricityCorrection{}.max_slope(), 0.0);
}
