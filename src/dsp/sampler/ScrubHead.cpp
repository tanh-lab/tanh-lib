#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/ScrubHead.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

void ScrubHead::prepare(double sample_rate, double follow_hz) {
    m_follower.prepare(sample_rate, k_max_speed);
    m_follower.set_follow_hz(follow_hz);
    m_jump = .5 * sample_rate;
    end();
}

void ScrubHead::begin(double position) noexcept {
    if (!std::isfinite(position)) { return; }
    m_active = m_start = true;
    m_remaining = 0;
    m_target = std::clamp(position, 0., 1.);
}

void ScrubHead::move(double position, size_t frames) noexcept {
    if (!m_active || !std::isfinite(position)) { return; }
    m_destination = std::clamp(position, 0., 1.);
    m_remaining = std::max<size_t>(1, frames);
    m_delta = (m_destination - m_target) / static_cast<double>(m_remaining);
}

double ScrubHead::project(double normalized) const noexcept {
    double const p = normalized * static_cast<double>(m_total - 1);
    return clamp_to_region(m_region.to_virtual(p));
}

double ScrubHead::clamp_to_region(double v) const noexcept {
    auto const lo = static_cast<double>(m_region.m_start);
    auto const hi = static_cast<double>(m_region.m_end - 1);
    // In a wrapped window the excluded gap has a boundary on each side.
    if (m_region.wraps() && v > hi && v - hi > lo + static_cast<double>(m_total) - v) { return lo; }
    return std::clamp(v, lo, hi);
}

void ScrubHead::bind(const LoopRegion& region, size_t total_frames) noexcept {
    if (!total_frames || !region.size()) {
        end();
        return;
    }
    if (m_start || m_total != total_frames || region.m_start != m_region.m_start ||
        region.m_end != m_region.m_end || region.m_reverse != m_region.m_reverse ||
        region.m_total != m_region.m_total) {
        // Preserve momentum across marker automation. Only a new gesture,
        // new source length or displaced read position needs a fresh start.
        bool const restart = m_start || m_total != total_frames;
        bool const flipped = region.m_reverse != m_region.m_reverse;
        double const physical = m_region.physical(position());
        m_total = total_frames;
        m_region = region;
        double const target = project(m_target);
        if (restart) {
            m_follower.reset(target);
        } else {
            // In a reversed window the same physical frame has a different
            // virtual coordinate each time a boundary moves.
            double const mapped = region.to_virtual(physical);
            double const bounded = clamp_to_region(mapped);
            if (flipped || mapped != bounded) {
                m_follower.reset(bounded);
            } else {
                m_follower.rebase(mapped);
            }
            m_follower.set_target_position(target);
        }
        m_start = false;
    }
}

double ScrubHead::step() noexcept TANH_NONBLOCKING_FUNCTION {
    if (!m_active || m_start) { return position(); }
    if (m_remaining) {
        m_target += m_delta;
        if (--m_remaining == 0) { m_target = m_destination; }
        double const target = project(m_target);
        // A seek on a long recording should never leave seconds of catch-up.
        if (std::abs(target - position()) > m_jump) { m_follower.reset(target); }
        m_follower.set_target_position(target);
    }
    double const next = m_follower.step();
    double const bounded = std::clamp(next,
                                      static_cast<double>(m_region.m_start),
                                      static_cast<double>(m_region.m_end - 1));
    if (next != bounded) {
        m_follower.reset(bounded);
        m_follower.set_target_position(project(m_target));
    }
    return bounded;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
