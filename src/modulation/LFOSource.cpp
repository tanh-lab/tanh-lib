#include "tanh/modulation/LFOSource.h"

#include <tanh/core/Numbers.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

using namespace thl::modulation;

void LFOSourceImpl::prepare(double sample_rate, size_t samples_per_block, uint32_t voice_count) {
    m_sample_rate = sample_rate;
    m_phase_increment = static_cast<float>(get_parameter<float>(Frequency) / sample_rate);
    resize_buffers(samples_per_block, voice_count);
    m_samples_until_update = 0;

    // Fully ramped in by default — a freshly-prepared LFO is "live" unless the
    // owner explicitly resets fade-in (e.g. on activation transition).
    m_fade_in_value = 1.0f;
    m_held_initialized = false;
    m_noise_prev = next_random();
    m_noise_from = next_random();
    m_noise_to = next_random();
    m_noise_next = next_random();
    m_smoothed_value = 0.0f;
    m_gain_window = -1.0f;
    // Hann weights at the tap centres (none is zero, so every tap counts).
    for (size_t j = 0; j < k_smooth_taps; ++j) {
        const float t = (static_cast<float>(j) + 0.5f) / static_cast<float>(k_smooth_taps);
        const float s = std::sin(std::numbers::pi_v<float> * t);
        m_smooth_weights[j] = s * s;
    }
    m_cycle_valid = false;

    m_phase_atomic.store(m_phase, std::memory_order_relaxed);
    m_fade_in_atomic.store(m_fade_in_value, std::memory_order_relaxed);
}

void LFOSourceImpl::reset_fade_in() {
    m_fade_in_value = 0.0f;
}

void LFOSourceImpl::ensure_held() {
    if (m_held_initialized) { return; }
    m_held_value = next_random();
    m_held_prev = m_held_value;
    m_held_next = next_random();
    m_held_initialized = true;
}

void LFOSourceImpl::start_new_cycle() {
    ensure_held();
    m_held_prev = m_held_value;
    m_held_value = m_held_next;
    m_held_next = next_random();
    m_noise_prev = m_noise_from;
    m_noise_from = m_noise_to;
    m_noise_to = m_noise_next;
    m_noise_next = next_random();
}

namespace {
constexpr float k_max_smooth_window = 0.5f;  // cycles

float wrap01(float x) {
    return x - std::floor(x);
}

float ease(float from, float to, float t) {
    return from + (to - from) * (0.5f - 0.5f * std::cos(t * std::numbers::pi_v<float>));
}
}  // namespace

float LFOSourceImpl::shape_at(float rel,
                              LFOWaveform waveform,
                              float phase_offset,
                              float pulse_width) const {
    const float k = std::floor(rel);
    const float local = rel - k;
    switch (waveform) {
        case LFOWaveform::SampleAndHold:
            if (k < 0.0f) { return m_held_prev; }
            return k > 0.0f ? m_held_next : m_held_value;
        case LFOWaveform::Noise:
            if (k < 0.0f) { return ease(m_noise_prev, m_noise_from, local); }
            if (k > 0.0f) { return ease(m_noise_to, m_noise_next, local); }
            return ease(m_noise_from, m_noise_to, local);
        case LFOWaveform::Steps:
        case LFOWaveform::Table:
            return sample_table(wrap01(local + phase_offset), waveform == LFOWaveform::Table);
        default: return generate_sample_basic(wrap01(local + phase_offset), waveform, pulse_width);
    }
}

float LFOSourceImpl::windowed_at(float rel,
                                 float window,
                                 LFOWaveform waveform,
                                 float phase_offset,
                                 float pulse_width) const {
    float sum = 0.0f;
    float weights = 0.0f;
    for (size_t j = 0; j < k_smooth_taps; ++j) {
        const float t = (static_cast<float>(j) + 0.5f) / static_cast<float>(k_smooth_taps);
        const float w = m_smooth_weights[j];
        sum += w * shape_at(rel + (t - 0.5f) * window, waveform, phase_offset, pulse_width);
        weights += w;
    }
    return weights > 0.0f ? sum / weights : shape_at(rel, waveform, phase_offset, pulse_width);
}

float LFOSourceImpl::smooth_gain(LFOWaveform waveform, float window, float pulse_width) {
    if (waveform == m_gain_waveform && window == m_gain_window &&
        pulse_width == m_gain_pulse_width) {
        return m_gain;
    }
    // Where the raw shape peaks (Saw: just before its drop, SawDown just after
    // its jump; the window's centre sits half a window inside).
    float peak = -1.0f;
    switch (waveform) {
        case LFOWaveform::Sine:
        case LFOWaveform::Triangle: peak = 0.25f; break;
        case LFOWaveform::Saw: peak = 1.0f - 0.5f * window; break;
        case LFOWaveform::SawDown: peak = 0.5f * window; break;
        case LFOWaveform::Square: peak = 0.5f * std::clamp(pulse_width, 0.0f, 1.0f); break;
        default: break;  // random / table shapes have no fixed peak
    }
    float gain = 1.0f;
    if (peak >= 0.0f) {
        const float level = std::abs(windowed_at(peak, window, waveform, 0.0f, pulse_width));
        gain = level > 1e-3f ? 1.0f / level : 1.0f;
    }
    m_gain_waveform = waveform;
    m_gain_window = window;
    m_gain_pulse_width = pulse_width;
    m_gain = gain;
    return gain;
}

float LFOSourceImpl::next_random() {
    // xorshift32
    uint32_t x = m_prng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m_prng_state = x;
    // Map to [-1, +1].
    return (static_cast<float>(x) / static_cast<float>(UINT32_MAX)) * 2.0f - 1.0f;
}

float LFOSourceImpl::generate_sample_basic(float phase, LFOWaveform waveform, float pulse_width) {
    constexpr float k_two_pi = 2.0f * std::numbers::pi_v<float>;

    switch (waveform) {
        case LFOWaveform::Sine: return std::sin(phase * k_two_pi);

        case LFOWaveform::Triangle:
            if (phase < 0.25f) { return phase * 4.0f; }
            if (phase < 0.75f) { return 2.0f - phase * 4.0f; }
            return phase * 4.0f - 4.0f;

        case LFOWaveform::Saw: return 2.0f * phase - 1.0f;

        case LFOWaveform::SawDown: return 1.0f - 2.0f * phase;

        case LFOWaveform::Square: {
            const float pw = std::clamp(pulse_width, 0.0f, 1.0f);
            return phase < pw ? 1.0f : -1.0f;
        }

        // SampleAndHold, Noise, Steps and Table carry state or read the
        // host's table, so process() handles them.
        default: return 0.0f;
    }
}

void LFOSourceImpl::set_phase(double phase) noexcept {
    double cycle = std::floor(phase);
    double wrapped = phase - cycle;
    if (wrapped >= 1.0) {  // floor() rounding just below an integer
        wrapped = 0.0;
        cycle += 1.0;
    }
    const auto target_cycle = static_cast<int64_t>(cycle);
    if (m_cycle_valid && target_cycle == m_cycle - 1) {
        // process() wrapped just before the target (its phase ran a hair ahead) and
        // latched the new cycle's value already: stay at the new cycle's start rather
        // than rewind, or the next sample would wrap and latch a second value.
        m_phase = 0.0f;
        return;
    }
    // A new cycle that process() did not wrap into (the snap crossed the wrap, or the
    // timeline jumped) latches the S&H value.
    if (m_cycle_valid && target_cycle != m_cycle) { start_new_cycle(); }
    m_cycle = target_cycle;
    m_cycle_valid = true;
    m_phase = static_cast<float>(wrapped);
    m_samples_until_update = 0;
}

void LFOSourceImpl::restart_cycle(double phase) noexcept {
    const double cycle = std::floor(phase);
    start_new_cycle();
    m_cycle = static_cast<int64_t>(cycle);
    m_cycle_valid = true;
    m_phase = std::clamp(static_cast<float>(phase - cycle), 0.0f, std::nextafter(1.0f, 0.0f));
    m_samples_until_update = 0;
}

float LFOSourceImpl::sample_table(float phase, bool interpolate) const {
    const size_t n = table_size();
    if (n == 0) { return 0.0f; }
    const float x = std::clamp(phase, 0.0f, 1.0f) * static_cast<float>(n);
    const auto i = std::min(static_cast<size_t>(x), n - 1);
    const auto at = [this, n](size_t k) { return std::clamp(table_value(k % n), -1.0f, 1.0f); };
    const float p1 = at(i);
    if (!interpolate) { return p1; }
    // Catmull-Rom through the entries (wrapping): a smooth curve that passes
    // through every entry, so a few drawn points read as a rounded shape.
    const float p0 = at(i + n - 1);
    const float p2 = at(i + 1);
    const float p3 = at(i + 2);
    const float t = x - static_cast<float>(i);
    const float t2 = t * t;
    const float v =
        0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t2 * t);
    return std::clamp(v, -1.0f, 1.0f);
}

void LFOSourceImpl::process(size_t num_samples, size_t offset) {
    for (size_t i = offset; i < offset + num_samples; ++i) {
        const auto sample_idx = static_cast<uint32_t>(i);

        const float freq = get_parameter<float>(Frequency, sample_idx);
        m_phase_increment = static_cast<float>(freq / m_sample_rate);

        if (m_samples_until_update == 0) {
            const auto decimation =
                static_cast<uint32_t>(get_parameter<int>(Decimation, sample_idx));
            const auto waveform =
                static_cast<LFOWaveform>(get_parameter<int>(Waveform, sample_idx));
            const float phase_offset = get_parameter<float>(PhaseOffset, sample_idx);
            const float bias = get_parameter<float>(Bias, sample_idx);
            const float pulse_width = get_parameter<float>(PulseWidth, sample_idx);
            const float depth = get_parameter<float>(Depth, sample_idx);
            const auto polarity =
                static_cast<LFOPolarity>(get_parameter<int>(Polarity, sample_idx));
            const float smooth = get_parameter<float>(Smooth, sample_idx);
            const float fade_in_s = get_parameter<float>(FadeIn, sample_idx);

            // Effective phase with offset, wrapped to [0, 1).
            float eff_phase = m_phase + phase_offset;
            eff_phase -= std::floor(eff_phase);

            const auto step_samples = static_cast<float>(decimation == 0 ? 1 : decimation);
            if (waveform == LFOWaveform::SampleAndHold) { ensure_held(); }

            if (waveform == LFOWaveform::Steps) {
                // Steps glide: a one-pole slew toward each step (tau up to
                // ~1 s), stepped at the decimation rate.
                const float raw = sample_table(eff_phase, false);
                const float tau_samples =
                    std::max(1.0f, smooth * static_cast<float>(m_sample_rate));
                const float alpha = 1.0f - std::exp(-step_samples / tau_samples);
                m_smoothed_value =
                    smooth <= 0.0f ? raw : m_smoothed_value + alpha * (raw - m_smoothed_value);
            } else {
                // Smooth rounds the shape: a centred average over up to half a
                // cycle, so the LFO keeps its timing whatever the rate, and a
                // periodic shape is scaled back to its full swing. S&H and
                // Noise follow the unoffset phase, like their latch.
                const float window = std::clamp(smooth, 0.0f, 1.0f) * k_max_smooth_window;
                const bool random =
                    waveform == LFOWaveform::SampleAndHold || waveform == LFOWaveform::Noise;
                if (window <= 0.0f) {
                    m_smoothed_value = shape_at(m_phase, waveform, phase_offset, pulse_width);
                } else {
                    m_smoothed_value =
                        windowed_at(m_phase, window, waveform, phase_offset, pulse_width) *
                        (random ? 1.0f : smooth_gain(waveform, window, pulse_width));
                }
            }

            // Bias + polarity mapping.
            float shaped = m_smoothed_value + bias;
            if (polarity == LFOPolarity::Unipolar) { shaped = shaped * 0.5f + 0.5f; }

            // Depth scale + fade-in envelope (linear ramp 0 -> 1 over
            // fade_in_s seconds; instant when fade_in_s <= 0).
            if (m_fade_in_value < 1.0f) {
                if (fade_in_s <= 0.0f) {
                    m_fade_in_value = 1.0f;
                } else {
                    // Advance by `step_samples` worth of fade per update so
                    // the ramp completes in `fade_in_s` seconds regardless
                    // of decimation.
                    const float per_sample = 1.0f / (fade_in_s * static_cast<float>(m_sample_rate));
                    m_fade_in_value = std::min(1.0f, m_fade_in_value + per_sample * step_samples);
                }
            }

            // Hard clip to [-1, 1]. Bias and depth can together push the
            // shaped signal past unity (e.g. bias=+1 with depth=1 → peaks
            // at +2). Clipping here keeps the LFO output within its
            // documented range so downstream routings — and the JS
            // visualisation — never see out-of-bounds samples.
            m_last_output = std::clamp(shaped * depth * m_fade_in_value, -1.0f, 1.0f);
            m_samples_until_update = decimation == 0 ? 1 : decimation;
            record_change_point(sample_idx);
        }
        --m_samples_until_update;

        m_output_buffer[i] = m_last_output;

        // Advance phase. On wrap, latch a new S&H value so subsequent
        // decimation ticks pick up the new held value.
        const float prev_phase = m_phase;
        m_phase += m_phase_increment;
        if (m_phase >= 1.0f) {
            m_phase -= 1.0f;
            start_new_cycle();
            ++m_cycle;
        } else if (m_phase < prev_phase) {
            // Defensive: handle negative-frequency wrap.
            start_new_cycle();
            --m_cycle;
        }
    }

    m_phase_atomic.store(m_phase, std::memory_order_relaxed);
    m_fade_in_atomic.store(m_fade_in_value, std::memory_order_relaxed);
}
