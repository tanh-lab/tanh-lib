#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/Udp.h>
#include <tanh/net/osc/Message.h>
#include <tanh/net/osc/Router.h>
#include <tanh/state/Parameter.h>
#include <tanh/state/ParameterListener.h>
#include <tanh/state/State.h>

#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

/// Makes the parameters of a State settable and readable over OSC.
///
/// A State path maps onto an address below the prefix, one part per path segment:
/// `/param/crank/normal_rpm 80` sets `crank.normal_rpm`. The protocol (default prefix
/// `/param`):
///
/// | Request | Reply / effect |
/// |---|---|
/// | `/param/a/b <value>` | sets `a.b` (see below) |
/// | `/param/get <path>` | `/param/value <path> <value>` to the sender |
/// | `/param/dump` | one `/param/value <path> <value>` per parameter to the sender |
/// | `/param/subscribe` | the sender gets every later change as `/param/value` |
/// | `/param/unsubscribe` | ... and no longer |
/// | anything wrong | `/param/error <path> <reason>` to the sender |
///
/// A value is taken in its parameter's type: a number (i, f, h, d) for a double, float or int
/// parameter (an int is truncated, as State does), a number (non-zero is true) or T/F for a
/// bool, a string for a string. A number outside the range of the parameter's definition is
/// refused (compared in float, the precision the range's bounds are stored in, so the double
/// 0.025 is inside a range from 0.025f), a periodic range wraps it; a parameter created from a
/// value alone has the default range 0..1. Values are written with State::set_in_root(), so
/// listeners are notified. Replies carry the parameter's own type: d, f, i, T/F or s. Paths in
/// replies and in `get` are dotted (`crank.normal_rpm`; `get` also takes `crank/normal_rpm`).
///
/// Reasons: `unknown path`, `read-only`, `missing value`, `wrong type`, `out of range`,
/// `missing path` (a `get` without one), `too many subscribers` (more than
/// k_max_subscribers), or what an exception thrown while writing said. An address below the
/// prefix that is no parameter is not answered when another handler of the router
/// matches it, so an application adds its own commands there (`/param/save`). `value` and
/// `error` are never answered, so two bridges cannot answer each other forever; `get`,
/// `dump`, `subscribe` and `unsubscribe` are commands and not parameter names.
///
/// Threads: requests are handled on the thread that dispatches (the receiver thread), which
/// the bridge registers with the State before it reads. Subscribers are notified from the
/// thread that changed a value, through a State listener; ParameterHandle::store() (the audio
/// thread's way) notifies nobody, so the bridge never sends from the audio thread. Replies
/// and notifications go out through the sender to the endpoint the request came from. Give
/// it the UdpReceiver that the requests come to, so they leave from the port the client sent
/// to: a client behind a stateful firewall or a NAT drops datagrams from any other port, such
/// as a UdpSender's ephemeral one.
///
/// Lifetime: the State, the sender and the router must outlive the bridge, and the bridge
/// must outlive every dispatch() through a router it is attached to. Destroy it only after
/// the receiver that dispatches to it has stopped and while no other thread writes to the
/// State: StateGroup::remove_listener() does not wait for a notification that is running on
/// another thread, which could otherwise still call into the destroyed bridge.
class TANH_API StateOscBridge : private ParameterListener {
public:
    /// Subscribers beyond this many are refused.
    static constexpr size_t k_max_subscribers = 16;

    /// Listens to @p state for subscribers from now on and answers through @p sender (the
    /// UdpReceiver the requests come to, or a UdpSender). @p prefix is a plain address (no
    /// pattern characters) without a trailing '/'.
    StateOscBridge(State& state, DatagramSender& sender, std::string prefix = "/param");
    /// Stops listening to the State. Only when no other thread dispatches to the bridge or
    /// writes to the State (see the class's lifetime note).
    ~StateOscBridge() override;

    StateOscBridge(const StateOscBridge&) = delete;
    StateOscBridge& operator=(const StateOscBridge&) = delete;
    StateOscBridge(StateOscBridge&&) = delete;
    StateOscBridge& operator=(StateOscBridge&&) = delete;

    /// Paths for which a set request is refused with `read-only` (startup parameters). They
    /// can still be read. Setup time: not while requests are dispatched.
    void set_read_only(std::function<bool(std::string_view path)> is_read_only);

    /// Registers `<prefix>//*`, every address below the prefix, on @p router.
    void attach(Router& router);

    /// How many endpoints are subscribed.
    [[nodiscard]] size_t subscriber_count() const;

private:
    void on_parameter_changed(const Parameter& parameter) override;

    void handle(const MessageView& message, const Endpoint& from, const Router& router);
    void handle_set(const MessageView& message,
                    std::string_view command,
                    const Endpoint& from,
                    const Router& router);
    void handle_get(const MessageView& message, const Endpoint& from);
    void handle_dump(const Endpoint& from);
    void handle_subscribe(const Endpoint& from, bool subscribe);

    void send_value(const Endpoint& to, const Parameter& parameter);
    void send_error(const Endpoint& to, std::string_view path, std::string_view reason);

    State& m_state;
    DatagramSender& m_sender;
    std::string m_prefix;
    std::string m_value_address;
    std::string m_error_address;
    std::function<bool(std::string_view path)> m_is_read_only;

    mutable std::mutex m_subscribers_mutex;
    std::vector<Endpoint> m_subscribers;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
