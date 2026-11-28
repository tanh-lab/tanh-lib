# Saturation

`thl::dsp::fx::SaturatorImpl` (`include/tanh/dsp/fx/Saturator.h`) is an asymmetric tanh
waveshaper for any number of channels, processed in place. It is anti-aliased twice, by
oversampling and by antiderivative anti-aliasing (ADAA), and level-compensated. Signals that go
through it together intermodulate, as they would on one diaphragm: in the phonograph
installation the voice and the cylinder noise are summed first and saturated as one signal,
before the horn's EQ.

It is a `BaseProcessor` like `fx::IntellijelWavefolderImpl` and `filter::ParametricEqImpl`.
A derived class gives the parameters through `get_parameter_float()`. `process()` reads them
at the start of every call, at its `modulation_offset`, so `process_modulated()` applies them
at change points. `prepare()` reads them once, so the first block starts at them:

```cpp
class Saturator : public thl::dsp::fx::SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;
    std::atomic<float> m_drive_db{9.0f};
    std::atomic<float> m_asymmetry{0.3f};
    std::atomic<float> m_antialiasing{1.0f};

protected:
    float get_parameter_float(Parameter p, uint32_t /*modulation_offset*/) override {
        switch (p) {
            case Drive: return m_drive_db.load(std::memory_order_relaxed);
            case Asymmetry: return m_asymmetry.load(std::memory_order_relaxed);
            case Antialiasing: return m_antialiasing.load(std::memory_order_relaxed);
            default: return 0.0f;
        }
    }
};

// 4x, linear-phase filters. Saturator saturator(Factor::Four, Filter::LowLatency) for 5 frames
// of latency instead of 48; Factor::Two for 2x.
Saturator saturator;
saturator.prepare(48000.0, max_block, 1);  // allocates
saturator.process(thl::core::BufferView(mix, num_frames));  // in place, audio thread
```

## The curve

y = (tanh(g x + b) − tanh(b)) · c, with:

- **Drive**: g = 10^(Drive / 20), Drive in dB from 0 to `k_max_drive_db` (24 dB).
- **Asymmetry**: b = Asymmetry · `k_max_bias` · (1 − 1/g), for Asymmetry from 0 to 1. The bias
  makes one half-wave clip before the other, which adds even harmonics. It grows with the
  drive from 0. Near 0 dB the bias vanishes but the saturation does not: just above Drive 0 a
  full-scale peak comes out about 2.4 dB lower (tanh 1), and the bypass crossfade covers
  entering and leaving the bypass. Subtracting tanh(b) keeps silence silent. The DC that
  asymmetric clipping rectifies out of a signal is left in, for a DC blocker downstream
  (`filter::DCBlocker`).
- **Level compensation**: c = `compensation()` = 1 / (g (1 − tanh²(b))), one over the curve's
  slope at rest. A quiet signal keeps its level at any drive and asymmetry (−40 dBFS within
  0.06 dB), so a calibrated noise floor stays where it was. The drive changes the character of
  louder signals and compresses their peaks. Up to Asymmetry 0.6, no level comes out louder
  than it went in. Above it, the curve's steeper side lifts a sine around −25 dBFS at high
  drive: its slope at u = −b is cosh²(b) times the slope at rest. At Asymmetry 1 and 24 dB the
  lift is up to +1.3 dB.

Drive and Asymmetry are clamped to their ranges (NaN is 0). `shape()` is the curve settled at
given settings, without oversampling or ADAA, for a plot.

Drive 0 is a bypass: `process()` leaves the samples as they were, bit for bit, and runs no
filter (`is_bypassed()`). Leaving the bypass, or entering it again, crossfades between the dry
input and the curve's output over `k_crossfade_ms` (10 ms). The dry input is not delayed (the
bypass has no latency, the curve has), so with either filter the crossfade is unmatched and
the two copies comb a little for those 10 ms; this is accepted. Between reads the parameters
are smoothed towards what was read, once per block (time constant `k_smoothing_ms`, 20 ms),
and the curve's coefficients ramp linearly across the block, so a step does not click.

`process_with_dry()` gives the dry signal with the phase of `process()`, as `BaseProcessor`'s
contract asks. With `LinearPhase` it is the input itself, its phase being the delay that
`latency_samples()` reports. With `LowLatency` it is the input through a second oversampler of
the same filters and the curve's linear part (its two-point evaluation without the tanh), so a
quiet signal comes out of the wet and the dry alike (−60 dBFS: within 1e-9 of the signal where
the drive is settled, 7e-8 while it ramps), through the bypass and its crossfades too. Only
`process_with_dry()` runs that chain; after plain `process()` calls its first dry block starts
from the chain's old state.

## Oversampling

The curve runs at 2× or 4× the sample rate through `thl::dsp::utils::Oversampler`
(`include/tanh/dsp/utils/Oversampler.h`); the constructor's arguments choose the factor
(default 4×) and the filters (default `Filter::LinearPhase`). Each 2× step is a halfband:

- **outer step**: passes up to 20 kHz and stops from 28 kHz at 48 kHz;
- **inner step at 4×**: passes up to 28 kHz and stops from 68 kHz at 192 kHz, which is all it
  must do to keep anything from folding below 28 kHz.

Two kinds of halfband:

- **`Filter::LinearPhase`**: FIRs with a Kaiser window (100 dB), 79 taps outside and 35 inside.
  One phase of a halfband is a pure delay and every other tap of the other phase is zero, so a
  step costs one 40-tap (outer) or 18-tap (inner) symmetric FIR per lower-rate sample. The
  round trip is the input delayed by a whole number of frames: 39 at 2×, 48 at 4×. The 4× path
  holds back one sample at twice the base rate, so its inner step's 8.5 frames become 9.
- **`Filter::LowLatency`**: polyphase-allpass IIRs (Valenzuela and Constantinides, "Digital
  signal processing schemes for efficient interpolation and decimation", IEE Proceedings G
  130(6), 1983). H(z) = (A0(z²) + z⁻¹ A1(z²)) / 2, each branch a cascade of first-order
  allpass sections (a + z⁻²) / (1 + a z⁻²) that runs at the lower rate. `prepare()` designs
  the coefficients of an elliptic halfband from the passband edge:
  - the selectivity k = tan²(π fp);
  - the nome q of the complementary modulus √(1 − k²);
  - for i = 1 … n (order 2n + 1), wᵢ from q's theta series;
  - aᵢ = (1 − xᵢ) / (1 + xᵢ) with xᵢ = √((1 − wᵢ² k)(1 − wᵢ²/k)) / (1 + wᵢ²), sorted and
    alternating between the branches.

  The outer step has 7 coefficients (112 dB stopband), the inner one 4 (103 dB). The passband
  ripple is far below 0.01 dB. It is not linear-phase: the round trip's group delay is
  3.7 frames at 1 kHz and 9.1 at 19 kHz at 2×, and 5.0 and 10.6 at 4×. `latency()` is the
  group delay at 1 kHz of a 48 kHz base, rounded: 4 at 2× and 5 at 4×.
  `group_delay(frequency)` gives the delay at any frequency.

The bypass crossfade mixes the undelayed dry input with the curve's output, so for its 10 ms
it combs: notches every 1 kHz from 500 Hz up at 4× with `LinearPhase`, every 9.6 kHz from
4.8 kHz up with `LowLatency`. Running the dry signal through the same filters would match the
phases, but the output would then step from the bypass's undelayed input to that delayed copy
at the crossfade's first sample.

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

## Antiderivative anti-aliasing

Oversampling cannot remove what the curve itself folds back. At high drive and level the curve
is close to a square wave, and its harmonics above the oversampled Nyquist frequency (96 kHz
at 4×) fold back before any filter can see them: the 21st harmonic of 9 kHz, 189 kHz, lands on
3 kHz. First-order ADAA removes most of that. At the oversampled rate, with u = g x:

y[n] = (F(u[n]) − F(u[n−1])) / (u[n] − u[n−1]) · c,  F(u) = log cosh(u + b) − u tanh(b),

F being the antiderivative of the curve. Three details make it work:

- log cosh is evaluated without overflow, as |v| + log1p(e^(−2|v|)) − ln 2.
- The difference of the two log cosh values is taken in double. They are far larger than
  their difference, so in float the difference loses its digits: for a −60 dBFS sine at 24 dB
  drive, the noise floor between the harmonics is −52 dBc in float and −152 dBc in double
  (`Saturator.AntialiasingAddsNoCancellationNoise`).
- A step |u[n] − u[n−1]| below `k_adaa_min_step` (10⁻⁶) takes the curve at the midpoint
  instead of the quotient.

ADAA's two-point average delays the curve by half an oversampled sample, 1/8 frame at 4× and
1/4 at 2×, and lowers 20 kHz by 0.47 dB at 4× and by 2.0 dB at 2×. Without ADAA the curve is
taken at the midpoint of consecutive arguments, tanh((v[n] + v[n−1]) / 2), which has exactly
that delay and, for a quiet signal, that response: the two paths line up, and the latency is
the same with ADAA on or off. `latency()` and `latency_samples()` are whole frames, the
oversampler's round trip, and leave the half sample out.

The Antialiasing parameter switches ADAA (on above 0.5; give 1 by default). A switch
crossfades between the two aligned paths over `k_crossfade_ms`. While ADAA is off, its state
follows the curve's argument, so switching it back on starts without a transient.

`latency_samples()` is what a `Graph` compensates. With `LinearPhase` it is `latency()` while
the curve runs and 0 in the bypass, and `max_latency_samples()` is `latency()`. With
`LowLatency` both are 0: its few frames of delay are a phase response, as an IIR equaliser's
are, and `process_with_dry()` gives the dry that phase. `latency()` and the oversampler's
`group_delay()` still give the delay to a caller that accounts for it.

## Measured

From `test/dsp/test_Saturator.cpp`; a 1 kHz sine at 4× with ADAA unless stated:

| | |
|---|---|
| THD at drive 3 / 6 / 12 / 18 / 24 dB, −12 dBFS, asymmetry 0 | 1.0 / 2.0 / 6.7 / 17 / 30 % |
| H2 / H3 at drive 12 dB, −12 dBFS, asymmetry 0 | below −100 dB / −23.6 dB |
| H2 / H3 at drive 12 dB, −12 dBFS, asymmetry 0.25, 0.5, 1 | −23.7 / −24.2, −17.9 / −26.2, −12.5 / −45.0 dB |
| Level change at drive 6 / 12 / 18 / 24 dB, −40 dBFS, asymmetry 0.3 | 0.00 / 0.00 / −0.01 / −0.04 dB |
| Level change at drive 24 dB, −40 dBFS, asymmetry 0 | −0.055 dB |
| Level change at drive 6 / 12 / 18 / 24 dB, −12 dBFS, asymmetry 0.3 | −0.5 / −1.6 / −4.4 / −9.1 dB |
| Level change at drive 6 / 12 / 18 / 24 dB, 0 dBFS, asymmetry 0.3 | −4.7 / −9.3 / −14.8 / −20.5 dB |

The worst alias below 20 kHz of a 0 dBFS sine, against the sine (asymmetry 0; 0.3 is within
3 dB):

| Sine, factor, ADAA | 6 dB | 12 dB | 20 dB | 24 dB |
|---|---|---|---|---|
| 9 kHz, 4×, ADAA | −136 dB | −100 dB | −63 dB | −55 dB |
| 9 kHz, 4× | −134 dB | −73 dB | −39 dB | −31 dB |
| 9 kHz, 2×, ADAA | −73 dB | −50 dB | −37 dB | −35 dB |
| 9 kHz, 2× | −55 dB | −33 dB | −21 dB | −19 dB |
| 15 kHz, 4×, ADAA | −103 dB | −72 dB | −57 dB | −55 dB |
| 15 kHz, 4× | −81 dB | −47 dB | −28 dB | −25 dB |
| 15 kHz, 2×, ADAA | −55 dB | −41 dB | −35 dB | −34 dB |
| 15 kHz, 2× | −45 dB | −28 dB | −19 dB | −17 dB |

Without ADAA these are the aliases of the curve at the midpoint. Against the curve taken at
each sample (as a tanh sampled at 4× with ideal filters), the midpoint is better at low drive
(by 9 dB for 9 kHz at 6 dB) and up to 1.8 dB worse at 24 dB (2.9 dB at 2×). A −12 dBFS
9 kHz sine at 24 dB gives −100 dB at 4× with ADAA, −74 dB without, and −34 dB at 2× without.
Between 20 and 24 kHz the outer step's transition band lets aliases through by design.

CPU per 256-frame block at 48 kHz (5.33 ms), Release, from `BM_Saturator` in `benchmark_dsp`,
on an Apple M1 under Linux (aarch64, like a Raspberry Pi 5, whose Cortex-A76 should land
between the M1's two kinds of core):

| | M1 performance core | M1 efficiency core |
|---|---|---|
| 2×, mono | 4.8 µs | 20 µs |
| 2×, mono, ADAA | 8.3 µs | 33 µs |
| 4×, mono | 9.9 µs | 39 µs |
| 4×, mono, ADAA | 16.6 µs (0.31 % of the block) | 65 µs (1.2 %) |
| 4×, stereo, ADAA | 33 µs | 131 µs |
| `LowLatency` 2×, mono | 6.8 µs | 14.5 µs |
| `LowLatency` 2×, mono, ADAA | 10.2 µs | 27.8 µs |
| `LowLatency` 4×, mono | 15.7 µs | 31.8 µs |
| `LowLatency` 4×, mono, ADAA | 22.5 µs (0.42 %) | 58 µs (1.1 %) |
| `LowLatency` 4×, stereo, ADAA | 45.6 µs | 117 µs |

The allpass sections are recursive and do not vectorise like the FIRs. On the performance
core `LowLatency` costs more than `LinearPhase`; on the efficiency core it costs less.

With `LowLatency` at 4× the worst aliases are those of `LinearPhase` to within 1.3 dB wherever
they lie above the filters' own stopband. For a 0 dBFS sine at drive 6 / 12 / 20 / 24 dB:

| `LowLatency`, 4× | 6 dB | 12 dB | 20 dB | 24 dB |
|---|---|---|---|---|
| 9 kHz, ADAA | −131 dB | −100 dB | −63 dB | −56 dB |
| 9 kHz | −125 dB | −73 dB | −39 dB | −32 dB |
| 15 kHz, ADAA | −102 dB | −72 dB | −57 dB | −55 dB |
| 15 kHz | −81 dB | −47 dB | −28 dB | −25 dB |
