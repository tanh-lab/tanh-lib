#pragma once

#include <tanh/core/AbiNamespace.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "tanh/modulation/ParameterBackend.h"
#include "tanh/parameters/ModulationScope.h"
#include "tanh/parameters/ParameterDefinitions.h"
#include "tanh/utils/RealtimeSanitizer.h"

namespace thl::inline THL_ABI_NAMESPACE::modulation {

namespace detail {
// Appends the indices of the set flags, in order, to `out`, which must have
// room for them (no allocation). Eight flags at a time where they are all
// clear (most are).
inline void collect_set_flags(const uint8_t* flags,
                              size_t size,
                              std::vector<uint32_t>& out) TANH_NONBLOCKING_FUNCTION {
    size_t i = 0;
    while (i < size) {
        if (i + 8 <= size) {
            uint64_t word = 0;
            std::memcpy(&word, flags + i, sizeof(word));
            if (word == 0) {
                i += 8;
                continue;
            }
        }
        if (flags[i] != 0) { out.push_back(static_cast<uint32_t>(i)); }
        ++i;
    }
}
}  // namespace detail

// Per-voice modulation buffers. Owns flat contiguous storage for additive
// and/or replace buffers across all voices, plus per-voice change-point state.
// Only allocated when at least one polyphonic routing targets this parameter.
//
// Structure (sizes, flags) is set once at construction and never changes — the
// writer never resizes an existing buffer; it allocates a fresh VoiceBuffers
// and atomic-swaps the pointer on its owning ResolvedTarget. Contents are
// mutated per-block by the audio thread (apply_routing_*, clear_per_block,
// build_change_points); that's single-threaded from the audio thread's
// perspective and never collides with the writer.
struct VoiceBuffers {
    size_t m_block_size = 0;

    // ── Additive — only allocated if m_has_additive ─────────────────────
    std::vector<float> m_additive_storage;

    // Change-point flags are needed whenever either additive or replace is
    // present, so they live at the VoiceBuffers level rather than per-path.
    std::vector<uint8_t> m_change_point_flags_storage;
    std::vector<std::vector<uint32_t>> m_change_points;

    // ── Replace — only allocated if m_has_replace ───────────────────────
    // uint8_t instead of bool: std::vector<bool> is a proxy type and does
    // not support pointer access into its storage.
    std::vector<float> m_replace_storage;
    std::vector<uint8_t> m_replace_active_storage;

    // Per-sample priority watermark for inline multi-Replace gating. Only
    // allocated when the target has ≥2 Replace/ReplaceHold routings — single-
    // Replace targets keep the unconditional-write fast path with this flag
    // false and the buffer empty.
    //
    // m_replace_freshness_storage is the parallel 64-bit tie-break value:
    // bit 63 set = a live writer wrote this slot; lower 63 bits carry the
    // routing's active_phase_start (live) or last_active_sample (held).
    // Allocated together with the priority buffer.
    std::vector<uint32_t> m_replace_priority_storage;
    std::vector<uint64_t> m_replace_freshness_storage;

    // Written since the last clear_per_block() (audio thread; the matrix sets
    // it wherever it writes). Buffers nothing wrote are still all zero, so
    // the next clear and the change-point scan skip them.
    bool m_dirty = true;

    // Declared last, with the flags, so the struct has no padding.
    uint32_t m_num_voices = 0;
    bool m_has_additive = false;
    bool m_has_replace = false;
    bool m_has_replace_priority = false;

    VoiceBuffers() = default;

    VoiceBuffers(uint32_t num_voices,
                 size_t block_size,
                 bool has_additive,
                 bool has_replace,
                 bool has_replace_priority)
        : m_block_size(block_size)
        , m_num_voices(num_voices)
        , m_has_additive(has_additive)
        , m_has_replace(has_replace)
        , m_has_replace_priority(has_replace_priority) {
        const size_t total = static_cast<size_t>(num_voices) * block_size;

        if (m_has_additive) { m_additive_storage.assign(total, 0.0f); }

        if (m_has_additive || m_has_replace) {
            m_change_point_flags_storage.assign(total, 0);
            m_change_points.resize(num_voices);
            for (auto& cp : m_change_points) {
                cp.clear();
                cp.reserve(block_size);
            }
        }

        if (m_has_replace) {
            m_replace_storage.assign(total, 0.0f);
            m_replace_active_storage.assign(total, 0);
        }

        if (m_has_replace_priority) {
            m_replace_priority_storage.assign(total, 0u);
            m_replace_freshness_storage.assign(total, uint64_t{0});
        }
    }

    float* additive_voice(uint32_t v) {
        assert(m_has_additive && v < m_num_voices);
        return m_additive_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    const float* additive_voice(uint32_t v) const {
        assert(m_has_additive && v < m_num_voices);
        return m_additive_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    float* replace_voice(uint32_t v) {
        assert(m_has_replace && v < m_num_voices);
        return m_replace_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    const float* replace_voice(uint32_t v) const {
        assert(m_has_replace && v < m_num_voices);
        return m_replace_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    uint8_t* replace_active_voice(uint32_t v) {
        assert(m_has_replace && v < m_num_voices);
        return m_replace_active_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    const uint8_t* replace_active_voice(uint32_t v) const {
        assert(m_has_replace && v < m_num_voices);
        return m_replace_active_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    uint32_t* replace_priority_voice(uint32_t v) {
        assert(m_has_replace_priority && v < m_num_voices);
        return m_replace_priority_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    const uint32_t* replace_priority_voice(uint32_t v) const {
        assert(m_has_replace_priority && v < m_num_voices);
        return m_replace_priority_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    uint64_t* replace_freshness_voice(uint32_t v) {
        assert(m_has_replace_priority && v < m_num_voices);
        return m_replace_freshness_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    const uint64_t* replace_freshness_voice(uint32_t v) const {
        assert(m_has_replace_priority && v < m_num_voices);
        return m_replace_freshness_storage.data() + static_cast<size_t>(v) * m_block_size;
    }

    void clear_per_block() {
        if (!m_dirty) { return; }
        m_dirty = false;
        if (m_has_additive) { std::ranges::fill(m_additive_storage, 0.0f); }
        if (m_has_additive || m_has_replace) {
            std::ranges::fill(m_change_point_flags_storage, uint8_t{0});
            for (auto& cp : m_change_points) { cp.clear(); }
        }
        if (m_has_replace) {
            std::ranges::fill(m_replace_storage, 0.0f);
            std::ranges::fill(m_replace_active_storage, uint8_t{0});
        }
        if (m_has_replace_priority) {
            std::ranges::fill(m_replace_priority_storage, uint32_t{0});
            std::ranges::fill(m_replace_freshness_storage, uint64_t{0});
        }
    }

    void build_change_points() {
        // Not written since the clear: no flag is set and the lists are empty.
        if (!m_dirty || (!m_has_additive && !m_has_replace)) { return; }
        for (uint32_t v = 0; v < m_num_voices; ++v) {
            auto& cp = m_change_points[v];
            cp.clear();
            const size_t base = static_cast<size_t>(v) * m_block_size;
            detail::collect_set_flags(m_change_point_flags_storage.data() + base, m_block_size, cp);
        }
    }
};

// Mono (single-voice) modulation buffers. Owns the additive/replace buffers
// plus the mono change-point flags and sorted list. Only allocated when a
// target has at least one mono routing.
//
// Same lifetime discipline as VoiceBuffers: structure is fixed at construction
// time, writer never mutates contents, audio thread owns all content writes
// (clear_per_block, apply_routing_global_to_global, build_change_points).
struct MonoBuffers {
    size_t m_block_size = 0;
    bool m_has_additive = false;
    bool m_has_replace = false;

    // Additive — only allocated if m_has_additive
    std::vector<float> m_additive_buffer;

    // Replace — only allocated if m_has_replace
    std::vector<float> m_replace_buffer;
    std::vector<uint8_t> m_replace_active;

    // Per-sample priority watermark for inline multi-Replace gating. Only
    // allocated when the target has ≥2 Replace/ReplaceHold routings.
    // m_replace_freshness is the parallel tie-break: bit 63 = "live writer
    // owns this slot," lower 63 bits carry the active_phase_start (live) or
    // last_active_sample (held).
    bool m_has_replace_priority = false;
    std::vector<uint32_t> m_replace_priority;
    std::vector<uint64_t> m_replace_freshness;

    // Host hand-over (ModulationRouting::m_share_with_host) — only allocated
    // if m_has_host_share (which implies m_has_replace). m_replace_live[i] is
    // 1 where a Replace routing's source was active (a live write, not a held
    // one), whether or not it won the sample.
    bool m_has_host_share = false;
    std::vector<uint8_t> m_replace_live;

    // Change points — allocated whenever m_has_additive || m_has_replace.
    // uint8_t (not bool) so callers can write through a pointer.
    std::vector<uint8_t> m_change_point_flags;
    std::vector<uint32_t> m_change_points;

    // As VoiceBuffers::m_dirty.
    bool m_dirty = true;

    MonoBuffers() = default;

    MonoBuffers(size_t block_size,
                bool has_additive,
                bool has_replace,
                bool has_replace_priority,
                bool has_host_share = false)
        : m_block_size(block_size)
        , m_has_additive(has_additive)
        , m_has_replace(has_replace)
        , m_has_replace_priority(has_replace_priority)
        , m_has_host_share(has_host_share && has_replace) {
        if (m_has_additive) { m_additive_buffer.assign(block_size, 0.0f); }
        if (m_has_replace) {
            m_replace_buffer.assign(block_size, 0.0f);
            m_replace_active.assign(block_size, 0);
        }
        if (m_has_host_share) { m_replace_live.assign(block_size, 0); }
        if (m_has_replace_priority) {
            m_replace_priority.assign(block_size, 0u);
            m_replace_freshness.assign(block_size, uint64_t{0});
        }
        if (m_has_additive || m_has_replace) {
            m_change_point_flags.assign(block_size, 0);
            m_change_points.clear();
            m_change_points.reserve(block_size);
        }
    }

    void clear_per_block() {
        if (!m_dirty) { return; }
        m_dirty = false;
        if (m_has_additive) { std::ranges::fill(m_additive_buffer, 0.0f); }
        if (m_has_additive || m_has_replace) {
            std::ranges::fill(m_change_point_flags, uint8_t{0});
            m_change_points.clear();
        }
        if (m_has_replace) {
            std::ranges::fill(m_replace_buffer, 0.0f);
            std::ranges::fill(m_replace_active, uint8_t{0});
        }
        if (m_has_replace_priority) {
            std::ranges::fill(m_replace_priority, uint32_t{0});
            std::ranges::fill(m_replace_freshness, uint64_t{0});
        }
        if (m_has_host_share) { std::ranges::fill(m_replace_live, uint8_t{0}); }
    }

    void build_change_points() {
        if (!m_dirty || (!m_has_additive && !m_has_replace)) { return; }
        m_change_points.clear();
        detail::collect_set_flags(m_change_point_flags.data(), m_block_size, m_change_points);
    }
};

// Which writer owns a target shared with the host (ModulationRouting::m_share_with_host).
enum class HostShareOwner : uint8_t { Host, Modulation };

// Audio-thread state of the host hand-over of one target. Lives on the
// ResolvedTarget, so it survives schedule rebuilds; only m_reset_pending is
// written by another thread (the writer, when the target becomes shared and
// in prepare()), and the audio thread clears the rest when it sees it.
struct HostShareState {
    // Hand-over weight: heard = host + m_weight * (modulation - host).
    float m_weight = 0.0f;
    HostShareOwner m_owner = HostShareOwner::Host;

    // Last value the modulation wrote (live or held), the value the weight
    // blends toward and fades out of.
    float m_modulation_value = 0.0f;

    // Edge detectors for "became active", from the previous sample.
    bool m_host_was_active = false;
    bool m_modulation_was_live = false;

    // Last host-change stamp seen; m_has_stamp is false until the first load.
    bool m_has_stamp = false;
    uint64_t m_last_stamp = 0;

    // Samples the host stays active: re-armed to block + hold by a stamp
    // change or a gesture, counted down per sample.
    uint64_t m_host_active_remaining = 0;

    // Samples until the next change point while the weight moves.
    uint32_t m_change_point_countdown = 0;

    std::atomic<bool> m_reset_pending{true};

    void reset() TANH_NONBLOCKING_FUNCTION {
        m_weight = 0.0f;
        m_owner = HostShareOwner::Host;
        m_modulation_value = 0.0f;
        m_host_was_active = false;
        m_modulation_was_live = false;
        m_has_stamp = false;
        m_last_stamp = 0;
        m_host_active_remaining = 0;
        m_change_point_countdown = 0;
    }
};

// Per-parameter modulation target. Exposes swappable VoiceBuffers and
// MonoBuffers via atomic pointers; SmartHandle and the matrix's audio-thread
// paths read these without any RCU call or refcount.
//
// Publication order during a rebuild (all under m_writer_mutex):
//   1. allocate fresh buffer instances and atomic-store the new pointers;
//   2. publish the new ProcessingConfig via m_config.update();
//   3. m_config.synchronize() to drain in-flight audio blocks;
//   4. destroy the retired buffers.
//
// Note the pointers are swapped in step 1, *before* the config swap — so
// between steps 1 and 2 an audio block still executing the old routings
// already reads the new buffers. Every audio-thread access must therefore
// tolerate a buffer whose geometry and flags disagree with the routing that
// is reading it; see the flag-gate rationale above
// apply_routing_global_to_global in ModulationMatrix.cpp.
struct ResolvedTarget {
    // ── Hot fields read by SmartHandle::load() on every sample ───────────

    // Points at m_def.m_range (set once by ensure_target_with_lock). Used for
    // normalized depth processing.
    const Range* m_range = nullptr;

    // When true, buffers store normalized-space deltas and the curve conversion
    // (pow) happens once at SmartHandle::load() time instead of per-sample.
    bool m_uses_normalized_buffer = false;

    // Atomic buffer pointers — swapped by writer, read by audio thread.
    // nullptr means this target has no active routings of that polyphony.
    // Pointed-to object is owned by m_voice_owner / m_mono_owner (writer-only)
    // and stays alive until retired past a synchronize() barrier.
    std::atomic<VoiceBuffers*> m_voice{nullptr};
    std::atomic<MonoBuffers*> m_mono{nullptr};

    // Base value and gesture flag of the bound parameter, copied from the
    // ParameterBinding the backend returned. Read on the audio thread; the
    // pointed-to atomics are owned by the backend and must outlive the matrix.
    ParameterBaseValue m_base;
    const std::atomic<bool>* m_in_gesture = nullptr;
    const std::atomic<uint64_t>* m_host_change_stamp = nullptr;

    // Host hand-over state (audio thread), used while the target is shared.
    HostShareState m_host_share;

    // ── Cold fields (writer-only; not read on the audio hot path) ────────
    std::string m_id;

    // Copy of the parameter's definition (owned here so m_range and
    // SmartHandle::def() stay valid independent of the backend).
    ParameterDefinition m_def;

    // Scope declared on the parameter's ParameterDefinition, copied and
    // validated by ensure_target_with_lock. Gates routing validity: only
    // (Global, Global), (Global, scope), and (scope, scope) pairs are
    // accepted; cross-scope and scope→Global routings are rejected.
    // Unlike m_voice / m_mono, this is authoritative metadata — it does
    // not change based on which routings currently exist.
    ModulationScope m_scope = k_global_scope;

    // Whether the last rebuild shared this target with the host (writer-only),
    // so the next one that shares it again resets m_host_share.
    bool m_host_share_published = false;
    // The rebuild warned that this polyphonic target ignores m_share_with_host
    // (warned once, not on every rebuild). Writer-only.
    bool m_host_share_ignored_warned = false;

    // Owner of the currently-published VoiceBuffers / MonoBuffers. Touched only
    // under m_writer_mutex. Paired with the atomic pointers above.
    std::unique_ptr<VoiceBuffers> m_voice_owner;
    std::unique_ptr<MonoBuffers> m_mono_owner;

    // Retirement lists for deferred reclamation. After a rebuild stores new
    // owners, the previous owners are pushed here and drained only after
    // m_config.synchronize() has guaranteed no in-flight audio block still
    // references them.
    std::vector<std::unique_ptr<VoiceBuffers>> m_voice_retired;
    std::vector<std::unique_ptr<MonoBuffers>> m_mono_retired;

    ResolvedTarget() = default;

    // Non-copyable, non-movable — contains atomics and owned buffers with
    // stable addresses. Stored in std::map nodes, so no move/copy is needed
    // after insertion.
    ResolvedTarget(const ResolvedTarget&) = delete;
    ResolvedTarget& operator=(const ResolvedTarget&) = delete;
    ResolvedTarget(ResolvedTarget&&) = delete;
    ResolvedTarget& operator=(ResolvedTarget&&) = delete;

    [[nodiscard]] bool is_polyphonic() const {
        return m_voice.load(std::memory_order_acquire) != nullptr;
    }

    // RT-safe: true while the bound parameter is in a user gesture.
    [[nodiscard]] bool is_in_gesture() const {
        return m_in_gesture != nullptr && m_in_gesture->load(std::memory_order_relaxed);
    }

    // RT-safe: read the base value as float from the backend's atomic.
    [[nodiscard]] float read_base_as_float() const {
        if (const auto* f = std::get_if<std::atomic<float>*>(&m_base)) {
            return (*f)->load(std::memory_order_relaxed);
        }
        if (const auto* d = std::get_if<std::atomic<double>*>(&m_base)) {
            return static_cast<float>((*d)->load(std::memory_order_relaxed));
        }
        if (const auto* i = std::get_if<std::atomic<int>*>(&m_base)) {
            return static_cast<float>((*i)->load(std::memory_order_relaxed));
        }
        if (const auto* b = std::get_if<std::atomic<bool>*>(&m_base)) {
            return (*b)->load(std::memory_order_relaxed) ? 1.0f : 0.0f;
        }
        return 0.0f;
    }

    // Called once per block from the audio thread at block start.
    void clear_per_block() {
        if (auto* v = m_voice.load(std::memory_order_acquire)) { v->clear_per_block(); }
        if (auto* m = m_mono.load(std::memory_order_acquire)) { m->clear_per_block(); }
    }

    // Called once per block from the audio thread after the schedule has
    // finished filling change-point flags.
    void build_change_points() {
        if (auto* v = m_voice.load(std::memory_order_acquire)) { v->build_change_points(); }
        if (auto* m = m_mono.load(std::memory_order_acquire)) { m->build_change_points(); }
    }
};

}  // namespace thl::inline THL_ABI_NAMESPACE::modulation
