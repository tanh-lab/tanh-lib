#pragma once

#include <tanh/core/AbiNamespace.h>

#include <atomic>
#include <cstdint>
#include <vector>

#include "ModulationRouting.h"

namespace thl::inline THL_ABI_NAMESPACE::modulation {

class ModulationSource;
struct ResolvedTarget;

// Real-time resolved routing — raw pointers, no allocations.
// Created by ModulationMatrix during schedule rebuild.
//
// Fields marked mutable std::atomic are written by the UI thread (via
// update_routing_depth / update_routing_replace_range) and read by the RT
// thread during process(). memory_order_relaxed is used for both sides —
// on ARM64 and x86 this compiles to plain loads/stores for naturally aligned
// 32-bit values, so there is zero overhead compared to non-atomic access.
struct ResolvedRouting {
    // Unique routing ID — matches the ModulationRouting::m_id it was resolved from.
    uint32_t m_id = k_invalid_routing_id;

    ModulationSource* m_source = nullptr;
    ResolvedTarget* m_target = nullptr;

    // Raw user depth — used by the replace-with-range path at RT.
    mutable std::atomic<float> m_depth{1.0f};
    DepthMode m_depth_mode = DepthMode::Normalized;
    CombineMode m_combine_mode = CombineMode::Additive;
    RoutingMode m_routing_mode = RoutingMode::GlobalToGlobal;
    uint32_t m_max_decimation = 0;
    uint32_t m_replace_priority = 0;
    // Resolved hold-priority for ReplaceHold. Equals m_replace_priority when
    // the user-facing optional is unset (the inherit-default), or the
    // user-supplied value otherwise. Always concrete here so the inline
    // gate avoids an optional unwrap on the audio thread.
    uint32_t m_replace_hold_priority = 0;
    bool m_skip_during_gesture = false;

    // Enabled flag, written by ModulationMatrix::set_routing_enabled() (any
    // non-RT thread) and loaded once per block on the audio thread. A disabled
    // routing writes nothing to its target.
    mutable std::atomic<bool> m_enabled{true};

    // Audio-thread copy of m_enabled from the previous block, for edge
    // detection: a disable edge clears the held state, and both edges flag a
    // change point at offset 0 of the target.
    mutable bool m_block_enabled = true;

    // Set by a schedule rebuild: the first block of the new config flags offset
    // 0 of the target even without an edge, because a flag change that landed
    // with the rebuild has no previous block in this config to compare against.
    mutable bool m_enabled_edge_pending = true;

    // Scratch for the audio thread's seqlock read of m_enabled.
    mutable bool m_loaded_enabled = true;

    // Bumped by every disable (writer). The audio thread compares it with the
    // count of its previous block, so a disable undone before the next block
    // still drops the hold and flags offset 0. The other two are its scratch.
    mutable std::atomic<uint32_t> m_disable_count{0};
    mutable uint32_t m_block_disable_count = 0;
    mutable uint32_t m_loaded_disable_count = 0;

    // Pre-computed per-sample depth multiplier, set at schedule-build time.
    // For linear targets: depth * (max - min) converts normalized depth to plain units.
    // For non-linear targets (additive only): depth in normalized space.
    // Replace routings always use plain-unit precomputation.
    mutable std::atomic<float> m_depth_abs_precomputed{0.0f};

    // The offset (ModulationRouting::m_offset) in the same units as
    // m_depth_abs_precomputed. Written by update_routing_offset().
    mutable std::atomic<float> m_offset_abs_precomputed{0.0f};

    // Chain targets (a Multiply routing on the target, see
    // ModulationRouting::m_chain_position): the routing writes its
    // contribution, in normalised units, to m_chain_buffer instead of the
    // target, and the fold pass combines the target's routings in order.
    // m_chain_depth / m_chain_offset are depth and offset in the chain's
    // units: a fraction of the target's range for Additive, a plain factor
    // for Multiply. m_chain_written: the routing wrote this block (an inactive
    // routing, e.g. skipped during a gesture, is left out of the fold); the
    // fold clears it and m_chain_active every block, folded or not.
    // (Ordered by size with the fields around them, for the padding check.)
    int32_t m_chain_position = 0;
    mutable std::atomic<float> m_chain_depth{0.0f};
    mutable std::atomic<float> m_chain_offset{0.0f};
    mutable bool m_chain_written = false;
    mutable std::vector<float> m_chain_buffer;
    // Per sample: whether the source was active there. An inactive sample is
    // left out of the fold.
    mutable std::vector<uint8_t> m_chain_active;

    // Replace range — maps source [0,1] to [min, max] in plain parameter units.
    // Only meaningful when m_has_replace_range is true and combine mode is
    // Replace or ReplaceHold. Written by UI thread, read by RT thread.
    mutable std::atomic<float> m_replace_range_min{0.0f};
    mutable std::atomic<float> m_replace_range_max{1.0f};
    mutable std::atomic<bool> m_has_replace_range{false};
    // The range is normalized (ModulationRouting::m_replace_range_normalized).
    mutable std::atomic<bool> m_replace_range_normalized{false};

    // Persistent counter for per-routing decimation override.
    // Counts down; when it reaches 0 a change point is forced.
    // Mutable because it is modified during RT processing through const
    // references obtained from RCU reads.
    mutable uint32_t m_samples_until_update = 0;

    // Last active replace value, persists across blocks. Used by ReplaceHold
    // to continue replacing with the held value when the source becomes inactive.
    // Mutable for the same reason as m_samples_until_update.
    mutable float m_held_value = 0.0f;

    // True once the source has been active at least once for this routing
    // (mono path). Gates the ReplaceHold fallback so untouched sources don't
    // broadcast active=1 across the target — the fallback only holds real
    // contributions. Mutable for RT processing.
    mutable bool m_held_mono_active = false;

    // Sample index (in the matrix's monotonic global sample counter) at which
    // the routing's most recent live phase began — i.e. the inactive→active
    // transition. Used as the freshness tie-break value for live writes on
    // multi-Replace targets. Persists across blocks; reset to 0 on schedule
    // rebuild.
    mutable uint64_t m_active_phase_start = 0;

    // Sample index at which the source was most recently active. Used as the
    // freshness tie-break value for held writes (the held value is "from"
    // m_last_active_sample). Persists across blocks; reset to 0 on rebuild.
    mutable uint64_t m_last_active_sample = 0;

    // Edge detector for the inactive→active transition. Updated to src_active
    // at every sample — when src_active is true and m_was_active_prev was
    // false, m_active_phase_start is bumped to the current sample.
    mutable bool m_was_active_prev = false;

    // Per-voice held values for polyphonic ReplaceHold routings.
    // Sized during schedule build. Mutable for RT processing.
    mutable std::vector<float> m_held_voice_values;

    // Per-voice "has ever been active" bitmap for polyphonic ReplaceHold
    // routings. Parallel to m_held_voice_values. Gates the per-voice
    // ReplaceHold fallback so voices that have never received a live
    // contribution stay inactive instead of holding the default-0 value.
    mutable std::vector<uint8_t> m_held_voice_active;

    // Per-voice freshness state for polyphonic Replace routings. All parallel
    // to m_held_voice_values and sized alongside it for every poly Replace
    // routing — including ones whose target has a single Replace writer and
    // would take the fast path. A rebuild can flip the target's
    // m_has_replace_priority flag under an in-flight block, sending an old
    // routing down the multi-Replace branch; sizing these unconditionally is
    // what makes that safe. m_voice_was_active_prev is uint8_t (not bool) so
    // it can share storage with the active-mask vectors and be cleared via
    // memset-style ops if needed.
    mutable std::vector<uint64_t> m_voice_active_phase_start;
    mutable std::vector<uint64_t> m_voice_last_active_sample;
    mutable std::vector<uint8_t> m_voice_was_active_prev;

    // ── Copy semantics (required for std::vector in RCU ProcessingConfig) ──

    ResolvedRouting() = default;

    ResolvedRouting(const ResolvedRouting& other)
        : m_id(other.m_id)
        , m_source(other.m_source)
        , m_target(other.m_target)
        , m_depth(other.m_depth.load(std::memory_order_relaxed))
        , m_depth_mode(other.m_depth_mode)
        , m_combine_mode(other.m_combine_mode)
        , m_routing_mode(other.m_routing_mode)
        , m_max_decimation(other.m_max_decimation)
        , m_replace_priority(other.m_replace_priority)
        , m_replace_hold_priority(other.m_replace_hold_priority)
        , m_skip_during_gesture(other.m_skip_during_gesture)
        , m_enabled(other.m_enabled.load(std::memory_order_relaxed))
        , m_block_enabled(other.m_block_enabled)
        , m_enabled_edge_pending(other.m_enabled_edge_pending)
        , m_loaded_enabled(other.m_loaded_enabled)
        , m_disable_count(other.m_disable_count.load(std::memory_order_relaxed))
        , m_block_disable_count(other.m_block_disable_count)
        , m_loaded_disable_count(other.m_loaded_disable_count)
        , m_depth_abs_precomputed(other.m_depth_abs_precomputed.load(std::memory_order_relaxed))
        , m_offset_abs_precomputed(other.m_offset_abs_precomputed.load(std::memory_order_relaxed))
        , m_chain_position(other.m_chain_position)
        , m_chain_buffer(other.m_chain_buffer)
        , m_chain_active(other.m_chain_active)
        , m_chain_depth(other.m_chain_depth.load(std::memory_order_relaxed))
        , m_chain_offset(other.m_chain_offset.load(std::memory_order_relaxed))
        , m_chain_written(other.m_chain_written)
        , m_replace_range_min(other.m_replace_range_min.load(std::memory_order_relaxed))
        , m_replace_range_max(other.m_replace_range_max.load(std::memory_order_relaxed))
        , m_has_replace_range(other.m_has_replace_range.load(std::memory_order_relaxed))
        , m_replace_range_normalized(
              other.m_replace_range_normalized.load(std::memory_order_relaxed))
        , m_samples_until_update(other.m_samples_until_update)
        , m_held_value(other.m_held_value)
        , m_held_mono_active(other.m_held_mono_active)
        , m_active_phase_start(other.m_active_phase_start)
        , m_last_active_sample(other.m_last_active_sample)
        , m_was_active_prev(other.m_was_active_prev)
        , m_held_voice_values(other.m_held_voice_values)
        , m_held_voice_active(other.m_held_voice_active)
        , m_voice_active_phase_start(other.m_voice_active_phase_start)
        , m_voice_last_active_sample(other.m_voice_last_active_sample)
        , m_voice_was_active_prev(other.m_voice_was_active_prev) {}

    ResolvedRouting& operator=(const ResolvedRouting& other) {
        if (this != &other) {
            m_id = other.m_id;
            m_source = other.m_source;
            m_target = other.m_target;
            m_depth.store(other.m_depth.load(std::memory_order_relaxed), std::memory_order_relaxed);
            m_depth_mode = other.m_depth_mode;
            m_combine_mode = other.m_combine_mode;
            m_routing_mode = other.m_routing_mode;
            m_max_decimation = other.m_max_decimation;
            m_replace_priority = other.m_replace_priority;
            m_replace_hold_priority = other.m_replace_hold_priority;
            m_skip_during_gesture = other.m_skip_during_gesture;
            m_enabled.store(other.m_enabled.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
            m_block_enabled = other.m_block_enabled;
            m_enabled_edge_pending = other.m_enabled_edge_pending;
            m_loaded_enabled = other.m_loaded_enabled;
            m_disable_count.store(other.m_disable_count.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
            m_block_disable_count = other.m_block_disable_count;
            m_loaded_disable_count = other.m_loaded_disable_count;
            m_depth_abs_precomputed.store(
                other.m_depth_abs_precomputed.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            m_offset_abs_precomputed.store(
                other.m_offset_abs_precomputed.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            m_chain_position = other.m_chain_position;
            m_chain_buffer = other.m_chain_buffer;
            m_chain_active = other.m_chain_active;
            m_chain_depth.store(other.m_chain_depth.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
            m_chain_offset.store(other.m_chain_offset.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
            m_chain_written = other.m_chain_written;
            m_replace_range_min.store(other.m_replace_range_min.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            m_replace_range_max.store(other.m_replace_range_max.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            m_has_replace_range.store(other.m_has_replace_range.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            m_replace_range_normalized.store(
                other.m_replace_range_normalized.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            m_samples_until_update = other.m_samples_until_update;
            m_held_value = other.m_held_value;
            m_held_mono_active = other.m_held_mono_active;
            m_active_phase_start = other.m_active_phase_start;
            m_last_active_sample = other.m_last_active_sample;
            m_was_active_prev = other.m_was_active_prev;
            m_held_voice_values = other.m_held_voice_values;
            m_held_voice_active = other.m_held_voice_active;
            m_voice_active_phase_start = other.m_voice_active_phase_start;
            m_voice_last_active_sample = other.m_voice_last_active_sample;
            m_voice_was_active_prev = other.m_voice_was_active_prev;
        }
        return *this;
    }
};

}  // namespace thl::inline THL_ABI_NAMESPACE::modulation
