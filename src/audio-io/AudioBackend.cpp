#include <tanh/audio-io/AudioBackend.h>
#include <tanh/core/AbiNamespace.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace thl::inline THL_ABI_NAMESPACE {

namespace {

constexpr std::array k_all_backends{
    AudioBackend::Wasapi,
    AudioBackend::DirectSound,
    AudioBackend::WinMM,
    AudioBackend::CoreAudio,
    AudioBackend::Sndio,
    AudioBackend::Audio4,
    AudioBackend::Oss,
    AudioBackend::PulseAudio,
    AudioBackend::Alsa,
    AudioBackend::Jack,
    AudioBackend::AAudio,
    AudioBackend::OpenSL,
    AudioBackend::WebAudio,
    AudioBackend::Null,
};
static_assert(k_all_backends.size() == static_cast<std::size_t>(AudioBackend::Null) + 1,
              "k_all_backends must list every AudioBackend");

constexpr char to_lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

}  // namespace

std::string_view audio_backend_to_string(AudioBackend backend) {
    switch (backend) {
        case AudioBackend::Wasapi: return "wasapi";
        case AudioBackend::DirectSound: return "directsound";
        case AudioBackend::WinMM: return "winmm";
        case AudioBackend::CoreAudio: return "coreaudio";
        case AudioBackend::Sndio: return "sndio";
        case AudioBackend::Audio4: return "audio4";
        case AudioBackend::Oss: return "oss";
        case AudioBackend::PulseAudio: return "pulseaudio";
        case AudioBackend::Alsa: return "alsa";
        case AudioBackend::Jack: return "jack";
        case AudioBackend::AAudio: return "aaudio";
        case AudioBackend::OpenSL: return "opensl";
        case AudioBackend::WebAudio: return "webaudio";
        case AudioBackend::Null: return "null";
    }
    return "null";
}

std::optional<AudioBackend> audio_backend_from_string(std::string_view name) {
    const auto same_letters = [](char a, char b) { return to_lower_ascii(a) == b; };
    for (const AudioBackend backend : k_all_backends) {
        if (std::ranges::equal(name, audio_backend_to_string(backend), same_letters)) {
            return backend;
        }
    }
    return std::nullopt;
}

}  // namespace thl::inline THL_ABI_NAMESPACE
