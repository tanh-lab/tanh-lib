# AudioIO: backends, device roles, share mode and Android notes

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

