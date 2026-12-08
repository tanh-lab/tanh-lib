#include <tanh/core/AbiNamespace.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/osc/Message.h>
#include <tanh/net/osc/Router.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

void Router::add(std::string pattern, Handler handler) {
    m_entries.push_back({.m_pattern = std::move(pattern), .m_handler = std::move(handler)});
}

bool Router::dispatch(std::span<const std::byte> packet, const Endpoint& from) const {
    return for_each_message(packet,
                            [this, &from](const MessageView& message) { dispatch(message, from); });
}

void Router::dispatch(const MessageView& message, const Endpoint& from) const {
    for (const Entry& entry : m_entries) {
        if (pattern_matches(entry.m_pattern, message.address())) { entry.m_handler(message, from); }
    }
}

size_t Router::match_count(std::string_view address) const noexcept {
    size_t count = 0;
    for (const Entry& entry : m_entries) {
        if (pattern_matches(entry.m_pattern, address)) { ++count; }
    }
    return count;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
