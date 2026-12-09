tanh-lib
========

Modular, real-time-safe C++20 audio library. Independently buildable
components, all in namespace ``thl``:

- **tanh::Core** — Dispatcher, Logger (with a real-time path), RCU, lock-free
  queue, generic buffers, header-only WAV decoder, a fixed-rate control loop, undo history
- **tanh::Parameters** — parameter definitions, ranges, modulation scopes and
  lookup errors, shared by State and Modulation
- **tanh::State** — hierarchical parameter storage with RCU lock-free reads,
  JSON serialization and undo of parameter changes
- **tanh::DSP** — processors, effects, filters, sample player / looper,
  slicing, pitch banks, granular engine, Rings resonator model (also available
  alone as ``tanh::Resonator``)
- **tanh::Modulation** — modulation matrix with change-point sub-blocking; reads
  any host's parameters; records and loops motion
- **tanh::AudioIO** — audio device I/O over miniaudio (desktop, iOS, Android),
  multitrack recording and export
- **tanh::Net** — networking: UDP, OSC 1.0 with a State bridge, verified HTTPS
  asset delivery (off by default)
- **tanh::Link** — Ableton Link session and Link Audio (``TANH_BUILD_LINK``,
  off by default)
- **tanh::Midi** — MIDI 1.0 and MIDI 2.0 as Universal MIDI Packets, device
  input (macOS, iOS, Android) and a lock-free queue to the audio thread
- **tanh::Peripherals** — GPIO switches and I2C sensors (AS5600 angle) on
  Linux; crank position, motion and speed (``TANH_BUILD_PERIPHERALS``, off by
  default)

Platforms: macOS 12+, iOS 14+, Android, Linux, Windows, WebAssembly.

.. toctree::
   :maxdepth: 1
   :hidden:
   :caption: Contents:

   getting_started
   components
   realtime_safety
   symbol_visibility
   change_points
   modulation
   routing_chain
   host_parameters
   transport
   motion_recording
   undo
   sampler
   slicing
   pitch
   saturation
   audio_io
   recording
   midi
   net
   peripherals
   api/index
   changelog
   contributing
   license

Where to start
--------------

New to tanh-lib? :doc:`getting_started` covers building, consuming the CMake
package and running the tests.

:doc:`components` describes the library targets and how they depend on each
other; :doc:`realtime_safety` lists the rules every ``process()`` path follows.
:doc:`change_points` shows, with an interactive figure, how a processor renders a
block in pieces that start where its modulated parameters change.
:doc:`symbol_visibility`, :doc:`modulation` and :doc:`audio_io` are the design
notes that used to live in the README. :doc:`host_parameters` drives the
matrix from a host's parameter store; :doc:`transport` covers musical time
(``TransportInfo``, host/internal/Link clocks) and Ableton Link;
:doc:`motion_recording` records and loops gestures (a slider, an XY pad); :doc:`undo` makes parameter edits undoable. :doc:`sampler`, :doc:`slicing` and :doc:`pitch` describe the sample playback
components, :doc:`saturation` the oversampled saturator, :doc:`midi` the internal MIDI format, :doc:`net` networking: UDP, OSC with the
State bridge and HTTPS asset delivery, :doc:`peripherals` the switches and angle sensors of an
installation.

The :doc:`api/index` is generated from the public headers under
``include/tanh/``.
