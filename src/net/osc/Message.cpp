#include <tanh/core/AbiNamespace.h>
#include <tanh/net/osc/Message.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>

// OSC 1.0: https://opensoundcontrol.stanford.edu/spec-1_0.html. Everything is aligned to four
// bytes; numbers are big-endian; a string is its bytes, a zero byte and zero padding.

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

namespace {

constexpr size_t k_alignment = 4;
constexpr std::string_view k_bundle_tag{"#bundle\0", 8};
constexpr size_t k_bundle_header_size = 16;  // "#bundle\0" and the 64-bit time tag
constexpr std::byte k_zero{0};

constexpr size_t padded(size_t size) noexcept {
    return (size + (k_alignment - 1)) & ~(k_alignment - 1);
}

uint32_t read_u32(const std::byte* data) noexcept {
    return (static_cast<uint32_t>(data[0]) << 24U) | (static_cast<uint32_t>(data[1]) << 16U) |
           (static_cast<uint32_t>(data[2]) << 8U) | static_cast<uint32_t>(data[3]);
}

uint64_t read_u64(const std::byte* data) noexcept {
    return (static_cast<uint64_t>(read_u32(data)) << 32U) | read_u32(data + 4);
}

void write_u32(std::byte* data, uint32_t value) noexcept {
    data[0] = static_cast<std::byte>(value >> 24U);
    data[1] = static_cast<std::byte>(value >> 16U);
    data[2] = static_cast<std::byte>(value >> 8U);
    data[3] = static_cast<std::byte>(value);
}

void write_u64(std::byte* data, uint64_t value) noexcept {
    write_u32(data, static_cast<uint32_t>(value >> 32U));
    write_u32(data + 4, static_cast<uint32_t>(value));
}

/// The bits of @p value as @p To, through memcpy.
template <typename To, typename From>
To bits_as(From value) noexcept {
    static_assert(sizeof(To) == sizeof(From));
    To result;
    std::memcpy(&result, &value, sizeof(To));
    return result;
}

bool all_zero(std::span<const std::byte> bytes) noexcept {
    for (const std::byte byte : bytes) {
        if (byte != k_zero) { return false; }
    }
    return true;
}

/// An OSC-string inside a message: its text and the offset after its padding.
struct StringField {
    std::string_view m_text;
    size_t m_end = 0;
};

/// The OSC-string at @p offset; nullopt when it has no terminator inside @p bytes or its
/// padding is not zeros.
std::optional<StringField> read_string(std::span<const std::byte> bytes, size_t offset) noexcept {
    if (offset >= bytes.size()) { return std::nullopt; }
    const auto* const begin = reinterpret_cast<const char*>(bytes.data() + offset);
    const void* const terminator = std::memchr(begin, 0, bytes.size() - offset);
    if (terminator == nullptr) { return std::nullopt; }
    const auto length = static_cast<size_t>(static_cast<const char*>(terminator) - begin);
    const size_t end = offset + padded(length + 1);
    if (end > bytes.size()) { return std::nullopt; }
    if (!all_zero(bytes.subspan(offset + length + 1, end - offset - length - 1))) {
        return std::nullopt;
    }
    return StringField{.m_text = {begin, length}, .m_end = end};
}

/// The size of the data of an argument of type @p tag at @p offset, padding included;
/// nullopt for an unknown tag or an argument that does not fit inside @p bytes.
std::optional<size_t> argument_size(char tag,
                                    std::span<const std::byte> bytes,
                                    size_t offset) noexcept {
    const size_t available = offset <= bytes.size() ? bytes.size() - offset : 0;
    const auto fixed = [available](size_t size) -> std::optional<size_t> {
        if (size > available) { return std::nullopt; }
        return size;
    };
    switch (tag) {
        case 'i':
        case 'f':
        case 'c':
        case 'r':
        case 'm': return fixed(4);
        case 'h':
        case 'd':
        case 't': return fixed(8);
        case 'T':
        case 'F':
        case 'N':
        case 'I':
        case '[':
        case ']': return 0;
        case 's':
        case 'S': {
            const auto field = read_string(bytes, offset);
            if (!field) { return std::nullopt; }
            return field->m_end - offset;
        }
        case 'b': {
            if (available < 4) { return std::nullopt; }
            const auto size = static_cast<int32_t>(read_u32(bytes.data() + offset));
            if (size < 0 || static_cast<size_t>(size) > available - 4) { return std::nullopt; }
            const size_t total = 4 + padded(static_cast<size_t>(size));
            if (total > available) { return std::nullopt; }
            const size_t data_end = offset + 4 + static_cast<size_t>(size);
            if (!all_zero(bytes.subspan(data_end, offset + total - data_end))) {
                return std::nullopt;
            }
            return total;
        }
        default: return std::nullopt;
    }
}

/// Walks one packet (a message or a bundle); calls @p callback for each message when it is
/// not null. Recursion is bounded by k_max_bundle_depth.
// NOLINTNEXTLINE(misc-no-recursion)
bool walk(std::span<const std::byte> packet,
          size_t depth,
          detail::MessageCallback callback,
          void* context) {
    const bool is_bundle =
        packet.size() >= k_bundle_tag.size() &&
        std::memcmp(packet.data(), k_bundle_tag.data(), k_bundle_tag.size()) == 0;
    if (!is_bundle) {
        const auto message = MessageView::parse(packet);
        if (!message) { return false; }
        if (callback != nullptr) { callback(context, *message); }
        return true;
    }

    if (depth >= k_max_bundle_depth || packet.size() < k_bundle_header_size) { return false; }
    size_t offset = k_bundle_header_size;
    while (offset < packet.size()) {
        if (packet.size() - offset < 4) { return false; }
        const auto size = static_cast<int32_t>(read_u32(packet.data() + offset));
        offset += 4;
        if (size <= 0 || static_cast<size_t>(size) % k_alignment != 0 ||
            static_cast<size_t>(size) > packet.size() - offset) {
            return false;
        }
        if (!walk(packet.subspan(offset, static_cast<size_t>(size)),
                  depth + 1,
                  callback,
                  context)) {
            return false;
        }
        offset += static_cast<size_t>(size);
    }
    return true;
}

}  // namespace

// ── MessageView ─────────────────────────────────────────────────────────────

std::optional<MessageView> MessageView::parse(std::span<const std::byte> bytes) noexcept
    TANH_NONBLOCKING_FUNCTION {
    const auto address = read_string(bytes, 0);
    if (!address || address->m_text.empty() || address->m_text.front() != '/') {
        return std::nullopt;
    }

    MessageView view;
    view.m_bytes = bytes;
    view.m_address = address->m_text;
    view.m_arguments_offset = address->m_end;
    if (address->m_end == bytes.size()) { return view; }  // no type tag string

    const auto tags = read_string(bytes, address->m_end);
    if (!tags || tags->m_text.empty() || tags->m_text.front() != ',') { return std::nullopt; }
    view.m_type_tags = tags->m_text.substr(1);
    view.m_arguments_offset = tags->m_end;

    size_t offset = tags->m_end;
    int array_depth = 0;
    for (const char tag : view.m_type_tags) {
        const auto size = argument_size(tag, bytes, offset);
        if (!size) { return std::nullopt; }
        offset += *size;
        if (tag == '[') { ++array_depth; }
        if (tag == ']' && --array_depth < 0) { return std::nullopt; }
    }
    if (array_depth != 0 || offset != bytes.size()) { return std::nullopt; }
    return view;
}

size_t MessageView::argument_offset(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    size_t offset = m_arguments_offset;
    for (size_t i = 0; i < index; ++i) {
        // parse() has checked every argument, so the size is there.
        offset += argument_size(m_type_tags[i], m_bytes, offset).value_or(0);
    }
    return offset;
}

ArgType MessageView::type(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= m_type_tags.size()) { return ArgType::Nil; }
    return static_cast<ArgType>(m_type_tags[index]);
}

std::optional<int32_t> MessageView::int32(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || m_type_tags[index] != 'i') { return std::nullopt; }
    return static_cast<int32_t>(read_u32(m_bytes.data() + argument_offset(index)));
}

std::optional<int64_t> MessageView::int64(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || m_type_tags[index] != 'h') { return std::nullopt; }
    return static_cast<int64_t>(read_u64(m_bytes.data() + argument_offset(index)));
}

std::optional<float> MessageView::float32(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || m_type_tags[index] != 'f') { return std::nullopt; }
    return bits_as<float>(read_u32(m_bytes.data() + argument_offset(index)));
}

std::optional<double> MessageView::float64(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || m_type_tags[index] != 'd') { return std::nullopt; }
    return bits_as<double>(read_u64(m_bytes.data() + argument_offset(index)));
}

std::optional<std::string_view> MessageView::string(size_t index) const noexcept
    TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || (m_type_tags[index] != 's' && m_type_tags[index] != 'S')) {
        return std::nullopt;
    }
    const auto field = read_string(m_bytes, argument_offset(index));
    if (!field) { return std::nullopt; }
    return field->m_text;
}

std::optional<std::span<const std::byte>> MessageView::blob(size_t index) const noexcept
    TANH_NONBLOCKING_FUNCTION {
    if (index >= size() || m_type_tags[index] != 'b') { return std::nullopt; }
    const size_t offset = argument_offset(index);
    const auto size = static_cast<size_t>(read_u32(m_bytes.data() + offset));
    return m_bytes.subspan(offset + 4, size);
}

std::optional<bool> MessageView::boolean(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (index >= size()) { return std::nullopt; }
    if (m_type_tags[index] == 'T') { return true; }
    if (m_type_tags[index] == 'F') { return false; }
    return std::nullopt;
}

std::optional<double> MessageView::number(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION {
    if (const auto value = int32(index)) { return static_cast<double>(*value); }
    if (const auto value = int64(index)) { return static_cast<double>(*value); }
    if (const auto value = float32(index)) { return static_cast<double>(*value); }
    if (const auto value = float64(index)) { return value; }
    if (const auto value = boolean(index)) { return *value ? 1.0 : 0.0; }
    return std::nullopt;
}

// ── Packets ─────────────────────────────────────────────────────────────────

namespace detail {

bool visit_messages(std::span<const std::byte> packet, MessageCallback callback, void* context) {
    // Check the whole packet first, so a malformed one calls nothing.
    if (!walk(packet, 0, nullptr, nullptr)) { return false; }
    return walk(packet, 0, callback, context);
}

}  // namespace detail

// ── MessageBuilder ──────────────────────────────────────────────────────────

MessageBuilder::MessageBuilder(std::span<std::byte> buffer) noexcept : m_buffer(buffer) {}

MessageBuilder& MessageBuilder::address(std::string_view address) noexcept
    TANH_NONBLOCKING_FUNCTION {
    m_has_address = false;
    m_failed = false;
    m_tag_count = 0;
    m_size = 0;

    const size_t address_size = padded(address.size() + 1);
    // The address, then the type tag string ",\0\0\0".
    if (address.empty() || address.front() != '/' || address.find('\0') != std::string_view::npos ||
        address_size + k_alignment > m_buffer.size()) {
        m_failed = true;
        return *this;
    }
    std::memcpy(m_buffer.data(), address.data(), address.size());
    std::memset(m_buffer.data() + address.size(), 0, address_size - address.size());
    m_tags_offset = address_size;
    m_buffer[m_tags_offset] = static_cast<std::byte>(',');
    std::memset(m_buffer.data() + m_tags_offset + 1, 0, k_alignment - 1);
    m_size = m_tags_offset + k_alignment;
    m_has_address = true;
    return *this;
}

std::byte* MessageBuilder::append(char tag, size_t size) noexcept TANH_NONBLOCKING_FUNCTION {
    if (!m_has_address || m_failed) {
        m_failed = true;
        return nullptr;
    }
    // ',' + the tags + the terminator, padded.
    const size_t tags_size = padded(m_tag_count + 2);
    const size_t grown_tags_size = padded(m_tag_count + 3);
    const size_t growth = grown_tags_size - tags_size;
    if (growth + size > m_buffer.size() - m_size) {
        m_failed = true;
        return nullptr;
    }
    if (growth > 0) {
        const size_t arguments_offset = m_tags_offset + tags_size;
        std::memmove(m_buffer.data() + arguments_offset + growth,
                     m_buffer.data() + arguments_offset,
                     m_size - arguments_offset);
        std::memset(m_buffer.data() + arguments_offset, 0, growth);
        m_size += growth;
    }
    m_buffer[m_tags_offset + 1 + m_tag_count] = static_cast<std::byte>(tag);
    ++m_tag_count;
    std::byte* const data = m_buffer.data() + m_size;
    m_size += size;
    return data;
}

void MessageBuilder::append_string(char tag,
                                   std::string_view value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (value.find('\0') != std::string_view::npos) {
        m_failed = true;
        return;
    }
    const size_t size = padded(value.size() + 1);
    std::byte* const data = append(tag, size);
    if (data == nullptr) { return; }
    std::memcpy(data, value.data(), value.size());
    std::memset(data + value.size(), 0, size - value.size());
}

MessageBuilder& MessageBuilder::add(int32_t value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (std::byte* const data = append('i', 4)) { write_u32(data, static_cast<uint32_t>(value)); }
    return *this;
}

MessageBuilder& MessageBuilder::add(int64_t value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (std::byte* const data = append('h', 8)) { write_u64(data, static_cast<uint64_t>(value)); }
    return *this;
}

MessageBuilder& MessageBuilder::add(float value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (std::byte* const data = append('f', 4)) { write_u32(data, bits_as<uint32_t>(value)); }
    return *this;
}

MessageBuilder& MessageBuilder::add(double value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (std::byte* const data = append('d', 8)) { write_u64(data, bits_as<uint64_t>(value)); }
    return *this;
}

MessageBuilder& MessageBuilder::add(std::string_view value) noexcept TANH_NONBLOCKING_FUNCTION {
    append_string('s', value);
    return *this;
}

MessageBuilder& MessageBuilder::add(const char* value) noexcept TANH_NONBLOCKING_FUNCTION {
    if (value == nullptr) {
        m_failed = true;
        return *this;
    }
    append_string('s', std::string_view(value));
    return *this;
}

MessageBuilder& MessageBuilder::add(bool value) noexcept TANH_NONBLOCKING_FUNCTION {
    append(value ? 'T' : 'F', 0);
    return *this;
}

MessageBuilder& MessageBuilder::add_blob(std::span<const std::byte> value) noexcept
    TANH_NONBLOCKING_FUNCTION {
    constexpr auto k_max_blob = static_cast<size_t>(INT32_MAX);
    if (value.size() > k_max_blob || value.size() > m_buffer.size()) {
        m_failed = true;
        return *this;
    }
    const size_t size = 4 + padded(value.size());
    std::byte* const data = append('b', size);
    if (data == nullptr) { return *this; }
    write_u32(data, static_cast<uint32_t>(value.size()));
    if (!value.empty()) { std::memcpy(data + 4, value.data(), value.size()); }
    std::memset(data + 4 + value.size(), 0, size - 4 - value.size());
    return *this;
}

MessageBuilder& MessageBuilder::add_nil() noexcept TANH_NONBLOCKING_FUNCTION {
    append('N', 0);
    return *this;
}

std::optional<std::span<const std::byte>> MessageBuilder::finish() const noexcept
    TANH_NONBLOCKING_FUNCTION {
    if (!m_has_address || m_failed) { return std::nullopt; }
    return std::span<const std::byte>(m_buffer.data(), m_size);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
