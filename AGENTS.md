# AGENTS.md

This file provides guidance to coding agents working in this repository.

## Git Commits

Never add a `Co-Authored-By` trailer to commit messages.

## Project Overview

tanh-lib is a modular, real-time-safe C++20 audio library with independently buildable components. Namespace: `thl`. Platforms: macOS (12.0+), iOS (14.0+), Android, Linux, Windows.

## Build Commands

```bash
just build                    # Configure + build desktop debug (cmake preset desktop-debug)
just test                     # Build + run all tests via ctest
just test-filter PATTERN      # Run tests matching a pattern
just test-audio               # Run AudioIO tests only
just test-hardware            # Run hardware-dependent tests (requires audio devices)
just test-android-midi        # Run the Android MIDI backend on a device/emulator (virtual MIDI devices)
just format                   # clang-format all source files
just format-check             # Check formatting without modifying
just tidy                     # Run clang-tidy on src/
just tidy-fix                 # Run clang-tidy with auto-fix
just clean                    # Remove all build directories
just build-release            # Build release variant
just docs                     # Build the docs (Doxygen + Sphinx) into build/docs/docs/sphinx/html
```

Direct CMake:
```bash
cmake --preset desktop-debug
cmake --build --preset desktop-debug --parallel
ctest --preset desktop-debug
```

Run a single test binary directly:
```bash
./build/desktop/Debug/test/dsp/test_dsp --gtest_filter="TestSuite.TestName"
```

## Architecture

Library targets with inter-component dependencies:

- **tanh_core** (`src/core/`, `include/tanh/core/`) — Dispatcher (event messaging), Logger (with RT-safe `Logger::rt` path), RCU (lock-free read-copy-update), `LockFreeQueue` (bounded lock-free MPMC), generic buffers, header-only WAV decoder (`WavReader.h`), `ControlLoop` (`ControlLoop.h`: a fixed-rate loop for control code on the calling thread, absolute deadlines, missed ticks skipped and counted, `request_stop()` async-signal-safe; on Windows it sleeps on a high-resolution waitable timer; its timing tests check every tick against the deadline grid, read through `overruns()` in the tick (never before its deadline, a deadline skipped only once it has passed, never made up), and compare the wake-up latency with `sleep_for()` on a second thread, never with a fixed bound, because a loaded runner wakes the loop several periods late (macOS CI: 4 to 12 ms behind a 4 ms grid)), `History` (linear undo / redo of steps of already-applied entries, one control thread, no lock; recorders flushed around steps, undo, redo and `mark_clean()`; tests `History.*`). Foundation for all other components.
- **tanh_parameters** (`src/parameters/`, `include/tanh/parameters/`) — What a parameter is (`ParameterDefinition`, `Range`, `ModulationScope`) and the lookup errors, shared by State and Modulation. No option: built with either. Depends on core. Apache-2.0 (every file has the SPDX header; it may include only Core).
- **tanh_state** (`src/state/`, `include/tanh/state/`) — Hierarchical parameter storage with dot-separated paths (e.g. `"oscillator.frequency"`). RCU-protected reads for real-time safety. JSON via nlohmann_json: `values_to_json()` (nested object, the form to save) and `to_json()` (array of records with definitions, for a UI) write, `from_json()` reads both and checks every entry before it writes the first; keep the round trip (`StateJsonRoundTrip.*`). Each definition has a `Persistence` (`Preset` default, `Session`, `Application`, `Transient`); `values_to_json()` and `from_json()` take a `PersistenceSet` to save or load only some scopes (`StatePersistence.*`); `to_json()` always writes every scope. `StateHistory` records parameter changes of the recorded scopes as `History` steps (lone write, gesture, or everything inside a `History::Scope`; it keeps its own copy of the last values, since a listener sees only the new value) and applies an undo by writing all values silently, then notifying each once; keep that order (`StateHistory.*`). Guide: `docs/sphinx/undo.md`. Depends on core, parameters.
- **tanh_dsp** (`src/dsp/`, `include/tanh/dsp/`) — DSP processors (synth, effects, granular, Rings resonator model). All processors inherit `BaseProcessor` with `prepare()`/`process()` interface. Modulation via change points for sample-accurate automation. Transport clocks (`TransportClock`, host, internal, Link over the `LinkBackend` seam) and `TransportInfo`. Depends on core. Licensed per file: `BaseProcessor`, `utils/Resampler`, all of `transport/`, `probe/Probe`, and `utils/{DelayProcessor, Mixer, SmoothedValue, DynamicDelayLine, DspMath}` are Apache-2.0 (SPDX header; they may include only Core and each other), everything else is AGPL-3.0.
- **tanh_modulation** (`src/modulation/`, `include/tanh/modulation/`) — Modulation matrix routing sources (LFO, etc.) to DSP parameters. Change-point-driven sub-blocking. Reads parameters through a `ParameterBackend` (`StateParameterBackend` when State is built). `BlockProcessor`s run once per block with the transport. `MotionRecorder` keeps no undo of its own: `set_history()` makes its lane changes steps of a core `History` (one take, one step; `MotionRecorderHistory.*`), and nothing of that runs on the audio thread. Depends on core, parameters, dsp; state optional.
- **tanh_audio_io** (`src/audio-io/`, `include/tanh/audio-io/`) — Cross-platform audio device I/O over miniaudio. Platform-specific code for iOS (.mm) and Android. Recording: `WavStreamWriter` (WAV block by block, 16/24-bit and float, staged and renamed on close), `MultitrackRecorder` (the audio thread copies each track into a ring, one writer thread writes one file per track; a block without room is dropped from every track and written as silence in every file, so the tracks stay aligned — keep that invariant: every accepted block puts the same number of frames into every ring of the take's tracks; which prepared tracks a take records is chosen in `begin_take()`), `Take` + `take.json` (the manifest, the one place AudioIO uses nlohmann_json, build-tree only) and `export_mixdown()` / `export_track()` / `export_tracks()`. `AudioFileSink` is the one-signal recorder; its `process()` does no file I/O either. The recorder knows nothing about the transport: `dsp::transport::RecordSchedule` (header-only, in DSP) decides which samples belong to a take so it is whole bars, and the application passes its window and timing on. Guide: `docs/sphinx/recording.md`. `AudioDeviceManager::xrun_counts()` counts the xruns miniaudio's ALSA backend logs (`src/audio-io/AlsaXrunLog.h`, pinned to miniaudio 0.11.24 by a `static_assert`: check the two messages again before moving miniaudio; `AlsaXrunHook.*` drives it on a `ma_log` of its own, compiling miniaudio's core in `test/audio-io/miniaudio_core.cpp` when tanh_audio_io is shared); `late_callback_count()` adds up how far the callbacks fall behind (`src/audio-io/XrunMonitor.h`, `XrunMonitor.*` on a fake clock); on ALSA playback and duplex devices, right before miniaudio writes a callback's frames, the manager puts the playback writes back ahead of the hardware pointer if they fell behind (`src/audio-io/AlsaPlaybackLead.h`, #156: miniaudio starts the PCM on an empty ring and never stops it), every correction but the first one after a start counted as an underrun (`AlsaPlaybackLead.*` / `AlsaPlaybackLeadTest.*` on a PCM of the test's own; on a card `HardwareTests.DISABLED_AlsaPlaybackWritesStayAheadOfTheHardware`, after touching it run on the phonograph's Pi with its service stopped). Why and what each backend reports: `docs/sphinx/audio_io.md`, "Counting xruns". Depends on core.
- **tanh_net** (`src/net/`, `include/tanh/net/`) — Networking. Off by default (`TANH_BUILD_NET`); `TANH_NET_HTTP` and `TANH_NET_OSC` (both ON) choose its parts, defining `TANH_NET_HTTP_ENABLED` / `TANH_NET_OSC_ENABLED` next to `TANH_NET_ENABLED`, and `tanh/net.h` includes what is built. `Sha256` (always with Net). UDP (always with Net, not under Emscripten): `thl::net::UdpReceiver` (own thread, non-blocking socket after `poll()`, fixed 64 KiB buffer; `send()` from that socket, thread-safe, so replies leave from the listening port, which a client's stateful firewall or NAT requires; the tests check the reply's source port, which loopback would not show otherwise), `UdpSender` (thread-safe, ephemeral port), both `DatagramSender`s (what `StateOscBridge` sends through: give it the receiver), `Endpoint`, `resolve_endpoint()`; POSIX sockets, Winsock on Windows, every platform difference in the shim at the top of `src/net/Udp.cpp`. HTTP (`TANH_NET_HTTP`; the only part that finds libcurl or links a platform HTTP library; `TANH_NET_ENABLED` alone does not imply it): HTTPS asset delivery over the platform HTTP stack in `thl::net::http` (`src/net/http/`, `include/tanh/net/http/`): `http::Client` with its per-platform backend (`src/net/http/Client_<platform>`), `http::AssetStore`, `http::set_android_java_vm()` (`http/Android.h`). General networking (UDP, `Sha256`) lives directly in `thl::net`, each protocol in its own namespace. OSC (`TANH_NET_OSC`, `thl::net::osc`, `src/net/osc/`) — Open Sound Control 1.0, implemented here (no liblo): `MessageView::parse()` checks a whole message once and reads it without allocating (keep it so: `test_net_osc_allocation` counts allocations, and the malformed-input tests run under ASan on exact-size copies), `for_each_message()` walks bundles (checked whole before the first callback, at most `k_max_bundle_depth` deep), `MessageBuilder` writes into a caller's buffer, `pattern_matches()` is OSC 1.0 matching (no wildcard matches '/') plus OSC 1.1's `//`, `Router` matches registered patterns against incoming addresses. `StateOscBridge` (compiled in when State is built; Net then links State) registers `<prefix>//*`: `/param/a/b <value>` sets `a.b` (range-checked in float against the definition, read-only paths refused), `get`/`dump`/`subscribe`/`unsubscribe`, `/param/error <path> <reason>`; an unknown address another handler matches (an application's `/param/save`) is left to it. Guide: `docs/sphinx/net.md`. Depends on core; state optional (OSC's bridge).
- **tanh_link** (`src/link/`, `include/tanh/link/`) — `LinkSession` over the Ableton Link C++ SDK (desktop) or LinkKit (iOS), with Link Audio. Off by default (`TANH_BUILD_LINK`, licence). Depends on dsp.
- **tanh_midi** (`src/midi/`, `include/tanh/midi/`) — MIDI inside the library is Universal MIDI Packets (`Ump`): MIDI 1.0 as type 2 at its own resolution, MIDI 2.0 as type 4. `Midi1StreamParser` (MIDI 1.0 bytes → packets), `UmpByteReader` (big-endian UMP bytes → packets), `convert_to_midi1()` (packets → MIDI 1.0 short messages) and `InputQueue` (lock-free, timestamped, receive threads → audio thread). `DeviceManager` lists/opens inputs and follows hot-plug through a backend per platform (`src/midi/DeviceBackend_<platform>`, selected in CMake; CoreMIDI on macOS/iOS, `android.media.midi` over JNI on Android, a stub elsewhere). The Android backend has a Java half, `android/java/tanhlab/tanhlib/midi/MidiBridge.java`, which the consuming app compiles in (keep rules in `android/consumer-rules.pro`) and which `thl::midi::set_android_java_vm()` binds in `JNI_OnLoad`; its JNI signatures in `DeviceBackend_android.cpp` must match `javap -s` of that class. CTest cannot run it (the emulator suite has no JVM): `test/android/midi/run.sh` (`just test-android-midi`) builds two small APKs with the SDK's own tools, no Gradle, and runs the backend on a device or emulator against virtual MIDI devices — MIDI 1.0, Universal MIDI Packets (API 35+), and hot-plug by installing and uninstalling a second app that is only a device. Run it after touching the Android backend or `MidiBridge.java`; it is not part of CI yet. CoreMIDI only reports device changes on the run loop of the thread that made the process's first CoreMIDI call (any call), so the Apple backend starts a process-lifetime run-loop thread when it is first, keeps one never-disposed MIDI client for all managers of the process (`SharedClient`; a manager owns only its port and virtual input) and logs a warning when a self-check at startup sees no notification come back; the CoreMIDI tests (`CoreMidi.*`, on macOS and in the iOS simulator bundle, whose `test/midi/Info.plist.in` declares the `audio` background mode iOS demands for virtual ports) use virtual ports and need no hardware. On top sits the host boundary: `thl::AudioMidiProcessor` (`process(audio, events)`, one `BlockEvent` list per block with a type tag so parameter events can join later) and the header-only `thl::AudioMidiCallback`, an `AudioIODeviceCallback` that runs such an engine from the hardware; `StreamClock` + `BlockEventCollector` map packet timestamps to sample offsets with a constant delay of one maximum block (`EventPlacement::Immediate` instead puts events at the block start for the shortest delay), and `MidiStreamClock.*` / `AudioMidiCallback.*` pin that alignment to the sample — keep them exact when touching the clock. Above the packets, `EventStream` (once per block: `EventDecoder` → `VoiceAllocator`) turns a block's `BlockEvent`s into `Event`s — floats, MIDI 1.0 and 2.0 alike — and gives every note a voice with three resolved expressions (`Tuning` in semitones, `Pressure`, `Timbre`); MPE zones (RPN 6 or `set_zones()`) are handled there, so nothing downstream knows about MPE. `Monitor` is the lock-free state for a MIDI display and MIDI learn (`last_controller()`). `tanh/modulation/MidiSources.h` (`MidiControllerSource`, `MidiNoteSource`) reads an `EventStream` and belongs to **tanh_modulation**, compiled in only when Midi is built (Modulation then links Midi, as it links State when present): call `stream.process(events, num_samples)` before `matrix.process(num_samples)`. MIDI does not go through `dsp::BaseProcessor`. Depends on core. Licensed per file: `Ump`, `UmpByteReader`, `Event`, `EventDecoder`, `EventStream`, `VoiceAllocator`, `AudioMidiProcessor`, `Midi1Converter` and `Midi1StreamParser` are Apache-2.0 (SPDX header; they may include only Core and each other); the device side (`DeviceManager`, the backends, `InputQueue`, `StreamClock`, `BlockEventCollector`, `Monitor`, `AudioMidiCallback`) is AGPL-3.0.
- **tanh_graph** (`src/graph/`, `include/tanh/graph/`) — `Graph`: `BaseProcessor` nodes run as one processor, edited on the control thread and handed over at `commit()`; latency compensation from each node's `latency_samples()`; a bypassed node coming back is `reset()`. Off by default (`TANH_BUILD_GRAPH`). Depends on core, dsp.
- **tanh_peripherals** (`src/peripherals/`, `include/tanh/peripherals/`) — physical controls of an installation on Linux: `GpioInput` (GPIO uAPI v2 character device, kernel debounce, edge events; requested as a plain input with its bias, left `k_bias_settle_time`, then given the edges and the debounce by `GPIO_V2_LINE_SET_CONFIG_IOCTL` on the same request, so the kernel's debouncer never starts from the old bias's level: keep the two steps; the configurations are `src/peripherals/GpioLineConfig.h`, tested in `GpioLineConfig.*`) and `I2cDevice` (i2c-dev, each register access one combined `I2C_RDWR` transfer), both holding their descriptor in `detail::FileDescriptor` (their moves are its moves, tested on `/dev/null`) and throwing `std::system_error` with the errno, `As5600` (RAW ANGLE, STATUS and the CONF filters by read-modify-write with a read-back; it writes no register but CONF and must never be able to write BURN, 0xFF: `As5600Registers.NeverWritesTheBurnRegister`; it reaches the chip through `I2cRegisters`, which `I2cDevice` implements and the tests fake), `ToggleSwitch` (a `GpioInput` watched on a `core::Thread`, or virtual via `set()`) and `AngleTracker` (pure: unwrapping, `turns()` with the magnet correction removed, `is_moving()` over a 60 ms window through a dead band of ±motion_counts / 2, `rpm()` over one full turn and never across a stop, the calibration fit iterated on the corrected angle); the loop that reads them is Core's `ControlLoop`. The hardware classes compile everywhere and throw `std::runtime_error` off Linux (`THL_PLATFORM_LINUX`); their tests need no device, except `PeripheralsDevice.*` (`test_Devices.cpp`), which skip unless `TANH_TEST_GPIO_CHIP` / `TANH_TEST_GPIO_LINE` / `TANH_TEST_I2C_BUS` name one (run them on a Pi after touching the hardware paths). The desktop presets build the component, so CI covers it. The `AngleTracker` tests replay crank scenarios on a fake clock (stops, a rocking crank, jitter, an off-centre magnet): keep their latencies when touching it. Guide: `docs/sphinx/peripherals.md`. Off by default (`TANH_BUILD_PERIPHERALS`). Depends on core.

Private headers live next to their sources in `src/<component>/`. `include/tanh/<component>/detail/` holds only what public headers need (types of by-value members); it is not API.

## Documentation

`docs/` holds the Doxygen → Breathe → Sphinx site (shibuya theme), published to https://tanh-lab.github.io/tanh-lib/ by `.github/workflows/build_docs_and_deploy.yml` on every push to `main`. `TANH_WITH_DOCS=ON` adds the `sphinx-docs` target (never part of ALL). Design notes and guides live under `docs/sphinx/` (reST or MyST Markdown); the README is a short entry point that links there, so long-form material goes into the docs, not the README. `changelog.rst` includes `CHANGELOG.md`, and `getting_started.rst` includes the README's "### CMake options" table (keep that heading and the "### Consume" heading that ends it). `docs/sphinx/api/class`, `api/struct` and the two `*list.rst` files are generated by breathe-apidoc and gitignored. Public API needs Doxygen comments; the reference is generated from `include/tanh/`.

## Naming Conventions

Enforced by `.clang-tidy`:
- Classes/structs/enums: `PascalCase`
- Methods/functions: `snake_case`
- Member variables: `m_` prefix (`m_sample_rate`)
- Constants: `k_` prefix (`k_max_grains`)
- Enum values: `PascalCase`
- Macros: `ALL_CAPS_WITH_UNDERSCORES`
- Folders: `kebab-case`

## Code Style

Configured in `.clang-format` (Google-based): 100-char line limit, 4-space indent, K&R braces.

`.clang-format`, `.clang-tidy`, `.clangd` and every file under `cmake/tanh/` are installed verbatim from a pinned [tanh-tooling](https://github.com/tanh-lab/tanh-tooling) release (`install.sh` families `clang cmake`), and the `tooling-config` CI job fails on any drift from that pin or on a foreign file in `cmake/tanh/`. Never edit these files by hand; changes go to tanh-tooling. To update: run the installer with the new tag (`curl -fsSL https://raw.githubusercontent.com/tanh-lab/tanh-tooling/vX.Y.Z/install.sh | sh -s -- clang cmake`), commit the rewritten files, and bump the `ref` in `.github/workflows/lint.yml` in the same commit. anira pins the same modules and fetches tanh-lib: both repositories must pin the same tag. See README, "Shared tooling".

When running clang-tidy, use multithreading via `run-clang-tidy` (or the `-j` flag) to parallelize across translation units.

## Platform Detection and System Dependencies

`cmake/tanh/platform.cmake` sets `TANH_OPERATING_SYSTEM`, `TANH_BINARY_FORMAT` (ELF/Mach-O/PE/Wasm), `TANH_IOS_PLATFORM` and `TANH_PLATFORM_COMPILE_DEFINITIONS` — exactly one `THL_PLATFORM_*` define (iOS, Android, macOS, Emscripten, Linux, Windows; Emscripten is resolved before the generic `UNIX` branch), which `tanh_core` carries PUBLIC. Branch on `TANH_OPERATING_SYSTEM` / `TANH_BINARY_FORMAT`, never on `APPLE`/`UNIX`/`WIN32`. `tanh_core` must not link platform system libraries by default: the Linux journald sink is opt-in via `TANH_WITH_JOURNALD` (`THL_WITH_JOURNALD`), and the core containers (`Buffer`, `MemoryBlock`, `RingBuffer`) must stay header-only and free of `Logger` so permissively licensed consumers (anira) can embed `tanh::Core` unchanged. Allocation failure in the containers throws `std::bad_alloc`; contract violations `assert`.

## Install and Export

`cmake/install.cmake` installs the built components and the `tanh` CMake package. Exported target names equal the in-tree aliases (`tanh::Core`, `tanh::State`, ...) via `EXPORT_NAME`; `Config.cmake.in` validates requested components against `TANH_EXPORTED_COMPONENTS`. Keep both in sync when adding a component.

## Symbol Policy

Every component gets `tanh_apply_symbol_policy(<target> EXPORT_PREFIX TANH)` and `tanh_set_export_allowlist(<target> NAMESPACE thl)` (loop in the top-level CMakeLists.txt; the core gets them in `tanh_add_core_library()`): hidden visibility, `TANH_BUILDING`/`TANH_STATIC` driving `TANH_API` (`include/tanh/core/Exports.h`, self-contained — the platform switch is inlined there; `ExportMacros.h` is a deprecated forwarding shim kept for one release), and a generated version script / exports list pinning shared components to `thl::`. Consequences: every class or free function that consumers use needs `TANH_API` (missing decoration = link error on every platform, not only Windows); a type thrown or `dynamic_cast` across the boundary needs it for its typeinfo; a `static`/`thread_local` inside an inline function of an undecorated header template is duplicated per DSO (the RCU registry lives in `src/core/RCU.cpp` for that reason). `test/exports` checks the export tables of every component and of a plugin-shaped module in CTest.

## ABI Namespace

Every declaration lives in the inline namespace `thl::THL_ABI_NAMESPACE` (`TANH_ABI_NAMESPACE`, AUTO = `v<major>_<minor>`), so two tanh-lib copies in one process (a host's and an embedder's private core, e.g. anira's `thl::anira`) share no symbol and no state. Open every namespace as `namespace thl::inline THL_ABI_NAMESPACE[::…] {` (forward declarations too; closing comment `// namespace thl::inline THL_ABI_NAMESPACE[::…]`) and include `<tanh/core/AbiNamespace.h>` directly; `scripts/abi-namespace.py` does both and is idempotent (re-run it after a rebase that adds files, then clang-format what it lists). The value comes from the generated, installed `tanh/core/AbiNamespace.h` that `tanh_add_core_library()` (`cmake/core-library.cmake`, the one definition of the core) writes per core library. `test/abi-namespace` checks it in CTest (nm/dumpbin symbol check, a second core library `tanh_core_b`, the script's `--check`). Objective-C class names get the namespace pasted in (`TanhDownloadDelegate_<ns>`).

## Real-Time Safety

- `process()` methods are marked `TANH_NONBLOCKING_FUNCTION` and must not allocate or block
- Threads must call `ensure_thread_registered()` before RT access to State/StateGroup
- Numeric parameter types (double, float, int, bool) are fully RT-safe; strings may allocate beyond SSO
- `thl::Logger::log/logf/...` are **not** RT-safe. From RT code use `thl::Logger::rt::logf()` / `rt::log()` (lock-free queue, drained by a background thread into the normal sinks). `thl::core::rt_snprintf` is the RT-safe formatter behind it
- Enable RealtimeSanitizer with `-DTANH_WITH_RTSAN=ON` (requires Clang 20+)

## Dependencies (via CMake FetchContent)

What the components embed, with each licence, is in `THIRD_PARTY_NOTICES.md` (installed to `share/doc/tanh`): adding a dependency or changing its version updates it in the same commit.

- nlohmann_json 3.12.0 (State, Modulation; AudioIO for the take manifest, not exported)
- miniaudio 0.11.24 (AudioIO)
- readerwriterqueue 1.0.6 (Modulation)
- Ableton Link 4.1 (Link, desktop; pinned commit) and LinkKit 4.1.2 (Link, iOS; pinned SHA256)
- pffft v1.1.0, marton78/pffft (DSP, with `TANH_FFT_BACKEND=pffft`; BSD-like FFTPACK licence: binary distributions carry its notice)
- googletest 1.14.0 (tests)
- googlebenchmark 1.9.1 (benchmarks)

## Rings Reference Fixtures

DSP tests for the Rings resonator compare against reference data. Without fixtures, these tests are skipped. Generate with `./test/dsp/generate_reference_fixtures.sh` (requires SSH access to `tanh-lab/mutable-instrument-api`).
