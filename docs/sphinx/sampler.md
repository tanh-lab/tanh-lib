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
| `VarispeedSettings.h` | The head's and writer's settings and the limits `prepare()` accepts |
| `VarispeedHead.h` | A band-limited play head at any speed, through zero and backwards, over circular sources |
| `VarispeedWriter.h` | Records an input stream onto a tape at a moving position (any real speed) |

## Using the player

```cpp
#include <tanh/dsp/sampler/SamplePlayer.h>

thl::dsp::sampler::SamplePlayer player;
player.prepare(sample_rate);            // allocates: setup thread
player.note_on();

// audio thread, per block
const auto source = thl::dsp::sampler::SampleView::of(buffer);
player.set_markers(start, end, loop);   // normalised, absolute
// or: player.set_window(start, window, loop);  // signed length, relative Loop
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

### Start, Window and a relative Loop

`set_window(start, window, loop)` describes the same region from its entry:
Start, a signed Window in [-1, 1] (its length as a fraction of the sample,
negative to play backwards from Start) and a Loop in [0, 1] of the region,
measured in playing direction. Moving Start then moves the whole region, and
Loop keeps its place inside it.

A Window that reaches past the sample's end (or, backwards, below its start)
wraps round: the region keeps its length and the head reads straight across the
seam (`LoopRegion::wraps()`; `physical()` folds the position into the sample).
The absolute markers of `set_markers()` never wrap.

### Changing the region under a playing head

A change that keeps the head inside the new region applies at once. One that
would leave the head behind the new exit (a Window that shrinks below the head)
does not make the head jump: the pass finishes where it started, and the head
enters the new region at the wrap. A change of direction crossfades, the old
direction fading out under the new one. With loop off, the head simply ends
early. A new sample of another length restarts the head, fading in from silence.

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
to nothing. While a fade runs the region is held; a change asked for meanwhile
applies when the fade closes, or at the wrap if a region was already waiting
there.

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
keeps the head position and crossfades. A retrigger, a source switch, a change
of direction, a held pass entering its waiting region and a one-shot reaching
End all park a copy of the head in a
pool of three outgoing heads. Those fade out while the live head fades back in;
a fourth discontinuity inside a fade steals the quietest tail.

## Scrubbing a waveform

For a `GrainProcessorImpl` voice, call `voice.prepare_scrubbing()` after
`prepare()` off the audio thread. This builds one shared filter table for all
voices. Hosts that skip this step keep the original playback behaviour and
are never asked for the new parameter.

Bind `ScrubEnabled` as a boolean (default false) and reuse the normalized
`Position` parameter for the waveform, LFO or XY pad. The processor reads
both at the supplied modulation offset. Keep the gesture itself transient.
On the audio thread, split blocks at gesture boundaries and control the
voice as follows.

```cpp
// With ScrubEnabled set, supply the initial Position before touch-down.
voice.set_scrub_active(true);
voice.process(block, offset);
// Process subsequent blocks with the changing Position values.
voice.set_scrub_active(false);
voice.process(next_block, next_offset);
```

Hold the gesture active for as long as an automation lane should drive the
head. The first active block starts at Position. Each subsequent block
interpolates toward its new target. Releasing with the gate held resumes
playback. Releasing both together lets the motion settle under the ADSR.
A gesture alone cannot open the gate or restart a finished one-shot.

Positions run continuously from the first source frame (0) to the last (1),
even when a slice or reversed window is selected. The head stays inside the
current region. A new move interrupts the previous segment. Release resumes
from the actual rendered position, which can lag behind the finger.

- **Sample** follows the drag in either direction. Motion determines pitch.
  The head fades to silence at rest and uses a shared band-limited filter
  table at speed. Travel is limited to eight source frames per output frame.
  A gap larger than half the output sample rate in frames causes a seek
  with a short fade. There is no additional tape coloration.
- **Granular Loop** follows the same motion for new grain positions. A held
  touch sustains a cloud at that point. Existing grains, pitch, scatter and
  the trigger clock continue unchanged.
- **Granular Position** already places grains directly. Drive its existing
  Position control to retain slice selection. It ignores the scrub head.

For standalone playback, prepare one `thl::dsp::sampler::ScrubHead` per
voice at the output sample rate. For Sample, also call
`player.prepare_scrubbing()` after `player.prepare()` off the audio thread.
Call `begin(position)`, `move(position, output_frames)` and `end()` on the
head from the audio thread. Pass its address as the final argument to
`SamplePlayer::render()` or in `GrainParams::m_scrub` for `HeadMode::Scan`.
The player borrows the head for the call. Advance each head in only one
renderer at a time. Leave it inactive for ordinary playback.

## Varispeed head

During ordinary playback `SamplePlayer` interpolates linearly and keeps its speed positive. A head that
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
0 = none). |speed| never exceeds `m_max_speed`. A head that comes to rest stops
exactly: once |speed| < 1e-9 within 1e-6 frames of the target it lands on the
target with speed 0 (in Speed mode the speed lands on the target speed), so the
speed, and a level taken from it, never decays into subnormal numbers.
Non-finite targets and settings are ignored; positions are clamped to
±2^52 frames, and the fractional resolution is the double's spacing at the
position (2^-12 frames after 265 days at 48 kHz).

Switching modes keeps position and speed. Entering Speed mode keeps the
current speed as the target; entering Position mode aims at
`position + 2 speed / w`, where the head comes to rest without turning back,
until the next `set_target_position()`. Targets are head positions: a caller
whose position source (a crank counter) ran on in Speed mode rebases it on
`position()` before switching back.

**Interpolation.** Every frame is a windowed sinc (Kaiser, beta 8, about
80 dB stopband) of `2 m_zero_crossings` taps at |speed| <= 1, with the cutoff
on the source's Nyquist frequency. With the default 8 zero crossings the
kernel's transition band spans about ±0.32 of the cutoff around its −6 dB
point, so above speed 1 a cutoff on the
folding frequency `1 / |speed|` would let content just above it fold back at
−40 dB. The cutoff therefore drops to `0.85 / |speed|` of Nyquist, the margin
ramping in linearly between speed 1 and 1.25 so speed 1 stays exact and the
response continuous (`detail::SincKernel::stretch_for_speed()`); the kernel
stretches to `2 m_zero_crossings |speed| / 0.85` taps (76 at speed 4 with the
default 8 zero crossings), frame by frame with the speed. With 8 zero
crossings, from speed 1.25 on, whatever would fold to below 20 kHz (at 48 kHz)
is in the stopband: a 9 kHz
sine at speed 4, which folds entirely, comes out 104 dB below what a linear
interpolator produces, and a sine at 1.25 times the folding frequency (landing
at 18 kHz) 80 to 85 dB below at speeds 1.5, 2 and 4. The price is a passband
that ends at about 0.68 of the output's Nyquist frequency when the head runs
faster than 1.25.

The transition band's width scales with `1 / m_zero_crossings`; the margin
does not. With 4 zero crossings a sine at 1.5 times the folding frequency
(9 kHz at speed 4) is still 85 dB down, but one at 1.25 times (landing at
18 kHz) only 38 dB; only what would fold below about 15 kHz is 60 dB down.
With 16 the margin is generous.

The prototype is tabulated at 512 phases per zero crossing and linearly
interpolated; the weights are normalised so DC passes at unity at any cutoff.
At speed 1 from a whole frame the head reproduces the source exactly.
`detail::SincKernel` holds the table and the margin and is shared with the
varispeed writer.

Remaining limit: up to speed 1 the cutoff sits on the source's Nyquist
frequency, so at fractional positions images of source content above about
0.7 of Nyquist (17 kHz at 48 kHz) are less than 60 dB down.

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

**Cost.** Per frame: `2 m_zero_crossings` table reads for the weights up to
speed 1 and about `2 m_zero_crossings |speed| / 0.85` above, shared by all
sources, and one dot product of that length per source. The worst case is at
`m_max_speed`: 152 taps per source with the defaults (max speed 8, 8 zero
crossings). `prepare()` throws `std::invalid_argument` for a sample rate below
1 kHz, a max speed outside (0, 64] or zero crossings outside [1, 64]
(`validate_varispeed_settings()` in `VarispeedSettings.h`, shared with the
writer); `VarispeedFollower::prepare()` checks the sample rate and the max
speed the same way.

## Varispeed writer

`VarispeedWriter` is the head's counterpart: it writes an input stream onto a
tape buffer at a position that moves with a `VarispeedFollower`, like a
phonograph cylinder that turns at the crank's speed while it is cut. Record
while cranking slowly and the take plays back higher at normal speed.

```cpp
#include <tanh/dsp/sampler/VarispeedWriter.h>

thl::dsp::sampler::VarispeedWriter writer;
writer.prepare(sample_rate, {.m_max_speed = 4.0});  // allocates: setup thread
writer.reset(0.0);                                  // the start of a take

// audio thread, per block
writer.set_target_position(crank_frames);
const size_t take_frames = writer.process(input, take);  // the end of the take so far
```

**Motion.** The same follower as the head's, in Position or Speed mode, with
the same setters, the same exact rest and the same position range. With speed
`v` the tape receives `v` frames per input frame.

**Writing.** Between two input frames the position moves on a straight line.
Every time it crosses a tape frame, the writer stores the input at the moment
of crossing, read from a short input history with the head's windowed sinc.
Slow cranking compresses the signal onto fewer tape frames, folding at `|v|`
of Nyquist, so it is low-passed first with the head's cutoff margin: the
stretch is `SincKernel::stretch_for_speed(1 / |v|)`, a cutoff of `0.85 |v|`
from `|v| = 0.8` down, ramped in from `|v| = 1`. At speed 0.5 (at 48 kHz) a
sine from 14 kHz up, which would fold back at full level, stays 86 dB down or
more; only what folds onto the top of the tape's band, 20 to 24 kHz (an input
of 12 to 14 kHz), lies in the kernel's transition band and is attenuated by 27
to 51 dB. Fast cranking only stretches the signal. The kernel stretches as far
as the head's: below `|v| = 1 / m_max_speed` the cutoff stays at
`0.85 / m_max_speed`.

**Stops and reversals.** Speed 0 writes nothing; a crank that stops lands the
follower on its target with speed exactly 0, so nothing creeps on. A negative
speed writes backwards over what is there, and the end `process()` returns
(one past the highest frame written since `reset()`) never shrinks. Forwards a
step crosses the frames `from <= k < to`, backwards `to < k <= from`, so a turn
exactly on a frame writes that frame once.

**Latency.** The kernel reads the input on both sides of the crossing, so the
input reaches the tape `latency()` input frames late: the kernel's half length
at its widest, `ceil(m_zero_crossings * stretch_for_speed(m_max_speed))` (76
frames with the defaults, 38 with `m_max_speed` 4). At speed 1 from a whole frame the tape is the input delayed by that
much, exactly. Written with a speed curve and read back by a `VarispeedHead`
with the same curve, the input comes back with the same delay (about 90 dB SNR
away from the stops). `reset()` clears the history, so a take starts with
`latency()` frames of silence.

**Tape.** Linear, not circular: frames before 0 and from `tape.size()` on are
not written, whatever the position (up to the follower's 2^52 frames).

**Cost.** Per input frame about `2 m_zero_crossings / 0.85` taps at any speed
below 0.8 (`|v|` crossings of `2 m_zero_crossings / (0.85 |v|)` taps each,
fewer below `1 / m_max_speed`), and `2 m_zero_crossings |v|` above 1.

## Real-time safety

`prepare()` allocates. `render()`, `process()`, the setters and the getters are
allocation-free and lock-free (`VarispeedHead::process()` and
`VarispeedWriter::process()` are `TANH_NONBLOCKING_FUNCTION`). The host keeps
the buffers behind every `SampleView` alive while the audio thread may read
them.
