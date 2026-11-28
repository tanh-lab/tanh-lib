# Sampler: play head and looper

`thl::dsp::sampler` (`include/tanh/dsp/sampler/`) plays a region of a sample
with one continuous, interpolating play head. It knows nothing about grains,
parameter systems or sample stores: it reads `SampleView`s the host hands it
and writes planar audio.

| Header | What it gives you |
|---|---|
| `SampleView.h` | Non-owning planar view of a sample; `read_clamped` / `read_wrapped` interpolated reads |
| `LoopRegion.h` | Start / End / Loop as a region with a direction |
| `LoopMarkers.h` | Markers to region: minimum span, zero-crossing snap, cache |
| `ZeroCrossing.h` | Upward zero-crossing test and nearest-crossing search |
| `LoopCrossfade.h` | Quarter-sine fade table and the loop-fade plan |
| `SamplePlayer.h` | The player / looper built from the above |
| `VarispeedFollower.h` | A position that follows a target position or a target speed, one frame at a time |
| `VarispeedHead.h` | A band-limited play head at any speed, through zero and backwards, over circular sources |

## Using the player

```cpp
#include <tanh/dsp/sampler/SamplePlayer.h>

thl::dsp::sampler::SamplePlayer player;
player.prepare(sample_rate);            // allocates: setup thread
player.note_on();

// audio thread, per block
const auto source = thl::dsp::sampler::SampleView::of(buffer);
player.set_markers(start, end, loop);   // normalised
player.set_speed(1.0f);
player.set_loop(true);
player.set_snap(true);
player.render({&source, 1}, 0, outputs, num_channels, num_frames);
```

`render()` writes the source's own channels (a mono source feeds every output)
and overwrites the output. Channel mapping such as mid/side width is the
caller's job; the granular voice does it in `granular::channel_mixer::mix_head`.

## Regions and direction

A `LoopRegion` stores its bounds ascending and a `m_reverse` flag. The head runs
in *virtual* forward coordinates and only the frame that is read is mirrored
(`physical = start + end - 1 - virtual`). End before Start therefore plays
backwards with no second code path. When the markers move under a reversed head,
the player re-expresses the head against the new region, so the audible
position never jumps. Moving a marker never moves the head in either direction.

A Loop marker outside the region, or parked on its exit, loops the whole region
from its entry. A UI that clamps Loop into [Start, End] parks it on End when
the markers are squeezed together, and that must not leave a one-frame loop.

`set_region()` bypasses markers entirely, for hosts that resolve regions
themselves (e.g. from a `slicing::SliceMap`, see [slicing](slicing.md)).

## Loop crossfade

A wrap from End to Loop is a jump in the waveform. The player hides it the way a
hardware sampler does:

- **Before End** (the default): over the last stretch before End the head is
  blended into a copy reading the audio just before Loop. At End the head is
  already reading what follows Loop, so the jump is silent and nothing past End
  is read.
- **After the wrap** (when there is more room past End than before Loop, e.g.
  Loop at the sample's start): the head starts at Loop under a copy that carries
  on past End and fades out.

Each fade is at most half the loop body and at most `m_crossfade_seconds` of
playback. The minimum loop body (`m_min_loop_seconds`) keeps it from shrinking
to nothing. While a fade runs the region is held and marker moves land at the
wrap.

The fade is equal-power, except when both ends of the jump sit on upward zero
crossings (snap on and a crossing found). The two reads are then in phase, and
equal-power would add +3 dB mid-fade, so the gains sum to one instead.

## Zero-crossing snap

With snap on, `LoopMarkers` moves Start, End and Loop to the nearest upward zero
crossing (sum of the first two channels) within `m_snap_radius_seconds`, and
leaves a marker where it is when none is in reach. The direction always comes
from the raw markers, and End never snaps back inside the minimum span. Results
are cached, so the search only runs when a marker moves.

Snapping gives a click-free join, not a pitch-true one: a very short loop sounds
at a pitch set by its length, and the next crossing is not necessarily one
period away.

## Sources and discontinuities

`render()` takes a span of alternative sources and the index to play. Sources
must be equal-length and time-aligned (see [pitch banks](pitch.md)). Switching
keeps the head position and crossfades. A retrigger, a source switch, End moved
behind the head and a one-shot reaching End all park a copy of the head in a
pool of three outgoing heads. Those fade out while the live head fades back in;
a fourth discontinuity inside a fade steals the quietest tail.

## Varispeed head

`SamplePlayer` interpolates linearly and keeps its speed positive. A head that
follows a hand crank needs more: a speed that is any real number (slowing to a
stop, turning back), no aliasing when cranked fast, and a motion that follows a
position arriving every few milliseconds without lag or steps. That is
`VarispeedHead`.

```cpp
#include <tanh/dsp/sampler/VarispeedHead.h>

thl::dsp::sampler::VarispeedHead head;
head.prepare(sample_rate, {.m_max_speed = 4.0});  // allocates: setup thread
head.set_level_follows_speed(true, 1.5f);

// audio thread, per block
head.set_target_position(crank_frames);           // Position mode (the default)
const std::array sources{SampleView::of(take), SampleView::of(noise_surface)};
std::array<float*, 2> out{take_out, noise_out};
head.process(sources, out.data(), num_frames);
```

**Motion.** A `VarispeedFollower` moves the head one frame at a time. In
Position mode it is a critically damped follower,
`x'' = w^2 (target - x) - 2 w x'` with `w = 2 pi follow_hz` (default 8 Hz),
integrated per frame with semi-implicit Euler. The discrete system is slightly
overdamped: a step in the target does not overshoot and is within 5 % of the
step after `4.7 / w` (94 ms at 8 Hz). A target that stops moving brings the
head from speed 1 to |speed| < 0.05 in 96 ms at 8 Hz (113 ms from speed 2,
129 ms from speed 4). A target sent every 4 ms as a staircase leaves a speed
ripple of 0.34 % at 250 Hz around speed 1. In Speed mode the head follows a
target speed through a one-pole smoother (`speed_smoothing_ms`, default 20;
0 = none). |speed| never exceeds `m_max_speed`.

Switching modes keeps position and speed. Entering Speed mode keeps the
current speed as the target; entering Position mode aims at
`position + 2 speed / w`, where the head comes to rest without turning back,
until the next `set_target_position()`. Targets are head positions: a caller
whose position source (a crank counter) ran on in Speed mode rebases it on
`position()` before switching back.

**Interpolation.** Every frame is a windowed sinc (Kaiser, beta 8, about
80 dB stopband) of `2 m_zero_crossings` taps at |speed| <= 1. Faster, the
cutoff falls to `1 / |speed|` of Nyquist and the kernel stretches to
`2 m_zero_crossings |speed|` taps (64 at speed 4 with the default 8 zero
crossings), frame by frame with the speed. A 9 kHz sine played at speed 4 at
48 kHz, which folds entirely, comes out about 82 dB below what a linear
interpolator produces. The prototype is tabulated at 512 phases per zero
crossing and linearly interpolated; the weights are normalised so DC passes at
unity at any cutoff. At speed 1 from a whole frame the head reproduces the
source exactly. `detail::SincKernel` holds the table and is shared with the
varispeed writer.

**Sources.** `process()` reads channel 0 of every source at the one head
position: position `p` reads source `s` at `p mod s.m_num_frames` (positive
modulo), so a take and a noise surface of different lengths each wrap at their
own length and stay in step, and the kernel reads across the end. Frame `n` of
a block is read at the position before the follower's step and with the
cutoff of that step, so `reset(p)` then `process()` starts at `p`. An invalid
view reads as silence.

**Level.** `set_level_follows_speed(true, max_gain)` scales the output by
`min(|speed|, max_gain)`: a slower stylus moves the diaphragm less, and a still
head is silent instead of holding a DC value.

**Cost.** Per frame: `2 m_zero_crossings max(1, |speed|)` table reads for the
weights, shared by all sources, and one dot product of that length per source.

## Real-time safety

`prepare()` allocates. `render()`, `process()`, the setters and the getters are
allocation-free and lock-free (`VarispeedHead::process()` is `TANH_NONBLOCKING_FUNCTION`). The host keeps the buffers behind every `SampleView` alive while
the audio thread may read them.
