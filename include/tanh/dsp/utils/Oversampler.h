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
 * Both directions run through linear-phase halfband FIRs, one per 2x step, each with a Kaiser
 * window (beta 10.06, 100 dB):
 * - the outer step, between the base rate and twice it: 79 taps, passband up to
 *   0.417 x the base rate (20 kHz at 48 kHz), stopband from 0.583 x (28 kHz);
 * - at 4x, the inner step, between twice and four times the base rate: 35 taps, passband up
 *   to 0.5 x the base rate, stopband from 1.417 x. It only has to remove what would fold
 *   below the outer step's stopband edge.
 *
 * Polyphase: one phase of a halfband is a pure delay and every other tap of the other phase is
 * zero, so a step's 2x interpolation costs one 40-tap (outer) or 18-tap (inner) symmetric FIR
 * per input sample and its decimation the same per output sample.
 *
 * latency(): down() of up() lags its input by a whole number of base-rate frames, 39 at 2x and
 * 48 at 4x. The inner step's round trip alone is 8.5 frames; the 4x path holds back one sample
 * at twice the base rate to make it 9.
 *
 * Unlike Resampler (one way, any ratio, a variable output count), up() and down() are a pair
 * at a fixed integer factor: every call takes and gives an exact count.
 *
 * Threads: prepare() allocates. up(), down() and reset() are real-time safe and belong to the
 * audio thread. Every channel has its own filter state for each direction, so channels may be
 * processed in any order; one scratch buffer is shared, so calls are not reentrant. Denormals
 * are left to the host's flush-to-zero.
 */
class TANH_API Oversampler {
public:
    /// How many times the base rate the oversampled signal runs at.
    enum class Factor {
        Two = 2,
        Four = 4,
    };

    /// Allocates the filter state of @p num_channels channels for blocks of up to
    /// @p max_block base-rate frames, and clears it.
    /// @throws std::invalid_argument if @p max_block is 0.
    void prepare(Factor factor, size_t num_channels, size_t max_block);

    /// 2 or 4 (2 before prepare()).
    [[nodiscard]] size_t factor() const noexcept { return m_factor; }
    [[nodiscard]] size_t num_channels() const noexcept { return m_channels.size(); }
    [[nodiscard]] size_t max_block() const noexcept { return m_max_block; }

    /// Base-rate frames by which down() of up() lags the input: 39 at 2x, 48 at 4x.
    [[nodiscard]] size_t latency() const noexcept;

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
    Halfband m_outer;
    Halfband m_inner;
    std::vector<ChannelState> m_channels;
    std::vector<float> m_scratch;  // 2 * m_max_block: the signal at twice the base rate (4x)
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
