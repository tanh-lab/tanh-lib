#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/LoopRegion.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/ScrubHead.h>
#include <tanh/dsp/sampler/detail/ScrubRenderer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "ScrubReader.h"

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail {
void ScrubRenderer::prepare(double sample_rate) {
    m_reader = &ScrubReader::shared();
    m_smoothing = std::min(1., 1. / (.003 * sample_rate));
}

void ScrubRenderer::reset() {
    m_active = false;
    m_previous = {};
    m_scrub_gain = m_residual_gain = 0;
}

void ScrubRenderer::transition() {
    m_residual = m_previous;
    m_residual_gain = 1;
    m_scrub_gain = 0;
}

void ScrubRenderer::render(const SampleView& source,
                           const LoopRegion& region,
                           ScrubHead& scrub,
                           float* const* out,
                           size_t channels,
                           size_t frames) {
    m_active = true;
    Frame frame{};
    for (size_t i = 0; i < frames; ++i) {
        double const previous = scrub.position();
        double const position = scrub.step();
        if (std::abs(position - previous) > ScrubHead::k_max_speed + .001) { transition(); }
        // A stopped read would hold DC. Fade to silence around zero speed.
        double const gain = std::clamp((std::abs(scrub.speed()) - .003) * 12., 0., 1.);
        m_scrub_gain += m_smoothing * (gain - m_scrub_gain);
        if (gain == 0 && m_scrub_gain < .00001) { m_scrub_gain = 0; }
        if (m_scrub_gain > 0) {
            m_reader->read(source, region, position, scrub.speed(), {frame.data(), channels});
        }
        for (size_t ch = 0; ch < channels; ++ch) {
            float const sample = frame[ch] * static_cast<float>(m_scrub_gain);
            out[ch][i] = m_previous[ch] =
                sample + static_cast<float>(m_residual_gain) * (m_residual[ch] - sample);
        }
        m_residual_gain = std::max(0., m_residual_gain - m_smoothing);
    }
}

void ScrubRenderer::resume(float* const* out, size_t channels, size_t frames) {
    if (m_active) {
        transition();
        m_active = false;
    }
    // Bridge the last scrub frame to the resumed transport. Keep the
    // normal inner loop unchanged when no gesture is in progress.
    for (size_t i = 0; i < frames && m_residual_gain > 0; ++i) {
        for (size_t ch = 0; ch < channels; ++ch) {
            out[ch][i] += static_cast<float>(m_residual_gain) * (m_residual[ch] - out[ch][i]);
        }
        m_residual_gain = std::max(0., m_residual_gain - m_smoothing);
    }
    if (frames) {
        for (size_t ch = 0; ch < channels; ++ch) { m_previous[ch] = out[ch][frames - 1]; }
    }
}
}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail
