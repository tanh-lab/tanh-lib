// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "tanh/core/Exports.h"

namespace thl::inline THL_ABI_NAMESPACE {

/// @brief A linear undo / redo history of steps.
///
/// A step is a name and an ordered list of entries. An entry is one change that has
/// already happened when it is pushed; the history only stores it and later runs its
/// undo() and redo(). Undo runs a step's entries in reverse, redo forward. A new step drops
/// the redo side.
///
/// A push outside a step is a step of its own and may merge into the previous one (see
/// push()). begin_step() / end_step() (or Scope) collect several pushes into one step.
/// Pushes made while Suspend is alive or while the history applies an undo or redo are
/// dropped.
///
/// The history is bounded by a number of steps and a number of bytes (set_limits()); the
/// oldest undo steps are dropped first, the newest step never.
///
/// **Thread contract.** History is control-thread code. Every call comes from one
/// thread: the constructing one, or the one of bind_to_current_thread(); the mutating calls
/// assert it in debug builds. Only is_history_thread() may be called from any thread. The
/// history has no lock and must never be used from the audio thread. Entries, recorders and
/// listeners are called on the history thread.
class TANH_API History {
public:
    /// One undoable change. Already applied when it is pushed.
    class TANH_API Entry {
    public:
        Entry() = default;
        virtual ~Entry();
        Entry(const Entry&) = delete;
        Entry& operator=(const Entry&) = delete;
        Entry(Entry&&) = delete;
        Entry& operator=(Entry&&) = delete;

        /// Revert the change. Pushes made from here are dropped.
        virtual void undo() = 0;
        /// Apply the change again. Pushes made from here are dropped.
        virtual void redo() = 0;
        /// Memory this entry holds, for the byte limit. Read when the entry is pushed, after
        /// a merge into it and after it was applied; it must not change at other times.
        [[nodiscard]] virtual std::size_t size_bytes() const = 0;
        /// Take @p next into this entry (a later change of the same thing); false: keep both.
        /// On true @p next is destroyed. The default returns false.
        virtual bool merge(Entry& next);
        /// True when undo() and redo() change nothing. Asked after a merge into this entry;
        /// the history then drops the step. The default returns false.
        [[nodiscard]] virtual bool is_empty() const;

        /// The owner of this entry, for remove_entries(); nullptr: none.
        // NOLINTNEXTLINE(misc-non-private-member-variables-in-classes)
        const void* m_owner = nullptr;
    };

    /// Something that holds changes back until a step closes (an open gesture, takes not
    /// published yet). flush() pushes what it holds; the history calls it before a step
    /// opens, before the outermost step closes, before an undo or redo and in mark_clean(),
    /// but not while a Suspend is alive: the recorders then keep what they hold.
    class TANH_API Recorder {
    public:
        /// Push what is held back. Called on the history thread, never during an apply.
        virtual void flush() = 0;

    protected:
        Recorder() = default;
        virtual ~Recorder();
        Recorder(const Recorder&) = default;
        Recorder& operator=(const Recorder&) = default;
        Recorder(Recorder&&) = default;
        Recorder& operator=(Recorder&&) = default;
    };

    /// Told when the steps, the position or the clean state changed.
    class TANH_API Listener {
    public:
        /// Called once at the end of the outermost operation that changed something, on the
        /// history thread, never during an apply. Calling push(), undo(), redo() or clear()
        /// from here is not supported.
        virtual void on_history_changed() = 0;

    protected:
        Listener() = default;
        virtual ~Listener();
        Listener(const Listener&) = default;
        Listener& operator=(const Listener&) = default;
        Listener(Listener&&) = default;
        Listener& operator=(Listener&&) = default;
    };

    class Scope;
    class Suspend;

    /// An empty, clean history bound to the calling thread; 200 steps, 16 MiB.
    History();
    ~History();
    History(const History&) = delete;
    History& operator=(const History&) = delete;
    History(History&&) = delete;
    History& operator=(History&&) = delete;

    /// Add an entry that has already been applied.
    ///
    /// Inside a step it is appended to the step. Outside a step it becomes a step of one
    /// entry named @p name and the redo side is dropped; before that it is offered to
    /// Entry::merge() of the top step's entry, but only when that step was itself made by a
    /// push outside a step and no undo(), redo(), mark_clean(), clear() or step came in
    /// between. A merge that leaves the entry empty (Entry::is_empty()) removes the step.
    /// Dropped (destroyed, nothing else happens) while suspended or applying.
    void push(std::unique_ptr<Entry> entry, std::string_view name = {});

    /// push() of an entry that calls @p undo and @p redo. Never merges.
    void push(std::string_view name, std::function<void()> undo, std::function<void()> redo);

    /// Open a step. Nests; only the outermost begin_step() / end_step() pair makes the step.
    /// At depth 0 the recorders are flushed first, so what they held becomes its own step.
    void begin_step(std::string_view name);

    /// Close a step. At depth 1 the recorders are flushed into the step, then the step is
    /// added (dropping the redo side), or discarded when it is empty. Its name is the
    /// outermost begin_step() name, or the first entry's push() name when that is empty.
    void end_step();

    /// True between the outermost begin_step() and its end_step().
    [[nodiscard]] bool is_step_open() const;

    /// True while a Suspend is alive.
    [[nodiscard]] bool is_suspended() const;

    /// Flush the recorders, then undo the step below the position.
    /// @return false when a step is open (logged; the recorders are not flushed), when there
    ///         is nothing to undo, or when called during an apply. An entry that throws is
    ///         caught and logged, and the rest of the step is applied.
    bool undo();

    /// Flush the recorders, then redo the step above the position. A flush that pushes
    /// drops the redo side, so redo() then returns false.
    /// @return false as undo().
    bool redo();

    /// True when undo() has a step to apply. False while a step is open.
    [[nodiscard]] bool can_undo() const;
    /// True when redo() has a step to apply. False while a step is open.
    [[nodiscard]] bool can_redo() const;
    /// Name of the step undo() would apply; empty when there is none.
    [[nodiscard]] std::string undo_name() const;
    /// Name of the step redo() would apply; empty when there is none.
    [[nodiscard]] std::string redo_name() const;
    /// True while undo() or redo() runs entries.
    [[nodiscard]] bool is_applying() const;

    /// Flush the recorders and mark the current position as clean (saved).
    void mark_clean();

    /// True exactly at the position of the last mark_clean() (or of the construction or the
    /// last clear()). The mark becomes unreachable when the redo side holding it is dropped,
    /// when trimming drops a step above the state it names (the step right below it may go:
    /// the mark is the bottom then), or when remove_entries() removes an entry that was
    /// applied at the mark and is undone now, or the other way round.
    [[nodiscard]] bool is_clean() const;

    /// Remove every step, also the entries of an open step. Leaves a clean, empty history.
    /// Recorders are not flushed. Not supported during an apply (logged, ignored).
    void clear();

    /// Bound the history. Steps and bytes of both sides count. While a limit is exceeded the
    /// oldest undo step is dropped; the newest step never is. During an apply the steps are
    /// dropped when the apply has finished.
    void set_limits(std::size_t max_steps, std::size_t max_bytes);

    /// Remove the entries of @p owner from every step (and from an open step) and the steps
    /// left empty. Their changes stay as they are. During an apply it runs when the apply has
    /// finished. nullptr removes nothing.
    void remove_entries(const void* owner);

    /// Bumped by every undo() and redo() that applied a step, by mark_clean() and by
    /// clear(). Not by push(), steps, trimming or remove_entries().
    [[nodiscard]] std::uint64_t generation() const;

    /// Register a recorder. It must be removed before it is destroyed.
    void add_recorder(Recorder* recorder);
    /// Unregister a recorder. It is not flushed.
    void remove_recorder(Recorder* recorder);

    /// Register a listener. It must be removed before it is destroyed.
    void add_listener(Listener* listener);
    /// Unregister a listener.
    void remove_listener(Listener* listener);

    /// Make the calling thread the history thread.
    void bind_to_current_thread();

    /// True on the history thread. May be called from any thread.
    [[nodiscard]] bool is_history_thread() const;

    /// Number of steps on both sides (for tests and diagnostics).
    [[nodiscard]] std::size_t num_steps() const;

    /// Bytes reported by the entries of all steps (for tests and diagnostics).
    [[nodiscard]] std::size_t num_bytes() const;

private:
    class Operation;

    struct Step {
        std::string m_name;
        std::vector<std::unique_ptr<Entry>> m_entries;
        std::size_t m_bytes = 0;
        std::uint64_t m_id = 0;
    };

    static constexpr std::uint64_t k_bottom = 0;

    void push_entry(std::unique_ptr<Entry> entry, std::string_view name);
    void flush_recorders();
    bool apply(bool undo);
    void add_step(Step step);
    void drop_redo_side();
    void trim();
    void remove_entries_now(const void* owner);
    void invalidate_clean_if(std::uint64_t id);
    [[nodiscard]] std::uint64_t id_below_position() const;
    static void recount(Step& step);

    std::vector<Step> m_steps;
    std::size_t m_position = 0;  ///< steps below are the undo side, from here the redo side
    std::size_t m_total_bytes = 0;
    std::uint64_t m_next_id = k_bottom + 1;

    Step m_open_step;
    int m_step_depth = 0;
    int m_suspend_depth = 0;
    bool m_applying = false;
    bool m_merge_open = false;  ///< the top step was made by a lone push(), nothing since

    bool m_clean_valid = true;
    std::uint64_t m_clean_below = k_bottom;  ///< id of the step below the clean position

    std::size_t m_max_steps = 200;
    std::size_t m_max_bytes = std::size_t{16} * 1024 * 1024;
    std::uint64_t m_generation = 0;

    std::vector<const void*> m_deferred_removals;
    std::vector<Recorder*> m_recorders;
    std::vector<Listener*> m_listeners;
    int m_operation_depth = 0;
    bool m_dirty = false;
    bool m_notifying = false;

    std::atomic<std::thread::id> m_thread;
};

/// begin_step() on construction, end_step() on destruction.
class History::Scope {
public:
    Scope(History& history, std::string_view name) : m_history(history) {
        m_history.begin_step(name);
    }
    // end_step() throws only when allocation or a recorder fails; terminating is intended.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~Scope() { m_history.end_step(); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    Scope(Scope&&) = delete;
    Scope& operator=(Scope&&) = delete;

private:
    History& m_history;
};

/// While alive, pushes to the history are dropped. Nests.
class History::Suspend {
public:
    explicit Suspend(History& history) : m_history(history) { ++m_history.m_suspend_depth; }
    ~Suspend() { --m_history.m_suspend_depth; }
    Suspend(const Suspend&) = delete;
    Suspend& operator=(const Suspend&) = delete;
    Suspend(Suspend&&) = delete;
    Suspend& operator=(Suspend&&) = delete;

private:
    History& m_history;
};

}  // namespace thl::inline THL_ABI_NAMESPACE
