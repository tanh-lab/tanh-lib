#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/fx/Saturator.h>
#include <tanh/dsp/utils/Oversampler.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <stdexcept>

namespace thl::inline THL_ABI_NAMESPACE::dsp::fx {

namespace {

// Within this of its target a smoothed value takes the target, and the ramps end.
constexpr float k_drive_snap_db = 1e-4f;
constexpr float k_asymmetry_snap = 1e-5f;

float sanitise(float value, float max) TANH_NONBLOCKING_FUNCTION {
    if (std::isnan(value)) { return 0.0f; }
    return std::clamp(value, 0.0f, max);
}

float approach(float value, float target, float alpha, float snap) TANH_NONBLOCKING_FUNCTION {
    value += (target - value) * alpha;
    return std::abs(target - value) < snap ? target : value;
}

/// log(cosh(v)) without overflow: |v| + log(1 + e^(-2|v|)) - log 2.
double log_cosh(double v) TANH_NONBLOCKING_FUNCTION {
    const double a = std::abs(v);
    return a + std::log1p(std::exp(-2.0 * a)) - std::numbers::ln2;
}

/// tanh(v) - tanh(b) over the step from @p state's last argument to @p v, through log cosh, the
/// antiderivative of tanh; the -u tanh(b) term of F(u) = log cosh(u + b) - u tanh(b) gives
/// exactly -tanh(b) to the difference quotient. Advances @p state to @p v.
double antiderivative_step(double v, double tanh_bias, double& last_v, double& last_log_cosh)
    TANH_NONBLOCKING_FUNCTION {
    const double lc = log_cosh(v);
    const double step = v - last_v;
    const double quotient = std::abs(step) > SaturatorImpl::k_adaa_min_step
                                ? (lc - last_log_cosh) / step
                                : std::tanh(0.5 * (v + last_v));
    last_v = v;
    last_log_cosh = lc;
    return quotient - tanh_bias;
}

}  // namespace

SaturatorImpl::SaturatorImpl(utils::Oversampler::Factor factor, utils::Oversampler::Filter filter)
    : m_factor(factor), m_filter(filter) {}

SaturatorImpl::Curve SaturatorImpl::curve_at(float drive_db,
                                             float asymmetry) TANH_NONBLOCKING_FUNCTION {
    Curve curve;
    curve.m_gain = std::pow(10.0f, drive_db / 20.0f);
    // The bias grows with the drive from 0, so near 0 dB the curve is all but the bypass.
    curve.m_bias = asymmetry * k_max_bias * (1.0f - (1.0f / curve.m_gain));
    curve.m_tanh_bias = std::tanh(curve.m_bias);
    // 1 over the slope at rest, g (1 - tanh(b)^2): what stays in the linear part keeps its level.
    curve.m_output = 1.0f / (curve.m_gain * (1.0f - (curve.m_tanh_bias * curve.m_tanh_bias)));
    return curve;
}

float SaturatorImpl::compensation(float drive_db, float asymmetry) {
    return curve_at(sanitise(drive_db, k_max_drive_db), sanitise(asymmetry, 1.0f)).m_output;
}

float SaturatorImpl::shape(float x, float drive_db, float asymmetry) {
    drive_db = sanitise(drive_db, k_max_drive_db);
    if (drive_db == 0.0f) { return x; }
    const Curve curve = curve_at(drive_db, sanitise(asymmetry, 1.0f));
    return (std::tanh((curve.m_gain * x) + curve.m_bias) - curve.m_tanh_bias) * curve.m_output;
}

void SaturatorImpl::prepare(const double& sample_rate,
                            const size_t& samples_per_block,
                            const size_t& num_channels) {
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0) {
        throw std::invalid_argument("SaturatorImpl: sample rate not positive and finite");
    }
    if (samples_per_block == 0) {
        throw std::invalid_argument("SaturatorImpl: samples_per_block is 0");
    }
    m_sample_rate = sample_rate;
    m_max_block = samples_per_block;
    m_oversampler.prepare(m_factor, num_channels, samples_per_block, m_filter);
    m_oversampled.assign(samples_per_block * m_oversampler.factor(), 0.0f);
    m_dry.assign(samples_per_block, 0.0f);
    m_mix_step = static_cast<float>(1.0 / std::max(1.0, k_crossfade_ms * 1e-3 * sample_rate));
    m_adaa_step = m_mix_step / static_cast<float>(m_oversampler.factor());
    m_antiderivative.assign(num_channels, AntiderivativeState{});
    set_max_latency_samples(static_cast<uint32_t>(m_oversampler.latency()));
    read_parameters(0);
    reset();
}

void SaturatorImpl::read_parameters(uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    m_target_drive_db = sanitise(get_parameter_float(Drive, modulation_offset), k_max_drive_db);
    m_target_asymmetry = sanitise(get_parameter_float(Asymmetry, modulation_offset), 1.0f);
    m_target_antialiasing = get_parameter_float(Antialiasing, modulation_offset) > 0.5f;
}

void SaturatorImpl::prime_antiderivative(float bias) TANH_NONBLOCKING_FUNCTION {
    for (AntiderivativeState& state : m_antiderivative) {
        state.m_last_v = bias;
        state.m_last_log_cosh = log_cosh(bias);
    }
}

void SaturatorImpl::reset() TANH_NONBLOCKING_FUNCTION {
    m_oversampler.reset();
    m_drive_db = m_target_drive_db;
    m_asymmetry = m_target_asymmetry;
    m_curve = curve_at(m_drive_db, m_asymmetry);
    m_active = m_target_drive_db > 0.0f;
    m_mix = m_active ? 1.0f : 0.0f;
    m_adaa_mix = m_target_antialiasing ? 1.0f : 0.0f;
    prime_antiderivative(m_curve.m_bias);
    set_latency_samples(m_active ? static_cast<uint32_t>(m_oversampler.latency()) : 0);
}

void SaturatorImpl::process(thl::core::BufferView buffer,
                            uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    if (m_max_block == 0) { return; }  // not prepared
    read_parameters(modulation_offset);
    const size_t num_channels = std::min(buffer.get_num_channels(), m_oversampler.num_channels());
    const size_t num_samples = buffer.get_num_samples();
    for (size_t offset = 0; offset < num_samples; offset += m_max_block) {
        process_block(buffer, num_channels, offset, std::min(m_max_block, num_samples - offset));
    }
}

void SaturatorImpl::process_block(thl::core::BufferView& buffer,
                                  size_t num_channels,
                                  size_t offset,
                                  size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    const bool wanted = m_target_drive_db > 0.0f;
    if (!m_active) {
        if (!wanted) { return; }  // the bypass: nothing touched
        // Out of the bypass: the filters start from silence and the curve from Drive 0, while
        // the output crossfades from the dry input to it.
        m_oversampler.reset();
        m_active = true;
        m_mix = 0.0f;
        m_drive_db = 0.0f;
        m_asymmetry = m_target_asymmetry;
        m_curve = curve_at(m_drive_db, m_asymmetry);
        m_adaa_mix = m_target_antialiasing ? 1.0f : 0.0f;
        prime_antiderivative(m_curve.m_bias);
        set_latency_samples(static_cast<uint32_t>(m_oversampler.latency()));
    }

    // The parameters move once per block; the curve ramps from where they were to where they
    // are now.
    const Curve from = m_curve;
    const auto alpha = static_cast<float>(1.0 - std::exp(-static_cast<double>(num_samples) /
                                                         (k_smoothing_ms * 1e-3 * m_sample_rate)));
    const float drive_db = approach(m_drive_db, m_target_drive_db, alpha, k_drive_snap_db);
    const float asymmetry = approach(m_asymmetry, m_target_asymmetry, alpha, k_asymmetry_snap);
    if (drive_db != m_drive_db || asymmetry != m_asymmetry) {
        m_drive_db = drive_db;
        m_asymmetry = asymmetry;
        m_curve = curve_at(m_drive_db, m_asymmetry);
    }
    const Curve to = m_curve;

    const float mix_target = wanted ? 1.0f : 0.0f;
    const float mix_from = m_mix;
    const bool crossfading = mix_from != mix_target;
    const float mix_step = mix_target > mix_from ? m_mix_step : -m_mix_step;
    const size_t oversampled = num_samples * m_oversampler.factor();
    const std::span<float> high(m_oversampled.data(), oversampled);

    // ADAA's share of the curve's output moves towards on or off per oversampled sample.
    const float adaa_from = m_adaa_mix;
    const float adaa_target = m_target_antialiasing ? 1.0f : 0.0f;
    const float adaa_change = m_adaa_step * static_cast<float>(oversampled);
    const float adaa_to = adaa_target > adaa_from ? std::min(adaa_target, adaa_from + adaa_change)
                                                  : std::max(adaa_target, adaa_from - adaa_change);

    for (size_t channel = 0; channel < num_channels; ++channel) {
        const std::span<float> samples(buffer.get_write_pointer(channel) + offset, num_samples);
        if (crossfading) { std::ranges::copy(samples, m_dry.begin()); }
        m_oversampler.up(channel, samples, high);
        shape_block(high.data(),
                    oversampled,
                    from,
                    to,
                    m_antiderivative[channel],
                    adaa_from,
                    adaa_to);
        m_oversampler.down(channel, high, samples);
        if (!crossfading) { continue; }
        float mix = mix_from;
        for (size_t n = 0; n < num_samples; ++n) {
            mix = std::clamp(mix + mix_step, 0.0f, 1.0f);
            samples[n] = m_dry[n] + (mix * (samples[n] - m_dry[n]));
        }
    }

    m_adaa_mix = adaa_to;
    if (crossfading) {
        m_mix = std::clamp(mix_from + (mix_step * static_cast<float>(num_samples)), 0.0f, 1.0f);
    }
    if (!wanted && m_mix == 0.0f) {
        // Crossfaded out: the next block is the bypass.
        m_active = false;
        m_drive_db = 0.0f;
        set_latency_samples(0);
    }
}

void SaturatorImpl::shape_block(float* samples,
                                size_t num_samples,
                                const Curve& from,
                                const Curve& to,
                                AntiderivativeState& state,
                                float adaa_from,
                                float adaa_to) TANH_NONBLOCKING_FUNCTION {
    const float step = 1.0f / static_cast<float>(num_samples);
    const auto at = [&](float from_value, float to_value, size_t n) TANH_NONBLOCKING_FUNCTION {
        return from_value + ((to_value - from_value) * static_cast<float>(n + 1) * step);
    };

    if (adaa_from == 0.0f && adaa_to == 0.0f) {
        // The curve alone. The antiderivative's state follows the last argument, so ADAA comes
        // back without a transient.
        const float last_input = samples[num_samples - 1];
        if (from == to) {
            for (size_t n = 0; n < num_samples; ++n) {
                samples[n] = (std::tanh((to.m_gain * samples[n]) + to.m_bias) - to.m_tanh_bias) *
                             to.m_output;
            }
        } else {
            for (size_t n = 0; n < num_samples; ++n) {
                const float gain = at(from.m_gain, to.m_gain, n);
                const float bias = at(from.m_bias, to.m_bias, n);
                const float tanh_bias = at(from.m_tanh_bias, to.m_tanh_bias, n);
                samples[n] = (std::tanh((gain * samples[n]) + bias) - tanh_bias) *
                             at(from.m_output, to.m_output, n);
            }
        }
        state.m_last_v = (static_cast<double>(to.m_gain) * last_input) + to.m_bias;
        state.m_last_log_cosh = log_cosh(state.m_last_v);
        return;
    }

    double last_v = state.m_last_v;
    double last_log_cosh = state.m_last_log_cosh;
    const bool mixing = adaa_from != 1.0f || adaa_to != 1.0f;
    if (!mixing && from == to) {
        // ADAA alone at settled parameters.
        const double gain = to.m_gain;
        const double bias = to.m_bias;
        const double tanh_bias = to.m_tanh_bias;
        const double output = to.m_output;
        for (size_t n = 0; n < num_samples; ++n) {
            const double v = (gain * samples[n]) + bias;
            samples[n] = static_cast<float>(
                antiderivative_step(v, tanh_bias, last_v, last_log_cosh) * output);
        }
        state.m_last_v = last_v;
        state.m_last_log_cosh = last_log_cosh;
        return;
    }
    for (size_t n = 0; n < num_samples; ++n) {
        const float gain = at(from.m_gain, to.m_gain, n);
        const float bias = at(from.m_bias, to.m_bias, n);
        const float tanh_bias = at(from.m_tanh_bias, to.m_tanh_bias, n);
        const float output = at(from.m_output, to.m_output, n);
        const double v = (static_cast<double>(gain) * samples[n]) + bias;
        const auto antialiased =
            static_cast<float>(antiderivative_step(v, tanh_bias, last_v, last_log_cosh) * output);
        if (!mixing) {
            samples[n] = antialiased;
            continue;
        }
        const float plain = (std::tanh(static_cast<float>(v)) - tanh_bias) * output;
        samples[n] = plain + (at(adaa_from, adaa_to, n) * (antialiased - plain));
    }
    state.m_last_v = last_v;
    state.m_last_log_cosh = last_log_cosh;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::fx
