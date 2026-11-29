#pragma once

// The xruns miniaudio's ALSA backend reports, which it does in its log alone: the log line and
// the log callback that counts it (AudioDeviceManager::xrun_counts()). Header-only, so that a
// test registers the same callback on a ma_log of its own and posts to it as miniaudio does.

#include <tanh/core/AbiNamespace.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstring>
#include <optional>

#include "XrunMonitor.h"
#include "miniaudio.h"

// alsa_xrun_from_log() matches the two messages miniaudio 0.11.24's ALSA backend logs for an
// xrun (miniaudio.h:29871, 29926). Check them again in the new version before moving to it.
// NOLINTNEXTLINE(misc-redundant-expression): the MA_VERSION_* macros expand to literals.
static_assert(MA_VERSION_MAJOR == 0 && MA_VERSION_MINOR == 11 && MA_VERSION_REVISION == 24,
              "the xrun count reads miniaudio 0.11.24's ALSA log messages: check them");

namespace thl::inline THL_ABI_NAMESPACE::audio_io {

/// The xrun a log message of miniaudio's ALSA backend reports, if it is one: "EPIPE (read)\n"
/// when snd_pcm_readi() failed with -EPIPE, "EPIPE (write)\n" when snd_pcm_writei() did.
inline std::optional<XrunSide> alsa_xrun_from_log(const char* message) noexcept
    TANH_NONBLOCKING_FUNCTION {
    if (message == nullptr) { return std::nullopt; }
    if (std::strcmp(message, "EPIPE (write)\n") == 0) { return XrunSide::Playback; }
    if (std::strcmp(message, "EPIPE (read)\n") == 0) { return XrunSide::Capture; }
    return std::nullopt;
}

/// The log callback (`ma_log_callback_proc`) on an ALSA context's log, for the XrunMonitor
/// @p monitor points to: miniaudio posts an xrun at MA_LOG_LEVEL_DEBUG on the device's own
/// thread, with its log's mutex held, and nothing else reports it. Real-time safe: no
/// allocation, lock or system call of its own.
inline void count_alsa_xrun(void* monitor,
                            ma_uint32 level,
                            const char* message) noexcept TANH_NONBLOCKING_FUNCTION {
    if (level != MA_LOG_LEVEL_DEBUG) { return; }
    if (const std::optional<XrunSide> side = alsa_xrun_from_log(message)) {
        static_cast<XrunMonitor*>(monitor)->count(*side);
    }
}

/// Registers count_alsa_xrun() for @p monitor on @p log, an ALSA context's
/// (ma_context_get_log()): from then on an xrun miniaudio logs on a thread that
/// XrunMonitor::device_started() marked is counted for that role. MA_SUCCESS, or miniaudio's
/// error (MA_OUT_OF_MEMORY when the log already has its four callbacks).
inline ma_result register_alsa_xrun_counter(ma_log& log, XrunMonitor& monitor) {
    return ma_log_register_callback(&log, ma_log_callback_init(&count_alsa_xrun, &monitor));
}

}  // namespace thl::inline THL_ABI_NAMESPACE::audio_io
