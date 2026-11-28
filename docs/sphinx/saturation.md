# Saturation

`thl::dsp::fx::SaturatorImpl` (`include/tanh/dsp/fx/Saturator.h`) is an asymmetric tanh
waveshaper, oversampled and level-compensated, for any number of channels in place. Signals
that go through it together intermodulate, as they would on one diaphragm: in the phonograph
installation the voice and the cylinder noise are summed first and saturated as one signal,
before the horn's EQ.

It is a `BaseProcessor` like `fx::IntellijelWavefolderImpl` and `filter::ParametricEqImpl`:
a derived class gives the parameters through `get_parameter_float()`, which `process()` reads
at the start of every call (at its `modulation_offset`, so `process_modulated()` applies them
at change points) and `prepare()` once, so the first block starts at them:

```cpp
class Saturator : public thl::dsp::fx::SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;
    std::atomic<float> m_drive_db{9.0f};
    std::atomic<float> m_asymmetry{0.3f};

protected:
    float get_parameter_float(Parameter p, uint32_t /*modulation_offset*/) override {
        return (p == Drive ? m_drive_db : m_asymmetry).load(std::memory_order_relaxed);
    }
};

Saturator saturator;  // 4x; saturator(thl::dsp::utils::Oversampler::Factor::Two) for 2x
saturator.prepare(48000.0, max_block, 1);  // allocates
saturator.process(thl::core::BufferView(mix, num_frames));  // in place, audio thread
```

## The curve

y = (tanh(g x + b) − tanh(b)) · c, with:

- **Drive**: g = 10^(Drive / 20), Drive in dB from 0 to `k_max_drive_db` (24 dB).
- **Asymmetry**: b = Asymmetry · `k_max_bias` (1), for Asymmetry from 0 to 1. The bias makes
  one half-wave clip before the other, which adds even harmonics. Subtracting tanh(b) keeps
  silence silent. The DC that asymmetric clipping rectifies out of a signal is left in, for a
  DC blocker downstream (`filter::DCBlocker`).
- **level compensation**: c = `compensation()`, the gain that keeps a sine of peak
  `k_reference_level` (−12 dBFS) at its RMS (without its DC). At that level, drive changes how
  the signal sounds but not how loud it is. Away from it the curve compresses: quieter signals
  come out louder and louder ones quieter.

Both parameters are clamped to their ranges (NaN is 0). `shape()` is the curve settled at
given settings, for a plot.

Drive 0 is a bypass: `process()` leaves the samples as they were, bit for bit, and runs no
filter (`is_bypassed()`). Leaving the bypass, or entering it again, crossfades between the dry
input and the curve's output over `k_crossfade_ms` (10 ms). The dry input is not delayed, so
during those 10 ms the two copies comb a little. Between reads the parameters are smoothed
towards what was read, once per block (time constant `k_smoothing_ms`, 20 ms), and the
curve's coefficients ramp linearly across the block, so a step does not click.

While the curve runs, the output lags the input by `latency()` frames, and
`latency_samples()` (what a `Graph` compensates) says so. In the bypass it is 0;
`max_latency_samples()` is `latency()`. `process_with_dry()` is `BaseProcessor`'s: the
filters are linear-phase, so the dry signal with the phase of `process()` is the input itself.

## Oversampling

The curve runs at 2× or 4× the sample rate (the constructor's argument, default 4×), through
`thl::dsp::utils::Oversampler` (`include/tanh/dsp/utils/Oversampler.h`). Each 2× step is a
linear-phase halfband FIR (Kaiser window, 100 dB):

- **outer step** (79 taps): passes up to 20 kHz and stops from 28 kHz at 48 kHz;
- **inner step at 4×** (35 taps): only removes what would otherwise fold below 28 kHz.

One phase of a halfband is a pure delay and every other tap of the other phase is zero, so a
2× step costs one 40-tap (outer) or 18-tap (inner) symmetric FIR per sample.

`latency()` is the round trip, a whole number of frames: 39 at 2×, 48 at 4×. The 4× path
holds back one sample at twice the base rate, so its inner step's 8.5 frames become 9.

The oversampler serves any other nonlinearity the same way, channel by channel:

```cpp
thl::dsp::utils::Oversampler oversampler;
oversampler.prepare(thl::dsp::utils::Oversampler::Factor::Four, num_channels, max_block);
std::vector<float> high(max_block * oversampler.factor());   // allocate outside the audio thread

// audio thread, per channel c:
const std::span<float> block(channel, num_frames);           // num_frames <= max_block
const std::span<float> up(high.data(), num_frames * oversampler.factor());
oversampler.up(c, block, up);
for (float& x : up) { x = nonlinearity(x); }
oversampler.down(c, up, block);                              // back in place
```

Its spans take exact sizes: `up()` writes `in.size() * factor()` samples and `down()` reads
`out.size() * factor()`. A debug build asserts the sizes, and a release build processes only
the frames that fit. `utils::Resampler` takes spans as well, but it converts one way at any
ratio and returns a variable count; `Oversampler` is a fixed pair.

## Measured

From `test/dsp/test_Saturator.cpp` (1 kHz sine at −12 dBFS unless stated, 4×):

| | |
|---|---|
| THD at drive 3 / 6 / 12 / 18 / 24 dB, asymmetry 0 | 1.0 / 2.0 / 6.7 / 17 / 30 % |
| H2 / H3 at drive 12 dB, asymmetry 0 | below −100 dB / −23.6 dB |
| H2 / H3 at drive 12 dB, asymmetry 0.25, 0.5, 1 | −21.2 / −24.7, −15.5 / −28.8, −10.6 / −31.2 dB |
| Level change, −12 dBFS, any drive and asymmetry | within ±0.2 dB |
| Level change at drive 6 / 12 / 24 dB, −24 dBFS | +0.5 / +1.6 / +8.0 dB |
| Level change at drive 6 / 12 / 24 dB, −6 dBFS | −1.3 / −3.1 / −5.6 dB |

The worst alias below 20 kHz against the sine, at full drive (24 dB), from the tests:

| 9 kHz sine | 4× | 2× |
|---|---|---|
| −12 dBFS, asymmetry 0 / 1 | −72.9 / −70.9 dB | −32.6 dB |
| 0 dBFS, asymmetry 0 / 1 | −33.0 / −31.2 dB | |

For a 0 dBFS sine at asymmetry 0, the worst alias by drive (from a measurement run of the same
chain; asymmetry 0.3 is within 3 dB, apart from 15 kHz at 6 dB, 4×: −72.7 dB):

| Drive | 6 dB | 12 dB | 20 dB | 24 dB |
|---|---|---|---|---|
| 9 kHz, 4× | −126 dB | −73 dB | −39 dB | −33 dB |
| 9 kHz, 2× | −54 dB | −33 dB | −23 dB | −22 dB |
| 15 kHz, 4× | −79 dB | −46 dB | −28 dB | −25 dB |
| 15 kHz, 2× | −41 dB | −26 dB | −19 dB | −19 dB |

These are the aliases of the curve itself: a tanh sampled at 4× with ideal filters gives the
same numbers to 0.1 dB. At high drive and level the curve is close to a square wave, and the
harmonics above the oversampled Nyquist frequency (96 kHz at 4×) fold back before any filter
can remove them; the 21st harmonic of 9 kHz, 189 kHz, lands on 3 kHz. Only a higher factor
helps there, or less drive or level. Between 20 and 24 kHz the outer step's transition band
lets aliases through by design.

CPU per 256-frame block at 48 kHz (5.33 ms), Release, from `BM_Saturator` in
`benchmark_dsp`, on an Apple M1 under Linux (aarch64, like a Raspberry Pi 5, whose Cortex-A76
should land between the M1's two kinds of core):

| | M1 performance core | M1 efficiency core |
|---|---|---|
| 2×, mono | 4.9 µs | 19.6 µs |
| 4×, mono | 9.7 µs (0.18 % of the block) | 38 µs (0.71 %) |
| 4×, stereo | 19.7 µs | 76 µs |
