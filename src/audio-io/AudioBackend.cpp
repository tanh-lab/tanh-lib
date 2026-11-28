#include <tanh/audio-io/AudioBackend.h>
#include <tanh/core/AbiNamespace.h>

#include <algorithm>
#include <optional>
#include <string_view>

#include "AudioBackendTable.h"

namespace thl::inline THL_ABI_NAMESPACE {

namespace {

constexpr char to_lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool equal_ignoring_case(char a, char b) {
    return to_lower_ascii(a) == to_lower_ascii(b);
}

}  // namespace

std::string_view audio_backend_to_string(AudioBackend backend) {
    return audio_backend_row(backend).m_name;
}

std::optional<AudioBackend> audio_backend_from_string(std::string_view name) {
    for (const AudioBackendRow& row : k_audio_backend_rows) {
        if (std::ranges::equal(name, row.m_name, equal_ignoring_case)) { return row.m_backend; }
    }
    return std::nullopt;
}

}  // namespace thl::inline THL_ABI_NAMESPACE
