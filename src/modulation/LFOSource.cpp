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
    m_noise_from = next_random();
    m_noise_to = next_random();
    m_smoothed_value = 0.0f;
    m_cycle_valid = false;

    m_phase_atomic.store(m_phase, std::memory_order_relaxed);
    m_fade_in_atomic.store(m_fade_in_value, std::memory_order_relaxed);
}

void LFOSourceImpl::reset_fade_in() {
    m_fade_in_value = 0.0f;
}

void LFOSourceImpl::start_new_cycle() {
    m_held_value = next_random();
    m_held_initialized = true;
    m_noise_from = m_noise_to;
    m_noise_to = next_random();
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
    if (m_cycle_valid && target_cycle != m_cycle) {
        start_new_cycle();
    }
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
    const float a = std::clamp(table_value(i), -1.0f, 1.0f);
    if (!interpolate) { return a; }
    const float b = std::clamp(table_value((i + 1) % n), -1.0f, 1.0f);
    return a + (b - a) * (x - static_cast<float>(i));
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

            // Generate the raw waveform sample. S&H latches a fresh random
            // value whenever the (unoffset) phase crosses zero; the held
            // value persists between crossings.
            float raw = 0.0f;
            if (waveform == LFOWaveform::SampleAndHold) {
                if (!m_held_initialized) {
                    m_held_value = next_random();
                    m_held_initialized = true;
                }
                raw = m_held_value;
            } else if (waveform == LFOWaveform::Noise) {
                // Cosine ease across the cycle: smooth, no corner at a wrap.
                const float t = 0.5f - 0.5f * std::cos(m_phase * std::numbers::pi_v<float>);
                raw = m_noise_from + (m_noise_to - m_noise_from) * t;
            } else if (waveform == LFOWaveform::Steps || waveform == LFOWaveform::Table) {
                raw = sample_table(eff_phase, waveform == LFOWaveform::Table);
            } else {
                raw = generate_sample_basic(eff_phase, waveform, pulse_width);
            }

            // Smoothing slew: one-pole low-pass with tau in [0, ~1s].
            // Stepped at the decimation rate (this branch only runs every
            // `decimation` samples), so the alpha uses `decimation` in the
            // exponent to keep the time constant invariant w.r.t. decimation.
            const float tau_samples = std::max(1.0f, smooth * static_cast<float>(m_sample_rate));
            const auto step_samples = static_cast<float>(decimation == 0 ? 1 : decimation);
            const float alpha = 1.0f - std::exp(-step_samples / tau_samples);
            if (smooth <= 0.0f) {
                m_smoothed_value = raw;
            } else {
                m_smoothed_value += alpha * (raw - m_smoothed_value);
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
