#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/SampleView.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/**
 * @brief The part of a sample a play head may play, plus its direction.
 *
 * Start is the entry, End the exit and Loop the re-entry, so End before
 * Start plays backwards. The bounds are always stored ascending
 * (`[m_start, m_end)` with `m_loop_point` inside) and head logic runs in
 * those "virtual" forward coordinates; a reversed region only mirrors the
 * position that is finally read: `physical = m_start + m_end - 1 - virtual`.
 *
 * Anything that decides what plays — markers, a slice, a host's own logic —
 * resolves to a LoopRegion; nothing below it needs to know which.
 */
struct LoopRegion {
    size_t m_start{0};       ///< Lower bound, virtual entry.
    size_t m_end{0};         ///< Upper bound (exclusive), virtual exit.
    size_t m_loop_point{0};  ///< Virtual re-entry, inside [m_start, m_end].
    bool m_reverse{false};   ///< Plays from the top down.
    /// Frames of the sample. A region may run past the sample's end
    /// (`m_end > m_total`, at most one sample length long): it then wraps
    /// round to the start, and physical() folds the read back into the
    /// sample. 0 = unknown, the region never wraps.
    size_t m_total{0};

    [[nodiscard]] size_t size() const { return m_end - m_start; }

    /// The region continues past the sample's end from its start.
    [[nodiscard]] bool wraps() const { return m_total > 0 && m_end > m_total; }

    /// Virtual -> physical read position.
    [[nodiscard]] double physical(double virtual_position) const {
        double p = m_reverse ? static_cast<double>(m_start + m_end - 1) - virtual_position
                             : virtual_position;
        if (wraps()) {
            auto const total = static_cast<double>(m_total);
            p = std::fmod(p, total);
            if (p < 0.0) { p += total; }
        }
        return p;
    }
    /// Virtual -> physical read position (integer frames).
    [[nodiscard]] FramePos physical(FramePos virtual_position) const {
        FramePos p = m_reverse ? static_cast<FramePos>(m_start + m_end - 1) - virtual_position
                               : virtual_position;
        if (wraps()) {
            auto const total = static_cast<FramePos>(m_total);
            p %= total;
            if (p < 0) { p += total; }
        }
        return p;
    }

    /**
     * @brief Physical -> virtual: the inverse of physical().
     *
     * A wrapped region reaches each frame twice in virtual space one sample
     * length apart; the representative is the one in `[m_start, m_start +
     * m_total)`, i.e. inside the region when the frame is.
     */
    [[nodiscard]] double to_virtual(double physical_position) const {
        double v = m_reverse ? static_cast<double>(m_start + m_end - 1) - physical_position
                             : physical_position;
        if (wraps()) {
            auto const total = static_cast<double>(m_total);
            auto const lo = static_cast<double>(m_start);
            v = lo + std::fmod(v - lo, total);
            if (v < lo) { v += total; }
        }
        return v;
    }

    /// The whole sample, forwards, looping from its start.
    static LoopRegion full(size_t total_frames) {
        return {.m_start = 0,
                .m_end = total_frames,
                .m_loop_point = 0,
                .m_reverse = false,
                .m_total = total_frames};
    }

    /**
     * @brief Start + signed length + relative loop, in frames.
     *
     * Forward plays `length` frames from `start`; reversed (`reverse`) plays
     * the `length` frames below `start` from the top down, entering on
     * `start - 1`. Past either end of the sample the region wraps round, so
     * the length is always kept. `loop` is the re-entry as a fraction of the
     * region in playing direction (0 = the entry); on the exit it loops whole.
     */
    static LoopRegion from_window_frames(size_t start,
                                         size_t length,
                                         bool reverse,
                                         float loop,
                                         size_t total_frames) {
        if (total_frames == 0) { return {}; }
        start = std::min(start, total_frames);
        if (start == total_frames) { start = 0; }  // the end is the start of the ring
        length = std::clamp<size_t>(length, 1, total_frames);
        size_t lo = start;
        if (reverse) { lo = start >= length ? start - length : start + total_frames - length; }
        size_t const hi = lo + length;
        auto const offset = static_cast<size_t>(
            std::clamp(std::isfinite(loop) ? loop : 0.0f, 0.0f, 1.0f) * static_cast<float>(length));
        size_t loop_point = lo + std::min(offset, length - 1);
        if (loop_point + 1 >= hi) { loop_point = lo; }
        return {.m_start = lo,
                .m_end = hi,
                .m_loop_point = loop_point,
                .m_reverse = reverse,
                .m_total = total_frames};
    }

    /**
     * @brief Normalised Start, signed Window and relative Loop to a region.
     *
     * Start in [0, 1] of the sample, Window in [-1, 1] (|Window| of the
     * sample, negative plays backwards from Start), Loop in [0, 1] of the
     * region (see from_window_frames()). `min_frames` floors the length so a
     * Window near 0 never leaves an empty region.
     */
    static LoopRegion from_window(float start,
                                  float window,
                                  float loop,
                                  size_t total_frames,
                                  size_t min_frames = 1) {
        float const w = std::isfinite(window) ? std::clamp(window, -1.0f, 1.0f) : 1.0f;
        auto length = static_cast<size_t>(std::abs(w) * static_cast<float>(total_frames));
        length = std::max(length, std::max<size_t>(1, min_frames));
        return from_window_frames(to_frame(start, total_frames),
                                  length,
                                  w < 0.0f,
                                  loop,
                                  total_frames);
    }

    /**
     * @brief Normalised [0, 1] markers to a region.
     *
     * Inputs are clamped before the size_t casts (a negative float -> size_t
     * cast is undefined). End below Start reverses; Loop is mirrored into
     * virtual coordinates with the bounds (see virtual_loop()).
     */
    static LoopRegion from_normalized(float start, float end, float loop, size_t total_frames) {
        return from_frames(to_frame(start, total_frames),
                           to_frame(end, total_frames),
                           to_frame(loop, total_frames),
                           total_frames);
    }

    /// One normalised marker to its frame, as from_normalized() reads it.
    static size_t to_frame(float normalized, size_t total_frames) {
        if (!std::isfinite(normalized)) { return 0; }
        // float(total) rounds up above 2^24 frames: never past the end.
        return std::min(static_cast<size_t>(std::clamp(normalized, 0.0f, 1.0f) *
                                            static_cast<float>(total_frames)),
                        total_frames);
    }

    /// Start / End / Loop already in (physical) frames.
    static LoopRegion from_frames(size_t start, size_t end, size_t loop, size_t total_frames) {
        start = std::min(start, total_frames);
        end = std::min(end, total_frames);
        bool const reverse = end < start;
        size_t const lo = std::min(start, end);
        size_t const hi = std::max(start, end);
        return {.m_start = lo,
                .m_end = hi,
                .m_loop_point = virtual_loop(loop, lo, hi, reverse),
                .m_reverse = reverse,
                .m_total = total_frames};
    }

    /**
     * @brief Loop (a physical frame) as the virtual re-entry.
     *
     * Outside the region, or on its exit (the last frame before End; for a
     * reversed region that is the lowest frame), there is no loop body to
     * play, so the region loops whole from its entry. A UI that clamps Loop
     * into [Start, End] parks it on End when the markers are squeezed
     * together; that must not leave a one-frame loop.
     */
    static size_t virtual_loop(size_t loop, size_t lo, size_t hi, bool reverse) {
        if (hi <= lo || loop < lo || loop >= hi) { return lo; }
        size_t const v = reverse ? lo + hi - 1 - loop : loop;
        return v + 1 >= hi ? lo : v;
    }
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
