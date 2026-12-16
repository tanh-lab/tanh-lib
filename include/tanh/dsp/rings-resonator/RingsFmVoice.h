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

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/analysis/Follower.h>
#include <tanh/dsp/filter/Svf.h>
#include <tanh/dsp/rings-resonator/RingsDsp.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/utils/ParameterInterpolator.h>

#include <algorithm>

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

using namespace thl::dsp::utils;

class TANH_API RingsFmVoice {
public:
    RingsFmVoice() = default;
    ~RingsFmVoice() = default;

    void prepare(float sample_rate = thl::dsp::resonator::k_default_sample_rate);
    void process(const thl::core::ConstBufferView& in,
                 thl::core::BufferView out,
                 thl::core::BufferView aux);

    /// process() for several voices at once: each with its own input and
    /// outputs, run interleaved sample by sample (each voice's feedback chain
    /// overlaps the others' in the CPU), with the same result as one process()
    /// after the other.
    /// The most voices process_voices() takes.
    static constexpr size_t k_max_voices = 4;
    static void process_voices(RingsFmVoice* const* voices,
                               const float* const* in,
                               float* const* out,
                               float* const* aux,
                               size_t count,
                               size_t size);

    inline void set_frequency(float frequency) { m_carrier_frequency = frequency; }

    inline void set_ratio(float ratio) { m_ratio = ratio; }

    inline void set_brightness(float brightness) { m_brightness = brightness; }

    inline void set_damping(float damping) { m_damping = damping; }

    inline void set_position(float position) { m_position = position; }

    inline void set_feedback_amount(float feedback_amount) { m_feedback_amount = feedback_amount; }

    inline void trigger_internal_envelope() {
        m_amplitude_envelope = 1.0f;
        m_brightness_envelope = 1.0f;
    }

    inline float sine_fm(uint32_t phase, float fm) const {
        phase += (static_cast<uint32_t>((fm + 4.0f) * 536870912.0f)) << 3;
        const uint32_t integral = phase >> 20;
        const float fractional = static_cast<float>(phase << 12) / 4294967296.0f;
        const float a = m_sine_table[integral];
        const float b = m_sine_table[integral + 1];
        return a + (b - a) * fractional;
    }

    RingsFmVoice(const RingsFmVoice&) = delete;
    RingsFmVoice& operator=(const RingsFmVoice&) = delete;

private:
    void prepare_coefficients();

    // A block in progress: the ramps (as ParameterInterpolator steps them)
    // and the oscillator state, kept in locals for the loop.
    struct Run {
        thl::dsp::utils::LinearRamp m_carrier_increment;
        thl::dsp::utils::LinearRamp m_modulator_increment;
        thl::dsp::utils::LinearRamp m_brightness;
        thl::dsp::utils::LinearRamp m_feedback_amount;
        uint32_t m_carrier_phase;
        uint32_t m_modulator_phase;
        float m_previous_sample;
    };
    Run begin(size_t size);
    // One sample of the voice.
    void step(Run& run, float in, float& out, float& aux);
    void end(const Run& run);

    float m_sample_rate = thl::dsp::resonator::k_default_sample_rate;
    float m_carrier_frequency = 0.0f;
    float m_ratio = 0.0f;
    float m_brightness = 0.0f;
    float m_damping = 0.0f;
    float m_position = 0.0f;
    float m_feedback_amount = 0.0f;

    float m_previous_carrier_frequency = 0.0f;
    float m_previous_modulator_frequency = 0.0f;
    float m_previous_brightness = 0.0f;
    float m_previous_damping = 0.0f;
    float m_previous_feedback_amount = 0.0f;

    float m_amplitude_envelope = 0.0f;
    float m_brightness_envelope = 0.0f;
    float m_gain = 0.0f;
    float m_fm_amount = 0.0f;
    uint32_t m_carrier_phase = 0;
    uint32_t m_modulator_phase = 0;
    float m_previous_sample = 0.0f;

    float m_envelope_amount = 0.0f;
    float m_amplitude_decay = 0.0f;
    float m_brightness_decay = 0.0f;
    float m_modulator_frequency = 0.0f;
    float m_feedback = 0.0f;
    const float* m_sine_table = nullptr;
    const float* m_fm_frequency_quantizer_table = nullptr;

    thl::dsp::analysis::Follower m_follower;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
