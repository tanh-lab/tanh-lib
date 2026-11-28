#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/sampler/VarispeedFollower.h>
#include <tanh/dsp/sampler/VarispeedSettings.h>
#include <tanh/dsp/sampler/detail/SincKernel.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstddef>
#include <span>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/**
 * @class VarispeedWriter
 * @brief Records an input stream onto a tape buffer at a position that moves
 * at any real speed: the counterpart of VarispeedHead.
 *
 * Like a phonograph cylinder that turns at the crank's speed while it is cut:
 * record while cranking slowly and the take plays back higher at normal speed.
 *
 * @par Motion
 * The write position comes from a VarispeedFollower exactly as in
 * VarispeedHead (Position mode follows a target position, Speed mode a target
 * speed). Over one input frame the position moves by the speed `v`, so the
 * tape receives `v` frames per input frame. Speed 0 writes nothing (the
 * cylinder does not turn); a negative speed writes backwards over what is
 * there.
 *
 * @par Writing
 * Between two input frames the position moves on a straight line. Every time
 * it crosses a tape frame `k` (a turn exactly on `k` writes it once), the
 * writer stores the input signal at the moment of crossing, read from its own
 * short input history with the windowed sinc of VarispeedHead. Slow cranking
 * compresses the signal onto fewer tape frames, folding at `|v|` of the
 * Nyquist frequency, so it is low-passed first with the head's margin
 * (detail::SincKernel::stretch_for_speed() of `1 / |v|`): the cutoff is
 * `0.85 |v|` from `|v| = 0.8` down, ramped in from `|v| = 1`, and what would
 * fold below 0.83 of the tape's Nyquist frequency is in the stopband. Fast
 * cranking only stretches the signal (full band). The kernel stretches as far
 * as the head's, so below `|v| = 1 / m_max_speed` the cutoff stays at
 * `0.85 / m_max_speed`.
 *
 * @par Latency
 * The kernel reads the input around the moment of crossing, so the input is
 * delayed by the kernel's half length at its widest, latency() =
 * `ceil(m_zero_crossings * stretch_for_speed(m_max_speed))` input frames (76
 * at the defaults, 38 at max speed 4): at speed 1 from a whole frame,
 * `tape[k] = input[k - latency()]` exactly. Written with a speed
 * curve and read back by a VarispeedHead with the same curve, the input comes
 * back delayed by latency(). reset() clears the history, so the first
 * latency() frames after it write silence.
 *
 * @par Tape
 * The tape is linear: frames before 0 and from `tape.size()` on are not
 * written. process() returns the end of the written region, one past the
 * highest frame written since reset(); writing backwards never lowers it.
 *
 * @par Real-Time Safety
 * prepare() allocates. process(), reset(), the setters and the getters are
 * real-time safe and allocation free; call the setters on the audio thread
 * before process().
 *
 * @code
 * sampler::VarispeedWriter writer;
 * writer.prepare(48000.0, {.m_max_speed = 4.0});
 * writer.reset(0.0);  // the start of a take
 * // audio thread, per block
 * writer.set_target_position(crank_frames);
 * const size_t take_frames = writer.process(input, take);
 * @endcode
 */
class TANH_API VarispeedWriter {
public:
    /// Builds the kernel table and the input history and resets the writer to
    /// position 0, still. Allocates; not real-time safe. Throws
    /// std::invalid_argument for settings validate_varispeed_settings()
    /// rejects (sample rate below 1 kHz, max speed not in (0, 64], zero
    /// crossings not in [1, 64]).
    void prepare(double sample_rate, const VarispeedSettings& settings = {});

    /// Still, at `position` (tape frames); the target position is `position`.
    /// Clears the input history and the written end.
    void reset(double position = 0.0);

    // Control, from the audio thread before process() (cheap setters).

    /// Follow a target position or a target speed (see VarispeedFollower).
    void set_mode(VarispeedMode mode) { m_follower.set_mode(mode); }
    /// Target position in tape frames (unwrapped). Position mode.
    void set_target_position(double frames) { m_follower.set_target_position(frames); }
    /// Target speed in tape frames per input frame (1 = original, < 0 backwards). Speed mode.
    void set_target_speed(double frames_per_frame) {
        m_follower.set_target_speed(frames_per_frame);
    }
    /// Natural frequency of the position follower in Hz (default 8).
    void set_follow_hz(double hz) { m_follower.set_follow_hz(hz); }
    /// Time constant of the speed smoother in ms (default 20; <= 0 = none).
    void set_speed_smoothing_ms(double ms) { m_follower.set_speed_smoothing_ms(ms); }

    /**
     * @brief Writes `input` (one frame per input frame of time) onto `tape`
     * at the moving position.
     *
     * Overwrites every tape frame the position crosses and leaves the others
     * as they are. Before prepare() nothing is written and the position does
     * not move.
     *
     * @return the end of the written region: one past the highest frame
     *         written since reset(), at most `tape.size()`
     */
    size_t process(std::span<const float> input,
                   std::span<float> tape) noexcept TANH_NONBLOCKING_FUNCTION;

    /// Position at the next input frame, in tape frames (unwrapped, signed).
    [[nodiscard]] double position() const { return m_follower.position(); }
    /// Speed in tape frames per input frame at the end of the last block.
    [[nodiscard]] double speed() const { return m_follower.speed(); }
    /// Input frames between an input frame and the moment it is written.
    [[nodiscard]] size_t latency() const { return m_latency; }
    /// The settings of the last prepare().
    [[nodiscard]] const VarispeedSettings& settings() const { return m_settings; }

private:
    // Stores the input at `fraction` (0..1) of the current step past the
    // delayed input frame into tape frame `frame`, low-passed by `stretch`.
    void write_frame(std::span<float> tape,
                     size_t frame,
                     double fraction,
                     double stretch) noexcept TANH_NONBLOCKING_FUNCTION;

    VarispeedSettings m_settings{};
    VarispeedFollower m_follower;
    detail::SincKernel m_kernel;
    std::vector<float> m_weights;  // one crossing's kernel, max_taps() long
    std::vector<float> m_history;  // the last input frames, circular, a power of two long
    size_t m_history_mask{0};
    size_t m_newest{0};   // history index of the input frame being written
    size_t m_latency{0};  // input frames; the kernel's widest half length
    size_t m_end{0};      // one past the highest frame written since reset()
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
