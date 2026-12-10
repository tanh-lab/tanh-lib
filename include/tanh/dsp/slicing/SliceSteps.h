#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/LoopRegion.h>
#include <tanh/dsp/slicing/SliceMap.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

/**
 * @file SliceSteps.h
 * @brief "Slice space": reading a 0..1 control as equal steps through a
 * SliceMap.
 *
 * With N slices, a value u picks slice floor(u * N), however long each
 * slice is in time; a boundary-like value picks boundary round(u * N).
 * Anything that sweeps the control (a pad, an LFO, a sequencer) therefore
 * steps through slices evenly. These are helpers for hosts that want that
 * mapping; a SliceMap does not require it.
 */
namespace thl::inline THL_ABI_NAMESPACE::dsp::slicing {

/// The slice (0..N-1) a step value in [0, 1] picks. An empty map or a NaN
/// picks slice 0.
inline size_t slice_of_step(const SliceMap& map, float u) {
    if (map.m_count == 0 || !std::isfinite(u)) { return 0; }
    auto const n = static_cast<float>(map.m_count);
    auto const k = static_cast<long>(std::floor(std::clamp(u, 0.0f, 1.0f) * n));
    return static_cast<size_t>(std::clamp<long>(k, 0, static_cast<long>(map.m_count) - 1));
}

/// The boundary (0..N) a step value in [0, 1] picks.
inline size_t boundary_of_step(const SliceMap& map, float u) {
    if (map.m_count == 0 || !std::isfinite(u)) { return 0; }
    auto const n = static_cast<float>(map.m_count);
    long const k = std::lround(std::clamp(u, 0.0f, 1.0f) * n);
    return static_cast<size_t>(std::clamp<long>(k, 0, static_cast<long>(map.m_count)));
}

/// A slice-space position v in [0, N] as a fraction of the sample,
/// piecewise linear through the boundaries (v = 2.5 is the middle of slice 3
/// in time).
inline float step_to_norm(const SliceMap& map, double v) {
    if (map.m_count == 0 || !std::isfinite(v)) { return 0.0f; }
    auto const n = static_cast<double>(map.m_count);
    v = std::clamp(v, 0.0, n);
    auto k = static_cast<long>(std::floor(v));
    if (std::cmp_greater_equal(k, map.m_count)) { return 1.0f; }
    k = std::max<long>(k, 0);
    auto const lo = static_cast<double>(map.normalized_bound(static_cast<size_t>(k)));
    auto const hi = static_cast<double>(map.normalized_bound(static_cast<size_t>(k) + 1));
    return static_cast<float>(lo + (v - static_cast<double>(k)) * (hi - lo));
}

/**
 * @brief The region from a Start slice to an End slice.
 *
 * Start and End each pick a slice (floor(u * N), the same N equal steps as a
 * position), and every slice from Start through End plays: Start = End plays
 * that one slice. End before Start plays the run backwards, entering at the
 * end of the Start slice and leaving at the start of the End slice (Start on
 * the last slice, End on the first plays the whole sample backwards). There
 * is no separate Loop: the region re-enters at its own start.
 */
inline sampler::LoopRegion region_from_steps(const SliceMap& map,
                                             float start,
                                             float end,
                                             size_t total_frames) {
    auto const s = slice_of_step(map, start);
    auto const e = slice_of_step(map, end);
    bool const reverse = e < s;
    size_t const first = std::min(s, e);
    size_t const last = std::max(s, e);
    size_t const lo = map.boundary_frame(first, total_frames);
    size_t const hi = map.boundary_frame(last + 1, total_frames);
    return {.m_start = lo, .m_end = hi, .m_loop_point = lo, .m_reverse = reverse};
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::slicing
