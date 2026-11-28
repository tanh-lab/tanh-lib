#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/utils/Oversampler.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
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

// LowLatency: coefficients of each step's elliptic halfband (order 2 n + 1) and its passband
// edge as a fraction of the step's higher rate: 20 kHz of 96 kHz outside, 28 kHz of 192 kHz
// inside (48 kHz base). 7 and 4 coefficients give 112 and 103 dB of stopband.
constexpr size_t k_outer_allpass_coefficients = 7;
constexpr size_t k_inner_allpass_coefficients = 4;
constexpr double k_outer_passband_edge = 20.0 / 96.0;
constexpr double k_inner_passband_edge = 28.0 / 192.0;

// LowLatency's latency() is the round trip's group delay at this fraction of the base rate.
constexpr double k_latency_frequency = 1.0 / 48.0;

// A theta series ends where its terms are this small.
constexpr double k_series_end = 1e-30;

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

void Oversampler::prepare(Factor factor, size_t num_channels, size_t max_block, Filter filter) {
    if (max_block == 0) { throw std::invalid_argument("Oversampler: max_block is 0"); }
    m_factor = static_cast<size_t>(factor);
    m_max_block = max_block;
    m_num_channels = num_channels;
    m_filter = filter;
    m_scratch.assign(m_factor == 4 ? 2 * max_block : 0, 0.0f);
    m_channels.clear();
    m_allpass_channels.clear();

    if (filter == Filter::LowLatency) {
        m_outer_allpass = design_allpass(k_outer_allpass_coefficients, k_outer_passband_edge);
        m_inner_allpass = design_allpass(k_inner_allpass_coefficients, k_inner_passband_edge);
        const auto sized = [](const AllpassHalfband& h) {
            AllpassState state;
            state.m_branch0.assign(h.m_branch0.size() + 1, 0.0f);
            state.m_branch1.assign(h.m_branch1.size() + 1, 0.0f);
            return state;
        };
        AllpassChannelState channel;
        channel.m_outer_up = sized(m_outer_allpass);
        channel.m_outer_down = sized(m_outer_allpass);
        if (m_factor == 4) {
            channel.m_inner_up = sized(m_inner_allpass);
            channel.m_inner_down = sized(m_inner_allpass);
        }
        m_allpass_channels.assign(num_channels, channel);
        m_latency = static_cast<size_t>(std::lround(group_delay(k_latency_frequency)));
        return;
    }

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
    // A step's round trip is 2 (2 K + 1) samples at its higher rate: 2 K + 1 at its lower one.
    // At 4x the inner step's 2 (2 K + 1) samples and the held-back sample at 2x (2 at 4x) make
    // 4 (K + 1) samples at 4x: K + 1 base-rate frames.
    m_latency = (2 * m_outer.m_delay) + 1 + (m_factor == 4 ? m_inner.m_delay + 1 : 0);
}

Oversampler::AllpassHalfband Oversampler::design_allpass(size_t num_coefficients,
                                                         double passband_edge) {
    // The elliptic halfband of order N = 2 n + 1 with its passband edge at passband_edge (a
    // fraction of the higher rate) and its stopband edge at 1/2 - passband_edge:
    // selectivity k = tan^2(pi fp); the nome q of the complementary modulus sqrt(1 - k^2)
    // (its series to e^13); then, for i = 1 .. n, w_i from q's theta series and the section
    // coefficient a_i. Valenzuela and Constantinides (1983).
    const auto order = static_cast<double>((2 * num_coefficients) + 1);
    const double k = std::pow(std::tan(std::numbers::pi * passband_edge), 2.0);
    const double root = std::sqrt(std::sqrt(1.0 - (k * k)));
    const double e = 0.5 * (1.0 - root) / (1.0 + root);
    const double e4 = std::pow(e, 4.0);
    const double q = e * (1.0 + (e4 * (2.0 + (e4 * (15.0 + (150.0 * e4))))));

    std::vector<double> coefficients;
    for (size_t i = 1; i <= num_coefficients; ++i) {
        const double angle = static_cast<double>(i) * std::numbers::pi / order;
        double numerator = 0.0;
        for (int m = 0;; ++m) {
            const double term = std::pow(q, m * (m + 1)) * std::sin((2 * m + 1) * angle);
            numerator += (m % 2 == 0 ? term : -term);
            if (std::abs(term) < k_series_end) { break; }
        }
        double denominator = 0.0;
        for (int m = 1;; ++m) {
            const double term = std::pow(q, m * m) * std::cos(2 * m * angle);
            denominator += (m % 2 == 0 ? term : -term);
            if (std::abs(term) < k_series_end) { break; }
        }
        const double w = 2.0 * std::pow(q, 0.25) * numerator / (1.0 + (2.0 * denominator));
        const double w2 = w * w;
        const double x = std::sqrt((1.0 - (w2 * k)) * (1.0 - (w2 / k))) / (1.0 + w2);
        coefficients.push_back((1.0 - x) / (1.0 + x));
    }
    std::ranges::sort(coefficients);

    AllpassHalfband filter;
    for (size_t i = 0; i < coefficients.size(); ++i) {
        (i % 2 == 0 ? filter.m_branch0 : filter.m_branch1)
            .push_back(static_cast<float>(coefficients[i]));
    }
    return filter;
}

double Oversampler::allpass_group_delay(const AllpassHalfband& filter, double frequency) {
    // -d arg H / d omega of H(z) = (A0(z^2) + z^-1 A1(z^2)) / 2 at frequency (a fraction of the
    // step's higher rate), in samples of that rate.
    const auto phase = [&filter](double f) {
        const std::complex<double> z = std::polar(1.0, 2.0 * std::numbers::pi * f);
        const std::complex<double> z2 = z * z;
        const auto branch = [&z2](const std::vector<float>& a) {
            std::complex<double> product = 1.0;
            for (const float c : a) {
                product *=
                    (static_cast<double>(c) + (1.0 / z2)) / (1.0 + (static_cast<double>(c) / z2));
            }
            return product;
        };
        return std::arg(branch(filter.m_branch0) + (branch(filter.m_branch1) / z));
    };
    constexpr double k_step = 1e-6;
    double difference = phase(frequency + k_step) - phase(frequency - k_step);
    if (difference > std::numbers::pi) { difference -= 2.0 * std::numbers::pi; }
    if (difference < -std::numbers::pi) { difference += 2.0 * std::numbers::pi; }
    return -difference / (2.0 * std::numbers::pi * 2.0 * k_step);
}

double Oversampler::group_delay(double frequency) const noexcept {
    if (m_filter == Filter::LinearPhase || m_outer_allpass.m_branch0.empty()) {
        return static_cast<double>(m_latency);
    }
    // Each step's filter runs once up and once down: twice its delay, in samples of its higher
    // rate, which are 1/2 (outer) and 1/4 (inner) of a base-rate frame.
    double frames = allpass_group_delay(m_outer_allpass, frequency / 2.0);
    if (m_factor == 4) { frames += allpass_group_delay(m_inner_allpass, frequency / 4.0) / 2.0; }
    return frames;
}

namespace {

/// One branch of first-order allpass sections y[n] = a (x[n] - y[n-1]) + x[n-1], in cascade,
/// at the lower rate. state[0] is the branch's last input, state[i + 1] section i's last output
/// (which is section i + 1's last input).
float allpass_branch(const float* coefficients,
                     size_t sections,
                     float* state,
                     float input) noexcept TANH_NONBLOCKING_FUNCTION {
    float x = input;
    for (size_t i = 0; i < sections; ++i) {
        const float y = (coefficients[i] * (x - state[i + 1])) + state[i];
        state[i] = x;
        x = y;
    }
    state[sections] = x;
    return x;
}

}  // namespace

void Oversampler::flush_denormals(AllpassState& state) noexcept TANH_NONBLOCKING_FUNCTION {
    const auto flush = [](float& value) TANH_NONBLOCKING_FUNCTION {
        if (std::abs(value) < k_flush_below) { value = 0.0f; }
    };
    for (float& value : state.m_branch0) { flush(value); }
    for (float& value : state.m_branch1) { flush(value); }
    flush(state.m_held);
}

void Oversampler::allpass_interpolate(const AllpassHalfband& filter,
                                      AllpassState& state,
                                      const float* input,
                                      float* output,
                                      size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION {
    // 2 H applied to the input with zeros between its samples: the even outputs are A0 of the
    // input, the odd ones A1 of it (z^-1 places them).
    const size_t sections0 = filter.m_branch0.size();
    const size_t sections1 = filter.m_branch1.size();
    for (size_t i = 0; i < num_samples; ++i) {
        output[2 * i] =
            allpass_branch(filter.m_branch0.data(), sections0, state.m_branch0.data(), input[i]);
        output[(2 * i) + 1] =
            allpass_branch(filter.m_branch1.data(), sections1, state.m_branch1.data(), input[i]);
    }
    flush_denormals(state);
}

void Oversampler::allpass_decimate(const AllpassHalfband& filter,
                                   AllpassState& state,
                                   const float* input,
                                   float* output,
                                   size_t num_samples) noexcept TANH_NONBLOCKING_FUNCTION {
    // H applied to the input, every other output kept: A0 of the even samples plus A1 of the odd
    // ones one lower-rate sample later (z^-1), halved.
    const size_t sections0 = filter.m_branch0.size();
    const size_t sections1 = filter.m_branch1.size();
    for (size_t i = 0; i < num_samples; ++i) {
        const float even = allpass_branch(filter.m_branch0.data(),
                                          sections0,
                                          state.m_branch0.data(),
                                          input[2 * i]);
        const float odd = allpass_branch(filter.m_branch1.data(),
                                         sections1,
                                         state.m_branch1.data(),
                                         input[(2 * i) + 1]);
        output[i] = 0.5f * (even + state.m_held);
        state.m_held = odd;
    }
    flush_denormals(state);
}

void Oversampler::allocate(StepState& state, const Halfband& filter, size_t max_input) {
    const size_t taps = filter.m_taps.size();
    state.m_up.assign(taps + max_input, 0.0f);
    // down() gets 2 * max_input at the higher rate, so max_input of each phase.
    state.m_down_even.assign(taps - 1 + max_input, 0.0f);
    state.m_down_odd.assign(filter.m_delay + 1 + max_input, 0.0f);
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
    assert(channel < m_num_channels);
    assert(in.size() <= m_max_block && out.size() == in.size() * m_factor);
    if (channel >= m_num_channels) { return; }
    const size_t frames = std::min({in.size(), out.size() / m_factor, m_max_block});
    if (frames == 0) { return; }
    if (m_filter == Filter::LowLatency) {
        AllpassChannelState& allpass = m_allpass_channels[channel];
        if (m_factor == 2) {
            allpass_interpolate(m_outer_allpass, allpass.m_outer_up, in.data(), out.data(), frames);
            return;
        }
        allpass_interpolate(m_outer_allpass,
                            allpass.m_outer_up,
                            in.data(),
                            m_scratch.data(),
                            frames);
        allpass_interpolate(m_inner_allpass,
                            allpass.m_inner_up,
                            m_scratch.data(),
                            out.data(),
                            2 * frames);
        return;
    }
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
    assert(channel < m_num_channels);
    assert(out.size() <= m_max_block && in.size() == out.size() * m_factor);
    if (channel >= m_num_channels) { return; }
    const size_t frames = std::min({out.size(), in.size() / m_factor, m_max_block});
    if (frames == 0) { return; }
    if (m_filter == Filter::LowLatency) {
        AllpassChannelState& allpass = m_allpass_channels[channel];
        if (m_factor == 2) {
            allpass_decimate(m_outer_allpass, allpass.m_outer_down, in.data(), out.data(), frames);
            return;
        }
        allpass_decimate(m_inner_allpass,
                         allpass.m_inner_down,
                         in.data(),
                         m_scratch.data(),
                         2 * frames);
        allpass_decimate(m_outer_allpass,
                         allpass.m_outer_down,
                         m_scratch.data(),
                         out.data(),
                         frames);
        return;
    }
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
    for (AllpassChannelState& channel : m_allpass_channels) {
        for (AllpassState* state : {&channel.m_outer_up,
                                    &channel.m_outer_down,
                                    &channel.m_inner_up,
                                    &channel.m_inner_down}) {
            std::ranges::fill(state->m_branch0, 0.0f);
            std::ranges::fill(state->m_branch1, 0.0f);
            state->m_held = 0.0f;
        }
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
