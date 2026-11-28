#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/utils/Oversampler.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::utils {

namespace {

// Taps of each step's halfband (4 K + 3, K = the pure-delay phase's delay) and the Kaiser
// window's beta for a 100 dB stopband: beta = 0.1102 (A - 8.7).
constexpr size_t k_outer_taps = 79;
constexpr size_t k_inner_taps = 35;
constexpr double k_kaiser_beta = 10.06;

/// The modified Bessel function of the first kind, order 0, by its power series.
double bessel_i0(double x) {
    const double quarter_x_squared = x * x / 4.0;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k < 100; ++k) {
        term *= quarter_x_squared / static_cast<double>(k * k);
        sum += term;
        if (term < sum * 1e-17) { break; }
    }
    return sum;
}

}  // namespace

void Oversampler::prepare(Factor factor, size_t num_channels, size_t max_block) {
    if (max_block == 0) { throw std::invalid_argument("Oversampler: max_block is 0"); }
    m_factor = static_cast<size_t>(factor);
    m_max_block = max_block;

    // A halfband of N = 4 K + 3 taps around its centre c = 2 K + 1, cutoff at a quarter of the
    // higher rate: h[k] = sinc((k - c) / 2) / 2 times the window. The taps at an even distance
    // from the centre are zero, the centre is 1/2, and the taps at an odd distance (k even)
    // are the FIR phase, scaled to sum to 1/2 so DC passes at exactly 1.
    const auto design = [](size_t num_taps) {
        Halfband filter;
        const size_t centre = (num_taps - 1) / 2;
        const double i0_beta = bessel_i0(k_kaiser_beta);
        double sum = 0.0;
        std::vector<double> taps;
        for (size_t k = 0; k < num_taps; k += 2) {
            const double offset =
                0.5 * std::numbers::pi * (static_cast<double>(k) - static_cast<double>(centre));
            const double r =
                (2.0 * static_cast<double>(k) / static_cast<double>(num_taps - 1)) - 1.0;
            const double window =
                bessel_i0(k_kaiser_beta * std::sqrt(std::max(0.0, 1.0 - (r * r)))) / i0_beta;
            taps.push_back(0.5 * std::sin(offset) / offset * window);
            sum += taps.back();
        }
        for (const double tap : taps) {
            filter.m_taps.push_back(static_cast<float>(0.5 * tap / sum));
        }
        filter.m_delay = (centre - 1) / 2;
        return filter;
    };
    m_outer = design(k_outer_taps);
    m_inner = design(k_inner_taps);

    m_channels.assign(num_channels, ChannelState{});
    for (ChannelState& channel : m_channels) {
        allocate(channel.m_outer, m_outer, max_block);
        if (m_factor == 4) { allocate(channel.m_inner, m_inner, 2 * max_block); }
    }
    m_scratch.assign(m_factor == 4 ? 2 * max_block : 0, 0.0f);
}

void Oversampler::allocate(StepState& state, const Halfband& filter, size_t max_input) {
    const size_t taps = filter.m_taps.size();
    state.m_up.assign(taps + max_input, 0.0f);
    // down() gets 2 * max_input at the higher rate, so max_input of each phase.
    state.m_down_even.assign(taps - 1 + max_input, 0.0f);
    state.m_down_odd.assign(filter.m_delay + 1 + max_input, 0.0f);
}

size_t Oversampler::latency() const noexcept {
    if (m_outer.m_taps.empty()) { return 0; }  // not prepared
    // A step's round trip is 2 (2 K + 1) samples at its higher rate: 2 K + 1 at its lower one.
    const size_t outer = (2 * m_outer.m_delay) + 1;
    if (m_factor == 2) { return outer; }
    // The inner step's 2 (2 K + 1) samples at 4x and the held-back sample at 2x (2 at 4x) make
    // 4 (K + 1) samples at 4x: K + 1 base-rate frames.
    return outer + m_inner.m_delay + 1;
}

void Oversampler::interpolate(const Halfband& filter,
                              float* history,
                              const float* input,
                              float* output,
                              size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION {
    const size_t taps = filter.m_taps.size();
    const size_t half = taps / 2;
    const float* coefficients = filter.m_taps.data();
    std::copy_n(input, num_samples, history + taps);
    for (size_t i = 0; i < num_samples; ++i) {
        // window[0 .. taps - 1] are the inputs from i - (taps - 1) to i.
        const float* window = history + i + 1;
        float sum = 0.0f;
        for (size_t j = 0; j < half; ++j) {
            sum += coefficients[j] * (window[j] + window[taps - 1 - j]);
        }
        output[2 * i] = 2.0f * sum;
        output[(2 * i) + 1] = window[taps - 1 - filter.m_delay];
    }
    std::copy_n(history + num_samples, taps, history);
}

void Oversampler::decimate(const Halfband& filter,
                           StepState& state,
                           const float* input,
                           float* output,
                           size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION {
    const size_t taps = filter.m_taps.size();
    const size_t half = taps / 2;
    const size_t even_history = taps - 1;
    const size_t odd_history = filter.m_delay + 1;
    const float* coefficients = filter.m_taps.data();
    float* even = state.m_down_even.data();
    float* odd = state.m_down_odd.data();
    for (size_t i = 0; i < num_samples; ++i) {
        even[even_history + i] = input[2 * i];
        odd[odd_history + i] = input[(2 * i) + 1];
    }
    for (size_t i = 0; i < num_samples; ++i) {
        // window[0 .. taps - 1] are the even samples from i - (taps - 1) to i; odd[i] is the
        // odd sample K + 1 before i, the centre tap's.
        const float* window = even + i;
        float sum = 0.0f;
        for (size_t j = 0; j < half; ++j) {
            sum += coefficients[j] * (window[j] + window[taps - 1 - j]);
        }
        output[i] = sum + (0.5f * odd[i]);
    }
    std::copy_n(even + num_samples, even_history, even);
    std::copy_n(odd + num_samples, odd_history, odd);
}

void Oversampler::up(size_t channel,
                     std::span<const float> in,
                     std::span<float> out) noexcept TANH_NONBLOCKING_FUNCTION {
    assert(channel < m_channels.size());
    assert(in.size() <= m_max_block && out.size() == in.size() * m_factor);
    if (channel >= m_channels.size()) { return; }
    const size_t frames = std::min({in.size(), out.size() / m_factor, m_max_block});
    if (frames == 0) { return; }
    ChannelState& state = m_channels[channel];
    if (m_factor == 2) {
        interpolate(m_outer, state.m_outer.m_up.data(), in.data(), out.data(), frames);
        return;
    }
    interpolate(m_outer, state.m_outer.m_up.data(), in.data(), m_scratch.data(), frames);
    interpolate(m_inner, state.m_inner.m_up.data(), m_scratch.data(), out.data(), 2 * frames);
}

void Oversampler::down(size_t channel,
                       std::span<const float> in,
                       std::span<float> out) noexcept TANH_NONBLOCKING_FUNCTION {
    assert(channel < m_channels.size());
    assert(out.size() <= m_max_block && in.size() == out.size() * m_factor);
    if (channel >= m_channels.size()) { return; }
    const size_t frames = std::min({out.size(), in.size() / m_factor, m_max_block});
    if (frames == 0) { return; }
    ChannelState& state = m_channels[channel];
    if (m_factor == 2) {
        decimate(m_outer, state.m_outer, in.data(), out.data(), frames);
        return;
    }
    float* twice = m_scratch.data();
    decimate(m_inner, state.m_inner, in.data(), twice, 2 * frames);
    // One sample at twice the base rate, so the latency is a whole number of frames.
    for (size_t n = 0; n < 2 * frames; ++n) {
        const float sample = twice[n];
        twice[n] = state.m_delay_2x;
        state.m_delay_2x = sample;
    }
    decimate(m_outer, state.m_outer, twice, out.data(), frames);
}

void Oversampler::reset() noexcept TANH_NONBLOCKING_FUNCTION {
    for (ChannelState& channel : m_channels) {
        for (StepState* step : {&channel.m_outer, &channel.m_inner}) {
            std::ranges::fill(step->m_up, 0.0f);
            std::ranges::fill(step->m_down_even, 0.0f);
            std::ranges::fill(step->m_down_odd, 0.0f);
        }
        channel.m_delay_2x = 0.0f;
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
