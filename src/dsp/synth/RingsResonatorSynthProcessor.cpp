#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/RingBuffer.h>
#include <tanh/dsp/rings-resonator/RingsStringSynthPart.h>
#include <tanh/dsp/rings-resonator/RingsStrummer.h>
#include <tanh/dsp/rings-resonator/RingsVoiceManager.h>
#include <tanh/dsp/rings-resonator/fx/RingsReverb.h>
#include <tanh/dsp/synth/RingsResonatorSynthProcessor.h>
#include <tanh/dsp/utils/ParamSmoother.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "tanh/dsp/rings-resonator/RingsDsp.h"
#include "tanh/dsp/rings-resonator/RingsPatch.h"
#include "tanh/dsp/rings-resonator/RingsPerformanceState.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

struct RingsResonatorSynthProcessor::EngineState {
    RingsVoiceManager m_part;
    RingsStringSynthPart m_string_synth;
    thl::dsp::resonator::RingsStrummer m_strummer;

    std::array<uint16_t, thl::dsp::fx::RingsReverb::k_reverb_buffer_size> m_reverb_buffer = {};

    thl::dsp::resonator::RingsPatch m_patch{.m_structure = 0.5f,
                                            .m_brightness = 0.5f,
                                            .m_damping = 0.5f,
                                            .m_position = 0.5f};
    thl::dsp::resonator::RingsPerformanceState m_performance_state{.m_strum = false,
                                                                   .m_internal_exciter = false,
                                                                   .m_internal_strum = false,
                                                                   .m_internal_note = false,
                                                                   .m_tonic = 12.0f,
                                                                   .m_note = 48.0f,
                                                                   .m_fm = 0.0f,
                                                                   .m_chord = 0};

    float m_frequency = 440.0f;
    float m_odd_even_mix = 0.5f;
    float m_dry_wet = 1.0f;

    // Model / polyphony switching. Swapping either one re-configures the
    // resonators and jumps the wet signal (a click), so a change fades the wet
    // output to zero, swaps at zero and fades back in. The targets are what the
    // parameters ask for; the active pair is what renders. The dry path is
    // untouched.
    enum class SwitchPhase { Idle, FadingOut, FadingIn };
    resonator::ResonatorModel m_target_model = resonator::Modal;
    int m_target_polyphony = 1;
    resonator::ResonatorModel m_model = resonator::Modal;
    int m_polyphony_voices = 1;
    SwitchPhase m_switch_phase = SwitchPhase::Idle;
    float m_switch_gain = 1.0f;
    float m_switch_step = 1.0f;
    // After a swap, no new fade-out starts for this many samples, so a value
    // flickering across a choice boundary can't chop the sound continuously.
    int m_switch_hold_samples = 0;
    int m_switch_hold_remaining = 0;
    // The first render after prepare takes the targets directly (nothing is
    // sounding yet, so there is nothing to fade).
    bool m_switch_settled = false;

    utils::ParamSmoother m_frequency_smoother;
    utils::ParamSmoother m_structure_smoother;
    utils::ParamSmoother m_brightness_smoother;
    utils::ParamSmoother m_damping_smoother;
    utils::ParamSmoother m_position_smoother;
    utils::ParamSmoother m_odd_even_smoother;
    utils::ParamSmoother m_dry_wet_smoother;

    double m_host_sample_rate = 48000.0;
    int m_latency = static_cast<int>(k_block_size);
    thl::core::RingBuffer<float> m_dry_delay_line;

    thl::core::RingBuffer<float> m_input_fifo;
    thl::core::RingBuffer<float> m_output_fifo_odd;
    thl::core::RingBuffer<float> m_output_fifo_even;
    // A host block's outputs from the FIFOs (max_block_size each).
    std::vector<float> m_odd_scratch;
    std::vector<float> m_even_scratch;
    std::vector<float> m_dry_scratch;

    void prepare(double sample_rate, int max_block_size) {
        m_host_sample_rate = sample_rate;
        m_latency = static_cast<int>(k_block_size);

        m_dry_delay_line.initialise_with_positions(1, m_latency + max_block_size + 16);
        m_input_fifo.initialise_with_positions(1, max_block_size + k_block_size);
        m_output_fifo_odd.initialise_with_positions(1, max_block_size + k_block_size);
        m_output_fifo_even.initialise_with_positions(1, max_block_size + k_block_size);
        m_odd_scratch.assign(static_cast<size_t>(max_block_size), 0.0f);
        m_even_scratch.assign(static_cast<size_t>(max_block_size), 0.0f);
        m_dry_scratch.assign(static_cast<size_t>(max_block_size), 0.0f);

        // 10 ms each way: 5 ms still let the new model's first cycles through
        // with an edge; 10 ms rounds them off without a long gap.
        constexpr double k_switch_fade_seconds = 0.010;
        constexpr double k_switch_hold_seconds = 0.02;
        m_switch_step = static_cast<float>(
            1.0 / std::max(1.0, std::round(k_switch_fade_seconds * sample_rate)));
        m_switch_hold_samples = static_cast<int>(std::round(k_switch_hold_seconds * sample_rate));
        reset();
    }

    void reset() noexcept {
        const double sample_rate = m_host_sample_rate;
        m_dry_delay_line.clear_with_positions();
        m_input_fifo.clear_with_positions();
        m_output_fifo_odd.clear_with_positions();
        m_output_fifo_even.clear_with_positions();
        m_reverb_buffer.fill(0);
        const auto sr = static_cast<float>(sample_rate);

        m_part.prepare(m_reverb_buffer.data(), sr);
        m_string_synth.prepare(m_reverb_buffer.data(), sr);
        m_strummer.prepare(0.01f, sr / k_block_size, sr);

        m_switch_phase = SwitchPhase::Idle;
        m_switch_gain = 1.0f;
        m_switch_hold_remaining = 0;
        m_switch_settled = false;

        constexpr float k_smooth_time = 0.05f;
        m_frequency_smoother.prepare(sample_rate, k_smooth_time);
        m_structure_smoother.prepare(sample_rate, k_smooth_time);
        m_brightness_smoother.prepare(sample_rate, k_smooth_time);
        m_damping_smoother.prepare(sample_rate, k_smooth_time);
        m_position_smoother.prepare(sample_rate, k_smooth_time);
        m_odd_even_smoother.prepare(sample_rate, k_smooth_time);
        m_dry_wet_smoother.prepare(sample_rate, k_smooth_time);
    }

    bool switch_pending() const {
        return m_target_model != m_model || m_target_polyphony != m_polyphony_voices;
    }

    // Decides, once per Rings block, whether to start / cancel a fade or swap
    // the active model and polyphony (only ever at zero wet gain).
    void update_switch_phase() {
        if (!m_switch_settled) {
            m_model = m_target_model;
            m_polyphony_voices = m_target_polyphony;
            m_switch_settled = true;
            return;
        }
        bool const pending = switch_pending();
        switch (m_switch_phase) {
            case SwitchPhase::Idle:
                if (pending && m_switch_hold_remaining <= 0) {
                    m_switch_phase = SwitchPhase::FadingOut;
                }
                break;
            case SwitchPhase::FadingOut:
                if (!pending) {
                    // The target came back before the swap: just fade back in.
                    m_switch_phase = SwitchPhase::FadingIn;
                } else if (m_switch_gain <= 0.0f) {
                    m_model = m_target_model;
                    m_polyphony_voices = m_target_polyphony;
                    m_switch_hold_remaining = m_switch_hold_samples;
                    m_switch_phase = SwitchPhase::FadingIn;
                }
                break;
            case SwitchPhase::FadingIn:
                // Latest target wins: fade out again from the current gain.
                if (pending && m_switch_hold_remaining <= 0) {
                    m_switch_phase = SwitchPhase::FadingOut;
                }
                break;
        }
    }

    // Per-sample wet gain for the current phase.
    float next_switch_gain() {
        if (m_switch_phase == SwitchPhase::FadingOut) {
            m_switch_gain = std::max(0.0f, m_switch_gain - m_switch_step);
        } else if (m_switch_phase == SwitchPhase::FadingIn) {
            m_switch_gain = std::min(1.0f, m_switch_gain + m_switch_step);
            if (m_switch_gain >= 1.0f) { m_switch_phase = SwitchPhase::Idle; }
        }
        return m_switch_gain;
    }

    void render_block(const float* input, float* out_odd, float* out_even) {
        update_switch_phase();

        float const midi_note = 12.0f * std::log2(m_frequency / 27.5f);
        m_performance_state.m_note = midi_note;

        if (m_part.polyphony() != m_polyphony_voices) {
            m_part.set_polyphony(m_polyphony_voices);
            m_string_synth.set_polyphony(m_polyphony_voices);
        }
        m_part.set_model(m_model);
        m_string_synth.set_fx(static_cast<FxType>(static_cast<int>(m_model)));

        std::array<float, k_block_size> in;
        std::copy(input, input + k_block_size, in.data());

        std::array<float, k_block_size> out = {};
        std::array<float, k_block_size> aux = {};

        thl::core::ConstBufferView const in_view(in.data(), k_block_size);
        thl::core::BufferView const out_view(out.data(), k_block_size);
        thl::core::BufferView const aux_view(aux.data(), k_block_size);

        m_strummer.process(in_view, &m_performance_state);

        if (m_model == resonator::StringAndReverb) {
            m_string_synth.process(m_performance_state, m_patch, in_view, out_view, aux_view);
        } else {
            m_part.process(m_performance_state, m_patch, in_view, out_view, aux_view);
        }

        for (size_t i = 0; i < k_block_size; ++i) {
            float const gain = next_switch_gain();
            out_odd[i] = std::clamp(out[i], -1.0f, 1.0f) * gain;
            out_even[i] = std::clamp(aux[i], -1.0f, 1.0f) * gain;
        }
        m_switch_hold_remaining =
            std::max(0, m_switch_hold_remaining - static_cast<int>(k_block_size));
    }
};

RingsResonatorSynthProcessor::RingsResonatorSynthProcessor()
    : m_engine(std::make_unique<EngineState>()) {}

RingsResonatorSynthProcessor::~RingsResonatorSynthProcessor() = default;

RingsResonatorSynthProcessor::RingsResonatorSynthProcessor(
    RingsResonatorSynthProcessor&&) noexcept = default;

RingsResonatorSynthProcessor& RingsResonatorSynthProcessor::operator=(
    RingsResonatorSynthProcessor&&) noexcept = default;

void RingsResonatorSynthProcessor::reset() noexcept {
    m_engine->reset();
}

void RingsResonatorSynthProcessor::prepare(double sample_rate, int max_block_size) {
    m_engine->prepare(sample_rate, max_block_size);
}

void RingsResonatorSynthProcessor::process(const thl::core::ConstBufferView& input,
                                           thl::core::BufferView output) {
    const float* input_ptr = input.get_read_pointer(0);
    float* output_ptr = output.get_write_pointer(0);
    int const num_samples = static_cast<int>(input.get_num_samples());

    auto& e = *m_engine;

    float const frequency = get_parameter_float(Parameter::Frequency);
    float const structure = get_parameter_float(Parameter::Structure);
    float const brightness = get_parameter_float(Parameter::Brightness);
    float const damping = get_parameter_float(Parameter::Damping);
    float const position = get_parameter_float(Parameter::Position);
    float odd_even_mix = get_parameter_float(Parameter::OddEvenMix);
    odd_even_mix = 0.05f + std::clamp(odd_even_mix, 0.0f, 1.0f) * 0.9f;
    float const dry_wet = get_parameter_float(Parameter::DryWet);
    int const model = get_parameter_int(Parameter::Model);
    int const polyphony = get_parameter_int(Parameter::Polyphony);

    e.m_frequency = frequency;
    e.m_patch.m_structure = structure;
    e.m_patch.m_brightness = brightness;
    e.m_patch.m_damping = damping;
    e.m_patch.m_position = position;
    e.m_odd_even_mix = odd_even_mix;
    e.m_dry_wet = dry_wet;
    // Modulated reads are unclamped: an out-of-range model indexes past the
    // voice manager's per-model gain table.
    // The swap itself happens in render_block, behind a wet fade.
    e.m_target_model = static_cast<resonator::ResonatorModel>(
        std::clamp(model, 0, static_cast<int>(resonator::Last) - 1));

    static constexpr std::array<int, 3> k_poly_voices = {1, 2, 4};
    int const poly_index = std::clamp(polyphony, 0, 2);
    e.m_target_polyphony = k_poly_voices[static_cast<size_t>(poly_index)];

    e.m_frequency_smoother.set_target(e.m_frequency);
    e.m_structure_smoother.set_target(e.m_patch.m_structure);
    e.m_brightness_smoother.set_target(e.m_patch.m_brightness);
    e.m_damping_smoother.set_target(e.m_patch.m_damping);
    e.m_position_smoother.set_target(e.m_patch.m_position);
    e.m_odd_even_smoother.set_target(e.m_odd_even_mix);
    e.m_dry_wet_smoother.set_target(e.m_dry_wet);

    e.m_frequency = e.m_frequency_smoother.skip(num_samples);
    e.m_patch.m_structure = e.m_structure_smoother.skip(num_samples);
    e.m_patch.m_brightness = e.m_brightness_smoother.skip(num_samples);
    e.m_patch.m_damping = e.m_damping_smoother.skip(num_samples);
    e.m_patch.m_position = e.m_position_smoother.skip(num_samples);
    e.m_odd_even_mix = e.m_odd_even_smoother.skip(num_samples);
    e.m_dry_wet = e.m_dry_wet_smoother.skip(num_samples);

    // The FIFOs a block at a time (push_block() / pop_block() are what the
    // per-sample calls did, without their per-sample bookkeeping).
    const auto n = static_cast<size_t>(num_samples);
    e.m_dry_delay_line.push_block(0, input_ptr, n);
    e.m_input_fifo.push_block(0, input_ptr, n);

    while (e.m_input_fifo.get_available_samples(0) >= k_block_size) {
        std::array<float, k_block_size> block_input;
        std::array<float, k_block_size> block_odd;
        std::array<float, k_block_size> block_even;

        e.m_input_fifo.pop_block(0, block_input.data(), k_block_size);

        e.render_block(block_input.data(), block_odd.data(), block_even.data());

        e.m_output_fifo_odd.push_block(0, block_odd.data(), k_block_size);
        e.m_output_fifo_even.push_block(0, block_even.data(), k_block_size);
    }

    const float odd_gain = 1.0f - e.m_odd_even_mix;
    const float even_gain = e.m_odd_even_mix;

    // What there is, then silence (pop_block() fills the rest with zeros).
    float* const odd = e.m_odd_scratch.data();
    float* const even = e.m_even_scratch.data();
    float* const dry = e.m_dry_scratch.data();
    e.m_output_fifo_odd.pop_block(0, odd, n);
    e.m_output_fifo_even.pop_block(0, even, n);
    // The dry path only once it holds more than the latency: the samples above
    // it, then silence.
    const size_t dry_available = e.m_dry_delay_line.get_available_samples(0);
    const auto latency = static_cast<size_t>(e.m_latency);
    const size_t dry_count = dry_available > latency ? std::min(n, dry_available - latency) : 0;
    e.m_dry_delay_line.pop_block(0, dry, dry_count);
    std::fill(dry + dry_count, dry + n, 0.0f);

    const float wet_gain = e.m_dry_wet;
    const float dry_gain = 1.0f - e.m_dry_wet;

    for (size_t i = 0; i < n; ++i) {
        output_ptr[i] = odd[i] * odd_gain + even[i] * even_gain;
        output_ptr[i] = output_ptr[i] * wet_gain + dry[i] * dry_gain;
    }
}

int RingsResonatorSynthProcessor::get_latency() const {
    return m_engine->m_latency;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
