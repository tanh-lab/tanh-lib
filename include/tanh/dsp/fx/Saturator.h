#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/BaseProcessor.h>
#include <tanh/dsp/utils/Oversampler.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::fx {

/**
 * @brief An asymmetric tanh saturator, oversampled 2x or 4x and level-compensated, for any
 * number of channels in place.
 *
 * The curve is y = (tanh(g x + b) - tanh(b)) c:
 * - g = 10^(Drive / 20), Drive in dB (0 to k_max_drive_db);
 * - b = Asymmetry k_max_bias (1 - 1/g), a bias (Asymmetry 0 to 1) that clips one half-wave
 *   earlier than the other and so adds even harmonics. It grows with the drive from 0: near
 *   0 dB the bias vanishes, the saturation does not (just above Drive 0 a full-scale peak comes
 *   out about 2.4 dB lower, tanh(1)); the crossfade covers entering and leaving the bypass.
 *   Subtracting tanh(b) keeps silence silent. The DC that the asymmetric clipping rectifies out
 *   of a signal is left in, for a DC blocker downstream;
 * - c = compensation() = 1 / (g (1 - tanh(b)^2)), 1 over the curve's slope at rest: a quiet
 *   signal keeps its level at any drive and asymmetry, and the drive changes the character of
 *   louder ones, compressing their peaks.
 *
 * Two kinds of anti-aliasing:
 * - Oversampling: the curve runs at 2x or 4x the sample rate (utils::Oversampler, factor and
 *   filter chosen at construction), so harmonics up to the oversampled Nyquist frequency are
 *   filtered out instead of folding back. Filter::LinearPhase (the default) delays by 48 frames
 *   at 4x (39 at 2x); Filter::LowLatency, polyphase-allpass IIRs, by 5 (4 at 2x) at low
 *   frequencies, more towards 20 kHz, and is not linear-phase.
 * - First-order antiderivative anti-aliasing (ADAA), at the oversampled rate, switched by the
 *   Antialiasing parameter: y[n] = (F(u[n]) - F(u[n-1])) / (u[n] - u[n-1]) c with
 *   F(u) = log cosh(u + b) - u tanh(b), the antiderivative of the curve in u = g x. It removes
 *   most of what the harmonics above the oversampled Nyquist frequency still fold back at high
 *   drive. log cosh is evaluated without overflow, |v| + log1p(e^(-2|v|)) - ln 2; the difference
 *   is taken in double, since in float it loses its digits; a step |u[n] - u[n-1]| below
 *   k_adaa_min_step takes the curve at the midpoint instead. Its two-point average delays by
 *   half an oversampled sample and lowers 20 kHz by 0.5 dB at 4x (2 dB at 2x). Without ADAA the
 *   curve is taken at the midpoint of consecutive arguments, (v[n] + v[n-1]) / 2, which has the
 *   same delay and, for a quiet signal, the same response: the two paths line up, and
 *   switching crossfades between them over k_crossfade_ms. While ADAA is off its state follows
 *   the signal, so it comes back without a transient.
 *
 * While the curve runs, the output lags the input by latency() frames: the oversampler's
 * latency(), whole frames (LinearPhase: its exact round trip; LowLatency: its group delay at
 * 1 kHz of 48 kHz, rounded). The curve's two-point evaluation, with ADAA or without, lags half
 * an oversampled sample more (1/8 frame at 4x, 1/4 at 2x), which latency() leaves out.
 * - LinearPhase: latency_samples() is latency() while the curve runs and 0 in the bypass;
 *   max_latency_samples() is latency(). A Graph delays the other paths and the dry by it.
 * - LowLatency: latency_samples() and max_latency_samples() are 0. Its delay is a phase
 *   response, as an IIR equaliser's is, and process_with_dry() gives the dry that phase (below).
 *
 * Drive 0 is a bypass: process() leaves the samples bit for bit as they were and runs no
 * filter, and latency_samples() is 0. Leaving or entering
 * the bypass crossfades between the dry input and the curve's output over k_crossfade_ms. The
 * dry input is not delayed (the bypass it comes from is not), so with either filter the
 * crossfade is unmatched and combs briefly where it mixes the two: for 10 ms, with notches
 * from 500 Hz up (LinearPhase at 4x) or from about 5 kHz up (LowLatency at 4x). A dry signal
 * delayed through the filters would match the curve's phase, but the switch from the bypass to
 * it would step by the latency.
 *
 * A derived class gives the parameters through get_parameter_float(): Drive (dB, clamped to
 * [0, k_max_drive_db]), Asymmetry (clamped to [0, 1]) and Antialiasing (ADAA on above 0.5;
 * 1 is the default to give); a NaN Drive or Asymmetry is 0. They are read at the start of
 * every process() call at @p modulation_offset, so process_modulated() applies them at its
 * change points, and once in prepare(), so the first block starts at them. Between reads they
 * are smoothed towards what was read (time constant k_smoothing_ms) and the curve ramps
 * linearly across the block, so a step does not click.
 *
 * process_with_dry() gives the dry signal with the phase of process(), as BaseProcessor's
 * contract asks:
 * - LinearPhase: BaseProcessor's, the input itself (its phase is the delay, which is
 *   latency_samples()).
 * - LowLatency: the input through a second oversampler of the same filters and the curve's
 *   linear part (its two-point evaluation, without the curve), so a quiet signal comes out of
 *   both alike; through the bypass and its crossfade it follows process() the same way. Only
 *   process_with_dry() runs that chain: after plain process() calls its first dry block starts
 *   from the chain's old state.
 *
 * Threads: prepare() allocates. process() and reset() are real-time safe and belong to the
 * audio thread. Denormals are left to the host's flush-to-zero.
 */
class TANH_API SaturatorImpl : public BaseProcessor {
public:
    /// The largest Drive in dB; above it Drive is clamped.
    static constexpr float k_max_drive_db = 24.0f;
    /// The bias at Asymmetry 1, approached as the drive grows.
    static constexpr float k_max_bias = 1.0f;
    /// The time constant with which Drive and Asymmetry follow what get_parameter_float() gives.
    static constexpr double k_smoothing_ms = 20.0;
    /// Into and out of the bypass, and between the curve with and without ADAA.
    static constexpr double k_crossfade_ms = 10.0;
    /// ADAA's step |u[n] - u[n-1]| below which the curve is taken at the midpoint instead.
    static constexpr double k_adaa_min_step = 1e-6;

    /// A saturator oversampling @p factor times through @p filter (see utils::Oversampler);
    /// neither changes after construction. prepare() before process().
    explicit SaturatorImpl(
        utils::Oversampler::Factor factor = utils::Oversampler::Factor::Four,
        utils::Oversampler::Filter filter = utils::Oversampler::Filter::LinearPhase);

    /// Allocates the state of @p num_channels channels for blocks of up to
    /// @p samples_per_block frames (longer blocks are processed in pieces), clears it and reads
    /// the parameters, which start there without a ramp.
    /// @throws std::invalid_argument if @p sample_rate is not positive and finite or
    ///         @p samples_per_block is 0.
    void prepare(const double& sample_rate,
                 const size_t& samples_per_block,
                 const size_t& num_channels) override;

    /// Saturates @p buffer in place; channels beyond the prepared count pass unchanged.
    void process(thl::core::BufferView buffer,
                 uint32_t modulation_offset = 0) TANH_NONBLOCKING_FUNCTION override;

    /// process(), also writing the dry signal into @p dry (see the class comment): the input
    /// itself with LinearPhase, the input through the same filters with LowLatency.
    void process_with_dry(thl::core::BufferView buffer,
                          uint32_t modulation_offset,
                          thl::core::BufferView dry) TANH_NONBLOCKING_FUNCTION override;

    /// Clears the filters' state and ends the smoothing and any crossfade at the parameters
    /// last read.
    void reset() TANH_NONBLOCKING_FUNCTION override;

    /// The oversampling factor given at construction.
    [[nodiscard]] utils::Oversampler::Factor oversampling_factor() const { return m_factor; }
    /// The oversampler's filter given at construction.
    [[nodiscard]] utils::Oversampler::Filter filter() const { return m_filter; }
    /// Frames by which the curve's output lags its input: the oversampler's latency(), 48 at 4x
    /// and 39 at 2x with LinearPhase, 5 and 4 with LowLatency (after prepare()).
    [[nodiscard]] size_t latency() const { return m_oversampler.latency(); }
    /// True while process() passes the samples through: Drive 0 and no crossfade under way.
    [[nodiscard]] bool is_bypassed() const { return !m_active; }

    /// The curve settled at @p drive_db and @p asymmetry, without oversampling or ADAA: what a
    /// slow signal goes through (for a plot, or a test). Drive 0 is the identity.
    [[nodiscard]] static float shape(float x, float drive_db, float asymmetry);
    /// The output gain c of the curve at @p drive_db and @p asymmetry: 1 over its slope at rest,
    /// so a quiet signal keeps its level.
    [[nodiscard]] static float compensation(float drive_db, float asymmetry);

protected:
    enum Parameter {
        Drive = 0,
        Asymmetry = 1,
        Antialiasing = 2,

        NumParameters = 3
    };

    virtual float get_parameter_float(Parameter parameter, uint32_t modulation_offset = 0) = 0;

private:
    /// The curve's coefficients at one moment: gain, bias, tanh(bias) and output gain.
    struct Curve {
        float m_gain = 1.0f;
        float m_bias = 0.0f;
        float m_tanh_bias = 0.0f;
        float m_output = 1.0f;

        /// The curve's argument v = g x + b.
        [[nodiscard]] float argument(float x) const TANH_NONBLOCKING_FUNCTION {
            return (m_gain * x) + m_bias;
        }
        /// (tanh(v) - tanh(b)) c for an argument @p v.
        [[nodiscard]] float at_argument(float v) const TANH_NONBLOCKING_FUNCTION {
            return (std::tanh(v) - m_tanh_bias) * m_output;
        }
        /// (tanh(g x + b) - tanh(b)) c.
        [[nodiscard]] float apply(float x) const TANH_NONBLOCKING_FUNCTION {
            return at_argument(argument(x));
        }
        /// The coefficients a fraction @p t of the way from @p from to @p to: gain, bias and
        /// tanh(bias) interpolated, the output gain 1 over the slope at rest of those, so a quiet
        /// signal keeps its level through a ramp too.
        [[nodiscard]] static Curve lerp(const Curve& from,
                                        const Curve& to,
                                        float t) TANH_NONBLOCKING_FUNCTION {
            const auto at = [t](float a, float b)
                                TANH_NONBLOCKING_FUNCTION { return a + ((b - a) * t); };
            Curve curve{.m_gain = at(from.m_gain, to.m_gain),
                        .m_bias = at(from.m_bias, to.m_bias),
                        .m_tanh_bias = at(from.m_tanh_bias, to.m_tanh_bias)};
            curve.m_output =
                1.0f / (curve.m_gain * (1.0f - (curve.m_tanh_bias * curve.m_tanh_bias)));
            return curve;
        }

        friend bool operator==(const Curve&, const Curve&) = default;
    };

    /// ADAA's state for one channel: the curve's last argument v = u + b and log cosh of it.
    struct AntiderivativeState {
        double m_last_v = 0.0;
        double m_last_log_cosh = 0.0;
    };

    [[nodiscard]] static Curve curve_at(float drive_db, float asymmetry) TANH_NONBLOCKING_FUNCTION;
    /// Starts every channel's ADAA state at rest at @p bias.
    void prime_antiderivative(float bias) TANH_NONBLOCKING_FUNCTION;
    void read_parameters(uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION;
    /// What latency_samples() reports while the curve runs: latency() with LinearPhase, 0 with
    /// LowLatency.
    [[nodiscard]] uint32_t reported_latency() const;
    /// Frames [offset, offset + num_samples) of @p buffer, num_samples <= m_max_block, and of
    /// @p dry (LowLatency's process_with_dry(), or null) through the dry chain.
    void process_block(thl::core::BufferView& buffer,
                       thl::core::BufferView* dry,
                       size_t num_channels,
                       size_t offset,
                       size_t num_samples) TANH_NONBLOCKING_FUNCTION;
    /// The curve over one channel's oversampled block, ramping from @p from to @p to, ADAA's
    /// share of the output ramping from @p adaa_from to @p adaa_to.
    static void shape_block(float* samples,
                            size_t num_samples,
                            const Curve& from,
                            const Curve& to,
                            AntiderivativeState& state,
                            float adaa_from,
                            float adaa_to) TANH_NONBLOCKING_FUNCTION;

    utils::Oversampler::Factor m_factor;
    utils::Oversampler::Filter m_filter;
    double m_sample_rate = 48000.0;
    size_t m_max_block = 0;
    float m_target_drive_db = 0.0f;
    float m_target_asymmetry = 0.0f;
    float m_drive_db = 0.0f;   // smoothed
    float m_asymmetry = 0.0f;  // smoothed
    Curve m_curve;             // at the smoothed values, the end of the last block
    bool m_active = false;     // the curve runs (Drive > 0, or the crossfade out of it)
    float m_mix = 0.0f;        // the curve's share of the output, 1 outside a crossfade
    float m_mix_step = 0.0f;   // per frame
    bool m_target_antialiasing = true;
    float m_adaa_mix = 1.0f;   // ADAA's share of the curve's output, 0 or 1 outside a crossfade
    float m_adaa_step = 0.0f;  // per oversampled sample
    std::vector<AntiderivativeState> m_antiderivative;  // per channel
    utils::Oversampler m_oversampler;
    utils::Oversampler m_dry_oversampler;  // LowLatency: process_with_dry()'s chain
    std::vector<float> m_dry_last;         // per channel: the dry chain's last oversampled sample
    std::vector<float> m_oversampled;      // max_block * factor
    std::vector<float> m_dry;              // max_block: one channel's input during a crossfade
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::fx
