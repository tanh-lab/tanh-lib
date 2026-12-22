# Changelog

All notable changes to tanh-lib are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Optional Platform, GUI and WebView libraries for native app and plugin editors.
  The Plugin and CLAP components share processor, editor, parameter, transport and
  state contracts across CLAP, standalone and Apple AUv3 bundles. See the
  [component guide](docs/plugin-components.md) for builds, host integration and tests.
- DSP reset support for Constellation reverb, Rings and the metronome, plus a
  granular voice hook for translating existing sample markers to region controls.
- DSP adds `thl::dsp::sampler::ScrubHead` for tape-style waveform gestures in Sample
  and Granular Loop. Opt in with `prepare_scrubbing()`. The voice uses `ScrubEnabled`
  and the existing `Position` modulation target. Granular Position retains its slice controls.

- `ModulationRouting::m_replace_range_normalized`: a Replace range in the target's normalized
  units. The source sweeps it as the parameter's own control does, along the target's curve,
  where a plain range is a straight line between two plain values (on a skewed range the two
  differ everywhere but at the ends). `update_routing_replace_range()` and
  `update_routing_replace_range_normalized()` take normalized values for such a routing, and
  `to_json()` / `from_json()` keep it (`"replace_range_normalized"`, written only when set).
  The normalized value is clamped to 0..1 before the curve. Tests:
  `ModulationMatrix.ReplaceRangeNormalized_*`.
- `thl::dsp::dynamics::MultibandDynamicsImpl`: three-band upward and downward compression, quiet
  parts of every band raised and loud parts lowered at once. A `BandSplitter` (fourth-order
  Linkwitz-Riley, crossovers `CrossoverLow` and `CrossoverHigh`, defaults 120 Hz and 2.5 kHz) feeds
  one detector per band: the channels' largest peak as a power, held for the band's `k_band_hold_ms`
  (25/10/1 ms: half a period of the band's lowest content, crossover leakage included; a peak within
  `k_hold_refresh` of the held one restarts it, as a steady tone's sample peaks wobble) and then
  released as a power with the band's release (about 4.3 dB per release time into silence), then
  followed as a power with the band's attack, or within `k_fast_attack_ms` (0.3 ms) while the held
  level lies more than `k_fast_attack_db` (6 dB) above it. The hold bridges the gap between a bass
  tone's peaks, so at no lookahead its gain does not ripple with the waveform (no added harmonics: a
  30 Hz sine at -6 dBFS stays under -60 dB THD+N, 20 to 60 Hz at most -57 dB), and the
  fast attack keeps the first hit after a quiet passage within a few dB. Peaks are clamped to
  `k_max_peak` (+40 dBFS), so a huge sample cannot overflow the detector. The level is read by two
  `GainComputer` curves, Below (upward compression under its threshold at 1:ratio, capped at
  `UpwardRange`) and Above (downward compression over its threshold at ratio:1, up to limiting,
  capped at `DownwardRange`), with one shared knee. A band's gain is amount · (fade · (below +
  makeup) + above) + band gain:
  - Auto makeup (default on) is minus the curves' gain at `ReferenceLevel` (-18 dBFS), so a
    band at that level keeps it whatever the thresholds and ratios, as long as the reference
    lies at least `k_noise_floor_fade_db` (12 dB) above the `NoiseFloor`: closer, the fade
    takes part of the makeup there too.
  - Below the `NoiseFloor` (-72 dBFS) a band gets neither upward gain nor makeup, both faded in
    over 12 dB (smoothstep): silence and noise are not pulled up, and a hit after a silence
    overshoots less.
  - `Amount` scales the dynamic gain (0: only the band gains), `Time` every attack and release.
  - Per band: thresholds, ratios, attack, release, gain, bypass of Below or Above (with its
    makeup), solo (the other bands ramp to silence).

  Amount, makeup, band gains, input and output gain glide over 20 ms. A change of a threshold,
  ratio, knee, range or bypass starts from the gain the band had and fades the difference to the
  new curves out over 20 ms, so changes are continuous even during a fade; the gain is not
  smoothed further, the detector is. Each band has its own default attack and
  release (`k_band_default_times_ms`: 15/150 ms low, 3/60 ms mid, 1/30 ms high), so the low band
  does not follow single cycles. `Lookahead` (0 to 10 ms, default 0) delays the bands' audio
  against their detectors, so a hit after a quiet passage overshoots less; it is
  `latency_samples()`, and a change of it crossfades the delay over 20 ms. A non-finite input
  sample is read as silence. `process_with_dry()` writes the bands' sum before any gain. Meters:
  `band_level_db()` and `band_gain_db()`, for a display of each band's level against its
  thresholds. Parameters through `get_parameter_float()` and `get_band_parameter_float()`, read
  at every block position, defaults and ranges in `k_parameter_ranges` and
  `k_band_parameter_ranges` (a NaN reads as the default). Like any strong upward compressor it
  can peak above its input when a loud sound follows a quiet one; follow it with a limiter where
  peaks matter. Tests: `MultibandDynamics.*`,
  `DspAllocation.MultibandDynamicsAllocatesNothingOncePrepared`.
- `thl::dsp::utils::EnvelopeFollower` (header-only): an envelope with an attack and a release on
  any detected level (an amplitude or a power), a one-pole whose coefficient is the attack's
  while the input lies above it and the release's otherwise (`utils::slope()`). Times in ms
  (`set_times()`, one-pole time constants) or per-sample coefficients (`set_coefficients()`);
  flushed to 0 below 1e-30, a non-finite input reads as 0. It smooths the level, not the gain
  (`GainSmoother`), for a detector that feeds several curves. `analysis::Follower` uses it.
  Tests: `EnvelopeFollower.*`.
- `thl::dsp::utils::SmoothedValue::get_target_value()`: the value it glides to, without
  advancing.
- `thl::dsp::utils::smoothstep(edge0, edge1, x)` (`DspMath.h`): 0 to 1 between the edges as
  3t² - 2t³, a fade with no step in level or slope. Test: `DspMath.SmoothstepFadesWithoutAStep`.
- `thl::dsp::sampler::VarispeedHead`: a band-limited play head whose speed is any real number,
  through zero and backwards, for a hand-cranked phonograph. It reads several mono sources
  (each circular at its own length) at one position with a windowed sinc whose cutoff drops
  below the folding frequency above speed 1 (to `0.85 / |speed|` from speed 1.25 on), optionally
  with the level following the speed. Its motion is a `VarispeedFollower` (new, header-only): a
  critically damped follower of a target position (default 8 Hz) or a one-pole follower of a
  target speed, clamped to `m_max_speed`, that stops exactly at rest. The kernel table is
  `sampler::detail::SincKernel`; `VarispeedSettings.h` holds the settings and the limits
  `prepare()` checks. Tests: `VarispeedHead.*`, `VarispeedFollower.*`, `SincKernel.*`. Docs:
  `sampler.md`.
- `thl::dsp::fx::SaturatorImpl`: an asymmetric tanh waveshaper, y = (tanh(g x + b) - tanh(b)) c,
  for any number of channels in place. It is a `BaseProcessor` (prepare(), process(BufferView),
  reset()) whose parameters a derived class gives through `get_parameter_float()`, as
  `IntellijelWavefolderImpl` and `ParametricEqImpl` do:
  - Drive, 0 to 24 dB.
  - Asymmetry, 0 to 1: a bias of asymmetry (1 - 1/g) for even harmonics, which grows with the
    drive from 0 (the rectified DC is left to a DC blocker). Near 0 dB only the bias vanishes:
    just above Drive 0 a full-scale peak is still about 2.4 dB lower.
  - Antialiasing: first-order ADAA on above 0.5, default on.

  The level compensation c = 1 / (g (1 - tanh(b)^2)) is one over the slope at rest, so a quiet
  signal keeps its level at any setting (-40 dBFS within 0.06 dB) and louder ones are
  compressed. Up to asymmetry 0.6 no level comes out louder than it went in. The curve runs at
  2x or 4x (chosen at construction) through `thl::dsp::utils::Oversampler` (new). Each 2x step
  of the oversampler is a polyphase halfband FIR (Kaiser, 100 dB, 79 taps outside and 35
  inside). `up()` and `down()` take spans of exact sizes, and the round trip is a whole number
  of frames, `latency()`: 39 at 2x, 48 at 4x.

  ADAA works at the oversampled rate on F(u) = log cosh(u + b) - u tanh(b): log cosh without
  overflow, the difference in double (a -60 dBFS sine: -152 dBc noise floor, -52 dBc in float),
  and the midpoint below a step of 1e-6. Without ADAA the curve is taken at the midpoint of
  consecutive arguments, so both paths delay by the same half oversampled sample (which
  `latency()` leaves out) and lower 20 kHz the same (0.47 dB at 4x). Switching ADAA crossfades
  the two over 10 ms from a state kept primed. While the curve runs, `latency_samples()` reports
  `latency()` with `LinearPhase`; with `LowLatency` it is 0 (the delay is a phase response) and
  `process_with_dry()` gives the input through a second chain of the same filters and the
  curve's linear part, so the wet and the dry of a quiet signal line up. Drive 0 is a bit-exact
  bypass that runs no filter (latency 0), entered and left through a 10 ms crossfade. The
  parameters are smoothed per block and ramped across it.

  The oversampler and the saturator take a filter choice, `Oversampler::Filter`:
  - `LinearPhase`, the default: the FIRs.
  - `LowLatency`: polyphase-allpass IIR halfbands after Valenzuela and Constantinides (1983).
    `prepare()` designs their elliptic coefficients (7 outer, 112 dB; 4 inner, 103 dB).
    `latency()` is the round trip's group delay at 1 kHz of 48 kHz, rounded: 4 frames at 2x and
    5 at 4x, rising to 9.1 and 10.6 at 19 kHz. `group_delay()` gives it at any frequency.

  For the worst alias below 20 kHz of a 0 dBFS sine at 24 dB, 4x gives -55 dB with ADAA and
  -31 dB without (9 kHz), and -55 dB and -25 dB (15 kHz). At 4x mono with ADAA, a 256-frame block
  costs 16.6 us on an M1 performance core. Tests: `Saturator.*`, `Oversampler.*`, and
  `DspAllocation.*` (its own executable, `test_dsp_allocation`). Benchmark: `BM_Saturator` in
  `benchmark_dsp`, with ADAA on and off. Docs: `saturation.md`.
- `thl::dsp::sampler::VarispeedWriter`: the counterpart of `VarispeedHead`, records an
  input stream onto a tape at a position that follows a `VarispeedFollower` (Position or
  Speed mode), like a cylinder that turns at the crank's speed while it is cut. Every
  crossed tape frame stores the input at the moment of crossing through the head's
  windowed sinc, below speed 1 with its cutoff under the folding frequency `|speed|` (the
  head's margin, `0.85 |speed|` from speed 0.8 down), so slow writing does not alias.
  Speed 0 writes nothing, a negative speed writes backwards over the tape, the returned end
  never shrinks; the input reaches the tape `latency()` frames late (the kernel's widest
  half length, 76 frames at the defaults). The settings are checked like the head's. Read
  back through `VarispeedHead` with the same speed curve, the input comes back. Tests:
  `VarispeedWriter.*`. Docs: `sampler.md`.
- `tanh::Net` is the networking component: UDP and OSC 1.0 join HTTPS asset delivery, chosen
  by `TANH_NET_HTTP` and `TANH_NET_OSC` (both ON, so a build with Net has everything;
  `TANH_NET_HTTP_ENABLED` / `TANH_NET_OSC_ENABLED`; `TANH_NET_ENABLED` alone no longer implies
  HTTP), with `tanh/net.h` for what is built. `Sha256` is always built with Net. With OSC and
  State built, Net links State. Net's headers are now installed. UDP (`thl::net`, not
  under Emscripten): `UdpReceiver` (own thread, fixed 64 KiB buffer) and `UdpSender` over POSIX
  sockets or Winsock, both a `DatagramSender`, `Endpoint`, `resolve_endpoint()`.
  `UdpReceiver::send()` sends from the listening socket, so a reply comes from the address and
  port the request went to: a client behind a stateful firewall (firewalld, for one) or a NAT
  drops a datagram from any other port, such as a `UdpSender`'s ephemeral one, and over
  loopback the difference does not show. It is thread-safe while the receiver thread runs; a
  dual-stack (`"::"`) receiver reaches IPv4 clients at their IPv4-mapped address, an IPv4 one
  refuses IPv6, and a full send buffer is waited on for up to `k_send_timeout_ms`. Both senders
  repeat a send that a signal interrupted (EINTR), and on Windows an ICMP port unreachable for
  an earlier datagram no longer fails a socket's next receive or send (`SIO_UDP_CONNRESET` off).
  OSC (`thl::net::osc`) without liblo:
  `MessageView::parse()` checks a message once and reads it without allocating (every
  type of the specification is read), `for_each_message()` walks bundles and checks the whole
  packet before the first callback, `MessageBuilder` writes into a caller's buffer,
  `pattern_matches()` is OSC 1.0 address-pattern matching plus OSC 1.1's `//`, and `Router`
  hands each message to the handlers whose pattern matches. `StateOscBridge` (with State) sets parameters by address (`/param/crank/normal_rpm 80` sets
  `crank.normal_rpm`, in the parameter's type, range-checked, read-only paths refused) and
  answers `/param/get`, `/param/dump` and `/param/subscribe` with `/param/value`, anything wrong
  with `/param/error <path> <reason>`. It sends through a `DatagramSender`: given the
  `UdpReceiver` the requests come to, its replies and subscription notifications leave from
  the listening port. Tests: `OscMessage.*`, `OscBundle.*`, `OscPattern.*`, `OscRouter.*`,
  `NetUdp.*` (the reply's source port: `RepliesFromTheListeningPort`,
  `SendsFromItsPortWhetherItsThreadRunsOrNot`, `RepliesToIpv4FromADualStackSocket`; and sending:
  `SendsFromSeveralThreadsWhileItsThreadReceivesAndReplies`, `AnIpv4ReceiverCannotSendToIpv6`,
  `ABurstAtAPeerThatDoesNotReadNeverBlocksForLong`), `StateOscBridgeTest.*` (with
  `RepliesFromThePortTheRequestWentTo`, `NotifiesSubscribersFromThePortTheyWentTo`),
  `OscAllocation.*` (its own executable, `test_net_osc_allocation`). Docs: `net.md` (with
  "Replying from the listening port").
- `tanh::Peripherals` (`TANH_BUILD_PERIPHERALS`, off by default, depends on Core): the
  physical controls of an installation on Linux. `GpioInput` (one line over the GPIO uAPI v2
  character device, bias, active low, kernel debounce, edge events; requested first as a plain
  input with its bias and given the edges and the debounce `k_bias_settle_time`, 10 ms, later
  on the same request, so that the kernel's debouncer does not start from the level of the old
  bias, which read a Pi 5's open switch as on after a cold boot) and `I2cDevice`
  (register access on i2c-dev, an `I2cRegisters`) need no library; `As5600` reads the
  magnetic angle sensor's RAW ANGLE and magnet STATUS and sets its filters in the volatile
  CONF register with `configure_filters()`: the slow filter (`SlowFilter`, 16× to 2×, a step
  response of 2.2 to 0.286 ms), the fast-filter threshold (`FastFilterThreshold`, slow filter
  only or 6 to 24 LSB) and the hysteresis (`Hysteresis`). That is read, modify, write: the
  power mode, output stage, PWM frequency, watchdog and the blank bits keep what they held,
  CONF is read back, and a failed transfer or a mismatch is returned (`ConfigureResult`);
  `read_configuration()`, `conf_with_filters()` and `filters_from_conf()` read and decode
  CONF. `As5600` writes no other register, cannot issue the BURN commands (0xFF), and
  reaches the chip through any `I2cRegisters` (a fake in the tests). `ToggleSwitch` watches a
  GPIO line on its own thread or is set from OSC, with a lock-free `is_on()`. The hardware
  classes build everywhere and throw off Linux; there they throw `std::system_error` with
  the errno, an I2C register access is one combined `I2C_RDWR` transfer, and opt-in tests
  (`PeripheralsDevice.*`) run them on a device named by `TANH_TEST_GPIO_CHIP` /
  `TANH_TEST_GPIO_LINE` / `TANH_TEST_I2C_BUS`.
  `AngleTracker` turns raw angles and their times into the unwrapped position,
  `turns()` with an off-centre magnet's error removed, `is_moving()` (a stop seen within one
  60 ms window, sensor jitter below ±motion_counts ignored by a dead band), `rpm()` over one
  full turn that never averages across a stop, and a calibration that fits the once- and
  twice-per-turn error from 10 s of cranking (20° recovered to 0.004°, position within
  0.0006 turns; errors up to about 45° are fitted). The controls are read on Core's
  `thl::core::ControlLoop` (below). The desktop presets build the component.
  Tests: `AngleTracker.*`, `As5600Registers.*`, `ToggleSwitch.*`, `PeripheralsHardware.*`,
  `FileDescriptor.*`, `GpioLineConfig.*`, `PeripheralsDevice.*`. Docs: `peripherals.md`.
- `thl::core::ControlLoop` (`core/ControlLoop.h`): a fixed-rate loop for control code (reading
  sensors, running a state machine) on the calling thread. It calls a tick on absolute
  deadlines, so the rate does not drift with the tick's duration or the wake-up latency; a tick
  that runs past the next deadline is not made up, the deadlines it missed are skipped and
  counted (`overruns()`). `set_period()` applies from the next tick; `request_stop()` is one
  lock-free store, safe in a signal handler. On Windows `run()` waits on a high-resolution
  waitable timer (Windows 10 1803 and later, about 0.5 ms) instead of the 15.6 ms default
  timer, without changing the system-wide timer resolution. It needs nothing but Core's clock,
  so it is Core's (Apache-2.0, like the rest of Core) rather than Peripherals'. Tests:
  `ControlLoop.*`. Docs: `components.rst` (Core, "The control loop").
- Lost-note counters (Midi): `is_note_message(ump)` tells a note on or off (MIDI 1.0 or
  2.0) from other packets; `InputQueue::notes_dropped()`, `EventStream::notes_dropped()`
  (and `EventWriter::notes_dropped()`) count the note ons and offs among their drops, and
  `BlockEventCollector::notes_lost()` counts those it drops, those `prepare()` or `reset()`
  discard while waiting and those the first block of a stream discards as sent before it.
  A consumer releases its notes when one of these rises; a lost controller or bend only
  misses a value. Tests: `MidiInputQueue.*`, `MidiBlockEventCollector.*`, `MidiEventStream.*`.

- `thl::History` (Core): a linear undo / redo history. A step is a name and an ordered list
  of entries (`History::Entry`, already applied when pushed; or `push(name, undo, redo)` with
  two functions); undo runs a step in reverse, redo forward, a new step drops the redo side.
  `begin_step()` / `end_step()` (`History::Scope`) nest into one step, `History::Suspend`
  drops pushes, a lone push may `merge()` into the lone step before it. Recorders
  (`History::Recorder`) are flushed before a step opens, before it closes, before an undo or
  redo and in `mark_clean()`. A clean point (`mark_clean()`, `is_clean()`), limits by steps
  and bytes (default 200 steps, 16 MiB; the newest step is never dropped),
  `remove_entries(owner)`, listeners and `generation()`. One control thread, no lock. Tests:
  `History.*`. Guide: `docs/sphinx/undo.md`.
- `thl::StateHistory` (State): records the parameter changes of a `State` (by default those
  of `Persistence::Preset` parameters) as steps of a `History`. A lone write is a step named
  after the parameter and merges with the next write of the same key within 500 ms
  (`set_merge_window()`, `set_clock()`); a gesture, also one over several keys (an XY pad),
  is one step; everything inside a `History::Scope` (a randomize, an undoable preset load) is
  one entry of that step. Writes from another thread, inside `History::Suspend`, during an
  undo, of other scopes and of strings above 64 KiB leave no step. Undo and redo write every
  value of the step silently (a host change for a ModulationMatrix), exactly as stored, then
  notify each parameter once; a key that is gone or changed its type is skipped and logged
  (`thl.state.history`). `reset()` after `State::clear()`. Tests: `StateHistory.*`.
- `thl::Persistence` on `ParameterDefinition` (`.persistence(...)`): where a parameter's value
  is saved, `Preset` (default), `Session`, `Application` or `Transient`. `State::values_to_json()`
  and `State::from_json()` take a `PersistenceSet` of the scopes to write or read (default: all,
  as before); `from_json()` lists the keys it left out in `JsonReadReport::m_excluded`. Definitions
  in `to_json()` carry `"persistence"`. Tests: `StatePersistence.*`.
- `ParameterHandle::store_as_host_change()`: `store()` plus the change stamp a write through
  State bumps, so a ModulationMatrix sees host automation written on the audio thread. Test:
  `StateTests.HandleStoreAsHostChangeBumpsTheChangeStamp`.
- `ThreadOptions::m_realtime` (`RealtimeConstraint`: computation, constraint, period in
  milliseconds, and `m_enabled`): on macOS and iOS a `ThreadPriority::RealTime` thread now
  asks for the Mach time-constraint policy (`THREAD_TIME_CONSTRAINT_POLICY`), defaults
  computation 5 ms, constraint 10 ms, aperiodic. Values outside the kernel's ranges are
  refused, not clamped; a refused request leaves the thread at `QOS_CLASS_USER_INTERACTIVE`
  and logs a warning under `thl.thread`. `m_enabled = false` keeps the QoS-only behaviour.
  Windows, Linux and Android ignore the group.
- `Thread::current_realtime_state()` (`RealtimeState`): whether the calling thread has the
  time-constraint policy, its values as the kernel holds them, and whether it runs in the
  real-time band right now (false while the kernel's fail-safe has demoted it).
- `Thread::set_current_priority(ThreadPriority, const RealtimeConstraint&)`.
- `thl::dsp::utils::Resampler`: streaming sample-rate conversion, any ratio (windowed sinc
  from a polyphase table), real-time safe after `prepare()`. Tests: `Resampler.*`.
- DSP is licensed per file: `BaseProcessor` and `utils/Resampler` are Apache-2.0 (their SPDX
  header, as `utils/RealtimeSanitizer.h` now carries too); the rest stays AGPL-3.0.
- `thl::modulation::MotionRecorder` and `MotionLane`: record a gesture of one or more
  channels (`MotionRecorder(num_channels)`, up to 8: a slider, an XY pad) on the
  audio thread into preallocated memory and loop it back synced to the transport,
  with touch override and a glide back. Every take is a Beats loop of whole bars:
  `Free` records one gesture from the touch to the release, drops its still ends and
  is stretched onto the nearest of 1, 2, 4, 8 or 16 bars; `BarsN` is a looper over N
  bars from the loop line that records until `disarm()`, starts as what plays,
  overwrites only where the finger is down and hands the loop over at every release,
  so it plays smoothed and transformed between touches. The recorder keeps no undo of
  its own: `set_history(History*)` (message thread, the history's thread) makes a take,
  `load_lane()` and `clear()` one step each of a shared `thl::History`, next to parameter
  steps and other recorders' steps; the revisions of one take are one step, undo and redo
  republish the kept lane under a new take id, and a load inside `History::Suspend` leaves
  no step. Without a history nothing can be undone, and a take that keeps nothing deletes
  the lane it replaced for good. The
  recorder is a facade over tested parts: `detail::MotionTakeRecorder`,
  `detail::MotionLaneStore` (hand-over slots, RCU publication, history entries),
  `detail::MotionLanePlayer` (phase, playback length, reverse, jumps, render ramp) and
  `detail::MotionCompositor` (touch over playback over hold). The transport flags are
  the only jump detector; a jump never aborts a running take. UI commands are
  `[[nodiscard]]` (false when the 32-entry queue is full); `service()` publishes
  takes; lanes save as validated JSON. `set_playback_length(BarsN)` plays any lane
  stretched onto N bars from a bar line. A take that keeps nothing leaves the lane
  that played. The published lane stays raw, seam included (`MotionLane::m_seam`,
  JSON `seam`); what plays (`played_lane()`, also `make_played_curve()` for any lane)
  closes the seam over 0.3 beat (150 ms), widening to the whole loop as
  `set_smoothing()` goes to 1, then runs every channel through a zero-phase Gaussian of
  sigma = amount² × half a beat (250 ms for Seconds lanes).
  `set_loop_end(LoopEnd::Jump)` keeps the end-to-start step as a hard edge and smooths
  without crossing it. Tests: `MotionTakeRecorder.*`, `MotionLaneStore.*`,
  `MotionLanePlayer.*`, `MotionCompositor.*`, `MotionLane.*`, `MotionRecorder*.*`,
  `MotionLaneProcessing.*`. Lanes save as JSON version 2 (`channels`); version 1 (`x`,
  `y`) loads as two channels. Docs: `motion_recording.md`.
- `MotionRecorder::arm()` and `record()` take `TakeOptions`. `FreeTake::UntilStopped`: a free
  take that records the strokes and the pauses between them (gate closed, the values where the
  finger left) from the first touch until `disarm()` or `stop()`, keeps every point up to the
  last release (of the pause before the stop one lifted point) and is stretched onto the
  nearest of 1, 2, 4, 8 or 16 bars; a loop lifted at its seam is not closed there
  (`LoopEnd::Smooth`). `BarsTake::Replace`: a bars take where every touch starts the loop
  over: the stroke, then its last position held (gate open) over the rest, the seam where the
  stroke began; held longer than the loop it overwrites itself. The defaults (`Gesture`,
  `Overdub`) record as before. Tests: `MotionTakeRecorder.Replace*`,
  `MotionTakeRecorder.UntilStopped*`, `MotionRecorderFreeTakes.UntilStopped*`,
  `MotionRecorderOverwrite.ReplaceTake*`. Docs: `motion_recording.md`.
- `thl::modulation::MotionTransform`: the application's path over playback (shapes,
  scaling, rotation), stateless, with its setting as one 64-bit word
  (`MotionRecorder::set_transform()`, `set_transform_settings()`,
  `transform_version()`); it moves the lane's points, or loops alone over the playback
  length, and can hold the gate open. `render_motion_path()` samples what plays for
  drawing. Tests: `MotionLanePlayer.Transform*`,
  `MotionRecorderOverwrite.LiftedLooperPlaysSmoothedAndTransformed`. Docs:
  `motion_recording.md`.
- Multitrack recording. `audio_io::MultitrackRecorder` records several tracks at once (every
  engine, every return channel, the mix) into one WAV file each, aligned to the sample: the
  audio thread copies each block into a buffer per track and one writer thread moves them to
  disk, so the audio thread does no file I/O. A block the buffers have no room for is left out
  of every track and written as silence in every file, so a slow disk costs counted silence,
  never alignment or length. Which of the prepared tracks a take records (all, only the mix,
  only the stems) is chosen per take in `begin_take()`. A finished take is a directory with the files and a manifest
  (`take.json`; `audio_io::Take`, `load_take()`, `save_take()`). `export_mixdown()` sums the
  stems with a gain per track, `export_track()` and `export_tracks()` write tracks as they
  were recorded; all three take a range, a format (16-bit with dither, 24-bit, float), an
  optional peak level to normalise to, and a progress callback that can cancel.
  `audio_io::WavStreamWriter` is the writer underneath: WAV block by block, staged and
  renamed on close. `dsp::transport::RecordSchedule` (header-only) makes a take a whole
  number of bars: it starts on the next bar line and ends on one, at the exact sample, after
  `stop()` or after the number of bars given to `arm()`; an optional tail is recorded after
  the last bar and kept apart from the musical length; `status()` gives a display the phase,
  the count-in, the bars recorded and the bars left. Guide: `docs/sphinx/recording.md`.
  Tests: `WavStreamWriter.*`, `MultitrackRecorder.*`, `Take.*`, `TakeExport.*`,
  `RecordedTake.*`, `RecordSchedule.*`.
- `AudioIODeviceCallback::set_block_host_time_us()`: the host time of the block the next
  `process()` renders, on iOS and macOS from the output unit's render timestamp
  (`mHostTime`), for `LinkTransportClock::set_host_time_us()` instead of its wall-clock
  filter. Chosen so that adding `get_output_latency_samples()` gives when the block's first
  frame is heard (`mHostTime + outputLatency` on iOS, as LinkKit dates it). Not called where
  the device gives no timestamp. Every data callback of a render is dated (by the frames
  delivered since), and a reroute that re-creates the output unit (macOS) re-registers the
  render notification.
- Link on Android: `TANH_BUILD_LINK` builds the Link C++ SDK's Linux platform there, and an
  enabled `LinkSession` holds a Wi-Fi `MulticastLock` so peers are found; the app calls
  `thl::link::set_android_java_vm()` from `JNI_OnLoad` and declares
  `CHANGE_WIFI_MULTICAST_STATE`.
- `LFOSourceImpl::set_phase()` (protected): the phase the next `process()` starts from, for an
  LFO that follows an external timeline such as a tempo-synced LFO locked to the transport's beat.
- `AudioDeviceManager::get_output_latency_samples()`: the playback device's estimated output
  latency in frames, for `LinkTransportClock::set_output_latency_samples()`. On iOS it is the
  route's `outputLatency` plus `IOBufferDuration`, queried live (call it again after a route
  change); elsewhere the buffered frames ahead of the callback.
- `AudioDeviceManager(std::span<const AudioBackend>)`: the backends the context tries, in
  order, keeping the first that initialises, e.g. `{AudioBackend::Alsa}` for raw ALSA with no
  sound server; an empty span, like the default constructor, keeps miniaudio's order (on Linux
  PulseAudio, then ALSA, then JACK). `AudioDeviceManager::backend()` says which backend the
  context uses (`std::nullopt` when none initialised), and `audio_backend_to_string()` /
  `audio_backend_from_string()` give and parse the lower-case names. Tests: `AudioBackend.*`,
  `AudioDeviceManager.*Backend*`. Docs: `audio_io.md`.
- `AudioDeviceManager::initialise()` takes the device roles to open as a new last parameter,
  `AudioDeviceManager::DeviceRoles` (a set of `Playback`, `Capture` and `Duplex`, combined
  with `|`, tested with `&`). The default, `All`, opens every role the given devices allow, as
  before; `Duplex` alone opens just the duplex device, so a caller with only a duplex callback
  no longer holds the card with an idle playback and an idle capture device (on raw ALSA
  without dmix those kept the duplex device from opening). With no requested role open,
  `initialise()` returns false and leaves every device closed. `open_device_roles()` says
  which roles opened; the log names the requested and the opened roles, and a device
  miniaudio fails to open is logged as a warning with miniaudio's reason. Tests:
  `AudioDeviceManagerRoles.*`, on the null backend. Docs: `audio_io.md`.
- `AudioDeviceManager::initialise()` takes miniaudio's share mode for the devices it opens as a
  new last parameter, after the roles: `AudioDeviceManager::ShareMode` (`Shared`, the default
  and the behaviour so far, or `Exclusive`). On ALSA, `Exclusive` opens a `:card,dev` device
  as `hw:card,dev` with the requested period instead of through `dmix:` / `dsnoop:`, whose
  period follows the dmix configuration. WASAPI, DirectSound (playback), OSS and AAudio (as a
  request) honour it too. PulseAudio, JACK, Core Audio, WinMM, audio4, OpenSL ES and Web Audio
  refuse it, so the device does not open. sndio and the null backend ignore it. The share mode
  is logged with the roles. Tests: `AudioDeviceManagerShareMode.*`,
  `AudioDeviceManager.ExclusiveFailsWhereTheBackendHasNoExclusiveMode`. Docs: `audio_io.md`.
- `AudioDeviceManager::xrun_counts(DeviceRole)` and `late_callback_count(DeviceRole)`, for
  choosing a buffer size by measurement; both lock-free from any thread and counted since the
  last `initialise()`. `xrun_counts()` (`AudioDeviceManager::XrunCounts`) has the under- and
  overruns the backend reported: through miniaudio 0.11.24 only ALSA reports any, a capture
  overrun or a playback xrun the driver raises, which miniaudio logs and a log callback counts
  for the role whose device runs on the logging thread, and the corrections of a playback ring
  whose writes fell behind (see Fixed). `late_callback_count()` times the callbacks on every
  backend: how often they fell a whole buffer (period × periods, at least two) behind the frames
  they delivered, the lag
  adding up from callback to callback, so a sustained overload counts as well as one long gap.
  Why, backend by backend, and what the buffer is on ALSA: `audio_io.md`, "Counting xruns".
  Tests: `XrunMonitor.*`, `LateCallbackBuffer.*`, `AlsaXrunLog.*`, `AlsaXrunHook.*` (the hook
  on a `ma_log` of the test's own), `AudioDeviceManagerRoles.NoXrunsAreReportedOnTheNullBackend`,
  `AudioDeviceManagerRoles.ACallbackHeldPastTheBufferMakesTheNextOneLate`, and the opt-in
  `HardwareTests.DISABLED_AlsaCaptureOverrunIsCounted`.
- `LFOSourceImpl`: three waveforms. `Noise` eases from one random target to the next each
  cycle (smooth, unlike S&H). `Steps` and `Table` read a table the host provides through
  `table_size()` / `table_value()`: one entry per step, or a Catmull-Rom curve through the entries that wraps back to the
  first entry (a drawn shape). `restart_cycle(phase)` starts a new cycle (a new S&H / Noise value)
  at a phase, e.g. on a note; a new cycle reached through `set_phase()` draws a new Noise target too. Tests: `LFOSource.{StepsHoldsOneTableEntryPerStep,TableInterpolatesAndWrapsToTheFirstEntry,EmptyTableOutputsZero,NoiseIsContinuousAndInRange,SetPhaseJumpsTheCycle,RestartCycleDrawsANewSampleAndHoldValue}`.
- `GrainEngine::triggered_count()` and `GrainProcessorImpl::grains_triggered()` /
  `notes_started()` / `gate_held()`: running counts of started grains and notes (wrapping) and
  the gate as last seen, so a host can clock or gate a modulator from a voice. Test:
  `GrainEngine.TriggeredCountCountsEveryStartedGrain`.
- MIDI as notes, controllers and modulation sources, on top of the packets. `midi::EventStream`
  turns a block's packets into `midi::Event`s once per block: `EventDecoder` gives MIDI 1.0 and
  MIDI 2.0 one float form (7 to 32 bits scaled to 0 to 1, pitch bend to -1 to 1, an RPN / NRPN
  one event in both protocols, MIDI 2.0 per-note pitch bend, pressure, timbre and pitch as
  note expressions), and `VoiceAllocator` gives every note a voice (free voice released longest
  ago, else the oldest note's) and resolves what reaches it into three expressions per voice:
  `Tuning` in semitones, `Pressure` and `Timbre`. MPE is part of that: zones from the MPE
  Configuration Message (RPN 6) or `set_zones()`, bend ranges of 48 / 2 semitones until RPN 0
  changes them, member-channel bend, pressure and CC 74 as the note's own, the manager
  channel's for the whole zone. The sustain and sostenuto pedals (CC 64, 66) keep voices
  sounding after their keys are up, and pedal-held voices are stolen before held keys. All
  Notes Off / All Sound Off and `EventStream::release_all()` end sounding notes. `midi::Monitor` keeps what a display needs without locks: the last value
  of every controller, bend and pressure per channel, held keys, what each voice plays (key,
  tuning, pressure, timbre), the controller that moved last (for MIDI learn) and a bounded log
  of the events. With Modulation built,
  `tanh/modulation/MidiSources.h` adds `MidiControllerSource` (one CC, NRPN, pitch bend or
  channel pressure as a global source, inactive until it first moves, with optional smoothing
  and soft takeover) and `MidiNoteSource`
  (gate, pitch, velocity, pressure or timbre per voice), both sample-accurate; Modulation then
  links `tanh::Midi`. Guide: `docs/sphinx/midi.md`. Tests: `MidiEventDecoder.*`,
  `MidiVoiceAllocator.*`, `MidiEventStream.*`, `MidiMonitor.*`, `MidiControllerSource.*`,
  `MidiNoteSource.*`.
- `tanh::Midi` (`TANH_BUILD_MIDI`, on by default; `include/tanh/midi/`, namespace `thl::midi`): the
  form MIDI has inside the library. Every message is a Universal MIDI Packet (`Ump`): MIDI 1.0
  as type 2 (system type 1, System Exclusive type 3) at its own resolution, MIDI 2.0 as type 4.
  `Midi1StreamParser` turns a MIDI 1.0 byte stream into packets (running status, real-time bytes
  inside a message, messages split across calls), `UmpByteReader` and `for_each_ump()` read UMP
  from big-endian bytes and from host-order words, `convert_to_midi1()` gives plain MIDI 1.0
  short messages back (MIDI 2.0 scaled down by the translation rules), and `InputQueue` carries
  timestamped packets from any number of receive threads to the audio thread without locks,
  counting what it drops when full. `DeviceManager` lists the MIDI inputs, opens them (all of
  them by default), follows hot-plugging and delivers into one queue; on macOS and iOS it is
  backed by CoreMIDI (MIDI 1.0 or 2.0 on request, a virtual input other apps can send to, a
  run-loop thread of its own when the process has not used CoreMIDI yet, one MIDI client
  per process that is never disposed, and a warning when a startup check finds that device
  changes would go unnoticed); on Android by
  `android.media.midi` (API 23+, MIDI 1.0 devices and, from API 33, Universal MIDI Packet
  devices; the app compiles in `android/java` and calls `thl::midi::set_android_java_vm()` in
  `JNI_OnLoad`); elsewhere `supported()` is false. `thl::AudioMidiProcessor` is the engine interface a host calls with a
  block's audio and its events (`BlockEvent`, MIDI packets with a sample offset), and
  `thl::AudioMidiCallback` runs such an engine from the audio device and the MIDI inputs:
  `StreamClock` builds the stream's clock from the callback times (late, bursty or chunked
  callbacks and clock drift included) and `BlockEventCollector` gives every packet the sample
  offset of its timestamp, so MIDI and audio are aligned to the sample with a constant delay of
  one full-size block (`EventPlacement::Immediate` puts events at the block start instead, for
  the shortest delay); MIDI sent before a stream started is discarded, not played late. Depends
  on Core. Tests: `MidiUmp.*`, `MidiUmpByteReader.*`,
  `Midi1StreamParser.*`, `Midi1Converter.*`, `MidiInputQueue.*`, `MidiDeviceManager.*`,
  `MidiPortReader.*`, `MidiStreamClock.*`, `MidiBlockEventCollector.*`, `AudioMidiCallback.*`,
  `CoreMidi.*` (macOS and the iOS simulator, through virtual ports);
  `test/android/midi/run.sh` (`just test-android-midi`) runs the Android backend on a device or
  emulator against virtual MIDI devices, hot-plug included.
- `THIRD_PARTY_NOTICES.md`: the third-party code the components embed (pffft, miniaudio,
  nlohmann/json, readerwriterqueue and the zlib-licensed semaphore in it, Signalsmith Stretch
  and Linear, and with `TANH_BUILD_LINK` Ableton Link, its Asio and LinkKit), with version,
  source, component and licence text, installed to `share/doc/tanh`. A product that ships
  tanh-lib carries these notices.
- Host hand-over, as a DAW's Touch mode: a Replace / ReplaceHold routing with
  `ModulationRouting::m_share_with_host` shares
  its target with the host. The last of the two writers to become active owns it;
  when the owner stops, the other takes over if active, else the value stays. Every
  hand-over crossfades (`HostShareTimes`: take 20 ms, return 50 ms, host hold 300 ms;
  `ModulationMatrix::set_host_share_times()`), flagging change points at least every
  32 samples while it moves. Host activity: `ParameterBinding::m_host_change_stamp`
  (a counter the backend bumps on every host write; `StateParameterBackend` binds
  `ParameterRecord::m_change_stamp`, bumped by every write through `State`) and the
  gesture flag.
  `ModulationSource::output_activity()` separates "driven" from "value valid" (an XY
  pad's x / y: touch, playback or latch); `"share_with_host": true` is serialised.
  Tests: `HostShare.*`. Docs: `host_parameters.md`.
- `tanh::Parameters`: what a parameter is (`ParameterDefinition`, `Range`,
  `ModulationScope`, `parameter_type_of<T>()`) and the lookup errors
  (`ParameterNotFoundException`, `ParameterTypeMismatchException`), shared by State
  and Modulation in `tanh/parameters/`. AGPL-3.0; built whenever State or Modulation
  is (no option). Install test: `test/install-modulation`.
- `thl::modulation::ParameterBackend`: `ModulationMatrix` reads parameters through a
  backend (`find(key)` returns definition, base atomic and gesture flag) instead of
  `thl::State`, so a host binds its own parameter store without mirroring it. A
  binding that moved (`State::clear()` and the key created again, with audio stopped)
  is taken up by the next `get_smart_handle()` / `add_routing()` for that key, which
  keeps its first definition; a binding without a base atomic is rejected
  (`std::invalid_argument`). `from_json()` resolves its routings' targets. An unknown key
  throws through `throw_not_found()` (`ParameterNotFoundException`, or State's
  subclasses for a State-backed matrix).
  `ModulationMatrix(thl::State&)` keeps working through `StateParameterBackend` and,
  with `state()`, is only declared when tanh is built with State. Modulation builds
  with `TANH_BUILD_STATE=OFF` (CI job `modulation_without_state`). Tests:
  `ParameterBackend.*`, `StateParameterBackend.*`. Docs: `host_parameters.md`.
- `ModulationMatrix::set_routing_enabled()` / `set_routings_enabled()`: a disabled
  routing writes nothing, Replace included (depth 0 does not silence it), and drops
  its hold. No rebuild: the audio thread reads the flags once per block through a
  wait-free seqlock, so a batch lands whole. Edges and the first block after a
  rebuild flag offset 0; a zero-sample block keeps the edge, and a disable undone
  before the next block still drops the hold. `"enabled": false` is
  serialised only when disabled. Tests: `RoutingEnabled.*`.
- `thl::modulation::BlockProcessor`: work a `ModulationMatrix` runs once per block
  before any source (`add_block_processor()`), given a `BlockContext` with the block
  length and the transport passed to `process()` / `process_with_scope()`. Like a
  source, it lives in the `ProcessingConfig`: adding or removing one rebuilds the
  schedule, which drops active ReplaceHold holds, and `remove_block_processor()`
  returns once no block runs it.
- `tanh::Link` (`TANH_BUILD_LINK`, off by default for its licence):
  `thl::link::LinkSession` over the Link 4.1 SDK (pinned commit) on macOS, Linux and
  Windows and LinkKit 4.1.2 (pinned SHA256, CMake 3.28+) on iOS, with
  `capabilities()` for what each SDK lets the app control. `LinkTransportClock` sits
  in DSP behind the `LinkBackend` seam (`timeline_backend()`), takes the callback's
  host time through `set_host_time_us()` (else a `HostTimeFilter` maps the sample
  time to host time), compensates output latency and applies requests at the output
  time with launches quantized to the session's quantum (`set_quantum()`). A peer's
  tempo change dated within 50 ms of the block is `k_tempo_changed`, not `k_jumped`;
  a stop dated ahead lands in its block; the first realignment within 1.5 s of an
  epoch change is the `k_timeline_reset`, while our own play or seek right after it
  is a plain jump. Link Audio: `audio_channels()`, `set_audio_input()` and the
  `audio_backend()` seam (received buffers in, our output out, sent with the clock's
  capture of the same block); `LinkAudioReceiver` plays the received channel on the
  local beat grid a latency behind. Built and tested in every desktop and iOS
  preset. Tests: `LinkTransportClock.*` (fake session), `HostTimeFilter.*`,
  `LinkAudioReceiver.*`, `LinkSession.*`, `LinkAudioCodec.*`, and with the label
  `link-peers` (excluded by the presets) `LinkPeers.*`, `LinkPeersAudio.*`. Docs:
  `transport.md`.
- `thl::dsp::transport::TransportInfo`: trivially copyable per-block snapshot with
  the flags `k_jumped`, `k_started`, `k_stopped`, `k_tempo_changed` and
  `k_timeline_reset`, derived for every clock by a `ContinuityTracker` that absorbs
  jitter and in-block tempo changes, so consumers react to flags and never compare
  beats. A block that continues the previous one starts exactly at its end, so a
  division boundary on a block edge counts once, and a block lands on the source's
  end, so it is in phase with it (after a large tempo drop with a smaller block that
  block holds or runs back to get there); a non-finite beat or tempo holds the
  block. `HostTransportClock` follows the host's playhead with fallbacks for omitted fields, ignores non-finite
  host values, and takes the tempo from the host's beats when the host sends the
  beat but no tempo. Tests: `TransportInfo.*`, `ContinuityTracker.*`,
  `TransportClock.*`, `HostTransportClock*.*`. Docs: `transport.md`.
- `thl::dsp::utils::Mixer`: mixes any number of buffer views into one, each input scaled by a
  gain from its weight. `Mode::Sum` takes the weights as the gains; `Mode::Mix` normalises them
  to their p-norm (`set_p()`: `k_amplitude` 1 for correlated inputs, `k_compromise` 4/3,
  `k_power` 2 for uncorrelated ones, `k_peak` infinity), so only their ratios matter and a mix
  keeps its level while it glides. Weights (one at a time or `set_weights()`), p and the mode
  glide over a ramp time (20 ms by default); `passes_only()` tells when a settled mix is one input
  unchanged, so a caller can skip work. The output may be one of the inputs. Real-time safe
  after `prepare()` (by @jstolberg). Tests: `Mixer.*`.
- `thl::RCU::add_reader()` / `read_scope(reader)` (`core/threading/RCU.h`): a reader slot
  (`RCU<T>::Reader`) owned by the RCU instance, not by a thread, so a host rendering on changing
  threads no longer allocates and locks on the audio thread. A slot has one user at a time, and
  one user must be ordered before the next by happens-before (the host's own call order, a
  mutex, an atomic claim flag with acquire / release): nothing checks it. Tests:
  `RCU.OwnedReaderProtectsAcrossChangingThreads`, `RCU.SlotPoolWithOneUserAtATimeProtects`,
  `RCU.SlotScopeIsRealtimeSafeOnAnUnregisteredThread`.
- `thl::RCU::stage_update()` / `stage_replace()` and `commit()` (`core/threading/RCU.h`): a
  publication in two steps, for a change that spans several RCUs (or an RCU and state of the
  caller) and must not stop half-way. A stage is the first half of `update()` / `replace()`: it
  makes the next version and the room to retire the one it will replace, may throw, and then
  has changed nothing. It returns a move-only `RCU<T>::Staged`, which frees the version when it
  is dropped. `commit(Staged&&)` is the second half: `noexcept`, without an allocation, it
  publishes, retires and reclaims as `update()` / `replace()` do and blocks only where they
  block. Stage everything, then commit everything. Between a stage and its commit nothing else
  may be published in that RCU (asserted in debug builds; a release build still publishes, but
  may then allocate); the RCU holds no lock between the two calls, so that exclusion is the
  caller's mutex. Tests: `RCU.StageThenCommitIsUpdateAndReplace`,
  `RCU.ReadScopeAcrossCommitKeepsItsVersion`, `RCU.TwoRcusStagedThenBothCommitted`, and
  `RCUAllocation.*` in a new executable, `test_core_allocation`, which replaces the global
  `operator new` to count the allocations of a call and to fail each one in turn.
- `thl::TripleBuffer<T>` (`core/threading/TripleBuffer.h`): a wait-free single-producer /
  single-consumer latest-value mailbox. Its slots and the two sides' indices are
  `k_cache_line_size` apart, so it is at least six cache lines (768 bytes). Tests:
  `TripleBuffer.*`.
- `thl::SeqLock` (`core/threading/SeqLock.h`): the sequence counter of a wait-free seqlock over
  atomics. Tests: `SeqLock.*`.
- `thl::core::uptime_ns()` (`core/Clock.h`): the uptime clock of UITouch, NSEvent and host times
  on Apple platforms, `steady_clock` elsewhere.
- Sample playback as standalone components, usable without the granular voice
  or any parameter system (design notes: `docs/sphinx/sampler.md`, `slicing.md`,
  `pitch.md`):
  - `dsp::sampler::SamplePlayer`: a varispeed player / looper over
    `SampleView`s, with Start / End / Loop markers or an exact region. End before
    Start plays backwards, and moving a marker never moves the audible head. A
    loop wraps through a crossfade before End (or after the wrap when Loop has no
    room behind it), equal-power, or equal-gain when both ends sit on zero
    crossings. Other discontinuities (source switch, retrigger, one-shot end) are
    crossfaded through a pool of outgoing heads. Tuning lives in
    `PlayerSettings`; `render()` takes a span of alternative sources, and
    `sources_changed()` must be called when the host loads new audio (snapped
    markers are cached against a source's address and length).
  - Its building blocks: `SampleView` with `read_clamped` / `read_wrapped`,
    `LoopRegion`, `LoopMarkers` (minimum span, zero-crossing snap, cache),
    `ZeroCrossing.h`, and `LoopCrossfade.h` (`FadeCurve`, `plan_loop_fade`).
  - `dsp::slicing::SliceMap`: up to 128 slices in frames, trivially copyable for an
    audio-thread handoff, rescaled for sources of another length; `SliceSteps.h`
    for the slice-space mapping and `region_from_window`;
    `valid_normalized_bounds` for host edits.
  - `dsp::slicing::TransientSlicer`: offline band-flux transient detection that
    picks N slices, refines boundaries against the audio and falls back to the
    grid; every threshold is in `Settings`.
  - `dsp::pitch::PitchBank`: pitch-shifted, equal-length copies of a sample, one
    slot per semitone, built across worker threads with Signalsmith Stretch.
    `build()` / `shift()` take the sample rate explicitly and refuse a
    non-positive one.
    Signalsmith is fetched and linked privately, and `test/exports` forbids it
    in the export table.
  - `dsp::utils::mixdown`: mono average of a buffer, for offline analysis.
- `dsp::granular::GrainEngine` is usable standalone: it takes a `GrainParams`
  block, a `HeadMode` (`Spray` / `Scan`), a span of sources and planar output,
  and reports to an optional `GrainVisualizer`.

- `thl::dsp::analysis::SpectrumAnalyser`: the curve of a spectrum analyser display, on top of
  `StftAnalyser`, for a reader thread. Resolution (FFT 1024 to 8192, 75 % overlap), points spaced
  on a log axis (256 from 20 Hz to 20 kHz by default), channels averaged in power; without
  smoothing a point is its band's largest bin (a sine keeps its level), with fractional-octave
  smoothing its band's mean power; tilt in dB per octave around 1 kHz (4.5 by default), speed
  (rises at once, falls at most so many dB per second), freeze (holds the maximum), floor.
  `read_from(SampleProbe&)` drains a probe of the same channel count and starts the frames
  over after a discontinuity. A tilt change moves the held curve at once, a smoothing change
  starts it over; a maximum above Nyquist is clamped to it; a rejected `prepare()` leaves it
  unprepared. One thread for everything (the curve is a view). A full-scale sine reads 0 dB at
  tilt 0. Tests: `SpectrumAnalyser.*`.
- `thl::graph::Graph::add_probe<Probe>(node, ProbePoint, args...)` / `remove_probe(ProbeId)` /
  `probe(ProbeId)`: a probe watches a node's input (its sources mixed) or output (after its
  processor and wet mix), `graph_input()`'s output or `graph_output()`'s input, with the latency
  of that point; it never changes the signal or the graph's latency. Live: no commit, no fade.
  The graph owns its probes (so one probe can never watch two places): it prepares them when
  added and with every `prepare()`, resets them with `reset()`; when a newly committed version
  starts, the probes of its nodes, of the nodes that stopped running and of `graph_output()`
  start over (`graph_input()`'s see a continuous signal and go on), and `remove_probe()` / `remove_node()` delete them once the audio thread no longer
  uses them (at most the block in progress). The returned pointer is for reading. Up to
  `k_max_probes_per_point` per point. Tests: `GraphProbes.*`, including probes added, used and
  removed while the audio thread runs.
- `thl::dsp::probe`: probes watch a signal without changing it. `ProbeBase` gets every block
  read-only through `process(block, latency_samples)` (skipped while inactive,
  `set_active()`); it is not a `BaseProcessor` and never a graph node. `LevelProbe`: peak per
  channel (the highest since the reader last took it, `take_peak()`) and RMS over a one-pole
  window (300 ms by default), as atomics. `SampleProbe`: copies every block into an
  `SpscRingBuffer` for one reader thread (scope, analyser). Wherever the stream is not
  continuous (a `reset()`, the probe coming back from inactive, samples dropped because the
  reader fell behind), `read()` skips what came before and reports a discontinuity, so the
  reader never joins samples across a gap. Readers must not read during `prepare()` (hosts call
  it on the main thread). Tests: `LevelProbe.*`, `Probe.*`, `SampleProbe.*`.
- `thl::core::SpscRingBuffer<T>` (`core/threading/SpscRingBuffer.h`): a multi-channel
  lock-free single-producer / single-consumer ring of samples, e.g. from the audio thread to an
  analyser. The writer appends blocks and never waits: what does not fit is dropped and counted
  (`dropped()`); the reader reads what has arrived, oldest first, or only the newest
  (`read_latest()`), or skips. Capacity rounded up to a power of two; real-time safe on both
  sides (two atomic positions, no locks, no allocation after `prepare()`). Tests:
  `SpscRingBuffer.*`, including one writer and one reader side by side.
- `thl::dsp::fft::StftAnalyser`: the analysis half of a short-time Fourier transform. `push()`
  takes samples in chunks of any size; every hop, once an FFT size has arrived, each channel's
  newest frame is windowed (Hann, or 4-term Blackman-Harris for -92 dB sidelobes), transformed
  (`RealFft`) and handed to the virtual `process_spectrum(channel, bins)`, scaled so a sine of
  amplitude A reads A at its bin (0 dB for full scale). `reset()` drops what was collected, so no
  frame spans a discontinuity. Allocation-free after `prepare()`. Tests: `StftAnalyser.*`.
- `thl::dsp::fft::RealFft`: the FFT of a real signal of a power-of-two size (32 to 65536),
  unscaled forward (as `numpy.fft.rfft`: N / 2 + 1 bins, a sine of amplitude A reads
  A · N / 2), inverse scaled by 1 / N, real-time safe after `prepare()`. The backend is a
  build option, `TANH_FFT_BACKEND` (`cmake/fft-backend.cmake`): `pffft` (default, every
  platform; marton78/pffft v1.1.0 compiled in, BSD-like FFTPACK licence, NEON/SSE) or
  `accelerate` (macOS, iOS: Apple's vDSP). Both give the same bins. Tests: `RealFft.*`
  (against the DFT by its definition, round trip, Parseval), run on either backend.
- `thl::dsp::utils` helpers, real-time safe: `Decibels.h` (`db_to_gain()`, `gain_to_db()`,
  `power_to_db()`, float or double, floored at `k_min_db` = -120 dB or a given floor),
  `TimeConstant.h` (`ms_to_samples()`, `one_pole_pole()`: exp(-1 / samples), 0 for no time)
  and `ParameterValue.h` (`ParameterRange`, `sanitised()`: NaN to a fallback, the rest
  clamped; `to_enum()`). `LimiterImpl`, `EqDesign`, `SvfCoefficients::magnitude_db()` and
  the dynamics blocks use them. Tests: `Decibels.*`, `TimeConstant.*`, `ParameterValue.*`.
- `thl::dsp::dynamics::CompressorImpl`: a compressor and expander on the dynamics
  building blocks. Downward and upward compression and expansion (`Mode`), threshold, ratio
  (infinity limits or gates), knee, range; peak or RMS detector, stereo link (linked, average,
  dual mono), sidechain high-pass; attack, hold, release, auto release; lookahead up to 20 ms,
  reported as `latency_samples()` (the gain moves before the delayed audio); makeup, auto
  makeup, and an internal mix for parallel compression. `process_with_sidechain()` keys it by
  an external signal. Meters: `gain_change_db()`, `input_peak_db()`, `output_peak_db()`.
  Parameters through `get_parameter_float()`, read at every block position; their defaults
  and ranges in `k_parameter_ranges` (a NaN reads as the default). A link change hands the
  gain over, so no channel jumps to an old gain. Tests: `Compressor.*`.
- `thl::dsp::dynamics::LookaheadLimiterImpl`: a brickwall lookahead limiter. The gain each
  sample needs goes through a minimum over the lookahead, a release in dB and a moving
  average over the lookahead, the audio delayed by the lookahead minus one: no output sample
  above the ceiling, the gain alone gets it there (a hard clip catches rounding). Ceiling,
  input gain, lookahead up to 10 ms, release, link (linked or dual mono), true peak (4x,
  97-tap interpolator, +12 samples of latency; holds the ceiling for content up to 0.44 fs).
  `latency_samples()` reports it. Meters: `gain_reduction_db()`, `input_peak_db()`,
  `output_peak_db()`. Defaults and ranges in `k_parameter_ranges` (a NaN reads as the
  default); a link change hands the gain over. Tests: `LookaheadLimiter.*`.
- `thl::dsp::dynamics` (header-only, `include/tanh/dsp/dynamics/`): the building blocks
  of a dynamics processor. `GainComputer`, the static curve in dB for the four modes
  (`DynamicsMode`: downward and upward compression, downward and upward expansion) with
  threshold, ratio (infinity limits or gates), quadratic soft knee and range;
  `LevelDetector`, a peak or one-pole RMS level as a power (a non-finite sample reads as
  silence; a mode change clears the window); `StereoLink.h`, `link_powers()`
  (`StereoLink::Linked`, `Average`; `DualMono` links nothing);
  `GainSmoother`, attack and release in the log domain (attack away from 0 dB, in either
  direction), hold, and an auto release with a slow second stage (switched on, it starts
  from the current gain). Tests: `GainComputer.*`,
  `LevelDetector.*`, `GainSmoother.*`.
- `State::values_to_json(group_prefix = "")`: the values as a nested object, one level
  per path segment (`{"eq": {"bass": 7}}`), the form to save and to give back to
  `from_json()`. Paths start at the root also for one group. A parameter below another
  parameter ("a" and "a.b") cannot be written this way and throws `StateJsonException`;
  `to_json()` holds both.
- `State::from_json()` takes a `State::JsonMode` and returns a `State::JsonReadReport`
  (`m_applied`, `m_skipped`). `Lenient` skips, logs and lists a key that is no parameter
  or a value that does not fit, so a state saved by another version of a program still
  loads; `Strict` (the default) throws as before. `StateJsonException` (with `key()`)
  for a value that does not fit and for a document of no known shape.

### Changed

- **Breaking:** a thread has one policy, `thl::core::ThreadPolicy`: a portable level
  (`ThreadPriority`) with a Linux block (`LinuxThreadPolicy`: `m_fifo_priority`, 0 for the
  default; an optional `m_nice`) and an Apple block (`AppleThreadPolicy`: `m_time_constraint`, a
  `RealtimeConstraint`; `m_relative_priority`, 0 to -15). It is a plain value: copyable,
  comparable (`==`, also on `RealtimeConstraint`) and printable (`to_string()`, also of a
  `ThreadPriority` and a `ThreadState`). Tests: `ThreadPolicy.*`, `ThreadPolicyLinux.*`,
  `ThreadPolicyWindows.*`, `ThreadPolicyApple.*`, `ThreadRealtime.*`. #186.
  - `ThreadPriority` gains `VeryHigh`, between `High` and `RealTime`. The ladder, Linux and
    Android / macOS and iOS / Windows:
    - RealTime: 1 ns timer slack and SCHED_FIFO **4** (was 50) / the time-constraint policy /
      TIME_CRITICAL.
    - VeryHigh (new): nice -10 / QoS user-interactive / HIGHEST.
    - High: nice -5 / QoS user-initiated / **ABOVE_NORMAL** (was HIGHEST).
    - Normal: SCHED_OTHER nice 0 / QOS_CLASS_DEFAULT / NORMAL, **set explicitly**: Normal set
      nothing before, so a thread created from a SCHED_FIFO thread stayed SCHED_FIFO. In a
      process started at a nice above 0 without the right to lower it (RLIMIT_NICE), a Normal
      thread keeps that nice and logs a Warning.
    - Low: nice 10 / QoS utility / BELOW_NORMAL.
    - Background: SCHED_IDLE (refused: nice 19, or `m_nice`) / QoS background / background
      mode.

    On Linux every level below RealTime sets SCHED_OTHER before its nice, and every level keeps
    a thread's SCHED_RESET_ON_FORK (RTKit's threads carry it; a request without it was refused
    on such a thread). Without RLIMIT_NICE a SCHED_IDLE thread cannot leave it, so Background is
    one-way there. A nice orders threads within their scheduling group only (autogroup,
    cgroup), unlike SCHED_FIFO. SCHED_FIFO 4 is the highest value below JACK2's clients (5 at
    its defaults), so the threads stay below the audio threads of hosts that run real-time and
    below the threaded interrupt handlers, and above every thread that is not real-time; the
    comment that put PipeWire at SCHED_FIFO 60 and the JUCE plugin host at 55 is gone.
  - One fallback on every OS: a refused RealTime runs at VeryHigh (on Linux at `m_nice`,
    VeryHigh's -10 by default) and the Warning says so, or says that the fallback was refused
    too. The whole policy is checked on every OS before anything is applied: a value out of its
    range (SCHED_FIFO 1 to 99, nice -20 to 19, relative priority -15 to 0, the time constraint
    outside the kernel's ranges) or a field set that the level does not read refuses the
    request with a Warning per fault, and the thread keeps its scheduling; nothing is clamped.
    On Apple a time constraint outside the kernel's ranges is now such a fault (it was
    RealTime's fallback); one that does not fit the kernel's 32-bit fields, and one the kernel
    refuses, still fall back to VeryHigh, except on a thread that already has a time
    constraint, which keeps it.
  - `Thread::current_state()` reads back what the calling thread runs under: a `ThreadState`
    with the level in effect (a refused RealTime reads VeryHigh where its fallback was granted;
    on Linux the level the library set while the thread keeps the nice it set, else the level
    whose nice range holds the thread's nice), a `LinuxThreadState` (policy, SCHED_FIFO
    priority, nice) and an `AppleThreadState` (time-constraint policy, requested QoS class,
    relative priority).
  - Never apply RealTime to a host's audio thread: on Linux `set_current_policy(RealTime)` sets
    `m_fifo_priority` (4 by default) even on a thread at a higher real-time priority, and on
    macOS and iOS it replaces the time constraint a thread already has (a Core Audio I/O
    thread's) with `m_time_constraint`. On macOS and iOS a thread under the time-constraint
    policy stays RealTime: a request for another level is refused with a Warning (the system
    refuses it a QoS class), and a RealTime request only changes its values.
  - On Linux and Android a SCHED_FIFO thread whose RealTime request asks for a higher priority
    and is refused leaves SCHED_FIFO for the VeryHigh fallback (SCHED_OTHER); up to 0.8.0 it
    stayed SCHED_FIFO. That is a thread created from a SCHED_FIFO thread without
    SCHED_RESET_ON_FORK (RTKit's and Android's real-time threads carry the flag, so threads
    created from them start at SCHED_OTHER), or an audio thread asked for RealTime, such as an
    Android app's audio callback (SCHED_FIFO 1 to 3, no rtprio rights). The reasoning for
    SCHED_FIFO 4 is desktop Linux's: on Android, where it is granted (an app is normally refused
    it), it sits above every thread Android's SchedulingPolicyService makes real-time (SCHED_FIFO
    1 to 3).

  Migration:
  - `ThreadOptions{.m_priority = p}` → `ThreadOptions{.m_policy = {.m_priority = p}}`;
    `ThreadOptions::m_realtime` → `m_policy.m_apple.m_time_constraint`.
  - `Thread::set_current_priority(p)` → `Thread::set_current_policy({.m_priority = p})`;
    `set_current_priority(p, constraint)` → a `ThreadPolicy` with
    `m_apple.m_time_constraint = constraint`.
  - `RealtimeConstraint::m_enabled = false` (RealTime without the time constraint) →
    `ThreadPriority::VeryHigh`.
  - `Thread::current_realtime_state()` → `Thread::current_state().m_apple`; `RealtimeState` →
    `AppleThreadState`, `m_policy_set` → `m_time_constraint_set`, `m_period_ms`,
    `m_computation_ms`, `m_constraint_ms` → `m_time_constraint.m_period_ms`, ...
  - `Logger::rt::DrainThread::Options::m_priority` → `m_policy` (Low by default).
  - A Windows thread that asked for High ran at HIGHEST; ask for VeryHigh to keep it there. A
    Linux thread that needs SCHED_FIFO 50 sets `m_linux.m_fifo_priority = 50`.
  - A thread that inherits SCHED_FIFO and must keep it without rtprio rights asks for RealTime
    at or below its inherited priority (`m_linux.m_fifo_priority`), which the kernel grants
    without rights; a RealTime at the default 4 above it falls back to SCHED_OTHER.

  The library's own threads move with it: the file sink, the multitrack recorder, the UDP
  receiver and the toggle switch start theirs at Normal (now SCHED_OTHER nice 0 on Linux even
  when started from a real-time thread), the log drain at Low.
- CI: the build_test job "thread policy with rtprio" runs Core's thread tests with SCHED_FIFO
  and nice rights (sudo prlimit) and once more without rtprio, the rights a hosted runner
  lacks; the merge queue's build_test result needs it.

- `slicing::region_from_window()` takes a Loop (`loop`, default 0): a run of
  several slices re-enters at the start of the slice Loop picks
  (`loop_slice_of_run()`: floor(loop * run), in playing direction, across the
  seam for a wrapped run and at the slice's top for a backward one); 0, the top
  and a one-slice run re-enter at the entry, so the run loops whole as before.
  The granular loop head and the sample player pass their Loop through. Tests:
  `SliceSteps.Loop*`.

- The sample region is Start plus a signed Window, with Loop relative to the region
  (`docs/sphinx/sampler.md`, `slicing.md`):
  - `sampler::SamplePlayer::set_window(start, window, loop)`: a Window in [-1, 1] is the region's
    length from Start, negative to play backwards; Loop is 0..1 of the region in playing
    direction. A region past the sample's end wraps round it (`LoopRegion::wraps()`,
    `to_virtual()`, `from_window()`, `LoopMarkers::resolve_window()`). `set_markers()` keeps
    the absolute, non-wrapping Start / End / Loop.
  - A region change under a playing head no longer moves it mid-pass: it applies at once when
    the head stays inside the new region, waits for the wrap when the head would be left behind
    the new exit, and crossfades a change of direction. A new sample of another length restarts
    the head with a fade-in.
  - Breaking: `granular::VoiceParams::m_sample_end` is `m_sample_window` and
    `m_sample_loop_point` is relative to the region; `GrainProcessorImpl::Param::SampleEnd` is
    `SampleWindow`. `slicing::region_from_steps()` is replaced by `region_from_window()` (a
    Start slice and a run of `slices_of_window()` slices in either direction, wrapping round
    the sample).
  - `slicing::k_max_slices` is 128 (was 64), and `TransientSlicer::slice_count_for()` turns an
    onset sensitivity into a slice count.

- `thl::dsp::analysis::Follower` (the Rings FM voice's envelope and centroid follower) runs its
  three band detectors on `utils::EnvelopeFollower` instead of its own `slope()` loop, with the
  same coefficients; a detector now flushes to 0 below 1e-30. `band()` is unchanged.

- Licence: more components are Apache-2.0 (SPDX header in every file). Parameters as a whole;
  in DSP the transport (`TransportInfo` and the clocks), `probe/Probe` and
  `utils/{DelayProcessor, Mixer, SmoothedValue, DynamicDelayLine, DspMath}`; in MIDI the
  platform-independent basics (`Ump`, `UmpByteReader`, `Event`, `EventDecoder`, `EventStream`,
  `VoiceAllocator`, `AudioMidiProcessor`, `Midi1Converter`, `Midi1StreamParser`). They include only
  Core and each other. The MIDI device side and everything else stay AGPL-3.0.

- **Breaking:** Net's HTTP part moves into its own namespace, `thl::net::http`, with headers
  under `tanh/net/http/` and no forwarding headers (general networking, UDP and `Sha256`,
  stays in `thl::net`; OSC is `thl::net::osc`). `HttpClient`, `HttpResult`, `HttpStatus`,
  `HttpProgress`, `HttpProgressFn` (`tanh/net/HttpClient.h`) are `http::Client`,
  `http::Result`, `http::Status`, `http::Progress`, `http::ProgressFn`
  (`tanh/net/http/Client.h`); `AssetStore`, `AssetDescriptor`, `AssetFile`, `AssetProgress`,
  `AssetProgressFn`, `InstallResult`, `InstallStatus` (`tanh/net/AssetStore.h`) keep their
  names in `thl::net::http` (`tanh/net/http/AssetStore.h`); `set_android_java_vm()`
  (`tanh/net/AndroidHttp.h`) is `http::set_android_java_vm()` (`tanh/net/http/Android.h`).
  `tanh/net/http.h` includes all three. Members and enumerators are unchanged.
- **Breaking:** `TANH_VERSION` is no longer a PUBLIC compile definition of `tanh::Core`. It is
  defined for `src/core.cpp` only; read the version with `thl::core::get_version()` (or
  `TANH_VERSION` in CMake after `find_package(tanh)`). The value is `git describe`, which
  changes with every commit: on the target it was on the command line of 250 of 278
  translation units, so a compiler cache missed every one of them after each commit (CI hit
  about 10 %, the third-party sources only). Now a rebuild after a commit hits for every file
  but `core.cpp`.
- New CMake option `TANH_TESTS_PER_BINARY` (with `TANH_TESTS_GTEST_FILTER`): one CTest test per
  test executable instead of one per GoogleTest test. CI sets it for macOS x86_64, which runs
  under Rosetta, where starting 2,000 processes took 3.2 minutes; as 35 processes the suite
  takes about half a minute. The test directories register through `tanh_register_gtests()`
  (`cmake/register-tests.cmake`).
- CMake presets `windows-ninja-debug` (Ninja with MSVC from a vcvars environment, `/Z7`) and
  `ios-simulator-ninja-debug` (Ninja with the iOS toolchain file): what CI builds, because
  the Visual Studio and Xcode generators ignore a compiler launcher. The Visual Studio and
  Xcode presets stay for development. An iOS build with another generator than Xcode puts
  `-fobjc-arc` on every compile, as the toolchain's Xcode attribute does for Xcode.
- CI: the compiler cache is ccache from a directory that is one Actions cache entry per
  configuration, saved only by `warm_caches` on `main` (every configuration has a leg there),
  instead of sccache with one cache entry per object; a cache outage is a cold build, not a
  failed one. The iOS job boots the simulator during the build and runs the test bundles'
  executables with `simctl spawn`, three at once. A macOS job that GitHub cancels before it
  starts, because it has no runner for it, no longer fails the `build_test`, `mobile` and
  `install` results (it caused 12 of 21 failed merge groups in two weeks); a job that ran and
  failed, and a cancelled run, still do. ci-actions 0.4.2 retries a transient GitHub API
  error while it checks for such a job: one `HTTP 502` had failed the result anyway.
- CI: `scripts/ci-times.py` and the `ci_times` workflow log how long every merge group and
  every pull request's checks took, on the `ci-metrics` branch, and draw the three charts at
  the bottom of the README; a run far above the median of the seven before it is listed there.
- CI: clang-tidy no longer builds before it checks (the configure step makes everything it
  needs) and the full sweep of the merge queue is split over four jobs (one job took 23
  minutes). Linux arm64 and Windows arm64 are built and tested natively in the merge queue
  (`ubuntu-24.04-arm`, `windows-11-arm`); Windows arm64 was cross-compiled and never run.
  The separate LSan job is gone: the ASan job detects leaks on Linux. The sanitizers and
  Linux arm64 run on pull requests too, not only in the merge queue. The Android job uses
  the runner's own NDK 27 and boots the emulator during the builds. The `macos-x64-debug`
  test preset no longer runs `RoutingEnabled.ToggleNeedsNoRebuildConcurrentWithAudio` and
  `MultitrackRecorder.SlowDiskCostsSilenceNotAlignment`: both are timing tests that are
  flaky under Rosetta, where CI runs that preset, and they run on every other platform.

- `LFOSourceImpl` Smooth (parameter 8) now rounds the shape instead of slewing it: a centred
  Hann average over up to half a cycle (Smooth 1 = 0.5 cycles), so it looks the same at every
  rate and never delays the LFO, and Sine, Triangle, Saw, Saw Down and Square are scaled back
  to their full swing. S&H and Noise smooth across their latch using the cycle before and after.
  `Steps` keeps the one-pole glide (up to ~1 s). Tests:
  `LFOSource.{SmoothRoundsSquareEdgesAndKeepsItsPeaksAndTiming,SmoothKeepsASineAtFullSwingWithoutDelay,StepsGlideSlewsTowardEachStep}`.

- `ThreadPriority::RealTime` on Apple platforms: the time-constraint policy above instead of
  `QOS_CLASS_USER_INTERACTIVE` alone. A RealTime thread must block regularly: the kernel
  demotes one that runs about a second without blocking (see `RealtimeConstraint`).
- `AudioFileSink::process()` no longer writes to the file: it copies the block into a buffer
  and a thread of the sink writes it, so the sink is real-time safe. The file is written
  under a temporary name and appears at its path when `close_file()` has finished it
  (before, a growing file was at the path from `open_file()` on). `get_frames_written()`
  counts the frames accepted; they are in the file when `close_file()` returns.
  `get_frames_dropped()` (new) counts frames the buffer had no room for. `close_file()` now
  returns whether the file is complete at its path, and `has_failed()` (new) says that a
  write failed (a full disk): such a file is not published, where before a part of it stayed
  at the path. `open_file()` with `AudioEncodingFormat::FLAC` now fails at once instead of in
  the encoder.
- AudioIO uses nlohmann_json (already fetched for State and Modulation) for the take
  manifest: build-tree only, the installed `tanh::AudioIO` does not depend on it.
- Granular Position mode (`PositionSprayHead`) can play backwards: Spray is signed
  ([-1, 1]), its magnitude is the window width and a negative Spray reads every grain
  backwards, Position mode's counterpart of End before Start in Loop and Sample mode. The
  region stays the whole sample but reversed, and each grain starts on its picked frame and
  reads backwards. Sliced, the pick is mirrored inside its slice, so a reversed Spray near 0
  enters the slice on its last frame. Before, Position mode always played forwards and
  `GrainProcessor` clamped Spray to [0, 1]. Tests: `PositionSprayHead.NegativeSpray*`,
  `PositionSprayHead.Reversed*`, `PositionSprayHead.SliceReversed*`,
  `GrainEngine.PositionModeNegativeSprayReadsBackwards`.
- `TransportClock` keeps the block itself: a subclass implements `compute_block()` and
  `on_prepare()`, and `prepare()`, `begin_block()`, `end_block()`, `block_info()` (now a
  reference), `beat_at_sample()`, `division_in_block()` and the tempo, signature and
  play getters are non-virtual in the base. `begin_block()` takes only the frame
  count. `sample_position()` counts samples played since `prepare()` on every clock.
  `Division` moved to `TransportInfo.h`. `InternalTransportClock`: a tempo change
  keeps the beat continuous. An API and ABI change for subclasses.
- `ParameterDefinitions.h` and `ModulationScope.h` moved from `tanh/state/` to
  `tanh/parameters/` (the old headers forward, deprecated for one release), and
  `ParameterTypeMismatchException` moved to `tanh/parameters/ParameterExceptions.h`.
  `StateKeyNotFoundException` and `StateGroupNotFoundException` derive from
  `ParameterNotFoundException`. State links `tanh::Parameters`.
- `ModulationMatrix::process()` / `process_with_scope()` take the block's
  `TransportInfo` (optional) for the block processors. Before the first `prepare()`
  they do nothing (sources had no buffers yet).
- `SmartHandle<T>` reads the base value through the backend's atomic: it is built
  from `(std::atomic<T>*, ResolvedTarget*)`. A handle without a target reports a
  default definition (range [0, 1], empty key).
- `ModulationMatrix::prepare()` needs audio stopped, as a host's `prepareToPlay`
  does: it re-prepares every source and block processor and resets the sample
  counter. A same-size `prepare()` during audio was documented as safe but raced
  that state. Sources and block processors added before the first `prepare()` are
  prepared by it, not at once with a default rate and size.
- `thl::graph::Graph` mixes with `dsp::utils::Mixer`: a node's sources (`InputMix`) and its dry
  and wet signals (`MixLaw`); a wet mix glide stays on its law's curve, as before (by
  @jstolberg). What changes: the pace along the curve follows the weights' linear glide instead
  of the wet mix's (DryHeld a quarter of the way from 0 to 1: dry 1, wet 0.33 instead of 0.5);
  `MixLaw::Compromise` is normalised to a 4/3-norm of 1, within 0.09 dB of before (still
  -4.5 dB at 0.5); a change of mix law glides from the old law to the new one along the Mixer's
  normalisation instead of crossfading the two laws' gains; a bypassed or fully wet node stays
  so when its mix law changes (`Mixer::passes_only()` ignores glides that change nothing). A
  delayed source now has a scratch buffer of its own (channels × block size), allocated at
  `commit()`. Tests: `Graph.AWetMixGlideStaysOnTheMixLawsCurve`,
  `Graph.AMixLawChangeLeavesABypassedNodeBypassed`.
- `thl::RCU::update()` / `replace()` allocate the new version and, when the retired list is
  full, its growth, and nothing else. The sweep of exited threads' reader nodes at the end of
  every publication built two vectors, one allocation or more per publication as soon as the
  RCU had a reader; it now unlinks the nodes in place.
- `tanh/core/Numbers.h` includes `<numbers>` wherever the standard library has it
  (`__cpp_lib_math_constants`), so it can be included next to `<numbers>`.
- `thl::core::LockFreeQueue` and `SpscRingBuffer` keep their writer's and reader's positions
  `k_cache_line_size` (128 bytes, `core/threading/CacheLine.h`) apart instead of 64: Apple
  Silicon's cache lines are 128 bytes, so 64 still let them share one. `sizeof(LockFreeQueue)`
  grows by up to 3 · 64 bytes. `SpscRingBuffer::read_latest()` takes its window from one snapshot
  of the writer's position.
- `thl::dsp::utils::BandSplitter` reads crossover parameters itself: the virtual
  `get_crossover_parameter_float()` (non-finite by default: the crossover keeps what
  `set_frequency()` gave it) and `read_crossover_parameters()`, which `MultibandLimiterImpl`
  and `StereoWidenerImpl` now call instead of each repeating it. Overrides keep working.
- **Breaking:** `thl::dsp::analysis::AdaptivePeakPickResult`'s members are `m_peak_indices` and
  `m_threshold` (were `peak_indices` and `threshold`): public data members carry the `m_` prefix
  like those of every other struct, which `.clang-tidy` asks for and the merge queue now
  enforces. Migration: rename the two members where the result of `adaptive_peak_pick()` is
  read.
- Licence: the adaptive peak picker (`include/tanh/dsp/analysis/AdaptivePeakPicker.h`,
  `src/dsp/analysis/AdaptivePeakPicker.cpp`) is under the dsp component's licence, AGPL-3.0
  (`LICENSE`), not Apache-2.0. The two files were added to the dsp component with an
  `SPDX-License-Identifier: Apache-2.0` header and a README sentence to match, but the library
  is licensed per component and the dsp component never was Apache-2.0: only the core component
  is. The header and the README sentence are removed; like every other dsp file, the two carry
  no SPDX line.
- `thl::audio_io::AudioFileWriter::write_to_file()` takes its buffer view by `const` reference
  (was by value), like the other functions that only read a view. Calls compile unchanged; the
  exported symbol changes, so code linked against a shared `tanh_audio_io` has to be rebuilt.
- CI: `clang_tidy result` is a required check, and the `clang_tidy` workflow reports on pull
  requests too. A pull request gets clang-tidy over the `.cpp` files it changes (all of them
  when it changes `.clang-tidy` or the workflow); the merge queue keeps the full sweep. Both
  check the translation units of the Linux `desktop-debug` build, i.e. the entries of its
  compile database under `src/` and `test/`, no longer every `.cpp` file there: a source of
  another platform (`RealFftAccelerate.cpp`) was analysed with a borrowed compile command and
  failed on a header Linux does not have. The sweep's findings on `main` are fixed (see the
  two entries above; the rest changed no interface).
- CI: the `coverage` workflow runs in the merge queue instead of on every push to `main`, so
  the commit is measured before it lands. It stays a non-required check. Cache warming and
  the docs deployment stay on push to `main`.
- `State::from_json()` checks every entry before it writes the first: a call that throws
  leaves the State as it was (it used to keep the keys before the error). A value is
  converted by the type of its parameter, so an integer outside the range of `int` reaches
  a `double` or `float` parameter intact and is clamped for an `int` parameter (both used
  to wrap). A number or bool for a string parameter, an array as a value, and text that is
  no number for a numeric parameter (`"saw"`, which used to be read as 0) now count as
  "does not fit" (`StateJsonException` in `Strict`).
- `ModulationMatrix::from_json()` applies `"parameters"` first and outside its writer
  mutex: when the State refuses them nothing has changed, and the State's listeners may
  call the matrix.
- `State::group_to_json("engine1")` selects the group, its own key and what lies below it,
  and no longer `engine10.*`. A prefix that ends with a dot still selects every key that
  starts with it.

### Fixed

- `core::Thread` on Linux and Android: a RealTime thread gets a 1 ns timer slack
  (`PR_SET_TIMERSLACK`, per thread, unprivileged; a refusal is logged under `thl.thread`) before
  it asks for SCHED_FIFO, so its timed sleeps and waits no longer end up to 50 µs late, the
  kernel's default slack. This mattered most for a thread that is refused SCHED_FIFO (no rtprio
  rights: CI runners, many desktops): its fallback was nice -10 alone, which kept the default
  slack for every timed sleep and wait. A thread granted SCHED_FIFO never had a slack on its
  sleeps, but before Linux 6.12 its futex timed waits (condition variables, semaphores) did; from
  6.12 on, the switch to SCHED_FIFO sets the slack to 0.
  `Thread::set_current_priority(ThreadPriority::RealTime)` does the same. On a Linux x86_64
  machine without rtprio, `sleep_for(100 µs)` on such a thread overshot by 51 µs at the median
  before and by 1.2 µs after.
  Test: `ThreadRealtime.RealTimeHasATimerSlackOfAtMostOneNanosecond`.

- `AudioPlayerSource`: a seek into a streamed file no longer ends the playback. Right after the
  seek the stream reads nothing while it decodes the new position, and the player took that short
  read for the end of the file: it went silent and fired the finished callback after one block (a
  preview from a start point never played). A short read now ends playback only when the cursor
  reached the file's length; before that the block is silence and playback goes on. Test:
  `AudioPlayerSource.SeekIntoAStreamedFilePlaysOnInsteadOfFinishing`.

- `Range::snap()` lands exactly on the grid when the step divides the range: a bipolar -1..1
  range with step 0.01 snapped its middle to -2e-8, which a sign test reads as negative (a
  reversed or mirrored 0). Test: `StateTests.RangeSnapLandsExactlyOnTheGrid`.

- `Monitor::last_controller()` reported the LSB of a 14-bit controller (CC n + 32, sent right
  after CC n), so MIDI learn bound the control's fine half. An LSB right after its MSB on the
  same channel now counts as the MSB's move. Test: `MidiMonitor.TheLsbOfAFourteenBitControllerCountsAsItsMsb`.
- `MidiControllerSource` rendered its whole block every block, moved or not. A source at rest
  now leaves its buffer as it is, so many sources waiting for a binding cost next to nothing.
  Test: `MidiControllerSource.RestingOutputHoldsTheValueOverTheWholeBlock`.
- `MidiControllerSource::waiting_for_pickup()` reads with acquire and the audio thread stores with
  release, so a reader that sees a pickup done also sees `value()` from that block, never the
  value from before the pickup.
- `UdpReceiver::send()` and `UdpSender::send()` waited for room in a full send buffer only
  once. With several threads sending on one socket, another thread could take the room the
  wait had just reported, and the send failed although `k_send_timeout_ms` had not passed
  (seen on the Android emulator: `NetUdp.SendsFromSeveralThreadsWhileItsThreadReceivesAndReplies`
  lost two of 125 sends). The wait is now repeated until that time is up. Tests:
  `NetUdpSendRetry.*`, on the retry alone with scripted sends and a clock of the test's.

- `AudioDeviceManager`'s audio callback logged through the synchronous sinks, which lock and
  allocate: a warning when the first callback's frame count is not the prepared period, and
  on Android the measured Bluetooth SCO rate. Both go through the real-time log queue now,
  and whether the SCO rate is measured is decided in `start_capture()` (a JNI call and a
  string search ran on every callback). Tests: `FirstCallbackPeriod.*`, on the period check
  alone, which is marked non-blocking so that RealtimeSanitizer reports a blocking call in it.

- `AudioDeviceManager` handed miniaudio its data and notification callbacks through a cast of
  functions declared with `void` pointers. Calling a function through a pointer of another
  type is undefined behaviour; UBSan reported it as soon as a test opened a device (the null
  backend tests). miniaudio now gets functions of its own types that forward to them.

- `AudioDeviceManager` keeps an ALSA playback or duplex device's writes ahead of the hardware
  pointer. miniaudio 0.11.24 starts the playback PCM on an empty ring and never stops it, so the
  writes could stay behind the hardware for the whole run, which then played the frames of one
  and two rings earlier: a click on every sound that starts out of silence, in some runs and not
  in others, reported by nothing (#156). Right before miniaudio writes a callback's frames, the
  manager now checks the PCM's room and, behind, writes silence until the ring is full; every
  correction but the first one after a start counts as an underrun in `xrun_counts()`. Tests:
  `AlsaPlaybackLead.*`, `AlsaPlaybackLeadTest.*`, and the opt-in
  `HardwareTests.DISABLED_AlsaPlaybackWritesStayAheadOfTheHardware`. Docs: `audio_io.md`, "A
  playback ring the writes fell behind".
- `Parameter::notify()` notified only from the group of the first path segment, so a
  listener on `synth.filter` never heard a `notify()` of `synth.filter.cutoff`. It now takes
  the route of a write, from the parameter's own group up to the root, and so does
  `StateGroup::notify_parameter_change()` from any group. Test:
  `StateTests.ManualNotificationReachesNestedGroup`.
- `State::create(key, value)` notified listeners with the float default and stored the real
  value afterwards, so a listener saw a rounded double, a wrong int above 2^24 or an empty
  string at creation. The value is stored before the notification. Test:
  `StateTests.CreationNotificationSeesInitialValue`.
- `AudioDeviceManager::add_playback_callback()`, `add_capture_callback()` and
  `add_duplex_callback()` call `prepare_to_play()` before the callback joins the list the audio
  thread reads, as documented. On a running device the audio thread could call `process()` on a
  callback that was not prepared yet.
- `InternalTransportClock`: the time signature is set in one atomic, never seen half
  updated; a seek or tempo request is taken once (it could apply in two blocks);
  `prepare()` keeps the beat, also at a new sample rate, and with an invalid sample
  rate keeps the rate but still flags the next block `k_timeline_reset`; a seek to a
  huge beat no longer overflows; a non-finite tempo is ignored. Tests:
  `InternalTransportClock.{TimeSignatureIsNeverTorn,SeekAppliesOnce,PrepareKeepsTheBeatAtANewSampleRate,InvalidPrepareStillResets,HugeSeekIsSafe,NonFiniteTempoIsIgnored}`.
- `MetronomePlayer` places its clicks on the clock's resolved beats (its slope, not
  bpm / (60 · sample rate)), so a beat on a block edge clicks once. Test:
  `MetronomePlayer.EveryBeatClicksOnceWithAJitteryHost`.
- `RingsResonatorSynthProcessor`: an out-of-range `Model` (e.g. a modulated read below 0 or at
  `Last` and above) is clamped to the valid models instead of indexing the voice manager's
  per-model gain table out of bounds, which crashed the audio thread. Test:
  `RingsResonatorSynthProcessorTest.OutOfRangeModelIsClampedToValidRange`.
- `RingsResonatorSynthProcessor`: changing `Model` or `Polyphony` no longer clicks. A change
  fades the wet signal out over 10 ms, swaps at zero and fades back in over 10 ms (the dry path is
  untouched); a change arriving mid-fade retargets it, and after a swap the next fade-out waits
  20 ms so a value flickering across a choice boundary can't chop the sound. The first render
  after `prepare()` takes the parameters directly. Tests: `RingsModelSwitch.*`.
- `Graph`: a node that turns the phase (its `process_with_dry()` dry signal is not its input,
  e.g. a crossover) no longer steps when its wet mix reaches 0 or leaves it. The bypass passes
  the plain sources, while a blend's dry signal is the phase-matched one; the switch between the
  two came at the end of the fade out and at the start of the fade in. The dry signal now glides
  between them with the wet mix (before the dry delay, so its history stays continuous), and the
  node is bypassed only once it has. Test: `Graph.ANodeThatShiftsThePhaseGlidesIntoBypassAndBack`.
- `thl::RCU`: read scopes on one thread or reader slot nest; closing an inner one freed the
  outer one's version. Test: `RCU.NestedReadScopesKeepTheOuterVersion`.
- `thl::RCU`: destroying an RCU while a thread that read it still runs no longer frees that
  thread's reader node under it (the thread wrote into the freed node on exit, and a new RCU at
  the same address reused it unseen by its writer). Whichever of thread and RCU goes second frees
  the node; a thread's next registration frees what destroyed RCUs left in its registry. Tests:
  `RCU.ThreadOutlivingTheRcuFreesItsNode`, `RCU.NewRcuAtADestroyedOnesAddressRegistersAnew`,
  `RCU.ThreadRegistryDropsDestroyedRcus`.
- `thl::RCU`: destroying an RCU on a thread whose reader registry was already destroyed (an RCU
  with static storage duration that the main thread read, or one owned by a `thread_local`
  constructed before the thread's first read) looked a node up in the destroyed registry:
  undefined behaviour, a segmentation fault at exit with libc++ (macOS, iOS, Android). `~RCU` no
  longer touches thread-local state; the destroying thread's own node is freed like any other
  live thread's, at that thread's exit or its next registration. Test:
  `RCU.DestroyedAfterItsThreadsRegistry` (fails without the fix on libc++ only).
- `thl::RCU::update()` / `replace()` could throw `std::bad_alloc` with the new version already
  published: the retired list grew, and the reader-node sweep allocated, behind the pointer
  swap. They now make every allocation first, so they publish, or throw and nothing has
  changed. An allocation failing in that sweep could also free the nodes of exited threads
  while they were still linked in the reader list; the sweep no longer allocates. Tests:
  `RCUAllocation.UpdateAndReplaceThatCannotAllocateChangeNothing`,
  `RCU.DeadNodeSweepKeepsEveryLiveReader`.
- `thl::dsp::utils::LimiterImpl`: a NaN threshold, attack or release made its gain, and so
  its output, NaN for good (and with it `MultibandLimiterImpl`'s bands). A NaN now keeps the
  parameter's last value; the threshold is clamped to [-120, 24] dB, the times to
  [0.01, 60000] ms. `process()` is `TANH_NONBLOCKING_FUNCTION`. Test:
  `Limiter.NanParametersKeepTheirLastValue`.
- `State::from_json()` reads what `State::to_json()` and `group_to_json()` write (an array
  of `{"key", "value"}` records, other fields ignored), so
  `state.from_json(state.to_json())` restores a State instead of throwing (#53). The
  nested object and an object with whole paths as keys are read as before. With it
  `matrix.from_json(matrix.to_json())` restores the parameters of a `ModulationMatrix`
  on a State. Tests: `StateJsonRoundTrip.*`.
- `StateGroup::clear()` of `engine1` no longer removes the parameters of `engine10`, and
  `is_empty()` no longer counts them.

### Removed

- `SmartHandle<T>::raw_handle()`: a backend has no `ParameterHandle`. Use
  `State::get_handle<T>(key)`; hosts write base values through their own API.
- The `host_time_micros` parameter of `TransportClock::begin_block()` (see Changed): a
  clock that needs host time takes it through its own setter.


## [0.5.0] - 2026-11-01

### Added

- `tanh_add_core_library()` (`cmake/core-library.cmake`): the core component as a library
  of the calling build, `tanh_add_core_library(<target> SOURCE_DIR <tanh-lib> ABI_NAMESPACE
  <ns> [STATIC | SHARED] [LOG_COMPILED_MAX_LEVEL <AUTO | 1..4>] [WITH_JOURNALD] [ALIAS
  <name>])`, with the sources, include directories, public definitions, platform libraries,
  symbol policy and version properties of the core; tanh-lib's own `tanh_core` is defined
  through it. An embedder that must not share a core with its host (anira) fetches tanh-lib
  under its own FetchContent name, populate-only, includes that tree's
  `cmake/core-library.cmake` and builds a private core in a namespace of its own, e.g.
  `tanh_add_core_library(anira_tanh_core ... ABI_NAMESPACE anira STATIC)`: the host's
  `tanh_core` and the private core coexist in one build and one process. The file has no
  include guard; include the copy of the tree you build right before the call. Sanitizers and
  install rules stay with the caller. See `docs/sphinx/symbol_visibility.md`.
- `TANH_ABI_NAMESPACE` (default `AUTO`, which is `v<major>_<minor>` of the version from git):
  the inline namespace of every declaration. `tanh_add_core_library()` writes it as
  `THL_ABI_NAMESPACE` into a generated `tanh/core/AbiNamespace.h` in the library's build tree,
  which is in the core's public include directories and is installed with the core, so every
  consumer compiles against the value the library was built with.
- `scripts/abi-namespace.py`: rewrites every `namespace thl...` opener and closing comment to
  the ABI namespace and adds the include; idempotent, `--check` for CI. Re-run it after a
  rebase that brings in new files.
- `test/abi-namespace` (CTest, Linux, macOS, Windows): `abi_namespace_symbols_<library>`
  checks with nm / dumpbin that every symbol a library defines in `thl` lies in its ABI
  namespace and none of tanh-lib's lies at global scope (the toolchain's own, such as
  libc++'s ABI-tagged `::abs`, MSVC's global `<cmath>` overloads or the sanitizers'
  `__rtsan` helpers, are exempt);
  `test_abi_namespace` links a second core library (`tanh_core_b`, namespace `test_b`)
  beside `tanh_core` and shows separate logger levels, configurations and callbacks;
  `abi_namespace_sources` runs the script's `--check`. The install consumer prints the
  installed namespace.
- `thl::dsp::fx::StereoWidenerImpl`: a multiband stereo widener. Mid and side are
  split by Linkwitz-Riley crossovers (`BandSplitter`), each band's side scaled by
  its width (0 mono, 1 unchanged, up to 2), the mid only through the crossovers'
  all-passes, so mid and side stay in phase. Mono compatible whatever the widths
  (L + R is the mid signal through the all-passes); two bands with band 0 at
  width 0 is mono bass below the crossover. No latency; widths glide over 20 ms;
  `process_with_dry()` gives the input through the same all-passes, phase-matched.
  Widths through `get_band_parameter_float()`, crossovers through
  `get_crossover_parameter_float()` (or `set_frequency()`), read at every block
  position. Anything but stereo passes unchanged. Tests: `StereoWidener.*`.
- Modulation offsets and chains: `ModulationRouting::m_offset` adds to a routing's contribution
  (`source * depth + offset`; with `offset = depth` a bipolar source modulates one way), changed
  without a rebuild by `ModulationMatrix::update_routing_offset()`. `CombineMode::Multiply` makes
  a target a chain: its Additive and Multiply routings are folded in `m_chain_position` order,
  each adding to or multiplying what the ones before it give (mono targets; on a polyphonic
  target Multiply adds, with a warning). Serialised as `"offset"`, `"chain_position"` and
  `"combine_mode": "multiply"`. See `docs/sphinx/routing_chain.md`. Tests: `test_RoutingChain`.

- `tanh::Graph` (`TANH_BUILD_GRAPH`, off by default, on in every preset but wasm; by
  @jstolberg): `thl::graph::Graph`, a `BaseProcessor` of `BaseProcessor` nodes. Edits on the
  control thread take effect at `commit()`, handed to the audio thread with a fade; nested
  graphs, per-node input mix and wet mix, `collect_garbage()`. Latency compensation: the
  faster inputs of every merge and a node's dry/bypass path are delayed, the graph holds
  silence after a commit until every delay is ready. It never pads: its output has the least
  latency its nodes allow (`max_latency_samples()` only sizes the delays), and
  `committed_latency_samples()` gives the latency the committed version will have, for the
  host right after `commit()` (a node whose maximum changed since the last commit counts at it
  until it runs). A node whose latency rises above the maximum it had at the last commit (or a
  nested graph that committed on its own) is compensated at that maximum until the graph
  containing it commits. A bypassed node coming back is `reset()`. Merges sum their sources by
  default (`InputMix::Sum`, or `Average`). Per node, `set_mix_law()` chooses how the wet mix
  sets the dry and wet gains (`MixLaw::Linear`, the default, `ConstantPower`, `Compromise`
  at -4.5 dB, `Parallel`, `DryHeld`), live, a change crossfading over 20 ms. Tests: `test_graph`
  (including edits and commits against a running audio thread), `benchmark_graph`.
- `BaseProcessor::latency_samples()` / `max_latency_samples()` / `set_latency_samples()` /
  `set_max_latency_samples()`: a processor reports its latency (by @jstolberg).
- `thl::dsp::utils::DelayProcessor`: an integer delay that crossfades linearly when the delay
  changes, and can keep its history without changing its input (by @jstolberg). Tests:
  `DelayProcessor.*`.
- `BaseProcessor::process_modulated()` takes the buffer's position in the block
  (`modulation_offset`, default 0), so a caller that runs a block in parts, such as a graph,
  has its nodes read modulation at the block position.
- `BaseProcessor::reset()`: clears what a processor holds from the audio it processed, keeping
  its settings; real-time safe, does nothing by default. `LimiterImpl`, `ParametricEqImpl`,
  `StereoFDN` and `DelayProcessor` implement it.
- `thl::dsp::filter::ParametricEq`: a parametric equaliser of up to 8 bands in series for any
  number of channels, each band a Peak, Notch, LowShelf, HighShelf, LowCut or HighCut
  (12 dB/octave). One trapezoidal state-variable filter (Cytomic) per band and channel. Every
  change of a band or of the design ramps its coefficients over 10 ms, so automation and a
  dragged band do not click; a flat or disabled band costs nothing, also when a field it does not
  use changes. Out-of-range and non-finite settings are clamped or replaced; `prepare()` keeps
  the bands. `response_curve()` and `log_frequencies()` give the settled curve to plot, from
  the caller's settings, on any thread. Real-time safe after `prepare()`. Tests:
  `ParametricEq.*`.
- `thl::dsp::filter::ParametricEqImpl`: `ParametricEq` as a `BaseProcessor`, its parameters
  read through `get_parameter_float()` (the design) and `get_band_parameter_float()` (type,
  frequency, gain, Q, enabled per band), so State and Modulation drive it. Tests:
  `ParametricEqImpl.*`.
- `EqDesign.h`: `EqBand`, `design_band()` and `analog_response()`. `EqDesign::Matched` (the
  default) follows the analogue prototype up to Nyquist: poles by impulse invariance, zeros
  fitted to the prototype's magnitude (Vicanek, "Matched Second Order Digital Filters", 2016,
  for the peak and the cuts; the shelves fitted at DC, their frequency and Nyquist up to Q 2,
  bilinear above, where the fit would miss a resonant shelf's bump). `EqDesign::Bilinear` gives
  the RBJ cookbook's curves. Tests:
  `EqDesign.*`.
- `SvfCoefficients.h`: `SvfCoefficients` (Cytomic's g, k, m0 to m2, with the exact response
  and the conversion to and from `BiquadCoefficients`), `SvfState`, `SvfTick` and `SvfRamp`
  (click-free coefficient ramps), header-only, for any filter built on the trapezoidal SVF. The
  coefficients, states and per-sample gains are double: low bands at high sample rates stay at
  the float output's own noise floor.
  Tests: `SvfCoefficients.*`.
- `ConstellationReverbImpl::set_shimmer_position()`: where the shimmer pitch-shifts
  the tank. `Feedback` (the default, unchanged) shifts each half's output, so the
  shimmer is heard after a round of decay and builds with a long decay; `Input`
  shifts each half's input, the fresh input and the feedback together, so it is
  heard on the first pass, also with a short decay. Tests:
  `ConstellationReverb.*`.
- `thl::core::BufferOperations`: header-only static helpers on the samples of
  buffer views, `copy(destination, source)` and `add(destination, source)`, in
  every channel. `source` is a `ConstBufferView`, so writable views and
  `Buffer`s work too. Both views must have the same channels and samples
  (asserted) and must not overlap. Real-time safe. `BufferView` itself stays a
  pure view. Tests: `BufferOperations*`.
- `dsp::filter::Butterworth`: header-only, per-sample low-, high- or all-pass
  (`Butterworth::Response`) of order 1–4: a 1st-order TPT section and
  trapezoidal SVF sections (`SvfTick`), states in double, so a low cutoff at a
  high sample rate stays at the float output's own noise floor. The static
  `prewarp(f, fs)` limits the cutoff to [1 Hz, `k_max_frequency_ratio` (0.497)
  · fs], a non-finite one to 1 Hz; `process(x, g)` takes the prewarped gain, so
  filters at the same frequency share one `tan()`. Real-time safe after
  `prepare()`. Tests: `Butterworth.*`.
- `dsp::filter::LinkwitzRiley`: crossover of even order 2–8, two Butterworths of
  half the order per band. `process_low()` and `process_high()` can be called
  separately, also with `g`. LR2 and LR6 invert the high band, so low + high is
  an all-pass at every order. Tests: `LinkwitzRiley.*`.
- `dsp::utils::SmoothedValue::is_smoothing()`: whether a glide is in progress.
- `dsp::utils::BandSplitter`: an abstract `BaseProcessor` that splits a signal
  into N bands with N − 1 Linkwitz-Riley crossovers in series. A derived
  processor calls the protected `process_band()` for bands 0 to N − 1, in order,
  every block (asserted). The bands sum to the input through the all-passes of
  every crossover, so their sum before processing is the dry signal.
  `set_frequency()` clamps between the neighbouring crossovers and below
  Nyquist, and glides per sample over 5 ms; the prewarped gain is computed once
  per crossover and sample and shared by all its filters. The requested
  frequencies are kept, so `prepare()` at another sample rate clamps from them
  again; a non-finite one is ignored. `set_frequency()` blocks one crossover at
  its neighbours; `set_frequencies()` sets them all at once, independent of any
  order: crossing requests are sorted, so a crossover sweeping past another
  hands over continuously. `reset()` clears the crossovers. Tests:
  `BandSplitter*`.
- `dsp::utils::MultibandLimiterImpl`: one `LimiterImpl` per `BandSplitter` band,
  summed. Band count and order are constructor arguments; a derived class gives
  every band its threshold, attack and release through
  `get_band_parameter_float()`. `process_with_dry()` writes the sum of the bands
  before limiting, which matches the output below the thresholds (the limiters
  add no latency). `reset()` also releases the limiters. The crossover
  frequencies can come from `get_crossover_parameter_float()`, read at every
  block position and applied together with `set_frequencies()`, so State and
  Modulation drive them like the bands' parameters (non-finite, the default:
  `set_frequency()` decides). Tests: `MultibandLimiter.*`.
- `BaseProcessor::process_with_dry(buffer, modulation_offset, dry)`: also writes
  the dry signal, the input with the phase response of `process()` but without
  its effect, so that wet and dry can be blended. It is computed in the same
  pass, so it follows the same smoothing and modulation. `dry` is output-only;
  an empty `dry` means no dry signal. It is undelayed: a processor with
  `latency_samples()` leaves aligning it to whoever mixes it (a Graph delays a
  node's dry path by it). The default copies the input into `dry` and calls
  `process(buffer, modulation_offset)`: override it if `process()` changes the
  phase. `process_modulated_with_dry(buffer, dry[, offset])` and
  `process_modulated_with_dry(buffer, change_points, dry[, offset])` split both
  at the same change points. Tests: `BaseProcessor.*`.
- `TANH_LINK_COMPILE_COMMANDS` (default OFF; ON in the `desktop-*`, `macos-x64-*`,
  `android-*` and `wasm-release` presets): a top-level configure links
  `build/compile_commands.json` to its tree's database
  (`tanh_link_compile_commands`, tanh-tooling v0.3.0), so clangd follows the tree
  configured last, the wasm tree included.

### Changed

- **Breaking:** every declaration of every component lives in the inline namespace
  `thl::<ns>`: `thl::v0_5` in this release, `v<major>_<minor>` of the version by default (each
  opener reads `namespace thl::inline THL_ABI_NAMESPACE::core {`). Code keeps spelling `thl::...`,
  but every mangled name changes (`_ZN3thl4v0_5...`, `...@v0_5@thl@@`), so everything built
  against tanh-lib must be rebuilt. Two tanh-lib copies with different namespaces — a host's
  and a plugin's, a host's and anira's private core — no longer share code or state in one
  link; before, static archives on macOS, iOS and Windows gave both sides whichever copy the
  link order picked, and the header-only code merged by name on every platform. Migration:
  code that forward-declares a tanh-lib type itself (`namespace thl { class State; }`)
  declares a second, different type, which is ambiguous next to the header and does not link
  without it: include the tanh-lib header instead. A consumer built outside CMake needs the
  installed `tanh/core/AbiNamespace.h` on its include path (it sits next to the other core
  headers).
- **Breaking:** the Net component's Objective-C download delegate is
  `TanhDownloadDelegate_<ns>` (was `TanhDownloadDelegate`): Objective-C class names are
  global to the process, so two copies of Net in one process no longer clash in the runtime.
- The API reference is generated with the ABI namespace filtered out (a Doxygen
  `INPUT_FILTER`), so it documents `thl::core::Logger` as before.
- `Graph`: a node's wet/dry blend takes its dry signal from the node
  (`process_modulated_with_dry()`), phase-matched to its output, and delays it by
  the node's latency as before; a node that shifts the phase (a crossover, a
  multiband processor) no longer combs at a partial wet mix. A nested graph's dry
  signal is still its input. Tests:
  `Graph.ABlendOfANodeThatShiftsThePhaseUsesItsPhaseMatchedDrySignal`.
- `BaseProcessor` has the new virtual `process_with_dry()`, so its vtable
  changed: code that derives from it or calls it across a shared library must be
  recompiled.
- `BaseProcessor` holds its latency (two atomics), has a copy constructor and copy assignment
  and the virtual `reset()`: code that derives from it must be recompiled. `StereoFDN::reset()`
  and `DelayProcessor::reset()` now override it.
- `process_modulated()` no longer calls `process()` for an empty buffer.
- Shared tooling pinned to tanh-tooling v0.3.0 (`.clangd`, `cmake/tanh/`,
  `lint.yml`). `.clangd` now reads `build/compile_commands.json` instead of
  `build/desktop/Debug/`: reconfigure a development preset once to create the link.
  For the wasm tree, start clangd with `--query-driver=**/em++` (see
  `docs/sphinx/contributing.rst`, "Shared tooling").

## [0.4.0] - 2026-09-21

### Added

- `thl::core::RingBuffer<T>`: strided block calls, `push_block(channel, data, count,
  stride)`, `pop_block(channel, data, count, stride)` and `peek_past_block(channel,
  data, count, stride)`. They read or write `data[0]`, `data[stride]`, ... and are
  exactly `count` per-sample calls over that run, so one channel of an interleaved
  host buffer (`data = interleaved + c`, `stride = num_channels`, any channel count)
  moves between the host and the ring without a de-interleaved copy in between. A
  strided pop leaves the elements between the strided ones untouched and
  value-initialises what the ring cannot deliver; an oversized strided push keeps the
  tail of the run; `stride == 1` is the existing call (two `std::copy_n` segments).
  None of them allocates. Tests: `RingBufferStrided.*` (differential against the
  per-sample calls for 1, 2, 3 and 6 interleaved channels across the seam).
- `Net` component (`tanh::Net`, `TANH_BUILD_NET`, **off by default**) — delivery
  of versioned file sets over HTTPS, for shipping model or sample packs that are
  too large to bundle.
  - `thl::net::HttpClient` — GET to a file or a string, `Range` resume, progress
    with cancellation, and cancel from another thread. Backends are
    platform-native (`NSURLSession` today) rather than a vendored TLS stack, so
    certificate validation uses the OS trust store and there is no CA bundle to
    ship or rotate inside a released plugin. Platforms without a backend report
    `HttpStatus::Unsupported`; `HttpClient::supported()` lets a caller check once
    rather than per transfer. Windows, Linux and Android backends are not
    written yet.
  - `thl::net::Sha256` — FIPS 180-4 in plain C++, streaming and whole-file, with
    `matches_hex` that rejects malformed input rather than trusting it. Plain C++
    rather than OS crypto so the component needs one platform matrix (HTTP) and
    not two.
  - `thl::net::AssetStore` — verified, atomic install of a caller-described file
    set into `<root>/<id>/<version>/`. The completion marker is written last, so
    a directory without it is a partial install that `is_installed()` refuses and
    `prune_partial()` clears. Ids, versions and file names from a server are
    validated against path traversal. A failed install resumes without
    re-fetching files that already verify.
  - The component knows nothing about manifests, models or packs: the caller
    supplies `{id, version, files:[{url, name, size, sha256}]}`.
  - Off by default so nothing embedding `tanh::Core` inherits a network stack.

  Tested against a loopback HTTP server rather than a live endpoint — the
  failures worth covering (a well-formed response carrying wrong bytes, a
  declared length that is never delivered, a server ignoring `Range`,
  cancellation mid-transfer) cannot be produced on demand against a real bucket.
  One `DISABLED_` test fetches over real TLS when run with
  `--gtest_also_run_disabled_tests`.

### Fixed

- `dsp::granular::GrainProcessorImpl`: volume modulation stepped the output.
  `VoiceParams::m_volume` is a per-sub-block constant and was applied raw, so it
  was the only unsmoothed term in the voice gain (the ADSR already moves per
  sample) — a hard modulation step, such as a square LFO swinging both rails in
  one sample, reached the output as a discontinuity. The voice gain now ramps
  volume over `k_volume_smoothing_duration` (5 ms), seeded to the current level
  in `prepare()` and again at note-on so a voice starts at its level instead of
  sliding up to it.

### Changed

- **Breaking**, `dsp::granular`: the voice internals were split into the
  components above. Hosts that subclass `GrainProcessorImpl` must change the
  following:
  - `SlicerEnabled`, `LoopEnabled` and `LoopSnap` moved to the end of the
    `Parameter` enum. Hosts that serve parameters by name are unaffected; tables
    indexed by the enum's numeric value must be reordered.
  - `read_slice_map()` takes a `dsp::slicing::SliceMap`, which is frame-based,
    instead of the old normalised 16-slice `granular::SliceMap`. Build it with
    `SliceMap::from_normalized(bounds, total_frames)`.
  - `prepare()`'s `samples_per_block` is now used: it sizes the player's scratch.
  - `granular::SamplePlayer`, `SampleReader`, `SampleRegion` and `SliceMap` are
    gone; use `sampler::SamplePlayer`, `sampler::SampleView`,
    `sampler::LoopRegion` and `slicing::SliceMap`.
  - `GrainEngine` no longer takes a `SampleReader` and `VoiceParams`: see the
    new API above.
  - `HeadPolicy` reads `HeadInputs`.
  - The `k_player_*` and `k_*_varispeed` constants moved into
    `sampler::PlayerSettings`.

  The Sample head now renders source channels and the voice applies the channel
  mode afterwards (`channel_mixer::mix_head`). Grain output is bit-identical
  before and after the split; Sample-mode output differs by at most 1.2e-7 of
  full scale, from floating-point reordering.
- `TANH_WITH_DOCS` now does something — it adds the `sphinx-docs` target — and
  therefore defaults to **OFF** (it was ON and inert). A docs-enabled configure
  requires Doxygen and Python 3; consumers that already set it OFF are
  unaffected.
- `dsp::granular::SamplePlayer`: the equal-power crossfade reads a table instead
  of calling `sin`/`cos` per frame — a block fading the live head plus four
  outgoing tails wanted five transcendentals per frame. Because
  `cos(t * pi/2) == sin((1 - t) * pi/2)`, one quarter-sine table sized to the
  fade length in `prepare()` serves both directions, indexed straight by the
  integer fade counter: exact at every index, so the crossfade values are
  unchanged bit for bit.
- `dsp::granular::GrainProcessorImpl`: the voice gain pass skips the mode-fade
  ramp when the fade is already parked on its target, which is every block
  outside a mode switch. Same output, two fewer compares and a store per frame.

### Added

- Documentation: a Doxygen → Breathe → Sphinx site under `docs/` (the same
  pipeline as anira), published to https://tanh-lab.github.io/tanh-lib/ by the
  new `build_docs_and_deploy` workflow on every push to `main`. `just docs`
  builds it locally. The API reference is generated from `include/tanh/`; the
  README's design notes (symbol visibility, `InputEventQueue` event spreading,
  the Android Bluetooth SCO notes) moved into the docs and the README is now a
  short entry point. Doxygen comments in the audio-io and state headers were
  corrected on the way (`@param` names that no longer matched the parameters,
  `@section` labels reused across classes, a `@copydetails` that copied the
  wrong overload).
- `dsp::granular`: reverse playback from the markers alone — End before Start
  makes Start the entry and End the exit, so the Sample head runs backwards
  (re-entering at Loop) and Loop-mode grains scan and play backwards.
  `SampleRegion` keeps ascending bounds plus `m_reverse` and mirrors only the
  read position (`physical()`), so the loop floor, crossfade pool and
  region-shrink logic are unchanged. Grain reads wrap below zero.

- `dsp::utils::MorphWindow`: a bank of eight grain windows (Rectangle,
  Trapezoid, Half cosine, Triangle, Hann, Gaussian, Narrow, Impulse) morphed
  by a continuous shape value — integers land exactly on a shape, fractions
  blend the neighbours — and skewed by a tilt in [-1, 1] that moves the peak
  by warping time around it. One shared instance, 512-point tables, peak 1,
  silent end points. `GrainProcessorImpl` reads two new parameters,
  `GrainWindowShape` and `GrainWindowTilt` (subclasses must serve them); a
  grain keeps the window it was born with.

- `dsp::granular::GrainProcessorImpl`: engine modes — `EngineMode::GranularPosition`
  (grains sprayed around a parked `Position` with `Spray` / `Tilt`),
  `EngineMode::GranularLoop` (previous scan behaviour) and `EngineMode::Sample`
  (one continuous varispeed head, no grains). New parameters `EngineModeParam`,
  `Position`, `Spray`, `Tilt` extend the subclass `Parameter` enum; subclasses
  must serve them from `get_parameter_*`. Mode switches on a sounding voice fade
  through zero (`k_mode_change_fade_duration`).
- Sample mode in `MonoToStereo` puts half the mono sum in each channel, the
  level a centred grain has under the linear pan law, so a mode switch no
  longer steps the level by 6 dB.
- Sample mode crossfades every head discontinuity — loop wrap, pitch-bank
  switch and retrigger — with a small pool of outgoing heads, so a second
  discontinuity inside a fade never hard-cuts.

### Changed

- `TANH_WITH_DOCS` now does something — it adds the `sphinx-docs` target — and
  therefore defaults to **OFF** (it was ON and inert). A docs-enabled configure
  requires Doxygen and Python 3; consumers that already set it OFF are
  unaffected.
- `dsp::granular::SamplePlayer`: the equal-power crossfade reads a table instead
  of calling `sin`/`cos` per frame — a block fading the live head plus four
  outgoing tails wanted five transcendentals per frame. Because
  `cos(t * pi/2) == sin((1 - t) * pi/2)`, one quarter-sine table sized to the
  fade length in `prepare()` serves both directions, indexed straight by the
  integer fade counter: exact at every index, so the crossfade values are
  unchanged bit for bit.
- `dsp::granular::GrainProcessorImpl`: the voice gain pass skips the mode-fade
  ramp when the fade is already parked on its target, which is every block
  outside a mode switch. Same output, two fewer compares and a store per frame.


- `dsp::granular::GrainEngine` render loop: bank pointers and pan gains are
  resolved once per block per grain, one channel-mode kernel is chosen per
  block, and the window comes from the new `dsp::utils::MorphWindow`.
  Roughly half the CPU at a full pool; `test/dsp/benchmark_Granular.cpp`
  measures it. Idle voices no longer scan the pool and report to the
  visualiser every block.
- Position mode: a Spray window past either sample edge clips to the edge
  instead of wrapping to the other end — what the waveform band shows.

- `dsp::granular` split into components: `GrainProcessorImpl` is now the
  per-voice facade (parameter snapshot `VoiceParams`, master ADSR, mode fade)
  over a pre-allocated `GrainEngine` (grain pool + scheduler, told where to
  start grains by a `HeadPolicy`: `LoopScanHead` / `PositionSprayHead`) and a
  `SamplePlayer` (the Sample-mode head). `SampleReader`, `SampleRegion` and
  `channel_mixer` are the shared, header-only helpers. Constants and enums
  moved to `GranularTypes.h` (still reachable through `GrainProcessor.h`).
  The subclass contract (`Parameter` enum, the three `get_parameter_*` hooks)
  is unchanged. Behaviour differences: a Sustain change now retunes the decay
  slope at once (the per-setter path left the rate stale until another
  envelope parameter moved); lingering grains are always reported finished on
  reset / silence; `prepare()` starts the voice from silence.

### Fixed

- `thl::RCU`: a version could be reclaimed while a reader was still inside the
  read scope that handed it out. A reader entering a section stores its
  generation and then loads the data pointer; the writer stores the pointer and
  then reads the generations. That store-load handshake needs sequential
  consistency, but used `memory_order_release` / `acquire`, which leave a release
  store free to sit in the core's store buffer while the following load runs —
  so the writer could read generation 0 in `cleanup_safe_versions()`, free the
  version, and leave the reader on freed memory. Seen as an intermittent
  audio-thread SIGSEGV on a freed `ProcessingConfig` in
  `ConcurrentRebuild.RepeatedAddRemoveSingleRouting`, reproducible only on some
  x86-64 hosts (Intel Xeon Platinum 8573C). The four handshake operations are
  now `memory_order_seq_cst`; the reader pays one locked exchange per section
  entry, still wait-free. Leaving a section is unchanged.
- `dsp::granular::GrainProcessorImpl`: volume modulation stepped the output.
  `VoiceParams::m_volume` is a per-sub-block constant and was applied raw, so it
  was the only unsmoothed term in the voice gain (the ADSR already moves per
  sample) — a hard modulation step, such as a square LFO swinging both rails in
  one sample, reached the output as a discontinuity. The voice gain now ramps
  volume over `k_volume_smoothing_duration` (5 ms), seeded to the current level
  in `prepare()` and again at note-on so a voice starts at its level instead of
  sliding up to it.


- `ModulationMatrix` / `RCU`: data race between a schedule rebuild and the audio
  thread. `RCU::update` is copy-on-write, so it deep-copies the live value —
  including each `ResolvedRouting`'s `m_held_voice_values` and per-voice
  freshness vectors, which the audio thread writes in place through the const
  routing it is processing. `rebuild_schedule_with_lock` assigns every
  `ProcessingConfig` member anyway, so that copy was discarded immediately.
  New `RCU::replace()` publishes a freshly built value without reading the one
  the readers hold; the rebuild now uses it. `update()` is unchanged and
  documents when not to use it. Caught by TSan via
  `ConcurrentRebuild.PolyReplaceContentionChurnDoesNotCrash` — the existing
  concurrency tests route Additive only and never touch the held state.
- `ModulationMatrix`: crash on the audio thread when a second Replace routing is
  added to a polyphonic target. A rebuild publishes each target's fresh
  `VoiceBuffers` one step *before* the new `ProcessingConfig`, so an in-flight
  audio block still running the old routings can load a buffer whose
  `m_has_replace_priority` has just gone false -> true. That sends a routing
  resolved as single-Replace down the multi-Replace branch of
  `apply_replace_sample_voice`, where it indexes per-voice freshness vectors its
  own rebuild left unsized -- a null dereference on the audio thread. The
  vectors are now sized for every polyphonic Replace routing (contended or not),
  and the multi-Replace branch bounds-checks the voice index. Reproduced by
  `ConcurrentRebuild.PolyReplaceContentionChurnDoesNotCrash`.

## [0.3.0] - 2026-09-03

First release with a changelog: earlier releases (v0.1.0, v0.2.0) are described only by their tag messages (`git tag -n1 v0.1.0 v0.2.0`).

### Added

- `Logger`: configurable platform-sink identity. `LoggerConfig::m_platform_tag`
  (Android logcat tag, journald `SYSLOG_IDENTIFIER`), `m_platform_subsystem` and
  `m_platform_category` (Apple `os_log`) name what the platform sink files records
  under, so an embedder (anira) shows up under its own name in `adb logcat -s`,
  Console.app and `log stream`. Defaults `"thl"`, `"thl"`, `"logger"` keep the
  previous output; an empty string selects the default. Set them before the first
  record: a later `set_config()` applies to records dispatched after it returns, and
  on Apple platforms creates a new `os_log_t` (which the system never releases).
- `Logger`: per-record flags. `LogRecord::m_flags` travels unchanged from the
  emitting site to the sinks (the console, file and platform sinks ignore it; the
  callback sink sees it). New overloads take the flags right after the level:
  `log_with_source(level, flags, source, group, message)`,
  `logf(level, flags, group, fmt, ...)`, `rt::logf`/`rt::log(level, flags, ...)` and
  `rt::Queue::logf`/`vlogf`/`log(level, flags, ...)`; the existing signatures pass
  0. Reserved bits: `k_flag_realtime` (1, set by `rt::Queue::drain()` on every
  record it dispatches) and `k_flag_contract_violation` (2, only ever set by the
  caller). The real-time producers stay allocation- and lock-free (one more
  `uint32_t` in the fixed-size record).
- `Logger`: `LogRecord::m_dropped_before`. A `rt::Queue::drain()` pass takes the
  queue's drop counter before it pops and puts the count on the first record it
  dispatches; every other record carries 0, so summing the field over all records
  received counts every drop exactly once. `format_plain()` appends
  `[N real-time log message(s) dropped before this record]` and `format_logfmt()`
  a `dropped_before=N` field to a record that carries a count.

- CMake: `TANH_LOG_COMPILED_MAX_LEVEL` (`AUTO`, or `1`..`4`) chooses the most verbose log
  level compiled into the call sites. `AUTO`, the default, keeps the historical rule
  (Error only in Release builds, every level otherwise); an embedder that wants its runtime
  level to be the only filter in a shipped build sets `4` as a plain variable before the
  fetch.

### Changed

- `Logger`: the synthetic drop warning of `rt::Queue::drain()` (level Warning, source
  `rt`, group `thl.logger`) is only dispatched when a pass has no record to carry the
  count. Its message is now `real-time log queue overflowed` with the count in
  `m_dropped_before` (and in the rendered suffix), instead of
  `N real-time log message(s) dropped (queue full)` after every pass with drops.

[Unreleased]: https://github.com/tanh-lab/tanh-lib/compare/v0.5.0...HEAD
[0.5.0]: https://github.com/tanh-lab/tanh-lib/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/tanh-lab/tanh-lib/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/tanh-lab/tanh-lib/compare/v0.2.0...v0.3.0
