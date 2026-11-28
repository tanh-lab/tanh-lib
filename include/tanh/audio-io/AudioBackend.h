#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#include <optional>
#include <string_view>

namespace thl::inline THL_ABI_NAMESPACE {

/**
 * @enum AudioBackend
 * @brief The audio APIs an AudioDeviceManager can run on, one per miniaudio backend.
 *
 * Which ones a build can use depends on the platform: Wasapi, DirectSound and WinMM on
 * Windows; CoreAudio on macOS and iOS; PulseAudio, Alsa and Jack on Linux; AAudio and OpenSL
 * on Android; WebAudio with Emscripten; Sndio, Audio4 and Oss on some BSDs. Null, a device
 * that plays to nowhere and records silence on its own clock, exists everywhere except
 * Emscripten.
 *
 * The values run from 0 to Null without gaps and Null stays the last, so code can visit every
 * backend by counting up to it; a new backend goes before Null.
 *
 * @see AudioDeviceManager::AudioDeviceManager(std::span<const AudioBackend>)
 */
enum class AudioBackend {
    Wasapi,
    DirectSound,
    WinMM,
    CoreAudio,
    Sndio,
    Audio4,
    Oss,
    PulseAudio,
    Alsa,
    Jack,
    AAudio,
    OpenSL,
    WebAudio,
    Null,
};

/**
 * @brief The lower-case name of a backend.
 *
 * "wasapi", "directsound", "winmm", "coreaudio", "sndio", "audio4", "oss", "pulseaudio",
 * "alsa", "jack", "aaudio", "opensl", "webaudio" or "null".
 */
TANH_API std::string_view audio_backend_to_string(AudioBackend backend);

/**
 * @brief The backend named @p name, the inverse of audio_backend_to_string().
 *
 * The comparison ignores ASCII case, so "ALSA" and "Alsa" give AudioBackend::Alsa.
 *
 * @return The backend, or std::nullopt for an unknown name.
 */
TANH_API std::optional<AudioBackend> audio_backend_from_string(std::string_view name);

}  // namespace thl::inline THL_ABI_NAMESPACE
