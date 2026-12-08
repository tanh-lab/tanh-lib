#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Logger.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <atomic>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::audio_io {

/// For the audio thread, on every callback: the first one records its frame count as the
/// device's actual period (on iOS the render callback may deliver fewer frames than the
/// session reports).
///
/// When that is not the period the callbacks were prepared for, a warning goes out through
/// the real-time log queue. Never through Logger::logf(): the synchronous sinks lock and
/// allocate, on the audio thread. The function is marked non-blocking, so RealtimeSanitizer
/// reports a blocking call that finds its way back in.
///
/// @param actual_period  0 until the first callback; then its frame count.
/// @return true when this call was the first and recorded the period.
inline bool note_first_callback_period(std::atomic<uint32_t>& actual_period,
                                       uint32_t frame_count,
                                       uint32_t prepared_period,
                                       int role) TANH_NONBLOCKING_FUNCTION {
    if (actual_period.load(std::memory_order_relaxed) != 0) { return false; }
    actual_period.store(frame_count, std::memory_order_relaxed);
    if (frame_count != prepared_period) {
        THL_LOG_RT_WARNING(
            "thl.audio_io.audio_device_manager",
            "Actual first callback frameCount %u differs from prepared periodSize %u "
            "(role %d)",
            frame_count,
            prepared_period,
            role);
    }
    return true;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::audio_io
