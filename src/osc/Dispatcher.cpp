#include <tanh/core/AbiNamespace.h>
#include <tanh/osc/Dispatcher.h>
#include <tanh/osc/Endpoint.h>
#include <tanh/osc/Message.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::osc {

void Dispatcher::add(std::string pattern, Handler handler) {
    m_entries.push_back({.m_pattern = std::move(pattern), .m_handler = std::move(handler)});
}

bool Dispatcher::dispatch(std::span<const std::byte> packet, const Endpoint& from) const {
    return for_each_message(packet,
                            [this, &from](const MessageView& message) { dispatch(message, from); });
}

void Dispatcher::dispatch(const MessageView& message, const Endpoint& from) const {
    for (const Entry& entry : m_entries) {
        if (pattern_matches(entry.m_pattern, message.address())) { entry.m_handler(message, from); }
    }
}

size_t Dispatcher::match_count(std::string_view address) const noexcept {
    size_t count = 0;
    for (const Entry& entry : m_entries) {
        if (pattern_matches(entry.m_pattern, address)) { ++count; }
    }
    return count;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::osc
