// The OSC 1.0 codec: MessageBuilder -> MessageView round trips, the byte layout of the
// specification's examples, malformed input (run under AddressSanitizer: every case parses
// an exact-size copy, so a read past the end is caught) and bundles.

#include <gtest/gtest.h>
#include <tanh/net/osc/Message.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace thl::net::osc;

namespace {

using Bytes = std::vector<std::byte>;

Bytes bytes_of(std::initializer_list<int> values) {
    Bytes bytes;
    for (const int value : values) { bytes.push_back(static_cast<std::byte>(value)); }
    return bytes;
}

Bytes bytes_of(std::string_view text) {
    Bytes bytes;
    for (const char c : text) { bytes.push_back(static_cast<std::byte>(c)); }
    return bytes;
}

Bytes copy_of(std::span<const std::byte> bytes) {
    return {bytes.begin(), bytes.end()};
}

void append(Bytes& to, std::span<const std::byte> bytes) {
    to.insert(to.end(), bytes.begin(), bytes.end());
}

void append_u32(Bytes& to, uint32_t value) {
    append(to,
           bytes_of({static_cast<int>(value >> 24U),
                     static_cast<int>((value >> 16U) & 0xFFU),
                     static_cast<int>((value >> 8U) & 0xFFU),
                     static_cast<int>(value & 0xFFU)}));
}

/// A bundle of @p elements with the time tag "immediately".
Bytes bundle(std::initializer_list<Bytes> elements) {
    Bytes bytes = bytes_of(std::string_view("#bundle\0", 8));
    append(bytes, bytes_of({0, 0, 0, 0, 0, 0, 0, 1}));
    for (const Bytes& element : elements) {
        append_u32(bytes, static_cast<uint32_t>(element.size()));
        append(bytes, element);
    }
    return bytes;
}

/// A message built into an exact-size vector.
template <typename Build>
Bytes message(Build&& build) {
    std::array<std::byte, 1024> buffer{};
    MessageBuilder builder(buffer);
    build(builder);
    const auto packet = builder.finish();
    EXPECT_TRUE(packet.has_value());
    return packet ? copy_of(*packet) : Bytes{};
}

Bytes simple_message(std::string_view address, int32_t value) {
    return message([&](MessageBuilder& builder) { builder.address(address).add(value); });
}

std::vector<std::string> addresses_in(std::span<const std::byte> packet, bool* well_formed) {
    std::vector<std::string> addresses;
    *well_formed = for_each_message(packet, [&](const MessageView& view) {
        addresses.emplace_back(view.address());
    });
    return addresses;
}

}  // namespace

// ── The specification's examples ───────────────────────────────────────────

TEST(OscMessage, BuildsTheSpecificationsFirstExample) {
    const Bytes built = message(
        [](MessageBuilder& builder) { builder.address("/oscillator/4/frequency").add(440.0f); });
    const Bytes expected =
        bytes_of({0x2f, 0x6f, 0x73, 0x63, 0x69, 0x6c, 0x6c, 0x61, 0x74, 0x6f, 0x72,
                  0x2f, 0x34, 0x2f, 0x66, 0x72, 0x65, 0x71, 0x75, 0x65, 0x6e, 0x63,
                  0x79, 0x00, 0x2c, 0x66, 0x00, 0x00, 0x43, 0xdc, 0x00, 0x00});
    EXPECT_EQ(built, expected);
}

TEST(OscMessage, ParsesTheSpecificationsSecondExample) {
    const Bytes bytes = bytes_of({0x2f, 0x66, 0x6f, 0x6f, 0x00, 0x00, 0x00, 0x00, 0x2c, 0x69,
                                  0x69, 0x73, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00, 0x03, 0xe8,
                                  0xff, 0xff, 0xff, 0xff, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x00,
                                  0x00, 0x00, 0x3f, 0x9d, 0xf3, 0xb6, 0x40, 0xb5, 0xb2, 0x2d});
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->address(), "/foo");
    EXPECT_EQ(view->type_tags(), "iisff");
    ASSERT_EQ(view->size(), 5u);
    EXPECT_EQ(view->int32(0), 1000);
    EXPECT_EQ(view->int32(1), -1);
    EXPECT_EQ(view->string(2), "hello");
    EXPECT_FLOAT_EQ(*view->float32(3), 1.234f);
    EXPECT_FLOAT_EQ(*view->float32(4), 5.678f);

    const Bytes rebuilt = message([](MessageBuilder& builder) {
        builder.address("/foo")
            .add(int32_t{1000})
            .add(int32_t{-1})
            .add("hello")
            .add(1.234f)
            .add(5.678f);
    });
    EXPECT_EQ(rebuilt, bytes);
}

// ── Round trips ─────────────────────────────────────────────────────────────

TEST(OscMessage, RoundTripsEveryType) {
    const Bytes blob = bytes_of({1, 2, 3, 4, 5});
    const Bytes bytes = message([&](MessageBuilder& builder) {
        builder.address("/all")
            .add(int32_t{-123456})
            .add(int64_t{std::numeric_limits<int64_t>::min() + 7})
            .add(-0.25f)
            .add(std::numbers::pi)
            .add(std::string_view("text"))
            .add(true)
            .add(false)
            .add_nil()
            .add_blob(blob);
    });

    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->address(), "/all");
    EXPECT_EQ(view->type_tags(), "ihfdsTFNb");
    EXPECT_EQ(view->type(0), ArgType::Int32);
    EXPECT_EQ(view->type(1), ArgType::Int64);
    EXPECT_EQ(view->type(2), ArgType::Float32);
    EXPECT_EQ(view->type(3), ArgType::Float64);
    EXPECT_EQ(view->type(4), ArgType::String);
    EXPECT_EQ(view->type(5), ArgType::True);
    EXPECT_EQ(view->type(6), ArgType::False);
    EXPECT_EQ(view->type(7), ArgType::Nil);
    EXPECT_EQ(view->type(8), ArgType::Blob);

    EXPECT_EQ(view->int32(0), -123456);
    EXPECT_EQ(view->int64(1), std::numeric_limits<int64_t>::min() + 7);
    EXPECT_EQ(view->float32(2), -0.25f);
    EXPECT_EQ(view->float64(3), std::numbers::pi);
    EXPECT_EQ(view->string(4), "text");
    EXPECT_EQ(view->boolean(5), true);
    EXPECT_EQ(view->boolean(6), false);
    ASSERT_TRUE(view->blob(8).has_value());
    EXPECT_EQ(copy_of(*view->blob(8)), blob);

    EXPECT_EQ(view->number(0), -123456.0);
    EXPECT_EQ(view->number(2), -0.25);
    EXPECT_EQ(view->number(3), std::numbers::pi);
    EXPECT_EQ(view->number(5), 1.0);
    EXPECT_EQ(view->number(6), 0.0);
    EXPECT_FALSE(view->number(4).has_value());
    EXPECT_FALSE(view->number(7).has_value());
    EXPECT_FALSE(view->number(8).has_value());
}

TEST(OscMessage, AccessorsRefuseOtherTypesAndIndices) {
    const Bytes bytes =
        message([](MessageBuilder& builder) { builder.address("/x").add(int32_t{1}).add("s"); });
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_FALSE(view->float32(0).has_value());
    EXPECT_FALSE(view->int64(0).has_value());
    EXPECT_FALSE(view->string(0).has_value());
    EXPECT_FALSE(view->int32(1).has_value());
    EXPECT_FALSE(view->blob(1).has_value());
    EXPECT_FALSE(view->boolean(1).has_value());
    EXPECT_FALSE(view->int32(2).has_value());
    EXPECT_FALSE(view->string(2).has_value());
    EXPECT_FALSE(view->number(2).has_value());
    EXPECT_EQ(view->type(2), ArgType::Nil);
}

TEST(OscMessage, PadsStringsOfEveryLength) {
    for (size_t length = 0; length <= 8; ++length) {
        const std::string text(length, 'x');
        const Bytes bytes =
            message([&](MessageBuilder& builder) { builder.address("/a").add(text); });
        // "/a\0\0" ",s\0\0", then the string, a zero and zero padding to four bytes.
        const size_t padded = (length + 1 + 3) / 4 * 4;
        ASSERT_EQ(bytes.size(), 8 + padded) << "length " << length;
        for (size_t i = 8 + length; i < bytes.size(); ++i) {
            EXPECT_EQ(bytes[i], std::byte{0}) << "length " << length << ", byte " << i;
        }
        const auto view = MessageView::parse(bytes);
        ASSERT_TRUE(view.has_value()) << "length " << length;
        EXPECT_EQ(view->string(0), text);
    }
}

TEST(OscMessage, PadsAddressesOfEveryLength) {
    for (size_t length = 0; length <= 8; ++length) {
        const std::string address = "/" + std::string(length, 'a');
        const Bytes bytes = message([&](MessageBuilder& builder) { builder.address(address); });
        const size_t padded = (address.size() + 1 + 3) / 4 * 4;
        ASSERT_EQ(bytes.size(), padded + 4) << "length " << address.size();
        const auto view = MessageView::parse(bytes);
        ASSERT_TRUE(view.has_value());
        EXPECT_EQ(view->address(), address);
        EXPECT_EQ(view->size(), 0u);
    }
}

TEST(OscMessage, MovesArgumentsWhenTheTypeTagsGrow) {
    // The type tag string grows by four bytes at the 3rd, 7th, 11th, ... argument; the
    // arguments written before move behind it.
    for (int32_t count = 0; count <= 13; ++count) {
        const Bytes bytes = message([&](MessageBuilder& builder) {
            builder.address("/n");
            for (int32_t i = 0; i < count; ++i) {
                if (i % 2 == 0) {
                    builder.add(i * 100);
                } else {
                    builder.add(std::string(static_cast<size_t>(i), 's'));
                }
            }
        });
        const auto view = MessageView::parse(bytes);
        ASSERT_TRUE(view.has_value()) << count << " arguments";
        ASSERT_EQ(view->size(), static_cast<size_t>(count));
        for (int32_t i = 0; i < count; ++i) {
            if (i % 2 == 0) {
                EXPECT_EQ(view->int32(static_cast<size_t>(i)), i * 100);
            } else {
                EXPECT_EQ(view->string(static_cast<size_t>(i)),
                          std::string(static_cast<size_t>(i), 's'));
            }
        }
    }
}

TEST(OscMessage, ParsesAnAddressWithoutTypeTagsAsNoArguments) {
    const Bytes bytes = bytes_of(std::string_view("/old\0\0\0\0", 8));
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->address(), "/old");
    EXPECT_EQ(view->size(), 0u);
}

TEST(OscMessage, ReadsTheOtherTypesOfTheSpecification) {
    // ",tcrmS[I]" with a time tag, a char, a colour, a MIDI message and a symbol.
    Bytes bytes = bytes_of(std::string_view("/more\0\0\0,tcrmS[I]\0\0\0", 20));
    append(bytes, bytes_of({0, 0, 0, 1, 0, 0, 0, 2}));      // t
    append(bytes, bytes_of({0, 0, 0, 'A'}));                // c
    append(bytes, bytes_of({1, 2, 3, 4}));                  // r
    append(bytes, bytes_of({0, 0x90, 60, 100}));            // m
    append(bytes, bytes_of(std::string_view("sym\0", 4)));  // S
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->type_tags(), "tcrmS[I]");
    EXPECT_EQ(view->type(0), ArgType::TimeTag);
    EXPECT_EQ(view->type(1), ArgType::Char);
    EXPECT_EQ(view->type(2), ArgType::Rgba);
    EXPECT_EQ(view->type(3), ArgType::Midi);
    EXPECT_EQ(view->type(4), ArgType::Symbol);
    EXPECT_EQ(view->type(5), ArgType::ArrayBegin);
    EXPECT_EQ(view->type(6), ArgType::Infinitum);
    EXPECT_EQ(view->type(7), ArgType::ArrayEnd);
    EXPECT_EQ(view->string(4), "sym");
}

// ── What the builder refuses ────────────────────────────────────────────────

TEST(OscMessageBuilder, FailsWhenTheMessageDoesNotFit) {
    const Bytes whole = message([](MessageBuilder& builder) {
        builder.address("/fits").add(int32_t{1}).add("abc").add(2.0).add(true);
    });
    for (size_t size = 0; size < whole.size(); ++size) {
        Bytes buffer(size);
        MessageBuilder builder(buffer);
        builder.address("/fits").add(int32_t{1}).add("abc").add(2.0).add(true);
        EXPECT_FALSE(builder.finish().has_value()) << "buffer of " << size;
    }
    Bytes buffer(whole.size());
    MessageBuilder builder(buffer);
    builder.address("/fits").add(int32_t{1}).add("abc").add(2.0).add(true);
    ASSERT_TRUE(builder.finish().has_value());
    EXPECT_EQ(copy_of(*builder.finish()), whole);
}

TEST(OscMessageBuilder, RefusesBadAddressesAndStrings) {
    std::array<std::byte, 64> buffer{};
    EXPECT_FALSE(MessageBuilder(buffer).finish().has_value());  // no address
    EXPECT_FALSE(MessageBuilder(buffer).address("").finish().has_value());
    EXPECT_FALSE(MessageBuilder(buffer).address("no/slash").finish().has_value());
    EXPECT_FALSE(MessageBuilder(buffer).address(std::string_view("/a\0b", 4)).finish().has_value());
    EXPECT_FALSE(MessageBuilder(buffer).add(int32_t{1}).finish().has_value());  // add first
    EXPECT_FALSE(
        MessageBuilder(buffer).address("/a").add(std::string_view("x\0y", 3)).finish().has_value());
    EXPECT_FALSE(
        MessageBuilder(buffer).address("/a").add(static_cast<const char*>(nullptr)).finish());
}

TEST(OscMessageBuilder, StartsOverAtEachAddress) {
    std::array<std::byte, 64> buffer{};
    MessageBuilder builder(buffer);
    builder.address("/first").add(int32_t{1}).add(int32_t{2});
    builder.address("/b").add("x");
    const auto packet = builder.finish();
    ASSERT_TRUE(packet.has_value());
    const auto view = MessageView::parse(*packet);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->address(), "/b");
    EXPECT_EQ(view->type_tags(), "s");
}

TEST(OscMessageBuilder, WritesAStringLiteralAsAString) {
    const Bytes bytes = message([](MessageBuilder& builder) { builder.address("/s").add("lit"); });
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->type_tags(), "s");
}

// ── Malformed messages ──────────────────────────────────────────────────────

TEST(OscMessage, RejectsEveryTruncation) {
    const Bytes whole = message([](MessageBuilder& builder) {
        builder.address("/truncate/me")
            .add(int32_t{7})
            .add("payload")
            .add_blob(bytes_of({9, 9, 9}));
    });
    const size_t address_end = 16;  // "/truncate/me" padded
    for (size_t size = 0; size < whole.size(); ++size) {
        const Bytes cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
        const auto view = MessageView::parse(cut);
        if (size == address_end) {
            // Exactly the address: a message of an older sender without type tags.
            ASSERT_TRUE(view.has_value());
            EXPECT_EQ(view->size(), 0u);
        } else {
            EXPECT_FALSE(view.has_value()) << "cut at " << size;
        }
    }
}

TEST(OscMessage, RejectsMalformedInput) {
    const Bytes valid = simple_message("/ok", 5);
    ASSERT_TRUE(MessageView::parse(valid).has_value());

    EXPECT_FALSE(MessageView::parse(Bytes{}).has_value());

    // The address must start with '/' and be terminated inside the bytes.
    EXPECT_FALSE(MessageView::parse(bytes_of(std::string_view("ok\0\0,i\0\0\0\0\0\5", 12))));
    EXPECT_FALSE(MessageView::parse(bytes_of(std::string_view("\0\0\0\0", 4))));
    EXPECT_FALSE(MessageView::parse(bytes_of("/abc")));

    // Missing comma before the type tags.
    Bytes no_comma = valid;
    no_comma[4] = static_cast<std::byte>('x');
    EXPECT_FALSE(MessageView::parse(no_comma).has_value());

    // Bad padding: of the address, of the type tags, of a string argument.
    Bytes bad_address_padding = valid;
    bad_address_padding[3] = std::byte{1};
    EXPECT_FALSE(MessageView::parse(bad_address_padding).has_value());
    Bytes bad_tag_padding = valid;
    bad_tag_padding[7] = std::byte{1};
    EXPECT_FALSE(MessageView::parse(bad_tag_padding).has_value());
    Bytes bad_string_padding =
        message([](MessageBuilder& builder) { builder.address("/s").add("ab"); });
    bad_string_padding.back() = std::byte{1};
    EXPECT_FALSE(MessageView::parse(bad_string_padding).has_value());

    // Type tags and arguments that do not match: one int missing, four bytes left over.
    const Bytes two_ints = message(
        [](MessageBuilder& builder) { builder.address("/ok").add(int32_t{1}).add(int32_t{2}); });
    Bytes missing_argument = two_ints;
    missing_argument.resize(two_ints.size() - 4);
    EXPECT_FALSE(MessageView::parse(missing_argument).has_value());
    Bytes left_over = valid;
    append(left_over, bytes_of({0, 0, 0, 0}));
    EXPECT_FALSE(MessageView::parse(left_over).has_value());

    // An unknown type tag.
    Bytes unknown_tag = valid;
    unknown_tag[5] = static_cast<std::byte>('x');
    EXPECT_FALSE(MessageView::parse(unknown_tag).has_value());

    // A string argument without its terminator.
    Bytes unterminated = bytes_of(std::string_view("/s\0\0,s\0\0abcd", 12));
    EXPECT_FALSE(MessageView::parse(unterminated).has_value());

    // Blobs: a negative size, a size past the end, non-zero padding.
    Bytes negative_blob = bytes_of(std::string_view("/b\0\0,b\0\0", 8));
    append(negative_blob, bytes_of({0xff, 0xff, 0xff, 0xfc}));
    EXPECT_FALSE(MessageView::parse(negative_blob).has_value());
    Bytes long_blob = bytes_of(std::string_view("/b\0\0,b\0\0", 8));
    append(long_blob, bytes_of({0, 0, 0, 8, 1, 2, 3, 4}));
    EXPECT_FALSE(MessageView::parse(long_blob).has_value());
    Bytes blob_padding = bytes_of(std::string_view("/b\0\0,b\0\0", 8));
    append(blob_padding, bytes_of({0, 0, 0, 3, 1, 2, 3, 4}));
    EXPECT_FALSE(MessageView::parse(blob_padding).has_value());

    // Array brackets that do not pair up.
    EXPECT_FALSE(MessageView::parse(bytes_of(std::string_view("/a\0\0,]\0\0", 8))));
    EXPECT_FALSE(MessageView::parse(bytes_of(std::string_view("/a\0\0,[\0\0", 8))));
}

// ── Bundles ─────────────────────────────────────────────────────────────────

TEST(OscBundle, VisitsAPlainMessage) {
    bool well_formed = false;
    const auto addresses = addresses_in(simple_message("/one", 1), &well_formed);
    EXPECT_TRUE(well_formed);
    EXPECT_EQ(addresses, std::vector<std::string>{"/one"});
}

TEST(OscBundle, VisitsTheMessagesOfABundleInOrder) {
    const Bytes packet = bundle({simple_message("/a", 1),
                                 bundle({simple_message("/b", 2), simple_message("/c", 3)}),
                                 simple_message("/d", 4)});
    bool well_formed = false;
    const auto addresses = addresses_in(packet, &well_formed);
    EXPECT_TRUE(well_formed);
    EXPECT_EQ(addresses, (std::vector<std::string>{"/a", "/b", "/c", "/d"}));
}

TEST(OscBundle, AcceptsAnEmptyBundle) {
    bool well_formed = false;
    EXPECT_TRUE(addresses_in(bundle({}), &well_formed).empty());
    EXPECT_TRUE(well_formed);
}

TEST(OscBundle, LimitsTheNesting) {
    Bytes packet = simple_message("/deep", 1);
    for (size_t depth = 0; depth < k_max_bundle_depth; ++depth) { packet = bundle({packet}); }
    bool well_formed = false;
    EXPECT_EQ(addresses_in(packet, &well_formed).size(), 1u);
    EXPECT_TRUE(well_formed);

    packet = bundle({packet});
    EXPECT_TRUE(addresses_in(packet, &well_formed).empty());
    EXPECT_FALSE(well_formed);
}

TEST(OscBundle, CallsNothingForAMalformedBundle) {
    const Bytes good = simple_message("/good", 1);
    Bytes bad_message = simple_message("/bad", 2);
    bad_message[5] = static_cast<std::byte>('x');  // unknown type tag

    std::vector<Bytes> malformed;
    malformed.push_back(bundle({good, bad_message}));
    malformed.push_back(bundle({good, Bytes{}}));  // an empty element
    {
        Bytes element_too_long = bundle({good});
        element_too_long[19] = static_cast<std::byte>(good.size() + 4);
        malformed.push_back(element_too_long);
    }
    {
        Bytes element_not_aligned = bundle({good});
        element_not_aligned[19] = static_cast<std::byte>(good.size() - 1);
        malformed.push_back(element_not_aligned);
    }
    {
        Bytes negative_size = bundle({good});
        negative_size[16] = std::byte{0xff};
        malformed.push_back(negative_size);
    }
    {
        Bytes trailing = bundle({good});
        append(trailing, bytes_of({0, 0}));  // part of a size
        malformed.push_back(trailing);
    }
    malformed.push_back(bytes_of(std::string_view("#bundle\0\0\0\0\0", 12)));  // no time tag
    malformed.push_back(bytes_of(std::string_view("#bundlX\0\0\0\0\0\0\0\0\0", 16)));

    for (size_t i = 0; i < malformed.size(); ++i) {
        bool well_formed = true;
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization) exact size for ASan
        const Bytes exact = malformed[i];
        EXPECT_TRUE(addresses_in(exact, &well_formed).empty()) << "case " << i;
        EXPECT_FALSE(well_formed) << "case " << i;
    }
}

TEST(OscBundle, RejectsEveryTruncation) {
    const Bytes whole = bundle({simple_message("/a", 1), bundle({simple_message("/b", 2)})});
    for (size_t size = 0; size < whole.size(); ++size) {
        const Bytes cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
        bool well_formed = true;
        const auto addresses = addresses_in(cut, &well_formed);
        // A cut that ends at an element boundary is a shorter, well-formed bundle.
        if (well_formed) {
            EXPECT_TRUE(size == 16 || size == 16 + 4 + 12) << "cut at " << size;
        } else {
            EXPECT_TRUE(addresses.empty()) << "cut at " << size;
        }
    }
}
