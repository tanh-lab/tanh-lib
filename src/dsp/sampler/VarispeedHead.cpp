#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/VarispeedHead.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

namespace {

// Kernel `weights` applied to `data` (circular, `frames` long) from frame `first` on.
float read_circular(const float* data,
                    FramePos frames,
                    FramePos first,
                    std::span<const float> weights) noexcept TANH_NONBLOCKING_FUNCTION {
    FramePos index = first % frames;
    if (index < 0) { index += frames; }
    auto const count = static_cast<FramePos>(weights.size());
    float sum = 0.0f;
    if (index + count <= frames) {
        const float* in = data + index;
        for (size_t j = 0; j < weights.size(); ++j) { sum += weights[j] * in[j]; }
        return sum;
    }
    for (const float w : weights) {  // across the end, possibly several times round
        sum += w * data[index];
        if (++index == frames) { index = 0; }
    }
    return sum;
}

}  // namespace

void VarispeedHead::prepare(double sample_rate, const VarispeedSettings& settings) {
    if (!(sample_rate > 0.0) || !std::isfinite(sample_rate)) {
        throw std::invalid_argument("VarispeedHead: sample rate must be positive");
    }
    if (!(settings.m_max_speed > 0.0) || !std::isfinite(settings.m_max_speed)) {
        throw std::invalid_argument("VarispeedHead: max speed must be positive");
    }
    m_settings = settings;
    m_settings.m_zero_crossings = std::max<size_t>(1, settings.m_zero_crossings);
    m_kernel.prepare(m_settings.m_zero_crossings, m_settings.m_max_speed);
    m_weights.assign(m_kernel.max_taps(), 0.0f);
    m_follower.prepare(sample_rate, m_settings.m_max_speed);
}

void VarispeedHead::process(std::span<const SampleView> sources,
                            float* const* out,
                            size_t num_frames) noexcept TANH_NONBLOCKING_FUNCTION {
    if (!m_kernel.prepared()) {
        for (size_t i = 0; i < sources.size(); ++i) { std::fill_n(out[i], num_frames, 0.0f); }
        return;
    }

    for (size_t n = 0; n < num_frames; ++n) {
        // Read where the head is, with the cutoff of the step it makes from here.
        double const position = m_follower.position();
        m_follower.step();
        double const speed = std::abs(m_follower.speed());

        double const whole = std::floor(position);
        auto const taps = m_kernel.compute(position - whole, std::max(1.0, speed), m_weights);
        auto const weights = std::span<const float>(m_weights).first(taps.m_count);
        FramePos const first = static_cast<FramePos>(whole) + taps.m_first;
        float const gain =
            m_level_follows_speed ? std::min(static_cast<float>(speed), m_max_level_gain) : 1.0f;

        for (size_t i = 0; i < sources.size(); ++i) {
            const SampleView& view = sources[i];
            if (!view.valid() || view.m_channels[0] == nullptr) {
                out[i][n] = 0.0f;
                continue;
            }
            auto const frames = static_cast<FramePos>(view.m_num_frames);
            out[i][n] = gain * read_circular(view.m_channels[0], frames, first, weights);
        }
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
