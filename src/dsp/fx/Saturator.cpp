#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferOperations.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/BaseProcessor.h>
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
    // The bias grows with the drive from 0: at 0 dB it vanishes (the saturation does not).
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
    return curve_at(drive_db, sanitise(asymmetry, 1.0f)).apply(x);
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
    if (m_filter == utils::Oversampler::Filter::LowLatency) {
        m_dry_oversampler.prepare(m_factor, num_channels, samples_per_block, m_filter);
        m_dry_last.assign(num_channels, 0.0f);
    }
    set_max_latency_samples(reported_latency());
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

uint32_t SaturatorImpl::reported_latency() const {
    return m_filter == utils::Oversampler::Filter::LinearPhase
               ? static_cast<uint32_t>(m_oversampler.latency())
               : 0;
}

void SaturatorImpl::reset() TANH_NONBLOCKING_FUNCTION {
    m_oversampler.reset();
    m_dry_oversampler.reset();
    std::ranges::fill(m_dry_last, 0.0f);
    m_drive_db = m_target_drive_db;
    m_asymmetry = m_target_asymmetry;
    m_curve = curve_at(m_drive_db, m_asymmetry);
    m_active = m_target_drive_db > 0.0f;
    m_mix = m_active ? 1.0f : 0.0f;
    m_adaa_mix = m_target_antialiasing ? 1.0f : 0.0f;
    prime_antiderivative(m_curve.m_bias);
    set_latency_samples(m_active ? reported_latency() : 0);
}

void SaturatorImpl::process(thl::core::BufferView buffer,
                            uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    if (m_max_block == 0) { return; }  // not prepared
    read_parameters(modulation_offset);
    const size_t num_channels = std::min(buffer.get_num_channels(), m_oversampler.num_channels());
    const size_t num_samples = buffer.get_num_samples();
    for (size_t offset = 0; offset < num_samples; offset += m_max_block) {
        process_block(buffer,
                      nullptr,
                      num_channels,
                      offset,
                      std::min(m_max_block, num_samples - offset));
    }
}

void SaturatorImpl::process_with_dry(thl::core::BufferView buffer,
                                     uint32_t modulation_offset,
                                     thl::core::BufferView dry) TANH_NONBLOCKING_FUNCTION {
    if (m_filter == utils::Oversampler::Filter::LinearPhase || dry.get_num_channels() == 0 ||
        m_max_block == 0) {
        BaseProcessor::process_with_dry(buffer, modulation_offset, dry);
        return;
    }
    // The dry starts as the input (what it stays in the bypass); process_block() takes it through
    // the dry chain wherever the curve runs.
    thl::core::BufferOperations::copy(dry, buffer);
    read_parameters(modulation_offset);
    const size_t num_channels =
        std::min({buffer.get_num_channels(), dry.get_num_channels(), m_oversampler.num_channels()});
    const size_t num_samples = std::min(buffer.get_num_samples(), dry.get_num_samples());
    for (size_t offset = 0; offset < num_samples; offset += m_max_block) {
        process_block(buffer,
                      &dry,
                      num_channels,
                      offset,
                      std::min(m_max_block, num_samples - offset));
    }
}

void SaturatorImpl::process_block(thl::core::BufferView& buffer,
                                  thl::core::BufferView* dry,
                                  size_t num_channels,
                                  size_t offset,
                                  size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    const bool drive_on = m_target_drive_db > 0.0f;
    if (!m_active) {
        if (!drive_on) { return; }  // the bypass: nothing touched
        // Out of the bypass: the filters start from silence and the curve from Drive 0, while
        // the output crossfades from the dry input to it.
        m_oversampler.reset();
        m_dry_oversampler.reset();
        std::ranges::fill(m_dry_last, 0.0f);
        m_active = true;
        m_mix = 0.0f;
        m_drive_db = 0.0f;
        m_asymmetry = m_target_asymmetry;
        m_curve = curve_at(m_drive_db, m_asymmetry);
        m_adaa_mix = m_target_antialiasing ? 1.0f : 0.0f;
        prime_antiderivative(m_curve.m_bias);
        set_latency_samples(reported_latency());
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

    const float mix_target = drive_on ? 1.0f : 0.0f;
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
        if (dry != nullptr) {
            // The dry chain: the same filters and the curve's linear part, its two-point
            // evaluation (the curve's slope at rest is 1).
            const std::span<float> dry_samples(dry->get_write_pointer(channel) + offset,
                                               num_samples);
            m_dry_oversampler.up(channel, dry_samples, high);
            float last = m_dry_last[channel];
            for (float& x : high) {
                const float current = x;
                x = 0.5f * (current + last);
                last = current;
            }
            m_dry_last[channel] = last;
            m_dry_oversampler.down(channel, high, dry_samples);
            if (crossfading) {
                float mix = mix_from;
                for (size_t n = 0; n < num_samples; ++n) {
                    mix = std::clamp(mix + mix_step, 0.0f, 1.0f);
                    dry_samples[n] = m_dry[n] + (mix * (dry_samples[n] - m_dry[n]));
                }
            }
        }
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
    if (!drive_on && m_mix == 0.0f) {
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
    const auto t_at = [step](size_t n)
                          TANH_NONBLOCKING_FUNCTION { return static_cast<float>(n + 1) * step; };

    if (adaa_from == 0.0f && adaa_to == 0.0f) {
        // The curve alone, at the midpoint of consecutive arguments: ADAA's half-sample delay
        // and its response to a quiet signal. The antiderivative's state follows the last
        // argument, so ADAA comes back without a transient.
        auto last = static_cast<float>(state.m_last_v);
        if (from == to) {
            for (size_t n = 0; n < num_samples; ++n) {
                const float v = to.argument(samples[n]);
                samples[n] = to.at_argument(0.5f * (v + last));
                last = v;
            }
        } else {
            for (size_t n = 0; n < num_samples; ++n) {
                const Curve curve = Curve::lerp(from, to, t_at(n));
                const float v = curve.argument(samples[n]);
                samples[n] = curve.at_argument(0.5f * (v + last));
                last = v;
            }
        }
        state.m_last_v = last;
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
        const float t = t_at(n);
        const Curve curve = Curve::lerp(from, to, t);
        const double v = (static_cast<double>(curve.m_gain) * samples[n]) + curve.m_bias;
        const auto midpoint = static_cast<float>(0.5 * (v + last_v));
        const auto antialiased = static_cast<float>(
            antiderivative_step(v, curve.m_tanh_bias, last_v, last_log_cosh) * curve.m_output);
        if (!mixing) {
            samples[n] = antialiased;
            continue;
        }
        const float plain = curve.at_argument(midpoint);
        samples[n] = plain + ((adaa_from + ((adaa_to - adaa_from) * t)) * (antialiased - plain));
    }
    state.m_last_v = last_v;
    state.m_last_log_cosh = last_log_cosh;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::fx
