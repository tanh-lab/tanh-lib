Components
==========

tanh-lib is a set of independently buildable library targets. Each is an
``add_library`` of its own, exported as ``tanh::<Component>`` both in-tree and
from the installed package, and enabled by a ``TANH_BUILD_<COMPONENT>`` option
(Parameters has none: it is built with State or Modulation).
Everything lives in namespace ``thl``, inside the inline ABI namespace
``thl::v<major>_<minor>`` (``TANH_ABI_NAMESPACE``), so that two copies of
tanh-lib in one process stay apart; code spells ``thl::`` (see
:doc:`symbol_visibility`). The core is defined by ``tanh_add_core_library()``
(``cmake/core-library.cmake``), which an embedder also uses for a private copy.

.. graphviz::
   :align: center

   digraph components {
       rankdir = BT;
       node [shape=box, style="rounded,filled", fillcolor="#eef3fb", fontname="Helvetica", fontsize=11];
       edge [color="#5b6b82", arrowsize=0.7];

       core       [label="tanh::Core\nDispatcher, Logger, RCU,\nLockFreeQueue, Buffer, WavReader,\nControlLoop, History"];
       parameters [label="tanh::Parameters\ndefinitions, ranges,\nscopes, lookup errors"];
       state      [label="tanh::State\nhierarchical parameters,\nRCU reads, JSON, StateHistory"];
       dsp        [label="tanh::DSP\nprocessors, effects, sampler,\nslicing, granular, Rings resonator"];
       modulation [label="tanh::Modulation\nmodulation matrix,\nchange-point sub-blocking"];
       audio_io   [label="tanh::AudioIO\ndevice I/O over miniaudio"];
       net        [label="tanh::Net\nUDP, OSC 1.0, State bridge,\nhttp::Client, http::AssetStore"];
       graph_node [label="tanh::Graph\nprocessor graph,\nlatency compensation"];
       midi       [label="tanh::Midi\nUniversal MIDI Packets,\ndevice input, InputQueue"];
       peripherals [label="tanh::Peripherals\nGPIO, I2C, AS5600,\nAngleTracker, ToggleSwitch"];
       link       [label="tanh::Link\nLinkSession (Ableton Link)", style="rounded,dashed"];

       parameters -> core;
       state -> parameters;
       dsp -> core;
       audio_io -> core;
       net -> core;
       net -> state [style=dashed, label="optional", fontsize=9];
       modulation -> parameters;
       modulation -> state [style=dashed, label="optional", fontsize=9];
       midi -> core;
       peripherals -> core;
       graph_node -> core;
       graph_node -> dsp;
       modulation -> dsp;
       link -> dsp;
   }

Core
----

``tanh::Core`` (``include/tanh/core/``, ``src/core/``) is the foundation the
other components build on:

- :cpp:class:`thl::Dispatcher` — event messaging between subsystems
- ``thl::Logger`` — leveled logging with pluggable sinks and a
  real-time path, ``thl::Logger::rt``, that never allocates or blocks
- :cpp:class:`thl::RCU` — lock-free read-copy-update for data the audio thread
  reads while another thread replaces it. A writer publishes in one call
  (``update()``, ``replace()``) or in two steps: ``stage_update()`` /
  ``stage_replace()`` do everything that can fail, ``commit()`` cannot fail and
  allocates nothing, so a change that spans several RCUs is staged in full and
  then committed in full
- :cpp:class:`thl::core::LockFreeQueue` — a bounded lock-free MPMC queue
- :cpp:class:`thl::core::Buffer`, :cpp:class:`thl::core::BufferView`,
  :cpp:class:`thl::core::RingBuffer`, :cpp:class:`thl::core::MemoryBlock` —
  header-only containers with no dependency on the logger, so a permissively
  licensed consumer can embed them unchanged
- ``read_wav`` (``WavReader.h``) — a header-only WAV decoder
- :cpp:class:`thl::core::Thread` — an OS thread with a requested
  :cpp:struct:`thl::core::ThreadPolicy`: a portable level
  (:cpp:enum:`thl::core::ThreadPriority`, Background to RealTime, one ladder
  per OS) with Linux and Apple fields, checked whole before it is applied
  (refused, never clamped) and read back with ``Thread::current_state()``; a
  RealTime the OS refuses runs at VeryHigh (on macOS and iOS a thread that
  already has a time constraint keeps it)
- :cpp:class:`thl::core::ControlLoop` — a fixed-rate loop for control code on
  the calling thread (:ref:`core-control-loop`)
- :cpp:class:`thl::History` — a linear undo / redo history of steps, for one
  control thread; entries are pushed after their change happened (see
  :doc:`undo`)

Core links no platform system library by default; the Linux journald sink is
opt-in through ``TANH_WITH_JOURNALD``. Allocation failure in the containers
throws ``std::bad_alloc``; contract violations ``assert``.

.. _core-control-loop:

The control loop
~~~~~~~~~~~~~~~~

:cpp:class:`thl::core::ControlLoop` runs control code (reading sensors, running
a state machine) at a fixed rate on the calling thread and stops from a signal
handler. It needs nothing but Core's clock, so it is Core's; :doc:`peripherals`
reads switches and angle sensors on it.

.. code-block:: cpp

   #include <tanh/core/ControlLoop.h>

   #include <csignal>

   namespace {
   thl::core::ControlLoop* g_loop = nullptr;
   void on_signal(int) { g_loop->request_stop(); }  // one lock-free store
   }

   thl::core::ControlLoop loop(std::chrono::milliseconds(4));
   g_loop = &loop;
   std::signal(SIGINT, on_signal);
   std::signal(SIGTERM, on_signal);

   loop.run([&](double now_s) {
       read_inputs(now_s);  // the sensors, the switches, the state machine
   });

``run()`` calls the tick on a grid of absolute deadlines (``period`` apart from
the first tick), so neither the tick's duration nor the scheduler's wake-up
latency makes the rate drift. ``now_s`` is ``thl::core::uptime_ns()`` in
seconds. A tick that runs past the next deadline is not made up by ticks in a
burst: the deadlines it missed are skipped and counted in ``overruns()``.
``set_period()`` applies from the next tick. ``request_stop()`` is safe in a
signal handler; ``run()`` returns after the current tick, or within 10 ms when
it is between ticks.

The loop is as precise as the platform's sleep: well under a millisecond on
Linux and macOS when the machine is idle. On a loaded machine a wake-up can come
several periods late (4 to 12 ms behind a 4 ms grid on a busy macOS CI runner);
the deadlines it misses are skipped and counted as a slow tick's are. Windows sleeps in steps of its 15.6 ms default timer, which
would turn a 4 ms loop into a 64 Hz one with three overruns per tick, so there
``run()`` waits on a high-resolution waitable timer (Windows 10 1803 and later,
about 0.5 ms). That timer leaves the system-wide timer resolution alone, unlike
``timeBeginPeriod()``; older Windows falls back to the default timer. Under
Emscripten it builds and runs too, but ``run()`` blocks the thread it is called
on, as any sleep there does: in a browser, call it from a worker, not from the
main thread.

Parameters
----------

``tanh::Parameters`` (``include/tanh/parameters/``) describes a parameter
independently of where its value is stored:
:cpp:struct:`thl::ParameterDefinition` (type, ``Range``, flags, formatters),
the modulation scope it belongs to and the lookup errors
(:cpp:class:`thl::ParameterNotFoundException`,
:cpp:class:`thl::ParameterTypeMismatchException`). State and Modulation both
depend on it, so Modulation builds without State. It has no option of its own:
it is built whenever State or Modulation is. Depends on Core.

State
-----

``tanh::State`` (``include/tanh/state/``) stores parameters in a hierarchy
addressed by dot-separated paths such as ``"oscillator.frequency"``. Reads are
RCU-protected, so the audio thread can look a value up without taking a lock;
numeric parameter types (``double``, ``float``, ``int``, ``bool``) are fully
real-time safe. Depends on Core and Parameters.

Saving and restoring goes through nlohmann_json. Two writers, one reader:

- :cpp:func:`thl::State::values_to_json` writes the values as a nested object,
  one level per path segment (``{"eq": {"bass": 7}}``): the form to save.
- :cpp:func:`thl::State::to_json` writes an array with one record per parameter
  (``[{"key": "eq.bass", "value": 7, "definition": {...}}]``): the form for a
  user interface that builds its controls from the definitions.
- :cpp:func:`thl::State::from_json` reads both back, and an object with whole
  paths as keys. It writes only the parameters that are named, so one group is
  restored the same way (``values_to_json("engine0")``), and it checks every
  entry before it writes the first: a call that throws changes nothing.

.. code-block:: cpp

   const std::string saved = state.values_to_json().dump();
   // ... later, in a version of the program that may have other parameters
   const auto report = state.from_json(nlohmann::json::parse(saved), nullptr,
                                       thl::State::JsonMode::Lenient);
   // report.m_skipped: keys that are no parameter any more

``JsonMode::Strict`` (the default) throws for a key that is no parameter and for
a value that does not fit; ``Lenient`` skips those and lists them. JSON text has
no NaN and no infinity: such a value is written as ``null``, and a ``null``
leaves its parameter as it is.

Every parameter also says where it is saved, with
:cpp:enum:`thl::Persistence` on its definition (``.persistence(...)``):
``Preset`` (the default: presets and sessions), ``Session`` (a DAW project or an
app's last session, never a preset), ``Application`` (once per machine) or
``Transient`` (never). The State only tags and filters; what each scope means on
disk is the application's. ``values_to_json()`` and ``from_json()`` take a
:cpp:class:`thl::PersistenceSet` of the scopes to write or read (default: all):

.. code-block:: cpp

   state.create("ui.view.tab", thl::ParameterDefinition::make_int("Tab", range, 0)
                                   .persistence(thl::Persistence::Session));

   const auto preset = state.values_to_json("", {thl::Persistence::Preset});
   const auto session =
       state.values_to_json("", {thl::Persistence::Preset, thl::Persistence::Session});

   // Loading a preset leaves session values alone, even if the file has some:
   const auto report = state.from_json(preset, nullptr, thl::State::JsonMode::Lenient,
                                       {thl::Persistence::Preset});
   // report.m_excluded: keys of other scopes, left as they were

For host automation on the audio thread,
:cpp:func:`thl::ParameterHandle::store_as_host_change` writes like ``store()``
and also marks the value as changed from outside for a ModulationMatrix, as a
write through the State does; listeners are notified later, off the audio thread.

:cpp:class:`thl::StateHistory` records the parameter changes of a State as
steps of a :cpp:class:`thl::History`: a lone write, a gesture or everything
inside a ``History::Scope`` is one step, and an undo writes every value of the
step before it notifies. :doc:`undo` has the rules.

DSP
---

``tanh::DSP`` (``include/tanh/dsp/``) holds the processors: synth voices,
effects, filters, analysis helpers and the Rings resonator model, which is also
available as the separate ``tanh::Resonator`` target for consumers that only
need it. Processors inherit :cpp:class:`thl::dsp::BaseProcessor` and follow the
``prepare()`` / ``process()`` contract; ``process_modulated()`` splits a block
at change points for sample-accurate automation.

Sample playback is split into components usable on their own:

- ``thl::dsp::sampler`` — :cpp:class:`thl::dsp::sampler::SamplePlayer`, a
  varispeed player / looper with click-free loop crossfades, zero-crossing
  snap and reverse playback, plus its building blocks (see :doc:`sampler`)
- ``thl::dsp::slicing`` — :cpp:struct:`thl::dsp::slicing::SliceMap` and the
  offline :cpp:class:`thl::dsp::slicing::TransientSlicer` (see :doc:`slicing`)
- ``thl::dsp::pitch`` — :cpp:class:`thl::dsp::pitch::PitchBank`, pitch-shifted
  copies of a sample (see :doc:`pitch`)
- ``thl::dsp::granular`` — :cpp:class:`thl::dsp::granular::GrainEngine`, a
  standalone granulator, and ``GrainProcessorImpl``, a voice that composes the
  engine and the player behind a parameter enum

Among the effects, :cpp:class:`thl::dsp::fx::SaturatorImpl` is an asymmetric tanh
waveshaper, level-compensated, oversampled 2x or 4x through
:cpp:class:`thl::dsp::utils::Oversampler` and antiderivative anti-aliased (see
:doc:`saturation`).

Depends on Core; Signalsmith Stretch is fetched and linked privately for the
pitch banks.

Modulation
----------

``tanh::Modulation`` (``include/tanh/modulation/``) routes modulation sources
(LFOs, UI-driven input queues and any other
:cpp:class:`thl::modulation::ModulationSource`) to DSP parameters through the
:cpp:class:`thl::modulation::ModulationMatrix`. The matrix records change
points per block and drives the processors' sub-blocking. It reads parameters
through a :cpp:class:`thl::modulation::ParameterBackend`, so a host binds its
own parameter store (:doc:`host_parameters`); with State built, a matrix can
also be built straight from a :cpp:class:`thl::State`. See :doc:`modulation`
for the input-event design.
Depends on Core, Parameters and DSP; on State when it is built.

AudioIO
-------

``tanh::AudioIO`` (``include/tanh/audio-io/``) is the cross-platform audio
device layer over miniaudio: device enumeration, playback, capture and duplex
streams through :cpp:class:`thl::AudioDeviceManager`, with
platform-specific code for iOS and Android; the backends it tries can be chosen
(``thl::AudioBackend``). See :doc:`audio_io` for that and the Android
Bluetooth notes. It also records: ``audio_io::MultitrackRecorder`` writes several
tracks to aligned WAV files without file I/O on the audio thread, and the take it
leaves can be mixed down and exported; see :doc:`recording`. Depends on Core.

Net
---

``tanh::Net`` (``include/tanh/net/``) is the networking component. Off by default
(``TANH_BUILD_NET``) so nothing that embeds ``tanh::Core`` inherits a network stack. UDP is
always part of it; OSC and HTTP are on by default and can be left out one by one:

- UDP, always built with Net (not under Emscripten):
  :cpp:class:`thl::net::UdpReceiver` and :cpp:class:`thl::net::UdpSender` over POSIX
  sockets, Winsock on Windows, with :cpp:struct:`thl::net::Endpoint`; and
  :cpp:class:`thl::net::Sha256`, always built too.
- OSC 1.0 (``TANH_NET_OSC``), implemented here rather than through liblo:
  :cpp:class:`thl::net::osc::MessageView` parses a message without allocating,
  :cpp:func:`thl::net::osc::for_each_message` walks bundles,
  :cpp:class:`thl::net::osc::MessageBuilder` writes into a caller's buffer, and
  :cpp:func:`thl::net::osc::pattern_matches` and :cpp:class:`thl::net::osc::Router` route by
  address pattern. With State, :cpp:class:`thl::net::osc::StateOscBridge` maps State paths
  onto addresses (``/param/crank/normal_rpm 80``), answers ``get`` and ``dump`` and sends
  changes to subscribers.
- HTTPS asset delivery (``TANH_NET_HTTP``, ``thl::net::http``):
  :cpp:class:`thl::net::http::Client` (GET to a file or string, ``Range`` resume, progress
  with cancellation) over the platform HTTP stack and
  :cpp:class:`thl::net::http::AssetStore` for the install, verified with ``Sha256``
  and atomic, into ``<root>/<id>/<version>/``. ``TANH_NET_ENABLED`` alone no longer implies
  it: ``TANH_NET_HTTP_ENABLED`` does.

See :doc:`net`. Depends on Core; on State when OSC and State are built.

Link
----

``tanh::Link`` (``include/tanh/link/``) wraps one Ableton Link session,
:cpp:class:`thl::link::LinkSession`: the Link C++ SDK on macOS, Linux and
Windows, LinkKit on iOS. The audio side,
:cpp:class:`thl::dsp::transport::LinkTransportClock`, lives in DSP and talks to
the session through the ``LinkBackend`` seam, so it is testable without the
SDK. Off by default (``TANH_BUILD_LINK``) because Link brings its own licence
terms (GPLv2+ or proprietary). See :doc:`transport`. Depends on DSP.

Graph
-----

``tanh::Graph`` (``include/tanh/graph/``) runs ``BaseProcessor`` nodes as one
processor: :cpp:class:`thl::graph::Graph` is edited on the control thread and
handed to the audio thread at ``commit()`` with a short fade, nests, mixes each
node's sources and blends its wet signal, and compensates latency: the faster
inputs of every node and a node's dry path are delayed to match each node's
``latency_samples()``, and the graph reports its own. A bypassed node coming
back is ``reset()``. Off by default (``TANH_BUILD_GRAPH``). Depends on Core and
DSP.

Midi
----

``tanh::Midi`` (``include/tanh/midi/``) is the form MIDI has inside tanh-lib:
every message is a Universal MIDI Packet (:cpp:struct:`thl::midi::Ump`), MIDI 1.0
at its own resolution and MIDI 2.0 alike. :cpp:class:`thl::midi::Midi1StreamParser`
turns a MIDI 1.0 byte stream into packets, :cpp:func:`thl::midi::convert_to_midi1`
gives code that only wants MIDI 1.0 plain short messages back, and
:cpp:class:`thl::midi::InputQueue` carries timestamped packets from the receive
threads to the audio thread without locks. :cpp:class:`thl::midi::DeviceManager`
lists and opens the MIDI inputs of the machine and follows hot-plugging (CoreMIDI
on macOS and iOS, ``android.media.midi`` on Android). :cpp:class:`thl::AudioMidiProcessor`
is the engine interface a host calls with a block's audio and its events, and
:cpp:class:`thl::AudioMidiCallback` is that host for an app: it runs an engine from the
audio device and the MIDI inputs, the events aligned with the audio to the sample. See
:doc:`midi`. Depends on Core.

Peripherals
-----------

``tanh::Peripherals`` (``include/tanh/peripherals/``) reads the physical controls
of an installation on Linux: :cpp:class:`thl::peripherals::GpioInput` and
:cpp:class:`thl::peripherals::I2cDevice` over the GPIO and i2c-dev character
devices, :cpp:class:`thl::peripherals::As5600` (a magnetic angle sensor, with
its filters) and
:cpp:class:`thl::peripherals::ToggleSwitch` (a GPIO line on its own thread, or a
virtual switch). :cpp:class:`thl::peripherals::AngleTracker` turns raw angles
into position, motion and speed and calibrates an off-centre magnet. They are
read on Core's :cpp:class:`thl::core::ControlLoop` (:ref:`core-control-loop`).
The hardware classes build everywhere and throw off Linux. See
:doc:`peripherals`. Off by default (``TANH_BUILD_PERIPHERALS``). Depends on
Core.

Platforms
---------

macOS 12+, iOS 14+, Android, Linux, Windows and WebAssembly (Emscripten).
``cmake/tanh/platform.cmake`` resolves the target into ``TANH_OPERATING_SYSTEM``
and ``TANH_BINARY_FORMAT`` and defines exactly one ``THL_PLATFORM_*`` macro,
which ``tanh::Core`` carries as a public compile definition.

Licenses
--------

Core is Apache-2.0; every other component is AGPL-3.0, and ``TANH_BUILD_LINK``
adds Ableton Link's own terms. See :doc:`license`.
