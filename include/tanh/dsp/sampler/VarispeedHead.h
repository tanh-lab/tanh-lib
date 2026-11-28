#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/VarispeedFollower.h>
#include <tanh/dsp/sampler/VarispeedSettings.h>
#include <tanh/dsp/sampler/detail/SincKernel.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/**
 * @class VarispeedHead
 * @brief A band-limited play head whose speed is any real number: it slows
 * to a stop, runs through zero and backwards, and does not alias when fast.
 *
 * The head's motion comes from a VarispeedFollower: in Position mode it
 * follows a target position (e.g. a hand crank's angle, sent at control
 * rate) through a critically damped follower; in Speed mode it follows a
 * target speed through a one-pole smoother.
 *
 * @par Interpolation
 * Every frame is read with a windowed sinc (Kaiser) of `2 * m_zero_crossings`
 * taps at |speed| <= 1, with the cutoff at the source's Nyquist frequency.
 * Faster, the cutoff drops below the folding frequency `1 / |speed|`: to
 * `0.85 / |speed|` of Nyquist from speed 1.25 on, ramping in linearly from
 * speed 1 (see detail::SincKernel::stretch_for_speed()), and the kernel
 * stretches to match, so speeding up does not alias into the audible band
 * (with 8 or more zero crossings; fewer widen the kernel's transition band,
 * see detail::SincKernel).
 * The cutoff follows the speed frame by frame; DC passes at unity at any
 * cutoff. At speed 1 from a whole frame the head reproduces the source
 * exactly. Limit: up to speed 1 the cutoff sits on the source's Nyquist
 * frequency and the transition band spans about +-0.32 of it, so images of
 * source content above about 0.7 x Nyquist (17 kHz at 48 kHz) are less than
 * 60 dB down.
 *
 * @par Position range
 * Positions are doubles: targets and reset positions are clamped to
 * +-2^52 frames, and the fractional resolution is the double's spacing at
 * the position (2^-12 frames after 265 days at 48 kHz).
 *
 * @par Sources
 * process() reads several mono sources at one head position (e.g. a take
 * and a noise surface). Position `p` reads source `s` at `p mod
 * s.m_num_frames` (positive modulo), so each source is circular at its own
 * length and the kernel reads across its end. An invalid view reads as
 * silence.
 *
 * @par Level
 * With set_level_follows_speed() the output gain is `min(|speed|, max_gain)`:
 * a slower stylus moves the diaphragm less, and a still head is silent
 * instead of holding a DC value.
 *
 * @par Real-Time Safety
 * prepare() allocates. process(), the setters and the getters are real-time
 * safe and allocation free; call the setters on the audio thread before
 * process(). The host keeps the buffers behind every SampleView alive while
 * process() may read them.
 *
 * @code
 * sampler::VarispeedHead head;
 * head.prepare(48000.0, {.m_max_speed = 4.0});
 * // audio thread, per block
 * head.set_target_position(crank_frames);
 * const std::array sources{sampler::SampleView::of(take), sampler::SampleView::of(noise)};
 * std::array<float*, 2> out{take_out.data(), noise_out.data()};
 * head.process(sources, out.data(), num_frames);
 * @endcode
 */
class TANH_API VarispeedHead {
public:
    /// Builds the kernel table and resets the head to position 0, still.
    /// Allocates; not real-time safe. Throws std::invalid_argument for
    /// settings outside the limits of validate_varispeed_settings().
    void prepare(double sample_rate, const VarispeedSettings& settings = {});

    /// Still, at `position` (frames); the target position is `position`.
    void reset(double position = 0.0) { m_follower.reset(position); }

    // Control, from the audio thread before process() (cheap setters).

    /// Follow a target position or a target speed (see VarispeedFollower).
    void set_mode(VarispeedMode mode) { m_follower.set_mode(mode); }
    /// Target position in frames (unwrapped). Position mode.
    void set_target_position(double frames) { m_follower.set_target_position(frames); }
    /// Target speed in frames per frame (1 = original, < 0 backwards). Speed mode.
    void set_target_speed(double frames_per_frame) {
        m_follower.set_target_speed(frames_per_frame);
    }
    /// Natural frequency of the position follower in Hz (default 8).
    void set_follow_hz(double hz) { m_follower.set_follow_hz(hz); }
    /// Time constant of the speed smoother in ms (default 20; <= 0 = none).
    void set_speed_smoothing_ms(double ms) { m_follower.set_speed_smoothing_ms(ms); }
    /// Output gain = min(|speed|, max_gain) (a slower stylus moves the diaphragm less; a still
    /// head is silent instead of holding a DC value). Off by default. A negative or non-finite
    /// `max_gain` keeps the previous one.
    void set_level_follows_speed(bool on, float max_gain = 1.0f) {
        m_level_follows_speed = on;
        if (std::isfinite(max_gain) && max_gain >= 0.0f) { m_max_level_gain = max_gain; }
    }

    /// Position of the next frame to read, in frames (unwrapped, signed).
    [[nodiscard]] double position() const { return m_follower.position(); }
    /// Speed in frames per frame at the end of the last block.
    [[nodiscard]] double speed() const { return m_follower.speed(); }
    /// The settings of the last prepare().
    [[nodiscard]] const VarispeedSettings& settings() const { return m_settings; }

    /**
     * @brief Renders `num_frames`.
     *
     * `out[i][n]` is channel 0 of `sources[i]` read at the head; `out` holds
     * `sources.size()` channels and is overwritten, not mixed into. Each
     * source is circular at its own length; an invalid view reads as
     * silence. All sources share the one head trajectory. Before prepare()
     * the output is silent and the head does not move.
     */
    void process(std::span<const SampleView> sources,
                 float* const* out,
                 size_t num_frames) noexcept TANH_NONBLOCKING_FUNCTION;

private:
    VarispeedSettings m_settings{};
    VarispeedFollower m_follower;
    detail::SincKernel m_kernel;
    std::vector<float> m_weights;  // one frame's kernel, max_taps() long
    bool m_level_follows_speed{false};
    float m_max_level_gain{1.0f};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
