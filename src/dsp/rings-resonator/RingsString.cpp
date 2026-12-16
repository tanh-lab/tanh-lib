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
// Comb filter / KS string.

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/filter/OnePole.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/rings-resonator/RingsString.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/Float4.h>
#include <tanh/dsp/utils/Random.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "tanh/dsp/DspTypes.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator {

using namespace std;
namespace utils = thl::dsp::utils;
using thl::dsp::utils::Random;
using thl::dsp::utils::semitones_to_ratio;

template <typename T>
void BasicRingsString<T>::prepare(bool enable_dispersion, float sample_rate) {
    warm_dsp_functions();

    m_sample_rate = sample_rate;
    m_enable_dispersion = enable_dispersion;

    for (auto& line : m_string) { line.prepare(); }
    for (auto& allpass : m_stretch) { allpass.prepare(); }
    m_fir_damping_filter.prepare();
    m_iir_damping_filter.m_state_1 = T(0.0f);
    m_iir_damping_filter.m_state_2 = T(0.0f);

    for (size_t l = 0; l < k_lanes; ++l) {
        set_frequency(220.0f / m_sample_rate, l);
        set_dispersion(0.25f, l);
        set_brightness(0.5f, l);
        set_damping(0.3f, l);
        set_position(0.8f, l);
        utils::set_lane(m_delay, l, 1.0f / m_frequency[l]);
    }
    m_clamped_position = T(0.0f);
    m_previous_dispersion = T(0.0f);
    m_dispersion_noise = T(0.0f);
    m_curved_bridge = T(0.0f);
    m_previous_damping_compensation = T(0.0f);
    m_noise_filter = T(0.0f);
    m_damping_compensation_target = T(0.0f);

    m_out_sample[0] = m_out_sample[1] = T(0.0f);
    m_aux_sample[0] = m_aux_sample[1] = T(0.0f);

    m_dc_pole = T(1.0f - 20.0f / m_sample_rate);
    m_dc_x = T(0.0f);
    m_dc_y = T(0.0f);
}

template <typename T>
void BasicRingsString<T>::prepare_coefficients(size_t lane,
                                               float delay,
                                               float src_ratio,
                                               std::array<float, k_lanes>& fir_damping,
                                               std::array<float, k_lanes>& fir_brightness,
                                               std::array<float, k_lanes>& iir_g,
                                               std::array<float, k_lanes>& iir_r,
                                               std::array<float, k_lanes>& iir_h) {
    const float m_damping_l = m_damping[lane];
    const float m_brightness_l = m_brightness[lane];
    // RT60-based decay: convert the damping knob (0..1) into a per-sample
    // energy loss coefficient so that the string rings for a musically useful
    // duration. The mapping is: damping -> RT60 in samples -> per-sample gain.
    float const lf_damping = m_damping_l * (2.0f - m_damping_l);
    float const rt60 = 0.07f * semitones_to_ratio(lf_damping * 96.0f) * m_sample_rate;
    float const rt60_base_2_12 = max(-120.0f * delay / src_ratio / rt60, -127.0f);
    float damping_coefficient = semitones_to_ratio(rt60_base_2_12);
    float brightness = m_brightness_l * m_brightness_l;
    utils::set_lane(m_noise_filter, lane, semitones_to_ratio((m_brightness_l - 1.0f) * 48.0f));
    float damping_cutoff =
        min(24.0f + m_damping_l * m_damping_l * 48.0f + m_brightness_l * m_brightness_l * 24.0f,
            84.0f);
    float damping_f = min(m_frequency[lane] * semitones_to_ratio(damping_cutoff), 0.499f);

    // Crossfade towards infinite sustain when damping > 0.95.  All loss
    // parameters are interpolated towards unity / Nyquist so the string
    // rings indefinitely at damping = 1.0.
    if (m_damping_l >= 0.95f) {
        float const to_infinite = 20.0f * (m_damping_l - 0.95f);
        damping_coefficient += to_infinite * (1.0f - damping_coefficient);
        brightness += to_infinite * (1.0f - brightness);
        damping_f += to_infinite * (0.4999f - damping_f);
        damping_cutoff += to_infinite * (128.0f - damping_cutoff);
    }

    fir_damping[lane] = damping_coefficient;
    fir_brightness[lane] = brightness;
    // Svf::set_f_q<Accurate>(damping_f, 0.5f).
    const float g = thl::dsp::filter::OnePole::tan<Approximation::Accurate>(damping_f);
    const float r = 1.0f / 0.5f;
    iir_g[lane] = g;
    iir_r[lane] = r;
    iir_h[lane] = 1.0f / (1.0f + r * g + g * g);
    utils::set_lane(m_damping_compensation_target, lane, 1.0f - svf_shift(damping_cutoff));
}

template <typename T>
void BasicRingsString<T>::begin_block(size_t size, Mask active) {
    std::array<float, k_lanes> delay{};
    std::array<float, k_lanes> src_ratio{};
    std::array<float, k_lanes> clamped_position{};
    for (size_t l = 0; l < k_lanes; ++l) {
        float d = 1.0f / m_frequency[l];
        thl::dsp::utils::constrain<float>(d, 4.0f, k_delay_line_size - 4.0f);
        delay[l] = d;

        // Sample-rate conversion ratio.  When the required delay fits in the
        // buffer, src_ratio = 1 and we run at full rate.  For very low pitches
        // the delay would exceed the buffer, so src_ratio < 1 and the inner
        // loop runs at half rate (the outer loop still advances at full rate,
        // crossfading between successive output samples).
        float ratio = d * m_frequency[l];
        if (ratio >= 0.9999f) {
            if (utils::lane(active, l)) { utils::set_lane(m_src_phase, l, 1.0f); }
            ratio = 1.0f;
        }
        src_ratio[l] = ratio;
        clamped_position[l] = 0.5f - 0.98f * fabs(m_position[l] - 0.5f);
    }

    m_delay_ramp.start(m_delay, utils::from_lanes<T>(delay), size);
    m_position_ramp.start(m_clamped_position, utils::from_lanes<T>(clamped_position), size);
    m_dispersion_ramp.start(m_previous_dispersion, utils::from_lanes<T>(m_dispersion), size);

    std::array<float, k_lanes> fir_damping{};
    std::array<float, k_lanes> fir_brightness{};
    std::array<float, k_lanes> iir_g{};
    std::array<float, k_lanes> iir_r{};
    std::array<float, k_lanes> iir_h{};
    for (size_t l = 0; l < k_lanes; ++l) {
        prepare_coefficients(l,
                             delay[l],
                             src_ratio[l],
                             fir_damping,
                             fir_brightness,
                             iir_g,
                             iir_r,
                             iir_h);
    }
    m_fir_damping_filter.configure(utils::from_lanes<T>(fir_damping),
                                   utils::from_lanes<T>(fir_brightness),
                                   size);
    m_iir_damping_filter.m_g = utils::from_lanes<T>(iir_g);
    m_iir_damping_filter.m_r = utils::from_lanes<T>(iir_r);
    m_iir_damping_filter.m_h = utils::from_lanes<T>(iir_h);
    m_damping_compensation_ramp.start(m_previous_damping_compensation,
                                      m_damping_compensation_target,
                                      size);
    m_block_src_ratio = utils::from_lanes<T>(src_ratio);

    // The block's dispersion noise, drawn now in the order the loop uses it:
    // one per inner-loop step, lane after lane (as one string after another
    // would). One float string draws a long block live instead.
    m_block_noise_live = size > k_max_block;
    m_block_noise_index.fill(0);
    if (m_enable_dispersion && !m_block_noise_live) {
        for (size_t l = 0; l < k_lanes; ++l) {
            if (!utils::lane(active, l)) { continue; }
            float phase = utils::get_lane(m_src_phase, l);
            size_t n = 0;
            for (size_t i = 0; i < size; ++i) {
                phase += src_ratio[l];
                if (phase > 1.0f) {
                    phase -= 1.0f;
                    m_block_noise[l][n++] = Random::get_float();
                }
            }
        }
    }
}

template <typename T>
template <bool enable_dispersion>
void BasicRingsString<T>::process_internal(const T* in, T* out, T* aux, size_t size, Mask active) {
    begin_block(size, active);
    const T noise_filter = m_noise_filter;
    // A ramp's next value, kept only in the lanes that run this sample.
    const auto advance = [](Ramp& ramp, Mask run) {
        const T next = ramp.m_current + ramp.m_increment;
        ramp.m_current = utils::select(run, next, ramp.m_current);
        return next;
    };

    // Main sample loop.  The outer loop runs at the host sample rate; the
    // inner body (guarded by src_phase) executes at most once per output
    // sample at full rate, or once every two samples at half rate. Lanes
    // whose body doesn't run this sample keep their state (utils::select()).
    for (size_t i = 0; i < size; ++i) {
        m_src_phase = utils::select(active, m_src_phase + m_block_src_ratio, m_src_phase);
        const Mask run = (m_src_phase > T(1.0f)) && active;
        if (utils::any(run)) {
            m_src_phase = utils::select(run, m_src_phase - T(1.0f), m_src_phase);

            T delay = advance(m_delay_ramp, run);
            T const comb_delay = delay * advance(m_position_ramp, run);

            delay *= advance(m_damping_compensation_ramp, run);  // IIR delay.
            delay -= T(1.0f);                                    // FIR delay.

            T s = T(0.0f);
            std::array<float, k_lanes> s_lanes{};

            // -- Dispersion path: allpass stiffness, noise modulation, curved
            // bridge
            if (enable_dispersion) {
                std::array<float, k_lanes> random{};
                for (size_t l = 0; l < k_lanes; ++l) {
                    if (!utils::lane(run, l)) { continue; }
                    random[l] = m_block_noise_live ? Random::get_float()
                                                   : m_block_noise[l][m_block_noise_index[l]++];
                }
                T noise = T(2.0f) * utils::from_lanes<T>(random) - T(1.0f);
                noise *= T(1.0f) / (T(0.2f) + noise_filter);
                m_dispersion_noise =
                    utils::select(run,
                                  m_dispersion_noise + noise_filter * (noise - m_dispersion_noise),
                                  m_dispersion_noise);

                T const dispersion = advance(m_dispersion_ramp, run);
                T const stretch_point =
                    utils::select(dispersion <= T(0.0f),
                                  T(0.0f),
                                  dispersion * (T(2.0f) - dispersion) * T(0.475f));
                T noise_amount = utils::select(dispersion > T(0.75f),
                                               T(4.0f) * (dispersion - T(0.75f)),
                                               T(0.0f));
                T bridge_curving =
                    utils::select(dispersion < T(0.0f), T(0.0f) - dispersion, T(0.0f));

                noise_amount = noise_amount * noise_amount * T(0.025f);
                T const ac_blocking_amount = bridge_curving;

                bridge_curving = bridge_curving * bridge_curving * T(0.01f);
                T const ap_gain = T(-0.618f) * dispersion / (T(0.15f) + utils::abs(dispersion));

                T delay_fm = T(1.0f);
                delay_fm += m_dispersion_noise * noise_amount;
                delay_fm -= m_curved_bridge * bridge_curving;
                delay *= delay_fm;

                T const ap_delay = delay * stretch_point;
                T const main_delay = delay - ap_delay;
                // The delay lines, lane by lane.
                for (size_t l = 0; l < k_lanes; ++l) {
                    if (!utils::lane(run, l)) { continue; }
                    const float ap = utils::get_lane(ap_delay, l);
                    const float main = utils::get_lane(main_delay, l);
                    if (ap >= 4.0f && main >= 4.0f) {
                        const float read = m_string[l].read_hermite(main);
                        s_lanes[l] = m_stretch[l].process(read,
                                                          static_cast<size_t>(ap),
                                                          utils::get_lane(ap_gain, l));
                    } else {
                        s_lanes[l] = m_string[l].read_hermite(utils::get_lane(delay, l));
                    }
                }
                s = utils::from_lanes<T>(s_lanes);
                // DC blocker (DCBlocker::process() on one sample).
                const T s_ac = m_dc_y * m_dc_pole + s - m_dc_x;
                m_dc_x = utils::select(run, s, m_dc_x);
                m_dc_y = utils::select(run, s_ac, m_dc_y);
                s += ac_blocking_amount * (s_ac - s);

                T const value = utils::abs(s) - T(0.025f);
                T const sign = utils::select(s > T(0.0f), T(1.0f), T(-1.5f));
                m_curved_bridge =
                    utils::select(run, (utils::abs(value) + value) * sign, m_curved_bridge);
            } else {
                for (size_t l = 0; l < k_lanes; ++l) {
                    if (!utils::lane(run, l)) { continue; }
                    s_lanes[l] = m_string[l].read_hermite(utils::get_lane(delay, l));
                }
                s = utils::from_lanes<T>(s_lanes);
            }

            // Inject excitation, then run the feedback damping chain:
            //   FIR averaging -> IIR low-pass (TPT SVF) -> write back into
            //   delay.
            s += in[i];
            if (k_lanes == 1) {
                s = m_fir_damping_filter.process(s);
                s = m_iir_damping_filter.process(s);
            } else {
                // Lanes that don't run keep their filter state.
                const auto fir = m_fir_damping_filter;
                const auto iir = m_iir_damping_filter;
                s = m_fir_damping_filter.process(s);
                s = m_iir_damping_filter.process(s);
                m_fir_damping_filter.keep(run, fir);
                m_iir_damping_filter.m_state_1 =
                    utils::select(run, m_iir_damping_filter.m_state_1, iir.m_state_1);
                m_iir_damping_filter.m_state_2 =
                    utils::select(run, m_iir_damping_filter.m_state_2, iir.m_state_2);
            }
            std::array<float, k_lanes> aux_lanes{};
            for (size_t l = 0; l < k_lanes; ++l) {
                if (!utils::lane(run, l)) { continue; }
                m_string[l].write(utils::get_lane(s, l));
                aux_lanes[l] = m_string[l].read(utils::get_lane(comb_delay, l));
            }

            // Store two most recent output/aux samples for crossfade
            // interpolation when running at half rate.
            m_out_sample[1] = utils::select(run, m_out_sample[0], m_out_sample[1]);
            m_aux_sample[1] = utils::select(run, m_aux_sample[0], m_aux_sample[1]);

            m_out_sample[0] = utils::select(run, s, m_out_sample[0]);
            m_aux_sample[0] = utils::select(run, utils::from_lanes<T>(aux_lanes), m_aux_sample[0]);
        }
        // Linear crossfade between the two most recent inner-loop outputs,
        // weighted by the fractional SRC phase.  At full rate (src_ratio = 1)
        // this always picks m_out_sample[0]; at half rate it blends successive
        // samples to hide the decimation.
        out[i] += m_out_sample[1] + (m_out_sample[0] - m_out_sample[1]) * m_src_phase;
        aux[i] += m_aux_sample[1] + (m_aux_sample[0] - m_aux_sample[1]) * m_src_phase;
    }

    m_delay = utils::select(active, m_delay_ramp.m_current, m_delay);
    m_clamped_position = utils::select(active, m_position_ramp.m_current, m_clamped_position);
    m_previous_dispersion =
        utils::select(active, m_dispersion_ramp.m_current, m_previous_dispersion);
    m_previous_damping_compensation = utils::select(active,
                                                    m_damping_compensation_ramp.m_current,
                                                    m_previous_damping_compensation);
}

template <typename T>
void BasicRingsString<T>::process(const T* in, T* out, T* aux, size_t size, Mask active) {
    if (m_enable_dispersion) {
        process_internal<true>(in, out, aux, size, active);
    } else {
        process_internal<false>(in, out, aux, size, active);
    }
}

template class BasicRingsString<float>;
template class BasicRingsString<thl::dsp::utils::Float4>;

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator
