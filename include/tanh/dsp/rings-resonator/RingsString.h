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

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/rings-resonator/RingsDsp.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/utils/Allpass.h>
#include <tanh/dsp/utils/DelayLine.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/Float4.h>
#include <tanh/dsp/utils/Random.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator {

const size_t k_delay_line_size = 4096;

// Three-tap FIR filter used in the KS feedback loop to model frequency-
// dependent energy loss. The two coefficients, brightness and damping
// are linearly interpolated over each processing block to avoid zipper noise.
//
// Transfer function (z-domain):
//   H(z) = damping * [ h0 + h1 * z^-1 + h1 * z^-2 ]
// where h0 = (1 + brightness) / 2,  h1 = (1 - brightness) / 4.
//
// At full brightness the filter is a pure gain (all-pass shape); as
// brightness decreases the high-frequency content is increasingly attenuated,
// producing a warmer, darker decay.
//
// T is float (one filter) or utils::Float4 (four side by side, the same
// arithmetic per lane).
template <typename T>
class BasicRingsDampingFilter {
public:
    void prepare() {
        m_x = T(0.0f);
        m_x_prev = T(0.0f);
        m_brightness = T(0.0f);
        m_brightness_increment = T(0.0f);
        m_damping = T(0.0f);
        m_damping_increment = T(0.0f);
    }

    void reset() {
        m_x = T(0.0f);
        m_x_prev = T(0.0f);
    }

    void configure(T damping, T brightness, size_t size) {
        if (!size) {
            m_damping = damping;
            m_brightness = brightness;
            m_damping_increment = T(0.0f);
            m_brightness_increment = T(0.0f);
        } else {
            const T step = T(1.0f / static_cast<float>(size));
            m_damping_increment = (damping - m_damping) * step;
            m_brightness_increment = (brightness - m_brightness) * step;
        }
    }

    T process(T x) {
        const T h0 = (T(1.0f) + m_brightness) * T(0.5f);
        const T h1 = (T(1.0f) - m_brightness) * T(0.25f);
        const T y = m_damping * (h0 * m_x + h1 * (x + m_x_prev));
        m_x_prev = m_x;
        m_x = x;
        m_brightness += m_brightness_increment;
        m_damping += m_damping_increment;
        return y;
    }

    /// After process(): the lanes where `run` doesn't hold go back to `before`.
    template <typename Mask>
    void keep(Mask run, const BasicRingsDampingFilter& before) {
        using thl::dsp::utils::select;
        m_x = select(run, m_x, before.m_x);
        m_x_prev = select(run, m_x_prev, before.m_x_prev);
        m_brightness = select(run, m_brightness, before.m_brightness);
        m_damping = select(run, m_damping, before.m_damping);
    }

private:
    T m_x = T(0.0f);
    T m_x_prev = T(0.0f);
    T m_brightness = T(0.0f);
    T m_brightness_increment = T(0.0f);
    T m_damping = T(0.0f);
    T m_damping_increment = T(0.0f);
};

using RingsDampingFilter = BasicRingsDampingFilter<float>;

using StringDelayLine = thl::dsp::utils::DelayLine<float, k_delay_line_size>;
using StiffnessAllpass = thl::dsp::utils::Allpass<float, k_delay_line_size / 2>;

// Extended Karplus-Strong string model.
//
// Core topology: a delay line (m_string) with a damping filter chain in the
// feedback path the classic KS comb-filter structure. Several extensions
// bring the model closer to physical string behaviour:
//
//   FIR + IIR damping
//     The feedback signal passes through a three-tap FIR averaging filter
//     (DampingFilter) followed by a TPT SVF in low-pass mode. The FIR sets
//     the broad decay envelope while the IIR gives finer spectral shaping,
//     especially at high pitches where the FIR alone lacks resolution.
//
//   Dispersion (allpass stiffness)
//     An optional allpass delay section (m_stretch) shifts upper partials
//     away from exact harmonics, modelling the inharmonicity of stiff
//     strings (piano wire, metallic bars). Controlled by the dispersion
//     parameter; disabled entirely for sympathetic-string modes.
//
//   DC blocking
//     A first-order DC blocker in the feedback loop prevents the recirculating
//     signal from accumulating a DC offset.
//
//   Curved-bridge nonlinearity
//     A soft nonlinear wrap applied to the delay output simulates the
//     buzzing / rattling caused by a curved bridge termination (e.g. sitar,
//     tanpura). Activated by negative dispersion values.
//
//   Sample rate halving
//     When the required delay exceeds the buffer length (very low pitches)
//     the model transparently switches to half-rate processing, effectively
//     doubling the available delay range. Linear crossfade between successive
//     output samples hides the decimation.
//
//   Hermite interpolation
//     Fractional-sample delay reads use four-point Hermite interpolation for
//     clean pitch accuracy across the full frequency range.
//
// T is float (one string) or utils::Float4 (four strings side by side, each
// lane computing what one float string would). Settings and the delay lines
// are per lane; everything else runs on T.
template <typename T>
class BasicRingsString {
public:
    static constexpr size_t k_lanes = thl::dsp::utils::k_lanes<T>;
    // The longest block process() takes in one go with T = Float4 (it draws
    // the block's dispersion noise up front). Rings renders 24 samples.
    static constexpr size_t k_max_block = 64;

    BasicRingsString() = default;
    ~BasicRingsString() = default;
    BasicRingsString(const BasicRingsString&) = delete;
    BasicRingsString& operator=(const BasicRingsString&) = delete;

    // Initialise the string model.  `enable_dispersion` gates the allpass
    // stiffness path (and curved-bridge nonlinearity), when false, the
    // compiler eliminates that code entirely.
    void prepare(bool enable_dispersion, float sample_rate = k_default_sample_rate);

    // Settings per lane (one float string: lane 0), for the next block.
    void set_frequency(float frequency, size_t lane = 0) { m_frequency[lane] = frequency; }
    // The old glide setter's signature: a float second argument would
    // silently pick a lane. With glide, call set_frequency_glide().
    void set_frequency(float frequency, float coefficient) = delete;
    void set_frequency_glide(float frequency, float coefficient, size_t lane = 0) {
        m_frequency[lane] += coefficient * (frequency - m_frequency[lane]);
    }
    void set_dispersion(float dispersion, size_t lane = 0) { m_dispersion[lane] = dispersion; }
    void set_brightness(float brightness, size_t lane = 0) { m_brightness[lane] = brightness; }
    void set_damping(float damping, size_t lane = 0) { m_damping[lane] = damping; }
    void set_position(float position, size_t lane = 0) { m_position[lane] = position; }

    using Mask = decltype(T(0.0f) > T(0.0f));

    // A block: the excitation `in`; what the string gives is added to `out`,
    // the comb-filtered pickup (a position-dependent tap) to `aux`. Only the
    // lanes in `active` run (the others keep their state; what is added in
    // their lanes is meaningless).
    void process(const T* in, T* out, T* aux, size_t size, Mask active);
    void process(const T* in, T* out, T* aux, size_t size) {
        process(in, out, aux, size, T(0.0f) <= T(0.0f));
    }

    // The float string's process() on buffer views (its original interface).
    void process(const thl::core::ConstBufferView& in,
                 const thl::core::BufferView& out,
                 const thl::core::BufferView& aux)
        requires(k_lanes == 1)
    {
        thl::core::BufferView out_view = out;  // NOLINT(misc-const-correctness)
        thl::core::BufferView aux_view = aux;  // NOLINT(misc-const-correctness)
        process(in.get_read_pointer(0),
                out_view.get_write_pointer(0),
                aux_view.get_write_pointer(0),
                in.get_num_samples());
    }

private:
    // A ramp as ParameterInterpolator steps it (the same arithmetic).
    struct Ramp {
        T m_current = T(0.0f);
        T m_increment = T(0.0f);
        void start(T from, T to, size_t size) {
            m_current = from;
            m_increment = size == 0 ? T(0.0f) : (to - from) / T(static_cast<float>(size));
        }
        T next() { return m_current += m_increment; }
    };

    // A TPT state-variable low-pass, as thl::dsp::filter::Svf.
    struct LowPass {
        T m_g = T(0.0f);
        T m_r = T(0.0f);
        T m_h = T(0.0f);
        T m_state_1 = T(0.0f);
        T m_state_2 = T(0.0f);
        T process(T in) {
            const T hp = (in - m_r * m_state_1 - m_g * m_state_1 - m_state_2) * m_h;
            const T bp = m_g * hp + m_state_1;
            m_state_1 = m_g * hp + bp;
            const T lp = m_g * bp + m_state_2;
            m_state_2 = m_g * bp + lp;
            return lp;
        }
    };

    // The block's ramps, coefficients and dispersion noise, per lane where
    // the computation is scalar (prepare_coefficients()).
    void begin_block(size_t size, Mask active);
    template <bool enable_dispersion>
    void process_internal(const T* in, T* out, T* aux, size_t size, Mask active);

    // One lane's per-block coefficients (RT60 damping, brightness, the IIR's
    // cutoff): writes the FIR targets and the IIR coefficients of that lane.
    void prepare_coefficients(size_t lane,
                              float delay,
                              float src_ratio,
                              std::array<float, k_lanes>& fir_damping,
                              std::array<float, k_lanes>& fir_brightness,
                              std::array<float, k_lanes>& iir_g,
                              std::array<float, k_lanes>& iir_r,
                              std::array<float, k_lanes>& iir_h);

    T m_delay = T(0.0f);
    T m_clamped_position = T(0.0f);
    T m_previous_dispersion = T(0.0f);
    T m_previous_damping_compensation = T(0.0f);

    T m_dispersion_noise = T(0.0f);

    T m_src_phase = T(0.0f);
    std::array<T, 2> m_out_sample = {};
    std::array<T, 2> m_aux_sample = {};

    T m_curved_bridge = T(0.0f);
    T m_noise_filter = T(0.0f);
    T m_damping_compensation_target = T(0.0f);

    std::array<StringDelayLine, k_lanes> m_string;
    std::array<StiffnessAllpass, k_lanes> m_stretch;

    BasicRingsDampingFilter<T> m_fir_damping_filter;
    LowPass m_iir_damping_filter;
    // DC blocker (as thl::dsp::filter::DCBlocker), in the dispersion path.
    T m_dc_pole = T(0.0f);
    T m_dc_x = T(0.0f);
    T m_dc_y = T(0.0f);

    // The block in progress.
    Ramp m_delay_ramp;
    Ramp m_position_ramp;
    Ramp m_dispersion_ramp;
    Ramp m_damping_compensation_ramp;
    T m_block_src_ratio = T(1.0f);
    // The block's dispersion noise per lane, drawn in begin_block() in the
    // order the loop uses it (lane after lane). Blocks longer than
    // k_max_block draw it live, sample by sample (for four lanes across the
    // lanes, so not in the order of strings run one after another; Rings
    // runs 24-sample blocks).
    std::array<std::array<float, k_max_block>, k_lanes> m_block_noise{};
    std::array<size_t, k_lanes> m_block_noise_index{};

    // The per-lane parameters (after the vector members, so no padding).
    float m_sample_rate = k_default_sample_rate;
    std::array<float, k_lanes> m_frequency{};
    std::array<float, k_lanes> m_dispersion{};
    std::array<float, k_lanes> m_brightness{};
    std::array<float, k_lanes> m_damping{};
    std::array<float, k_lanes> m_position{};
    bool m_enable_dispersion = false;
    bool m_block_noise_live = false;
};

using RingsString = BasicRingsString<float>;
using RingsString4 = BasicRingsString<thl::dsp::utils::Float4>;

extern template class BasicRingsString<float>;
extern template class BasicRingsString<thl::dsp::utils::Float4>;

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator
