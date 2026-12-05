// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/core/History.h>
#include <tanh/core/Logger.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE {

namespace {

constexpr const char* k_log_group = "thl.core.history";

/// The entry of push(name, undo, redo).
class FunctionEntry final : public History::Entry {
public:
    FunctionEntry(std::function<void()> undo, std::function<void()> redo)
        : m_undo(std::move(undo)), m_redo(std::move(redo)) {}

    void undo() override {
        if (m_undo) { m_undo(); }
    }
    void redo() override {
        if (m_redo) { m_redo(); }
    }
    [[nodiscard]] std::size_t size_bytes() const override { return sizeof(FunctionEntry); }

private:
    std::function<void()> m_undo;
    std::function<void()> m_redo;
};

}  // namespace

History::Entry::~Entry() = default;

bool History::Entry::merge(Entry& /*next*/) {
    return false;
}

bool History::Entry::is_empty() const {
    return false;
}

History::Recorder::~Recorder() = default;

History::Listener::~Listener() = default;

/// One public call. The outermost one tells the listeners at its end when something changed.
class History::Operation {
public:
    explicit Operation(History& history) : m_history(history) {
        assert(history.is_history_thread());
        ++m_history.m_operation_depth;
    }
    ~Operation() { --m_history.m_operation_depth; }
    Operation(const Operation&) = delete;
    Operation& operator=(const Operation&) = delete;
    Operation(Operation&&) = delete;
    Operation& operator=(Operation&&) = delete;

    /// Call at the end of the public call (not on an exception path).
    void finish() {
        History& h = m_history;
        if (h.m_operation_depth != 1 || h.m_notifying) { return; }
        // Reset also when a listener throws, or no listener would ever be told again.
        struct Notifying {
            explicit Notifying(bool& flag) : m_flag(flag) { m_flag = true; }
            ~Notifying() { m_flag = false; }
            Notifying(const Notifying&) = delete;
            Notifying& operator=(const Notifying&) = delete;
            Notifying(Notifying&&) = delete;
            Notifying& operator=(Notifying&&) = delete;
            bool& m_flag;
        };
        while (h.m_dirty) {
            h.m_dirty = false;
            const Notifying notifying(h.m_notifying);
            const std::vector<Listener*> listeners = h.m_listeners;
            for (Listener* const listener : listeners) {
                // A listener removed by an earlier one is not called.
                if (std::ranges::find(h.m_listeners, listener) != h.m_listeners.end()) {
                    listener->on_history_changed();
                }
            }
        }
    }

private:
    History& m_history;
};

History::History() : m_thread(std::this_thread::get_id()) {}

History::~History() = default;

void History::push(std::unique_ptr<Entry> entry, std::string_view name) {
    assert(!m_notifying && "History: push() from a listener is not supported");
    Operation op(*this);
    push_entry(std::move(entry), name);
    op.finish();
}

void History::push(std::string_view name, std::function<void()> undo, std::function<void()> redo) {
    assert(!m_notifying && "History: push() from a listener is not supported");
    Operation op(*this);
    push_entry(std::make_unique<FunctionEntry>(std::move(undo), std::move(redo)), name);
    op.finish();
}

void History::push_entry(std::unique_ptr<Entry> entry, std::string_view name) {
    if (!entry) { return; }
    if (m_suspend_depth > 0 || m_applying) { return; }  // dropped

    if (m_step_depth > 0) {
        if (m_open_step.m_entries.empty() && m_open_step.m_name.empty()) {
            m_open_step.m_name = std::string(name);
        }
        m_open_step.m_entries.push_back(std::move(entry));
        return;
    }

    if (m_merge_open && m_position == m_steps.size() && m_position > 0) {
        Step& top = m_steps.back();
        assert(top.m_entries.size() == 1);
        if (top.m_entries.front()->merge(*entry)) {
            entry.reset();
            m_total_bytes -= top.m_bytes;
            if (top.m_entries.front()->is_empty()) {
                // Back where it started: the step goes. No mark is above it, since
                // mark_clean() closes the merge.
                m_steps.pop_back();
                m_position = m_steps.size();
                m_merge_open = false;
            } else {
                recount(top);
                m_total_bytes += top.m_bytes;
                trim();
            }
            m_dirty = true;
            return;
        }
    }

    Step step;
    step.m_name = std::string(name);
    step.m_entries.push_back(std::move(entry));
    add_step(std::move(step));
    m_merge_open = true;
}

void History::begin_step(std::string_view name) {
    Operation op(*this);
    if (m_step_depth == 0) {
        flush_recorders();
        m_open_step = Step{};
        m_open_step.m_name = std::string(name);
        m_merge_open = false;
    }
    ++m_step_depth;
    op.finish();
}

void History::end_step() {
    Operation op(*this);
    if (m_step_depth == 0) {
        Logger::logf(Logger::LogLevel::Warning,
                     k_log_group,
                     "end_step() without begin_step(), ignored");
        op.finish();
        return;
    }
    if (m_step_depth == 1) {
        flush_recorders();  // what the recorders hold joins the step
        m_step_depth = 0;
        Step step = std::move(m_open_step);
        m_open_step = Step{};
        m_merge_open = false;
        if (!step.m_entries.empty()) { add_step(std::move(step)); }
    } else {
        --m_step_depth;
    }
    op.finish();
}

bool History::is_step_open() const {
    return m_step_depth > 0;
}

bool History::is_suspended() const {
    return m_suspend_depth > 0;
}

bool History::undo() {
    assert(!m_notifying && "History: undo() from a listener is not supported");
    Operation op(*this);
    const bool applied = apply(true);
    op.finish();
    return applied;
}

bool History::redo() {
    assert(!m_notifying && "History: redo() from a listener is not supported");
    Operation op(*this);
    const bool applied = apply(false);
    op.finish();
    return applied;
}

bool History::apply(bool undo) {
    if (m_applying) { return false; }
    if (m_step_depth > 0) {
        // Refused before the flush: nothing the recorders hold may land in the open step.
        Logger::logf(Logger::LogLevel::Warning,
                     k_log_group,
                     "%s() while a step is open, ignored",
                     undo ? "undo" : "redo");
        return false;
    }

    flush_recorders();
    m_merge_open = false;
    if (undo ? m_position == 0 : m_position == m_steps.size()) { return false; }

    const std::size_t index = undo ? m_position - 1 : m_position;
    Step& step = m_steps[index];

    // Nothing below changes m_steps while m_applying is set: pushes are dropped, removals and
    // the trim of set_limits() deferred, clear() refused and recorders not flushed.
    m_applying = true;
    const std::size_t count = step.m_entries.size();
    for (std::size_t i = 0; i < count; ++i) {
        Entry& entry = *step.m_entries[undo ? count - 1 - i : i];
        try {
            if (undo) {
                entry.undo();
            } else {
                entry.redo();
            }
        } catch (const std::exception& e) {
            Logger::logf(Logger::LogLevel::Warning,
                         k_log_group,
                         "an entry of '%s' threw during %s: %s",
                         step.m_name.c_str(),
                         undo ? "undo" : "redo",
                         e.what());
        } catch (...) {
            Logger::logf(Logger::LogLevel::Warning,
                         k_log_group,
                         "an entry of '%s' threw during %s",
                         step.m_name.c_str(),
                         undo ? "undo" : "redo");
        }
    }
    m_applying = false;

    m_position = undo ? m_position - 1 : m_position + 1;

    // An entry may change its size when it is applied.
    m_total_bytes -= step.m_bytes;
    recount(step);
    m_total_bytes += step.m_bytes;

    ++m_generation;
    m_dirty = true;

    std::vector<const void*> removals;
    removals.swap(m_deferred_removals);
    for (const void* const owner : removals) { remove_entries_now(owner); }

    trim();
    return true;
}

bool History::can_undo() const {
    return m_step_depth == 0 && m_position > 0;
}

bool History::can_redo() const {
    return m_step_depth == 0 && m_position < m_steps.size();
}

std::string History::undo_name() const {
    return can_undo() ? m_steps[m_position - 1].m_name : std::string{};
}

std::string History::redo_name() const {
    return can_redo() ? m_steps[m_position].m_name : std::string{};
}

bool History::is_applying() const {
    return m_applying;
}

void History::mark_clean() {
    Operation op(*this);
    flush_recorders();
    const bool was_clean = is_clean();
    m_clean_valid = true;
    m_clean_below = id_below_position();
    m_merge_open = false;
    ++m_generation;
    if (!was_clean) { m_dirty = true; }
    op.finish();
}

bool History::is_clean() const {
    return m_clean_valid && m_clean_below == id_below_position();
}

void History::clear() {
    assert(!m_notifying && "History: clear() from a listener is not supported");
    Operation op(*this);
    if (m_applying) {
        Logger::logf(Logger::LogLevel::Warning, k_log_group, "clear() during an apply, ignored");
        op.finish();
        return;
    }
    const bool changed = !m_steps.empty() || !is_clean();
    m_steps.clear();
    m_position = 0;
    m_total_bytes = 0;
    m_open_step.m_entries.clear();
    m_merge_open = false;
    m_clean_valid = true;
    m_clean_below = k_bottom;
    m_deferred_removals.clear();
    ++m_generation;
    if (changed) { m_dirty = true; }
    op.finish();
}

void History::set_limits(std::size_t max_steps, std::size_t max_bytes) {
    Operation op(*this);
    m_max_steps = max_steps;
    m_max_bytes = max_bytes;
    if (!m_applying) { trim(); }  // an apply trims when it has finished
    op.finish();
}

void History::remove_entries(const void* owner) {
    if (owner == nullptr) { return; }  // entries without an owner belong to nobody
    Operation op(*this);
    if (m_applying) {
        m_deferred_removals.push_back(owner);
    } else {
        remove_entries_now(owner);
    }
    op.finish();
}

void History::remove_entries_now(const void* owner) {
    auto owned = [owner](const std::unique_ptr<Entry>& e) { return e->m_owner == owner; };

    std::erase_if(m_open_step.m_entries, owned);

    // The index of the step below the clean mark; -1: the bottom.
    std::ptrdiff_t mark = -1;
    if (m_clean_valid && m_clean_below != k_bottom) {
        for (std::size_t i = 0; i < m_steps.size(); ++i) {
            if (m_steps[i].m_id == m_clean_below) { mark = static_cast<std::ptrdiff_t>(i); }
        }
    }

    bool changed = false;
    std::size_t kept = 0;
    std::size_t position = m_position;
    std::uint64_t below = k_bottom;  // id of the last kept step
    for (std::size_t i = 0; i < m_steps.size(); ++i) {
        Step& step = m_steps[i];
        const std::size_t before = step.m_entries.size();
        std::erase_if(step.m_entries, owned);
        if (step.m_entries.size() != before) {
            changed = true;
            if (i + 1 == m_steps.size()) { m_merge_open = false; }
            // A removed change stays as it is now: applied when its step is below the
            // position. The marked state is gone when it was the other way round there.
            const bool applied = i < m_position;
            const bool applied_at_mark = static_cast<std::ptrdiff_t>(i) <= mark;
            if (applied != applied_at_mark) { m_clean_valid = false; }
            if (step.m_entries.empty()) {
                // The mark on a removed step moves to the step below it.
                if (m_clean_below == step.m_id) { m_clean_below = below; }
                if (applied) { --position; }
                continue;
            }
            recount(step);
        }
        below = step.m_id;
        if (kept != i) { m_steps[kept] = std::move(step); }
        ++kept;
    }
    if (!changed) { return; }

    m_steps.erase(m_steps.begin() + static_cast<std::ptrdiff_t>(kept), m_steps.end());
    m_position = position;
    m_total_bytes = 0;
    for (const Step& step : m_steps) { m_total_bytes += step.m_bytes; }
    m_dirty = true;
}

std::uint64_t History::generation() const {
    return m_generation;
}

void History::add_recorder(Recorder* recorder) {
    assert(is_history_thread());
    if (recorder != nullptr && std::ranges::find(m_recorders, recorder) == m_recorders.end()) {
        m_recorders.push_back(recorder);
    }
}

void History::remove_recorder(Recorder* recorder) {
    assert(is_history_thread());
    std::erase(m_recorders, recorder);
}

void History::add_listener(Listener* listener) {
    assert(is_history_thread());
    if (listener != nullptr && std::ranges::find(m_listeners, listener) == m_listeners.end()) {
        m_listeners.push_back(listener);
    }
}

void History::remove_listener(Listener* listener) {
    assert(is_history_thread());
    std::erase(m_listeners, listener);
}

void History::bind_to_current_thread() {
    m_thread.store(std::this_thread::get_id(), std::memory_order_release);
}

bool History::is_history_thread() const {
    return m_thread.load(std::memory_order_acquire) == std::this_thread::get_id();
}

std::size_t History::num_steps() const {
    return m_steps.size();
}

std::size_t History::num_bytes() const {
    return m_total_bytes;
}

void History::flush_recorders() {
    // An apply has flushed before it started. While suspended a push is dropped, so the
    // recorders keep what they hold until the next flush.
    if (m_applying || m_suspend_depth > 0) { return; }
    const std::vector<Recorder*> recorders = m_recorders;
    for (Recorder* const recorder : recorders) {
        // A recorder removed by an earlier flush is not called.
        if (std::ranges::find(m_recorders, recorder) != m_recorders.end()) { recorder->flush(); }
    }
}

void History::add_step(Step step) {
    drop_redo_side();
    recount(step);
    step.m_id = m_next_id++;
    m_total_bytes += step.m_bytes;
    m_steps.push_back(std::move(step));
    m_position = m_steps.size();
    m_merge_open = false;
    m_dirty = true;
    trim();
}

void History::drop_redo_side() {
    while (m_steps.size() > m_position) {
        invalidate_clean_if(m_steps.back().m_id);
        m_total_bytes -= m_steps.back().m_bytes;
        m_steps.pop_back();
    }
}

void History::trim() {
    std::size_t dropped = 0;
    while ((m_steps.size() - dropped > m_max_steps || m_total_bytes > m_max_bytes) &&
           dropped < m_position && m_steps.size() - dropped > 1) {
        const Step& oldest = m_steps[dropped];
        if (m_clean_below == k_bottom) {
            // The bottom moves: a mark there now names a state that is gone.
            m_clean_valid = false;
        } else if (m_clean_below == oldest.m_id) {
            // The state above the dropped step is the new bottom: the mark moves there.
            m_clean_below = k_bottom;
        }
        m_total_bytes -= oldest.m_bytes;
        ++dropped;
    }
    if (dropped == 0) { return; }
    m_steps.erase(m_steps.begin(), m_steps.begin() + static_cast<std::ptrdiff_t>(dropped));
    m_position -= dropped;
    m_dirty = true;
}

void History::invalidate_clean_if(std::uint64_t id) {
    if (m_clean_below == id) { m_clean_valid = false; }
}

std::uint64_t History::id_below_position() const {
    return m_position == 0 ? k_bottom : m_steps[m_position - 1].m_id;
}

void History::recount(Step& step) {
    step.m_bytes = 0;
    for (const auto& entry : step.m_entries) { step.m_bytes += entry->size_bytes(); }
}

}  // namespace thl::inline THL_ABI_NAMESPACE
