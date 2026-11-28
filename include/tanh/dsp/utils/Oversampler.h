#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstddef>
#include <span>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::utils {

/**
 * @brief 2x or 4x oversampling around a nonlinearity, for any number of channels: up() takes a
 * channel's block to the oversampled rate, down() takes the processed block back.
 *
 * Both directions run through halfband filters, one per 2x step: the outer step between the
 * base rate and twice it (passband up to 0.417 x the base rate, 20 kHz at 48 kHz; stopband from
 * 0.583 x, 28 kHz) and, at 4x, the inner step between twice and four times the base rate
 * (passband up to 0.583 x, stopband from 1.417 x), which only has to remove what would fold
 * below the outer step's stopband edge. Two kinds, chosen at prepare():
 *
 * - Filter::LinearPhase: FIR halfbands with a Kaiser window (beta 10.06, 100 dB), 79 taps outer
 *   and 35 inner. One phase of a halfband is a pure delay and every other tap of the other
 *   phase is zero, so a step costs one 40-tap (outer) or 18-tap (inner) symmetric FIR per
 *   lower-rate sample. down() of up() is the input delayed by a whole number of frames, 39 at
 *   2x and 48 at 4x (the 4x path holds back one sample at twice the base rate so that the inner
 *   step's 8.5 frames become 9).
 * - Filter::LowLatency: polyphase-allpass IIR halfbands (Valenzuela and Constantinides, "Digital
 *   signal processing schemes for efficient interpolation and decimation", IEE Proceedings G
 *   130(6), 1983): H(z) = (A0(z^2) + z^-1 A1(z^2)) / 2, the two branches cascades of first-order
 *   allpass sections (a + z^-2) / (1 + a z^-2), each branch running at the lower rate. The
 *   coefficients are those of an elliptic halfband, designed in prepare() from the passband
 *   edge: k = tan^2(pi fp), the nome q of the complementary modulus, and for i = 1 .. n
 *   (order N = 2 n + 1) w_i from q's theta series, a_i = (1 - x_i) / (1 + x_i) with
 *   x_i = sqrt((1 - w_i^2 k) (1 - w_i^2 / k)) / (1 + w_i^2), ascending, alternating between the
 *   branches. 7 coefficients outer (stopband 112 dB) and 4 inner (103 dB); the passband ripple
 *   is far below 0.01 dB. Not linear-phase: the group delay is lowest at low frequencies and
 *   rises towards 20 kHz.
 *
 * latency(): the round trip's delay in base-rate frames. LinearPhase: exact, 39 at 2x and 48 at
 * 4x. LowLatency: the group delay at 1/48 of the base rate (1 kHz at 48 kHz), rounded: 4 at 2x
 * and 5 at 4x.
 *
 * Unlike Resampler (one way, any ratio, a variable output count), up() and down() are a pair
 * at a fixed integer factor: every call takes and gives an exact count.
 *
 * Threads: prepare() allocates. up(), down() and reset() are real-time safe and belong to the
 * audio thread. Every channel has its own filter state for each direction, so channels may be
 * processed in any order; one scratch buffer is shared, so calls are not reentrant.
 *
 * Denormals: the FIRs hold nothing that decays. LowLatency's allpass sections are recursive, so
 * after a signal their states decay through the subnormal range, which is slow on many CPUs;
 * every up() and down() call sets each state below k_flush_below to 0, whatever the host's
 * flush-to-zero.
 */
class TANH_API Oversampler {
public:
    /// How many times the base rate the oversampled signal runs at.
    enum class Factor {
        Two = 2,
        Four = 4,
    };

    /// LowLatency: an allpass state below this magnitude is set to 0 after every call.
    static constexpr float k_flush_below = 1e-20f;

    /// The halfband filters: linear-phase FIRs, or polyphase-allpass IIRs of a few frames' delay.
    enum class Filter {
        LinearPhase,
        LowLatency,
    };

    /// Allocates the filter state of @p num_channels channels for blocks of up to
    /// @p max_block base-rate frames, and clears it.
    /// @throws std::invalid_argument if @p max_block is 0.
    void prepare(Factor factor,
                 size_t num_channels,
                 size_t max_block,
                 Filter filter = Filter::LinearPhase);

    /// 2 or 4 (2 before prepare()).
    [[nodiscard]] size_t factor() const noexcept { return m_factor; }
    [[nodiscard]] size_t num_channels() const noexcept { return m_num_channels; }
    [[nodiscard]] size_t max_block() const noexcept { return m_max_block; }
    [[nodiscard]] Filter filter() const noexcept { return m_filter; }

    /// Base-rate frames by which down() of up() lags the input: LinearPhase 39 at 2x and 48 at
    /// 4x; LowLatency the group delay at 1/48 of the base rate, rounded, 4 at 2x and 5 at 4x.
    /// 0 before prepare().
    [[nodiscard]] size_t latency() const noexcept { return m_latency; }

    /// The LowLatency round trip's group delay in base-rate frames at @p frequency, a fraction of
    /// the base rate (below 0.417): what latency() rounds at 1/48. For LinearPhase, latency().
    [[nodiscard]] double group_delay(double frequency) const noexcept;

    /// Channel @p channel's base-rate block @p in to the oversampled rate in @p out.
    /// Contract, asserted in debug builds: @p channel < num_channels(),
    /// in.size() <= max_block(), out.size() == in.size() * factor(). A release build processes
    /// only the frames that fit.
    void up(size_t channel,
            std::span<const float> in,
            std::span<float> out) noexcept TANH_NONBLOCKING_FUNCTION;

    /// Channel @p channel's oversampled block @p in back to the base rate in @p out, which may
    /// be the block up() read from.
    /// Contract, asserted in debug builds: @p channel < num_channels(),
    /// out.size() <= max_block(), in.size() == out.size() * factor(). A release build processes
    /// only the frames that fit.
    void down(size_t channel,
              std::span<const float> in,
              std::span<float> out) noexcept TANH_NONBLOCKING_FUNCTION;

    /// Clears every channel's filter state: the next block starts from silence.
    void reset() noexcept TANH_NONBLOCKING_FUNCTION;

private:
    /// One 2x step's filter: the taps of its FIR phase (symmetric, 2 * m_delay + 2 of them,
    /// summing to 1/2) and m_delay, its pure-delay phase's delay in samples of the lower rate.
    struct Halfband {
        std::vector<float> m_taps;
        size_t m_delay = 0;
    };

    /// A step's state for one channel: the inputs the filters still need in front of the
    /// block, then room for the block. up: the lower-rate input; down: the higher-rate input
    /// split into its even and odd samples.
    struct StepState {
        std::vector<float> m_up;
        std::vector<float> m_down_even;
        std::vector<float> m_down_odd;
    };

    struct ChannelState {
        StepState m_outer;
        StepState m_inner;        // 4x only
        float m_delay_2x = 0.0f;  // 4x only: the sample at twice the base rate down() holds back
    };

    /// One 2x step's polyphase-allpass IIR: the coefficients of A0 and A1 (A1 is the branch
    /// behind z^-1).
    struct AllpassHalfband {
        std::vector<float> m_branch0;
        std::vector<float> m_branch1;
    };

    /// A step's IIR state for one channel and direction: per branch the last input and every
    /// section's last output (sections + 1 values); down() also holds back branch 1's output.
    struct AllpassState {
        std::vector<float> m_branch0;
        std::vector<float> m_branch1;
        float m_held = 0.0f;
    };

    struct AllpassChannelState {
        AllpassState m_outer_up;
        AllpassState m_outer_down;
        AllpassState m_inner_up;    // 4x only
        AllpassState m_inner_down;  // 4x only
    };

    static AllpassHalfband design_allpass(size_t num_coefficients, double passband_edge);
    static double allpass_group_delay(const AllpassHalfband& filter, double frequency);
    static void allpass_interpolate(const AllpassHalfband& filter,
                                    AllpassState& state,
                                    const float* input,
                                    float* output,
                                    size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION;
    /// Sets every value of @p state below k_flush_below to 0.
    static void flush_denormals(AllpassState& state) noexcept TANH_NONBLOCKING_FUNCTION;
    static void allpass_decimate(const AllpassHalfband& filter,
                                 AllpassState& state,
                                 const float* input,
                                 float* output,
                                 size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION;

    static void interpolate(const Halfband& filter,
                            float* history,
                            const float* input,
                            float* output,
                            size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION;
    static void decimate(const Halfband& filter,
                         StepState& state,
                         const float* input,
                         float* output,
                         size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION;
    static void allocate(StepState& state, const Halfband& filter, size_t max_input);

    size_t m_factor = 2;
    size_t m_max_block = 0;
    size_t m_num_channels = 0;
    Filter m_filter = Filter::LinearPhase;
    size_t m_latency = 0;
    Halfband m_outer;
    Halfband m_inner;
    AllpassHalfband m_outer_allpass;
    AllpassHalfband m_inner_allpass;
    std::vector<ChannelState> m_channels;                 // LinearPhase
    std::vector<AllpassChannelState> m_allpass_channels;  // LowLatency
    std::vector<float> m_scratch;  // 2 * m_max_block: the signal at twice the base rate (4x)
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
