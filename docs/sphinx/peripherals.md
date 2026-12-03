# Peripherals: switches and angle sensors

`tanh::Peripherals` (`include/tanh/peripherals/`, namespace `thl::peripherals`) reads the
physical controls of an installation on a Raspberry Pi or another Linux board: switches on
GPIO lines, sensors on an I2C bus, read from a fixed-rate loop (Core's `thl::core::ControlLoop`).
Off by default (`TANH_BUILD_PERIPHERALS`); it depends on Core only and links no library of its
own.

| Header | What it gives you |
|---|---|
| `GpioInput.h` | One input line over the GPIO character device, with kernel debounce and edge events |
| `I2cDevice.h` | Register reads and writes of one address on an i2c-dev bus |
| `I2cRegisters.h` | The register access a sensor class goes through: `I2cDevice`, or a fake in tests |
| `As5600.h` | The AMS AS5600 12-bit magnetic angle sensor: raw angle, magnet status and its filters |
| `AngleTracker.h` | Raw angles in; position, motion, speed and the magnet calibration out |
| `ToggleSwitch.h` | A switch on a GPIO line watched on its own thread, or a virtual one |

The hardware classes (`GpioInput`, `I2cDevice`, `As5600`, the hardware `ToggleSwitch`) use
the Linux character devices (`/dev/gpiochipN` with the GPIO uAPI v2, `/dev/i2c-N`) directly,
so no libgpiod or i2c-tools is needed. They compile on every platform; off Linux their
constructors throw `std::runtime_error`. On Linux they throw `std::system_error` (a
`std::runtime_error` whose code is the errno) for a missing device, a line in use or a
missing permission (the user must be in the `gpio` and `i2c` groups). Everything else
is pure and runs anywhere, which is how a simulator (OSC instead of hardware) and the tests
use it. Nothing here runs on the audio thread.

## Reading on a fixed rate

```cpp
#include <tanh/core/ControlLoop.h>
#include <tanh/peripherals.h>

thl::peripherals::As5600 sensor("/dev/i2c-1");
thl::peripherals::AngleTracker tracker;
thl::peripherals::ToggleSwitch record_switch("/dev/gpiochip0", 21);

thl::core::ControlLoop loop(std::chrono::milliseconds(4));
loop.run([&](double now_s) {
    if (const auto raw = sensor.read_raw_angle()) { tracker.update(*raw, now_s); }
    // hand the position, the motion and the switch to the application
    on_tick(now_s, tracker.turns(), tracker.is_moving(), record_switch.is_on());
});
```

The loop is Core's `thl::core::ControlLoop`: it needs nothing from this component. How it keeps
its deadlines, skips and counts the ticks it misses, stops from a `SIGINT` / `SIGTERM` handler
and sleeps on Windows is described in {ref}`core-control-loop`.

## The AS5600's filters

The AS5600 filters the angle before it reaches RAW ANGLE. At power-up it takes the values
burnt into its one-time-programmable memory, and on a chip never burnt that is the slowest
setting: the 16× slow filter, whose step response takes 2.2 ms, and no fast filter. For a
control that should feel immediate (a crank driving a play head) set faster filters once at
start-up, after the constructor and on the thread that reads the sensor:

```cpp
using thl::peripherals::As5600;

As5600 sensor("/dev/i2c-1");
const As5600::ConfigureResult result = sensor.configure_filters({
    .m_slow_filter = As5600::SlowFilter::X2,
    .m_fast_filter_threshold = As5600::FastFilterThreshold::Lsb6,
});
if (result != As5600::ConfigureResult::Ok) { /* log it; the sensor still reads */ }
```

`configure_filters()` sets three fields of the CONF register (0x07 / 0x08) and nothing else.
The figures below are the ams AS5600 datasheet's, revision v1-06 (2018-Jun-20).

The slow filter (`SlowFilter`, SF, Figure 31) trades its step response delay against the
output noise (maximum RMS, 1 σ; a count is 1/4096 of a turn):

| `SlowFilter` | SF | Step response | Noise |
|---|---|---|---|
| `X16` (power-up) | 00 | 2.2 ms | 0.015° (0.17 counts) |
| `X8` | 01 | 1.1 ms | 0.021° (0.24 counts) |
| `X4` | 10 | 0.55 ms | 0.030° (0.34 counts) |
| `X2` | 11 | 0.286 ms | 0.043° (0.49 counts) |

Even at 2× the noise stays far below the ±`motion_counts` (8) of jitter that
`AngleTracker::is_moving()` ignores at rest.

The fast filter (`FastFilterThreshold`, FTH, Figure 33) takes over when the input varies by
more than its slow-to-fast threshold: after a step its output is within an error band two
sampling periods later (at most 150 µs each) and then settles as the slow filter does. Below
the fast-to-slow threshold the slow filter alone is in charge again. The codes are not in
threshold order:

| `FastFilterThreshold` | FTH | Slow to fast | Fast to slow |
|---|---|---|---|
| `SlowFilterOnly` (power-up) | 000 | | |
| `Lsb6` | 001 | 6 LSB | 1 LSB |
| `Lsb7` | 010 | 7 LSB | 1 LSB |
| `Lsb9` | 011 | 9 LSB | 1 LSB |
| `Lsb10` | 111 | 10 LSB | 4 LSB |
| `Lsb18` | 100 | 18 LSB | 2 LSB |
| `Lsb21` | 101 | 21 LSB | 2 LSB |
| `Lsb24` | 110 | 24 LSB | 2 LSB |

The third field is the hysteresis (`Hysteresis`, HYST: off, 1, 2 or 3 LSB); the datasheet
gives its codes and nothing more.

`configure_filters()` reads CONF, replaces the three fields, writes both bytes (0x07, then
0x08) and reads CONF back. The power mode, the output stage, the PWM frequency, the watchdog
and the two bits the datasheet leaves blank keep what they held, as the datasheet asks. It
returns `Ok`, `TransferFailed` (a transfer failed; when it is the first read, nothing has
been written, and when it is a later one, CONF may be partly written: the high byte without
the low one, or both but not read back) or `Mismatch` (CONF reads back other than written).
`read_configuration()` returns CONF, what it holds after a failure too, and
`filters_from_conf()` decodes its filters, e.g. to log them.

- CONF is volatile here: the chip goes back to its burnt values at every power-up, so
  configure it at every start.
- A new configuration takes at least 1 ms to reach the output.
- In a low power mode (PM other than NOM; NOM at power-up unless burnt) the chip runs the
  16× slow filter whatever SF holds.
- `As5600` writes no register but CONF's two. It cannot issue the BURN commands (register
  0xFF), which program the one-time-programmable memory permanently: BURN_SETTING once,
  BURN_ANGLE three times.

`As5600` reaches the chip through an `I2cRegisters`, which `I2cDevice` implements: the
constructor that takes a bus path opens one, the other takes any `I2cRegisters` (the tests
pass a fake that records every transfer).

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

### The bias settles before the debounce starts

`GpioInput` requests its line in two steps. When the kernel sets up its software debouncer
for a line, it reads the line's level once and from then on follows the edges (Linux 6.12,
`drivers/gpio/gpiolib-cdev.c`, `debounce_setup()`: the level is read before the interrupt
that reports the edges is requested); `read()` and the edge events report that debounced
level. Requested with a new bias and the debounce in one go, a line can still be at the level
of its old bias when the debouncer reads it: on the phonograph's Raspberry Pi 5, after a cold
boot, GPIO21 still had its power-on pull-down, so a switch that was open read as on until it
was next flipped (faressc/phonograph-mim#42; a restart of the program read it correctly).
The Pi 5's GPIO controller, the RP1, has no debounce of its own (`pinctrl-rp1.c` handles no
`PIN_CONFIG_INPUT_DEBOUNCE`), so the software debouncer is what runs there.

So the constructor first requests the line as a plain input with its bias, no edge detection
and no debounce, leaves it for `GpioInput::k_bias_settle_time` (10 ms; the constructor blocks
that long), and then enables both edges and the debounce on the same request
(`GPIO_V2_LINE_SET_CONFIG_IOCTL`), which sets the debouncer up from the settled level. The
line stays requested in between, so no other process can take it, and nothing depends on
whether a controller keeps a bias after a line is released. The two configurations are
`src/peripherals/GpioLineConfig.h` (`GpioLineConfig.*` checks them);
`PeripheralsDevice.GpioInputReadsTheLevelOfItsBiasNotOfTheOneBefore` pulls a line down and
requests it with the pull-up straight after, on a device, with its switch open (closed, it
skips). To see that test fail without the two steps, build it on the Pi against the single
request of eeccf49, `git checkout eeccf49 -- include/tanh/peripherals/GpioInput.h
src/peripherals/GpioInput.cpp`, run it, and check the two files out from `HEAD` again. It is a
race: the old request should read the switch as on, as after the cold boot, but need not on
every run.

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
ownership on `/dev/null` descriptors (`FileDescriptor.*`) and the AS5600's register decoding,
and `As5600` runs over a fake `I2cRegisters` (`As5600Registers.*`): the CONF bytes it writes
for every filter setting, the fields it keeps, the read-back, the failed transfers, and that
no write ever reaches the BURN register.
What only a device can show, the reads, the edges, the watcher thread and the I2C transfers,
is in `PeripheralsDevice.*` (`test_Devices.cpp`, Linux only). Each of those tests skips unless
environment variables name a device:

| Variable | Device |
|---|---|
| `TANH_TEST_GPIO_CHIP`, `TANH_TEST_GPIO_LINE` | a GPIO line with a switch (or a jumper) to ground, e.g. `/dev/gpiochip0` and `21`; open the switch for `GpioInputReadsTheLevelOfItsBiasNotOfTheOneBefore`, which skips on a line held at ground |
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
AS5600 keeps only until power-off unless burnt), set the filters to 2× and 6 LSB and then
back to what CONF held (volatile too), and address 0x7F, which the I2C specification
reserves, to see a device that does not answer.
