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
// Group of voices.

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/rings-resonator/RingsDspFunctions.h>
#include <tanh/dsp/rings-resonator/RingsFmVoice.h>
#include <tanh/dsp/rings-resonator/RingsModalResonator.h>
#include <tanh/dsp/rings-resonator/RingsString.h>
#include <tanh/dsp/rings-resonator/RingsVoiceManager.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/Float4.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "tanh/core/BufferView.h"
#include "tanh/dsp/DspTypes.h"
#include "tanh/dsp/filter/OnePole.h"
#include "tanh/dsp/rings-resonator/RingsDsp.h"
#include "tanh/dsp/rings-resonator/RingsPatch.h"
#include "tanh/dsp/rings-resonator/RingsPerformanceState.h"
#include "tanh/dsp/utils/CosineOscillator.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

using namespace std;
using namespace thl::dsp::utils;

void RingsVoiceManager::prepare(uint16_t* reverb_buffer, float sample_rate) {
    thl::dsp::resonator::warm_dsp_functions();

    m_sample_rate = sample_rate;
    m_a3 = 440.0f / m_sample_rate;
    m_active_voice = 0;

    m_note.fill(0.0f);

    m_bypass = false;
    m_polyphony = 1;
    m_model = Modal;
    m_dirty = true;

    for (int32_t i = 0; i < k_max_polyphony; ++i) { m_plucker[i].prepare(); }
    m_excitation = Excitation{};
    m_excitation.m_dc_pole.fill(1.0f - 10.0f / m_sample_rate);

    m_reverb.prepare(reverb_buffer, m_sample_rate);
    m_limiter.prepare();

    m_note_filter.prepare(m_sample_rate / thl::dsp::resonator::k_max_block_size,
                          0.001f,   // Lag time with a sharp edge on the V/Oct
                                    // input or trigger.
                          0.010f,   // Lag time after the trigger has been
                                    // received.
                          0.050f,   // Time to transition from reactive to
                                    // filtered.
                          0.004f);  // Prevent a sharp edge to partly leak on
                                    // the previous voice.
}

void RingsVoiceManager::configure_resonators() {
    if (!m_dirty) { return; }

    switch (m_model) {
        case Modal: {
            int32_t const resolution = 64 / m_polyphony - 4;
            for (int32_t i = 0; i < m_polyphony; ++i) {
                m_resonator[i].prepare(m_sample_rate);
                m_resonator[i].set_resolution(resolution);
            }
        } break;

        case SympatheticString:
        case String:
        case SympatheticStringQuantized:
        case StringAndReverb: {
            std::array<float, k_num_strings> lfo_frequencies =
                {0.5f, 0.4f, 0.35f, 0.23f, 0.211f, 0.2f, 0.171f};
            bool const has_dispersion = m_model == String || m_model == StringAndReverb;
            for (auto& bank : m_strings) { bank.prepare(has_dispersion, m_sample_rate); }
            m_single_string.prepare(has_dispersion, m_sample_rate);
            for (int32_t i = 0; i < k_num_strings; ++i) {
                float f_lfo = float(thl::dsp::resonator::k_max_block_size) / m_sample_rate;
                f_lfo *= lfo_frequencies[i];
                m_lfo[i].prepare<thl::dsp::utils::CosineOscillatorMode::Approximate>(f_lfo);
            }
            for (int32_t i = 0; i < m_polyphony; ++i) { m_plucker[i].prepare(); }
        } break;

        case FmVoice: {
            for (int32_t i = 0; i < m_polyphony; ++i) { m_fm_voice[i].prepare(m_sample_rate); }
        } break;

        default: break;
    }

    if (m_active_voice >= m_polyphony) { m_active_voice = 0; }
    m_dirty = false;
}

#ifdef BRYAN_CHORDS

namespace {
// Chord table by Bryan Noll:
std::array<std::array<std::array<float, 8>, 11>, k_max_polyphony> chords = {{
    {{
        {-12.0f, -0.01f, 0.0f, 0.01f, 0.02f, 11.98f, 11.99f, 12.0f},  // OCT
        {-12.0f, -5.0f, 0.0f, 6.99f, 7.0f, 11.99f, 12.0f, 19.0f},     // 5
        {-12.0f, -5.0f, 0.0f, 5.0f, 7.0f, 11.99f, 12.0f, 17.0f},      // sus4
        {-12.0f, -5.0f, 0.0f, 3.0f, 7.0f, 3.01f, 12.0f, 19.0f},       // m
        {-12.0f, -5.0f, 0.0f, 3.0f, 7.0f, 3.01f, 10.0f, 19.0f},       // m7
        {-12.0f, -5.0f, 0.0f, 3.0f, 14.0f, 3.01f, 10.0f, 19.0f},      // m9
        {-12.0f, -5.0f, 0.0f, 3.0f, 7.0f, 3.01f, 10.0f, 17.0f},       // m11
        {-12.0f, -5.0f, 0.0f, 2.0f, 7.0f, 9.0f, 16.0f, 19.0f},        // 69
        {-12.0f, -5.0f, 0.0f, 4.0f, 7.0f, 11.0f, 14.0f, 19.0f},       // M9
        {-12.0f, -5.0f, 0.0f, 4.0f, 7.0f, 11.0f, 10.99f, 19.0f},      // M7
        {-12.0f, -5.0f, 0.0f, 4.0f, 7.0f, 11.99f, 12.0f, 19.0f},      // M
    }},
    {{
        {-12.0f, 0.0f, 0.01f, 12.0f},   // OCT
        {-12.0f, 6.99f, 7.0f, 12.0f},   // 5
        {-12.0f, 5.0f, 7.0f, 12.0f},    // sus4
        {-12.0f, 3.0f, 11.99f, 12.0f},  // m
        {-12.0f, 3.0f, 10.0f, 12.0f},   // m7
        {-12.0f, 3.0f, 10.0f, 14.0f},   // m9
        {-12.0f, 3.0f, 10.0f, 17.0f},   // m11
        {-12.0f, 2.0f, 9.0f, 16.0f},    // 69
        {-12.0f, 4.0f, 11.0f, 14.0f},   // M9
        {-12.0f, 4.0f, 7.0f, 11.0f},    // M7
        {-12.0f, 4.0f, 7.0f, 12.0f},    // M
    }},
    {{
        {0.0f, -12.0f},
        {0.0f, 2.0f},
        {0.0f, 3.0f},
        {0.0f, 4.0f},
        {0.0f, 5.0f},
        {0.0f, 7.0f},
        {0.0f, 9.0f},
        {0.0f, 10.0f},
        {0.0f, 11.0f},
        {0.0f, 12.0f},
        {-12.0f, 12.0f},
    }},
    {{
        {0.0f, -12.0f},
        {0.0f, 2.0f},
        {0.0f, 3.0f},
        {0.0f, 4.0f},
        {0.0f, 5.0f},
        {0.0f, 7.0f},
        {0.0f, 9.0f},
        {0.0f, 10.0f},
        {0.0f, 11.0f},
        {0.0f, 12.0f},
        {-12.0f, 12.0f},
    }},
}};
}  // namespace

#else

namespace {
// Original chord table
std::array<std::array<std::array<float, 8>, 11>, k_max_polyphony> chords = {{
    {{
        {-12.0f, 0.0f, 0.01f, 0.02f, 0.03f, 11.98f, 11.99f, 12.0f},
        {-12.0f, 0.0f, 3.0f, 3.01f, 7.0f, 9.99f, 10.0f, 19.0f},
        {-12.0f, 0.0f, 3.0f, 3.01f, 7.0f, 11.99f, 12.0f, 19.0f},
        {-12.0f, 0.0f, 3.0f, 3.01f, 7.0f, 13.99f, 14.0f, 19.0f},
        {-12.0f, 0.0f, 3.0f, 3.01f, 7.0f, 16.99f, 17.0f, 19.0f},
        {-12.0f, 0.0f, 6.98f, 6.99f, 7.0f, 12.00f, 18.99f, 19.0f},
        {-12.0f, 0.0f, 3.99f, 4.0f, 7.0f, 16.99f, 17.0f, 19.0f},
        {-12.0f, 0.0f, 3.99f, 4.0f, 7.0f, 13.99f, 14.0f, 19.0f},
        {-12.0f, 0.0f, 3.99f, 4.0f, 7.0f, 11.99f, 12.0f, 19.0f},
        {-12.0f, 0.0f, 3.99f, 4.0f, 7.0f, 10.99f, 11.0f, 19.0f},
        {-12.0f, 0.0f, 4.99f, 5.0f, 7.0f, 11.99f, 12.0f, 17.0f},
    }},
    {{
        {-12.0f, 0.0f, 0.01f, 12.0f},
        {-12.0f, 3.0f, 7.0f, 10.0f},
        {-12.0f, 3.0f, 7.0f, 12.0f},
        {-12.0f, 3.0f, 7.0f, 14.0f},
        {-12.0f, 3.0f, 7.0f, 17.0f},
        {-12.0f, 7.0f, 12.0f, 19.0f},
        {-12.0f, 4.0f, 7.0f, 17.0f},
        {-12.0f, 4.0f, 7.0f, 14.0f},
        {-12.0f, 4.0f, 7.0f, 12.0f},
        {-12.0f, 4.0f, 7.0f, 11.0f},
        {-12.0f, 5.0f, 7.0f, 12.0f},
    }},
    {{
        {0.0f, -12.0f},
        {0.0f, 0.01f},
        {0.0f, 2.0f},
        {0.0f, 3.0f},
        {0.0f, 4.0f},
        {0.0f, 5.0f},
        {0.0f, 7.0f},
        {0.0f, 10.0f},
        {0.0f, 11.0f},
        {0.0f, 12.0f},
        {-12.0f, 12.0f},
    }},
    {{
        {0.0f, -12.0f},
        {0.0f, 0.01f},
        {0.0f, 2.0f},
        {0.0f, 3.0f},
        {0.0f, 4.0f},
        {0.0f, 5.0f},
        {0.0f, 7.0f},
        {0.0f, 10.0f},
        {0.0f, 11.0f},
        {0.0f, 12.0f},
        {-12.0f, 12.0f},
    }},
}};
}  // namespace

#endif  // BRYAN_CHORDS

void RingsVoiceManager::compute_sympathetic_strings_notes(float tonic,
                                                          float note,
                                                          float parameter,
                                                          float* destination,
                                                          size_t num_strings) {
    std::array<float, 9> notes = {tonic,
                                  note - 12.0f,
                                  note - 7.01955f,
                                  note,
                                  note + 7.01955f,
                                  note + 12.0f,
                                  note + 19.01955f,
                                  note + 24.0f,
                                  note + 24.0f};
    const std::array<float, 4> detunings = {0.013f, 0.011f, 0.007f, 0.017f};

    if (parameter >= 2.0f) {
        // Quantized chords
        auto chord_index = static_cast<int32_t>(parameter - 2.0f);
        const float* chord = chords[m_polyphony - 1][chord_index].data();
        for (size_t i = 0; i < num_strings; ++i) { destination[i] = chord[i] + note; }
        return;
    }

    size_t const num_detuned_strings = (num_strings - 1) >> 1;
    size_t const first_detuned_string = num_strings - num_detuned_strings;

    for (size_t i = 0; i < first_detuned_string; ++i) {
        float note = 3.0f;
        if (i != 0) {
            note = parameter * 7.0f;
            parameter += (1.0f - parameter) * 0.2f;
        }

        auto [note_integral, note_fractional] = split_integral_fractional(note);
        note_fractional = squash(note_fractional);

        float const a = notes[note_integral];
        float const b = notes[note_integral + 1];

        note = a + (b - a) * note_fractional;
        destination[i] = note;
        if (i + first_detuned_string < num_strings) {
            destination[i + first_detuned_string] =
                destination[i] + detunings[i & 3];  // NOLINT(clang-analyzer-security.ArrayBound)
        }
    }
}

void RingsVoiceManager::render_modal_voice(
    int32_t voice,
    const thl::dsp::resonator::RingsPerformanceState& performance_state,
    const thl::dsp::resonator::RingsPatch& patch,
    float frequency,
    float filter_cutoff,
    size_t size) {
    // The excitation (pulse and filter) is in m_voice_input (excite_voices()).
    (void)performance_state;
    (void)filter_cutoff;
    thl::dsp::resonator::RingsModalResonator& r = m_resonator[voice];
    r.set_frequency(frequency);
    r.set_structure(patch.m_structure);
    r.set_brightness(patch.m_brightness * patch.m_brightness);
    r.set_position(patch.m_position);
    r.set_damping(patch.m_damping);
    thl::core::BufferView const out_view(m_out_buffer.data(), size);
    thl::core::BufferView const aux_view(m_aux_buffer.data(), size);
    r.process(thl::core::ConstBufferView(m_voice_input[static_cast<size_t>(voice)].data(), size),
              out_view,
              aux_view);
}

void RingsVoiceManager::prepare_fm_voice(
    int32_t voice,
    const thl::dsp::resonator::RingsPerformanceState& performance_state,
    const thl::dsp::resonator::RingsPatch& patch,
    float frequency) {
    RingsFmVoice& v = m_fm_voice[voice];
    if (performance_state.m_internal_exciter && voice == m_active_voice &&
        performance_state.m_strum) {
        v.trigger_internal_envelope();
    }

    v.set_frequency(frequency);
    v.set_ratio(patch.m_structure);
    v.set_brightness(patch.m_brightness);
    v.set_feedback_amount(patch.m_position);
    v.set_position(/*patch.m_position*/ 0.0f);
    v.set_damping(patch.m_damping);
}

namespace {
// Svf::process<LowPass>() and DCBlocker::process() on one sample, for one
// voice (float) or four side by side (Float4).
template <typename T>
T excitation_low_pass(T in, T g, T r, T h, T& state_1, T& state_2) {
    const T hp = (in - r * state_1 - g * state_1 - state_2) * h;
    const T bp = g * hp + state_1;
    state_1 = g * hp + bp;
    const T lp = g * bp + state_2;
    state_2 = g * bp + lp;
    return lp;
}
template <typename T>
T excitation_dc_block(T in, T pole, T& x, T& y) {
    const T old_x = x;
    x = in;
    y = y * pole + x - old_x;
    return y;
}
}  // namespace

void RingsVoiceManager::set_excitation(int32_t voice, float cutoff, float q) {
    // Svf::set_f_q<Dirty>().
    const auto v = static_cast<size_t>(voice);
    const float g = thl::dsp::filter::OnePole::tan<thl::dsp::Approximation::Dirty>(cutoff);
    const float r = 1.0f / q;
    m_excitation.m_g[v] = g;
    m_excitation.m_r[v] = r;
    m_excitation.m_h[v] = 1.0f / (1.0f + r * g + g * g);
}

void RingsVoiceManager::excite_voices(const float* in,
                                      float gain,
                                      float pulse,
                                      bool dc,
                                      size_t size) {
    Excitation& e = m_excitation;
    const auto voices = static_cast<size_t>(m_polyphony);
    const auto active = static_cast<size_t>(m_active_voice);
    for (size_t i = 0; i < size; ++i) {
        for (size_t v = 0; v < voices; ++v) {
            // As the voice's m_resonator_input: the active voice's input times
            // the gain (the pulse added at the first sample), the others'
            // silence.
            float x = 0.0f;
            if (v == active) {
                x = in[i] * gain;
                if (i == 0) { x += pulse; }
            }
            float y = excitation_low_pass(x,
                                          e.m_g[v],
                                          e.m_r[v],
                                          e.m_h[v],
                                          e.m_state_1[v],
                                          e.m_state_2[v]);
            if (dc) { y = excitation_dc_block(y, e.m_dc_pole[v], e.m_dc_x[v], e.m_dc_y[v]); }
            m_voice_input[v][i] = y;
        }
    }
}

void RingsVoiceManager::excite_voice(int32_t voice, size_t size) {
    Excitation& e = m_excitation;
    const auto v = static_cast<size_t>(voice);
    for (size_t i = 0; i < size; ++i) {
        float x = excitation_low_pass(m_resonator_input[i],
                                      e.m_g[v],
                                      e.m_r[v],
                                      e.m_h[v],
                                      e.m_state_1[v],
                                      e.m_state_2[v]);
        x += m_noise_burst_buffer[i];
        m_voice_input[v][i] = excitation_dc_block(x, e.m_dc_pole[v], e.m_dc_x[v], e.m_dc_y[v]);
    }
}

int32_t RingsVoiceManager::prepare_string_voice(
    int32_t voice,
    const thl::dsp::resonator::RingsPerformanceState& performance_state,
    const thl::dsp::resonator::RingsPatch& patch,
    float frequency,
    float filter_cutoff,
    size_t size) {
    // Compute number of strings and frequency.
    int32_t num_strings = 1;
    std::array<float, k_num_strings> frequencies{};

    if (m_model == SympatheticString || m_model == SympatheticStringQuantized) {
        num_strings = 2 * k_max_polyphony / m_polyphony;
        float const parameter = m_model == SympatheticString
                                    ? patch.m_structure
                                    : 2.0f + static_cast<float>(performance_state.m_chord);
        compute_sympathetic_strings_notes(
            performance_state.m_tonic + performance_state.m_fm,
            performance_state.m_tonic + m_note[voice] + performance_state.m_fm,
            parameter,
            frequencies.data(),
            num_strings);
        for (int32_t i = 0; i < num_strings; ++i) {
            frequencies[i] = semitones_to_ratio(frequencies[i] - 69.0f) * m_a3;
        }
    } else {
        frequencies[0] = frequency;
    }

    // The excitation is excite_voices()' (or, with the internal exciter, the
    // voice's own in process()).
    (void)filter_cutoff;
    (void)size;

    float const structure = patch.m_structure;
    float const dispersion = structure < 0.24f
                                 ? (structure - 0.24f) * 4.166f
                                 : (structure > 0.26f ? (structure - 0.26f) * 1.35135f : 0.0f);

    for (int32_t string = 0; string < num_strings; ++string) {
        int32_t const i = voice + string * m_polyphony;
        float const lfo_value = m_lfo[i].next();

        float brightness = patch.m_brightness;
        float damping = patch.m_damping;
        float position = patch.m_position;
        float glide = 1.0f;
        float const string_index = static_cast<float>(string) / static_cast<float>(num_strings);

        if (m_model == StringAndReverb) { damping *= (2.0f - damping); }

        // When the internal exciter is used, string 0 is the main
        // source, the other strings are vibrating by sympathetic resonance.
        // When the internal exciter is not used, all strings are vibrating
        // by sympathetic resonance.
        if (string > 0 && performance_state.m_internal_exciter) {
            brightness *= (2.0f - brightness);
            brightness *= (2.0f - brightness);
            damping = 0.7f + patch.m_damping * 0.27f;
            float const amount = (0.5f - fabs(0.5f - patch.m_position)) * 0.9f;
            position = patch.m_position + lfo_value * amount;
            glide = semitones_to_ratio((brightness - 1.0f) * 36.0f);
        }

        const float string_damping = damping + string_index * (0.95f - damping);
        if (single_string()) {
            m_single_string.set_dispersion(dispersion);
            m_single_string.set_frequency_glide(frequencies[string], glide);
            m_single_string.set_brightness(brightness);
            m_single_string.set_position(position);
            m_single_string.set_damping(string_damping);
            continue;
        }
        const size_t slot = (static_cast<size_t>(voice) * static_cast<size_t>(num_strings)) +
                            static_cast<size_t>(string);
        thl::dsp::resonator::RingsString4& bank = m_strings[slot / 4];
        const size_t lane = slot % 4;
        bank.set_dispersion(dispersion, lane);
        bank.set_frequency_glide(frequencies[string], glide, lane);
        bank.set_brightness(brightness, lane);
        bank.set_position(position, lane);
        bank.set_damping(string_damping, lane);
    }
    return num_strings;
}

namespace {
// The lanes of a bank whose slot is in [first, last).
thl::dsp::utils::Mask4 slot_lanes(size_t bank, size_t first, size_t last) {
    std::array<float, 4> l{};
    for (size_t k = 0; k < 4; ++k) {
        const size_t slot = bank * 4 + k;
        l[k] = slot >= first && slot < last ? 1.0f : 0.0f;
    }
    return thl::dsp::utils::Float4::load(l.data()) > thl::dsp::utils::Float4(0.5f);
}
}  // namespace

void RingsVoiceManager::render_strings(int32_t num_strings, size_t size) {
    using thl::dsp::utils::Float4;
    if (single_string()) {
        std::fill_n(m_slot_out[0].data(), size, 0.0f);
        std::fill_n(m_slot_aux[0].data(), size, 0.0f);
        m_single_string.process(m_voice_input[0].data(),
                                m_slot_out[0].data(),
                                m_slot_aux[0].data(),
                                size);
        return;
    }
    const auto strings = static_cast<size_t>(num_strings);
    const size_t total = strings * static_cast<size_t>(m_polyphony);
    for (size_t b = 0; b * 4 < total; ++b) {
        for (size_t i = 0; i < size; ++i) {
            std::array<float, 4> in{};
            for (size_t k = 0; k < 4; ++k) {
                const size_t slot = b * 4 + k;
                in[k] = slot < total ? m_voice_input[slot / strings][i] : 0.0f;
            }
            m_string_in[b][i] = Float4::load(in.data());
            m_string_out[b][i] = Float4(0.0f);
            m_string_aux[b][i] = Float4(0.0f);
        }
        m_strings[b].process(m_string_in[b].data(),
                             m_string_out[b].data(),
                             m_string_aux[b].data(),
                             size,
                             slot_lanes(b, 0, total));
        for (size_t i = 0; i < size; ++i) {
            const auto out = m_string_out[b][i].lanes();
            const auto aux = m_string_aux[b][i].lanes();
            for (size_t k = 0; k < 4; ++k) {
                m_slot_out[b * 4 + k][i] = out[k];
                m_slot_aux[b * 4 + k][i] = aux[k];
            }
        }
    }
}

void RingsVoiceManager::render_strings_of_voice(int32_t voice, int32_t num_strings, size_t size) {
    using thl::dsp::utils::Float4;
    const size_t first = static_cast<size_t>(voice) * static_cast<size_t>(num_strings);
    const auto last = first + static_cast<size_t>(num_strings);
    // A run of the slots [from, to), each excited by `input`.
    const auto run = [&](size_t from, size_t to, const float* input) {
        for (size_t b = from / 4; b * 4 < to; ++b) {
            for (size_t i = 0; i < size; ++i) {
                m_string_in[b][i] = Float4(input[i]);
                m_string_out[b][i] = Float4(0.0f);
                m_string_aux[b][i] = Float4(0.0f);
            }
            m_strings[b].process(m_string_in[b].data(),
                                 m_string_out[b].data(),
                                 m_string_aux[b].data(),
                                 size,
                                 slot_lanes(b, from, to));
            for (size_t i = 0; i < size; ++i) {
                const auto out = m_string_out[b][i].lanes();
                const auto aux = m_string_aux[b][i].lanes();
                for (size_t k = 0; k < 4; ++k) {
                    const size_t slot = b * 4 + k;
                    if (slot < from || slot >= to) { continue; }
                    m_slot_out[slot][i] = out[k];
                    m_slot_aux[slot][i] = aux[k];
                }
            }
        }
    };
    // String 0 first: the others sound by sympathy with it.
    if (single_string()) {
        render_strings(num_strings, size);
    } else {
        run(first, first + 1, m_voice_input[static_cast<size_t>(voice)].data());
    }
    // Was 0.1f, Ben Wilson -> 0.2f
    float const gain = 0.2f / static_cast<float>(num_strings);
    for (size_t i = 0; i < size; ++i) {
        float const sum = (0.0f + m_slot_out[first][i]) - (0.0f + m_slot_aux[first][i]);
        m_sympathetic_resonator_input[i] = gain * sum;
    }
    if (last > first + 1) { run(first + 1, last, m_sympathetic_resonator_input.data()); }
}

void RingsVoiceManager::collect_string_voice(int32_t voice, int32_t num_strings, size_t size) {
    // What each string added, in string order (as they added it one after
    // the other).
    fill(m_out_buffer.begin(), m_out_buffer.begin() + size, 0.0f);
    fill(m_aux_buffer.begin(), m_aux_buffer.begin() + size, 0.0f);
    for (int32_t string = 0; string < num_strings; ++string) {
        const size_t slot = (static_cast<size_t>(voice) * static_cast<size_t>(num_strings)) +
                            static_cast<size_t>(string);
        for (size_t i = 0; i < size; ++i) {
            m_out_buffer[i] += m_slot_out[slot][i];
            m_aux_buffer[i] += m_slot_aux[slot][i];
        }
    }
}

constexpr std::array<int32_t, 8> k_ping_pattern = {1, 0, 2, 1, 0, 2, 1, 0};

void RingsVoiceManager::prepare_voice_params(
    const thl::dsp::resonator::RingsPerformanceState& performance_state,
    const thl::dsp::resonator::RingsPatch& patch) {
    float const cutoff = patch.m_brightness * (2.0f - patch.m_brightness);
    float const filter_q = performance_state.m_internal_exciter ? 1.5f : 0.8f;

    for (int32_t voice = 0; voice < m_polyphony; ++voice) {
        float const note = m_note[voice] + performance_state.m_tonic + performance_state.m_fm;
        float const frequency = semitones_to_ratio(note - 69.0f) * m_a3;
        float const filter_cutoff_range =
            performance_state.m_internal_exciter
                ? frequency * semitones_to_ratio((cutoff - 0.5f) * 96.0f)
                : 0.4f * semitones_to_ratio((cutoff - 1.0f) * 108.0f);
        float const filter_cutoff =
            min(voice == m_active_voice ? filter_cutoff_range : (10.0f / m_sample_rate), 0.499f);

        m_prepared[voice].m_frequency = frequency;
        m_prepared[voice].m_filter_cutoff = filter_cutoff;
        m_prepared[voice].m_filter_q = filter_q;
    }
}

void RingsVoiceManager::process(const thl::dsp::resonator::RingsPerformanceState& performance_state,
                                const thl::dsp::resonator::RingsPatch& patch,
                                const thl::core::ConstBufferView& in,
                                thl::core::BufferView out,
                                thl::core::BufferView aux) {
    const float* in_ptr = in.get_read_pointer(0);
    float* out_ptr = out.get_write_pointer(0);
    float* aux_ptr = aux.get_write_pointer(0);
    size_t const size = in.get_num_samples();

    // Copy inputs to outputs when bypass mode is enabled.
    if (m_bypass) {
        copy(&in_ptr[0], &in_ptr[size], &out_ptr[0]);
        copy(&in_ptr[0], &in_ptr[size], &aux_ptr[0]);
        return;
    }

    configure_resonators();

    m_note_filter.process(performance_state.m_note, performance_state.m_strum);

    if (performance_state.m_strum) {
        m_note[m_active_voice] = m_note_filter.stable_note();
        if (m_polyphony > 1 && m_polyphony & 1) {
            m_active_voice = k_ping_pattern[m_step_counter % 8];
            m_step_counter = (m_step_counter + 1) % 8;
        } else {
            m_active_voice = (m_active_voice + 1) % m_polyphony;
        }
    }

    m_note[m_active_voice] = m_note_filter.note();

    prepare_voice_params(performance_state, patch);

    fill(&out_ptr[0], &out_ptr[size], 0.0f);
    fill(&aux_ptr[0], &aux_ptr[size], 0.0f);

    // A voice's m_out_buffer / m_aux_buffer to the outputs.
    const auto dispatch = [&](int32_t voice) {
        if (m_polyphony == 1) {
            // Send the two sets of harmonics / pickups to individual outputs.
            for (size_t i = 0; i < size; ++i) {
                out_ptr[i] += m_out_buffer[i];
                aux_ptr[i] += m_aux_buffer[i];
            }
        } else {
            // Dispatch odd/even voices to individual outputs.
            float* destination = voice & 1 ? aux_ptr : out_ptr;
            for (size_t i = 0; i < size; ++i) {
                destination[i] += m_out_buffer[i] - m_aux_buffer[i];
            }
        }
    };
    // The voice's excitation filter settings, and its input in
    // m_resonator_input (the active voice gets the input, the others silence).
    const auto excite = [&](int32_t voice) {
        set_excitation(voice, m_prepared[voice].m_filter_cutoff, m_prepared[voice].m_filter_q);
        if (voice == m_active_voice) {
            copy(&in_ptr[0], &in_ptr[size], m_resonator_input.data());
        } else {
            fill(m_resonator_input.data(), m_resonator_input.data() + size, 0.0f);
        }
    };

    if (m_model == Modal) {
        // Every voice's excitation (the internal exciter is a pulse, before
        // the filter), then voice after voice.
        float pulse = 0.0f;
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            set_excitation(voice, m_prepared[voice].m_filter_cutoff, m_prepared[voice].m_filter_q);
        }
        if (performance_state.m_internal_exciter && performance_state.m_strum) {
            const float filter_cutoff = m_prepared[m_active_voice].m_filter_cutoff;
            pulse =
                0.25f * semitones_to_ratio(filter_cutoff * filter_cutoff * 24.0f) / filter_cutoff;
        }
        excite_voices(in_ptr, 1.0f, pulse, false, size);
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            render_modal_voice(voice,
                               performance_state,
                               patch,
                               m_prepared[voice].m_frequency,
                               m_prepared[voice].m_filter_cutoff,
                               size);
            dispatch(voice);
        }
    } else if (m_model == FmVoice && m_polyphony == 1) {
        excite(0);
        prepare_fm_voice(0, performance_state, patch, m_prepared[0].m_frequency);
        m_fm_voice[0].process(thl::core::ConstBufferView(m_resonator_input.data(), size),
                              thl::core::BufferView(m_out_buffer.data(), size),
                              thl::core::BufferView(m_aux_buffer.data(), size));
        dispatch(0);
    } else if (m_model == FmVoice) {
        // Every voice's excitation and settings, then the voices interleaved,
        // then each voice's output.
        std::array<RingsFmVoice*, k_max_polyphony> voices{};
        std::array<const float*, k_max_polyphony> inputs{};
        std::array<float*, k_max_polyphony> outs{};
        std::array<float*, k_max_polyphony> auxs{};
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            excite(voice);
            prepare_fm_voice(voice, performance_state, patch, m_prepared[voice].m_frequency);
            const auto v = static_cast<size_t>(voice);
            std::copy_n(m_resonator_input.data(), size, m_voice_input[v].data());
            voices[v] = &m_fm_voice[v];
            inputs[v] = m_voice_input[v].data();
            outs[v] = m_slot_out[v].data();
            auxs[v] = m_slot_aux[v].data();
        }
        RingsFmVoice::process_voices(voices.data(),
                                     inputs.data(),
                                     outs.data(),
                                     auxs.data(),
                                     static_cast<size_t>(m_polyphony),
                                     size);
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            const auto v = static_cast<size_t>(voice);
            std::copy_n(m_slot_out[v].data(), size, m_out_buffer.data());
            std::copy_n(m_slot_aux[v].data(), size, m_aux_buffer.data());
            dispatch(voice);
        }
    } else if (!performance_state.m_internal_exciter) {
        // Every voice's excitation, then all strings side by side, then each
        // voice's sum.
        int32_t num_strings = 1;
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            set_excitation(voice, m_prepared[voice].m_filter_cutoff, m_prepared[voice].m_filter_q);
            num_strings = prepare_string_voice(voice,
                                               performance_state,
                                               patch,
                                               m_prepared[voice].m_frequency,
                                               m_prepared[voice].m_filter_cutoff,
                                               size);
        }
        const float gain = 1.0f / thl::dsp::utils::sqrt(static_cast<float>(num_strings) * 2.0f);
        excite_voices(in_ptr, gain, 0.0f, true, size);
        render_strings(num_strings, size);
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            collect_string_voice(voice, num_strings, size);
            dispatch(voice);
        }
    } else {
        // Voice after voice: a voice's strings follow its string 0, and its
        // excitation takes a noise burst (between the filter and the DC
        // blocker) before the next voice draws its own.
        for (int32_t voice = 0; voice < m_polyphony; ++voice) {
            excite(voice);
            const int32_t num_strings = prepare_string_voice(voice,
                                                             performance_state,
                                                             patch,
                                                             m_prepared[voice].m_frequency,
                                                             m_prepared[voice].m_filter_cutoff,
                                                             size);
            if (voice == m_active_voice) {
                const float gain =
                    1.0f / thl::dsp::utils::sqrt(static_cast<float>(num_strings) * 2.0f);
                for (size_t i = 0; i < size; ++i) { m_resonator_input[i] *= gain; }
            }
            if (voice == m_active_voice && performance_state.m_strum) {
                m_plucker[voice].trigger(m_prepared[voice].m_frequency,
                                         m_prepared[voice].m_filter_cutoff * 8.0f,
                                         patch.m_position);
            }
            thl::core::BufferView const noise_view(m_noise_burst_buffer.data(), size);
            m_plucker[voice].process(noise_view);
            excite_voice(voice, size);
            render_strings_of_voice(voice, num_strings, size);
            collect_string_voice(voice, num_strings, size);
            dispatch(voice);
        }
    }

    if (m_model == StringAndReverb) {
        for (size_t i = 0; i < size; ++i) {
            float const l = out_ptr[i];
            float const r = aux_ptr[i];
            out_ptr[i] = l * patch.m_position + (1.0f - patch.m_position) * r;
            aux_ptr[i] = r * patch.m_position + (1.0f - patch.m_position) * l;
        }
        m_reverb.set_amount(0.1f + patch.m_damping * 0.5f);
        m_reverb.set_diffusion(0.625f);
        m_reverb.set_time(0.35f + 0.63f * patch.m_damping);
        m_reverb.set_input_gain(0.2f);
        m_reverb.set_lp(0.3f + patch.m_brightness * 0.6f);
        std::array<float*, 2> stereo_ptrs = {out_ptr, aux_ptr};
        thl::core::BufferView const stereo_view(stereo_ptrs.data(), 2, size);
        m_reverb.process(stereo_view);
        for (size_t i = 0; i < size; ++i) { aux_ptr[i] = -aux_ptr[i]; }
    }

    // Apply limiter to string output.
    std::array<float*, 2> limiter_ptrs = {out_ptr, aux_ptr};
    thl::core::BufferView const limiter_view(limiter_ptrs.data(), 2, size);
    m_limiter.process(limiter_view, m_model_gains[m_model]);
}

/* static */
std::array<float, Last> RingsVoiceManager::m_model_gains = {
    1.4f,  // Modal
    1.0f,  // SympatheticString
    1.4f,  // String
    0.7f,  // FmVoice,
    1.0f,  // SympatheticStringQuantized
    1.4f,  // StringAndReverb
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
