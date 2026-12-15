#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferOperations.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/dynamics/GainComputer.h>
#include <tanh/dsp/dynamics/MultibandDynamics.h>
#include <tanh/dsp/utils/BandSplitter.h>
#include <tanh/dsp/utils/Decibels.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/ParameterValue.h>
#include <tanh/dsp/utils/TimeConstant.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::dsp::dynamics {

namespace {

bool same_curve(const GainComputer& a, const GainComputer& b) {
    return a.m_threshold_db == b.m_threshold_db && a.m_ratio == b.m_ratio &&
           a.m_knee_db == b.m_knee_db && a.m_range_db == b.m_range_db;
}

}  // namespace

MultibandDynamicsImpl::MultibandDynamicsImpl() : BandSplitter(k_num_bands, k_crossover_order) {}

float MultibandDynamicsImpl::value(Parameter parameter,
                                   uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    return utils::sanitised(get_parameter_float(parameter, modulation_offset),
                            k_parameter_ranges[parameter]);
}

float MultibandDynamicsImpl::band_value(BandParameter parameter,
                                        size_t band,
                                        uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    utils::ParameterRange range = k_band_parameter_ranges[parameter];
    if (parameter == Attack || parameter == Release) {
        range.m_default = k_band_default_times_ms[parameter == Attack ? 0 : 1][band];
    }
    return utils::sanitised(get_band_parameter_float(parameter, band, modulation_offset), range);
}

float MultibandDynamicsImpl::get_crossover_parameter_float(size_t crossover,
                                                           uint32_t modulation_offset) {
    return value(crossover == 0 ? CrossoverLow : CrossoverHigh, modulation_offset);
}

float MultibandDynamicsImpl::floor_fade(float level_db) const TANH_NONBLOCKING_FUNCTION {
    return utils::smoothstep(m_noise_floor_db, m_noise_floor_db + k_noise_floor_fade_db, level_db);
}

float MultibandDynamicsImpl::curve_db(const Curves& curves,
                                      float level_db,
                                      float fade) TANH_NONBLOCKING_FUNCTION {
    float gain = 0.0f;
    if (curves.m_below_on) { gain += fade * curves.m_below.gain_db(level_db); }
    if (curves.m_above_on) { gain += curves.m_above.gain_db(level_db); }
    return gain;
}

void MultibandDynamicsImpl::set_detector_times(Detector& detector,
                                               float attack_ms,
                                               float release_ms) const TANH_NONBLOCKING_FUNCTION {
    if (attack_ms != detector.m_attack_ms) {
        detector.m_attack_pole = utils::one_pole_pole(attack_ms, m_sample_rate);
        detector.m_attack_ms = attack_ms;
    }
    if (release_ms != detector.m_release_ms) {
        detector.m_release_pole = utils::one_pole_pole(release_ms, m_sample_rate);
        detector.m_release_ms = release_ms;
    }
}

float MultibandDynamicsImpl::detect(Detector& detector,
                                    float peak_power) const TANH_NONBLOCKING_FUNCTION {
    // Hold, then release, on power.
    if (peak_power >= k_hold_refresh * detector.m_held_power) {
        detector.m_held_power = std::max(detector.m_held_power, peak_power);
        detector.m_hold_left = detector.m_hold_samples;
    } else if (detector.m_hold_left > 0) {
        --detector.m_hold_left;
    } else {
        detector.m_held_power =
            peak_power + (detector.m_release_pole * (detector.m_held_power - peak_power));
    }
    // Attack, on power: fast while the held power lies more than k_fast_attack_db above.
    const float held_power = detector.m_held_power;
    const float pole = held_power > k_fast_attack_ratio * detector.m_power
                           ? std::min(detector.m_attack_pole, m_fast_attack_pole)
                           : detector.m_attack_pole;
    detector.m_power = held_power + (pole * (detector.m_power - held_power));
    // Flushed like EnvelopeFollower, so it never lingers in the subnormal range.
    if (detector.m_power < k_min_power) { detector.m_power = 0.0f; }
    if (detector.m_held_power < k_min_power) { detector.m_held_power = 0.0f; }
    detector.m_level_db = utils::power_to_db(detector.m_power);
    return detector.m_level_db;
}

void MultibandDynamicsImpl::read_parameters(uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    m_amount.set_target_value(value(Amount, modulation_offset));
    m_input_gain.set_target_value(utils::db_to_gain(value(InputGain, modulation_offset)));
    m_output_gain.set_target_value(utils::db_to_gain(value(OutputGain, modulation_offset)));
    m_noise_floor_db = value(NoiseFloor, modulation_offset);
    const float time = value(Time, modulation_offset);
    const float reference_db = value(ReferenceLevel, modulation_offset);
    const bool auto_makeup = value(AutoMakeup, modulation_offset) > 0.5f;
    const float knee_db = value(Knee, modulation_offset);
    const float upward_range_db = value(UpwardRange, modulation_offset);
    const float downward_range_db = value(DownwardRange, modulation_offset);

    const double lookahead_samples =
        std::min(utils::ms_to_samples(value(Lookahead, modulation_offset), m_sample_rate),
                 static_cast<double>(max_latency_samples()));
    const auto lookahead = static_cast<size_t>(std::lround(lookahead_samples));
    set_latency_samples(static_cast<uint32_t>(lookahead));

    bool any_solo = false;
    for (size_t b = 0; b < k_num_bands; ++b) {
        Band& band = m_bands[b];
        const Curves curves{
            .m_below = {.m_threshold_db = band_value(BelowThreshold, b, modulation_offset),
                        .m_ratio = band_value(BelowRatio, b, modulation_offset),
                        .m_knee_db = knee_db,
                        .m_range_db = upward_range_db,
                        .m_mode = DynamicsMode::UpwardCompression},
            .m_above = {.m_threshold_db = band_value(AboveThreshold, b, modulation_offset),
                        .m_ratio = band_value(AboveRatio, b, modulation_offset),
                        .m_knee_db = knee_db,
                        .m_range_db = downward_range_db,
                        .m_mode = DynamicsMode::DownwardCompression},
            .m_below_on = band_value(BypassBelow, b, modulation_offset) <= 0.5f,
            .m_above_on = band_value(BypassAbove, b, modulation_offset) <= 0.5f};
        const bool changed = !same_curve(curves.m_below, band.m_curves.m_below) ||
                             !same_curve(curves.m_above, band.m_curves.m_above) ||
                             curves.m_below_on != band.m_curves.m_below_on ||
                             curves.m_above_on != band.m_curves.m_above_on;
        if (changed) {
            // The new curves start from the gain the band has now, at its level; the difference
            // fades out, from wherever an earlier change's fade has got to.
            const float level_db = band.m_detector.m_level_db;
            const float fade = floor_fade(level_db);
            const float before_db =
                curve_db(band.m_curves, level_db, fade) + band.m_curve_offset.get_smoothed_value(0);
            band.m_curves = curves;
            band.m_curve_offset.set_current_and_target_value(before_db -
                                                             curve_db(curves, level_db, fade));
            band.m_curve_offset.set_target_value(0.0f);
        }
        band.m_solo = band_value(Solo, b, modulation_offset) > 0.5f;
        any_solo = any_solo || band.m_solo;
        band.m_gain.set_target_value(band_value(Gain, b, modulation_offset));
        band.m_makeup.set_target_value(
            auto_makeup ? -curve_db(band.m_curves, reference_db, floor_fade(reference_db)) : 0.0f);
        set_detector_times(band.m_detector,
                           band_value(Attack, b, modulation_offset) * time,
                           band_value(Release, b, modulation_offset) * time);
        band.m_lookahead.set_delay_samples(lookahead);
    }
    for (Band& band : m_bands) {
        band.m_level.set_target_value(!any_solo || band.m_solo ? 1.0f : 0.0f);
    }
}

void MultibandDynamicsImpl::prepare(const double& sample_rate,
                                    const size_t& samples_per_block,
                                    const size_t& num_channels) {
    BandSplitter::prepare(sample_rate, samples_per_block, num_channels);
    m_sample_rate = sample_rate;
    m_fast_attack_pole = utils::one_pole_pole(k_fast_attack_ms, sample_rate);
    m_band.resize(num_channels, samples_per_block);
    m_input_gains.resize(1, samples_per_block);
    m_amounts.resize(1, samples_per_block);
    m_gains.resize(1, samples_per_block);
    m_amount.reset(sample_rate, k_ramp_seconds);
    m_input_gain.reset(sample_rate, k_ramp_seconds);
    m_output_gain.reset(sample_rate, k_ramp_seconds);

    const auto max_lookahead =
        static_cast<uint32_t>(std::ceil(utils::ms_to_samples(k_max_lookahead_ms, sample_rate)));
    set_max_latency_samples(max_lookahead);
    for (size_t b = 0; b < k_num_bands; ++b) {
        Band& band = m_bands[b];
        // Times set before are recomputed at this sample rate by read_parameters().
        band.m_detector.m_attack_ms = -1.0f;
        band.m_detector.m_release_ms = -1.0f;
        band.m_detector.m_hold_samples = static_cast<uint32_t>(
            std::lround(utils::ms_to_samples(k_band_hold_ms[b], sample_rate)));
        band.m_level.reset(sample_rate, k_ramp_seconds);
        band.m_makeup.reset(sample_rate, k_ramp_seconds);
        band.m_gain.reset(sample_rate, k_ramp_seconds);
        band.m_curve_offset.reset(sample_rate, k_ramp_seconds);
        band.m_lookahead.set_max_delay_samples(max_lookahead);
        band.m_lookahead.set_crossfade_samples(
            static_cast<size_t>(std::lround(k_ramp_seconds * sample_rate)));
        band.m_lookahead.prepare(sample_rate, samples_per_block, num_channels);
    }
    read_parameters(0);
    // The crossovers too, so reset() snaps the splitter to them: otherwise the first block
    // glides over k_smoothing_seconds from BandSplitter's built-in frequencies.
    read_crossover_parameters(0);
    reset();
}

void MultibandDynamicsImpl::reset() TANH_NONBLOCKING_FUNCTION {
    BandSplitter::reset();
    m_amount.set_current_and_target_value(m_amount.get_target_value());
    m_input_gain.set_current_and_target_value(m_input_gain.get_target_value());
    m_output_gain.set_current_and_target_value(m_output_gain.get_target_value());
    for (size_t b = 0; b < k_num_bands; ++b) {
        Band& band = m_bands[b];
        band.m_detector.m_held_power = 0.0f;
        band.m_detector.m_hold_left = 0;
        band.m_detector.m_power = 0.0f;
        band.m_detector.m_level_db = utils::k_min_db;
        band.m_lookahead.reset();
        band.m_curve_offset.set_current_and_target_value(0.0f);
        band.m_level.set_current_and_target_value(band.m_level.get_target_value());
        band.m_makeup.set_current_and_target_value(band.m_makeup.get_target_value());
        band.m_gain.set_current_and_target_value(band.m_gain.get_target_value());
        band.m_last_gain_db = 0.0f;
        m_meters[b].m_level_db.store(utils::k_min_db, std::memory_order_relaxed);
        m_meters[b].m_gain_db.store(0.0f, std::memory_order_relaxed);
    }
}

void MultibandDynamicsImpl::process(thl::core::BufferView buffer,
                                    uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION {
    process_with_dry(buffer, modulation_offset, {});
}

void MultibandDynamicsImpl::process_with_dry(thl::core::BufferView buffer,
                                             uint32_t modulation_offset,
                                             thl::core::BufferView dry) TANH_NONBLOCKING_FUNCTION {
    const bool with_dry = dry.get_num_channels() > 0;
    assert(!with_dry || (dry.get_num_channels() == buffer.get_num_channels() &&
                         dry.get_num_samples() == buffer.get_num_samples()));
    const size_t num_samples = buffer.get_num_samples();
    const size_t channels = buffer.get_num_channels();
    assert(num_samples <= m_input_gains.get_num_samples());

    // A non-finite sample would leave the crossovers' states non-finite for good.
    for (size_t ch = 0; ch < channels; ++ch) {
        float* samples = buffer.get_write_pointer(ch);
        for (size_t i = 0; i < num_samples; ++i) {
            if (!std::isfinite(samples[i])) { samples[i] = 0.0f; }
        }
    }

    read_parameters(modulation_offset);
    read_crossover_parameters(modulation_offset);

    // The glides shared by all bands, once for the block.
    float* input_gains = m_input_gains.get_write_pointer(0);
    float* amounts = m_amounts.get_write_pointer(0);
    for (size_t i = 0; i < num_samples; ++i) {
        input_gains[i] = m_input_gain.get_smoothed_value();
        amounts[i] = m_amount.get_smoothed_value();
    }

    process_band(buffer, 0);
    if (with_dry) { thl::core::BufferOperations::copy(dry, buffer); }
    process_band_dynamics(buffer, 0);

    const thl::core::BufferView band = thl::core::BufferView(m_band).sub_block(0, num_samples);
    for (size_t band_index = 1; band_index < k_num_bands; ++band_index) {
        process_band(band, band_index);
        if (with_dry) { thl::core::BufferOperations::add(dry, band); }
        process_band_dynamics(band, band_index);
        thl::core::BufferOperations::add(buffer, band);
    }

    for (size_t i = 0; i < num_samples; ++i) {
        const float gain = m_output_gain.get_smoothed_value();
        for (size_t ch = 0; ch < channels; ++ch) { buffer.get_write_pointer(ch)[i] *= gain; }
    }
}

void MultibandDynamicsImpl::process_band_dynamics(thl::core::BufferView band_buffer,
                                                  size_t band_index) TANH_NONBLOCKING_FUNCTION {
    Band& band = m_bands[band_index];
    const size_t num_samples = band_buffer.get_num_samples();
    const size_t channels = band_buffer.get_num_channels();
    const float* input_gains = m_input_gains.get_read_pointer(0);
    const float* amounts = m_amounts.get_read_pointer(0);
    float* gains = m_gains.get_write_pointer(0);

    // The gain per sample, from the band as it comes in.
    float level_db = band.m_detector.m_level_db;
    float level = 1.0f;
    for (size_t i = 0; i < num_samples; ++i) {
        const float input_gain = input_gains[i];

        // The channels' largest peak after the input gain, through the band's detector.
        float peak = 0.0f;
        for (size_t ch = 0; ch < channels; ++ch) {
            peak = std::max(peak, std::abs(band_buffer.get_read_pointer(ch)[i]));
        }
        // Clamped, so a huge sample's square cannot overflow and leave the detector NaN.
        const float peak_gain = std::min(peak * input_gain, k_max_peak);
        level_db = detect(band.m_detector, peak_gain * peak_gain);

        // Near the noise floor neither the upward gain nor the makeup lifts the band.
        const float fade = floor_fade(level_db);
        const float curves_db =
            curve_db(band.m_curves, level_db, fade) + band.m_curve_offset.get_smoothed_value();
        const float makeup_db = fade * band.m_makeup.get_smoothed_value();
        band.m_last_gain_db =
            (amounts[i] * (curves_db + makeup_db)) + band.m_gain.get_smoothed_value();

        level = band.m_level.get_smoothed_value();
        gains[i] = utils::db_to_gain(band.m_last_gain_db) * level * input_gain;
    }

    // The band's audio, delayed by the lookahead, times the gain.
    band.m_lookahead.process(band_buffer);
    for (size_t ch = 0; ch < channels; ++ch) {
        float* samples = band_buffer.get_write_pointer(ch);
        for (size_t i = 0; i < num_samples; ++i) { samples[i] *= gains[i]; }
    }

    m_meters[band_index].m_level_db.store(level_db, std::memory_order_relaxed);
    m_meters[band_index].m_gain_db.store(band.m_last_gain_db + utils::gain_to_db(level),
                                         std::memory_order_relaxed);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::dynamics
