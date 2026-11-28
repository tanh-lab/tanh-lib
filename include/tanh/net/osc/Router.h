#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/osc/Message.h>

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

/// Hands the messages of OSC packets to the handlers whose address pattern matches.
///
/// The patterns are registered here and each incoming address is matched against them with
/// pattern_matches() (an incoming address is taken literally). Every handler whose pattern
/// matches gets the message, in the order the handlers were added, on the thread that calls
/// dispatch(). Handlers are added during setup: add() must not run concurrently with
/// dispatch(); dispatch() itself is const and may run on several threads.
///
/// Not core's thl::Dispatcher, which matches exact event names, carries strings and locks while
/// its listeners run: a Router matches address patterns, hands over typed messages with the
/// sender's endpoint, and receives without allocating (see docs/sphinx/net.md).
///
/// ```cpp
/// using namespace thl::net::osc;
/// Router router;
/// router.add("/status", [&](const MessageView&, const thl::net::Endpoint& from) {
///     reply_status(from);
/// });
/// receiver.start([&](auto packet, const auto& from) { router.dispatch(packet, from); });
/// ```
class TANH_API Router {
public:
    using Handler = std::function<void(const MessageView& message, const Endpoint& from)>;

    /// Registers @p handler for the addresses @p pattern matches (setup time; allocates).
    void add(std::string pattern, Handler handler);

    /// Dispatches every message of @p packet, bundles included (for_each_message()). Does
    /// not allocate itself. An exception from a handler propagates to the caller.
    /// @return false when the packet is malformed; nothing is dispatched then.
    bool dispatch(std::span<const std::byte> packet, const Endpoint& from) const;

    /// Dispatches one message that was parsed already.
    void dispatch(const MessageView& message, const Endpoint& from) const;

    /// How many handlers' patterns match @p address. Allocation-free.
    [[nodiscard]] size_t match_count(std::string_view address) const noexcept;

private:
    struct Entry {
        std::string m_pattern;
        Handler m_handler;
    };
    std::vector<Entry> m_entries;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
