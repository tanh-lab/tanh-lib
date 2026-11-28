#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/AngleTracker.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

namespace {

constexpr double k_two_pi = 2.0 * std::numbers::pi;

// turns(): the fixed-point iteration true = measured - error(true) contracts by the error's
// slope, 2 pi (|h1| + 2 |h2|): 0.35 per pass for a 20 degree first harmonic.
constexpr int k_max_correction_passes = 32;
constexpr double k_correction_tolerance_turns = 1e-9;

// end_calibration(): [1, u, u^2, u^3, sin, cos, sin 2, cos 2].
constexpr size_t k_fit_parameters = 8;
constexpr int k_max_fit_rounds = 24;
constexpr double k_fit_step = 0.5;
constexpr double k_fit_tolerance_turns = 1e-9;
// The last round's change at most: a fit that still moves by more has not settled.
constexpr double k_fit_settled_turns = 1e-5;
constexpr double k_min_calibration_turns = 3.0;
// A correction whose slope reaches 1 makes measured(true) non-monotonic: no inverse.
constexpr double k_max_error_slope = 0.9;

using FitRow = std::array<double, k_fit_parameters>;
using NormalEquations = std::array<std::array<double, k_fit_parameters + 1>, k_fit_parameters>;

/// Gaussian elimination with partial pivoting on the augmented normal equations.
std::optional<FitRow> solve(NormalEquations& a) {
    double largest_diagonal = 0.0;
    for (size_t i = 0; i < k_fit_parameters; ++i) {
        largest_diagonal = std::max(largest_diagonal, std::abs(a[i][i]));
    }
    const double singular = 1e-12 * largest_diagonal;
    for (size_t col = 0; col < k_fit_parameters; ++col) {
        size_t pivot = col;
        for (size_t row = col + 1; row < k_fit_parameters; ++row) {
            if (std::abs(a[row][col]) > std::abs(a[pivot][col])) { pivot = row; }
        }
        if (!(std::abs(a[pivot][col]) > singular)) { return std::nullopt; }
        std::swap(a[col], a[pivot]);
        for (size_t row = col + 1; row < k_fit_parameters; ++row) {
            const double factor = a[row][col] / a[col][col];
            for (size_t j = col; j <= k_fit_parameters; ++j) { a[row][j] -= factor * a[col][j]; }
        }
    }
    FitRow x{};
    for (size_t i = k_fit_parameters; i-- > 0;) {
        double sum = a[i][k_fit_parameters];
        for (size_t j = i + 1; j < k_fit_parameters; ++j) { sum -= a[i][j] * x[j]; }
        x[i] = sum / a[i][i];
    }
    return x;
}

double largest_difference(const EccentricityCorrection& a, const EccentricityCorrection& b) {
    return std::max({std::abs(a.m_sin1 - b.m_sin1),
                     std::abs(a.m_cos1 - b.m_cos1),
                     std::abs(a.m_sin2 - b.m_sin2),
                     std::abs(a.m_cos2 - b.m_cos2)});
}

}  // namespace

AngleTracker::AngleTracker(const AngleTrackerSettings& settings) : m_settings(settings) {
    m_settings.m_counts_per_turn = std::max<uint32_t>(m_settings.m_counts_per_turn, 2);
    m_settings.m_history_capacity = std::max<size_t>(m_settings.m_history_capacity, 2);
    set_motion(m_settings.m_motion_window_s, m_settings.m_motion_counts);
    m_history.resize(m_settings.m_history_capacity);
    m_calibration.resize(m_settings.m_calibration_capacity);
}

void AngleTracker::update(uint32_t raw, double time_s) {
    const auto per_turn = static_cast<int64_t>(m_settings.m_counts_per_turn);
    raw %= m_settings.m_counts_per_turn;

    if (!m_has_data) {
        m_counts = raw;
        m_band_centre = static_cast<double>(m_counts);
        m_has_data = true;
    } else {
        // The shorter way round: a step in (-per_turn / 2, per_turn / 2].
        int64_t step = static_cast<int64_t>(raw) - static_cast<int64_t>(m_raw);
        if (2 * step > per_turn) {
            step -= per_turn;
        } else if (2 * step <= -per_turn) {
            step += per_turn;
        }
        m_counts += step;

        // A dead band of +-motion_counts / 2 around the counts: its centre moves only when the
        // counts push the band's edge, so jitter at rest moves it by no more than the jitter's
        // excess over the band.
        const double half_band = 0.5 * static_cast<double>(m_settings.m_motion_counts);
        const auto counts = static_cast<double>(m_counts);
        if (counts > m_band_centre + half_band) {
            m_band_centre = counts - half_band;
        } else if (counts < m_band_centre - half_band) {
            m_band_centre = counts + half_band;
        }
    }
    m_raw = raw;

    m_history[m_history_next] =
        HistoryEntry{.m_time_s = time_s, .m_counts = m_counts, .m_band_centre = m_band_centre};
    m_history_next = (m_history_next + 1) % m_history.size();
    m_history_size = std::min(m_history_size + 1, m_history.size());

    const double moved =
        std::abs(m_band_centre - band_centre_at(time_s - m_settings.m_motion_window_s));
    m_moving = moved >= static_cast<double>(m_settings.m_motion_counts);
    if (!m_moving) { m_rest_time_s = time_s; }

    if (m_calibrating && m_calibration_size < m_calibration.size()) {
        m_calibration[m_calibration_size++] = CalibrationEntry{
            .m_time_s = time_s,
            .m_turns = static_cast<double>(m_counts) / static_cast<double>(per_turn)};
    }
}

void AngleTracker::reset() {
    m_history_next = 0;
    m_history_size = 0;
    m_calibration_size = 0;
    m_calibrating = false;
    m_has_data = false;
    m_raw = 0;
    m_counts = 0;
    m_band_centre = 0.0;
    m_moving = false;
    m_rest_time_s = 0.0;
}

void AngleTracker::set_motion(double window_s, uint32_t counts) {
    m_settings.m_motion_window_s = std::max(window_s, 1e-3);
    m_settings.m_motion_counts = std::max<uint32_t>(counts, 1);
}

void AngleTracker::set_correction(const EccentricityCorrection& correction) {
    m_correction = correction;
}

double AngleTracker::turns() const {
    if (!m_has_data) { return 0.0; }
    const double measured =
        static_cast<double>(m_counts) / static_cast<double>(m_settings.m_counts_per_turn);
    return corrected_turns(measured, m_correction);
}

double AngleTracker::rpm() const {
    if (!m_moving || m_history_size < 2) { return 0.0; }
    const auto per_turn = static_cast<int64_t>(m_settings.m_counts_per_turn);
    const HistoryEntry& newest = history_from_newest(0);
    // Not across a stop, but over at least one motion window: just after a start, a span of a
    // few updates would turn the dead band's step into a speed.
    const double since_rest_s =
        std::min(m_rest_time_s, newest.m_time_s - m_settings.m_motion_window_s);
    const double earliest_s = std::max(newest.m_time_s - m_settings.m_rpm_window_s, since_rest_s);

    const HistoryEntry* oldest_used = &newest;
    for (size_t age = 1; age < m_history_size; ++age) {
        const HistoryEntry& older = history_from_newest(age);
        if (older.m_time_s < earliest_s) { break; }
        const int64_t travelled = newest.m_counts - older.m_counts;
        if (std::abs(travelled) >= per_turn) {
            // One full turn lies between `older` and the update after it: interpolate the time
            // at which the crank was exactly one turn back. A full turn cancels the
            // once- and twice-per-turn error of an off-centre magnet.
            const HistoryEntry& newer = history_from_newest(age - 1);
            const auto newer_travel =
                static_cast<double>(std::abs(newest.m_counts - newer.m_counts));
            const double fraction = (static_cast<double>(per_turn) - newer_travel) /
                                    (static_cast<double>(std::abs(travelled)) - newer_travel);
            const double turn_start_s =
                newer.m_time_s - fraction * (newer.m_time_s - older.m_time_s);
            const double turn_duration_s = newest.m_time_s - turn_start_s;
            if (turn_duration_s <= 0.0) { return 0.0; }
            return (travelled > 0 ? 60.0 : -60.0) / turn_duration_s;
        }
        oldest_used = &older;
    }

    // Less than a full turn since the last stop (or within the window): the average over it.
    const double span_s = newest.m_time_s - oldest_used->m_time_s;
    if (span_s <= 0.0) { return 0.0; }
    const auto travelled = static_cast<double>(newest.m_counts - oldest_used->m_counts);
    return travelled / static_cast<double>(per_turn) / span_s * 60.0;
}

void AngleTracker::begin_calibration() {
    m_calibration_size = 0;
    m_calibrating = !m_calibration.empty();
}

std::optional<EccentricityCorrection> AngleTracker::end_calibration() {
    if (!m_calibrating) { return std::nullopt; }
    m_calibrating = false;
    const size_t count = m_calibration_size;
    if (count < 2 * k_fit_parameters) { return std::nullopt; }

    double first_s = m_calibration[0].m_time_s;
    double last_s = first_s;
    double lowest = m_calibration[0].m_turns;
    double highest = lowest;
    for (size_t i = 1; i < count; ++i) {
        first_s = std::min(first_s, m_calibration[i].m_time_s);
        last_s = std::max(last_s, m_calibration[i].m_time_s);
        lowest = std::min(lowest, m_calibration[i].m_turns);
        highest = std::max(highest, m_calibration[i].m_turns);
    }
    if (highest - lowest < k_min_calibration_turns || !(last_s > first_s)) { return std::nullopt; }

    // u: time normalised to [-1, 1], which keeps the cubic's columns well conditioned.
    const double middle_s = 0.5 * (first_s + last_s);
    const double half_span_s = 0.5 * (last_s - first_s);
    const double reference = m_calibration[0].m_turns;

    // The error is a function of the true angle, which the fit does not know: the first round
    // takes the measured angle, every further round the angle corrected by the previous
    // round's estimate, until the estimate settles.
    EccentricityCorrection estimate{};
    double change = 0.0;
    for (int round = 0; round < k_max_fit_rounds; ++round) {
        NormalEquations normal{};
        for (size_t i = 0; i < count; ++i) {
            const CalibrationEntry& entry = m_calibration[i];
            const double u = (entry.m_time_s - middle_s) / half_span_s;
            const double theta = k_two_pi * corrected_turns(entry.m_turns, estimate);
            const FitRow row{1.0,
                             u,
                             u * u,
                             u * u * u,
                             std::sin(theta),
                             std::cos(theta),
                             std::sin(2.0 * theta),
                             std::cos(2.0 * theta)};
            const double y = entry.m_turns - reference;
            for (size_t r = 0; r < k_fit_parameters; ++r) {
                for (size_t c = 0; c <= r; ++c) { normal[r][c] += row[r] * row[c]; }
                normal[r][k_fit_parameters] += row[r] * y;
            }
        }
        for (size_t r = 0; r < k_fit_parameters; ++r) {
            for (size_t c = r + 1; c < k_fit_parameters; ++c) { normal[r][c] = normal[c][r]; }
        }
        const std::optional<FitRow> solution = solve(normal);
        if (!solution) { return std::nullopt; }
        const EccentricityCorrection next{.m_sin1 = (*solution)[4],
                                          .m_cos1 = (*solution)[5],
                                          .m_sin2 = (*solution)[6],
                                          .m_cos2 = (*solution)[7]};
        change = largest_difference(next, estimate);
        // Half a step: the full step over-corrects (the rounds alternate around the result),
        // and from about 0.12 turns of error on the swings would grow instead of dying out.
        estimate.m_sin1 += k_fit_step * (next.m_sin1 - estimate.m_sin1);
        estimate.m_cos1 += k_fit_step * (next.m_cos1 - estimate.m_cos1);
        estimate.m_sin2 += k_fit_step * (next.m_sin2 - estimate.m_sin2);
        estimate.m_cos2 += k_fit_step * (next.m_cos2 - estimate.m_cos2);
        if (change < k_fit_tolerance_turns) { break; }
    }

    // An error too large to fit (beyond about 45 degrees) keeps the rounds from settling.
    if (!(change < k_fit_settled_turns)) { return std::nullopt; }
    if (!(estimate.max_slope() < k_max_error_slope)) { return std::nullopt; }
    return estimate;
}

const AngleTracker::HistoryEntry& AngleTracker::history_from_newest(size_t age) const {
    const size_t capacity = m_history.size();
    return m_history[(m_history_next + capacity - 1 - age) % capacity];
}

double AngleTracker::band_centre_at(double time_s) const {
    for (size_t age = 1; age < m_history_size; ++age) {
        const HistoryEntry& older = history_from_newest(age);
        if (older.m_time_s <= time_s) {
            const HistoryEntry& newer = history_from_newest(age - 1);
            const double span_s = newer.m_time_s - older.m_time_s;
            if (span_s <= 0.0) { return older.m_band_centre; }
            const double fraction = (time_s - older.m_time_s) / span_s;
            return older.m_band_centre + fraction * (newer.m_band_centre - older.m_band_centre);
        }
    }
    // The window reaches back before the first update: measure from there.
    return history_from_newest(m_history_size - 1).m_band_centre;
}

double AngleTracker::corrected_turns(double measured_turns,
                                     const EccentricityCorrection& correction) {
    // true = measured - error(true), from true = measured on.
    double corrected = measured_turns;
    for (int pass = 0; pass < k_max_correction_passes; ++pass) {
        const double next = measured_turns - correction.error_turns(corrected);
        const bool settled = std::abs(next - corrected) < k_correction_tolerance_turns;
        corrected = next;
        if (settled) { break; }
    }
    return corrected;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
