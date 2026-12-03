#pragma once

// A playback PCM of miniaudio's ALSA backend whose writes fell behind its hardware pointer, and
// the silence that puts them ahead again (AudioDeviceManager, #156). Header-only and free of
// alsa-lib's and miniaudio's headers, so that a test drives it on a PCM of its own.
//
// miniaudio 0.11.24 starts a playback PCM with an empty ring (ma_device_start__alsa(),
// miniaudio.h:29690 to 29700: "the device is started without any data in the internal buffer
// which will result in an immediate underrun") and sets its stop threshold to the boundary
// (29484). So that underrun never stops the PCM: the hardware pointer runs on from the start, and
// the writes land wherever the start's timing put them, behind it. A duplex device's loop is
// paced by its capture side, on the same clock, so the offset holds for the whole run. The
// hardware then plays what was written one ring earlier, and two rings earlier whenever the lag
// reaches the ring: jumps of a ring (4 ms at 192 frames, 48 kHz), which click on a sound that
// starts out of silence. Nothing reports it: snd_pcm_writei() never fails and the callbacks are
// on time. Restoring a real stop threshold does not help: miniaudio's recovery from -EPIPE
// (29925 to 29945) starts the PCM on an empty ring again.

#include <tanh/core/AbiNamespace.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::audio_io {

/// The frames of silence that put a playback PCM's writes ahead of its hardware pointer again,
/// so that its ring of @p ring_frames is full once a callback's own @p frames follow them: none
/// while @p avail (snd_pcm_avail()) fits the ring, the writes being ahead of the hardware; else
/// @p avail less the callback's frames (at most the ring). A negative @p avail, an error the
/// callback's own write meets and handles, needs none.
[[nodiscard]] inline uint64_t silence_to_lead(int64_t avail,
                                              uint64_t ring_frames,
                                              uint32_t frames) noexcept TANH_NONBLOCKING_FUNCTION {
    if (avail <= 0 || ring_frames == 0) { return 0; }
    auto const available = static_cast<uint64_t>(avail);
    if (available <= ring_frames) { return 0; }
    return available - std::min<uint64_t>(frames, ring_frames);
}

/// The two alsa-lib functions AlsaPlaybackLead calls, with alsa-lib's signatures
/// (snd_pcm_sframes_t and snd_pcm_uframes_t are long and unsigned long on Linux, as miniaudio
/// declares them without alsa-lib's headers): snd_pcm_avail() and snd_pcm_writei(), the ones
/// miniaudio loaded into its context.
struct AlsaPcmCalls {
    long (*m_avail)(void* pcm) = nullptr;
    long (*m_writei)(void* pcm, const void* buffer, unsigned long frames) = nullptr;
};

/// What AlsaPlaybackLead::keep_lead() did.
enum class LeadStep : uint8_t {
    None,     ///< the writes were ahead of the hardware, or there is no PCM: nothing
    Started,  ///< they were behind at a stream's start, where miniaudio leaves every stream
    /// They were behind later on, the ring having run dry: an underrun, whether or not the
    /// silence then went out (a failed write is left to the callback's own write).
    Underrun,
};

/// Keeps a playback PCM's writes ahead of its hardware pointer. On the device's thread, right
/// before a callback's frames are written (miniaudio writes them once the callback returns),
/// keep_lead() asks the PCM how much room it has: more than its ring means that the hardware
/// passed the writes, and it writes silence until the ring is full once the callback's frames
/// follow. The output has a gap of silence there instead of the ring's stale frames, once, and
/// is a whole ring ahead of the hardware from then on.
///
/// Every stream starts behind, so the first correction after a start is the start's
/// (LeadStep::Started) if it comes while the stream's callbacks deliver their first
/// k_start_rings rings of frames; every other correction is an underrun (LeadStep::Underrun),
/// which the caller counts.
class AlsaPlaybackLead {
public:
    /// The rings of frames a stream's first callbacks deliver within which its first correction
    /// is the start's: the hardware pointer of an empty-started PCM is ahead by the time the
    /// first callback's frames are written, but a USB driver may report its progress in steps
    /// of a few packets, so it may show a callback or two later.
    static constexpr uint64_t k_start_rings = 2;

    /// For @p pcm, through @p calls: a ring of @p ring_frames frames of @p bytes_per_frame bytes,
    /// whose silence has @p silence_byte in every byte (0x80 for unsigned 8-bit samples, else 0).
    /// Allocates one ring of silence. The control thread, before the device starts.
    void prepare(void* pcm,
                 AlsaPcmCalls calls,
                 uint64_t ring_frames,
                 uint32_t bytes_per_frame,
                 uint8_t silence_byte) {
        m_silence.assign(ring_frames * bytes_per_frame, silence_byte);
        m_pcm = pcm;
        m_calls = calls;
        m_ring_frames = ring_frames;
        m_restart.store(true, std::memory_order_relaxed);
    }

    /// No PCM: keep_lead() does nothing. The control thread, while no callback runs (before the
    /// device is opened, after it is closed).
    void release() noexcept {
        m_pcm = nullptr;
        m_calls = {};
        m_ring_frames = 0;
    }

    /// prepare() gave it a PCM, both calls and a ring.
    [[nodiscard]] bool active() const noexcept {
        return m_pcm != nullptr && m_calls.m_avail != nullptr && m_calls.m_writei != nullptr &&
               m_ring_frames > 0 && !m_silence.empty();
    }

    /// The stream starts (again): its next callbacks are a start's. Any thread: the control
    /// thread before the device starts, the device's own when the backend starts it.
    void restart() noexcept { m_restart.store(true, std::memory_order_relaxed); }

    /// Right before @p frames frames of the device's are written, on its thread. No allocation
    /// and no lock, but system calls: one snd_pcm_avail() per callback and, behind, one
    /// snd_pcm_writei() per ring of silence, like the write miniaudio does after the callback,
    /// which is why it is not TANH_NONBLOCKING_FUNCTION (alsa-lib behind function pointers).
    /// Never more than the room the PCM reported, so the write never waits.
    LeadStep keep_lead(uint32_t frames) noexcept {
        if (!active()) { return LeadStep::None; }
        if (m_restart.load(std::memory_order_relaxed) &&
            m_restart.exchange(false, std::memory_order_relaxed)) {
            m_frames_since_start = 0;
            m_start_pending = true;
        }
        uint64_t const start_window = k_start_rings * m_ring_frames;
        bool const in_start = m_frames_since_start < start_window;
        if (in_start) { m_frames_since_start += frames; }
        uint64_t left = silence_to_lead(m_calls.m_avail(m_pcm), m_ring_frames, frames);
        if (left == 0) { return LeadStep::None; }
        while (left > 0) {
            auto const chunk = static_cast<unsigned long>(std::min(left, m_ring_frames));
            long const written = m_calls.m_writei(m_pcm, m_silence.data(), chunk);
            if (written <= 0) { break; }  // an error: the callback's own write meets it
            left -= std::min(static_cast<uint64_t>(written), left);
        }
        bool const the_starts = m_start_pending && in_start;
        m_start_pending = false;
        return the_starts ? LeadStep::Started : LeadStep::Underrun;
    }

private:
    void* m_pcm = nullptr;
    AlsaPcmCalls m_calls;
    uint64_t m_ring_frames = 0;
    std::vector<uint8_t> m_silence;  // one ring
    std::atomic<bool> m_restart{true};
    // The device's thread only.
    uint64_t m_frames_since_start = 0;  // delivered since the start, up to the start's window
    bool m_start_pending = false;       // the start's correction has not come yet
};

}  // namespace thl::inline THL_ABI_NAMESPACE::audio_io
