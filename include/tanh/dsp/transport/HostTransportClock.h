// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/transport/ContinuityTracker.h>
#include <tanh/dsp/transport/TransportClock.h>
#include <tanh/dsp/transport/TransportInfo.h>
#include <tanh/dsp/transport/detail/ClockRequests.h>

#include <atomic>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::dsp::transport {

/**
 * @brief TransportClock fed by a plugin host's playhead, with fallbacks.
 *
 * Each block the audio thread converts the host's position (JUCE PositionInfo,
 * CLAP transport, VST3 ProcessContext) into a TransportInfo with validity flags
 * and passes it to set_host_info() before begin_block(). Fields the host omits
 * come from the fallbacks set with set_bpm(), set_time_signature(), play(),
 * stop() and set_position_beats():
 *
 * - Tempo: the host's if valid. A host that sends the beat but no tempo gets the
 *   tempo its beat moved at over the previous block (the first such block, and
 *   one right after a seek, use the last tempo). Else the fallback.
 * - Play state: the host's if it sent tempo, beat or time signature, else the
 *   fallback.
 * - Beat: the host's if valid, else free-running from the previous block's end.
 *   set_position_beats() moves the free-running beat; a seek made while the host
 *   supplies the beat is dropped.
 * - Time signature: the host's if valid, else the fallback.
 *
 * Discontinuity flags come from a ContinuityTracker, never from the host. A block
 * without a set_host_info() call has no host data. A non-finite host beat or
 * tempo counts as not sent; non-finite fallbacks are ignored.
 *
 * set_host_info(), begin_block(), end_block() and the getters are real-time
 * safe. The fallback setters are lock-free and callable from any thread.
 */
class TANH_API HostTransportClock final : public TransportClock {
public:
    // ── Audio thread only ─────────────────────────────────────────────────────

    /// The host's view of the next block, consumed by begin_block(). Discontinuity
    /// bits in @p info are ignored.
    void set_host_info(const TransportInfo& info) TANH_NONBLOCKING_FUNCTION;

    // ── Any thread — lock-free fallbacks for fields the host omits ────────────
    void set_bpm(double bpm) override;
    void set_time_signature(int num, int denom) override;
    void play() override;
    void stop() override;
    void set_position_beats(double beats) override;

protected:
    void on_prepare(double sample_rate) override;
    [[nodiscard]] TransportInfo compute_block(uint32_t frame_count) override;

private:
    /// The tempo of a host that sends the beat but no tempo, from its beats; 0: none yet.
    [[nodiscard]] double estimate_tempo(double host_beat, bool playing) TANH_NONBLOCKING_FUNCTION;

    double m_sample_rate = 48000.0;

    // Tempo estimate from consecutive host beats.
    double m_estimated_bpm = 0.0;      // in use, 0: none
    double m_last_estimate_bpm = 0.0;  // the previous block's measurement, 0: none
    double m_last_host_beat = 0.0;
    uint32_t m_last_host_frames = 0;  // 0: the previous block had no host beat while playing

    TransportInfo m_host{};
    ContinuityTracker m_tracker;

    // Free-run: beat = anchor + samples * bpm / (60 * sample rate).
    double m_free_anchor_beat = 0.0;
    double m_free_bpm = 0.0;
    uint64_t m_free_samples = 0;
    uint32_t m_free_advance = 0;  // samples the previous block free-ran, added at the next block
    bool m_free_valid = false;    // false: re-anchor at the previous block's end

    std::atomic<double> m_fallback_bpm{120.0};
    detail::AtomicTimeSignature m_fallback_time_signature;
    std::atomic<bool> m_fallback_playing{false};
    detail::PendingValue m_pending_position;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::transport
