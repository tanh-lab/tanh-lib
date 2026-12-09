// SPDX-License-Identifier: Apache-2.0
#include "tanh/dsp/transport/InternalTransportClock.h"

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/transport/TransportInfo.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::dsp::transport {

// ── Main thread ───────────────────────────────────────────────────────────────

void InternalTransportClock::on_prepare(double sample_rate) {
    if (!(sample_rate > 0.0)) {
        m_tracker.reset();  // starts over all the same: the next block is a k_timeline_reset
        return;
    }
    // Keep the beat: re-anchor where the next block would start, then count
    // samples at the new rate from there.
    m_anchor_beat =
        m_anchor_beat + (static_cast<double>(m_timeline_samples + m_advance - m_anchor_sample) *
                         m_active_beats_per_sample);
    m_timeline_samples = 0;
    m_anchor_sample = 0;
    m_advance = 0;
    m_sample_rate = sample_rate;
    m_active_beats_per_sample = m_active_bpm / (60.0 * m_sample_rate);
    m_tracker.prepare(sample_rate);
}

// ── Audio thread ──────────────────────────────────────────────────────────────

TransportInfo InternalTransportClock::compute_block(uint32_t frame_count) {
    m_timeline_samples += m_advance;

    // Latch — changes from any thread take effect here, never mid-block
    m_active_playing = m_playing.load(std::memory_order_acquire);
    const double new_bpm = m_pending_bpm.load(std::memory_order_acquire);
    const auto sig = m_time_signature.load();

    // Tempo change: keep the beat continuous by anchoring at the current
    // position before the slope changes.
    if (new_bpm != m_active_bpm) {
        m_anchor_beat = raw_beat(0);
        m_anchor_sample = m_timeline_samples;
        m_active_bpm = new_bpm;
    }
    m_active_beats_per_sample = m_active_bpm / (60.0 * m_sample_rate);

    // A seek re-anchors the beat; the sample count runs on (no beat-to-sample
    // conversion, which overflowed for a huge beat).
    if (const auto beats = m_pending_position.take()) {
        m_anchor_beat = std::max(0.0, *beats);
        m_anchor_sample = m_timeline_samples;
    }
    m_advance = m_active_playing ? frame_count : 0;

    TransportInfo info;
    info.m_flags = TransportInfo::k_has_tempo | TransportInfo::k_has_beat_position |
                   TransportInfo::k_has_time_signature;
    if (m_active_playing) { info.m_flags |= TransportInfo::k_is_playing; }
    info.m_bpm = m_active_bpm;
    info.m_sig_num = sig.m_num;
    info.m_sig_denom = sig.m_denom;
    info.m_beat_position = raw_beat(0);
    m_tracker.resolve(info, raw_beat(frame_count), frame_count);
    return info;
}

double InternalTransportClock::raw_beat(uint32_t offset) const {
    const uint64_t pos = m_active_playing ? m_timeline_samples + offset : m_timeline_samples;
    return m_anchor_beat + static_cast<double>(pos - m_anchor_sample) * m_active_beats_per_sample;
}

// ── Any thread ────────────────────────────────────────────────────────────────

void InternalTransportClock::set_bpm(double bpm) {
    constexpr double k_min_bpm = 1.0;
    if (!std::isfinite(bpm)) { return; }
    m_pending_bpm.store(std::max(bpm, k_min_bpm), std::memory_order_release);
}

void InternalTransportClock::set_time_signature(int num, int denom) {
    m_time_signature.store(num, denom);
}

void InternalTransportClock::play() {
    m_playing.store(true, std::memory_order_release);
}

void InternalTransportClock::stop() {
    m_playing.store(false, std::memory_order_release);
}

void InternalTransportClock::set_position_beats(double beats) {
    m_pending_position.request(beats);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::transport
