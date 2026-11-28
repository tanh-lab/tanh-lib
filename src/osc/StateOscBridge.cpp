#include <tanh/core/AbiNamespace.h>
#include <tanh/osc/Dispatcher.h>
#include <tanh/osc/Endpoint.h>
#include <tanh/osc/Message.h>
#include <tanh/osc/StateOscBridge.h>
#include <tanh/osc/Udp.h>
#include <tanh/parameters/ParameterDefinitions.h>
#include <tanh/state/Parameter.h>
#include <tanh/state/State.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::osc {

namespace {

constexpr std::string_view k_unknown_path = "unknown path";
constexpr std::string_view k_read_only = "read-only";
constexpr std::string_view k_missing_value = "missing value";
constexpr std::string_view k_wrong_type = "wrong type";
constexpr std::string_view k_out_of_range = "out of range";
constexpr std::string_view k_missing_path = "missing path";
constexpr std::string_view k_too_many_subscribers = "too many subscribers";

/// Room in a reply for its type tags, a number and the padding of its strings.
constexpr size_t k_reply_overhead = 64;

/// An address below the prefix ("crank/normal_rpm") or a path given in a request
/// ("crank.normal_rpm", "/crank/normal_rpm") as a State path.
std::string to_state_path(std::string_view text) {
    if (!text.empty() && text.front() == '/') { text.remove_prefix(1); }
    std::string path(text);
    std::ranges::replace(path, '/', '.');
    return path;
}

bool is_number(ArgType type) noexcept {
    return type == ArgType::Int32 || type == ArgType::Int64 || type == ArgType::Float32 ||
           type == ArgType::Float64;
}

/// @p value wrapped into [min, max), as Range::wrap() does. Not Range::wrap() itself: it works
/// in float, and a double parameter would lose its precision on the way.
double wrap(double value, double min, double max) noexcept {
    const double span = max - min;
    if (span <= 0.0) { return min; }
    const double offset = std::fmod(value - min, span);
    return (offset < 0.0 ? offset + span : offset) + min;
}

/// Whether @p value lies inside @p range, compared in float: a Range stores its bounds as
/// floats, so a bound such as 0.025 is 0.0250000004 there, and the double 0.025 must still
/// count as inside. A double beyond the float range is outside (it compares as an infinity).
bool in_range(double value, const Range& range) noexcept {
    constexpr auto k_float_max = static_cast<double>(std::numeric_limits<float>::max());
    if (std::isnan(value)) { return false; }
    float as_float = std::numeric_limits<float>::infinity();
    if (value < -k_float_max) {
        as_float = -std::numeric_limits<float>::infinity();
    } else if (value <= k_float_max) {
        as_float = static_cast<float>(value);
    }
    return as_float >= range.m_min && as_float <= range.m_max;
}

/// @p value (already truncated) as an int, clamped to the range of int. State has the same
/// conversion for JSON (double_to_int() in State.cpp), but not in its API, and set_in_root()
/// with a double casts without clamping, which is undefined beyond the range of int.
int to_int(double value) noexcept {
    constexpr auto k_int_min = static_cast<double>(std::numeric_limits<int>::min());
    constexpr auto k_int_max = static_cast<double>(std::numeric_limits<int>::max());
    return static_cast<int>(std::clamp(value, k_int_min, k_int_max));
}

/// `<address> <key> <value>` for @p parameter in @p buffer (resized to fit).
std::optional<std::span<const std::byte>> build_value(std::vector<std::byte>& buffer,
                                                      std::string_view address,
                                                      const Parameter& parameter) {
    const std::string_view key = parameter.key();
    const ParameterType type = parameter.get_type();
    const std::string text = type == ParameterType::String ? parameter.to<std::string>(true) : "";
    buffer.resize(k_reply_overhead + address.size() + key.size() + text.size());

    MessageBuilder builder(buffer);
    builder.address(address).add(key);
    switch (type) {
        case ParameterType::Double: builder.add(parameter.to<double>()); break;
        case ParameterType::Float: builder.add(parameter.to<float>()); break;
        case ParameterType::Int: builder.add(static_cast<int32_t>(parameter.to<int>())); break;
        case ParameterType::Bool: builder.add(parameter.to<bool>()); break;
        case ParameterType::String: builder.add(std::string_view(text)); break;
    }
    return builder.finish();
}

}  // namespace

StateOscBridge::StateOscBridge(State& state, UdpSender& sender, std::string prefix)
    : m_state(state)
    , m_sender(sender)
    , m_prefix(std::move(prefix))
    , m_value_address(m_prefix + "/value")
    , m_error_address(m_prefix + "/error") {
    m_state.add_listener(this);
}

StateOscBridge::~StateOscBridge() {
    m_state.remove_listener(this);
}

void StateOscBridge::set_read_only(std::function<bool(std::string_view path)> is_read_only) {
    m_is_read_only = std::move(is_read_only);
}

void StateOscBridge::attach(Dispatcher& dispatcher) {
    const Dispatcher* const attached = &dispatcher;
    dispatcher.add(m_prefix + "//*",
                   [this, attached](const MessageView& message, const Endpoint& from) {
                       handle(message, from, *attached);
                   });
}

size_t StateOscBridge::subscriber_count() const {
    const std::scoped_lock lock(m_subscribers_mutex);
    return m_subscribers.size();
}

void StateOscBridge::handle(const MessageView& message,
                            const Endpoint& from,
                            const Dispatcher& dispatcher) {
    m_state.ensure_thread_registered();

    // The pattern <prefix>//* matches only addresses with at least one part below the prefix.
    const std::string_view address = message.address();
    if (address.size() <= m_prefix.size() + 1) { return; }
    const std::string_view command = address.substr(m_prefix.size() + 1);

    // Replies of another bridge: never answered, so two bridges cannot answer each other.
    if (command == "value" || command == "error") { return; }
    if (command == "get") {
        handle_get(message, from);
    } else if (command == "dump") {
        handle_dump(from);
    } else if (command == "subscribe") {
        handle_subscribe(from, true);
    } else if (command == "unsubscribe") {
        handle_subscribe(from, false);
    } else {
        handle_set(message, command, from, dispatcher);
    }
}

void StateOscBridge::handle_set(const MessageView& message,
                                std::string_view command,
                                const Endpoint& from,
                                const Dispatcher& dispatcher) {
    const std::string path = to_state_path(command);
    const ParameterRecord* const record = m_state.find_record(path);
    if (record == nullptr) {
        // Another handler serves this address: an application command such as /param/save.
        if (dispatcher.match_count(message.address()) > 1) { return; }
        send_error(from, path, k_unknown_path);
        return;
    }
    if (m_is_read_only && m_is_read_only(path)) {
        send_error(from, path, k_read_only);
        return;
    }
    if (message.size() == 0) {
        send_error(from, path, k_missing_value);
        return;
    }

    const ParameterDefinition& definition = record->m_def;
    try {
        switch (definition.m_type) {
            case ParameterType::String: {
                const auto text = message.string(0);
                if (!text) {
                    send_error(from, path, k_wrong_type);
                    return;
                }
                m_state.set_in_root(path, std::string(*text));
                return;
            }
            case ParameterType::Bool: {
                // A number (non-zero is true) or T / F.
                const auto value = message.number(0);
                if (!value) {
                    send_error(from, path, k_wrong_type);
                    return;
                }
                m_state.set_in_root(path, *value != 0.0);
                return;
            }
            case ParameterType::Double:
            case ParameterType::Float:
            case ParameterType::Int: {
                const auto number = message.number(0);
                if (!number || !is_number(message.type(0))) {
                    send_error(from, path, k_wrong_type);
                    return;
                }
                double value = *number;
                // An int is truncated, as State does with a number it reads for one.
                if (definition.m_type == ParameterType::Int) { value = std::trunc(value); }
                const Range& range = definition.m_range;
                if (range.m_periodic && std::isfinite(value)) {
                    value = wrap(value, range.m_min, range.m_max);
                } else if (!in_range(value, range)) {
                    send_error(from, path, k_out_of_range);
                    return;
                }
                if (definition.m_type == ParameterType::Double) {
                    m_state.set_in_root(path, value);
                } else if (definition.m_type == ParameterType::Float) {
                    m_state.set_in_root(path, static_cast<float>(value));
                } else {
                    m_state.set_in_root(path, to_int(value));
                }
                return;
            }
        }
    } catch (const std::exception& e) {
        // A listener that threw: say so to the sender rather than to nobody.
        send_error(from, path, e.what());
    }
}

void StateOscBridge::handle_get(const MessageView& message, const Endpoint& from) {
    const auto text = message.string(0);
    if (!text) {
        send_error(from, "", k_missing_path);
        return;
    }
    const std::string path = to_state_path(*text);
    if (m_state.find_record(path) == nullptr) {
        send_error(from, path, k_unknown_path);
        return;
    }
    send_value(from, m_state.get_parameter_from_root(path));
}

void StateOscBridge::handle_dump(const Endpoint& from) {
    for (const auto& [key, parameter] : m_state.get_parameters()) { send_value(from, parameter); }
}

void StateOscBridge::handle_subscribe(const Endpoint& from, bool subscribe) {
    bool refused = false;
    {
        const std::scoped_lock lock(m_subscribers_mutex);
        const auto it = std::ranges::find(m_subscribers, from);
        if (!subscribe) {
            if (it != m_subscribers.end()) { m_subscribers.erase(it); }
        } else if (it == m_subscribers.end()) {
            refused = m_subscribers.size() >= k_max_subscribers;
            if (!refused) { m_subscribers.push_back(from); }
        }
    }
    if (refused) { send_error(from, "", k_too_many_subscribers); }
}

void StateOscBridge::on_parameter_changed(const Parameter& parameter) {
    const std::scoped_lock lock(m_subscribers_mutex);
    if (m_subscribers.empty()) { return; }
    std::vector<std::byte> buffer;
    const auto packet = build_value(buffer, m_value_address, parameter);
    if (!packet) { return; }
    for (const Endpoint& subscriber : m_subscribers) { m_sender.send(subscriber, *packet); }
}

void StateOscBridge::send_value(const Endpoint& to, const Parameter& parameter) {
    std::vector<std::byte> buffer;
    if (const auto packet = build_value(buffer, m_value_address, parameter)) {
        m_sender.send(to, *packet);
    }
}

void StateOscBridge::send_error(const Endpoint& to,
                                std::string_view path,
                                std::string_view reason) {
    std::vector<std::byte> buffer(k_reply_overhead + m_error_address.size() + path.size() +
                                  reason.size());
    MessageBuilder builder(buffer);
    builder.address(m_error_address).add(path).add(reason);
    if (const auto packet = builder.finish()) { m_sender.send(to, *packet); }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::osc
