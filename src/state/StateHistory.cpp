#include "tanh/state/StateHistory.h"

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/History.h>
#include <tanh/core/Logger.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "tanh/parameters/ParameterDefinitions.h"
#include "tanh/state/Parameter.h"
#include "tanh/state/ParameterListener.h"
#include "tanh/state/State.h"

namespace thl::inline THL_ABI_NAMESPACE {

namespace {

constexpr const char* k_log_group = "thl.state.history";

/// Strings longer than this are not recorded.
constexpr std::size_t k_max_string_bytes = std::size_t{64} * 1024;

constexpr std::chrono::milliseconds k_default_merge_window{500};

/// What the kept copy holds instead of a string above k_max_string_bytes.
struct LongString {
    std::size_t m_size = 0;
    std::size_t m_hash = 0;
};

/// A parameter value in its native type. Entries never hold a LongString.
using Value = std::variant<double, float, int, bool, std::string, LongString>;

bool is_long(const Value& value) {
    return std::holds_alternative<LongString>(value);
}

/// Equal as stored: floats bitwise (NaN equals the same NaN, -0 differs from +0).
bool same(const Value& a, const Value& b) {
    if (a.index() != b.index()) { return false; }
    return std::visit(
        [&b](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            const T& y = std::get<T>(b);
            if constexpr (std::is_same_v<T, double>) {
                return std::bit_cast<std::uint64_t>(x) == std::bit_cast<std::uint64_t>(y);
            } else if constexpr (std::is_same_v<T, float>) {
                return std::bit_cast<std::uint32_t>(x) == std::bit_cast<std::uint32_t>(y);
            } else if constexpr (std::is_same_v<T, LongString>) {
                return x.m_size == y.m_size && x.m_hash == y.m_hash;
            } else {
                return x == y;
            }
        },
        a);
}

/// The variant index a value of a parameter of @p type has.
std::size_t index_of(ParameterType type) {
    switch (type) {
        case ParameterType::Double: return 0;
        case ParameterType::Float: return 1;
        case ParameterType::Int: return 2;
        case ParameterType::Bool: return 3;
        case ParameterType::String: return 4;
    }
    return 0;
}

/// The parameter type a value belongs to, as a variant index: a LongString is a string.
std::size_t kind(const Value& value) {
    return is_long(value) ? index_of(ParameterType::String) : value.index();
}

Value read_value(const Parameter& param) {
    switch (param.get_type()) {
        case ParameterType::Double: return param.to<double>();
        case ParameterType::Float: return param.to<float>();
        case ParameterType::Int: return param.to<int>();
        case ParameterType::Bool: return param.to<bool>();
        case ParameterType::String: {
            auto text = param.to<std::string>(true);
            if (text.size() > k_max_string_bytes) {
                return LongString{.m_size = text.size(), .m_hash = std::hash<std::string>{}(text)};
            }
            return text;
        }
    }
    return 0.0;
}

std::string step_name(const Parameter& param) {
    return param.def().m_name.empty() ? std::string(param.key()) : param.def().m_name;
}

/// Heap bytes a value holds beyond the variant itself.
std::size_t extra_bytes(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) { return text->size(); }
    return 0;
}

/// Writes nothing to anyone: the source of the history's silent writes.
class SilentSource final : public ParameterListener {
public:
    SilentSource() : ParameterListener(NotifyStrategies::None) {}
    void on_parameter_changed(const Parameter& /*param*/) override {}
};

}  // namespace

class StateHistory::Impl {
public:
    struct Change {
        std::string m_key;
        Value m_before;
        Value m_after;
    };

    /// A change held back during a gesture or a History step.
    struct Held {
        Change m_change;
        std::string m_name;
    };

    class Entry;

    Impl(StateHistory& self, State& state, History& history, PersistenceSet recorded)
        : m_self(self), m_state(state), m_history(history), m_recorded(recorded) {}

    void read_all();
    void changed(const Parameter& param);
    void gesture_start(const Parameter& param);
    void gesture_end(const Parameter& param);
    void flush();
    void hold(const std::string& key, const Value& before, const Value& after, std::string name);
    void apply(const std::vector<Change>& changes, bool undo);

    [[nodiscard]] std::chrono::steady_clock::time_point now() const {
        return m_clock ? m_clock() : std::chrono::steady_clock::now();
    }

    StateHistory& m_self;
    State& m_state;
    History& m_history;
    PersistenceSet m_recorded;
    SilentSource m_silent;

    /// The kept copy; notifications arrive on any thread.
    std::mutex m_mutex;
    std::map<std::string, Value, std::less<>> m_values;

    // History thread only.
    std::vector<Held> m_held;
    std::unordered_map<std::string, std::size_t> m_held_index;
    std::vector<std::string> m_gestures;
    std::chrono::milliseconds m_merge_window = k_default_merge_window;
    Clock m_clock;
};

/// The entry of one step: keys with their before and after.
class StateHistory::Impl::Entry final : public History::Entry {
public:
    Entry(Impl& impl,
          std::vector<Change> changes,
          bool lone,
          std::chrono::steady_clock::time_point time)
        : m_impl(impl), m_changes(std::move(changes)), m_lone(lone), m_time(time) {
        m_owner = &impl.m_self;
    }

    void undo() override { m_impl.apply(m_changes, true); }
    void redo() override { m_impl.apply(m_changes, false); }

    [[nodiscard]] std::size_t size_bytes() const override {
        std::size_t bytes = sizeof(Entry) + m_changes.capacity() * sizeof(Change);
        for (const Change& change : m_changes) {
            bytes +=
                change.m_key.size() + extra_bytes(change.m_before) + extra_bytes(change.m_after);
        }
        return bytes;
    }

    bool merge(History::Entry& next) override {
        if (next.m_owner != m_owner) { return false; }
        auto& other = static_cast<Entry&>(next);
        if (!m_lone || !other.m_lone) { return false; }
        if (m_changes.size() != 1 || other.m_changes.size() != 1) { return false; }
        if (m_changes.front().m_key != other.m_changes.front().m_key) { return false; }
        const auto window = m_impl.m_merge_window;
        if (window.count() <= 0 || other.m_time < m_time || other.m_time - m_time > window) {
            return false;
        }
        m_changes.front().m_after = std::move(other.m_changes.front().m_after);
        m_time = other.m_time;
        return true;
    }

    /// Merged writes that ended on the value they started from.
    [[nodiscard]] bool is_empty() const override {
        return std::ranges::all_of(m_changes, [](const Change& change) {
            return same(change.m_before, change.m_after);
        });
    }

private:
    Impl& m_impl;
    std::vector<Change> m_changes;
    bool m_lone;
    std::chrono::steady_clock::time_point m_time;
};

void StateHistory::Impl::read_all() {
    std::map<std::string, Value, std::less<>> values;
    for (const auto& [key, param] : m_state.get_parameters()) {
        if (!m_recorded.contains(param.def().m_persistence)) { continue; }
        values.emplace(key, read_value(param));
    }
    const std::scoped_lock lock(m_mutex);
    m_values = std::move(values);
}

void StateHistory::Impl::changed(const Parameter& param) {
    if (!m_recorded.contains(param.def().m_persistence)) { return; }
    Value current = read_value(param);
    std::string key(param.key());

    Value before;
    {
        const std::scoped_lock lock(m_mutex);
        auto it = m_values.find(key);
        if (it == m_values.end()) {
            // A parameter created after the construction: kept from now on, no step.
            m_values.emplace(key, std::move(current));
            return;
        }
        if (kind(it->second) != kind(current)) {
            // The key was created again with another type (State::clear()): a new parameter.
            it->second = std::move(current);
            return;
        }
        before = std::exchange(it->second, current);
    }

    if (!m_history.is_history_thread()) { return; }
    if (m_history.is_suspended() || m_history.is_applying()) { return; }
    if (same(before, current)) { return; }
    if (is_long(before) || is_long(current)) {
        Logger::logf(Logger::LogLevel::Warning,
                     k_log_group,
                     "'%s': a string above %zu bytes is not recorded",
                     key.c_str(),
                     k_max_string_bytes);
        return;
    }

    if (!m_gestures.empty() || m_history.is_step_open()) {
        hold(key, before, current, step_name(param));
        return;
    }

    std::vector<Change> changes;
    changes.push_back({.m_key = std::move(key), .m_before = std::move(before), .m_after = current});
    m_history.push(std::make_unique<Entry>(*this, std::move(changes), true, now()),
                   step_name(param));
}

void StateHistory::Impl::hold(const std::string& key,
                              const Value& before,
                              const Value& after,
                              std::string name) {
    const auto it = m_held_index.find(key);
    if (it != m_held_index.end()) {
        m_held[it->second].m_change.m_after = after;
        return;
    }
    m_held_index.emplace(key, m_held.size());
    m_held.push_back({.m_change = {.m_key = key, .m_before = before, .m_after = after},
                      .m_name = std::move(name)});
}

void StateHistory::Impl::gesture_start(const Parameter& param) {
    if (!m_recorded.contains(param.def().m_persistence)) { return; }
    if (!m_history.is_history_thread()) { return; }
    std::string key(param.key());
    {
        // The gesture's before is what the State holds now.
        Value current = read_value(param);
        const std::scoped_lock lock(m_mutex);
        m_values.insert_or_assign(key, std::move(current));
    }
    if (std::ranges::find(m_gestures, key) == m_gestures.end()) {
        m_gestures.push_back(std::move(key));
    }
}

void StateHistory::Impl::gesture_end(const Parameter& param) {
    if (!m_recorded.contains(param.def().m_persistence)) { return; }
    if (!m_history.is_history_thread()) { return; }
    const std::string key(param.key());
    const auto open = std::ranges::find(m_gestures, key);
    if (open == m_gestures.end()) { return; }  // ended early by flush(), or never started
    m_gestures.erase(open);

    // The gesture's after is what the State holds now, also when a write did not notify.
    const Value current = read_value(param);
    Value before;
    bool known = false;
    {
        const std::scoped_lock lock(m_mutex);
        auto it = m_values.find(key);
        if (it != m_values.end()) {
            known = true;
            before = std::exchange(it->second, current);
        } else {
            m_values.emplace(key, current);
        }
    }
    if (known && !m_history.is_suspended() && !m_history.is_applying() && !same(before, current)) {
        if (is_long(before) || is_long(current)) {
            Logger::logf(Logger::LogLevel::Warning,
                         k_log_group,
                         "'%s': a string above %zu bytes is not recorded",
                         key.c_str(),
                         k_max_string_bytes);
        } else {
            hold(key, before, current, step_name(param));
        }
    }

    if (m_gestures.empty() && !m_history.is_step_open()) { flush(); }
}

void StateHistory::Impl::flush() {
    m_gestures.clear();
    if (m_held.empty()) { return; }

    std::vector<Held> held = std::move(m_held);
    m_held.clear();
    m_held_index.clear();

    std::vector<Change> changes;
    std::string name;
    for (Held& h : held) {
        if (same(h.m_change.m_before, h.m_change.m_after)) { continue; }  // back on its start
        if (changes.empty()) { name = std::move(h.m_name); }
        changes.push_back(std::move(h.m_change));
    }
    if (changes.empty()) { return; }
    m_history.push(std::make_unique<Entry>(*this, std::move(changes), false, now()), name);
}

void StateHistory::Impl::apply(const std::vector<Change>& changes, bool undo) {
    m_state.ensure_thread_registered();

    auto skip = [undo](const std::string& key, const char* reason) {
        Logger::logf(Logger::LogLevel::Warning,
                     k_log_group,
                     "%s: skipping '%s': %s",
                     undo ? "undo" : "redo",
                     key.c_str(),
                     reason);
    };

    // Every value first, silently ...
    std::vector<const std::string*> written;
    written.reserve(changes.size());
    for (const Change& change : changes) {
        const Value& value = undo ? change.m_before : change.m_after;
        try {
            const ParameterRecord* const record = m_state.find_record(change.m_key);
            if (record == nullptr) {
                skip(change.m_key, "the parameter no longer exists");
                continue;
            }
            if (index_of(record->m_def.m_type) != value.index()) {
                skip(change.m_key, "the parameter's type changed");
                continue;
            }
            std::visit(
                [&](const auto& v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (!std::is_same_v<T, LongString>) {
                        m_state.set_in_root(change.m_key, v, &m_silent);
                    }
                },
                value);
            {
                const std::scoped_lock lock(m_mutex);
                m_values.insert_or_assign(change.m_key, value);
            }
            written.push_back(&change.m_key);
        } catch (const std::exception& e) { skip(change.m_key, e.what()); }
    }

    // ... then every listener but this one, once per parameter.
    for (const std::string* const key : written) {
        try {
            if (m_state.find_record(*key) == nullptr) {
                skip(*key, "removed by a listener during the apply");
                continue;
            }
            m_state.get_parameter_from_root(*key).notify(&m_self);
        } catch (const std::exception& e) { skip(*key, e.what()); }
    }
}

// ── StateHistory ─────────────────────────────────────────────────────────────

StateHistory::StateHistory(State& state, History& history, PersistenceSet recorded)
    : ParameterListener(NotifyStrategies::Others, true)
    , m_impl(std::make_unique<Impl>(*this, state, history, recorded)) {
    state.ensure_thread_registered();
    m_impl->read_all();
    state.add_listener(this);
    history.add_recorder(this);
}

StateHistory::~StateHistory() {
    m_impl->m_state.remove_listener(this);
    m_impl->m_history.remove_recorder(this);
    m_impl->m_history.remove_entries(this);
}

void StateHistory::reset() {
    m_impl->m_held.clear();
    m_impl->m_held_index.clear();
    m_impl->m_gestures.clear();
    m_impl->read_all();
}

void StateHistory::set_merge_window(std::chrono::milliseconds window) {
    m_impl->m_merge_window = window;
}

void StateHistory::set_clock(Clock clock) {
    m_impl->m_clock = std::move(clock);
}

void StateHistory::flush() {
    m_impl->flush();
}

void StateHistory::on_parameter_changed(const Parameter& param) {
    m_impl->changed(param);
}

void StateHistory::on_gesture_start(const Parameter& param) {
    m_impl->gesture_start(param);
}

void StateHistory::on_gesture_end(const Parameter& param) {
    m_impl->gesture_end(param);
}

}  // namespace thl::inline THL_ABI_NAMESPACE
