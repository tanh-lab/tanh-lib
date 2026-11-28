#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// Sizes and thresholds of an AngleTracker.
struct AngleTrackerSettings {
    uint32_t m_counts_per_turn{4096};  ///< raw counts of one turn (AS5600: 4096)
    /// rpm() averages over one full turn, at most this far back.
    double m_rpm_window_s{3.0};
    /// is_moving(): within this window ...
    double m_motion_window_s{0.06};
    /// ... at least this many counts of movement. Jitter of less than ± this many counts at
    /// rest is not movement (see AngleTracker::is_moving()).
    uint32_t m_motion_counts{8};
    size_t m_history_capacity{4096};  ///< fixed ring of updates, allocated in the constructor
    /// Updates kept by one calibration (20000: 80 s at 4 ms), allocated in the constructor.
    size_t m_calibration_capacity{20000};
};

/// The once- and twice-per-turn error of a magnetic angle sensor whose magnet is not centred
/// on its axis, in turns, as a function of the true angle: with θ = 2π · true turns,
///
///     measured − true = s1 sin θ + c1 cos θ + s2 sin 2θ + c2 cos 2θ.
///
/// AngleTracker::end_calibration() measures it, AngleTracker::set_correction() applies it.
struct EccentricityCorrection {
    double m_sin1{0.0};  ///< s1: sin θ, in turns
    double m_cos1{0.0};  ///< c1: cos θ, in turns
    double m_sin2{0.0};  ///< s2: sin 2θ, in turns
    double m_cos2{0.0};  ///< c2: cos 2θ, in turns

    /// The error, in turns, at @p true_turns.
    [[nodiscard]] double error_turns(double true_turns) const noexcept {
        const double theta = 2.0 * std::numbers::pi * true_turns;
        return m_sin1 * std::sin(theta) + m_cos1 * std::cos(theta) +
               m_sin2 * std::sin(2.0 * theta) + m_cos2 * std::cos(2.0 * theta);
    }

    /// An upper bound of the error's slope, |d error / d true turns|: 2π (|h1| + 2 |h2|), with
    /// h1 and h2 the amplitudes of the two harmonics. Below 1 the measured angle rises with
    /// the true one and turns() can remove the error; AngleTracker::end_calibration() accepts
    /// nothing from 0.9 on.
    [[nodiscard]] double max_slope() const noexcept {
        return 2.0 * std::numbers::pi *
               (std::hypot(m_sin1, m_cos1) + 2.0 * std::hypot(m_sin2, m_cos2));
    }
};

/// Turns a stream of raw sensor angles into position, motion and speed. Pure: no device, no
/// clock; the caller passes each raw angle with its time (seconds, any monotonic origin).
///
/// - counts(): the raw angle unwrapped across 0 / counts_per_turn − 1 (the shorter way round),
///   starting at the first raw angle; + is the sensor's positive direction.
/// - turns(): counts() in turns with the EccentricityCorrection removed; the position to
///   drive a play head with.
/// - is_moving(): a stop is seen within the motion window (60 ms by default), not after a
///   long still period.
/// - rpm(): speed averaged over one full turn, which cancels an off-centre magnet's error;
///   for display and for following a speed rather than a position.
///
/// Calibration: begin_calibration(), crank steadily in one direction for about 10 s (at
/// least 3 turns), end_calibration(), set_correction() with the result.
///
/// All memory is allocated in the constructor; update() and the queries allocate nothing and
/// take no lock. Not thread-safe: one thread updates and queries (a control loop).
class TANH_API AngleTracker {
public:
    /// Allocates the history and calibration memory. A counts_per_turn below 2 is taken as 2,
    /// a history_capacity below 2 as 2; the motion settings are clamped as in set_motion().
    explicit AngleTracker(const AngleTrackerSettings& settings = {});

    /// Adds a raw angle (taken modulo counts_per_turn) read at @p time_s. The step from the
    /// previous angle is taken the shorter way round, so the sensor must be read faster than
    /// half a turn per update (at 4 ms, up to 7500 rpm).
    void update(uint32_t raw, double time_s);

    /// Forgets every update and abandons a running calibration; keeps the settings and the
    /// correction. The next update() starts counts() again at its raw angle.
    void reset();

    /// Live tuning of is_moving(); takes effect at the next update(). @p window_s is at least
    /// 1 ms, @p counts at least 1.
    void set_motion(double window_s, uint32_t counts);

    /// The correction turns() removes; zero by default.
    void set_correction(const EccentricityCorrection& correction);
    /// The correction set last (zero until set_correction()).
    [[nodiscard]] const EccentricityCorrection& correction() const { return m_correction; }

    /// The settings in use: the constructor's (clamped to valid values), with the motion
    /// window and counts of the last set_motion().
    [[nodiscard]] const AngleTrackerSettings& settings() const { return m_settings; }

    /// True after the first update() (since construction or reset()).
    [[nodiscard]] bool has_data() const { return m_has_data; }

    /// The last raw angle, 0 .. counts_per_turn − 1.
    [[nodiscard]] uint32_t raw() const { return m_raw; }

    /// Unwrapped raw counts, + = forward.
    [[nodiscard]] int64_t counts() const { return m_counts; }

    /// Unwrapped and corrected position in turns, + = forward: counts() / counts_per_turn minus
    /// the correction's error at the corrected angle (a fixed-point iteration to 1e-9 turns).
    [[nodiscard]] double turns() const;

    /// Signed speed in turns per minute, averaged over the last full turn within
    /// rpm_window_s and not across a stop (less than a full turn since the last stop: over
    /// the motion since then, at least one motion window). 0 while is_moving() is false.
    [[nodiscard]] double rpm() const;

    /// True while the crank moves: over the last motion_window_s, the centre of a dead band
    /// around the raw counts moved by at least motion_counts. The band is ±motion_counts / 2
    /// wide and moves only when the counts push its edge, so jitter of less than
    /// ±motion_counts at rest is not movement. Either direction counts. A stop is seen within
    /// one window.
    [[nodiscard]] bool is_moving() const { return m_moving; }

    /// Starts recording (time, measured turns) on every update(), discarding an earlier
    /// recording. Crank steadily in one direction for about 10 s (at least 3 turns); the
    /// recording stops when calibration_capacity updates are kept.
    void begin_calibration();

    /// True between begin_calibration() and end_calibration() (or reset()).
    [[nodiscard]] bool calibrating() const { return m_calibrating; }

    /// Ends the recording and fits the once- and twice-per-turn error: measured turns against
    /// a cubic in time (the hand's slow speed changes) plus the four harmonics of the
    /// corrected angle, by linear least squares, in rounds starting from the measured angle,
    /// each taking half a step towards its fit. Errors of up to about 45 degrees are fitted.
    /// nullopt with fewer than 3 turns of data, when not calibrating, when the fit is singular
    /// (angles that do not cover the turn), when the rounds do not settle, and when the
    /// result's max_slope() is 0.9 or more. Takes milliseconds for 10 s of data, up to some
    /// hundred for a full recording. Does not apply the result: call set_correction().
    std::optional<EccentricityCorrection> end_calibration();

private:
    struct HistoryEntry {
        double m_time_s;
        int64_t m_counts;
        double m_band_centre;  ///< the dead band's centre, what is_moving() measures
    };
    struct CalibrationEntry {
        double m_time_s;
        double m_turns;  ///< measured, uncorrected
    };

    [[nodiscard]] const HistoryEntry& history_from_newest(size_t age) const;
    [[nodiscard]] double band_centre_at(double time_s) const;
    [[nodiscard]] static double corrected_turns(double measured_turns,
                                                const EccentricityCorrection& correction);

    AngleTrackerSettings m_settings;
    EccentricityCorrection m_correction;

    std::vector<HistoryEntry> m_history;
    size_t m_history_next{0};
    size_t m_history_size{0};

    std::vector<CalibrationEntry> m_calibration;
    size_t m_calibration_size{0};
    bool m_calibrating{false};

    bool m_has_data{false};
    uint32_t m_raw{0};
    int64_t m_counts{0};
    double m_band_centre{0.0};
    bool m_moving{false};
    double m_rest_time_s{0.0};  ///< the last update at which is_moving() was false
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
