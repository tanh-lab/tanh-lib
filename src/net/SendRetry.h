#pragma once

#include <tanh/core/AbiNamespace.h>

#include <chrono>

namespace thl::inline THL_ABI_NAMESPACE::net::detail {

/// What one attempt to send a datagram on a non-blocking socket came to.
enum class SendAttempt {
    Sent,         ///< The datagram is out.
    WouldBlock,   ///< The send buffer is full.
    Interrupted,  ///< A signal interrupted the call: repeat it.
    Failed,       ///< Any other error, or a datagram sent in part.
};

/// Repeats @p attempt until the datagram is sent, the send fails, or @p budget is spent on
/// waiting for room in the send buffer.
///
/// A full buffer is waited on with @p wait_writable (given the time left; true: there is
/// room), and the wait is repeated: several threads may send on one socket, and another one
/// can take the room a wait has just reported, so that the next attempt would block again.
/// One wait alone would fail that send although the time is not up. An interrupted attempt
/// is repeated without waiting.
///
/// @param attempt        () -> SendAttempt
/// @param wait_writable  (std::chrono::milliseconds left) -> bool
/// @param now            () -> std::chrono::steady_clock::time_point
/// @return true when the datagram was sent.
template <typename Attempt, typename WaitWritable, typename Now>
bool send_with_retry(Attempt&& attempt,
                     WaitWritable&& wait_writable,
                     Now&& now,
                     std::chrono::milliseconds budget) {
    const auto deadline = now() + budget;
    while (true) {
        switch (attempt()) {
            case SendAttempt::Sent: return true;
            case SendAttempt::Failed: return false;
            case SendAttempt::Interrupted: continue;
            case SendAttempt::WouldBlock: break;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now());
        if (left.count() <= 0) { return false; }
        if (!wait_writable(left)) { return false; }
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net::detail
