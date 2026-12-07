# Motion recording

`thl::modulation::MotionRecorder` records a gesture on the audio thread and
loops it back, synced to the transport. A gesture is one or more channels, each
a value in [0, 1] (given to the constructor, `MotionRecorder(num_channels)`, up
to `k_motion_max_channels` = 8: one for a slider, two for an XY pad), and the
touch gate. The count is fixed for the recorder's life, so a saved lane loads
before the first `prepare()`. A live touch always overrides playback, and the output glides back to the
running loop on release.

- **Takes** are Beats loops of whole bars. *Free* records one gesture, from the
  touch to the release, and stretches it onto the nearest of 1, 2, 4, 8 or 16
  bars; with `FreeTake::UntilStopped` it records the strokes and the pauses
  between them until `disarm()`. *BarsN* is a looper over N bars that records
  until `disarm()`: the finger overwrites where it is down, the loop plays on
  where it is up; with `BarsTake::Replace` every touch starts the loop over.
- **Recording** runs at control rate into preallocated memory:
  `round(200 · 60 / bpm)` points per beat (24 to 512), on the transport's beat
  while it plays, else on the recorder's own free-running beat. Points are stored
  raw, including the step where the newest point meets the oldest (the seam).
- **Smoothing** (`set_smoothing(amount)`, 0 to 1) is non-destructive: the lane
  stays raw and a played copy is computed on the message thread and published
  with it. With `LoopEnd::Smooth` (default) the copy spreads the seam step
  (beyond the expected velocity) over a raised-cosine window from 0.3 beat
  (150 ms for Seconds lanes) at amount 0 to the whole loop at 1, so a take that
  did not quite end where it started still loops without a jump (not where the
  loop is lifted at the seam: a stroke starts there, as after any lift). Then every
  channel runs through a circular, zero-phase Gaussian with sigma = amount² × half a
  beat (250 ms for Seconds lanes; 0.2 gives 0.02 beat, 10 ms at 120 bpm),
  capped at a sixth of the loop. The gate is not smoothed. The same curve comes from
  `make_played_curve(lane, amount, loop_end)` for any lane.
- **Loop end** (`set_loop_end(LoopEnd::Jump)`): keep the seam step as a hard
  edge (a drawn line that jumps back to its start). The Gaussian then treats
  the take as an open sequence (mirrored at both ends) and does not smooth
  across the edge. Like a smoothing change it republishes and glides.
- **Playback** interpolates with uniform Catmull-Rom across the seam, clamped
  to [0, 1], evaluated every 32 samples with a linear ramp in between. Beats
  lanes follow the transport's tempo; Seconds lanes run on their own clock.
- **Finished takes** are published as `MotionLane` through `thl::RCU`, so the
  UI can draw them and presets can save them as JSON.

## Wiring

A control (a slider, an XY dot) owns one recorder, feeds it from its touch input
(UI touches in, per-sample channel values and gate out) and exposes the result as
matrix sources, e.g. as a `BlockProcessor`. Once per block on the audio thread,
here for an XY pad (`MotionRecorder recorder(2)`):

```cpp
const std::array<const float*, 2> channels{touch_x, touch_y};  // [0, 1] per sample
thl::modulation::MotionInput in;
in.m_channels = channels;          // one buffer per channel
in.m_active = touch_gate;          // 1 while touched
in.m_change_points = touch_changes;
in.m_num_samples = n;

recorder.process(clock.block_info(), in, n);  // n <= the prepared block size
// read recorder.out(c) / out_gate() / out_live() / change_points()
```

Feed it the *pre-matrix* touch input, never a modulated value, so playback
cannot feed back as a fake touch.

| Output | Meaning |
|---|---|
| `out(channel)` | live touch while touched; otherwise the playing lane (with glides); otherwise the last value |
| `out_gate()` | 1 while touched or while the lane's gate is open |
| `out_live()` | 1 where the sample came from the live touch |
| `change_points()` | render ticks, touch and gate edges, glide starts |

## Components

`MotionRecorder` is a thin facade over four parts, each tested on its own:

| Part | Does |
|---|---|
| `detail::MotionTakeRecorder` | records a take into one working buffer (Free, BarsN) |
| `detail::MotionLaneStore` | hands takes to the message thread, publishes lanes through RCU, pushes lane changes into the attached `History` |
| `detail::MotionLanePlayer` | plays a lane on the clock: phase, playback length, reverse, jumps, render ramp, the transform |
| `detail::MotionCompositor` | the output: touch over playback over hold, glides, change points |

`detail::MotionClock` gives every block its beats (the transport, or the free run).

## Commands

- `arm(len, options)`: the take starts on the first touch (or at once if a
  finger is down); until then, and while it records, the lane that played plays
  on. `record(len, options)` starts at the next block without waiting (a free
  take still starts its points at the touch). `TakeOptions` says when a free
  take ends (`m_free`) and what a touch does to a bars take (`m_bars`).
- `disarm()`: cancel arming; a running take ends there (a free take until
  stopped at its last release) and plays.
- A take that keeps nothing (never touched, or a free take too short) deletes
  the lane it replaced. With a history, undo brings it back; without one it is
  gone for good.
- **Free**: from the first touch to the release, 16 bars of the tempo at its
  start at most. The still ends (the finger down but not yet or no longer
  moving) are dropped and the take is stretched onto the nearest (by ratio) of
  1, 2, 4, 8 or 16 bars, point 0 on the bar line nearest its first point: it
  loops as one continuous movement, without a pause.
- **Free, `FreeTake::UntilStopped`**: from the first touch to `disarm()` or
  `stop()` (16 bars at most), for a drawing of several strokes. A release does
  not end it: while the finger is up the take records where it left with the
  gate closed, and nothing plays. Every point from the first touch to the last
  release is kept; of the pause before the stop one lifted point is, so the
  loop ends where the last stroke ended and that stroke does not flow into the
  first (a loop lifted at its seam is not closed there). The take is stretched
  onto the nearest of 1, 2, 4, 8 or 16 bars. It plays with the pauses between
  its strokes: the gate closes where the finger was up.
- **BarsN**: a loop of N bars from the loop line (the multiple of N bars at or
  before the start, where `set_playback_length(BarsN)` plays it). It starts empty
  (the lane that played stops when it starts; it is replaced, or deleted if the
  take keeps nothing) and records until `disarm()` or `stop()`: where the finger
  is down it overwrites, where it is up the loop keeps what it holds. Every
  release hands the loop over, gliding through the time the finger never drew
  (from where it lifted to where the drawing goes on, around the loop line, gate
  open), so the loop never stands still and between touches it plays smoothed and
  transformed like any lane; with a history the whole take is one undo step. Its seam is where the newest point
  meets the oldest.
- **BarsN, `BarsTake::Replace`**: the same loop, but every touch starts it
  over. The stroke is written from the point where the finger came down;
  released before the loop is full, every other point holds where it left, gate
  open, and the step back to the stroke's first point is the seam (`LoopEnd`
  smooths it or keeps it). Held longer than the loop, the stroke overwrites
  itself and the loop is its last N bars. A touch too short for a point changes
  nothing.
- `set_history(History*)` (message thread): the recorder keeps no history of its
  own. Without one (the default) nothing can be undone. With a shared
  `thl::History` (see below) its lane changes are steps there.
- `set_playback_length(len)`: play every lane as `len`. `BarsN` stretches it onto
  exactly N bars of the current time signature from a bar line, faster or slower
  than recorded; `Free` plays the recorded length. The lane itself is unchanged.
- `stop()` / `play()`: playback off (gate 0, the values hold) / on (with a glide).
  `stop()` also ends a running take like `disarm()`.
- `set_reverse(true)`: Beats lanes play the mirrored phase (they stay
  bar-locked), Seconds lanes turn around in place.
- `set_stopped_transport(Hold)`: freeze Beats lanes while the transport is
  stopped instead of free-running at the last tempo.

## Undo

The recorder has no undo of its own: `set_history(&history)` attaches a shared
`thl::History`, the one the application's parameter changes and other recorders
use, and `set_history(nullptr)` (the default) detaches it.

- Every publication that replaces the lane pushes one step holding the lane it
  replaced: a take ("Motion take"), `load_lane()` ("Load motion"), `clear()`
  ("Clear motion") and the deletion by a take that keeps nothing ("Motion take").
  An empty lane replacing an empty lane pushes nothing; `set_smoothing()` and
  `set_loop_end()` never push.
- **One take, one step.** Only a take's first revision pushes, keeping the lane
  from before the take; its later revisions (every release of a BarsN take) push
  nothing, even with other recorders' or parameter steps in between. After the
  history undid, redid or was marked clean, the next revision is a step again.
- `history.undo()` and `history.redo()` swap the step's lane with the published
  one and republish it under a new take id: it is the newest and plays. A take
  still running goes on.
- The recorder is a `History::Recorder`: before the history opens a step,
  undoes, redoes or is marked clean it calls `service()`, so handed-over takes
  are published, and are steps, first. A redo after such a flush published a
  take returns false: the take dropped the redo side.
- A load that must not be undoable (a session restore) runs inside
  `History::Suspend`.
- `set_history()` with another history or `nullptr`, and the destructor, remove
  the recorder and its steps from the history it had. The history must outlive
  the recorders attached to it, and its thread is their message thread.

## Threading contract

- ctor, `prepare()`: message thread, audio stopped (allocates).
- `arm`, `record`, `disarm`, `play`, `stop`, `set_reverse`,
  `set_playback_length`: one UI thread,
  through a lock-free queue of `k_motion_command_capacity` (32) entries, applied
  at the next block start. They are `[[nodiscard]]` and return false when the
  queue is full; the command is then dropped.
- `set_stopped_transport()`, `smoothing()`, `loop_end()`: any thread.
- `process()`, the outputs and `snapshot()`: audio thread.
- `service()`, `load_lane()`, `clear()`, `set_history()`, `set_smoothing()`,
  `set_loop_end()`: one message thread, the attached history's thread (RCU
  publication, allocates). Call `service()` from a timer at 10 Hz or more.
- `lane()` (raw), `played_lane()` (what plays: seam closed and smoothed),
  `read_lane(f)` (raw), `lane_version()`: message or UI thread;
  `lane_version()` bumps on every publication, including a smoothing or loop
  end change.

A UI reads the recorder's state from a `MotionSnapshot` its owner publishes
(`snapshot()` on the audio thread), not from the recorder.

### Take handoff

The RCU writer locks and allocates, so the audio thread never publishes. The
take records into its own working buffer; a release (BarsN) or the end of a take
copies the loop into one of two hand-over slots, closes its seam in place for
`LoopEnd::Smooth` (keeping the raw values of those points) and plays it from that
sample. `service()` copies a slot into a `MotionLane`, restores the raw values and
publishes it; the next block that reads the new lane frees the slot (silently, or
with a glide when it plays smoothed). If both slots wait for `service()`, a
finished take waits too (`MotionSnapshot::m_busy`) and plays once a slot is free;
a BarsN revision is skipped (the next one carries the loop). Take ids come from
one counter shared with `load_lane()`, `clear()` and the history's undo and redo,
and the newest id always plays.

## Clock discontinuities

The transport's flags are the only jump detector (see
[Transport](transport.md), "Discontinuities"):

- no flag: the beat is continuous and the phase follows silently;
- `k_timeline_reset`: re-lock to the beat without a glide (also restarting the
  stopped free-run);
- `k_jumped` or `k_started`: re-lock and, if the lane phase moved by more than
  two points, glide from the last output. A jump onto the same phase (a DAW
  loop of whole lanes) changes nothing.

**Jump rule for a running take.** A discontinuity never aborts and never
shifts a running take: it keeps recording on its own clock (the transport's
beats per sample, or the free run), so a BarsN take writes every point of its
loop on that clock; only playback re-locks. Only `prepare()` aborts a take (the
lane that played is kept, `MotionSnapshot::m_aborted`).

## Transforms

`set_transform(const MotionTransform*)` plugs the application's path into
playback (shapes, scaling, rotation: the recorder has none of its own). A
transform is stateless; its setting is one 64-bit word the application packs and
stores with `set_transform_settings()` (any thread), so every block and every
drawing reads a whole, consistent setting. `MotionTransform::info(settings)` says
what it does:

- inactive: the lane plays as it is;
- `m_uses_lane`: `place()` moves the lane's point (its channel values, as a
  `std::span<float>`) at each position in the loop; `unplace()` maps the touch
  back, so a take records what plays where the finger is;
- `m_plays_alone`: without a lane it loops over the playback length (one bar
  while Free), from the bar line;
- `m_opens_gate`: the gate stays open while it sounds;
- `m_curve`: a new value (another path) re-seeks and glides like a new lane;
  amounts are read once per block and follow at the render interval, so host
  automation is smooth.

A touch overrides it as it does the lane. `played_path(n)` (and
`render_motion_path()`) samples what plays over one loop for drawing;
`transform_version()` changes with the setting.

## MotionLane and JSON

A `MotionLane` holds a take id, a timebase (Seconds or Beats), the loop length,
an anchor (Beats: index 0 sits at beat ≡ anchor mod length), the seam (index of
the first recorded point, not 0 for a bar take started mid-loop; written only
when not 0) and uniform arrays: one per channel (`m_channels`) and the gate.

```json
{"version":2,"take_id":7,"timebase":"beats","rate":96,"length":8.0,"anchor":0.0,
 "channels":[[0,1200,65535],[32768,40000,51234]],"gate":[[0,1],[2,0]]}
```

```cpp
state["motion"] = recorder.lane().to_json();                      // save
if (auto lane = thl::modulation::MotionLane::from_json(state["motion"])) {
    recorder.load_lane(std::move(*lane));                         // load: glides to it
}
```

Channel values are stored as uint16, the gate as `[index, value]` edges.
Version 1 (an XY lane with `"x"` and `"y"`) still loads, as two channels.
`from_json()` never throws: it rejects another version, missing or non-finite
fields and malformed arrays. `load_lane()` resamples a lane longer than the
capacity and refuses one of another channel count.

## Pitfalls

- **Block size.** `process()` takes at most the prepared `samples_per_block`,
  the host's announced maximum: pass the host block as it comes.
- **Memory.** Each recorder allocates a take buffer and two hand-over slots of
  `MotionRecorderConfig::m_max_points` (default 32768) points at 4 bytes per
  channel plus 1 for the gate, plus a raw seam tail of a quarter of the points per
  slot.
  A take that does not fit at 24 points per beat is refused
  (`MotionSnapshot::m_refused`).
- **Still ends.** A free take drops the time the finger is down but not yet or
  no longer moving: without event timestamps the release can arrive a block late.
- **Commands.** Check the return value: a full queue drops the command.
