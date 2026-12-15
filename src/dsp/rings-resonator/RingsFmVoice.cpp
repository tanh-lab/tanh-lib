// Copyright 2015 Emilie Gillet.
//
// Author: Emilie Gillet (emilie.o.gillet@gmail.com)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
//
// See http://creativecommons.org/licenses/MIT/ for more information.
//
// -----------------------------------------------------------------------------
//
// FM Voice.

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/rings-resonator/RingsFmVoice.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/ParameterInterpolator.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "tanh/core/BufferView.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

using namespace thl::dsp::utils;
using ::thl::dsp::utils::ParameterInterpolator;

void RingsFmVoice::prepare(float sample_rate) {
    m_sample_rate = sample_rate;

    thl::dsp::resonator::warm_dsp_functions();
    m_sine_table = thl::dsp::resonator::sine_table();
    m_fm_frequency_quantizer_table = thl::dsp::resonator::fm_frequency_quantizer_table();

    set_frequency(220.0f / m_sample_rate);
    set_ratio(0.5f);
    set_brightness(0.5f);
    set_damping(0.5f);
    set_position(0.5f);
    set_feedback_amount(0.0f);

    m_previous_carrier_frequency = m_carrier_frequency;
    m_previous_modulator_frequency = m_carrier_frequency;
    m_previous_brightness = m_brightness;
    m_previous_damping = m_damping;
    m_previous_feedback_amount = m_feedback_amount;

    m_amplitude_envelope = 0.0f;
    m_brightness_envelope = 0.0f;

    m_carrier_phase = 0;
    m_modulator_phase = 0;
    m_gain = 0.0f;
    m_fm_amount = 0.0f;
    m_previous_sample = 0.0f;

    m_envelope_amount = 0.0f;
    m_amplitude_decay = 0.0f;
    m_brightness_decay = 0.0f;
    m_modulator_frequency = 0.0f;
    m_feedback = 0.0f;

    m_follower.prepare(8.0f / m_sample_rate, 160.0f / m_sample_rate, 1600.0f / m_sample_rate);
}

void RingsFmVoice::prepare_coefficients() {
    m_envelope_amount = m_damping < 0.9f ? 1.0f : (1.0f - m_damping) * 10.0f;
    float const amplitude_rt60 = 0.1f * semitones_to_ratio(m_damping * 96.0f) * m_sample_rate;
    m_amplitude_decay = 1.0f - powf(0.001f, 1.0f / amplitude_rt60);

    float const brightness_rt60 = 0.1f * semitones_to_ratio(m_damping * 84.0f) * m_sample_rate;
    m_brightness_decay = 1.0f - powf(0.001f, 1.0f / brightness_rt60);

    float const ratio = interpolate(m_fm_frequency_quantizer_table, m_ratio, 128.0f);
    m_modulator_frequency = m_carrier_frequency * semitones_to_ratio(ratio);
    if (m_modulator_frequency > 0.5f) { m_modulator_frequency = 0.5f; }

    m_feedback = (m_feedback_amount - 0.5f) * 2.0f;
}

RingsFmVoice::Run RingsFmVoice::begin(size_t size) {
    prepare_coefficients();
    return {
        .m_carrier_increment = LinearRamp(m_previous_carrier_frequency, m_carrier_frequency, size),
        .m_modulator_increment =
            LinearRamp(m_previous_modulator_frequency, m_modulator_frequency, size),
        .m_brightness = LinearRamp(m_previous_brightness, m_brightness, size),
        .m_feedback_amount = LinearRamp(m_previous_feedback_amount, m_feedback, size),
        .m_carrier_phase = m_carrier_phase,
        .m_modulator_phase = m_modulator_phase,
        .m_previous_sample = m_previous_sample};
}

void RingsFmVoice::step(Run& run, float in, float& out, float& aux) {
    uint32_t& carrier_phase = run.m_carrier_phase;
    uint32_t& modulator_phase = run.m_modulator_phase;
    float& previous_sample = run.m_previous_sample;

    // Envelope follower and internal envelope.
    float amplitude_envelope, brightness_envelope;
    m_follower.process(in, &amplitude_envelope, &brightness_envelope);

    // Rings expects a ±1 codec input; a hotter one drives the envelope past
    // 2, where 2·a·(2 − a) turns negative, the FM amount goes negative and
    // the gain one-pole below diverges to Inf / NaN. Shape at most a = 1
    // (the curve's peak): hot input reads as fully bright.
    const float shaped_amplitude = std::min(amplitude_envelope, 1.0f);
    brightness_envelope *= 2.0f * shaped_amplitude * (2.0f - shaped_amplitude);

    thl::dsp::utils::slope<float>(m_amplitude_envelope,
                                  amplitude_envelope,
                                  0.05f,
                                  m_amplitude_decay);
    thl::dsp::utils::slope<float>(m_brightness_envelope,
                                  brightness_envelope,
                                  0.01f,
                                  m_brightness_decay);

    // Compute envelopes.
    float brightness_value = run.m_brightness.next();
    brightness_value *= brightness_value;
    float const fm_amount_min = brightness_value < 0.5f ? 0.0f : brightness_value * 2.0f - 1.0f;
    float const fm_amount_max = brightness_value < 0.5f ? 2.0f * brightness_value : 1.0f;
    float const fm_envelope = 0.5f + m_envelope_amount * (m_brightness_envelope - 0.5f);
    float const fm_amount = (fm_amount_min + fm_amount_max * fm_envelope) * 2.0f;
    thl::dsp::utils::slew(m_fm_amount, fm_amount, 0.005f + fm_amount_max * 0.015f);

    // FM synthesis in itself
    float const phase_feedback = m_feedback < 0.0f ? 0.5f * m_feedback * m_feedback : 0.0f;
    modulator_phase += static_cast<uint32_t>(4294967296.0f * run.m_modulator_increment.next() *
                                             (1.0f + previous_sample * phase_feedback));
    carrier_phase += static_cast<uint32_t>(4294967296.0f * run.m_carrier_increment.next());

    float const feedback = run.m_feedback_amount.next();
    float const modulator_fb = feedback > 0.0f ? 0.25f * feedback * feedback : 0.0f;
    float const modulator = sine_fm(modulator_phase, modulator_fb * previous_sample);
    float const carrier = sine_fm(carrier_phase, m_fm_amount * modulator);
    thl::dsp::utils::one_pole(previous_sample, carrier, 0.1f);

    // Compute amplitude envelope.
    float const gain = 1.0f + m_envelope_amount * (m_amplitude_envelope - 1.0f);
    thl::dsp::utils::one_pole(m_gain, gain, 0.005f + 0.045f * m_fm_amount);

    out = (carrier + 0.5f * modulator) * m_gain;
    aux = 0.5f * modulator * m_gain;
}

void RingsFmVoice::end(const Run& run) {
    m_previous_carrier_frequency = run.m_carrier_increment.current_value();
    m_previous_modulator_frequency = run.m_modulator_increment.current_value();
    m_previous_brightness = run.m_brightness.current_value();
    m_previous_feedback_amount = run.m_feedback_amount.current_value();
    m_carrier_phase = run.m_carrier_phase;
    m_modulator_phase = run.m_modulator_phase;
    m_previous_sample = run.m_previous_sample;
}

void RingsFmVoice::process(const thl::core::ConstBufferView& in,
                           thl::core::BufferView out,
                           thl::core::BufferView aux) {
    const float* const in_ptr = in.get_read_pointer(0);
    float* const out_ptr = out.get_write_pointer(0);
    float* const aux_ptr = aux.get_write_pointer(0);
    RingsFmVoice* self = this;
    process_voices(&self, &in_ptr, &out_ptr, &aux_ptr, 1, in.get_num_samples());
}

void RingsFmVoice::process_voices(RingsFmVoice* const* voices,
                                  const float* const* in,
                                  float* const* out,
                                  float* const* aux,
                                  size_t count,
                                  size_t size) {
    std::array<Run, k_max_voices> runs;
    for (size_t k = 0; k < count; ++k) { runs[k] = voices[k]->begin(size); }
    for (size_t i = 0; i < size; ++i) {
        for (size_t k = 0; k < count; ++k) {
            voices[k]->step(runs[k], in[k][i], out[k][i], aux[k][i]);
        }
    }
    for (size_t k = 0; k < count; ++k) { voices[k]->end(runs[k]); }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
