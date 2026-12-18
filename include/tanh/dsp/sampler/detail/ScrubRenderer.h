#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/ScrubHead.h>

#include <array>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail {
class ScrubReader;

// Per-player audio state. The motion follower is shared with the granular
// scanner, but only sample playback needs filtering and transition fades.
class ScrubRenderer {
public:
    void prepare(double sample_rate);
    void reset();
    bool prepared() const { return m_reader != nullptr; }
    bool active() const { return m_active; }
    void transition();
    void render(const SampleView& source,
                const LoopRegion& region,
                ScrubHead& scrub,
                float* const* out,
                size_t channels,
                size_t frames);
    void resume(float* const* out, size_t channels, size_t frames);

private:
    using Frame = std::array<float, k_max_channels>;
    const ScrubReader* m_reader{};
    bool m_active{};
    double m_scrub_gain{};
    Frame m_previous{}, m_residual{};
    double m_residual_gain{}, m_smoothing{};
};
}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail
