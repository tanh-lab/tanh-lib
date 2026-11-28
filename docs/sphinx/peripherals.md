# Peripherals: switches, angle sensors, a control loop

`tanh::Peripherals` (`include/tanh/peripherals/`, namespace `thl::peripherals`) reads the
physical controls of an installation on a Raspberry Pi or another Linux board: switches on
GPIO lines, sensors on an I2C bus, read from a fixed-rate control loop. Off by default
(`TANH_BUILD_PERIPHERALS`); it depends on Core only and links no library of its own.

| Header | What it gives you |
|---|---|
| `GpioInput.h` | One input line over the GPIO character device, with kernel debounce and edge events |
| `I2cDevice.h` | Register reads and writes of one address on an i2c-dev bus |
| `As5600.h` | The AMS AS5600 12-bit magnetic angle sensor: raw angle and magnet status |
| `AngleTracker.h` | Raw angles in; position, motion, speed and the magnet calibration out |
| `ToggleSwitch.h` | A switch on a GPIO line watched on its own thread, or a virtual one |
| `ControlLoop.h` | A loop that calls a tick on absolute deadlines and stops from a signal |

The hardware classes (`GpioInput`, `I2cDevice`, `As5600`, the hardware `ToggleSwitch`) use
the Linux character devices (`/dev/gpiochipN` with the GPIO uAPI v2, `/dev/i2c-N`) directly,
so no libgpiod or i2c-tools is needed. They compile on every platform; off Linux their
constructors throw `std::runtime_error`. On Linux they throw `std::system_error` (a
`std::runtime_error` whose code is the errno) for a missing device, a line in use or a
missing permission (the user must be in the `gpio` and `i2c` groups). Everything else
is pure and runs anywhere, which is how a simulator (OSC instead of hardware) and the tests
use it. Nothing here runs on the audio thread.

## The control loop

```cpp
#include <tanh/peripherals.h>

#include <csignal>

namespace {
thl::peripherals::ControlLoop* g_loop = nullptr;
void on_signal(int) { g_loop->request_stop(); }  // one lock-free store
}

thl::peripherals::As5600 sensor("/dev/i2c-1");
thl::peripherals::AngleTracker tracker;
thl::peripherals::ToggleSwitch record_switch("/dev/gpiochip0", 21);

thl::peripherals::ControlLoop loop(std::chrono::milliseconds(4));
g_loop = &loop;
std::signal(SIGINT, on_signal);
std::signal(SIGTERM, on_signal);

loop.run([&](double now_s) {
    if (const auto raw = sensor.read_raw_angle()) { tracker.update(*raw, now_s); }
    // hand the position, the motion and the switch to the application
    on_tick(now_s, tracker.turns(), tracker.is_moving(), record_switch.is_on());
});
```

`run()` calls the tick on a grid of absolute deadlines (`period` apart from the first tick),
so neither the tick's duration nor the scheduler's wake-up latency makes the rate drift.
`now_s` is `thl::core::uptime_ns()` in seconds. A tick that runs past the next deadline is
not made up by ticks in a burst: the deadlines it missed are skipped and counted in
`overruns()`. `set_period()` applies from the next tick. `request_stop()` is safe in a
signal handler; `run()` returns after the current tick, or within 10 ms when it is between
ticks.

The loop is as precise as the platform's sleep: well under a millisecond on Linux and macOS.
Windows sleeps in steps of its 15.6 ms default timer, which would turn a 4 ms loop into a
64 Hz one with three overruns per tick, so there `run()` waits on a high-resolution waitable
timer (Windows 10 1803 and later, about 0.5 ms). That timer leaves the system-wide timer
resolution alone, unlike `timeBeginPeriod()`; older Windows falls back to the default timer.

## Switches

```cpp
thl::peripherals::ToggleSwitch hardware("/dev/gpiochip0", 21, [](bool on) { ... });
thl::peripherals::ToggleSwitch simulated([](bool on) { ... });
simulated.set(true);  // from an OSC handler, any thread
```

The hardware switch requests the line through a `GpioInput` (by default pulled up, active
low: a switch closed to ground is on; 20 ms of debounce in the kernel), reads the starting
position, then waits for edge events on a thread of its own. `is_on()` is a lock-free read
from any thread. The callback runs on the thread that made the change and only when the
position changed (not for the starting position, not for the same value set twice).

## Angle, motion and speed

`AngleTracker::update(raw, time_s)` takes a raw angle (0 .. 4095 for the AS5600) and its
time. It owns no clock and no device, so the same code runs on the sensor and on simulated
or recorded angles. All memory is allocated in the constructor.

- `counts()` unwraps the angle: each step is taken the shorter way across 0 / 4095, so the
  sensor must be read faster than half a turn per update (at 4 ms, 7500 rpm). It starts at
  the first raw angle; + is the sensor's positive direction.
- `turns()` is `counts()` in turns with the magnet correction (below) removed: the position
  a play head follows.
- `is_moving()` is true when the position moved by at least `motion_counts` (8) within the
  last `motion_window_s` (60 ms). What it measures is the centre of a dead band of
  ±`motion_counts` / 2 around the counts, which moves only when the counts push the band's
  edge, so sensor jitter of less than ±`motion_counts` at rest never counts as movement, in
  either direction.
- `rpm()` is the signed speed averaged over the last full turn (at most `rpm_window_s`,
  3 s, back), which cancels the once- and twice-per-turn error of an off-centre magnet
  exactly. It never averages across a stop: after a start it averages over the motion since
  then (at least one motion window), and it is 0 while `is_moving()` is false.

### Seeing a stop

A speed estimated over a full turn lags: it falls as 1 / t after the crank stops, and an
earlier detector that waited for 0.25 s of near standstill (8 counts) heard a stop late and,
with sensor jitter, up to 3 s late. `is_moving()` looks at 60 ms only. On simulated cranking
at a 4 ms update rate:

| Stop | `is_moving()` false after | Stays false |
|---|---|---|
| 90 rpm, instant, ±1 or ±5 counts of jitter | 60 ms | yes |
| 90 rpm, the hand slowing to rest over 0.25 s | 38 ms after it rests | yes |
| 90 rpm, 20° off-centre magnet | 60 ms | yes |
| 90 rpm, the released crank rocking ±2° (4 Hz, decaying) | 84 to 88 ms | from 0.44 s (±1) or 0.67 s (±5 counts) on |

A start is seen 4 ms after an instant start and 36 ms into a start that reaches 90 rpm over
0.25 s; 2 s at rest with ±5 counts of jitter never read as moving. A crank that rocks after
it is let go really moves (25 counts and more per window at first): its swings read as slow
movement until they have died down, and `rpm()` shows them as a few rpm. With
`set_motion(0.06, 40)` the rocking never registers and a stop is still seen within 60 ms,
at the price of not counting cranking slower than about 10 rpm as movement.

### Magnet calibration

A diametric magnet that is not centred on the sensor makes the measured angle run ahead and
behind the true one once per turn (and, less, twice): 20° off centre makes the play head
wobble by ±20°, an audible wow. `AngleTracker` measures and removes it:

```cpp
tracker.begin_calibration();
// ... crank steadily in one direction for about 10 s (at least 3 turns) ...
if (const auto correction = tracker.end_calibration()) {
    tracker.set_correction(*correction);   // store the four numbers with the settings
}
```

During the calibration every update records (time, measured turns) into preallocated memory
(`m_calibration_capacity`, 80 s at 4 ms). `end_calibration()` fits, by linear least squares,
the measured turns against `[1, u, u², u³, sin θ, cos θ, sin 2θ, cos 2θ]`, with `u` the time
normalised to [−1, 1]: the cubic takes up the hand's slow speed changes, the harmonics are the
magnet's error. The error is a function of the true angle, which the fit does not know, so it
runs in rounds: the first takes θ = 2π · measured turns, every further one θ at the angle
corrected by the estimate so far, and each round moves the estimate half way to its fit,
until it settles (at most 24 rounds). A full step would over-correct, the rounds alternating
around the result, and from about 43° of error they would swing ever wider; with half steps
errors of up to about 45° are fitted, more than a magnet that is merely off centre makes.
`turns()` then removes the error at the corrected angle: true = measured − error(true), a
fixed-point iteration from the measured angle to 1e-9 turns. It contracts by the error's
slope, 0.35 per pass for 20°, so a fixed small number of passes would not do.

`end_calibration()` returns nothing with fewer than 3 turns of data, when no calibration was
running, when the angles do not cover the turn (a singular fit), when the rounds do not
settle, and when the error's slope bound `max_slope()`, 2π (|h1| + 2 |h2|), is 0.9 or more:
the measured angle must rise with the true one for `turns()` to remove the error. It does not
apply the result. It takes milliseconds for 10 s of data (about 0.1 s in a Debug build) and
up to some hundred for a full recording; run it on the thread that updates the tracker (the
tracker is not thread-safe).

On simulated data (a hand at 60 rpm, ±15 % uneven at 1.5 Hz, 10 s, ±1 count of jitter) a
20° first and a 3° second harmonic are recovered to 0.004° per coefficient (the first harmonic
as 20.001°), and `turns()` then stays within 0.0006 turns (0.2°) of the true angle at
90 rpm, against 0.059 turns without the correction. Fitting at the measured angle alone and correcting in two passes leaves
0.011 turns at 20°.

## Testing on the hardware

The tests in `test/peripherals` need no device: the hardware classes are tested for their
errors (a missing device, `/dev/null` instead of a GPIO chip or an I2C bus), their descriptor
ownership on `/dev/null` descriptors (`FileDescriptor.*`) and the AS5600's register decoding.
What only a device can show, the reads, the edges, the watcher thread and the I2C transfers,
is in `PeripheralsDevice.*` (`test_Devices.cpp`, Linux only). Each of those tests skips unless
environment variables name a device:

| Variable | Device |
|---|---|
| `TANH_TEST_GPIO_CHIP`, `TANH_TEST_GPIO_LINE` | a GPIO line with a switch (or a jumper) to ground, e.g. `/dev/gpiochip0` and `21` |
| `TANH_TEST_GPIO_INTERACTIVE=1` | also the test that asks you to flip that switch, twice, within 15 s each |
| `TANH_TEST_I2C_BUS` | an I2C bus with an AS5600 at 0x36, e.g. `/dev/i2c-1` |

On a Raspberry Pi with I2C enabled (`dtparam=i2c_arm=on` in `config.txt`, or `raspi-config`)
and a user in the `gpio` and `i2c` groups, build only what the tests need:

```bash
cmake -S . -B build/pi -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTANH_BUILD_PERIPHERALS=ON \
    -DTANH_BUILD_STATE=OFF -DTANH_BUILD_DSP=OFF -DTANH_BUILD_MODULATION=OFF \
    -DTANH_BUILD_AUDIO_IO=OFF -DTANH_BUILD_MIDI=OFF -DTANH_WITH_EXAMPLES=OFF
cmake --build build/pi --target test_peripherals

TANH_TEST_GPIO_CHIP=/dev/gpiochip0 TANH_TEST_GPIO_LINE=21 TANH_TEST_I2C_BUS=/dev/i2c-1 \
    TANH_TEST_GPIO_INTERACTIVE=1 \
    ./build/pi/test/peripherals/test_peripherals --gtest_filter='PeripheralsDevice.*'
```

`gpiodetect` and `gpioinfo` (libgpiod's tools) show which chip carries the header's lines
(their names are `GPIO0` to `GPIO27`); `i2cdetect -y 1` should show the sensor at `36`. Nothing
else may hold the line while the tests run (a running phonograph does): the tests request it
themselves. The I2C tests write one register back with the value it holds (ZPOS, which the
AS5600 keeps only until power-off unless burnt) and address 0x7F, which the I2C
specification reserves, to see a device that does not answer.
