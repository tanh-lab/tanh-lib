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
// Polyblep oscillator used for string synth synthesis.

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/Float4.h>
#include <tanh/dsp/utils/ParameterInterpolator.h>

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

using namespace thl::dsp::utils;
using ::thl::dsp::utils::ParameterInterpolator;

// Waveshape selection for the PolyBLEP oscillator.  Each shape applies a
// different post-processing stage to the raw band-limited square:
//   BRIGHT_SQUARE -- high-pass filtered square (emphasises edges)
//   SQUARE        -- plain band-limited square (no post-filter)
//   DARK_SQUARE   -- low-pass filtered square (leaky integrator)
//   TRIANGLE      -- integrated square (leaky integrator with tighter coeff)
enum OscillatorShape {
    BrightSquare,
    Square,
    DarkSquare,
    Triangle,
};

// Band-limited oscillator using the PolyBLEP (Polynomial Band-Limited stEP)
// anti-aliasing technique.
//
// A naive phase-ramp oscillator produces hard discontinuities at transition
// points, which alias badly.  PolyBLEP corrects this by subtracting a
// polynomial residual (quadratic here) from the two samples straddling each
// discontinuity, analytically cancelling the first-order aliasing.
//
// The oscillator generates two parallel signals per sample:
//   - a shaped waveform (square / triangle / bright / dark, selected by the
//     OscillatorShape template parameter), and
//   - a raw sawtooth.
// Both are mixed together with independently interpolated gains and
// accumulated into the output buffer, so multiple instances can be summed
// for the string synth's chord voicing.
//
// Frequencies above f_s * 0.17 (~8 kHz at 48 kHz) are progressively
// attenuated, and the oscillator is silenced entirely above f_s * 0.25
// (~12 kHz) to avoid audible aliasing at the top of the range.
//
// Four oscillators side by side, one per Float4 lane: each lane's arithmetic
// is that of one oscillator on its own (the branches become lane masks).
class StringSynthOscillator4 {
public:
    using Float4 = thl::dsp::utils::Float4;
    using Mask4 = thl::dsp::utils::Mask4;

    StringSynthOscillator4() = default;
    ~StringSynthOscillator4() = default;

    StringSynthOscillator4(const StringSynthOscillator4&) = delete;
    StringSynthOscillator4& operator=(const StringSynthOscillator4&) = delete;

    inline void prepare() {
        m_phase = 0.0f;
        m_phase_increment = 0.01f;
        m_filter_state = 0.0f;
        m_high = 0.0f;

        m_next_sample = 0.0f;
        m_next_sample_saw = 0.0f;

        m_gain = 0.0f;
        m_gain_saw = 0.0f;
    }

    // Render `size` samples, accumulating each lane into `out`.
    // `target_increment` is the normalised frequency (f / f_s). The shaped
    // waveform is scaled by `target_gain` and the raw sawtooth by
    // `target_gain_saw`; both are smoothly interpolated from the previous
    // block's values. When `interpolate_pitch` is true, the phase increment is
    // also interpolated per sample for glide effects. Lanes outside `run`
    // neither play nor change.
    template <OscillatorShape shape, bool interpolate_pitch>
    inline void render(Float4 target_increment,
                       Float4 target_gain,
                       Float4 target_gain_saw,
                       Mask4 run,
                       Float4* out,
                       size_t size) {
        using thl::dsp::utils::mul_add;
        using thl::dsp::utils::select;
        // Cut harmonics above 12kHz, and low-pass harmonics above 8kHz to clear
        // highs
        target_gain = select(
            target_increment >= Float4(0.17f),
            target_gain * mul_add(Float4(0.17f) - target_increment, Float4(12.5f), Float4(1.0f)),
            target_gain);
        run = run && target_increment < Float4(0.25f);
        if (!thl::dsp::utils::any(run)) { return; }

        const Float4 n = Float4(static_cast<float>(size));
        const Float4 phase_step = (target_increment - m_phase_increment) / n;
        const Float4 gain_step = (target_gain - m_gain) / n;
        const Float4 gain_saw_step = (target_gain_saw - m_gain_saw) / n;
        // Written only when interpolate_pitch.
        Float4 phase_increment = m_phase_increment;  // NOLINT(misc-const-correctness)
        Float4 gain = m_gain;
        Float4 gain_saw = m_gain_saw;

        Float4 phase = m_phase;
        Float4 next_sample = m_next_sample;
        Float4 next_sample_saw = m_next_sample_saw;
        Float4 filter_state = m_filter_state;
        Float4 high = m_high;  // 1 or 0
        const Float4 zero = 0.0f;
        const Float4 one = 1.0f;
        const Float4 pw = 0.5f;

        for (size_t i = 0; i < size; ++i) {
            Float4 this_sample = next_sample;
            Float4 this_sample_saw = next_sample_saw;
            next_sample = zero;
            next_sample_saw = zero;

            Float4 increment = target_increment;  // NOLINT(misc-const-correctness)
            if constexpr (interpolate_pitch) {
                phase_increment += phase_step;
                increment = phase_increment;
            }
            phase += increment;

            const Mask4 rise = high < pw && phase >= pw;
            {
                const Float4 t = (phase - pw) / increment;
                this_sample += select(rise, this_blep_sample(t), zero);
                next_sample += select(rise, next_blep_sample(t), zero);
                high = select(rise, one, high);
            }
            const Mask4 wrap = phase >= one;
            {
                phase = select(wrap, phase - one, phase);
                const Float4 t = phase / increment;
                const Float4 a = select(wrap, this_blep_sample(t), zero);
                const Float4 b = select(wrap, next_blep_sample(t), zero);
                this_sample -= a;
                next_sample -= b;
                this_sample_saw -= a;
                next_sample_saw -= b;
                high = select(wrap, zero, high);
            }

            next_sample += select(phase < pw, zero, one);
            next_sample_saw += phase;

            Float4 sample;
            if constexpr (shape == Triangle) {
                const Float4 integrator_coefficient = increment * 0.125f;
                this_sample = Float4(64.0f) * (this_sample - 0.5f);
                filter_state =
                    mul_add(integrator_coefficient, this_sample - filter_state, filter_state);
                sample = filter_state;
            } else if constexpr (shape == DarkSquare) {
                const Float4 integrator_coefficient = increment * 2.0f;
                this_sample = Float4(4.0f) * (this_sample - 0.5f);
                filter_state =
                    mul_add(integrator_coefficient, this_sample - filter_state, filter_state);
                sample = filter_state;
            } else if constexpr (shape == BrightSquare) {
                const Float4 integrator_coefficient = increment * 2.0f;
                this_sample = Float4(2.0f) * this_sample - 1.0f;
                filter_state =
                    mul_add(integrator_coefficient, this_sample - filter_state, filter_state);
                sample = (this_sample - filter_state) * 0.5f;
            } else {
                this_sample = Float4(2.0f) * this_sample - 1.0f;
                sample = this_sample;
            }
            this_sample_saw = Float4(2.0f) * this_sample_saw - 1.0f;

            gain += gain_step;
            gain_saw += gain_saw_step;
            out[i] += select(run, mul_add(sample, gain, this_sample_saw * gain_saw), zero);
        }
        m_high = select(run, high, m_high);
        m_phase = select(run, phase, m_phase);
        m_next_sample = select(run, next_sample, m_next_sample);
        m_next_sample_saw = select(run, next_sample_saw, m_next_sample_saw);
        m_filter_state = select(run, filter_state, m_filter_state);
        if constexpr (interpolate_pitch) {
            m_phase_increment = select(run, phase_increment, m_phase_increment);
        }
        m_gain = select(run, gain, m_gain);
        m_gain_saw = select(run, gain_saw, m_gain_saw);
    }

private:
    // Quadratic PolyBLEP residuals.  `t` is the fractional distance past the
    // discontinuity (0..1).  this_blep_sample corrects the current sample;
    // next_blep_sample corrects the following sample.
    static inline Float4 this_blep_sample(Float4 t) { return Float4(0.5f) * t * t; }
    static inline Float4 next_blep_sample(Float4 t) {
        t = Float4(1.0f) - t;
        return Float4(-0.5f) * t * t;
    }

    Float4 m_high = 0.0f;
    Float4 m_phase = 0.0f;
    Float4 m_phase_increment = 0.01f;
    Float4 m_next_sample = 0.0f;
    Float4 m_next_sample_saw = 0.0f;
    Float4 m_filter_state = 0.0f;
    Float4 m_gain = 0.0f;
    Float4 m_gain_saw = 0.0f;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
