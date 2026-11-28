#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/VarispeedHead.h>
#include <tanh/dsp/sampler/VarispeedWriter.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

void VarispeedWriter::prepare(double sample_rate, const VarispeedSettings& settings) {
    if (!(sample_rate > 0.0) || !std::isfinite(sample_rate)) {
        throw std::invalid_argument("VarispeedWriter: sample rate must be positive");
    }
    if (!(settings.m_max_speed > 0.0) || !std::isfinite(settings.m_max_speed)) {
        throw std::invalid_argument("VarispeedWriter: max speed must be positive");
    }
    m_settings = settings;
    m_settings.m_zero_crossings = std::max<size_t>(1, settings.m_zero_crossings);

    // The cutoff min(1, |speed|) is a stretch of 1 / |speed|, held from |speed| = 1 / max_speed
    // down: the kernel at its widest spans max_taps() input frames around the crossing.
    m_kernel.prepare(m_settings.m_zero_crossings, m_settings.m_max_speed);
    m_weights.assign(m_kernel.max_taps(), 0.0f);
    m_latency = m_kernel.max_taps() / 2;

    // A crossing in the newest step reads up to latency() + half - 1 frames back, half <=
    // latency().
    m_history.assign(std::bit_ceil(2 * m_latency), 0.0f);
    m_history_mask = m_history.size() - 1;

    m_follower.prepare(sample_rate, m_settings.m_max_speed);
    reset(0.0);
}

void VarispeedWriter::reset(double position) {
    m_follower.reset(position);
    std::ranges::fill(m_history, 0.0f);
    m_newest = 0;
    m_end = 0;
}

void VarispeedWriter::write_frame(std::span<float> tape,
                                  size_t frame,
                                  double fraction,
                                  double stretch) noexcept TANH_NONBLOCKING_FUNCTION {
    // Read at input time (newest - latency) + fraction. The taps start at m_first (<= 0) from
    // that time's floor, latency - m_first frames back from the newest input frame.
    auto const taps = m_kernel.compute(std::clamp(fraction, 0.0, 1.0), stretch, m_weights);
    size_t const back = m_latency + static_cast<size_t>(-taps.m_first);
    size_t index = (m_newest + m_history.size() - back) & m_history_mask;
    float sum = 0.0f;
    for (size_t j = 0; j < taps.m_count; ++j) {
        sum += m_weights[j] * m_history[index];
        index = (index + 1) & m_history_mask;
    }
    tape[frame] = sum;
}

size_t VarispeedWriter::process(std::span<const float> input,
                                std::span<float> tape) noexcept TANH_NONBLOCKING_FUNCTION {
    if (!m_kernel.prepared()) { return m_end; }

    // The last frame on the tape, as a double so that any position clamps into the tape
    // before it is converted.
    double const last_frame = static_cast<double>(tape.size()) - 1.0;

    for (const float sample : input) {
        m_newest = (m_newest + 1) & m_history_mask;
        m_history[m_newest] = sample;

        double const from = m_follower.position();
        double const to = m_follower.step();
        double const step = to - from;
        double const speed = std::abs(step);
        if (!(speed > 0.0)) { continue; }  // still: the cylinder does not turn

        // The tape frames k this step crosses, at (k - from) / step of it: from <= k < to
        // forwards, to < k <= from backwards. Each instant of the motion belongs to one step,
        // so a frame is written once per pass over it.
        double lowest = step > 0.0 ? std::ceil(from) : std::floor(to) + 1.0;
        double highest = step > 0.0 ? std::ceil(to) - 1.0 : std::floor(from);
        lowest = std::max(lowest, 0.0);
        highest = std::min(highest, last_frame);
        if (lowest > highest) { continue; }

        double const stretch = speed < 1.0 ? 1.0 / speed : 1.0;  // cutoff min(1, |speed|)
        auto const k_lowest = static_cast<size_t>(lowest);
        auto const k_highest = static_cast<size_t>(highest);
        for (size_t k = k_lowest; k <= k_highest; ++k) {
            double const fraction = (static_cast<double>(k) - from) / step;
            write_frame(tape, k, fraction, stretch);
        }
        m_end = std::max(m_end, k_highest + 1);
    }
    return m_end;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
