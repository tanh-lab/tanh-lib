#pragma once

#include <tanh/core/AbiNamespace.h>

#include <chrono>
#include <functional>
#include <memory>

#include "ParameterListener.h"
#include "tanh/core/Exports.h"
#include "tanh/core/History.h"
#include "tanh/parameters/ParameterDefinitions.h"

namespace thl::inline THL_ABI_NAMESPACE {

class State;
class Parameter;

/**
 * @class StateHistory
 * @brief Records the parameter changes of a State as steps of a History and applies them
 * on undo and redo.
 *
 * A step entry holds, per parameter key, the value before and the value after, in the
 * parameter's own type. It holds keys, never records, and is pushed after the change
 * happened.
 *
 * @par What is recorded
 * A change notification on the history thread, for a parameter whose Persistence is in the
 * recorded set, whose value differs from the last one this object knows (floats and doubles
 * compared bitwise, so NaN to the same NaN is no change), while the history is neither
 * suspended nor applying. A String parameter's value is its string.
 *
 * - **A lone write** is a step of its own, named after the parameter
 *   (ParameterDefinition::m_name, or the key when that is empty). The next lone write of the
 *   same key within the merge window (set_merge_window(); the window slides) merges into it.
 * - **A gesture** (State::set_gesture()) is one step: while a gesture of any recorded
 *   parameter is open, every recorded change is held back, each key with its first before
 *   and its last after, and pushed as one entry when the last gesture ends. The values at
 *   gesture start and end are read from the State, so a gesture is right even when its
 *   writes never notified. Keys back on their start value are dropped; nothing is pushed
 *   when none is left. flush() (an undo, a redo, a History::begin_step(), mark_clean())
 *   ends the gestures early, and a late gesture end is ignored.
 * - **Inside a History step** (History::Scope) changes are held back the same way and
 *   pushed as one entry when the step closes.
 *
 * @par What is not recorded
 * A change of a parameter whose Persistence is not in the set; a write from another thread
 * than the history's (it only refreshes the kept value); a write while History::Suspend is
 * alive or while the history applies an undo or redo; ParameterHandle::store(), which
 * notifies nobody; a change from or to a string longer than 64 KiB (logged); the creation
 * of a parameter (its value is kept from then on).
 *
 * @par Applying
 * Every value of the entry is written first, with a source that notifies nobody (so a
 * ModulationMatrix sees a host change), then each written parameter is notified once
 * (Parameter::notify()), so every listener sees the complete state. Values are written as
 * they were, without clamping or snapping. A key that no longer exists, or whose type is not
 * the type of the stored value, is skipped and logged (log group "thl.state.history").
 *
 * @par Kept values
 * A listener sees the new value only, so this object keeps the last value of every
 * recorded parameter: read at construction, refreshed by every notification it receives
 * (from any thread), read again at gesture start and end, and written by its own undo and
 * redo. A ParameterHandle::store() that is never followed by a notification leaves it
 * behind, so the next lone write of that parameter undoes to the older value.
 *
 * @par Threads
 * Construct, destroy and call every member on the history thread (History's thread). The
 * State may be written from any non-real-time thread; such writes leave no step. Gesture
 * callbacks from another thread are ignored. Do not destroy the object while another thread
 * writes the State.
 *
 * After State::clear() or a StateGroup::clear() and the re-creation of the parameters, call
 * History::clear() and reset().
 */
// Both bases are interfaces with a default implementation; this is the shape both callers need.
// NOLINTNEXTLINE(misc-multiple-inheritance)
class TANH_API StateHistory final : public ParameterListener, public History::Recorder {
public:
    /// The clock of the merge window.
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    /**
     * @brief Starts recording @p state into @p history.
     *
     * Reads the value of every parameter whose Persistence is in @p recorded, registers as a
     * listener on the root of @p state and as a recorder of @p history.
     *
     * @param state The State to record; must outlive this object.
     * @param history The history to push into; must outlive this object.
     * @param recorded The scopes whose parameters are recorded.
     */
    StateHistory(State& state, History& history, PersistenceSet recorded = {Persistence::Preset});

    /// Removes the listener, the recorder and every entry of this object from the history.
    ~StateHistory() override;

    StateHistory(const StateHistory&) = delete;
    StateHistory& operator=(const StateHistory&) = delete;
    StateHistory(StateHistory&&) = delete;
    StateHistory& operator=(StateHistory&&) = delete;

    /// Reads every value again and drops held-back changes and open gestures. Call after
    /// State::clear() and the re-creation of the parameters (with History::clear()).
    void reset();

    /// How long after a lone write the next lone write of the same key merges into its step.
    /// Default 500 ms; 0: lone writes never merge.
    void set_merge_window(std::chrono::milliseconds window);

    /// Replaces the clock of the merge window (for tests); an empty function restores
    /// std::chrono::steady_clock.
    void set_clock(Clock clock);

    /// Pushes the held-back changes as one entry and ends open gestures. Called by the
    /// history; see History::Recorder.
    void flush() override;

    /// @cond INTERNAL
    void on_parameter_changed(const Parameter& param) override;
    void on_gesture_start(const Parameter& param) override;
    void on_gesture_end(const Parameter& param) override;
    /// @endcond

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace thl::inline THL_ABI_NAMESPACE
