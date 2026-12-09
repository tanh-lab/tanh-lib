# tanh-lib

[![codecov](https://codecov.io/gh/tanh-lab/tanh-lib/branch/main/graph/badge.svg)](https://codecov.io/gh/tanh-lab/tanh-lib)
[![docs](https://github.com/tanh-lab/tanh-lib/actions/workflows/build_docs_and_deploy.yml/badge.svg)](https://tanh-lab.github.io/tanh-lib/)

Modular, real-time-safe C++20 audio library. Independently buildable components,
all in namespace `thl`:

- **tanh::Core** -- Dispatcher, Logger (with a real-time path), RCU, lock-free
  queue, generic buffers, header-only WAV decoder, a fixed-rate control loop
- **tanh::Parameters** -- what a parameter is (definition, range, modulation
  scope) and the lookup errors, shared by State and Modulation (built with either)
- **tanh::State** -- hierarchical parameter storage with RCU lock-free reads and
  JSON serialization
- **tanh::DSP** -- processors, effects, filters, sample player / looper, slicing,
  pitch banks, granular engine, Rings resonator model (also available alone as
  `tanh::Resonator`), transport clocks
- **tanh::Modulation** -- modulation matrix with change-point sub-blocking; reads
  any host's parameters; records and loops motion
- **tanh::AudioIO** -- audio device I/O over miniaudio (desktop, iOS, Android) on the backends
  you choose, multitrack recording and export
- **tanh::Net** -- networking: UDP, OSC 1.0 with a State bridge, verified HTTPS
  asset delivery (off by default)
- **tanh::Midi** -- MIDI 1.0 and MIDI 2.0 as Universal MIDI Packets, device
  input (macOS, iOS, Android) and a lock-free queue to the audio thread
- **tanh::Link** -- Ableton Link session and Link Audio (off by default)
- **tanh::Peripherals** -- GPIO switches and I2C sensors (AS5600 angle) on Linux;
  crank position, motion and speed (off by default)

Platforms: macOS 12+, iOS 14+, Android, Linux, Windows, WebAssembly.

## Documentation

Getting started, the component overview, the real-time rules, design notes and
the generated API reference live at
[https://tanh-lab.github.io/tanh-lib/](https://tanh-lab.github.io/tanh-lib/),
rebuilt from `main` on every push. Build it locally with `just docs` (needs
Doxygen, Graphviz and Python 3).

## Build

Requires CMake 3.25+ and a C++20 compiler.

```bash
cmake --preset desktop-debug          # or: cmake . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build --preset desktop-debug --parallel
ctest --preset desktop-debug
```

`just build`, `just test`, `just format`, `just tidy`, `just docs` wrap the
everyday commands (`just --list`). `CMakePresets.json` also has iOS, Android,
Windows, WebAssembly and sanitizer presets.

### CMake options

| Option | Default | Description |
|---|---|---|
| `BUILD_SHARED_LIBS` | ON | Build as shared libraries |
| `TANH_BUILD_CORE` | ON | Build the Core component |
| `TANH_BUILD_STATE` | ON | Build the State component |
| `TANH_BUILD_DSP` | ON | Build the DSP (and Resonator) component |
| `TANH_BUILD_MODULATION` | ON | Build the Modulation component |
| `TANH_BUILD_AUDIO_IO` | ON | Build the AudioIO component |
| `TANH_BUILD_NET` | OFF | Build the Net component (UDP transport and `Sha256`; the parts below) |
| `TANH_NET_HTTP` | ON | Net: HTTPS asset delivery (`thl::net::http::Client`, `http::AssetStore`; links the platform HTTP stack, libcurl on Linux); defines `TANH_NET_HTTP_ENABLED` |
| `TANH_NET_OSC` | ON | Net: OSC 1.0 codec, `Router` and, with State, `StateOscBridge` (Net then links State); defines `TANH_NET_OSC_ENABLED` |
| `TANH_BUILD_LINK` | OFF | Build the Link component (Ableton Link: C++ SDK on macOS/Linux/Windows, LinkKit on iOS (CMake 3.28+); other platforms are a configure error; GPLv2+/proprietary licence) |
| `TANH_BUILD_GRAPH` | OFF | Build the Graph component (needs DSP) |
| `TANH_BUILD_PERIPHERALS` | OFF | Build the Peripherals component (GPIO, I2C, AS5600, angle tracking; the hardware classes throw off Linux) |
| `TANH_BUILD_MIDI` | ON | Build the Midi component |
| `TANH_WITH_TESTS` | ON | Build test targets |
| `TANH_TESTS_PER_BINARY` | OFF | Register one CTest test per test executable instead of one per test (for where starting a process is slow, e.g. under Rosetta); `TANH_TESTS_GTEST_FILTER` is then their `--gtest_filter` |
| `TANH_WITH_EXAMPLES` | ON | Build the example projects (iOS audio-io app) |
| `TANH_WITH_DOCS` | OFF | Add the `sphinx-docs` target (Doxygen + Sphinx) |
| `TANH_WITH_INSTALL` | ON | Add install targets and the `tanh` CMake package |
| `TANH_WITH_PACKAGING` | OFF | Add CPack targets (top-level builds only) |
| `TANH_LINK_COMPILE_COMMANDS` | OFF (ON in the development presets) | Link `build/compile_commands.json`, which clangd reads, to this tree's database (top-level builds only) |
| `TANH_WITH_RTSAN` / `_ASAN` / `_USAN` / `_TSAN` / `_MSAN` / `_LSAN` | OFF | Enable the respective sanitizer (RTSan needs Clang 20+) |
| `TANH_WITH_JOURNALD` | OFF | Linux: route platform logs to systemd-journald |
| `TANH_LOG_COMPILED_MAX_LEVEL` | AUTO | Most verbose log level compiled in (1 Error .. 4 Debug) |
| `TANH_ABI_NAMESPACE` | AUTO | Inline namespace of every declaration, `thl::<ns>`; AUTO is `v<major>_<minor>` of the version |
| `TANH_FFT_BACKEND` | pffft | FFT behind `thl::dsp::fft::RealFft`: `pffft` (every platform, fetched at configure time) or `accelerate` (macOS, iOS) |

### Consume

```cmake
# as a subdirectory / FetchContent
set(TANH_WITH_TESTS OFF)
set(TANH_WITH_EXAMPLES OFF)
add_subdirectory(modules/tanh-lib)

# or from an installed prefix
find_package(tanh REQUIRED COMPONENTS Core DSP)   # Core Parameters State DSP Resonator Modulation AudioIO Net Link Graph Peripherals Midi

target_link_libraries(app PRIVATE tanh::Core tanh::DSP)
```

The exported target names match the in-tree aliases, so consumers link the same
`tanh::<Component>` either way. See the
[Getting Started](https://tanh-lab.github.io/tanh-lib/getting_started.html) page
for installing, the Rings reference fixtures and running the tests.

## Contributing

Formatting, linting and the CMake modules under `cmake/tanh/` come verbatim from
a pinned [tanh-tooling](https://github.com/tanh-lab/tanh-tooling) release and
are not edited here; every component is built with hidden visibility and
`TANH_API` decides what a shared component exports. Both are described in the
[Contributing](https://tanh-lab.github.io/tanh-lib/contributing.html) and
[Symbol Visibility](https://tanh-lab.github.io/tanh-lib/symbol_visibility.html)
pages.

## License

tanh-lib is licensed per component:

- **Apache-2.0** — the **core component** (`tanh::Core`): generic containers
  (`Buffer<T>`, `BufferView`, `RingBuffer<T>`, `MemoryBlock<T>`), the header-only
  WAV decoder (`read_wav`), `Logger`
  (including the real-time `Logger::rt` queues and drain threads, and `rt_snprintf`),
  `Thread` (an OS thread with a requested scheduling class), `ControlLoop` (a fixed-rate loop),
  `Dispatcher`, threading utilities (RCU, `LockFreeQueue`), and small helpers — everything under
  `include/tanh/core/`, `include/tanh/core.h`, `src/core/`, `src/core.cpp`, and
  `include/tanh/utils/RealtimeSanitizer.h` (the RealtimeSanitizer annotations Core uses) —
  plus the binary-data CMake helpers (`cmake/tanh/binary-data.cmake`,
  `cmake/tanh/bin2cpp.cmake`, from tanh-tooling). One target, one license: linking `tanh::Core` pulls
  in Apache-2.0 code only, so permissively licensed projects (e.g.
  [anira](https://github.com/anira-project/anira)) can depend on it. These
  files carry an `SPDX-License-Identifier: Apache-2.0` header; the license
  text is in [`LICENSE-APACHE-2.0`](LICENSE-APACHE-2.0).

- **Apache-2.0** — the **parameters component** (`tanh::Parameters`): what a parameter is
  (`ParameterDefinition`, `Range`, `ModulationScope`) and the lookup errors. It includes only Core.

- **Apache-2.0** — the DSP files with an `SPDX-License-Identifier: Apache-2.0` header:
  `BaseProcessor`, `utils/Resampler`, the transport (`include/tanh/dsp/transport/`,
  `src/dsp/transport/`: `TransportInfo` and the clocks), `probe/Probe`, and
  `utils/{DelayProcessor, Mixer, SmoothedValue, DynamicDelayLine, DspMath}`. They include only
  Core and each other. Link `tanh::DSP` statically to use them in a permissively
  licensed project: the linker takes only their objects, while a shared `tanh_dsp` also carries
  the AGPL code.

- **Apache-2.0** — the MIDI files with an `SPDX-License-Identifier: Apache-2.0` header: the
  platform-independent basics `Ump`, `UmpByteReader`, `Event`, `EventDecoder`, `EventStream`,
  `VoiceAllocator`, `AudioMidiProcessor`, `Midi1Converter` and `Midi1StreamParser`. They include
  only Core and each other. Link `tanh::Midi` statically, as with DSP. The device side
  (`DeviceManager`, the platform backends, `InputQueue`, `StreamClock`, `BlockEventCollector`,
  `Monitor`, `AudioMidiCallback`) stays AGPL-3.0.

- **AGPL-3.0** — all other components and files (`state`, `dsp`, `resonator`,
  `modulation`, `audio-io`, `net` — UDP, `Sha256`, OSC with its State bridge and HTTP — `link`,
  `graph`, `peripherals`, `midi`) (see [`LICENSE`](LICENSE)).

- **Ableton Link** — `TANH_BUILD_LINK` fetches the Link SDK (GPLv2+ or a
  proprietary licence from Ableton) on desktop and LinkKit (proprietary only) on
  iOS. A product built with the option must meet Link's terms: be GPL-compatible
  or hold Ableton's proprietary Link licence.

## CI times

How long the merge queue and the pull request checks take, logged after every merge and once
a day by the `ci_times` workflow (`scripts/ci-times.py`). The
[`ci-metrics` branch](https://github.com/tanh-lab/tanh-lib/tree/ci-metrics) has the log and the
tables: the last merges with their number of tries, and every run far above the median of the
seven before it. A dot on the top edge of a chart is beyond its axis.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/time-to-merge-dark.svg">
  <img alt="Minutes from entering the merge queue until merged, per pull request" src="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/time-to-merge-light.svg">
</picture>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/merge-group-dark.svg">
  <img alt="Minutes of one green merge-group run" src="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/merge-group-light.svg">
</picture>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/pull-request-dark.svg">
  <img alt="Minutes of the pull request checks, per head commit" src="https://raw.githubusercontent.com/tanh-lab/tanh-lib/ci-metrics/pull-request-light.svg">
</picture>
