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

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/filter/Svf.h>
#include <tanh/dsp/rings-resonator/RingsDsp.h>
#include <tanh/dsp/utils/DelayLine.h>

#include <algorithm>
#include <array>

namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator {

const int32_t k_max_modes = 64;

class TANH_API RingsModalResonator {
public:
    RingsModalResonator() = default;
    ~RingsModalResonator() = default;

    void prepare(float sample_rate = k_default_sample_rate);
    void process(const thl::core::ConstBufferView& in,
                 thl::core::BufferView out,
                 thl::core::BufferView aux);

    inline void set_frequency(float frequency) {
        m_frequency = frequency;
        m_dirty = true;
    }

    inline void set_structure(float structure) {
        m_structure = structure;
        m_dirty = true;
    }

    inline void set_brightness(float brightness) {
        m_brightness = brightness;
        m_dirty = true;
    }

    inline void set_damping(float damping) {
        m_damping = damping;
        m_dirty = true;
    }

    inline void set_position(float position) { m_position = position; }

    inline void set_resolution(int32_t resolution) {
        resolution -= resolution & 1;  // Must be even!
        m_resolution = std::min(resolution, k_max_modes);
        m_dirty = true;
    }

    RingsModalResonator(const RingsModalResonator&) = delete;
    RingsModalResonator& operator=(const RingsModalResonator&) = delete;

private:
    int32_t compute_filters();
    float m_sample_rate = k_default_sample_rate;
    float m_frequency = 0.0f;
    float m_structure = 0.0f;
    float m_brightness = 0.0f;
    float m_position = 0.0f;
    float m_previous_position = 0.0f;
    float m_damping = 0.0f;

    int32_t m_resolution = k_max_modes;
    int32_t m_num_modes = 0;
    bool m_dirty = true;

    // The modes' band-pass filters, each a TPT state-variable filter as
    // thl::dsp::filter::Svf, kept as arrays so four run side by side.
    std::array<float, k_max_modes> m_g{};
    std::array<float, k_max_modes> m_r{};
    std::array<float, k_max_modes> m_h{};
    std::array<float, k_max_modes> m_state_1{};
    std::array<float, k_max_modes> m_state_2{};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::resonator
