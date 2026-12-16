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
// Part for the string synth easter egg.

#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/analysis/NoteFilter.h>
#include <tanh/dsp/filter/Svf.h>
#include <tanh/dsp/rings-resonator/RingsDsp.h>
#include <tanh/dsp/rings-resonator/RingsPatch.h>
#include <tanh/dsp/rings-resonator/RingsPerformanceState.h>
#include <tanh/dsp/rings-resonator/RingsStringSynthOscillator.h>
#include <tanh/dsp/rings-resonator/fx/RingsChorus.h>
#include <tanh/dsp/rings-resonator/fx/RingsEnsemble.h>
#include <tanh/dsp/rings-resonator/fx/RingsReverb.h>
#include <tanh/dsp/utils/SoftLimiter.h>
#include <tanh/dsp/utils/StringSynthEnvelope.h>

#include <array>

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

const int32_t k_max_string_synth_polyphony = 4;
const int32_t k_string_synth_voices = 12;
const int32_t k_max_chord_size = 8;
const int32_t k_num_harmonics = 3;
const int32_t k_num_formants = 3;

enum class FxType { Formant, Chorus, Reverb, Formant2, Ensemble, Reverb2, Last };

// Per-polyphony-group state: the base pitch, chord selection, AD envelope,
// and structure snapshot captured at note-on time.
struct VoiceGroup {
    float m_tonic;
    thl::dsp::utils::StringSynthEnvelope m_envelope;
    int32_t m_chord;
    float m_structure;
};

// Additive string synthesiser with chord voicing and effects routing.
//
// Unlike the physical-model String class (KS delay-line feedback), this is a
// purely additive engine: banks of StringSynthVoice oscillators render sine +
// cosine harmonic pairs whose amplitudes are set by an organ-stop-style
// "registration" table (11 presets, interpolated by the brightness parameter).
//
// Signal flow:
//   1. Note allocation -- incoming notes are assigned to polyphonic groups
//      (1-4) via round-robin.  A NoteFilter smooths pitch transitions and
//      handles strum/gate logic.
//   2. Chord expansion -- each group's tonic is expanded into up to
//      kMaxChordSize notes using a chord interval table indexed by chord
//      number and polyphony count.
//   3. Registration -- the brightness parameter interpolates between harmonic
//      amplitude presets (from pure fundamental through various overtone
//      combinations).
//   4. Envelopes -- each group has an AD envelope controlled by the damping
//      parameter (maps to attack/decay times).  Near-maximum damping
//      crossfades into a drone mode.
//   5. Effects -- the position parameter feeds one of six selectable
//      post-effects: formant filter (3-band SVF band-pass), chorus, ensemble,
//      or reverb (two variants each for formant and reverb).
//   6. Output -- a limiter normalises the stereo pair; aux is inverted to
//      prevent cancellation when summed externally.
class TANH_API RingsStringSynthPart {
public:
    RingsStringSynthPart() = default;
    ~RingsStringSynthPart() = default;

    void prepare(uint16_t* reverb_buffer,
                 float sample_rate = thl::dsp::resonator::k_default_sample_rate);

    void process(const thl::dsp::resonator::RingsPerformanceState& performance_state,
                 const thl::dsp::resonator::RingsPatch& patch,
                 const thl::core::ConstBufferView& in,
                 thl::core::BufferView out,
                 thl::core::BufferView aux);

    inline void set_polyphony(int32_t polyphony) {
        const int32_t old_polyphony = m_polyphony;
        m_polyphony = std::min(polyphony, k_max_string_synth_polyphony);
        for (int32_t i = old_polyphony; i < m_polyphony; ++i) {
            m_group[i].m_tonic = m_group[0].m_tonic + static_cast<float>(i) * 0.01f;
        }
        if (m_active_group >= m_polyphony) { m_active_group = 0; }
    }

    inline void set_fx(FxType fx_type) {
        if ((static_cast<int>(fx_type) % 3) != (static_cast<int>(m_fx_type) % 3)) {
            m_clear_fx = true;
        }
        m_fx_type = fx_type;
    }

    RingsStringSynthPart(const RingsStringSynthPart&) = delete;
    RingsStringSynthPart& operator=(const RingsStringSynthPart&) = delete;

private:
    // Run AD envelopes for each polyphonic group.  `shape` controls attack/
    // decay times and drone crossfade; results are written to `values`.
    void process_envelopes(float shape, uint8_t* flags, float* values);

    // Interpolate between organ-stop registration presets and scale by `gain`.
    // Writes kNumHarmonics * 2 amplitudes (sine + cosine pairs).
    void compute_registration(float gain, float registration, float* amplitudes);

    // Three-band formant filter (vowel selection + frequency shift).  Mixes
    // out + aux into a mono buffer, runs three SVF band-passes, and writes
    // the panned result back to out/aux.
    void process_formant_filter(float vowel,
                                float shift,
                                float resonance,
                                thl::core::BufferView out,
                                thl::core::BufferView aux);

    // Each voice's oscillators (a fundamental and its octaves), four voices
    // side by side: m_oscillator[harmonic][voice / 4], lane voice % 4.
    static constexpr size_t k_voice_banks = (k_string_synth_voices + 3) / 4;
    std::array<std::array<thl::dsp::synth::StringSynthOscillator4, k_voice_banks>, k_num_harmonics>
        m_oscillator;
    // A bank's output per harmonic (so the voices sum in their order).
    std::array<std::array<thl::dsp::utils::Float4, thl::dsp::resonator::k_max_block_size>,
               k_num_harmonics>
        m_oscillator_out;
    std::array<VoiceGroup, k_max_string_synth_polyphony> m_group;

    std::array<thl::dsp::filter::Svf, k_num_formants> m_formant_filter;
    thl::dsp::fx::RingsEnsemble m_ensemble;
    thl::dsp::fx::RingsReverb m_reverb;
    thl::dsp::fx::RingsChorus m_chorus;
    thl::dsp::utils::SoftLimiter m_limiter;

    float m_sample_rate = thl::dsp::resonator::k_default_sample_rate;
    float m_a3 = 440.0f / thl::dsp::resonator::k_default_sample_rate;

    int32_t m_num_voices = 0;
    int32_t m_active_group = 0;
    uint32_t m_step_counter = 0;
    int32_t m_polyphony = 1;
    int32_t m_acquisition_delay = 0;

    FxType m_fx_type = FxType::Ensemble;

    thl::dsp::analysis::NoteFilter m_note_filter;

    std::array<float, thl::dsp::resonator::k_max_block_size> m_filter_in_buffer;
    std::array<float, thl::dsp::resonator::k_max_block_size> m_filter_out_buffer;

    bool m_clear_fx = false;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
