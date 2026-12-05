# Undo and redo

Two classes, one in each component:

| Class | Component | Does |
| --- | --- | --- |
| `thl::History` | Core | A linear list of undo steps. Knows nothing about State |
| `thl::StateHistory` | State | Records the parameter changes of a `State` as steps of a `History` and applies them on undo and redo |

Anything else that can be undone (a sample loaded into a slot, say) pushes its
own entries into the same `History`, so the application has one undo button. A
`modulation::MotionRecorder` does that for its lane once it is given the history
(`set_history()`, see [Motion recording](motion_recording.md)).

```cpp
// control thread
thl::History history;                        // bound to this thread
thl::StateHistory state_history(state, history);   // records Persistence::Preset parameters

history.undo();
history.redo();
history.can_undo();  history.undo_name();    // for the button and its tooltip
```

## History

A step is a name and an ordered list of entries. An entry (`History::Entry`) is one change
that has already happened when it is pushed: the history only stores it and later calls its
`undo()` and `redo()`. Undo runs a step's entries in reverse, redo forward. A new step drops
the redo side.

```cpp
history.push("Load sample", [&] { slot.load(old_file); }, [&] { slot.load(new_file); });
```

- **A push outside a step** is a step of its own. It is first offered to `merge()` of the
  previous step's entry, when that step was itself a lone push and nothing (an undo, a redo,
  `mark_clean()`, `clear()`, a step) came in between. A merge that leaves the entry without
  a change (`Entry::is_empty()`) removes the step.
- **`begin_step()` / `end_step()`**, or `History::Scope`, collect every push in between into
  one step. They nest; only the outermost pair makes the step, and an empty step is
  discarded.
- **`History::Suspend`**: while it is alive, pushes are dropped. Pushes made while the
  history applies an undo or redo are dropped as well.
- **Recorders** (`History::Recorder`) hold changes back until a step closes. The history
  calls their `flush()` before a step opens, before the outermost step closes, before an undo
  or redo and in `mark_clean()`, but not while a `Suspend` is alive: they then keep what they
  hold. `StateHistory` is one, a `MotionRecorder` with a history another (its flush publishes
  the takes handed over so far).
- **Listeners** (`History::Listener`) are told once at the end of every operation that
  changed the steps, the position or the clean state: the place to update the undo button.

### The clean point

A new history is clean. `mark_clean()` marks the current position (a save, a preset load);
`is_clean()` is true exactly there, so undoing past it and redoing back to it is clean again.
The mark becomes unreachable when the redo side that holds it is dropped, or when trimming
removes the state it names.

### Limits

The history keeps at most 200 steps and 16 MiB by default (`set_limits()`); steps and bytes
of both sides count. The oldest undo steps are dropped first, the newest step never. Bytes are
what the entries report (`size_bytes()`); `StateHistory` counts its keys and strings.

## StateHistory

A step entry of `StateHistory` holds, per parameter key, the value before and the value
after, in the parameter's own type. It holds keys, not records.

### What becomes a step

- **A lone write** (`state.set()` outside a gesture and a step) is a step of its own, named
  after the parameter (its definition's name, or the key when that is empty). The next lone
  write of the same key within 500 ms of the previous one merges into it, so typing in a
  number box or turning an encoder makes one step, and no step when it ends on the value it
  started from (a switch toggled on and off). `set_merge_window()` changes the window; 0 turns
  merging off.
- **A gesture** (`state.set_gesture(key, true)` ... `false`) is one step. While a gesture of
  any recorded parameter is open, every recorded change is held back, each key with its first
  before and its last after, and pushed as one entry when the last gesture ends. An XY pad
  that starts a gesture on both of its parameters so becomes one step. Keys back on their
  start value are dropped, and a gesture that ends where it started leaves no step. The values
  at gesture start and end are read from the State, so a gesture is right even when its
  writes did not notify.
- **Inside a `History` step** changes are held back the same way and pushed as one entry
  when the step closes. Parameters are therefore one entry of the step, placed where the step
  closes, after the application's own entries of the step.

A gesture is not a `History` step: an undo, a redo, a `begin_step()` or a `mark_clean()`
while a gesture is open ends it early (an undo then undoes it), and its late gesture end is
ignored.

### What is recorded

A change notification on the history thread, for a parameter whose `Persistence` is in the
recorded set (`{Persistence::Preset}` by default), whose value differs from the last one
`StateHistory` knows, while the history is neither suspended nor applying. Floats and
doubles are compared bitwise, so a NaN written again is no change. A String parameter's value
is its string.

Not recorded:

- a parameter of another scope (a `Session` value such as a zoom level);
- a write from another thread than the history's: it updates the value `StateHistory` keeps,
  so the next step starts from it, and leaves no step;
- a write inside `History::Suspend`, and the writes of listeners during an undo or redo;
- `ParameterHandle::store()`, which notifies nobody;
- the creation of a parameter (its value is kept from then on);
- a change from or to a string longer than 64 KiB (logged).

### Undo and redo

All values of the entry are written first, with a source that notifies nobody, and then each
written parameter is notified once (`Parameter::notify()`), from its own group up to the root.
Every listener therefore sees the complete state, also one that reads other parameters, and a
`ModulationMatrix` over the State sees the writes as host changes. `StateHistory` does not hear
its own writes. Values come back exactly as they were, without clamping or snapping.

A key that no longer exists, or whose type is not the type of the stored value, is skipped and
logged under `thl.state.history`; the other keys of the step are applied.

## What the application does

**An edit of many parameters** (randomize, reset a section) runs inside a `History::Scope`,
so it is one step:

```cpp
{
    thl::History::Scope scope(history, "Randomize");
    for (const auto& key : keys) { state.set(key, random_value(key)); }
}
```

**A preset load that is to be undoable** runs inside a scope too, and is followed by
`mark_clean()`: the loaded preset is the saved state.

```cpp
{
    thl::History::Scope scope(history, "Load " + name);
    state.from_json(preset, nullptr, thl::State::JsonMode::Strict, {thl::Persistence::Preset});
}
history.mark_clean();
```

One undo then brings back every value from before the load, each parameter notified once.

**An unwrapped `State::from_json()` is one step per changed key.** Nothing in the library can
tell a load from a burst of writes without changing State, so wrap it.

**A write that must not be a step** runs inside `History::Suspend`:

- the host bridge's `Parameter::notify()` after `ParameterHandle::store_as_host_change()`
  (host automation is not the user's edit);
- values a listener derives from another parameter;
- a session restore, followed by `history.clear()`.

```cpp
{
    thl::History::Suspend suspend(history);
    state.from_json(session, nullptr, thl::State::JsonMode::Lenient);
}
history.clear();
```

**After `State::clear()` or a `StateGroup::clear()`** and the re-creation of the parameters:
`history.clear()` and `state_history.reset()`, which reads every value again. `clear()` notifies
nobody, so without `reset()` the kept values are those of the old parameters, and a re-created
parameter of the same type would be recorded as a change from the old value.

**A silent `ParameterHandle::store()`** that is never followed by a notification leaves the
value `StateHistory` keeps behind: the next lone write of that parameter undoes to the older
value. Notify after storing (inside `Suspend`, as above) to keep them in step. Gestures read
the State at start and end and are not affected.

## Threads

`History` has no lock. Every call comes from one thread, the one that constructed it or the
one of `bind_to_current_thread()`; debug builds assert it. Only `is_history_thread()` may be
called from anywhere. The audio thread never touches either class.

`StateHistory` is constructed, destroyed and called on the history thread. The State may be
written from any non-real-time thread: such a write refreshes the kept value under a mutex and
does nothing else. Gesture callbacks from another thread are ignored. Do not destroy a
`StateHistory` while another thread writes the State.

The `State` and the `History` must outlive the `StateHistory`. Its destructor removes its
listener, its recorder and every entry it pushed from the history.
