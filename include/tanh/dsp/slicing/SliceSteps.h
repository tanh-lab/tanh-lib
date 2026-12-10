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
 * With N slices, a position-like value u (Position, Start) picks slice
 * floor(u * N), a boundary-like value picks boundary round(u * N) and a
 * signed Window value a run of 1..N slices in either direction, however long
 * each slice is in time. Anything that sweeps the control (a pad, an LFO, a
 * sequencer) therefore steps through slices evenly. These
 * are helpers for hosts that want that mapping; a SliceMap does not require
 * it.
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

/// How many slices a Window step value in [-1, 1] spans: |w| in N equal
/// steps, 1..N (0 counts as one slice). The sign is the direction.
inline size_t slices_of_window(const SliceMap& map, float window) {
    if (map.m_count == 0) { return 0; }
    float const w = std::isfinite(window) ? std::min(std::abs(window), 1.0f) : 1.0f;
    auto const n = static_cast<size_t>(map.m_count);
    return std::min(n, static_cast<size_t>(std::floor(w * static_cast<float>(n))) + 1);
}

/**
 * @brief The region of a Start slice and a signed Window of slices.
 *
 * Start picks slice s (floor(u * N)); Window picks k = 1..N slices (see
 * slices_of_window()). Forward plays slices s .. s + k - 1 from the start of
 * slice s; backwards (Window < 0) plays slices s, s - 1, .. s - k + 1 from
 * the end of slice s down. Past the last (or first) slice the run wraps
 * round, so it always spans k slices: the region then runs past the sample
 * end (LoopRegion::wraps()). There is no separate Loop: the region re-enters
 * at its own start, so each run loops whole.
 */
inline sampler::LoopRegion region_from_window(const SliceMap& map,
                                              float start,
                                              float window,
                                              size_t total_frames) {
    if (map.m_count == 0 || total_frames == 0) { return {}; }
    auto const n = static_cast<long>(map.m_count);
    auto const s = static_cast<long>(slice_of_step(map, start));
    auto const k = static_cast<long>(slices_of_window(map, window));
    bool const reverse = std::isfinite(window) && window < 0.0f;
    auto const frame = [&](long boundary) {
        return map.boundary_frame(static_cast<size_t>(boundary), total_frames);
    };
    size_t lo = 0;
    size_t hi = 0;
    if (!reverse) {
        long const last = s + k;  // exclusive boundary of the run
        lo = frame(s);
        hi = last <= n ? frame(last) : frame(last - n) + total_frames;
    } else {
        long const first = s - k + 1;  // lowest slice of the run
        hi = frame(s + 1);
        if (first >= 0) {
            lo = frame(first);
        } else {
            lo = frame(first + n);
            hi += total_frames;
        }
    }
    if (hi <= lo) { hi = lo + 1; }  // a map rescaled to another length can collapse a slice
    return {.m_start = lo,
            .m_end = hi,
            .m_loop_point = lo,
            .m_reverse = reverse,
            .m_total = total_frames};
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::slicing
