// Cost per stereo callback at 48 kHz. Arguments: voice count, frames,
// requested speed (0 means ordinary automatic playback).
#include <benchmark/benchmark.h>
#include <tanh/dsp/granular/GrainEngine.h>
#include <tanh/dsp/sampler/SamplePlayer.h>
#include <tanh/dsp/sampler/ScrubHead.h>

#include <array>
#include <cmath>
#include <type_traits>
#include <vector>

namespace {
using namespace thl::dsp;
constexpr size_t k_frames = 480001;

template <bool Scan>
void run_scrub(benchmark::State& state) {
    auto const count = static_cast<size_t>(state.range(0));
    auto const block = static_cast<size_t>(state.range(1));
    auto const rate = static_cast<double>(state.range(2));
    std::vector<float> sample(k_frames);
    for (size_t i = 0; i < sample.size(); ++i) {
        sample[i] = static_cast<float>(std::sin(.0576 * i));
    }
    const float* channels[]{sample.data(), sample.data()};
    auto source = sampler::SampleView::of(channels, 2, sample.size());
    std::vector<std::array<float, 512>> data(count);
    std::vector<sampler::ScrubHead> heads(count);
    std::vector<std::conditional_t<Scan, granular::GrainEngine, sampler::SamplePlayer>> voices(
        count);
    granular::GrainParams params;
    params.m_channel_mode = granular::ChannelMode::TrueStereo;
    for (size_t i = 0; i < count; ++i) {
        auto& voice = voices[i];
        if constexpr (Scan) {
            voice.prepare(48000, 2);
        } else {
            voice.prepare(48000);
            if (rate) { voice.prepare_scrubbing(); }
        }
        heads[i].prepare(48000);
        if (rate) { heads[i].begin(.1 + i * .012); }
    }
    constexpr size_t k_segment = 7680;
    size_t elapsed = 0;
    for ([[maybe_unused]] auto _ : state) {
        for (size_t i = 0; i < count; ++i) {
            auto& voice = voices[i];
            auto& head = heads[i];
            if (rate && elapsed % k_segment == 0) {
                bool const forward = (elapsed / k_segment) % 2 == 0;
                head.move(.1 + i * .012 + (forward ? rate * k_segment / (k_frames - 1) : 0),
                          k_segment);
            }
            std::array<float*, 2> out{data[i].data(), data[i].data() + block};
            if constexpr (Scan) {
                params.m_scrub = &head;
                voice.render({&source, 1},
                             0,
                             params,
                             granular::HeadMode::Scan,
                             out.data(),
                             2,
                             block,
                             elapsed);
            } else {
                voice.render({&source, 1}, 0, out.data(), 2, block, &head);
            }
            benchmark::ClobberMemory();
        }
        elapsed += block;
    }
}
void BM_ScrubSample(benchmark::State& state) {
    run_scrub<false>(state);
}
void BM_ScrubLoop(benchmark::State& state) {
    run_scrub<true>(state);
}
BENCHMARK(BM_ScrubSample)
    ->ArgsProduct({{1, 10, 40}, {64, 128, 256}, {0, 2, 8}})
    ->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_ScrubLoop)
    ->ArgsProduct({{1, 10, 40}, {64, 128, 256}, {0, 2, 8}})
    ->Unit(benchmark::kMicrosecond);
}  // namespace
