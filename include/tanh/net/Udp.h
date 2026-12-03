#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/net/Endpoint.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace thl::inline THL_ABI_NAMESPACE::net {

/// The endpoint of @p host, a numeric IPv4 or IPv6 address ("127.0.0.1", "::1") or a host
/// name, and @p port. A name is resolved through the system resolver and may block; IPv4 is
/// preferred when a name has both. nullopt when @p host is empty or cannot be resolved.
TANH_API std::optional<Endpoint> resolve_endpoint(std::string_view host, uint16_t port);

/// "a.b.c.d:port" for IPv4, "[address]:port" for IPv6.
TANH_API std::string to_string(const Endpoint& endpoint);

/// Sends UDP datagrams: what a protocol that answers needs from a socket (StateOscBridge).
///
/// UdpReceiver sends from the port it listens on, UdpSender from an ephemeral port of its
/// own. Implementations are thread-safe and do not allocate; a send is a system call, so not
/// for the audio thread.
class TANH_API DatagramSender {
public:
    virtual ~DatagramSender() = default;

    /// Sends @p packet as one datagram to @p to. Returns false when it was not sent whole;
    /// UDP gives no word on delivery.
    virtual bool send(const Endpoint& to, std::span<const std::byte> packet) noexcept = 0;
};

/// Receives UDP datagrams on one port, on a thread of its own, and sends from that port.
///
/// The socket is bound in the constructor, so port() is known before start(). start() runs
/// the handler for every datagram on the receiver thread with a view of a fixed buffer of
/// k_buffer_size bytes (no allocation per datagram), which is valid until the handler
/// returns. An exception from the handler is logged and the receiver goes on. stop() returns
/// within about k_poll_interval_ms. POSIX sockets on Linux, macOS, iOS and Android, Winsock
/// on Windows; not built for Emscripten.
///
/// send() answers from the same socket, so a reply comes from the address and port the
/// request went to. A client behind a stateful firewall or a NAT lets only such a reply
/// through: its connection tracking matches the reply to the request by both endpoints, and
/// drops a datagram from another port (a UdpSender's) as a new incoming one.
///
/// ```cpp
/// thl::net::UdpReceiver receiver(9000);  // all interfaces
/// receiver.start([&](std::span<const std::byte> packet, const thl::net::Endpoint& from) {
///     router.dispatch(packet, from);  // handlers answer with receiver.send(from, reply)
/// });
/// ```
class TANH_API UdpReceiver : public DatagramSender {
public:
    using Handler = std::function<void(std::span<const std::byte> packet, const Endpoint& from)>;

    /// The largest datagram received whole; a larger one is dropped.
    static constexpr size_t k_buffer_size = 65536;
    /// How often the receiver thread looks at its stop flag while no datagram arrives.
    static constexpr int k_poll_interval_ms = 50;
    /// How long send() waits for room when the socket's send buffer is full.
    static constexpr int k_send_timeout_ms = 50;

    /// Opens a socket bound to @p bind_address : @p port. @p port 0 binds any free port (see
    /// port()). @p bind_address is a numeric address: "0.0.0.0" is every IPv4 interface,
    /// "::" every interface, IPv4 included where the system allows it, "127.0.0.1" the
    /// loopback only.
    ///
    /// @throws std::system_error when the address is invalid or the socket cannot be bound
    ///         (the port is in use, no permission).
    explicit UdpReceiver(uint16_t port, const std::string& bind_address = "0.0.0.0");
    ~UdpReceiver() override;  ///< stop(), then closes the socket.

    UdpReceiver(const UdpReceiver&) = delete;
    UdpReceiver& operator=(const UdpReceiver&) = delete;
    UdpReceiver(UdpReceiver&&) = delete;
    UdpReceiver& operator=(UdpReceiver&&) = delete;

    /// Starts the receiver thread with @p handler. A receiver that was stopped can be started
    /// again.
    /// @throws std::logic_error when it is running already
    /// @throws std::system_error when the thread cannot be started
    void start(Handler handler);

    /// Stops the receiver thread and waits for it; datagrams that arrive meanwhile stay in the
    /// socket for the next start(). Safe when not running. Not from the handler.
    void stop();

    [[nodiscard]] bool is_running() const noexcept;

    /// The bound port (the one the system chose when the constructor was given 0).
    [[nodiscard]] uint16_t port() const noexcept;

    /// Sends @p packet as one datagram to @p to from the bound address and port. Returns false
    /// when it was not sent whole: an endpoint of the other family (an IPv6 one from an IPv4
    /// socket; an IPv4 one from an IPv6 socket that does not take IPv4, which a "::" socket
    /// does where the system allows it), no route, a datagram too large, or a send buffer
    /// still full after k_send_timeout_ms. UDP gives no word on delivery.
    ///
    /// Thread-safe, whether the receiver thread runs or not: a reply from a handler and a
    /// notification from another thread may go out at the same time. Does not allocate; a
    /// system call, so not for the audio thread.
    bool send(const Endpoint& to, std::span<const std::byte> packet) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/// Sends UDP datagrams to any endpoint, IPv4 or IPv6, from an ephemeral port.
///
/// send() is thread-safe: a reply from the receiver thread and a notification from another
/// thread may go out at the same time. It does not allocate; it is a system call, so not for
/// the audio thread. To answer requests, prefer the UdpReceiver they came to: a reply from a
/// UdpSender comes from another port, which a client's stateful firewall or NAT drops.
class TANH_API UdpSender : public DatagramSender {
public:
    /// Opens one IPv4 and one IPv6 socket (IPv4 with broadcast allowed).
    /// @throws std::system_error when neither can be opened
    UdpSender();
    ~UdpSender() override;

    UdpSender(const UdpSender&) = delete;
    UdpSender& operator=(const UdpSender&) = delete;
    UdpSender(UdpSender&&) = delete;
    UdpSender& operator=(UdpSender&&) = delete;

    /// Sends @p packet as one datagram to @p to. Returns false when it was not sent whole (no
    /// socket of that family, no route, a datagram too large); UDP gives no word on delivery.
    bool send(const Endpoint& to, std::span<const std::byte> packet) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::net
