// The UDP transport over the loopback interface. Plain bytes, no OSC: the transport is
// built with or without TANH_NET_OSC.

#include <gtest/gtest.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/Udp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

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

TEST(NetUdp, RepliesFromTheListeningPort) {
    Inbox requests;  // first: outlive the receivers that write into them
    Inbox replies;
    std::atomic<int> failed_replies{0};
    UdpReceiver server(0, "127.0.0.1");
    UdpReceiver client(0, "127.0.0.1");
    // Answers every request from its own socket, on its receiver thread.
    server.start([&](std::span<const std::byte> packet, const Endpoint& from) {
        requests.push(packet, from);
        if (!server.send(from, message("/reply", 1))) { failed_replies.fetch_add(1); }
    });
    client.start(replies.handler());

    const Endpoint server_endpoint = Endpoint::ipv4(127, 0, 0, 1, server.port());
    ASSERT_TRUE(client.send(server_endpoint, message("/request", 1)));

    const auto request = requests.pop();
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(text_of(request->first), "/request");
    // The client sent from the port it listens on as well.
    EXPECT_EQ(request->second, Endpoint::ipv4(127, 0, 0, 1, client.port()));

    const auto reply = replies.pop();
    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(text_of(reply->first), "/reply");
    // The endpoint the request went to: what a client's stateful firewall or NAT matches.
    EXPECT_EQ(reply->second, server_endpoint);
    EXPECT_EQ(failed_replies.load(), 0);
}

TEST(NetUdp, SendsFromItsPortWhetherItsThreadRunsOrNot) {
    Inbox inbox;  // first: outlives the receiver that writes into it
    UdpReceiver client(0, "127.0.0.1");
    client.start(inbox.handler());
    const Endpoint to = Endpoint::ipv4(127, 0, 0, 1, client.port());

    UdpReceiver server(0, "127.0.0.1");
    const Endpoint from = Endpoint::ipv4(127, 0, 0, 1, server.port());
    ASSERT_TRUE(server.send(to, message("/never-started", 1)));
    auto received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_EQ(text_of(received->first), "/never-started");
    EXPECT_EQ(received->second, from);

    server.start([](std::span<const std::byte>, const Endpoint&) {});
    server.stop();
    ASSERT_TRUE(server.send(to, message("/stopped", 2)));
    received = inbox.pop();
    ASSERT_TRUE(received.has_value());
    EXPECT_EQ(text_of(received->first), "/stopped");
    EXPECT_EQ(received->second, from);
}

TEST(NetUdp, SendsFromSeveralThreadsWhileItsThreadReceivesAndReplies) {
    constexpr int k_threads = 4;
    constexpr int k_per_thread = 25;
    Inbox inbox;  // first: outlives the receivers that write into it
    std::atomic<int> failed_sends{0};
    UdpReceiver server(0, "127.0.0.1");
    UdpReceiver client(0, "127.0.0.1");
    // The receiver thread echoes every request on the socket the other threads send on.
    server.start([&](std::span<const std::byte> packet, const Endpoint& from) {
        if (!server.send(from, packet)) { failed_sends.fetch_add(1); }
    });
    client.start(inbox.handler());
    const Endpoint to_client = Endpoint::ipv4(127, 0, 0, 1, client.port());
    const Endpoint to_server = Endpoint::ipv4(127, 0, 0, 1, server.port());

    // One exchange before the threads: a Linux kernel with connection tracking (Android's)
    // can drop a datagram (sendto() fails with EPERM) or give it another source port when
    // several threads send the first datagrams between two sockets at once (issue #173).
    // That race is the kernel's, so it is kept out of a test of concurrent sends.
    ASSERT_TRUE(client.send(to_server, message("/warm-up", 0)));
    const auto warm_up = inbox.pop();
    ASSERT_TRUE(warm_up.has_value());
    ASSERT_EQ(text_of(warm_up->first), "/warm-up");

    std::vector<std::thread> senders;
    senders.reserve(k_threads);
    for (int t = 0; t < k_threads; ++t) {
        senders.emplace_back([&, t] {
            const std::string name = "/thread" + std::to_string(t);
            for (int i = 0; i < k_per_thread; ++i) {
                if (!server.send(to_client, message(name, static_cast<uint8_t>(i)))) {
                    failed_sends.fetch_add(1);
                }
                // Paced, so that a small receive buffer (Winsock's) has no reason to drop
                // anything: this tests concurrent sends, not UDP's capacity.
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    for (int i = 0; i < k_per_thread; ++i) {
        if (!client.send(to_server, message("/echo", static_cast<uint8_t>(i)))) {
            failed_sends.fetch_add(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (std::thread& sender : senders) { sender.join(); }
    EXPECT_EQ(failed_sends.load(), 0);

    // Every datagram once, whole, from the server's port.
    std::map<std::string, std::set<int>> received;
    for (int i = 0; i < (k_threads + 1) * k_per_thread; ++i) {
        const auto packet = inbox.pop();
        ASSERT_TRUE(packet.has_value()) << "after " << i << " datagrams";
        EXPECT_EQ(packet->second, to_server);
        const std::string name = text_of(packet->first);
        const int value = static_cast<int>(packet->first.back());
        EXPECT_TRUE(received[name].insert(value).second) << name << " " << value << " twice";
    }
    EXPECT_TRUE(inbox.stays_empty());
    EXPECT_EQ(received.size(), static_cast<size_t>(k_threads + 1));
    for (const auto& [name, values] : received) {
        EXPECT_EQ(values.size(), static_cast<size_t>(k_per_thread)) << name;
    }
}

TEST(NetUdp, RepliesToIpv4FromADualStackSocket) {
    Inbox requests;  // first: outlive the receivers that write into them
    Inbox replies;
    std::atomic<int> failed_replies{0};
    std::optional<UdpReceiver> dual_stack;
    try {
        dual_stack.emplace(0, "::");
    } catch (const std::system_error& e) { GTEST_SKIP() << "no IPv6 here: " << e.what(); }
    // The handler holds the receiver, not the optional, whose flag its destruction clears
    // before the receiver stops its thread.
    UdpReceiver& server = *dual_stack;
    server.start([&](std::span<const std::byte> packet, const Endpoint& from) {
        requests.push(packet, from);
        // An IPv4 client arrives as IPv4 (unmapped) and is answered at the mapped address.
        if (from.m_ipv6 || !server.send(from, message("/reply", 4))) {
            failed_replies.fetch_add(1);
        }
    });
    UdpReceiver client(0, "127.0.0.1");
    client.start(replies.handler());
    const Endpoint server_endpoint = Endpoint::ipv4(127, 0, 0, 1, server.port());
    ASSERT_TRUE(client.send(server_endpoint, message("/request", 4)));
    // A socket that is IPv6 only never sees the IPv4 request: the one case to skip. A request
    // that arrived must be answered.
    const auto request = requests.pop();
    if (!request) { GTEST_SKIP() << "this system keeps IPv6 sockets IPv6 only"; }
    EXPECT_EQ(request->second, Endpoint::ipv4(127, 0, 0, 1, client.port()));
    const auto reply = replies.pop();
    ASSERT_TRUE(reply.has_value()) << "the request arrived, the reply did not";
    EXPECT_EQ(text_of(reply->first), "/reply");
    EXPECT_EQ(reply->second, server_endpoint);
    EXPECT_EQ(failed_replies.load(), 0);
}

TEST(NetUdp, AnIpv4ReceiverCannotSendToIpv6) {
    UdpReceiver receiver(0, "127.0.0.1");
    const auto ipv6 = resolve_endpoint("::1", 9);
    ASSERT_TRUE(ipv6.has_value());
    ASSERT_TRUE(ipv6->m_ipv6);
    EXPECT_FALSE(receiver.send(*ipv6, message("/six", 6)));
}

// The wait for room in a full send buffer (send_whole() in src/net/Udp.cpp) is not forced
// here: Linux loopback delivers or drops each datagram within sendto(), so the send buffer
// never stays full and no burst makes a send block deterministically. This only checks the
// bound the wait keeps: every send() of a burst at a peer that never reads comes back within
// k_send_timeout_ms (with room for a loaded machine), true or false. The retry after EINTR is
// not tested either: no test can deliver a signal at that moment.
TEST(NetUdp, ABurstAtAPeerThatDoesNotReadNeverBlocksForLong) {
    UdpReceiver deaf(0, "127.0.0.1");  // bound and never started: nothing reads its socket
    UdpReceiver server(0, "127.0.0.1");
    const Endpoint to = Endpoint::ipv4(127, 0, 0, 1, deaf.port());
    const Bytes datagram(8 * 1024, std::byte{0x5A});  // under macOS's 9216-byte UDP maximum
    auto slowest = std::chrono::steady_clock::duration::zero();
    int sent = 0;
    for (int i = 0; i < 128; ++i) {
        const auto before = std::chrono::steady_clock::now();
        if (server.send(to, datagram)) { ++sent; }
        slowest = std::max(slowest, std::chrono::steady_clock::now() - before);
    }
    EXPECT_LT(slowest, std::chrono::milliseconds(20 * UdpReceiver::k_send_timeout_ms));
    EXPECT_GT(sent, 0);  // the first ones fit into the peer's receive buffer at least
}
