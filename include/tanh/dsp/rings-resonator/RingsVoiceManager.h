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

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/analysis/NoteFilter.h>
#include <tanh/dsp/filter/DCBlocker.h>
#include <tanh/dsp/rings-resonator/RingsDsp.h>
#include <tanh/dsp/rings-resonator/RingsFmVoice.h>
#include <tanh/dsp/rings-resonator/RingsModalResonator.h>
#include <tanh/dsp/rings-resonator/RingsPatch.h>
#include <tanh/dsp/rings-resonator/RingsPerformanceState.h>
#include <tanh/dsp/rings-resonator/RingsPlucker.h>
#include <tanh/dsp/rings-resonator/RingsString.h>
#include <tanh/dsp/rings-resonator/fx/RingsReverb.h>
#include <tanh/dsp/utils/CosineOscillator.h>
#include <tanh/dsp/utils/DelayLine.h>
#include <tanh/dsp/utils/Float4.h>
#include <tanh/dsp/utils/SoftLimiter.h>

#include <algorithm>
#include <array>

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

using thl::dsp::resonator::FmVoice;
using thl::dsp::resonator::Last;
using thl::dsp::resonator::Modal;
using thl::dsp::resonator::ResonatorModel;
using thl::dsp::resonator::String;
using thl::dsp::resonator::StringAndReverb;
using thl::dsp::resonator::SympatheticString;
using thl::dsp::resonator::SympatheticStringQuantized;

const int32_t k_max_polyphony = 4;
const int32_t k_num_strings = k_max_polyphony * 2;

struct PreparedVoiceParams {
    float m_frequency;
    float m_filter_cutoff;
    float m_filter_q;
};

class TANH_API RingsVoiceManager {
public:
    RingsVoiceManager() = default;
    ~RingsVoiceManager() = default;

    void prepare(uint16_t* reverb_buffer,
                 float sample_rate = thl::dsp::resonator::k_default_sample_rate);

    void process(const thl::dsp::resonator::RingsPerformanceState& performance_state,
                 const thl::dsp::resonator::RingsPatch& patch,
                 const thl::core::ConstBufferView& in,
                 thl::core::BufferView out,
                 thl::core::BufferView aux);

    inline bool bypass() const { return m_bypass; }
    inline void set_bypass(bool bypass) { m_bypass = bypass; }

    inline int32_t polyphony() const { return m_polyphony; }
    inline void set_polyphony(int32_t polyphony) {
        const int32_t old_polyphony = m_polyphony;
        m_polyphony = std::min(polyphony, k_max_polyphony);
        for (int32_t i = old_polyphony; i < m_polyphony; ++i) {
            m_note[i] = m_note[0] + static_cast<float>(i) * 0.05f;
        }
        m_dirty = true;
    }

    inline ResonatorModel model() const { return m_model; }
    inline void set_model(ResonatorModel model) {
        if (model != m_model) {
            m_model = model;
            m_dirty = true;
        }
    }

    RingsVoiceManager(const RingsVoiceManager&) = delete;
    RingsVoiceManager& operator=(const RingsVoiceManager&) = delete;

private:
    void configure_resonators();
    void prepare_voice_params(const thl::dsp::resonator::RingsPerformanceState& performance_state,
                              const thl::dsp::resonator::RingsPatch& patch);
    void render_modal_voice(int32_t voice,
                            const thl::dsp::resonator::RingsPerformanceState& performance_state,
                            const thl::dsp::resonator::RingsPatch& patch,
                            float frequency,
                            float filter_cutoff,
                            size_t size);
    // The string models, in three steps: each voice's excitation and its
    // strings' settings (prepare_string_voice()), then every string at once,
    // four side by side (render_strings()), then each voice's strings summed
    // in string order (collect_string_voice()). With the internal exciter a
    // voice's other strings follow its string 0 (render_strings_of_voice()).
    int32_t prepare_string_voice(
        int32_t voice,
        const thl::dsp::resonator::RingsPerformanceState& performance_state,
        const thl::dsp::resonator::RingsPatch& patch,
        float frequency,
        float filter_cutoff,
        size_t size);
    void render_strings(int32_t num_strings, size_t size);
    void render_strings_of_voice(int32_t voice, int32_t num_strings, size_t size);
    void collect_string_voice(int32_t voice, int32_t num_strings, size_t size);

    // The modal voice's settings and resonator, on its m_voice_input.
    // (render_modal_voice() below.)
    // An FM voice's settings for the block (process_voices() runs them).
    void prepare_fm_voice(int32_t voice,
                          const thl::dsp::resonator::RingsPerformanceState& performance_state,
                          const thl::dsp::resonator::RingsPatch& patch,
                          float frequency);

    inline float squash(float x) const {
        if (x < 0.5f) {
            x *= 2.0f;
            x *= x;
            x *= x;
            x *= x;
            x *= x;
            x *= 0.5f;
        } else {
            x = 2.0f - 2.0f * x;
            x *= x;
            x *= x;
            x *= x;
            x *= x;
            x = 1.0f - 0.5f * x;
        }
        return x;
    }

    void compute_sympathetic_strings_notes(float tonic,
                                           float note,
                                           float parameter,
                                           float* destination,
                                           size_t num_strings);

    float m_sample_rate = thl::dsp::resonator::k_default_sample_rate;
    float m_a3 = 440.0f / thl::dsp::resonator::k_default_sample_rate;

    bool m_bypass = false;
    bool m_dirty = true;

    ResonatorModel m_model = Modal;

    int32_t m_num_voices = 0;
    int32_t m_active_voice = 0;
    uint32_t m_step_counter = 0;
    int32_t m_polyphony = 1;

    std::array<thl::dsp::resonator::RingsModalResonator, k_max_polyphony> m_resonator;
    // The strings, four side by side: slot `voice * num_strings + string`
    // is lane slot % 4 of bank slot / 4 (the order the strings ran in one
    // after the other, so they draw the same dispersion noise).
    static constexpr size_t k_string_banks = k_num_strings / 4;
    std::array<thl::dsp::resonator::RingsString4, k_string_banks> m_strings;
    std::array<std::array<thl::dsp::utils::Float4, thl::dsp::resonator::k_max_block_size>,
               k_string_banks>
        m_string_in{};
    std::array<std::array<thl::dsp::utils::Float4, thl::dsp::resonator::k_max_block_size>,
               k_string_banks>
        m_string_out{};
    std::array<std::array<thl::dsp::utils::Float4, thl::dsp::resonator::k_max_block_size>,
               k_string_banks>
        m_string_aux{};
    // A single string (String, polyphony 1) runs on its own: four lanes for
    // one would cost more than they save. Chosen per configuration (a model
    // or polyphony change prepares every string anew).
    thl::dsp::resonator::RingsString m_single_string;
    bool single_string() const {
        return m_polyphony == 1 && (m_model == String || m_model == StringAndReverb);
    }
    // Each string slot's output, unpacked from the banks.
    std::array<std::array<float, thl::dsp::resonator::k_max_block_size>, k_num_strings>
        m_slot_out{};
    std::array<std::array<float, thl::dsp::resonator::k_max_block_size>, k_num_strings>
        m_slot_aux{};
    // Each voice's excitation for its strings.
    std::array<std::array<float, thl::dsp::resonator::k_max_block_size>, k_max_polyphony>
        m_voice_input{};
    std::array<thl::dsp::utils::CosineOscillator, k_num_strings> m_lfo;
    std::array<RingsFmVoice, k_max_polyphony> m_fm_voice;

    // The voices' excitation: a TPT low-pass (as thl::dsp::filter::Svf) and,
    // for the strings, a DC blocker (as thl::dsp::filter::DCBlocker), per
    // voice, run in one sample loop so the voices' short feedback chains
    // overlap (plain floats: the same arithmetic as each filter on its own).
    struct Excitation {
        std::array<float, k_max_polyphony> m_g{};
        std::array<float, k_max_polyphony> m_r{};
        std::array<float, k_max_polyphony> m_h{};
        std::array<float, k_max_polyphony> m_state_1{};
        std::array<float, k_max_polyphony> m_state_2{};
        std::array<float, k_max_polyphony> m_dc_pole{};
        std::array<float, k_max_polyphony> m_dc_x{};
        std::array<float, k_max_polyphony> m_dc_y{};
    };
    Excitation m_excitation;
    // Svf::set_f_q<Dirty>(cutoff, q) for `voice`'s lane.
    void set_excitation(int32_t voice, float cutoff, float q);
    // Every voice's excitation into m_voice_input: the active voice gets
    // `in` times `gain` (plus `pulse` at the first sample), the others
    // silence; through the low-pass and, when `dc`, the DC blocker. Voices
    // above the polyphony keep their state.
    void excite_voices(const float* in, float gain, float pulse, bool dc, size_t size);
    // One voice's excitation alone (the internal exciter's path): its
    // m_resonator_input through the low-pass, plus m_noise_burst_buffer, then
    // the DC blocker, into its m_voice_input.
    void excite_voice(int32_t voice, size_t size);
    std::array<thl::dsp::synth::Plucker, k_max_polyphony> m_plucker;

    std::array<float, k_max_polyphony> m_note;
    std::array<PreparedVoiceParams, k_max_polyphony> m_prepared;
    thl::dsp::analysis::NoteFilter m_note_filter;

    std::array<float, thl::dsp::resonator::k_max_block_size> m_resonator_input;
    std::array<float, thl::dsp::resonator::k_max_block_size> m_sympathetic_resonator_input;
    std::array<float, thl::dsp::resonator::k_max_block_size> m_noise_burst_buffer;

    std::array<float, thl::dsp::resonator::k_max_block_size> m_out_buffer;
    std::array<float, thl::dsp::resonator::k_max_block_size> m_aux_buffer;

    thl::dsp::fx::RingsReverb m_reverb;
    thl::dsp::utils::SoftLimiter m_limiter;

    static std::array<float, Last> m_model_gains;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
