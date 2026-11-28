# OSC

`tanh::Osc` (`include/tanh/osc/`, namespace `thl::osc`) speaks Open Sound Control 1.0 over
UDP: a codec, address-pattern matching, a router, a UDP receiver and sender, and a bridge
that makes the parameters of a `thl::State` settable and readable from any OSC controller
(TouchOSC, Open Stage Control, a script). It is off by default (`TANH_BUILD_OSC`), depends on
Core, and links State when State is built. The transport is POSIX sockets on Linux, macOS,
iOS and Android and Winsock on Windows; under Emscripten only the codec and the router
are built.

OSC is implemented here rather than through liblo: parsing allocates nothing, no thread runs
but the receiver's, and no library beyond the system's socket API is linked.

## The codec

`MessageView::parse()` takes the bytes of one message and checks all of it once: an address
that starts with `/`, the `,` before the type tags, every string terminated and padded with
zeros to four bytes, every argument inside the bytes and none left over. The view then reads
the arguments without any further checks, and without allocating; it points into the bytes,
which must outlive it.

```cpp
const auto message = thl::osc::MessageView::parse(bytes);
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
const auto packet = thl::osc::MessageBuilder(buffer)
                        .address("/status")
                        .add("recording")
                        .add(12.5f)
                        .finish();
if (packet) { sender.send(to, *packet); }  // nullopt: it did not fit
```

## Address patterns and the router

`pattern_matches(pattern, address)` implements the matching of OSC 1.0: `?` matches one
character, `*` any sequence, `[a-z]` and `[!abc]` one character of a class, `{foo,bar}` one of
the strings. None of them matches `/`, so a pattern matches part by part. In addition, `//`
(from OSC 1.1) matches any number of parts: `/param//*` matches `/param/gain` and
`/param/eq/band0/q`.

`Router` holds handlers under such patterns and hands every message of a packet to every
handler whose pattern matches its address, on the calling thread. Handlers are added during
setup; `dispatch()` allocates nothing itself.

It is not core's `thl::Dispatcher`. That one finds listeners by an exact event name, hands
them a string payload, takes its event and payload as `std::string` (so a caller with an
address inside a packet allocates for every call), and holds a mutex while its listeners run.
OSC needs address-pattern matching, typed messages that arrive with the sender's endpoint, and
a receive path that allocates nothing.

```cpp
thl::osc::Router router;
router.add("/status", [&](const thl::osc::MessageView&, const thl::osc::Endpoint& from) {
    reply_status(from);
});
```

## UDP

`UdpReceiver` binds a port in its constructor (it throws when it cannot; port 0 takes any free
one, see `port()`), and `start()` runs a thread that hands each datagram to its handler with
the sender's `Endpoint`. The receive buffer is fixed (64 KiB): no allocation per datagram.
`UdpSender::send()` sends a datagram to an `Endpoint`, IPv4 or IPv6, and may be called from
several threads.

```cpp
thl::osc::UdpReceiver receiver(9000);  // every IPv4 interface; "::" for IPv6 too
thl::osc::UdpSender sender;
receiver.start([&](std::span<const std::byte> packet, const thl::osc::Endpoint& from) {
    router.dispatch(packet, from);
});
```

A reply goes to the endpoint the request came from, so a client that wants answers listens on
the port it sends from.

## The State bridge

`StateOscBridge` maps every State path onto an address below a prefix, one part per path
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
bounds in, so the double 0.025 is inside a range that starts at 0.025. A parameter created from a value alone has the default range 0..1,
so parameters that are set over OSC are created with a definition. Replies carry the
parameter's own type (`d`, `f`, `i`, `T`/`F`, `s`).

```cpp
thl::osc::StateOscBridge bridge(state, sender);  // prefix "/param"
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
