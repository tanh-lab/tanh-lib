#include <tanh/core/AbiNamespace.h>
#include <tanh/net/http/Client.h>

#include "Backend.h"

namespace thl::inline THL_ABI_NAMESPACE::net::http::detail {

// No native backend for this platform yet (Linux, Android). The component still
// links so callers compile everywhere; every request reports Unsupported, which
// Client::supported() lets them check up front and degrade gracefully
// instead of discovering it per transfer.
Result perform(const Request& /*request*/) {
    Result result;
    result.m_status = Status::Unsupported;
    result.m_message = "No HTTP backend is compiled in for this platform.";
    return result;
}

bool backend_supported() {
    return false;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net::http::detail
