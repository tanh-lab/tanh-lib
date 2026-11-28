#pragma once

#include <tanh/audio-io/AudioBackend.h>
#include <tanh/core/AbiNamespace.h>

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

#include "miniaudio.h"

namespace thl::inline THL_ABI_NAMESPACE {

/// One AudioBackend with its name and the miniaudio backend it stands for.
struct AudioBackendRow {
    AudioBackend m_backend;
    std::string_view m_name;
    ma_backend m_ma_backend;
};

/// Every AudioBackend, row i holding the enumerator of value i. The one place the names and
/// the miniaudio backends are written down.
inline constexpr std::array<AudioBackendRow, 14> k_audio_backend_rows{{
    {.m_backend = AudioBackend::Wasapi, .m_name = "wasapi", .m_ma_backend = ma_backend_wasapi},
    {.m_backend = AudioBackend::DirectSound,
     .m_name = "directsound",
     .m_ma_backend = ma_backend_dsound},
    {.m_backend = AudioBackend::WinMM, .m_name = "winmm", .m_ma_backend = ma_backend_winmm},
    {.m_backend = AudioBackend::CoreAudio,
     .m_name = "coreaudio",
     .m_ma_backend = ma_backend_coreaudio},
    {.m_backend = AudioBackend::Sndio, .m_name = "sndio", .m_ma_backend = ma_backend_sndio},
    {.m_backend = AudioBackend::Audio4, .m_name = "audio4", .m_ma_backend = ma_backend_audio4},
    {.m_backend = AudioBackend::Oss, .m_name = "oss", .m_ma_backend = ma_backend_oss},
    {.m_backend = AudioBackend::PulseAudio,
     .m_name = "pulseaudio",
     .m_ma_backend = ma_backend_pulseaudio},
    {.m_backend = AudioBackend::Alsa, .m_name = "alsa", .m_ma_backend = ma_backend_alsa},
    {.m_backend = AudioBackend::Jack, .m_name = "jack", .m_ma_backend = ma_backend_jack},
    {.m_backend = AudioBackend::AAudio, .m_name = "aaudio", .m_ma_backend = ma_backend_aaudio},
    {.m_backend = AudioBackend::OpenSL, .m_name = "opensl", .m_ma_backend = ma_backend_opensl},
    {.m_backend = AudioBackend::WebAudio,
     .m_name = "webaudio",
     .m_ma_backend = ma_backend_webaudio},
    {.m_backend = AudioBackend::Null, .m_name = "null", .m_ma_backend = ma_backend_null},
}};

/// Every enumerator from 0 to Null has its row, in order, and no two rows share a name or a
/// miniaudio backend (and none is ma_backend_custom, which AudioBackend leaves out).
constexpr bool audio_backend_rows_are_complete() {
    if (k_audio_backend_rows.size() != static_cast<std::size_t>(AudioBackend::Null) + 1) {
        return false;
    }
    for (std::size_t i = 0; i < k_audio_backend_rows.size(); ++i) {
        const AudioBackendRow& row = k_audio_backend_rows[i];
        if (row.m_backend != static_cast<AudioBackend>(i)) { return false; }
        if (row.m_ma_backend == ma_backend_custom) { return false; }
        for (std::size_t j = 0; j < i; ++j) {
            const AudioBackendRow& earlier = k_audio_backend_rows[j];
            if (earlier.m_name == row.m_name || earlier.m_ma_backend == row.m_ma_backend) {
                return false;
            }
        }
    }
    return true;
}
static_assert(audio_backend_rows_are_complete(),
              "k_audio_backend_rows must hold every AudioBackend once, in enumerator order, "
              "each with its own name and miniaudio backend");

/// The row of @p backend; a value outside the enumeration (from a cast) gets Null's.
inline const AudioBackendRow& audio_backend_row(AudioBackend backend) {
    const auto index = static_cast<std::size_t>(backend);
    if (index >= k_audio_backend_rows.size()) { return k_audio_backend_rows.back(); }
    return k_audio_backend_rows[index];
}

inline ma_backend to_ma_backend(AudioBackend backend) {
    return audio_backend_row(backend).m_ma_backend;
}

/// std::nullopt for ma_backend_custom, which no AudioDeviceManager asks for.
inline std::optional<AudioBackend> from_ma_backend(ma_backend backend) {
    for (const AudioBackendRow& row : k_audio_backend_rows) {
        if (row.m_ma_backend == backend) { return row.m_backend; }
    }
    return std::nullopt;
}

}  // namespace thl::inline THL_ABI_NAMESPACE
