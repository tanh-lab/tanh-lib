#pragma once

// What a UdpReceiver got, in order, for tests that wait for datagrams.

#include <tanh/osc/Endpoint.h>
#include <tanh/osc/Udp.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace osc_test {

using Bytes = std::vector<std::byte>;

using thl::osc::Endpoint;
using thl::osc::UdpReceiver;

class Inbox {
public:
    /// How long pop() waits for a datagram that should come.
    static constexpr std::chrono::milliseconds k_timeout{5000};
    /// How long a test waits to be sure that no datagram comes.
    static constexpr std::chrono::milliseconds k_silence{150};

    void push(std::span<const std::byte> packet, const Endpoint& from) {
        {
            const std::scoped_lock lock(m_mutex);
            m_packets.emplace_back(Bytes(packet.begin(), packet.end()), from);
        }
        m_arrived.notify_all();
    }

    /// The next datagram, or nullopt when none arrived within @p timeout.
    std::optional<std::pair<Bytes, Endpoint>> pop(std::chrono::milliseconds timeout = k_timeout) {
        std::unique_lock lock(m_mutex);
        if (!m_arrived.wait_for(lock, timeout, [this] { return !m_packets.empty(); })) {
            return std::nullopt;
        }
        auto packet = std::move(m_packets.front());
        m_packets.pop_front();
        return packet;
    }

    /// Whether nothing (more) arrives within k_silence.
    bool stays_empty() { return !pop(k_silence).has_value(); }

    UdpReceiver::Handler handler() {
        return
            [this](std::span<const std::byte> packet, const Endpoint& from) { push(packet, from); };
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_arrived;
    std::deque<std::pair<Bytes, Endpoint>> m_packets;
};

}  // namespace osc_test
