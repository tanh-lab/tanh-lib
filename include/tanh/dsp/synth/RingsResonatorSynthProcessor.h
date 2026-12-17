#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>

#include <cstdint>
#include <memory>

namespace thl::inline THL_ABI_NAMESPACE::dsp::synth {

enum class RingsPolyphonyMode { One, Two, Four };

class TANH_API RingsResonatorSynthProcessor {
public:
    enum Parameter {
        Frequency = 0,
        Structure,
        Brightness,
        Damping,
        Position,
        OddEvenMix,
        DryWet,
        Model,
        Polyphony,
        NumParameters
    };

    using PolyphonyMode = RingsPolyphonyMode;

    RingsResonatorSynthProcessor();
    virtual ~RingsResonatorSynthProcessor();

    RingsResonatorSynthProcessor(const RingsResonatorSynthProcessor&) = delete;
    RingsResonatorSynthProcessor& operator=(const RingsResonatorSynthProcessor&) = delete;
    RingsResonatorSynthProcessor(RingsResonatorSynthProcessor&&) noexcept;
    RingsResonatorSynthProcessor& operator=(RingsResonatorSynthProcessor&&) noexcept;

    void prepare(double sample_rate, int max_block_size);
    void reset() noexcept;
    void process(const thl::core::ConstBufferView& input, thl::core::BufferView output);
    int get_latency() const;

protected:
    virtual float get_parameter_float(Parameter parameter) = 0;
    virtual int get_parameter_int(Parameter parameter) = 0;

private:
    static constexpr size_t k_block_size = 24;

    struct EngineState;
    std::unique_ptr<EngineState> m_engine;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::synth
