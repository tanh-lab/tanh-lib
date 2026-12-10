#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/LoopRegion.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/ZeroCrossing.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/**
 * @brief Turns region markers into a playable LoopRegion.
 *
 * Two ways to describe the region:
 * - resolve_window(): Start, a signed Window (|Window| of the sample,
 *   negative plays backwards from Start) and Loop relative to the region in
 *   playing direction. A region running past either end of the sample wraps
 *   round (LoopRegion::wraps()), so the Window's length is always kept.
 * - resolve(): absolute Start / End / Loop (End before Start plays
 *   backwards). Never wraps: at the sample's edge Start gives way.
 *
 * On top of the raw region:
 * - **Minimum span:** the region is at least `min_span` frames long, so a
 *   Window near 0 or End == Start never goes silent.
 * - **Snap** (optional): the entry, the exit and Loop move to the nearest
 *   upward zero crossing within `snap_radius` frames, without crossing the
 *   minimum span. The direction is always the raw markers'.
 * - **Joined:** whether both ends of the loop jump (the exit, and the frame
 *   the head re-enters at) landed on crossings, i.e. the join is in phase and
 *   an equal-gain crossfade is right.
 *
 * The result is cached on its inputs (the markers, the snap flag and the
 * view's first-channel address and length), so an unmoved marker costs
 * nothing. The cache cannot see audio replaced at the same address with the
 * same length: call invalidate() when the sample changes.
 *
 * @par Real-Time Safety
 * Both resolves are real-time safe; a cache miss with snap on scans up to
 * 3 * (2 * snap_radius + 1) frames.
 */
class LoopMarkers {
public:
    /// Minimum span and snap radius, in frames.
    void set_spans(size_t min_span, size_t snap_radius) {
        m_min_span = std::max<size_t>(1, min_span);
        m_snap_radius = snap_radius;
        m_cache.m_valid = false;
    }

    /// Forget the cached result (e.g. the sample was replaced in place).
    void invalidate() { m_cache.m_valid = false; }

    /**
     * @brief Resolve normalised Start, signed Window and relative Loop.
     * @param joined Set to true when the loop join is in phase (see class).
     */
    LoopRegion resolve_window(const SampleView& view,
                              float start,
                              float window,
                              float loop,
                              bool snap,
                              bool& joined) {
        auto const total = static_cast<FramePos>(view.m_num_frames);
        if (total == 0) {
            joined = false;
            return {};
        }
        float const w = std::isfinite(window) ? std::clamp(window, -1.0f, 1.0f) : 1.0f;
        auto entry = static_cast<FramePos>(LoopRegion::to_frame(start, view.m_num_frames));
        if (entry == total) { entry = 0; }  // the end is the start of the ring
        auto const length =
            std::clamp<FramePos>(static_cast<FramePos>(std::abs(w) * static_cast<float>(total)),
                                 1,
                                 total);
        float const rel = std::clamp(std::isfinite(loop) ? loop : 0.0f, 0.0f, 1.0f);
        auto const offset = static_cast<FramePos>(rel * static_cast<float>(length));
        bool const forward = w >= 0.0f;
        // Unwrapped frames: forward the exit lies above the entry, backwards
        // below it; a reversed region enters on the frame below Start.
        Frames const raw{.m_start = entry,
                         .m_end = forward ? entry + length : entry - length,
                         .m_loop = forward ? entry + offset : entry - 1 - offset};
        return resolve_frames(view, raw, forward, snap, /*wrap*/ true, joined);
    }

    /**
     * @brief Resolve absolute normalised Start / End / Loop (never wraps).
     * @param joined Set to true when the loop join is in phase (see class).
     */
    LoopRegion resolve(const SampleView& view,
                       float start,
                       float end,
                       float loop,
                       bool snap,
                       bool& joined) {
        size_t const total = view.m_num_frames;
        Frames const raw{.m_start = static_cast<FramePos>(LoopRegion::to_frame(start, total)),
                         .m_end = static_cast<FramePos>(LoopRegion::to_frame(end, total)),
                         .m_loop = static_cast<FramePos>(LoopRegion::to_frame(loop, total))};
        return resolve_frames(view, raw, raw.m_end >= raw.m_start, snap, /*wrap*/ false, joined);
    }

private:
    /// Markers in unwrapped frames: with wrap the exit (and Loop) may lie
    /// past either end of the sample, at most one sample length from Start.
    struct Frames {
        FramePos m_start{0};
        FramePos m_end{0};
        FramePos m_loop{0};
        bool operator==(const Frames&) const = default;
    };

    LoopRegion resolve_frames(const SampleView& view,
                              const Frames& raw,
                              bool forward,
                              bool snap,
                              bool wrap,
                              bool& joined) {
        auto const total = static_cast<FramePos>(view.m_num_frames);
        const float* const data = view.m_num_frames > 0 ? view.m_channels[0] : nullptr;
        if (m_cache.m_valid && m_cache.m_raw == raw && m_cache.m_forward == forward &&
            m_cache.m_wrap == wrap && m_cache.m_data == data && m_cache.m_total == total &&
            m_cache.m_snap == snap) {
            joined = m_cache.m_joined;
            return m_cache.m_region;
        }
        if (total == 0) {
            joined = false;
            return {};
        }

        auto const wrapped = [total](FramePos f) {
            f %= total;
            return f < 0 ? f + total : f;
        };
        // Nearest upward crossing to `target` within the radius, inside
        // [lo, hi] (unwrapped); `target` itself when none is in reach.
        auto const snapped = [&](FramePos target, FramePos lo, FramePos hi) {
            target = std::clamp(target, lo, hi);
            auto const radius = static_cast<FramePos>(m_snap_radius);
            for (FramePos d = 0; d <= radius; ++d) {
                bool const up_in = target + d <= hi;
                bool const down_in = target - d >= lo;
                if (!up_in && !down_in) { break; }
                if (up_in && upward_crossing_at(view, static_cast<size_t>(wrapped(target + d)))) {
                    return target + d;
                }
                if (d > 0 && down_in &&
                    upward_crossing_at(view, static_cast<size_t>(wrapped(target - d)))) {
                    return target - d;
                }
            }
            return target;
        };

        Frames m = raw;
        if (snap) { m.m_start = snapped(m.m_start, 0, total); }
        if (wrap && m.m_start == total) { m.m_start = 0; }

        auto const span = std::min(static_cast<FramePos>(m_min_span), total);
        if (forward) {
            FramePos const far = wrap ? m.m_start + total : total;
            if (m.m_end < m.m_start + span) {
                m.m_end = m.m_start + span;
                if (m.m_end > far) {
                    // Only without wrap: the sample's end is a wall.
                    m.m_end = total;
                    m.m_start = total - span;
                }
            }
            m.m_end = std::min(m.m_end, far);
            if (snap) { m.m_end = snapped(m.m_end, m.m_start + span, far); }
        } else {
            FramePos const near = wrap ? m.m_start - total : 0;
            if (m.m_end + span > m.m_start) {
                if (!wrap && m.m_start < span) {
                    m.m_start = span;
                    m.m_end = 0;
                } else {
                    m.m_end = m.m_start - span;
                }
            }
            m.m_end = std::max(m.m_end, near);
            if (snap) { m.m_end = snapped(m.m_end, near, m.m_start - span); }
        }
        FramePos lo = forward ? m.m_start : m.m_end;
        FramePos hi = forward ? m.m_end : m.m_start;
        if (snap) {
            // Absolute Loop may sit outside the region (it then loops whole);
            // a relative one is always inside.
            m.m_loop = wrap ? snapped(m.m_loop, lo, hi - 1) : snapped(m.m_loop, 0, total);
        }

        // Shift the region into [0, 2 * total): a backwards run below 0 sits
        // one sample length up, so its top is past the sample's end.
        FramePos const shift = lo < 0 ? total : 0;
        lo += shift;
        hi += shift;
        FramePos loop = m.m_loop + shift;
        LoopRegion region;
        region.m_start = static_cast<size_t>(lo);
        region.m_end = static_cast<size_t>(hi);
        region.m_reverse = !forward;
        region.m_total = static_cast<size_t>(total);
        if (!wrap) {
            // Absolute markers: Loop outside the region (or on its exit)
            // loops whole, see LoopRegion::virtual_loop().
            loop = std::clamp<FramePos>(loop, -1, 2 * total);
            region.m_loop_point = loop < 0 ? region.m_start
                                           : LoopRegion::virtual_loop(static_cast<size_t>(loop),
                                                                      region.m_start,
                                                                      region.m_end,
                                                                      region.m_reverse);
        } else {
            loop = std::clamp(loop, lo, hi - 1);
            auto const v = forward ? loop : lo + hi - 1 - loop;
            region.m_loop_point = v + 1 >= hi ? region.m_start : static_cast<size_t>(v);
        }

        // The frame the head re-enters at: Start when the region loops whole
        // (Loop outside it or parked on the exit), else Loop.
        FramePos const reentry =
            region.m_loop_point == region.m_start && m.m_loop != m.m_start ? m.m_start : m.m_loop;
        joined = snap && upward_crossing_at(view, static_cast<size_t>(wrapped(m.m_end))) &&
                 upward_crossing_at(view, static_cast<size_t>(wrapped(reentry)));

        m_cache = {.m_raw = raw,
                   .m_region = region,
                   .m_data = data,
                   .m_total = total,
                   .m_forward = forward,
                   .m_wrap = wrap,
                   .m_snap = snap,
                   .m_joined = joined,
                   .m_valid = true};
        return region;
    }

    struct Cache {
        Frames m_raw{};
        LoopRegion m_region{};
        const float* m_data{nullptr};  // the sample's first channel: a new sample misses
        FramePos m_total{0};
        bool m_forward{true};
        bool m_wrap{false};
        bool m_snap{false};
        bool m_joined{false};
        bool m_valid{false};
    };

    size_t m_min_span{1};
    size_t m_snap_radius{0};
    Cache m_cache{};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
