#pragma once

#include <tanh/core/AbiNamespace.h>

#include <array>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::net {

/// A UDP endpoint: an IPv4 or IPv6 address and a port.
///
/// A plain value, comparable, with no socket behind it; `resolve_endpoint()` and `to_string()`
/// (Udp.h) convert from and to text. An IPv4-mapped IPv6 address (`::ffff:a.b.c.d`) arriving
/// on a socket is stored as the IPv4 address. The scope of a link-local IPv6 address is not
/// kept.
struct Endpoint {
    /// IPv4: the first four bytes, in the order they are written (127, 0, 0, 1), the rest
    /// zero. IPv6: all sixteen, in network order.
    std::array<uint8_t, 16> m_address{};
    /// In host byte order.
    uint16_t m_port{0};
    bool m_ipv6{false};

    /// The IPv4 endpoint a.b.c.d:port.
    static constexpr Endpoint ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
        Endpoint endpoint;
        endpoint.m_address[0] = a;
        endpoint.m_address[1] = b;
        endpoint.m_address[2] = c;
        endpoint.m_address[3] = d;
        endpoint.m_port = port;
        return endpoint;
    }

    friend constexpr bool operator==(const Endpoint&, const Endpoint&) = default;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::net
