#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/VarispeedSettings.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/// What a VarispeedFollower follows.
enum class VarispeedMode {
    Position,  ///< follow a target position (critically damped second-order follower)
    Speed,     ///< follow a target speed (one-pole smoother)
};

/**
 * @brief Moves a position (frames, unwrapped, signed) one frame at a time
 * towards a target.
 *
 * The motion behind VarispeedHead and VarispeedWriter. Time is counted in
 * frames: the speed is in frames per frame (1 = original speed, 0 = still,
 * < 0 = backwards).
 *
 * @par Position mode
 * `x'' = w^2 (target - x) - 2 w x'` with `w = 2 pi follow_hz`, integrated
 * once per frame with semi-implicit Euler (speed first, then position). The
 * target may arrive at control rate (every few milliseconds, e.g. a crank's
 * angle); the follower turns its steps into a smooth motion. The discrete
 * system is slightly overdamped, so a step in the target never overshoots.
 * A target that stops moving brings the head to rest within about
 * `4.7 / w` seconds (0.094 s at 8 Hz) from speed 1.
 *
 * @par Speed mode
 * A one-pole smoother towards the target speed with the time constant
 * `speed_smoothing_ms` (0 = the target speed at once).
 *
 * @par Switching modes
 * Position and speed are kept, so the motion does not jump. Entering Speed
 * mode keeps the current speed as the target speed; entering Position mode
 * aims at where the head comes to rest without turning back
 * (`position + 2 speed / w`). Set the new target after set_mode(). Targets
 * are positions of the head, so a caller that switches from Speed to Position
 * rebases its own position source on position() first.
 *
 * @par Limits
 * |speed| never exceeds the `max_speed` given to prepare(); a target speed
 * beyond it is clamped. A head that comes to rest stops exactly, so its speed
 * (and a gain taken from it) never decays into subnormal numbers: in Position
 * mode, once |speed| < k_rest_speed and the target is closer than
 * k_rest_distance, the position lands on the target and the speed is 0; in
 * Speed mode a speed within k_rest_speed of the target becomes the target.
 * Reset and target positions are clamped to +-k_max_position; non-finite
 * targets and settings are ignored.
 *
 * @par Real-Time Safety
 * Header-only and allocation free. prepare() may throw (bad settings);
 * every other member is real-time safe. Call the
 * setters from the thread that calls step().
 */
class VarispeedFollower {
public:
    /// Largest |position| reset() and the targets accept (2^52 frames: whole
    /// frames are still exact there).
    static constexpr double k_max_position = 4503599627370496.0;
    /// A speed this close to its target (0 in Position mode) is the target.
    static constexpr double k_rest_speed = 1e-9;
    /// A head at rest this close to its target position lands on it (frames).
    static constexpr double k_rest_distance = 1e-6;

    VarispeedFollower() {
        update_follow_coefficients();
        update_speed_coefficient();
    }

    /// Sets the time base and the speed limit, and resets to position 0.
    /// Throws std::invalid_argument for a sample rate below
    /// k_varispeed_min_sample_rate or a max speed outside
    /// (0, k_varispeed_max_speed], as validate_varispeed_settings() does.
    void prepare(double sample_rate, double max_speed) {
        validate_varispeed_settings(sample_rate, VarispeedSettings{.m_max_speed = max_speed});
        m_sample_rate = sample_rate;
        m_max_speed = max_speed;
        update_follow_coefficients();
        update_speed_coefficient();
        reset(0.0);
    }

    /// Still, at `position` (a non-finite one counts as 0, clamped to
    /// +-k_max_position); target position = `position`, target speed 0.
    void reset(double position = 0.0) {
        position = std::isfinite(position) ? clamp_position(position) : 0.0;
        m_position = position;
        m_speed = 0.0;
        m_target_position = position;
        m_target_speed = 0.0;
    }

    /// Move the coordinate origin while retaining the current velocity and
    /// distance to the target, e.g. when a reversed playback window moves.
    void rebase(double position) noexcept {
        if (!std::isfinite(position)) { return; }
        position = clamp_position(position);
        m_target_position = clamp_position(position + (m_target_position - m_position));
        m_position = position;
    }

    /// Selects what step() follows. See the class notes for what a switch keeps.
    void set_mode(VarispeedMode mode) {
        if (mode == m_mode) { return; }
        m_mode = mode;
        if (mode == VarispeedMode::Speed) {
            m_target_speed = m_speed;
        } else {
            m_target_position = clamp_position(m_position + m_speed * m_damping / m_stiffness);
        }
    }

    /// Target position in frames (unwrapped, clamped to +-k_max_position).
    /// Position mode. A non-finite value is ignored.
    void set_target_position(double frames) {
        if (std::isfinite(frames)) { m_target_position = clamp_position(frames); }
    }

    /// Target speed in frames per frame (1 = original, < 0 backwards). Speed
    /// mode. A non-finite value is ignored.
    void set_target_speed(double frames_per_frame) {
        if (!std::isfinite(frames_per_frame)) { return; }
        m_target_speed = std::clamp(frames_per_frame, -m_max_speed, m_max_speed);
    }

    /// Natural frequency of the position follower in Hz (default 8). Kept
    /// within [0.01 Hz, sample_rate / 32], where the per-frame integration
    /// stays overdamped. A non-finite value is ignored.
    void set_follow_hz(double hz) {
        if (!std::isfinite(hz)) { return; }
        m_follow_hz = hz;
        update_follow_coefficients();
    }

    /// Time constant of the speed smoother in ms (default 20; <= 0 = none). A
    /// non-finite value is ignored.
    void set_speed_smoothing_ms(double ms) {
        if (!std::isfinite(ms)) { return; }
        m_speed_smoothing_ms = ms;
        update_speed_coefficient();
    }

    /// Advances one frame; returns the new position. |speed| is clamped to max_speed.
    double step() noexcept TANH_NONBLOCKING_FUNCTION {
        if (m_mode == VarispeedMode::Position) {
            double const error = m_target_position - m_position;
            m_speed += m_stiffness * error - m_damping * m_speed;
            m_speed = std::clamp(m_speed, -m_max_speed, m_max_speed);
            if (std::abs(m_speed) < k_rest_speed && std::abs(error) < k_rest_distance) {
                m_speed = 0.0;  // at rest: on the target exactly, nothing left to decay
                m_position = m_target_position;
                return m_position;
            }
        } else {
            m_speed += (m_target_speed - m_speed) * m_speed_coefficient;
            if (std::abs(m_target_speed - m_speed) < k_rest_speed) { m_speed = m_target_speed; }
            m_speed = std::clamp(m_speed, -m_max_speed, m_max_speed);
        }
        m_position += m_speed;
        return m_position;
    }

    /// Current position in frames (unwrapped, signed).
    [[nodiscard]] double position() const noexcept TANH_NONBLOCKING_FUNCTION { return m_position; }

    /// Current speed in frames per frame: the step the last step() made.
    [[nodiscard]] double speed() const noexcept TANH_NONBLOCKING_FUNCTION { return m_speed; }

    /// Current mode.
    [[nodiscard]] VarispeedMode mode() const noexcept TANH_NONBLOCKING_FUNCTION { return m_mode; }

private:
    static constexpr double k_default_sample_rate = 48000.0;
    static constexpr double k_min_follow_hz = 0.01;
    static constexpr double k_max_follow_fraction = 1.0 / 32.0;  // of the sample rate

    static double clamp_position(double frames) noexcept {
        return std::clamp(frames, -k_max_position, k_max_position);
    }

    void update_follow_coefficients() {
        double const highest = std::max(k_min_follow_hz, m_sample_rate * k_max_follow_fraction);
        double const hz = std::clamp(m_follow_hz, k_min_follow_hz, highest);
        double const w = 2.0 * std::numbers::pi * hz / m_sample_rate;  // radians per frame
        m_stiffness = w * w;
        m_damping = 2.0 * w;
    }

    void update_speed_coefficient() {
        double const frames = m_speed_smoothing_ms * 0.001 * m_sample_rate;
        m_speed_coefficient = frames > 0.0 ? 1.0 - std::exp(-1.0 / frames) : 1.0;
    }

    // Settings
    double m_sample_rate{k_default_sample_rate};
    double m_max_speed{8.0};
    double m_follow_hz{8.0};
    double m_speed_smoothing_ms{20.0};
    VarispeedMode m_mode{VarispeedMode::Position};

    // Coefficients, per frame
    double m_stiffness{0.0};
    double m_damping{0.0};
    double m_speed_coefficient{1.0};

    // State
    double m_position{0.0};
    double m_speed{0.0};
    double m_target_position{0.0};
    double m_target_speed{0.0};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
