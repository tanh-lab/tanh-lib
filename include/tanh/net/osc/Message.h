#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

/// The type of one OSC argument: its character in the type tag string.
///
/// The first nine are the types MessageBuilder writes and MessageView reads. The others are
/// the remaining types of the OSC 1.0 specification: MessageView::parse() knows their size, so
/// a message that carries them is read, and type() names them, but there are no accessors for
/// their values.
enum class ArgType : char {
    Int32 = 'i',
    Float32 = 'f',
    String = 's',
    Blob = 'b',
    Int64 = 'h',
    Float64 = 'd',
    True = 'T',
    False = 'F',
    Nil = 'N',
    TimeTag = 't',
    Symbol = 'S',
    Char = 'c',
    Rgba = 'r',
    Midi = 'm',
    Infinitum = 'I',
    ArrayBegin = '[',
    ArrayEnd = ']'
};

/// A non-owning view of one OSC message inside a packet buffer.
///
/// parse() checks the whole message once (every string terminated and padded with zeros to
/// four bytes, every argument inside the bytes, no bytes left over), so the accessors never
/// read out of bounds. Parsing and every accessor are allocation-free and non-blocking. The
/// view points into the bytes it was parsed from: they must outlive it.
///
/// Arguments are addressed by their position in the type tag string; an accessor returns
/// nullopt when the index is out of range or the argument has another type.
class TANH_API MessageView {
public:
    /// The message in @p bytes, or nullopt when the bytes are not a well-formed message
    /// (an address that does not start with '/', a missing ',' before the type tags, bad
    /// padding, an unknown type tag, arguments that do not match the type tags).
    ///
    /// A message that ends after its address has no arguments: OSC 1.0 asks receivers to
    /// accept that form of older senders.
    static std::optional<MessageView> parse(std::span<const std::byte> bytes) noexcept
        TANH_NONBLOCKING_FUNCTION;

    /// The address (pattern) of the message, without its padding.
    [[nodiscard]] std::string_view address() const noexcept TANH_NONBLOCKING_FUNCTION {
        return m_address;
    }

    /// The type tags, without the leading ','.
    [[nodiscard]] std::string_view type_tags() const noexcept TANH_NONBLOCKING_FUNCTION {
        return m_type_tags;
    }

    /// The number of arguments (type tags; array brackets count as one each).
    [[nodiscard]] size_t size() const noexcept TANH_NONBLOCKING_FUNCTION {
        return m_type_tags.size();
    }

    /// The bytes of the whole message.
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept TANH_NONBLOCKING_FUNCTION {
        return m_bytes;
    }

    /// The type of argument @p index. @pre index < size(); out of range it returns Nil.
    [[nodiscard]] ArgType type(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION;

    /// An Int32 ('i') argument.
    [[nodiscard]] std::optional<int32_t> int32(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// An Int64 ('h') argument.
    [[nodiscard]] std::optional<int64_t> int64(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// A Float32 ('f') argument.
    [[nodiscard]] std::optional<float> float32(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// A Float64 ('d') argument.
    [[nodiscard]] std::optional<double> float64(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// A String ('s') or Symbol ('S') argument, without its padding. Points into the packet.
    [[nodiscard]] std::optional<std::string_view> string(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// A Blob ('b') argument's bytes, without size and padding. Points into the packet.
    [[nodiscard]] std::optional<std::span<const std::byte>> blob(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// A True ('T') or False ('F') argument.
    [[nodiscard]] std::optional<bool> boolean(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;
    /// Any numeric or boolean argument as double (i, f, h, d, T as 1, F as 0).
    [[nodiscard]] std::optional<double> number(size_t index) const noexcept
        TANH_NONBLOCKING_FUNCTION;

private:
    MessageView() = default;

    /// The offset of argument @p index's data in m_bytes (parse() has checked the layout).
    [[nodiscard]] size_t argument_offset(size_t index) const noexcept TANH_NONBLOCKING_FUNCTION;

    std::span<const std::byte> m_bytes;
    std::string_view m_address;
    std::string_view m_type_tags;
    size_t m_arguments_offset = 0;
};

namespace detail {

/// What for_each_message() calls for each message; @p context is the caller's callable.
using MessageCallback = void (*)(void* context, const MessageView& message);

/// for_each_message() without the template: checks the whole packet first, then calls
/// @p callback for every message in it. Allocation-free.
TANH_API bool visit_messages(std::span<const std::byte> packet,
                             MessageCallback callback,
                             void* context);

}  // namespace detail

/// Bundles nest at most this deep; a deeper packet is malformed (it would only exhaust the
/// stack).
inline constexpr size_t k_max_bundle_depth = 8;

/// Calls `f(const MessageView&)` for every message in an OSC packet, descending into bundles
/// in the order of their elements. The time tags are ignored: messages are handled when they
/// arrive.
///
/// The whole packet is checked before the first call, so a malformed packet calls nothing.
/// Allocation-free (whatever @p f does aside).
///
/// @return false when the packet is malformed: neither a message nor a bundle, an element
///         whose size does not fit, or bundles nested deeper than k_max_bundle_depth.
template <typename F>
bool for_each_message(std::span<const std::byte> packet, F&& f) {
    using Callable = std::remove_reference_t<F>;
    const detail::MessageCallback trampoline = [](void* context, const MessageView& message) {
        (*static_cast<Callable*>(context))(message);
    };
    // const_cast: the context is only ever cast back to Callable*, which keeps its constness.
    return detail::visit_messages(packet,
                                  trampoline,
                                  const_cast<void*>(static_cast<const void*>(std::addressof(f))));
}

/// Writes one OSC message into a caller-provided buffer; allocation-free.
///
/// ```cpp
/// std::array<std::byte, 256> buffer;
/// auto packet =
/// thl::net::osc::MessageBuilder(buffer).address("/param/value").add("gain").add(0.5f).finish(); if
/// (packet) { sender.send(to, *packet); }
/// ```
///
/// address() starts a message and must come first; every add() appends one argument. A
/// builder whose message did not fit, or that was given an address that does not start with
/// '/' or a string with a zero byte in it, finishes with nullopt.
class TANH_API MessageBuilder {
public:
    explicit MessageBuilder(std::span<std::byte> buffer) noexcept;

    /// Starts a new message at the start of the buffer (a builder can be reused).
    MessageBuilder& address(std::string_view address) noexcept TANH_NONBLOCKING_FUNCTION;

    MessageBuilder& add(int32_t value) noexcept TANH_NONBLOCKING_FUNCTION;           ///< 'i'
    MessageBuilder& add(int64_t value) noexcept TANH_NONBLOCKING_FUNCTION;           ///< 'h'
    MessageBuilder& add(float value) noexcept TANH_NONBLOCKING_FUNCTION;             ///< 'f'
    MessageBuilder& add(double value) noexcept TANH_NONBLOCKING_FUNCTION;            ///< 'd'
    MessageBuilder& add(std::string_view value) noexcept TANH_NONBLOCKING_FUNCTION;  ///< 's'
    /// 's' — without this overload a string literal would convert to bool.
    MessageBuilder& add(const char* value) noexcept TANH_NONBLOCKING_FUNCTION;
    MessageBuilder& add(bool value) noexcept TANH_NONBLOCKING_FUNCTION;  ///< 'T' / 'F'
    MessageBuilder& add_blob(std::span<const std::byte> value) noexcept
        TANH_NONBLOCKING_FUNCTION;                                 ///< 'b'
    MessageBuilder& add_nil() noexcept TANH_NONBLOCKING_FUNCTION;  ///< 'N'

    /// The finished message (a view into the buffer), or nullopt if it did not fit the
    /// buffer, no address was given, or an argument was refused.
    [[nodiscard]] std::optional<std::span<const std::byte>> finish() const noexcept
        TANH_NONBLOCKING_FUNCTION;

private:
    /// Appends @p tag to the type tags and reserves @p size bytes of argument data, moving the
    /// arguments when the type tag string grows into the next four bytes. Returns where the
    /// data goes, or nullptr when it does not fit (the builder has then failed).
    std::byte* append(char tag, size_t size) noexcept TANH_NONBLOCKING_FUNCTION;
    void append_string(char tag, std::string_view value) noexcept TANH_NONBLOCKING_FUNCTION;

    std::span<std::byte> m_buffer;
    size_t m_tags_offset = 0;  ///< Where the ',' is: after the padded address.
    size_t m_tag_count = 0;
    size_t m_size = 0;  ///< Bytes written so far: the message as it stands.
    bool m_has_address = false;
    bool m_failed = false;
};

/// OSC 1.0 address-pattern matching of an address against a pattern: `?` matches any one
/// character, `*` any sequence of zero or more characters, `[abc]` one of the listed
/// characters, `[a-z]` one of a range, `[!a]` any character but the listed ones, and
/// `{foo,bar}` one of the comma-separated strings. None of them matches '/', so a pattern
/// matches an address part by part and both have the same number of parts. Additionally `//`
/// (from OSC 1.1) matches any number of parts: `/param//*` matches `/param/a` and
/// `/param/a/b/c`.
///
/// Every other character, '/' included, matches itself. A pattern with an unclosed `[` or `{`
/// matches nothing. Allocation-free.
TANH_API bool pattern_matches(std::string_view pattern,
                              std::string_view address) noexcept TANH_NONBLOCKING_FUNCTION;

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
