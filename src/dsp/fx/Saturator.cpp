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

// Points over one period of the reference sine for compensation(): the curve's output is
// periodic and smooth, so the midpoint rule converges fast.
constexpr int k_compensation_points = 64;

// Within this of its target a smoothed value takes the target, and the ramps end.
constexpr float k_drive_snap_db = 1e-4f;
constexpr float k_asymmetry_snap = 1e-5f;

float sanitise(float value, float max) TANH_NONBLOCKING_FUNCTION {
    if (std::isnan(value)) { return 0.0f; }
    return std::clamp(value, 0.0f, max);
}

/// The AC RMS of the curve (without its output gain) for a sine of peak k_reference_level.
double reference_rms(double gain, double bias) TANH_NONBLOCKING_FUNCTION {
    const double tanh_bias = std::tanh(bias);
    double sum = 0.0;
    double sum_of_squares = 0.0;
    for (int i = 0; i < k_compensation_points; ++i) {
        const double phase = 2.0 * std::numbers::pi * (static_cast<double>(i) + 0.5) /
                             static_cast<double>(k_compensation_points);
        const double y =
            std::tanh((gain * SaturatorImpl::k_reference_level * std::sin(phase)) + bias) -
            tanh_bias;
        sum += y;
        sum_of_squares += y * y;
    }
    const double mean = sum / k_compensation_points;
    return std::sqrt(std::max((sum_of_squares / k_compensation_points) - (mean * mean), 0.0));
}

float approach(float value, float target, float alpha, float snap) TANH_NONBLOCKING_FUNCTION {
    value += (target - value) * alpha;
    return std::abs(target - value) < snap ? target : value;
}

}  // namespace

SaturatorImpl::SaturatorImpl(utils::Oversampler::Factor factor) : m_factor(factor) {}

SaturatorImpl::Curve SaturatorImpl::curve_at(float drive_db,
                                             float asymmetry) TANH_NONBLOCKING_FUNCTION {
    Curve curve;
    curve.m_gain = std::pow(10.0f, drive_db / 20.0f);
    curve.m_bias = asymmetry * k_max_bias;
    curve.m_tanh_bias = std::tanh(curve.m_bias);
    const double rms = reference_rms(curve.m_gain, curve.m_bias);
    const double reference_rms_in = k_reference_level / std::numbers::sqrt2;
    curve.m_output = rms > 0.0 ? static_cast<float>(reference_rms_in / rms) : 1.0f;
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
    m_oversampler.prepare(m_factor, num_channels, samples_per_block);
    m_oversampled.assign(samples_per_block * m_oversampler.factor(), 0.0f);
    m_dry.assign(samples_per_block, 0.0f);
    m_mix_step = static_cast<float>(1.0 / std::max(1.0, k_crossfade_ms * 1e-3 * sample_rate));
    set_max_latency_samples(static_cast<uint32_t>(m_oversampler.latency()));
    read_parameters(0);
    reset();
}

void SaturatorImpl::read_parameters(uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    m_target_drive_db = sanitise(get_parameter_float(Drive, modulation_offset), k_max_drive_db);
    m_target_asymmetry = sanitise(get_parameter_float(Asymmetry, modulation_offset), 1.0f);
}

void SaturatorImpl::reset() TANH_NONBLOCKING_FUNCTION {
    m_oversampler.reset();
    m_drive_db = m_target_drive_db;
    m_asymmetry = m_target_asymmetry;
    m_curve = curve_at(m_drive_db, m_asymmetry);
    m_active = m_target_drive_db > 0.0f;
    m_mix = m_active ? 1.0f : 0.0f;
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

    for (size_t channel = 0; channel < num_channels; ++channel) {
        const std::span<float> samples(buffer.get_write_pointer(channel) + offset, num_samples);
        if (crossfading) { std::ranges::copy(samples, m_dry.begin()); }
        m_oversampler.up(channel, samples, high);
        shape_block(high.data(), oversampled, from, to);
        m_oversampler.down(channel, high, samples);
        if (!crossfading) { continue; }
        float mix = mix_from;
        for (size_t n = 0; n < num_samples; ++n) {
            mix = std::clamp(mix + mix_step, 0.0f, 1.0f);
            samples[n] = m_dry[n] + (mix * (samples[n] - m_dry[n]));
        }
    }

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
                                const Curve& to) const TANH_NONBLOCKING_FUNCTION {
    if (from == to) {
        for (size_t n = 0; n < num_samples; ++n) {
            samples[n] =
                (std::tanh((to.m_gain * samples[n]) + to.m_bias) - to.m_tanh_bias) * to.m_output;
        }
        return;
    }
    const float step = 1.0f / static_cast<float>(num_samples);
    for (size_t n = 0; n < num_samples; ++n) {
        const float t = static_cast<float>(n + 1) * step;
        const float gain = from.m_gain + ((to.m_gain - from.m_gain) * t);
        const float bias = from.m_bias + ((to.m_bias - from.m_bias) * t);
        const float tanh_bias = from.m_tanh_bias + ((to.m_tanh_bias - from.m_tanh_bias) * t);
        const float output = from.m_output + ((to.m_output - from.m_output) * t);
        samples[n] = (std::tanh((gain * samples[n]) + bias) - tanh_bias) * output;
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::fx
