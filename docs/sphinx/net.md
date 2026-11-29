# Net

`tanh::Net` (`include/tanh/net/`, namespace `thl::net`) is the networking component: a UDP
transport, SHA-256, and a namespace per protocol: Open Sound Control 1.0 on top of UDP with a bridge that makes the
parameters of a `thl::State` settable and readable from any OSC controller (TouchOSC, Open
Stage Control, a script) in `thl::net::osc`, and verified HTTPS asset delivery in
`thl::net::http`. It is off by default, so nothing that embeds
`tanh::Core` inherits a network stack, and depends on Core; with OSC and State built, it links
State.

| Option | Default | Builds |
|---|---|---|
| `TANH_BUILD_NET` | OFF | the component, with the UDP transport and `Sha256` (`thl::net`) |
| `TANH_NET_HTTP` | ON | HTTPS asset delivery (`http::Client`, `http::AssetStore`, `thl::net::http`); finds libcurl on Linux, links the platform HTTP library elsewhere |
| `TANH_NET_OSC` | ON | the OSC codec, `Router` and, with State, `StateOscBridge` (`thl::net::osc`); links no library |

Each part defines its macro next to `TANH_NET_ENABLED`: `TANH_NET_HTTP_ENABLED`,
`TANH_NET_OSC_ENABLED`. `TANH_NET_ENABLED` alone no longer means that HTTP is there: code that
uses `http::Client` or `http::AssetStore` checks `TANH_NET_HTTP_ENABLED`. `tanh/net.h` includes what the
build has. The UDP transport is POSIX
sockets on Linux, macOS, iOS and Android and Winsock on Windows; under Emscripten it is not
built, and neither is the bridge, which sends through it.

## UDP

`UdpReceiver` binds a port in its constructor (it throws when it cannot; port 0 takes any free
one, see `port()`), and `start()` runs a thread that hands each datagram to its handler with
the sender's `Endpoint`. The receive buffer is fixed (64 KiB): no allocation per datagram.
`UdpReceiver::send()` sends a datagram from that same socket, so from the port it listens on;
`UdpSender::send()` sends from an ephemeral port of its own, IPv4 or IPv6. Both may be called
from several threads at once, the receiver's while its thread runs or not, and both implement
`DatagramSender`, what a protocol that answers (`osc::StateOscBridge`) sends through.
`resolve_endpoint()` turns a host name or a numeric address into an `Endpoint`, `to_string()`
prints one.

```cpp
thl::net::UdpReceiver receiver(9000);  // every IPv4 interface; "::" for IPv6 too
receiver.start([&](std::span<const std::byte> packet, const thl::net::Endpoint& from) {
    router.dispatch(packet, from);  // a handler answers with receiver.send(from, reply)
});
```

### Replying from the listening port

A reply goes to the endpoint the request came from, so a client that wants answers listens on
the port it sends from. Send the reply from the port the request went to, through the
receiver. A client behind a stateful firewall (firewalld, the Windows or macOS firewall) or a
NAT lets a UDP datagram in only when it matches one the client sent, the same two addresses
and ports the other way round. A reply from a `UdpSender` comes from another port, so the
client's firewall sees a new incoming datagram and drops it. Over the loopback interface, or
between hosts without such a firewall, the two look the same, which is how a test misses it.
Notifications to a subscriber are replies too: they go out from the port it subscribed at.

- A receiver bound to every interface (`"0.0.0.0"`, `"::"`) sends from the address the
  system's routing picks for the client: the address the request went to, unless the host has
  several on that network. Bind to the one the clients use if it has.
- A receiver bound to `"::"` answers IPv4 clients too where its socket takes IPv4 (they arrive
  as IPv4, and are reached at their IPv4-mapped address); an IPv4 receiver cannot send to
  IPv6, and `send()` returns false.
- The receiver's socket does not block, so `send()` waits for room in a full send buffer (a
  burst such as a `dump`) for up to `UdpReceiver::k_send_timeout_ms` (50), then gives up and
  returns false.
- A client that has gone (a subscriber that quit) answers a datagram with an ICMP "port
  unreachable". Winsock reports that as `WSAECONNRESET` on the socket's next receive or send;
  both classes turn this off (`SIO_UDP_CONNRESET`), so their sockets behave as POSIX ones do.

## OSC

OSC 1.0 is implemented here rather than through liblo: parsing allocates nothing, no thread
runs but the receiver's, and no library beyond the system's socket API is linked.

### The codec

`osc::MessageView::parse()` takes the bytes of one message and checks all of it once: an
address that starts with `/`, the `,` before the type tags, every string terminated and padded
with zeros to four bytes, every argument inside the bytes and none left over. The view then
reads the arguments without any further checks, and without allocating; it points into the
bytes, which must outlive it.

```cpp
const auto message = thl::net::osc::MessageView::parse(bytes);
if (message && message->address() == "/gain") {
    if (const auto gain = message->number(0)) { set_gain(*gain); }  // i, f, h, d, T or F
}
```

An accessor (`int32()`, `float32()`, `string()`, `blob()`, ...) returns `nullopt` for an index
out of range or an argument of another type; `number()` takes any numeric or boolean argument
as a double. A message that ends after its address has no arguments, the form OSC 1.0 asks
receivers to accept from older senders. Every type of the specification is read (`t`, `S`,
`c`, `r`, `m`, `I` and array brackets too), so a message that carries one is not rejected.

`for_each_message()` walks a packet, a message or a bundle, and calls its callable for every
message in the order of the bundle's elements, nested bundles included (at most
`k_max_bundle_depth` deep). Time tags are ignored: a message is handled when it arrives. The
whole packet is checked before the first call, so a malformed packet calls nothing.

`MessageBuilder` writes one message into a buffer the caller provides:

```cpp
std::array<std::byte, 256> buffer;
const auto packet = thl::net::osc::MessageBuilder(buffer)
                        .address("/status")
                        .add("recording")
                        .add(12.5f)
                        .finish();
if (packet) { sender.send(to, *packet); }  // nullopt: it did not fit
```

### Address patterns and the router

`pattern_matches(pattern, address)` implements the matching of OSC 1.0: `?` matches one
character, `*` any sequence, `[a-z]` and `[!abc]` one character of a class, `{foo,bar}` one of
the strings. None of them matches `/`, so a pattern matches part by part. In addition, `//`
(from OSC 1.1) matches any number of parts: `/param//*` matches `/param/gain` and
`/param/eq/band0/q`.

`osc::Router` holds handlers under such patterns and hands every message of a packet to every
handler whose pattern matches its address, on the calling thread. Handlers are added during
setup; `dispatch()` allocates nothing itself.

It is not core's `thl::Dispatcher`. That one finds listeners by an exact event name, hands
them a string payload, takes its event and payload as `std::string` (so a caller with an
address inside a packet allocates for every call), and holds a mutex while its listeners run.
OSC needs address-pattern matching, typed messages that arrive with the sender's endpoint, and
a receive path that allocates nothing.

```cpp
thl::net::osc::Router router;
router.add("/status", [&](const thl::net::osc::MessageView&, const thl::net::Endpoint& from) {
    reply_status(from);
});
```

### The State bridge

`osc::StateOscBridge` maps every State path onto an address below a prefix, one part per path
segment: `/param/crank/normal_rpm 80` sets `crank.normal_rpm`.

| Request | Reply / effect |
|---|---|
| `/param/a/b <value>` | sets `a.b` |
| `/param/get <path>` | `/param/value <path> <value>` to the sender |
| `/param/dump` | one `/param/value` per parameter to the sender |
| `/param/subscribe`, `/param/unsubscribe` | the sender gets every later change as `/param/value`, or no longer |
| anything wrong | `/param/error <path> <reason>` to the sender |

A value is taken in the type of its parameter: a number for a double, float or int parameter
(an int is truncated, as State does), a number or `T`/`F` for a bool, a string for a string.
A number outside the range of the parameter's definition is refused (`out of range`); a
periodic range wraps it. The comparison is in float, the precision a `Range` stores its
bounds in, so the double 0.025 is inside a range that starts at 0.025. A parameter created
from a value alone has the default range 0..1, so parameters that are set over OSC are created
with a definition. Replies carry the parameter's own type (`d`, `f`, `i`, `T`/`F`, `s`).

```cpp
// Answers from the port the requests come to (see "Replying from the listening port").
thl::net::osc::StateOscBridge bridge(state, receiver);  // prefix "/param"
bridge.set_read_only([](std::string_view path) { return is_startup_parameter(path); });
bridge.attach(router);
router.add("/param/save", [&](const auto&, const auto&) { save(state); });
```

Read-only paths are refused with `read-only` and can still be read. An address below the
prefix that is no parameter is answered with `unknown path` unless another handler of the
router matches it, so an application puts its own commands there, as `/param/save` above.
The reply addresses `value` and `error` are never answered, so two bridges cannot keep
answering each other.

Threads: requests are handled on the dispatching thread, the receiver's, which the bridge
registers with the State before it reads. Subscribers are told from the thread that changed
the value, through a State listener. The audio thread writes through `ParameterHandle::store()`,
which notifies nobody, so the bridge never sends from it. The State and the sender must
outlive the bridge, and the bridge every dispatch through a router it is attached to.
Destroy the bridge only after the receiver has stopped and while no other thread writes to the
State: removing a State listener does not wait for a notification running on another thread.
With the receiver as the sender, that order is: construct the receiver before the bridge,
`stop()` it, destroy the bridge, then the receiver.

## HTTPS asset delivery

`Sha256` (always built with Net, `thl::net::Sha256`) hashes a buffer, a stream or a file.
`http::Client` (`TANH_NET_HTTP`, `tanh/net/http/Client.h`) downloads over the platform's HTTP
stack (NSURLSession on Apple, libcurl on
Linux, WinHTTP on Windows, `java.net.HttpURLConnection` on Android; elsewhere every request
reports `http::Status::Unsupported`), with `Range` resume, progress and cancellation; validation
uses the system trust store. `Sha256` verifies what arrives, and `http::AssetStore`
(`tanh/net/http/AssetStore.h`) installs a
versioned file set, verified and atomically, into `<root>/<id>/<version>/`, for model or
sample packs too large to bundle. On Android, `http::set_android_java_vm()` (`tanh/net/http/Android.h`) must be called once at
startup.
