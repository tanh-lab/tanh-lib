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
// Resonator.

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/rings-resonator/RingsModalResonator.h>
#include <tanh/dsp/utils/CosineOscillator.h>
#include <tanh/dsp/utils/Float4.h>
#include <tanh/dsp/utils/ParameterInterpolator.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "tanh/core/BufferView.h"
#include "tanh/dsp/DspTypes.h"
#include "tanh/dsp/filter/OnePole.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator {

using namespace std;
using namespace thl::dsp::utils;
using ::thl::dsp::utils::ParameterInterpolator;

void RingsModalResonator::prepare(float sample_rate) {
    m_sample_rate = sample_rate;

    m_state_1.fill(0.0f);
    m_state_2.fill(0.0f);

    set_frequency(220.0f / m_sample_rate);
    set_structure(0.25f);
    set_brightness(0.5f);
    set_damping(0.3f);
    set_position(0.999f);
    set_resolution(k_max_modes);
}

int32_t RingsModalResonator::compute_filters() {
    float stiff = stiffness(m_structure);
    float harmonic = m_frequency;
    float stretch_factor = 1.0f;
    float q = 500.0f * four_decades(m_damping);
    float brightness_attenuation = 1.0f - m_structure;
    // Reduces the range of brightness when structure is very low, to prevent
    // clipping.
    brightness_attenuation *= brightness_attenuation;
    brightness_attenuation *= brightness_attenuation;
    brightness_attenuation *= brightness_attenuation;
    float const brightness = m_brightness * (1.0f - 0.2f * brightness_attenuation);
    float q_loss = brightness * (2.0f - brightness) * 0.85f + 0.15f;
    float const q_loss_damping_rate = m_structure * (2.0f - m_structure) * 0.1f;
    int32_t num_modes = 0;
    for (int32_t i = 0; i < min(k_max_modes, m_resolution); ++i) {
        float partial_frequency = harmonic * stretch_factor;
        if (partial_frequency >= 0.49f) {
            partial_frequency = 0.49f;
        } else {
            num_modes = i + 1;
        }
        // Svf::set_f_q<Fast>().
        const auto m = static_cast<size_t>(i);
        const float g = thl::dsp::filter::OnePole::tan<Approximation::Fast>(partial_frequency);
        const float r = 1.0f / (1.0f + partial_frequency * q);
        m_g[m] = g;
        m_r[m] = r;
        m_h[m] = 1.0f / (1.0f + r * g + g * g);
        stretch_factor += stiff;
        if (stiff < 0.0f) {
            // Make sure that the partials do not fold back into negative
            // frequencies.
            stiff *= 0.93f;
        } else {
            // This helps adding a few extra partials in the highest
            // frequencies.
            stiff *= 0.98f;
        }
        // This prevents the highest partials from decaying too fast.
        q_loss += q_loss_damping_rate * (1.0f - q_loss);
        harmonic += m_frequency;
        q *= q_loss;
    }

    return num_modes;
}

void RingsModalResonator::process(const thl::core::ConstBufferView& in,
                                  thl::core::BufferView out,
                                  thl::core::BufferView aux) {
    const float* in_ptr = in.get_read_pointer(0);
    float* out_ptr = out.get_write_pointer(0);  // NOLINT(misc-const-correctness)
    float* aux_ptr = aux.get_write_pointer(0);  // NOLINT(misc-const-correctness)
    size_t size = in.get_num_samples();

    if (m_dirty) {
        m_num_modes = compute_filters();
        m_dirty = false;
    }
    int32_t const num_modes = m_num_modes;

    // The modes run in pairs: an even index to out, an odd one to aux (an odd
    // count runs one more). Four modes at a time; a last pair on its own.
    const auto modes = static_cast<size_t>((num_modes + 1) & ~1);
    const size_t quads = modes / 4;
    const bool tail = (modes & 2U) != 0;

    ParameterInterpolator position(m_previous_position, m_position, size);
    while (size--) {
        // Each mode's pickup amplitude, the CosineOscillator's sequence
        // u[n + 1] = c u[n] - u[n - 1] (u[0] = 0.5, u[-1] = c / 4, amplitude
        // u[n] + 0.5), stepped four at a time as u[n + 4] = c4 u[n] - u[n - 4]
        // with c4 = (c^2 - 2)^2 - 2: four independent chains instead of one
        // through all the modes.
        CosineOscillator oscillator;
        oscillator.prepare<thl::dsp::utils::CosineOscillatorMode::Approximate>(position.next());
        const float c = oscillator.coefficient();
        const float u0 = 0.5f;
        const float um1 = c * 0.25f;
        const float u1 = c * u0 - um1;
        const float u2 = c * u1 - u0;
        const float u3 = c * u2 - u1;
        const float um2 = c * um1 - u0;
        const float um3 = c * um2 - um1;
        const float um4 = c * um3 - um2;
        const float c2 = c * c - 2.0f;
        const Float4 c4 = Float4::splat(c2 * c2 - 2.0f);
        const Float4 half = Float4::splat(0.5f);
        Float4 u = Float4::set(u0, u1, u2, u3);
        Float4 u_prev = Float4::set(um4, um3, um2, um1);

        float const input = *in_ptr++ * 0.125f;
        const Float4 in4 = Float4::splat(input);
        Float4 sum = Float4::splat(0.0f);  // lanes 0, 2: out; 1, 3: aux
        for (size_t q = 0; q < quads; ++q) {
            const size_t i = q * 4;
            const Float4 g = Float4::load(&m_g[i]);
            const Float4 s1 = Float4::load(&m_state_1[i]);
            const Float4 s2 = Float4::load(&m_state_2[i]);
            // Svf::process<BandPass>(), four modes.
            const Float4 hp =
                (in4 - Float4::load(&m_r[i]) * s1 - g * s1 - s2) * Float4::load(&m_h[i]);
            const Float4 bp = g * hp + s1;
            (g * hp + bp).store(&m_state_1[i]);
            const Float4 lp = g * bp + s2;
            (g * bp + lp).store(&m_state_2[i]);
            sum += (u + half) * bp;
            const Float4 u_next = c4 * u - u_prev;
            u_prev = u;
            u = u_next;
        }
        const auto lanes = sum.lanes();
        float odd = lanes[0] + lanes[2];
        float even = lanes[1] + lanes[3];
        if (tail) {
            const auto amplitude = (u + half).lanes();
            for (size_t k = 0; k < 2; ++k) {
                const size_t i = quads * 4 + k;
                const float hp =
                    (input - m_r[i] * m_state_1[i] - m_g[i] * m_state_1[i] - m_state_2[i]) * m_h[i];
                const float bp = m_g[i] * hp + m_state_1[i];
                m_state_1[i] = m_g[i] * hp + bp;
                const float lp = m_g[i] * bp + m_state_2[i];
                m_state_2[i] = m_g[i] * bp + lp;
                (k == 0 ? odd : even) += amplitude[k] * bp;
            }
        }
        *out_ptr++ = odd;
        *aux_ptr++ = even;
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator
