// The saturator per block: the oversampling filters and one tanh per oversampled sample.
// Arguments: the oversampling factor, the number of channels, ADAA (1 on, 0 off) and the
// filter (0 LinearPhase, 1 LowLatency); 256-frame blocks at 48 kHz.
// Part of benchmark_dsp, whose main is in benchmark_Granular.cpp.

#include <benchmark/benchmark.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/fx/Saturator.h>
#include <tanh/dsp/utils/Oversampler.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace {

constexpr double k_sample_rate = 48000.0;
constexpr size_t k_block = 256;

/// Drive 12 dB, asymmetry 0.3, ADAA as constructed.
class BenchSaturator : public thl::dsp::fx::SaturatorImpl {
public:
    BenchSaturator(thl::dsp::utils::Oversampler::Factor factor,
                   thl::dsp::utils::Oversampler::Filter filter,
                   bool antialiasing)
        : SaturatorImpl(factor, filter), m_antialiasing(antialiasing ? 1.0f : 0.0f) {}

protected:
    float get_parameter_float(Parameter parameter, uint32_t /*modulation_offset*/) override {
        switch (parameter) {
            case Drive: return 12.0f;
            case Asymmetry: return 0.3f;
            case Antialiasing: return m_antialiasing;
            default: return 0.0f;
        }
    }

private:
    float m_antialiasing;
};

void BM_Saturator(benchmark::State& state) {
    const auto factor = static_cast<thl::dsp::utils::Oversampler::Factor>(state.range(0));
    const auto num_channels = static_cast<size_t>(state.range(1));
    const auto filter = state.range(3) == 0 ? thl::dsp::utils::Oversampler::Filter::LinearPhase
                                            : thl::dsp::utils::Oversampler::Filter::LowLatency;
    BenchSaturator saturator(factor, filter, state.range(2) != 0);
    saturator.prepare(k_sample_rate, k_block, num_channels);

    std::vector<std::vector<float>> data(num_channels, std::vector<float>(k_block));
    std::array<float*, 2> channels{};
    for (size_t ch = 0; ch < num_channels; ++ch) { channels[ch] = data[ch].data(); }
    std::vector<float> input(k_block);
    for (size_t n = 0; n < k_block; ++n) {
        input[n] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 440.0 *
                                                     static_cast<double>(n) / k_sample_rate));
    }

    for ([[maybe_unused]] auto _ : state) {
        for (auto& channel : data) { channel = input; }
        saturator.process(thl::core::BufferView(channels.data(), num_channels, k_block));
        benchmark::DoNotOptimize(data.front().data());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(k_block * num_channels));
}

}  // namespace

BENCHMARK(BM_Saturator)
    ->Args({2, 1, 0, 0})
    ->Args({2, 1, 1, 0})
    ->Args({4, 1, 0, 0})
    ->Args({4, 1, 1, 0})
    ->Args({4, 2, 0, 0})
    ->Args({4, 2, 1, 0})
    ->Args({2, 1, 0, 1})
    ->Args({2, 1, 1, 1})
    ->Args({4, 1, 0, 1})
    ->Args({4, 1, 1, 1})
    ->Args({4, 2, 1, 1});
