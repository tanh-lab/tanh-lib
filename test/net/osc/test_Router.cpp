#include <gtest/gtest.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/osc/Message.h>
#include <tanh/net/osc/Router.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace thl::net::osc;
using thl::net::Endpoint;

namespace {

using Bytes = std::vector<std::byte>;

Bytes message(std::string_view address, int32_t value) {
    std::array<std::byte, 256> buffer{};
    const auto packet = MessageBuilder(buffer).address(address).add(value).finish();
    EXPECT_TRUE(packet.has_value());
    return packet ? Bytes(packet->begin(), packet->end()) : Bytes{};
}

Bytes bundle(const std::vector<Bytes>& elements) {
    Bytes bytes(16, std::byte{0});
    const std::string_view tag("#bundle\0", 8);
    for (size_t i = 0; i < tag.size(); ++i) { bytes[i] = static_cast<std::byte>(tag[i]); }
    for (const Bytes& element : elements) {
        const auto size = static_cast<uint32_t>(element.size());
        bytes.push_back(static_cast<std::byte>(size >> 24U));
        bytes.push_back(static_cast<std::byte>(size >> 16U));
        bytes.push_back(static_cast<std::byte>(size >> 8U));
        bytes.push_back(static_cast<std::byte>(size));
        bytes.insert(bytes.end(), element.begin(), element.end());
    }
    return bytes;
}

struct Call {
    std::string m_handler;
    std::string m_address;
    int32_t m_value;
};

}  // namespace

TEST(OscRouter, CallsEveryMatchingHandlerInOrder) {
    Router router;
    std::vector<Call> calls;
    const auto recorder = [&](const std::string& name) {
        return [&calls, name](const MessageView& message, const Endpoint& /*from*/) {
            calls.push_back({.m_handler = name,
                             .m_address = std::string(message.address()),
                             .m_value = message.int32(0).value_or(-1)});
        };
    };
    router.add("/crank/*", recorder("crank"));
    router.add("/crank/calibrate", recorder("calibrate"));
    router.add("/status", recorder("status"));

    EXPECT_TRUE(router.dispatch(message("/crank/calibrate", 1), Endpoint{}));
    ASSERT_EQ(calls.size(), 2u);
    EXPECT_EQ(calls[0].m_handler, "crank");
    EXPECT_EQ(calls[1].m_handler, "calibrate");
    EXPECT_EQ(calls[1].m_value, 1);

    calls.clear();
    EXPECT_TRUE(router.dispatch(message("/nothing", 2), Endpoint{}));
    EXPECT_TRUE(calls.empty());
}

TEST(OscRouter, PassesTheSender) {
    Router router;
    Endpoint seen;
    router.add("/x", [&](const MessageView& /*message*/, const Endpoint& from) { seen = from; });
    const Endpoint from = Endpoint::ipv4(10, 0, 0, 7, 4321);
    router.dispatch(message("/x", 0), from);
    EXPECT_EQ(seen, from);
}

TEST(OscRouter, DispatchesEveryMessageOfABundle) {
    Router router;
    std::vector<int32_t> values;
    router.add("/v", [&](const MessageView& message, const Endpoint& /*from*/) {
        values.push_back(*message.int32(0));
    });
    const Bytes packet = bundle({message("/v", 1), bundle({message("/v", 2)}), message("/w", 3)});
    EXPECT_TRUE(router.dispatch(packet, Endpoint{}));
    EXPECT_EQ(values, (std::vector<int32_t>{1, 2}));
}

TEST(OscRouter, DispatchesNothingOfAMalformedPacket) {
    Router router;
    int calls = 0;
    router.add("//*", [&](const MessageView& /*message*/, const Endpoint& /*from*/) { ++calls; });
    Bytes broken = message("/v", 2);
    broken.pop_back();
    EXPECT_FALSE(router.dispatch(bundle({message("/v", 1), broken}), Endpoint{}));
    EXPECT_FALSE(router.dispatch(Bytes{}, Endpoint{}));
    EXPECT_EQ(calls, 0);
}

TEST(OscRouter, DispatchesAParsedMessage) {
    Router router;
    int calls = 0;
    router.add("/one", [&](const MessageView& /*message*/, const Endpoint& /*from*/) { ++calls; });
    const Bytes bytes = message("/one", 1);
    const auto view = MessageView::parse(bytes);
    ASSERT_TRUE(view.has_value());
    router.dispatch(*view, Endpoint{});
    EXPECT_EQ(calls, 1);
}

TEST(OscRouter, CountsTheMatchingHandlers) {
    Router router;
    const auto ignore = [](const MessageView& /*message*/, const Endpoint& /*from*/) {};
    router.add("/param//*", ignore);
    router.add("/param/save", ignore);
    EXPECT_EQ(router.match_count("/param/save"), 2u);
    EXPECT_EQ(router.match_count("/param/crank/normal_rpm"), 1u);
    EXPECT_EQ(router.match_count("/status"), 0u);
}
