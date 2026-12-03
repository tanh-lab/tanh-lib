// StateOscBridge over a real State. Requests are dispatched on the test thread with a UDP
// client's endpoint as the sender, so every reply travels over the loopback interface to that
// client. The last tests send their requests to a UdpReceiver, as an application does, and
// check that replies and notifications come back from the port the requests went to.

#include <gtest/gtest.h>
#include <tanh/net/Endpoint.h>
#include <tanh/net/Udp.h>
#include <tanh/net/osc/Message.h>
#include <tanh/net/osc/Router.h>
#include <tanh/net/osc/StateOscBridge.h>
#include <tanh/parameters/ParameterDefinitions.h>
#include <tanh/state/Parameter.h>
#include <tanh/state/ParameterListener.h>
#include <tanh/state/State.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "Inbox.h"

using namespace thl;
using namespace thl::net;
using namespace thl::net::osc;
using net_test::Bytes;
using net_test::Inbox;

namespace {

ParameterDefinition double_parameter(Range range, float default_value) {
    ParameterDefinition definition;
    definition.m_type = ParameterType::Double;
    definition.m_range = range;
    definition.m_default_value = default_value;
    return definition;
}

using Build = std::function<void(MessageBuilder&)>;

Bytes build(const Build& build_message) {
    std::array<std::byte, 512> buffer{};
    MessageBuilder builder(buffer);
    build_message(builder);
    const auto packet = builder.finish();
    EXPECT_TRUE(packet.has_value());
    return packet ? Bytes(packet->begin(), packet->end()) : Bytes{};
}

class StateOscBridgeTest : public ::testing::Test {
protected:
    StateOscBridgeTest() {
        m_state.create("crank.normal_rpm", double_parameter(Range::linear(10.0f, 300.0f), 90.0f));
        m_state.create("crank.motion_counts",
                       ParameterDefinition::make_int("Motion counts", Range::discrete(1, 200), 8));
        m_state.create("crank.invert", false);
        m_state.create("crank.mode", std::string("position"));
        m_state.create("crank.angle", double_parameter(Range::periodic(0.0f, 1.0f), 0.0f));
        m_state.create("noise.gain_db",
                       ParameterDefinition::make_float("Gain", Range::linear(-60.0f, 12.0f), 0.0f));
        m_state.create("audio.device", std::string("Scarlett"));

        m_bridge.set_read_only([](std::string_view path) { return path.starts_with("audio."); });
        m_bridge.attach(m_router);
        m_client.start(m_inbox.handler());
    }

    [[nodiscard]] Endpoint client() const { return Endpoint::ipv4(127, 0, 0, 1, m_client.port()); }

    /// Dispatches one message as if @p client() had sent it.
    void request(const Build& build_message) { m_router.dispatch(build(build_message), client()); }

    void set(std::string_view address, const Build& add_value) {
        request([&](MessageBuilder& builder) {
            builder.address(address);
            add_value(builder);
        });
    }

    /// The next reply to the client.
    std::optional<Bytes> reply() {
        auto packet = m_inbox.pop();
        if (!packet) { return std::nullopt; }
        return packet->first;
    }

    void expect_error(std::string_view path, std::string_view reason) {
        const auto packet = reply();
        ASSERT_TRUE(packet.has_value()) << "no error reply for " << path;
        const auto view = MessageView::parse(*packet);
        ASSERT_TRUE(view.has_value());
        EXPECT_EQ(view->address(), "/param/error");
        EXPECT_EQ(view->type_tags(), "ss");
        EXPECT_EQ(view->string(0), path);
        EXPECT_EQ(view->string(1), reason);
    }

    /// The next reply, which must be /param/value for @p path; returns its message bytes.
    std::optional<Bytes> expect_value(std::string_view path, std::string_view type_tags) {
        auto packet = reply();
        EXPECT_TRUE(packet.has_value()) << "no value reply for " << path;
        if (!packet) { return std::nullopt; }
        const auto view = MessageView::parse(*packet);
        EXPECT_TRUE(view.has_value());
        if (!view) { return std::nullopt; }
        EXPECT_EQ(view->address(), "/param/value");
        EXPECT_EQ(view->string(0), path);
        EXPECT_EQ(view->type_tags(), type_tags);
        return packet;
    }

    // Declaration order is destruction order backwards: the inbox outlives the client that
    // writes into it, the State and the sender outlive the bridge, the bridge the router.
    Inbox m_inbox;
    State m_state;
    UdpSender m_sender;
    StateOscBridge m_bridge{m_state, m_sender};
    Router m_router;
    UdpReceiver m_client{0, "127.0.0.1"};
};

}  // namespace

TEST_F(StateOscBridgeTest, SetsAParameterByPath) {
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(80.0f); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 80.0);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, ConvertsTheValueToTheParametersType) {
    set("/param/crank/motion_counts", [](MessageBuilder& b) { b.add(7.9f); });
    EXPECT_EQ(m_state.get<int>("crank.motion_counts"), 7);  // truncated, as State does
    set("/param/crank/motion_counts", [](MessageBuilder& b) { b.add(int64_t{12}); });
    EXPECT_EQ(m_state.get<int>("crank.motion_counts"), 12);

    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(int32_t{100}); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 100.0);
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(123.456789); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 123.456789);

    set("/param/noise/gain_db", [](MessageBuilder& b) { b.add(-3.5); });
    EXPECT_FLOAT_EQ(m_state.get<float>("noise.gain_db"), -3.5f);

    set("/param/crank/invert", [](MessageBuilder& b) { b.add(true); });
    EXPECT_TRUE(m_state.get<bool>("crank.invert"));
    set("/param/crank/invert", [](MessageBuilder& b) { b.add(false); });
    EXPECT_FALSE(m_state.get<bool>("crank.invert"));
    set("/param/crank/invert", [](MessageBuilder& b) { b.add(int32_t{1}); });
    EXPECT_TRUE(m_state.get<bool>("crank.invert"));
    set("/param/crank/invert", [](MessageBuilder& b) { b.add(0.0f); });
    EXPECT_FALSE(m_state.get<bool>("crank.invert"));

    set("/param/crank/mode", [](MessageBuilder& b) { b.add("speed"); });
    EXPECT_EQ(m_state.get<std::string>("crank.mode", true), "speed");

    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, RefusesAValueOfTheWrongType) {
    set("/param/crank/mode", [](MessageBuilder& b) { b.add(int32_t{1}); });
    expect_error("crank.mode", "wrong type");
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add("fast"); });
    expect_error("crank.normal_rpm", "wrong type");
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(true); });
    expect_error("crank.normal_rpm", "wrong type");
    set("/param/crank/invert", [](MessageBuilder& b) { b.add("yes"); });
    expect_error("crank.invert", "wrong type");
    set("/param/crank/invert", [](MessageBuilder& b) { b.add_nil(); });
    expect_error("crank.invert", "wrong type");
    set("/param/crank/normal_rpm", [](MessageBuilder& /*b*/) {});
    expect_error("crank.normal_rpm", "missing value");

    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 90.0);
    EXPECT_EQ(m_state.get<std::string>("crank.mode", true), "position");
    EXPECT_FALSE(m_state.get<bool>("crank.invert"));
}

TEST_F(StateOscBridgeTest, RefusesAValueOutsideTheRange) {
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(5.0f); });
    expect_error("crank.normal_rpm", "out of range");
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(300.5); });
    expect_error("crank.normal_rpm", "out of range");
    set("/param/crank/normal_rpm",
        [](MessageBuilder& b) { b.add(std::numeric_limits<double>::quiet_NaN()); });
    expect_error("crank.normal_rpm", "out of range");
    set("/param/crank/motion_counts", [](MessageBuilder& b) { b.add(0.5f); });  // truncated to 0
    expect_error("crank.motion_counts", "out of range");
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 90.0);
    EXPECT_EQ(m_state.get<int>("crank.motion_counts"), 8);

    // The ends are inside.
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(10.0); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 10.0);
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(300.0); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 300.0);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, TakesADoubleAtABoundThatAFloatCannotHold) {
    // A Range stores float bounds: 0.025f is 0.0250000004 (above the double 0.025, which a
    // minimum of 0.025 must still take), 0.02f is 0.0199999996 and 0.06f is 0.0599999987
    // (below the doubles 0.02 and 0.06, which a maximum of 0.02 or 0.06 must still take).
    // Compared in float, the bounds' own precision.
    m_state.create("noise.grain_s", double_parameter(Range::linear(0.025f, 40.0f), 1.0f));
    m_state.create("crank.window_s", double_parameter(Range::linear(0.02f, 0.5f), 0.06f));
    m_state.create("crank.jitter_s", double_parameter(Range::linear(0.001f, 0.02f), 0.01f));
    m_state.create("crank.motion_window_s", double_parameter(Range::linear(0.01f, 0.06f), 0.03f));

    set("/param/noise/grain_s", [](MessageBuilder& b) { b.add(0.025); });
    EXPECT_EQ(m_state.get<double>("noise.grain_s"), 0.025);  // the double, not the float
    set("/param/crank/window_s", [](MessageBuilder& b) { b.add(0.02); });
    EXPECT_EQ(m_state.get<double>("crank.window_s"), 0.02);
    set("/param/crank/jitter_s", [](MessageBuilder& b) { b.add(0.02); });
    EXPECT_EQ(m_state.get<double>("crank.jitter_s"), 0.02);
    set("/param/crank/motion_window_s", [](MessageBuilder& b) { b.add(0.06); });
    EXPECT_EQ(m_state.get<double>("crank.motion_window_s"), 0.06);
    set("/param/crank/window_s", [](MessageBuilder& b) { b.add(0.5); });
    EXPECT_EQ(m_state.get<double>("crank.window_s"), 0.5);
    EXPECT_TRUE(m_inbox.stays_empty());

    // Just outside a bound, below and above, and beyond the range of a float.
    set("/param/noise/grain_s", [](MessageBuilder& b) { b.add(0.0249); });
    expect_error("noise.grain_s", "out of range");
    set("/param/crank/motion_window_s", [](MessageBuilder& b) { b.add(0.0601); });
    expect_error("crank.motion_window_s", "out of range");
    EXPECT_EQ(m_state.get<double>("crank.motion_window_s"), 0.06);
    set("/param/crank/window_s", [](MessageBuilder& b) { b.add(1e300); });
    expect_error("crank.window_s", "out of range");
    set("/param/crank/window_s", [](MessageBuilder& b) { b.add(-1e300); });
    expect_error("crank.window_s", "out of range");
    EXPECT_EQ(m_state.get<double>("noise.grain_s"), 0.025);
    EXPECT_EQ(m_state.get<double>("crank.window_s"), 0.5);
}

TEST_F(StateOscBridgeTest, TruncatesAndClampsAnInt) {
    m_state.create("logic.offset",
                   ParameterDefinition::make_int("Offset", Range::linear(-1e10f, 1e10f), 0));

    set("/param/logic/offset", [](MessageBuilder& b) { b.add(-7.9); });
    EXPECT_EQ(m_state.get<int>("logic.offset"), -7);  // toward zero
    set("/param/logic/offset", [](MessageBuilder& b) { b.add(5e9); });
    EXPECT_EQ(m_state.get<int>("logic.offset"), std::numeric_limits<int>::max());
    set("/param/logic/offset", [](MessageBuilder& b) { b.add(-5e9); });
    EXPECT_EQ(m_state.get<int>("logic.offset"), std::numeric_limits<int>::min());
    set("/param/logic/offset", [](MessageBuilder& b) { b.add(int64_t{1} << 33); });  // 8.6e9
    EXPECT_EQ(m_state.get<int>("logic.offset"), std::numeric_limits<int>::max());
    EXPECT_TRUE(m_inbox.stays_empty());

    // Beyond the definition's range it is refused, before any clamping.
    set("/param/logic/offset", [](MessageBuilder& b) { b.add(int64_t{1} << 40); });
    expect_error("logic.offset", "out of range");
    EXPECT_EQ(m_state.get<int>("logic.offset"), std::numeric_limits<int>::max());
}

TEST_F(StateOscBridgeTest, WrapsAnIntIntoAPeriodicRange) {
    m_state.create(
        "crank.semitone",
        ParameterDefinition::make_int("Semitone", Range::periodic(0.0f, 12.0f, 1.0f), 0));

    set("/param/crank/semitone", [](MessageBuilder& b) { b.add(int32_t{13}); });
    EXPECT_EQ(m_state.get<int>("crank.semitone"), 1);
    set("/param/crank/semitone", [](MessageBuilder& b) { b.add(int32_t{-1}); });
    EXPECT_EQ(m_state.get<int>("crank.semitone"), 11);
    set("/param/crank/semitone", [](MessageBuilder& b) { b.add(12.7f); });  // 12, then wrapped
    EXPECT_EQ(m_state.get<int>("crank.semitone"), 0);
    set("/param/crank/semitone", [](MessageBuilder& b) { b.add(int32_t{25}); });
    EXPECT_EQ(m_state.get<int>("crank.semitone"), 1);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, ReportsAListenerThatThrew) {
    CallbackListener refusing([](const Parameter& parameter) {
        if (parameter.key() == "crank.mode") { throw std::runtime_error("mode is locked"); }
    });
    m_state.add_listener(&refusing);

    set("/param/crank/mode", [](MessageBuilder& b) { b.add("speed"); });
    expect_error("crank.mode", "mode is locked");
    // Other parameters are not affected.
    set("/param/crank/normal_rpm", [](MessageBuilder& b) { b.add(100.0); });
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 100.0);
    EXPECT_TRUE(m_inbox.stays_empty());

    m_state.remove_listener(&refusing);
}

TEST_F(StateOscBridgeTest, WrapsAValueIntoAPeriodicRange) {
    set("/param/crank/angle", [](MessageBuilder& b) { b.add(1.25); });
    EXPECT_NEAR(m_state.get<double>("crank.angle"), 0.25, 1e-12);
    set("/param/crank/angle", [](MessageBuilder& b) { b.add(-0.25); });
    EXPECT_NEAR(m_state.get<double>("crank.angle"), 0.75, 1e-12);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, RefusesReadOnlyParametersButReadsThem) {
    set("/param/audio/device", [](MessageBuilder& b) { b.add("x"); });
    expect_error("audio.device", "read-only");
    EXPECT_EQ(m_state.get<std::string>("audio.device", true), "Scarlett");

    request([](MessageBuilder& b) { b.address("/param/get").add("audio.device"); });
    const auto packet = expect_value("audio.device", "ss");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->string(1), "Scarlett");
}

TEST_F(StateOscBridgeTest, AnswersAnUnknownPath) {
    set("/param/no/such", [](MessageBuilder& b) { b.add(1.0f); });
    expect_error("no.such", "unknown path");
    set("/param/crank", [](MessageBuilder& b) { b.add(1.0f); });  // a group, no parameter
    expect_error("crank", "unknown path");
}

TEST_F(StateOscBridgeTest, LeavesAnApplicationsCommandToItsHandler) {
    int saves = 0;
    m_router.add("/param/save",
                 [&](const MessageView& /*message*/, const Endpoint& /*from*/) { ++saves; });
    request([](MessageBuilder& b) { b.address("/param/save"); });
    EXPECT_EQ(saves, 1);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, AnswersGetWithTheValueInItsOwnType) {
    request([](MessageBuilder& b) { b.address("/param/get").add("crank.normal_rpm"); });
    auto packet = expect_value("crank.normal_rpm", "sd");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->float64(1), 90.0);

    request([](MessageBuilder& b) { b.address("/param/get").add("crank/motion_counts"); });
    packet = expect_value("crank.motion_counts", "si");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->int32(1), 8);

    request([](MessageBuilder& b) { b.address("/param/get").add("/crank/invert"); });
    expect_value("crank.invert", "sF");

    request([](MessageBuilder& b) { b.address("/param/get").add("noise.gain_db"); });
    packet = expect_value("noise.gain_db", "sf");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->float32(1), 0.0f);

    request([](MessageBuilder& b) { b.address("/param/get").add("crank.mode"); });
    packet = expect_value("crank.mode", "ss");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->string(1), "position");

    request([](MessageBuilder& b) { b.address("/param/get").add("crank.nothing"); });
    expect_error("crank.nothing", "unknown path");
    request([](MessageBuilder& b) { b.address("/param/get"); });
    expect_error("", "missing path");
}

TEST_F(StateOscBridgeTest, DumpsEveryParameter) {
    request([](MessageBuilder& b) { b.address("/param/dump"); });
    std::map<std::string, std::string> types;
    for (size_t i = 0; i < 7; ++i) {
        const auto packet = reply();
        ASSERT_TRUE(packet.has_value()) << "reply " << i;
        const auto view = MessageView::parse(*packet);
        ASSERT_TRUE(view.has_value());
        EXPECT_EQ(view->address(), "/param/value");
        types[std::string(*view->string(0))] = std::string(view->type_tags());
    }
    EXPECT_EQ(types,
              (std::map<std::string, std::string>{{"audio.device", "ss"},
                                                  {"crank.angle", "sd"},
                                                  {"crank.invert", "sF"},
                                                  {"crank.mode", "ss"},
                                                  {"crank.motion_counts", "si"},
                                                  {"crank.normal_rpm", "sd"},
                                                  {"noise.gain_db", "sf"}}));
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, SendsEveryChangeToSubscribers) {
    request([](MessageBuilder& b) { b.address("/param/subscribe"); });
    request([](MessageBuilder& b) { b.address("/param/subscribe"); });  // once is enough
    EXPECT_EQ(m_bridge.subscriber_count(), 1u);
    EXPECT_TRUE(m_inbox.stays_empty());

    // A change by the application, on its own thread.
    m_state.set("crank.normal_rpm", 120.0);
    auto packet = expect_value("crank.normal_rpm", "sd");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->float64(1), 120.0);

    // A change over OSC.
    set("/param/crank/mode", [](MessageBuilder& b) { b.add("speed"); });
    packet = expect_value("crank.mode", "ss");
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->string(1), "speed");

    request([](MessageBuilder& b) { b.address("/param/unsubscribe"); });
    EXPECT_EQ(m_bridge.subscriber_count(), 0u);
    m_state.set("crank.normal_rpm", 130.0);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, RefusesSubscribersBeyondTheLimit) {
    const auto subscribe = [](MessageBuilder& b) { b.address("/param/subscribe"); };
    for (size_t i = 0; i < StateOscBridge::k_max_subscribers; ++i) {
        // Ports nobody listens on: subscribed, never told anything here.
        m_router.dispatch(build(subscribe),
                          Endpoint::ipv4(127, 0, 0, 1, static_cast<uint16_t>(40000 + i)));
    }
    EXPECT_EQ(m_bridge.subscriber_count(), StateOscBridge::k_max_subscribers);
    request(subscribe);
    expect_error("", "too many subscribers");
    EXPECT_EQ(m_bridge.subscriber_count(), StateOscBridge::k_max_subscribers);
}

TEST_F(StateOscBridgeTest, NeverAnswersReplies) {
    request([](MessageBuilder& b) { b.address("/param/value").add("crank.normal_rpm").add(1.0); });
    request([](MessageBuilder& b) {
        b.address("/param/error").add("crank.normal_rpm").add("unknown path");
    });
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, AppliesEveryMessageOfABundle) {
    const Bytes first =
        build([](MessageBuilder& b) { b.address("/param/crank/normal_rpm").add(60.0); });
    const Bytes second =
        build([](MessageBuilder& b) { b.address("/param/crank/invert").add(true); });
    Bytes packet(16, std::byte{0});
    const std::string_view tag("#bundle\0", 8);
    for (size_t i = 0; i < tag.size(); ++i) { packet[i] = static_cast<std::byte>(tag[i]); }
    for (const Bytes* element : {&first, &second}) {
        const auto size = static_cast<uint32_t>(element->size());
        for (const uint32_t shift : {24U, 16U, 8U, 0U}) {
            packet.push_back(static_cast<std::byte>(size >> shift));
        }
        packet.insert(packet.end(), element->begin(), element->end());
    }
    EXPECT_TRUE(m_router.dispatch(packet, client()));
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 60.0);
    EXPECT_TRUE(m_state.get<bool>("crank.invert"));
}

TEST_F(StateOscBridgeTest, ServesItsOwnPrefix) {
    StateOscBridge other(m_state, m_sender, "/p");
    Router router;
    other.attach(router);
    router.dispatch(build([](MessageBuilder& b) { b.address("/p/crank/normal_rpm").add(50.0); }),
                    client());
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 50.0);

    router.dispatch(build([](MessageBuilder& b) { b.address("/p/get").add("crank.normal_rpm"); }),
                    client());
    const auto packet = reply();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(MessageView::parse(*packet)->address(), "/p/value");

    // Not below its prefix: not its business.
    router.dispatch(
        build([](MessageBuilder& b) { b.address("/param/crank/normal_rpm").add(70.0); }),
        client());
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 50.0);
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, HandlesRequestsOnTheReceiverThread) {
    UdpReceiver server(0, "127.0.0.1");
    server.start([this](std::span<const std::byte> packet, const Endpoint& from) {
        m_router.dispatch(packet, from);
    });
    UdpSender client_sender;
    ASSERT_TRUE(client_sender.send(
        Endpoint::ipv4(127, 0, 0, 1, server.port()),
        build([](MessageBuilder& b) { b.address("/param/crank/normal_rpm").add(77.0f); })));

    const auto deadline = std::chrono::steady_clock::now() + Inbox::k_timeout;
    while (m_state.get<double>("crank.normal_rpm") != 77.0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_DOUBLE_EQ(m_state.get<double>("crank.normal_rpm"), 77.0);
    server.stop();
}

namespace {

/// A bridge as an application sets it up: requests come to a UdpReceiver, whose thread
/// dispatches them, and the bridge answers through that receiver.
class ListeningBridge {
public:
    explicit ListeningBridge(State& state) : m_bridge(state, m_receiver) {
        m_bridge.attach(m_router);
        m_receiver.start([this](std::span<const std::byte> packet, const Endpoint& from) {
            m_router.dispatch(packet, from);
        });
    }
    /// Stops the receiver before the bridge and the router go.
    ~ListeningBridge() { m_receiver.stop(); }

    ListeningBridge(const ListeningBridge&) = delete;
    ListeningBridge& operator=(const ListeningBridge&) = delete;
    ListeningBridge(ListeningBridge&&) = delete;
    ListeningBridge& operator=(ListeningBridge&&) = delete;

    [[nodiscard]] Endpoint endpoint() const {
        return Endpoint::ipv4(127, 0, 0, 1, m_receiver.port());
    }
    [[nodiscard]] size_t subscriber_count() const { return m_bridge.subscriber_count(); }

private:
    UdpReceiver m_receiver{0, "127.0.0.1"};  // first: outlives the bridge that sends through it
    Router m_router;
    StateOscBridge m_bridge;
};

}  // namespace

TEST_F(StateOscBridgeTest, RepliesFromThePortTheRequestWentTo) {
    const ListeningBridge server(m_state);
    const Endpoint to = server.endpoint();

    ASSERT_TRUE(m_client.send(to, build([](MessageBuilder& b) {
                                  b.address("/param/get").add("crank.normal_rpm");
                              })));
    auto packet = m_inbox.pop();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->second, to);
    EXPECT_EQ(MessageView::parse(packet->first)->address(), "/param/value");

    ASSERT_TRUE(
        m_client.send(to, build([](MessageBuilder& b) { b.address("/param/no/such").add(1.0); })));
    packet = m_inbox.pop();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->second, to);
    EXPECT_EQ(MessageView::parse(packet->first)->address(), "/param/error");

    ASSERT_TRUE(m_client.send(to, build([](MessageBuilder& b) { b.address("/param/dump"); })));
    for (size_t i = 0; i < 7; ++i) {  // one /param/value per parameter of the fixture
        packet = m_inbox.pop();
        ASSERT_TRUE(packet.has_value()) << "after " << i << " values";
        EXPECT_EQ(packet->second, to);
    }
    EXPECT_TRUE(m_inbox.stays_empty());
}

TEST_F(StateOscBridgeTest, NotifiesSubscribersFromThePortTheyWentTo) {
    const ListeningBridge server(m_state);
    const Endpoint to = server.endpoint();
    ASSERT_TRUE(m_client.send(to, build([](MessageBuilder& b) { b.address("/param/subscribe"); })));
    const auto deadline = std::chrono::steady_clock::now() + Inbox::k_timeout;
    while (server.subscriber_count() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(server.subscriber_count(), 1u);

    // A change on the application's thread (here the test's) ...
    m_state.set("crank.normal_rpm", 120.0);
    auto packet = m_inbox.pop();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->second, to);
    EXPECT_EQ(MessageView::parse(packet->first)->float64(1), 120.0);

    // ... and one over OSC, told from the receiver thread.
    ASSERT_TRUE(m_client.send(to, build([](MessageBuilder& b) {
                                  b.address("/param/crank/mode").add("speed");
                              })));
    packet = m_inbox.pop();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->second, to);
    EXPECT_EQ(MessageView::parse(packet->first)->string(1), "speed");
}
