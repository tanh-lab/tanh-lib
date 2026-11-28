// The UDP transport over the loopback interface. Plain bytes, no OSC: the transport is
// built with or without TANH_NET_OSC.

#include <gtest/gtest.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/Udp.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "Inbox.h"

using namespace thl::net;

namespace {

using net_test::Bytes;
using net_test::Inbox;

/// A datagram: @p text and then @p value as one byte.
Bytes message(std::string_view text, uint8_t value) {
    Bytes bytes;
    for (const char c : text) { bytes.push_back(static_cast<std::byte>(c)); }
    bytes.push_back(static_cast<std::byte>(value));
    return bytes;
}

/// The text of a datagram made by message().
std::string text_of(const Bytes& bytes) {
    std::string text;
    for (size_t i = 0; i + 1 < bytes.size(); ++i) { text.push_back(static_cast<char>(bytes[i])); }
    return text;
}

}  // namespace

TEST(NetUdp, DeliversAMessageWithTheSendersEndpoint) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    UdpReceiver receiver(0, "127.0.0.1");
    ASSERT_NE(receiver.port(), 0);
    receiver.start(inbox.handler());
    EXPECT_TRUE(receiver.is_running());

    UdpSender sender;
    const Bytes sent = message("/hello", 42);
    ASSERT_TRUE(sender.send(Endpoint::ipv4(127, 0, 0, 1, receiver.port()), sent));

    const auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_EQ(received->first, sent);
    const Endpoint& from = received->second;
    EXPECT_FALSE(from.m_ipv6);
    EXPECT_EQ(from, Endpoint::ipv4(127, 0, 0, 1, from.m_port));
    EXPECT_NE(from.m_port, 0);
    EXPECT_NE(from.m_port, receiver.port());

    EXPECT_EQ(text_of(received->first), "/hello");
    EXPECT_EQ(received->first.back(), std::byte{42});

    // One sender, one port: a second datagram comes from the same endpoint.
    ASSERT_TRUE(sender.send(Endpoint::ipv4(127, 0, 0, 1, receiver.port()), sent));
    const auto again = inbox.pop();
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(again->second, from);
}

TEST(NetUdp, KeepsReceivingAfterAHandlerThrew) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    bool thrown = false;
    UdpReceiver receiver(0, "127.0.0.1");
    receiver.start([&](std::span<const std::byte> packet, const Endpoint& from) {
        if (!thrown) {
            thrown = true;
            throw std::runtime_error("handler failure (expected by the test)");
        }
        inbox.push(packet, from);
    });
    UdpSender sender;
    const Endpoint to = Endpoint::ipv4(127, 0, 0, 1, receiver.port());
    ASSERT_TRUE(sender.send(to, message("/first", 1)));
    ASSERT_TRUE(sender.send(to, message("/second", 2)));
    const auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_EQ(text_of(received->first), "/second");
}

TEST(NetUdp, StopsAndStartsAgain) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    UdpReceiver receiver(0, "127.0.0.1");
    receiver.stop();  // not running: nothing to do
    receiver.start(inbox.handler());
    EXPECT_THROW(receiver.start(inbox.handler()), std::logic_error);
    receiver.stop();
    EXPECT_FALSE(receiver.is_running());

    // A datagram sent while stopped waits in the socket.
    UdpSender sender;
    ASSERT_TRUE(sender.send(Endpoint::ipv4(127, 0, 0, 1, receiver.port()), message("/later", 3)));
    receiver.start(inbox.handler());
    const auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_EQ(text_of(received->first), "/later");
}

TEST(NetUdp, RefusesAPortInUseAndBadAddresses) {
    const UdpReceiver first(0, "127.0.0.1");
    EXPECT_THROW(UdpReceiver(first.port(), "127.0.0.1"), std::system_error);
    EXPECT_THROW(UdpReceiver(0, "not an address"), std::system_error);
    EXPECT_THROW(UdpReceiver(0, "localhost"), std::system_error);  // numeric only
}

TEST(NetUdp, DeliversOverIpv6Loopback) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    std::optional<UdpReceiver> receiver;
    try {
        receiver.emplace(0, "::1");
    } catch (const std::system_error& e) { GTEST_SKIP() << "no IPv6 loopback here: " << e.what(); }
    receiver->start(inbox.handler());
    UdpSender sender;
    const auto to = resolve_endpoint("::1", receiver->port());
    ASSERT_TRUE(to.has_value());
    ASSERT_TRUE(to->m_ipv6);
    ASSERT_TRUE(sender.send(*to, message("/six", 6)));
    const auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_TRUE(received->second.m_ipv6);
    EXPECT_EQ(received->second.m_address, to->m_address);
}

TEST(NetUdp, ReceivesIpv4OnADualStackSocket) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    std::optional<UdpReceiver> receiver;
    try {
        receiver.emplace(0, "::");
    } catch (const std::system_error& e) { GTEST_SKIP() << "no IPv6 here: " << e.what(); }
    receiver->start(inbox.handler());
    UdpSender sender;
    if (!sender.send(Endpoint::ipv4(127, 0, 0, 1, receiver->port()), message("/four", 4))) {
        GTEST_SKIP() << "this system keeps IPv6 sockets IPv6 only";
    }
    const auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    // The IPv4-mapped address comes back as IPv4.
    EXPECT_EQ(received->second, Endpoint::ipv4(127, 0, 0, 1, received->second.m_port));
}

TEST(NetUdp, ResolvesAndPrintsEndpoints) {
    EXPECT_EQ(resolve_endpoint("127.0.0.1", 9000), Endpoint::ipv4(127, 0, 0, 1, 9000));
    EXPECT_EQ(resolve_endpoint("10.1.2.3", 1), Endpoint::ipv4(10, 1, 2, 3, 1));
    EXPECT_FALSE(resolve_endpoint("", 9000).has_value());

    const auto ipv6 = resolve_endpoint("::1", 9000);
    ASSERT_TRUE(ipv6.has_value());
    EXPECT_TRUE(ipv6->m_ipv6);
    EXPECT_EQ(ipv6->m_address[15], 1);

    EXPECT_EQ(to_string(Endpoint::ipv4(192, 168, 0, 10, 9000)), "192.168.0.10:9000");
    EXPECT_EQ(to_string(*ipv6), "[::1]:9000");
}

TEST(NetUdp, ResolvesAHostName) {
    // "localhost" goes through the system resolver (getaddrinfo), not the numeric parser.
    const auto endpoint = resolve_endpoint("localhost", 9000);
    ASSERT_TRUE(endpoint.has_value());
    EXPECT_EQ(endpoint->m_port, 9000);
    if (endpoint->m_ipv6) {
        EXPECT_EQ(to_string(*endpoint), "[::1]:9000");
    } else {
        EXPECT_EQ(endpoint->m_address[0], 127);  // 127.0.0.0/8; IPv4 is preferred
    }
}

TEST(NetUdp, StopsPromptlyWithoutTraffic) {
    Inbox inbox;
    UdpReceiver receiver(0, "127.0.0.1");
    receiver.start(inbox.handler());
    std::this_thread::sleep_for(std::chrono::milliseconds(2 * UdpReceiver::k_poll_interval_ms));

    const auto before = std::chrono::steady_clock::now();
    receiver.stop();
    const auto took = std::chrono::steady_clock::now() - before;
    EXPECT_FALSE(receiver.is_running());
    // About one poll interval, with room for a loaded machine.
    EXPECT_LT(took, std::chrono::milliseconds(20 * UdpReceiver::k_poll_interval_ms));
}
