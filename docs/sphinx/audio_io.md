# AudioIO: backends, device roles, share mode, xruns and Android notes

## Choosing the backends

`AudioDeviceManager()` lets miniaudio pick the backend in its default order: on Linux
PulseAudio, then ALSA, then JACK, so on a desktop where PipeWire runs it goes through
`pipewire-pulse`. To run on raw ALSA, with the hardware device to itself and no sound server
in between, pass the backends to try instead:

```cpp
const std::array backends{thl::AudioBackend::Alsa};
thl::AudioDeviceManager manager(backends);
if (!manager.backend()) { /* ALSA did not initialise */ }
```

The manager tries the backends in the order given and keeps the first whose context
initialises. `backend()` says which one that is, or `std::nullopt` when none did; then
`is_context_initialised()` is false and nothing enumerates. A backend this platform does not
build (`Wasapi` on Linux, say) is skipped, and an empty list behaves like the default
constructor. `AudioBackend::Null` plays to nowhere and records silence without any hardware
(every platform but Emscripten), for tests. For a command-line option or a configuration
file, `audio_backend_from_string()` parses the lower-case names `audio_backend_to_string()`
gives (`"alsa"`, `"pulseaudio"`, `"jack"`, ...), ignoring case.

## Choosing the device roles

Given an input and an output device, `initialise()` opens three miniaudio devices by default:
a playback, a capture and a duplex device, one per kind of callback
(`add_playback_callback()`, `add_capture_callback()`, `add_duplex_callback()`). A caller that
registers only one kind leaves the other devices open and idle on the same card: through
PipeWire that is two extra nodes and threads; on plain ALSA miniaudio opens each of them
through `dmix:` / `dsnoop:`, so the period comes from the dmix configuration, and on a `hw:`
device without dmix the first two hold the card and the duplex device does not open at all.
The `roles` parameter of `initialise()`, after the channel counts, says which devices to open:

```cpp
using Roles = thl::AudioDeviceManager::DeviceRoles;
manager.add_duplex_callback(&engine);
if (!manager.initialise(&input, &output, 48000, 128, 2, 2, Roles::Duplex)) {
    /* the duplex device did not open */
}
manager.start_duplex();
```

`DeviceRoles` is a set: `Playback`, `Capture` and `Duplex` combine with `|` and test with `&`,
`None` is empty and `All` (the default) is every role. A requested role the given devices do
not allow is skipped (Playback needs an output, Capture an input, Duplex both).
`initialise()` succeeds when at least one requested role opened; when none did (`Duplex`
without an input, say) it returns false with every device closed and no callback prepared.
`open_device_roles()` says which roles the last `initialise()` opened (`None` after
`shutdown()`), and the log names the requested and the opened roles, with miniaudio's reason
for a device that did not open.

## Choosing the share mode

The devices `initialise()` opens share the hardware with other clients by default
(`ShareMode::Shared`, miniaudio's `ma_share_mode_shared`). On ALSA that means a device
enumerated as `:card,dev` (miniaudio's default enumeration) opens through `dmix:` (playback)
and `dsnoop:` (capture), and through `hw:` only when those fail. The period then follows
the dmix configuration, not the request: asked for 256 frames, a built-in card can give
1024. An installation that owns its card (no sound server, nothing else playing) asks
for the device to itself, and gets `hw:card,dev` with the requested period:

```cpp
using Roles = thl::AudioDeviceManager::DeviceRoles;
using Share = thl::AudioDeviceManager::ShareMode;
if (!manager.initialise(&input, &output, 48000, 128, 2, 2, Roles::Duplex, Share::Exclusive)) {
    /* not on this backend, or another client holds the card */
}
```

The share mode applies to every device the call opens and is logged with the roles. What
each backend does with `Exclusive` (miniaudio 0.11.24):

| Backend | `ShareMode::Exclusive` |
|---|---|
| ALSA | `hw:card,dev` for a `:card,dev` id. Another id (`default`, ...) opens as given in either mode. Fails with "Device or resource busy" while another client holds the card. |
| WASAPI | An exclusive-mode stream in the device's own format (desktop Windows; not UWP). |
| DirectSound | Playback with the exclusive cooperative level; capture does not open. |
| OSS | The device opened with `O_EXCL`. |
| AAudio | `AAUDIO_SHARING_MODE_EXCLUSIVE`, which AAudio may turn into shared without saying so. |
| PulseAudio (PipeWire through it), JACK, Core Audio (macOS, iOS), WinMM, audio4, OpenSL ES, Web Audio | No exclusive mode: the device does not open ("Share mode not supported"). |
| sndio, null | Ignored: the device opens as in shared mode. |

A device that does not open logs miniaudio's reason, and `initialise()` returns false as for
any role that did not open. miniaudio leaves the fallback to the caller: to accept shared
mode where exclusive is refused, call `initialise()` again with `ShareMode::Shared`.

## Counting xruns

To choose a buffer size by measurement instead of by ear, run the devices under the load
they will have and read two counters per device role, from any thread:

```cpp
using Role = thl::AudioDeviceManager::DeviceRole;
const thl::AudioDeviceManager::XrunCounts xruns = manager.xrun_counts(Role::Duplex);
const uint64_t late = manager.late_callback_count(Role::Duplex);
// xruns.m_underruns (playback), xruns.m_overruns (capture), late
```

Both are lock-free. The audio thread pays a relaxed atomic increment per event and, for the
late callbacks, one clock read per callback. Both count from the last `initialise()`, go on
through stop and start and keep their values after `shutdown()`; a role the last
`initialise()` did not open reads 0. The difference between two readings is what the time in
between gave.

### What the backend reports: `xrun_counts()`

`xrun_counts()` counts what miniaudio reports, and miniaudio 0.11.24 reports little: its
notifications (`ma_device_notification_type`) are started, stopped, rerouted, interruption
began and ended, and unlocked, none of them an xrun.

| Backend | Counted |
|---|---|
| ALSA | Capture overruns, playback xruns the driver raises itself, and a playback ring whose writes the hardware passed, which the manager corrects (below). |
| WASAPI | Nothing. miniaudio sees a capture discontinuity (`AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY`) and logs it as such only when miniaudio itself is built with `MA_DEBUG_OUTPUT` (`miniaudio.h`, 24782 to 24791). A duplex device also logs its recovery from one ("Data discontinuity recovery: ..."), without that define, when it empties the buffer or fails (24826 to 24851), not for every discontinuity. Neither is counted: the log callback is registered on ALSA contexts alone. |
| Every other backend | Nothing. miniaudio queries none of the native counters (AAudio's `AAudioStream_getXRunCount()`, JACK's xrun callback, PulseAudio's underflow callback, Core Audio's processor overload) and reports nothing. |

On ALSA, miniaudio's device thread recovers from an xrun by itself. When `snd_pcm_readi()` or
`snd_pcm_writei()` fails with `-EPIPE` it logs `EPIPE (read)` or `EPIPE (write)` at debug
level, calls `snd_pcm_recover()` (which prepares the PCM again) and `snd_pcm_start()`, and
reads or writes on (`miniaudio.h`, 29870 to 29886 and 29925 to 29948). That log line is the
only trace. So on an ALSA context the manager registers a log callback that counts those two
lines, for the role whose device runs on the thread that logged them: miniaudio sends the
started notification on the device's own thread before its first read or write (42808), and
the manager notes the thread there (`src/audio-io/AlsaXrunLog.h`, tested on a log of its own
in `AlsaXrunHook.*`). A backend that miniaudio does not run on a thread of its own sends the
started notification on the thread that called `ma_device_start()` instead (44283 to 44294);
no xrun is attributed there, which does not matter while only ALSA's are counted. The
callback does a string comparison and an atomic increment; miniaudio holds its log's mutex
while it calls its log callbacks, as for every message it logs. The two messages are
miniaudio 0.11.24's: a `static_assert` on the version stops the build at another one until
they have been checked again.

A capture PCM keeps alsa-lib's default stop threshold, the buffer size
(`snd_pcm_sw_params_default()`), so an overrun stops it in `SND_PCM_STATE_XRUN`, the next
read fails with `-EPIPE`, and every overrun is counted. A playback PCM is another matter.
miniaudio sets its stop threshold to the boundary, "to loop instead of stop in the event of an
xrun" (29484; every ALSA PCM of miniaudio 0.11.24 is in read and write mode, its mmap mode
compiled out at 29273), which alsa-lib documents as disabling the automatic stop: the "device
will do the endless loop in the ring buffer". The kernel's underrun check
(`snd_pcm_update_state()`, Linux 6.12: avail at or above the stop threshold, where avail is
always below the boundary) then never fires, so a playback ring that runs dry plays on with
what it held before, and alsa-lib reports nothing. What still reaches `snd_pcm_writei()` as
`-EPIPE` is an xrun the driver raises itself (`snd_pcm_stop_xrun()`, or its pointer callback
returning `SNDRV_PCM_POS_XRUN`), and that is counted as an underrun.

#### A playback ring the writes fell behind

miniaudio also starts every ALSA playback PCM on an empty ring (`ma_device_start__alsa()`,
29690 to 29700: "the device is started without any data in the internal buffer which will
result in an immediate underrun"). With the stop threshold at the boundary that underrun stops
nothing: the hardware pointer runs on from the start, and the writes land wherever the start's
timing put them, behind it. A duplex device's loop is paced by its capture side, on the same
clock, so the offset holds for the whole run. The hardware then plays what was written one ring
earlier, and two rings earlier whenever the lag reaches the ring: jumps of a ring (4 ms at 192
frames and 48 kHz) that click on a sound starting out of silence, the same click every time,
in some runs and not in others. The callbacks are on time, so `late_callback_count()` does not
see it either. On a phonograph's Scarlett Solo (64-frame periods, a 192-frame ring),
`appl_ptr - hw_ptr` in `/proc/asound/card0/pcm0p/sub0/status` read -66 to -194 in a run that
clicked and -64 to -132 in one that did not.

So on ALSA playback and duplex devices, after each callback (on miniaudio's device thread,
right before miniaudio writes the callback's frames, counted as the device's frames when
miniaudio resamples), the manager asks the playback PCM for its room (`snd_pcm_avail()`). More
room than the ring (`snd_pcm_get_params()`) means that the hardware passed the writes: the
manager writes silence until the ring is full once the callback's frames follow, so the writes
are a ring ahead of the hardware again and the output has one gap of silence instead of the
stale frames (`src/audio-io/AlsaPlaybackLead.h`; `AlsaPlaybackLead.*` and
`AlsaPlaybackLeadTest.*` on a PCM of the test's own,
`HardwareTests.DISABLED_AlsaPlaybackWritesStayAheadOfTheHardware` on a card). It never writes
more than the room the PCM reported, so the write never waits. The first correction after a
start, if it comes while the stream's callbacks deliver their first two rings of frames, is the
start's and not counted; every other one is an underrun in `xrun_counts()`. After an xrun the
driver raised, miniaudio's recovery starts the PCM on an empty ring again, so that underrun
counts twice, once for the `-EPIPE` and once for the correction. Restoring a real stop
threshold instead would not do: that recovery would start the PCM on an empty ring after every
underrun.

### Timing the callbacks: `late_callback_count()`

`late_callback_count()` times the callbacks instead, on every backend: it counts how often the
callbacks fell a whole buffer behind the device. Each callback's start (`core::uptime_ns()`)
is compared with what the previous callback's frames last at the device's rate. The time it
comes later than that adds to a lag; a callback that comes earlier pays the lag back, never
below 0. Each time the lag passes the device's buffer, one late callback is counted and the
lag starts again from 0. So:

- a single callback counts when it starts more than the buffer plus the previous block after
  the previous one;
- callbacks that keep running slower than the device count once per buffer they fall behind,
  although no gap between two of them comes near the buffer (blocks that each take 1.3 of their
  own length, against three periods, count every eleventh block);
- jitter that evens out counts nothing, because the lag of a callback that is late only by its
  wake-up delay is paid back by the next one.

Each block may take 0.1 % longer than its frames last before it adds to the lag: the device's
clock and `uptime_ns()` run apart by their crystals' tolerance (tens of ppm; NTP slews
`CLOCK_MONOTONIC` by at most 500 ppm), and the drift would add up otherwise, 50 ppm into a
late callback every 160 s against an 8 ms buffer. Callbacks slower than the device by less
than that are not counted. The first callback after a start, and after the backend restarts
the stream itself (miniaudio's rerouted and interruption-ended notifications), is never late.

The buffer is the period size times the periods the device opened with,
`internalPeriodSizeInFrames` × `internalPeriods`, at its rate, at least two periods, and of a
duplex device the shorter of its two. On ALSA those are what the card granted.
`AudioDeviceManager` asks miniaudio for no number of periods on Linux, so miniaudio asks for
its default, `MA_DEFAULT_PERIODS`, 3 (43726 to 43749): it requests 3 periods with
`snd_pcm_hw_params_set_periods_near()`, then a buffer of 3 requested periods with
`snd_pcm_hw_params_set_buffer_size_near()`, and takes the granted buffer over the granted
periods as the period (29399 to 29427). The card may round both. With the phonograph's
128-frame periods that is 3 × 128 = 384 frames, 8 ms at 48 kHz, if the card grants them as
asked.

Where the device's buffer is all the buffering (ALSA's hardware ring), falling a buffer behind
means that the ring ran dry (playback) or overflowed (capture). Not every glitch is one: a
playback ring whose writes fell behind while the callbacks kept time is not (above), and a ring
that was not full the last time the callbacks were on time runs dry sooner. On backends that
buffer further on their own (a sound server, Core Audio, AAudio) a late callback is a weaker
sign. It is not an xrun the backend reported, and `xrun_counts()` does not include it.

### Choosing a buffer size

Run each candidate size (on the phonograph's Pi: 64, 128 and 256 frames, on raw ALSA with
`ShareMode::Exclusive`) as long as the installation's load needs to show itself, and take the
smallest at which the underruns, the overruns and the late callbacks all stay at 0.
`HardwareTests.DISABLED_AlsaCaptureOverrunIsCounted` (`test_audio_io
--gtest_also_run_disabled_tests`) checks the whole ALSA path on a machine with an ALSA
capture device: it holds the first capture device's thread for 500 ms and expects an overrun.

## Android Bluetooth SCO (HFP) Notes

Bluetooth SCO (used by the HFP profile) is a synchronous bidirectional codec.
Unlike A2DP (output-only, high quality), SCO carries both playback and capture
in a single link.  Getting audio to flow requires several steps that are easy
to miss:

1. **Permissions** — the app manifest must declare `BLUETOOTH`, `BLUETOOTH_CONNECT`
   (runtime permission on API 31+), and `MODIFY_AUDIO_SETTINGS`.
2. **Capture must run alongside playback** — the SCO codec does not fully
   negotiate the bidirectional channel until both an output and input stream
   are active.  Call `start_capture()` immediately after `start_playback()` when
   the selected input device is a SCO device.

## Android Bluetooth SCO Capture — Sample Rate Bug

On Android, when recording via Bluetooth SCO (HFP profile), the actual audio
codec rate is **16 kHz (mSBC)**, **8 kHz (CVSD)**, or **32 kHz (LC3-SWB,
HFP 1.9+)**. However, every public
Android API incorrectly reports **48 000 Hz** (the system mixer rate):

| API | Returns | Actual |
|-----|---------|--------|
| `AAudioStream_getSampleRate()` | 48 000 | 8 000 / 16 000 / 32 000 |
| `AudioDeviceInfo.getSampleRates()` | [48 000] | 8 000 / 16 000 / 32 000 |
| `AudioRecordingConfiguration.getFormat().getSampleRate()` | 48 000 | 8 000 / 16 000 / 32 000 |

This is an **undocumented platform behavior** — the Android audio HAL
behaviour is **device-specific**: some HALs silently deliver raw codec-rate
frames labelled as 48 kHz, while others genuinely resample to 48 kHz before
the app receives them. No public API can distinguish the two cases.

### Our workaround — callback-based rate measurement

Because Android APIs lie about the SCO capture rate, and the actual behaviour
differs between devices, we **measure the real delivery rate at runtime** by
timing capture callbacks:

1. When `start_capture()` is called, three atomics are reset
   (`m_capture_first_callback_us`, `m_capture_total_frames`, `m_capture_measured_rate`).
2. In `process_callbacks()`, the first capture callback records a timestamp.
   Subsequent callbacks accumulate a frame count. After
   `k_rate_calibration_frames` (16 000) frames the elapsed wall-clock time is
   used to compute the actual rate, which is snapped to the nearest standard
   rate (8 000 / 16 000 / 32 000 / 48 000 Hz).
3. `wait_for_capture_rate_measurement(timeoutMs)` blocks until the measurement
   completes (or times out). The recording flow calls this before opening the
   WAV file so the header sample rate is correct.
4. `get_capture_sample_rate()` returns the measured rate when available; otherwise
   it falls back to the API-reported rate.

This correctly handles both device types:
- Devices whose HAL delivers 16 kHz data labelled as 48 kHz → measurement
  yields **16 000 Hz**.
- Devices whose HAL genuinely resamples to 48 kHz → measurement yields
  **48 000 Hz**.

### Duplex capture

Currently, SCO recording uses a **standalone capture device** (not duplex).
If duplex capture via SCO is ever needed (e.g. real-time monitoring or
effects), the capture side will deliver audio at the real codec rate
(8/16/32 kHz) while the playback side runs at 48 kHz. In that case the capture
audio must be **resampled to the playback sample rate** before mixing or
processing in the duplex callback.

### Relevant source

- `src/audio-io/AudioDeviceManager.cpp` — `process_callbacks()` (rate measurement), `get_capture_sample_rate()`, `wait_for_capture_rate_measurement()`
- A recording flow calls `wait_for_capture_rate_measurement()` and then
  `get_capture_sample_rate()` before it writes the file header

### References

- Android `startBluetoothSco()` docs state SCO input sampling "must be 8 kHz"
  (predates mSBC; modern headsets use 16 kHz)
- Confirmed on Samsung SM-X716B, Android API 36 (March 2026)

