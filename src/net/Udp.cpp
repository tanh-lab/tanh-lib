#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Logger.h>
#include <tanh/core/threading/Thread.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/Udp.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "SendRetry.h"

#if defined(THL_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace thl::inline THL_ABI_NAMESPACE::net {

namespace {

constexpr const char* k_group = "thl.net";

// ── The platform's sockets ──────────────────────────────────────────────────
//
// Everything that differs between Winsock and POSIX sockets is here; the rest of the file
// calls these.

#if defined(THL_PLATFORM_WINDOWS)
using NativeSocket = SOCKET;
const NativeSocket k_invalid_socket = INVALID_SOCKET;
using AddressLength = int;

int last_error() noexcept {
    return WSAGetLastError();
}
const std::error_category& error_category() noexcept {
    return std::system_category();
}
void close_socket(NativeSocket socket) noexcept {
    closesocket(socket);
}
bool is_interrupted(int error) noexcept {
    return error == WSAEINTR;
}
bool would_block(int error) noexcept {
    return error == WSAEWOULDBLOCK;
}
bool is_transient(int error) noexcept {
    // Would block: nothing to read after all; WSAECONNRESET: an ICMP "port unreachable" for
    // an earlier datagram; WSAEMSGSIZE: a datagram larger than the buffer, dropped.
    return is_interrupted(error) || would_block(error) || error == WSAECONNRESET ||
           error == WSAEMSGSIZE;
}

/// Winsock is initialised per user (reference-counted by the system).
class Network {
public:
    Network() noexcept {
        WSADATA data{};
        m_error = WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~Network() {
        if (m_error == 0) { WSACleanup(); }
    }
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
    Network(Network&&) = delete;
    Network& operator=(Network&&) = delete;
    [[nodiscard]] int error() const noexcept { return m_error; }

private:
    int m_error = 0;
};

#if defined(SIO_UDP_CONNRESET)
constexpr DWORD k_sio_udp_connreset = SIO_UDP_CONNRESET;
#else
constexpr DWORD k_sio_udp_connreset = _WSAIOW(IOC_VENDOR, 12);  // as mstcpip.h defines it
#endif

NativeSocket open_socket(int family) noexcept {
    const NativeSocket socket = ::socket(family, SOCK_DGRAM, IPPROTO_UDP);
    if (socket != k_invalid_socket) {
        // Windows turns an ICMP "port unreachable" for an earlier datagram (a reply to a client
        // that has gone, a notification to a subscriber that quit) into WSAECONNRESET on the
        // socket's next receive or send. Off, as an unconnected POSIX socket behaves.
        BOOL report = FALSE;
        DWORD returned = 0;
        ::WSAIoctl(socket,
                   k_sio_udp_connreset,
                   &report,
                   static_cast<DWORD>(sizeof(report)),
                   nullptr,
                   0,
                   &returned,
                   nullptr,
                   nullptr);
    }
    return socket;
}

bool set_non_blocking(NativeSocket socket) noexcept {
    u_long enabled = 1;
    return ::ioctlsocket(socket, FIONBIO, &enabled) == 0;
}

bool set_option(NativeSocket socket, int level, int name, int value) noexcept {
    return ::setsockopt(socket,
                        level,
                        name,
                        reinterpret_cast<const char*>(&value),
                        static_cast<AddressLength>(sizeof(value))) == 0;
}

/// Waits until @p socket has a datagram or @p timeout_ms has passed.
bool wait_readable(NativeSocket socket, int timeout_ms) noexcept {
    WSAPOLLFD descriptor{};
    descriptor.fd = socket;
    descriptor.events = POLLRDNORM;
    return WSAPoll(&descriptor, 1, timeout_ms) > 0;
}

/// Waits until @p socket can send or @p timeout_ms has passed.
bool wait_writable(NativeSocket socket, int timeout_ms) noexcept {
    WSAPOLLFD descriptor{};
    descriptor.fd = socket;
    descriptor.events = POLLWRNORM;
    return WSAPoll(&descriptor, 1, timeout_ms) > 0;
}

/// One datagram into @p buffer: its size, or -1 (see last_error()).
std::ptrdiff_t receive_from(NativeSocket socket,
                            std::span<std::byte> buffer,
                            sockaddr_storage& from) noexcept {
    auto from_length = static_cast<AddressLength>(sizeof(from));
    return ::recvfrom(socket,
                      reinterpret_cast<char*>(buffer.data()),
                      buffer.size() > static_cast<size_t>(INT32_MAX)
                          ? INT32_MAX
                          : static_cast<int>(buffer.size()),
                      0,
                      reinterpret_cast<sockaddr*>(&from),
                      &from_length);
}

/// Sends @p packet to @p to: the bytes sent, or -1 (see last_error()).
std::ptrdiff_t send_to(NativeSocket socket,
                       std::span<const std::byte> packet,
                       const sockaddr_storage& to,
                       AddressLength length) noexcept {
    if (packet.size() > static_cast<size_t>(INT32_MAX)) {
        // Set, so a caller does not read a stale error (a WSAEINTR would make it retry).
        WSASetLastError(WSAEMSGSIZE);
        return -1;
    }
    return ::sendto(socket,
                    reinterpret_cast<const char*>(packet.data()),
                    static_cast<int>(packet.size()),
                    0,
                    reinterpret_cast<const sockaddr*>(&to),
                    length);
}
#else
using NativeSocket = int;
constexpr NativeSocket k_invalid_socket = -1;
using AddressLength = socklen_t;

int last_error() noexcept {
    return errno;
}
const std::error_category& error_category() noexcept {
    return std::generic_category();
}
void close_socket(NativeSocket socket) noexcept {
    ::close(socket);
}
bool is_interrupted(int error) noexcept {
    return error == EINTR;
}
bool would_block(int error) noexcept {
#if EWOULDBLOCK != EAGAIN
    if (error == EWOULDBLOCK) { return true; }
#endif
    return error == EAGAIN;
}
bool is_transient(int error) noexcept {
    // Would block: nothing to read after all (poll() may report a datagram the kernel then
    // drops, one with a bad checksum); ECONNREFUSED: an ICMP "port unreachable" for an earlier
    // datagram.
    return is_interrupted(error) || would_block(error) || error == ECONNREFUSED;
}

/// POSIX sockets need no initialisation.
class Network {
public:
    [[nodiscard]] int error() const noexcept { return 0; }
};

NativeSocket open_socket(int family) noexcept {
    const NativeSocket socket = ::socket(family, SOCK_DGRAM, IPPROTO_UDP);
    // Not inherited by child processes.
    if (socket != k_invalid_socket) { ::fcntl(socket, F_SETFD, FD_CLOEXEC); }
    return socket;
}

bool set_non_blocking(NativeSocket socket) noexcept {
    const int flags = ::fcntl(socket, F_GETFL);
    return flags >= 0 && ::fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool set_option(NativeSocket socket, int level, int name, int value) noexcept {
    return ::setsockopt(socket, level, name, &value, static_cast<AddressLength>(sizeof(value))) ==
           0;
}

/// Waits until @p socket has a datagram or @p timeout_ms has passed.
bool wait_readable(NativeSocket socket, int timeout_ms) noexcept {
    pollfd descriptor{};
    descriptor.fd = socket;
    descriptor.events = POLLIN;
    return ::poll(&descriptor, 1, timeout_ms) > 0;
}

/// Waits until @p socket can send or @p timeout_ms has passed.
bool wait_writable(NativeSocket socket, int timeout_ms) noexcept {
    pollfd descriptor{};
    descriptor.fd = socket;
    descriptor.events = POLLOUT;
    return ::poll(&descriptor, 1, timeout_ms) > 0;
}

/// One datagram into @p buffer: its size, or -1 (see last_error()).
std::ptrdiff_t receive_from(NativeSocket socket,
                            std::span<std::byte> buffer,
                            sockaddr_storage& from) noexcept {
    auto from_length = static_cast<AddressLength>(sizeof(from));
    return ::recvfrom(socket,
                      buffer.data(),
                      buffer.size(),
                      0,
                      reinterpret_cast<sockaddr*>(&from),
                      &from_length);
}

/// Sends @p packet to @p to: the bytes sent, or -1.
std::ptrdiff_t send_to(NativeSocket socket,
                       std::span<const std::byte> packet,
                       const sockaddr_storage& to,
                       AddressLength length) noexcept {
    return ::sendto(socket,
                    packet.data(),
                    packet.size(),
                    0,
                    reinterpret_cast<const sockaddr*>(&to),
                    length);
}
#endif

// ── Endpoints ───────────────────────────────────────────────────────────────

constexpr std::array<uint8_t, 12> k_ipv4_mapped_prefix{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};

Endpoint endpoint_from(const sockaddr_storage& storage) noexcept {
    Endpoint endpoint;
    if (storage.ss_family == AF_INET) {
        sockaddr_in address{};
        std::memcpy(&address, &storage, sizeof(address));
        std::memcpy(endpoint.m_address.data(), &address.sin_addr, 4);
        endpoint.m_port = ntohs(address.sin_port);
    } else if (storage.ss_family == AF_INET6) {
        sockaddr_in6 address{};
        std::memcpy(&address, &storage, sizeof(address));
        std::array<uint8_t, 16> bytes{};
        std::memcpy(bytes.data(), &address.sin6_addr, bytes.size());
        if (std::memcmp(bytes.data(), k_ipv4_mapped_prefix.data(), k_ipv4_mapped_prefix.size()) ==
            0) {
            std::memcpy(endpoint.m_address.data(), bytes.data() + k_ipv4_mapped_prefix.size(), 4);
        } else {
            endpoint.m_address = bytes;
            endpoint.m_ipv6 = true;
        }
        endpoint.m_port = ntohs(address.sin6_port);
    }
    return endpoint;
}

/// @p endpoint as a socket address; returns its length.
AddressLength to_socket_address(const Endpoint& endpoint, sockaddr_storage& storage) noexcept {
    storage = {};
    if (endpoint.m_ipv6) {
        sockaddr_in6 address{};
        address.sin6_family = AF_INET6;
        address.sin6_port = htons(endpoint.m_port);
        std::memcpy(&address.sin6_addr, endpoint.m_address.data(), 16);
        std::memcpy(&storage, &address, sizeof(address));
        return static_cast<AddressLength>(sizeof(address));
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint.m_port);
    std::memcpy(&address.sin_addr, endpoint.m_address.data(), 4);
    std::memcpy(&storage, &address, sizeof(address));
    return static_cast<AddressLength>(sizeof(address));
}

/// The IPv4 @p endpoint at its IPv4-mapped IPv6 address (`::ffff:a.b.c.d`), the form in which
/// a dual-stack socket reaches IPv4 (and in which IPv4 datagrams arrive on it); returns its
/// length.
AddressLength to_ipv4_mapped_address(const Endpoint& endpoint, sockaddr_storage& storage) noexcept {
    Endpoint mapped;
    std::memcpy(mapped.m_address.data(), k_ipv4_mapped_prefix.data(), k_ipv4_mapped_prefix.size());
    std::memcpy(mapped.m_address.data() + k_ipv4_mapped_prefix.size(),
                endpoint.m_address.data(),
                4);
    mapped.m_port = endpoint.m_port;
    mapped.m_ipv6 = true;
    return to_socket_address(mapped, storage);
}

/// Sends @p packet whole to @p to on @p socket. A non-blocking socket (a UdpReceiver's)
/// reports a full send buffer instead of waiting: wait for room, in all up to
/// UdpReceiver::k_send_timeout_ms, rather than drop the datagram or wait for ever
/// (detail::send_with_retry(), which has the reason the wait is repeated). A send
/// interrupted by a signal is repeated; no test can raise one on a socket, so that branch is
/// tested on send_with_retry() alone.
bool send_whole(NativeSocket socket,
                std::span<const std::byte> packet,
                const sockaddr_storage& to,
                AddressLength length) noexcept {
    using detail::SendAttempt;
    return detail::send_with_retry(
        [&]() noexcept {
            const std::ptrdiff_t sent = send_to(socket, packet, to, length);
            if (sent >= 0) {
                return static_cast<size_t>(sent) == packet.size() ? SendAttempt::Sent
                                                                  : SendAttempt::Failed;
            }
            const int error = last_error();
            if (is_interrupted(error)) { return SendAttempt::Interrupted; }
            return would_block(error) ? SendAttempt::WouldBlock : SendAttempt::Failed;
        },
        [&](std::chrono::milliseconds left) noexcept {
            return wait_writable(socket, static_cast<int>(left.count()));
        },
        []() noexcept { return std::chrono::steady_clock::now(); },
        std::chrono::milliseconds(UdpReceiver::k_send_timeout_ms));
}

/// A numeric IPv4 or IPv6 address and @p port as a socket address; nullopt when @p text is
/// neither.
std::optional<std::pair<sockaddr_storage, AddressLength>> numeric_address(const std::string& text,
                                                                          uint16_t port) noexcept {
    Endpoint endpoint;
    endpoint.m_port = port;
    in_addr ipv4{};
    in6_addr ipv6{};
    if (::inet_pton(AF_INET, text.c_str(), &ipv4) == 1) {
        std::memcpy(endpoint.m_address.data(), &ipv4, 4);
    } else if (::inet_pton(AF_INET6, text.c_str(), &ipv6) == 1) {
        std::memcpy(endpoint.m_address.data(), &ipv6, 16);
        endpoint.m_ipv6 = true;
    } else {
        return std::nullopt;
    }
    sockaddr_storage storage{};
    const AddressLength length = to_socket_address(endpoint, storage);
    return std::pair{storage, length};
}

[[noreturn]] void throw_socket_error(int error, const std::string& what) {
    throw std::system_error(error, error_category(), what);
}

}  // namespace

std::optional<Endpoint> resolve_endpoint(std::string_view host, uint16_t port) {
    // Refused here, not left to the resolver: getaddrinfo() fails on "" on Linux and macOS,
    // but Winsock's returns every address registered on the local computer.
    if (host.empty()) { return std::nullopt; }

    const Network network{};
    if (network.error() != 0) { return std::nullopt; }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* results = nullptr;
    const std::string name(host);
    if (::getaddrinfo(name.c_str(), nullptr, &hints, &results) != 0 || results == nullptr) {
        return std::nullopt;
    }

    std::optional<Endpoint> found;
    for (const addrinfo* result = results; result != nullptr; result = result->ai_next) {
        if (result->ai_family != AF_INET && result->ai_family != AF_INET6) { continue; }
        if (static_cast<size_t>(result->ai_addrlen) > sizeof(sockaddr_storage)) { continue; }
        sockaddr_storage storage{};
        std::memcpy(&storage, result->ai_addr, static_cast<size_t>(result->ai_addrlen));
        Endpoint endpoint = endpoint_from(storage);
        endpoint.m_port = port;
        if (!endpoint.m_ipv6) {
            found = endpoint;
            break;
        }
        if (!found) { found = endpoint; }
    }
    ::freeaddrinfo(results);
    return found;
}

std::string to_string(const Endpoint& endpoint) {
    if (!endpoint.m_ipv6) {
        return std::to_string(endpoint.m_address[0]) + "." + std::to_string(endpoint.m_address[1]) +
               "." + std::to_string(endpoint.m_address[2]) + "." +
               std::to_string(endpoint.m_address[3]) + ":" + std::to_string(endpoint.m_port);
    }
    const Network network{};
    in6_addr address{};
    std::memcpy(&address, endpoint.m_address.data(), 16);
    std::array<char, INET6_ADDRSTRLEN> text{};
    if (::inet_ntop(AF_INET6, &address, text.data(), text.size()) == nullptr) {
        return "[?]:" + std::to_string(endpoint.m_port);
    }
    return "[" + std::string(text.data()) + "]:" + std::to_string(endpoint.m_port);
}

// ── UdpReceiver ─────────────────────────────────────────────────────────────

struct UdpReceiver::Impl {
    Network m_network;  // first: initialised before the socket, released after it
    NativeSocket m_socket = k_invalid_socket;
    int m_family = AF_UNSPEC;  // AF_INET or AF_INET6, as bound
    uint16_t m_port = 0;
    std::vector<std::byte> m_buffer;
    Handler m_handler;
    core::Thread m_thread;

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() {
        m_thread.request_stop();
        m_thread.join();
        if (m_socket != k_invalid_socket) { close_socket(m_socket); }
    }

    void run(const core::Thread& self) {
        while (!self.should_stop()) {
            if (!wait_readable(m_socket, k_poll_interval_ms)) { continue; }

            // Non-blocking: poll() can report a datagram that the kernel then drops, and a
            // blocking read would wait for the next one, holding up stop().
            sockaddr_storage from{};
            const std::ptrdiff_t received = receive_from(m_socket, m_buffer, from);
            if (received < 0) {
                const int error = last_error();
                if (!is_transient(error)) {
                    THL_LOG_WARNING(k_group,
                                    "receiving on port %u failed (error %d)",
                                    static_cast<unsigned>(m_port),
                                    error);
                    // Not in a tight loop should the error persist.
                    std::this_thread::sleep_for(std::chrono::milliseconds(k_poll_interval_ms));
                }
                continue;
            }

            try {
                m_handler(
                    std::span<const std::byte>(m_buffer.data(), static_cast<size_t>(received)),
                    endpoint_from(from));
            } catch (const std::exception& e) {
                THL_LOG_WARNING(k_group,
                                "a handler of port %u threw: %s",
                                static_cast<unsigned>(m_port),
                                e.what());
            } catch (...) {
                THL_LOG_WARNING(k_group,
                                "a handler of port %u threw a non-std exception",
                                static_cast<unsigned>(m_port));
            }
        }
    }
};

UdpReceiver::UdpReceiver(uint16_t port, const std::string& bind_address)
    : m_impl(std::make_unique<Impl>()) {
    if (m_impl->m_network.error() != 0) {
        throw_socket_error(m_impl->m_network.error(), "UdpReceiver: cannot initialise sockets");
    }
    const auto address = numeric_address(bind_address, port);
    if (!address) {
        throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                "UdpReceiver: not a numeric address: " + bind_address);
    }
    const auto& [storage, length] = *address;

    m_impl->m_family = static_cast<int>(storage.ss_family);
    m_impl->m_socket = open_socket(m_impl->m_family);
    if (m_impl->m_socket == k_invalid_socket) {
        throw_socket_error(last_error(), "UdpReceiver: cannot open a socket");
    }
    if (!set_non_blocking(m_impl->m_socket)) {
        throw_socket_error(last_error(), "UdpReceiver: cannot make the socket non-blocking");
    }
    if (m_impl->m_family == AF_INET6) {
        // "::" takes IPv4 as well where the system allows it (Windows defaults to IPv6 only).
        set_option(m_impl->m_socket, IPPROTO_IPV6, IPV6_V6ONLY, 0);
    }
    if (::bind(m_impl->m_socket, reinterpret_cast<const sockaddr*>(&storage), length) != 0) {
        throw_socket_error(last_error(),
                           "UdpReceiver: cannot bind " + bind_address + ":" + std::to_string(port));
    }

    sockaddr_storage bound{};
    auto bound_length = static_cast<AddressLength>(sizeof(bound));
    if (::getsockname(m_impl->m_socket, reinterpret_cast<sockaddr*>(&bound), &bound_length) != 0) {
        throw_socket_error(last_error(), "UdpReceiver: cannot read the bound port");
    }
    m_impl->m_port = endpoint_from(bound).m_port;
    m_impl->m_buffer.resize(k_buffer_size);
}

UdpReceiver::~UdpReceiver() = default;

void UdpReceiver::start(Handler handler) {
    if (m_impl->m_thread.joinable()) { throw std::logic_error("UdpReceiver: already running"); }
    m_impl->m_handler = std::move(handler);
    Impl* const impl = m_impl.get();
    const bool started = m_impl->m_thread.start(
        {.m_policy = {.m_priority = core::ThreadPriority::Normal}, .m_name = "thl.net.receive"},
        [impl](const core::Thread& self) { impl->run(self); });
    if (!started) {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                "UdpReceiver: cannot start the receiver thread");
    }
}

void UdpReceiver::stop() {
    m_impl->m_thread.request_stop();
    m_impl->m_thread.join();
}

bool UdpReceiver::is_running() const noexcept {
    return m_impl->m_thread.is_running();
}

uint16_t UdpReceiver::port() const noexcept {
    return m_impl->m_port;
}

bool UdpReceiver::send(const Endpoint& to, std::span<const std::byte> packet) noexcept {
    // The socket, its family and the port are fixed after the constructor, so this reads
    // nothing the receiver thread writes; the system serialises datagrams on one socket.
    sockaddr_storage storage{};
    AddressLength length = 0;
    if (m_impl->m_family == AF_INET6 && !to.m_ipv6) {
        // An IPv4 endpoint arrives on a dual-stack socket as IPv4-mapped (endpoint_from()
        // strips the mapping); it is reached the same way. A socket that is IPv6 only
        // refuses it.
        length = to_ipv4_mapped_address(to, storage);
    } else if (m_impl->m_family == AF_INET && to.m_ipv6) {
        return false;
    } else {
        length = to_socket_address(to, storage);
    }
    return send_whole(m_impl->m_socket, packet, storage, length);
}

// ── UdpSender ───────────────────────────────────────────────────────────────

struct UdpSender::Impl {
    Network m_network;  // first: initialised before the sockets, released after them
    NativeSocket m_ipv4 = k_invalid_socket;
    NativeSocket m_ipv6 = k_invalid_socket;

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() {
        if (m_ipv4 != k_invalid_socket) { close_socket(m_ipv4); }
        if (m_ipv6 != k_invalid_socket) { close_socket(m_ipv6); }
    }
};

UdpSender::UdpSender() : m_impl(std::make_unique<Impl>()) {
    if (m_impl->m_network.error() != 0) {
        throw_socket_error(m_impl->m_network.error(), "UdpSender: cannot initialise sockets");
    }
    m_impl->m_ipv4 = open_socket(AF_INET);
    const int ipv4_error = m_impl->m_ipv4 == k_invalid_socket ? last_error() : 0;
    if (m_impl->m_ipv4 != k_invalid_socket) {
        // NOLINTNEXTLINE(misc-include-cleaner) glibc defines these behind <sys/socket.h>
        set_option(m_impl->m_ipv4, SOL_SOCKET, SO_BROADCAST, 1);
    }
    m_impl->m_ipv6 = open_socket(AF_INET6);
    if (m_impl->m_ipv6 != k_invalid_socket) {
        set_option(m_impl->m_ipv6, IPPROTO_IPV6, IPV6_V6ONLY, 1);
    }
    if (m_impl->m_ipv4 == k_invalid_socket && m_impl->m_ipv6 == k_invalid_socket) {
        throw_socket_error(ipv4_error, "UdpSender: cannot open a socket");
    }
}

UdpSender::~UdpSender() = default;

bool UdpSender::send(const Endpoint& to, std::span<const std::byte> packet) noexcept {
    const NativeSocket socket = to.m_ipv6 ? m_impl->m_ipv6 : m_impl->m_ipv4;
    if (socket == k_invalid_socket) { return false; }
    sockaddr_storage storage{};
    const AddressLength length = to_socket_address(to, storage);
    return send_whole(socket, packet, storage, length);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net
