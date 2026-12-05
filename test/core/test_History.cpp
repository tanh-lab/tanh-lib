// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tanh/core.h"

using thl::History;

namespace {

using Log = std::vector<std::string>;

/// Logs "undo <name>" / "redo <name>" so the order of a step is asserted exactly.
class LogEntry : public History::Entry {
public:
    LogEntry(Log& log, std::string name, std::size_t bytes = 1, const void* owner = nullptr)
        : m_log(log), m_name(std::move(name)), m_bytes(bytes) {
        m_owner = owner;
    }

    void undo() override { m_log.push_back("undo " + m_name); }
    void redo() override { m_log.push_back("redo " + m_name); }
    [[nodiscard]] std::size_t size_bytes() const override { return m_bytes; }

    Log& m_log;
    std::string m_name;
    std::size_t m_bytes;
};

/// A change of one key from m_before to m_after; merges a later change of the same key.
class ValueEntry final : public History::Entry {
public:
    ValueEntry(int& target, std::string key, int before, int after)
        : m_target(target), m_key(std::move(key)), m_before(before), m_after(after) {}

    void undo() override { m_target = m_before; }
    void redo() override { m_target = m_after; }
    [[nodiscard]] std::size_t size_bytes() const override { return 8; }
    bool merge(Entry& next) override {
        auto* const other = dynamic_cast<ValueEntry*>(&next);
        if (other == nullptr || other->m_key != m_key) { return false; }
        m_after = other->m_after;
        return true;
    }

    int& m_target;
    std::string m_key;
    int m_before;
    int m_after;
};

std::unique_ptr<History::Entry> entry(Log& log,
                                      const std::string& name,
                                      std::size_t bytes = 1,
                                      const void* owner = nullptr) {
    return std::make_unique<LogEntry>(log, name, bytes, owner);
}

/// Pushes what it holds when flushed and logs the flush.
class PendingRecorder final : public History::Recorder {
public:
    PendingRecorder(History& history, Log& log) : m_history(history), m_log(log) {
        m_history.add_recorder(this);
    }
    ~PendingRecorder() override { m_history.remove_recorder(this); }
    PendingRecorder(const PendingRecorder&) = delete;
    PendingRecorder& operator=(const PendingRecorder&) = delete;
    PendingRecorder(PendingRecorder&&) = delete;
    PendingRecorder& operator=(PendingRecorder&&) = delete;

    void flush() override {
        m_log.push_back("flush");
        for (auto& name : m_pending) { m_history.push(entry(m_log, name), name); }
        m_pending.clear();
    }

    History& m_history;
    Log& m_log;
    std::vector<std::string> m_pending;
};

class CountingListener final : public History::Listener {
public:
    explicit CountingListener(History& history) : m_history(history) {
        m_history.add_listener(this);
    }
    ~CountingListener() override { m_history.remove_listener(this); }
    CountingListener(const CountingListener&) = delete;
    CountingListener& operator=(const CountingListener&) = delete;
    CountingListener(CountingListener&&) = delete;
    CountingListener& operator=(CountingListener&&) = delete;

    void on_history_changed() override {
        ++m_calls;
        m_applying_seen = m_applying_seen || m_history.is_applying();
    }

    History& m_history;
    int m_calls = 0;
    bool m_applying_seen = false;
};

}  // namespace

TEST(History, NewHistoryIsEmptyAndClean) {
    History h;
    EXPECT_FALSE(h.can_undo());
    EXPECT_FALSE(h.can_redo());
    EXPECT_FALSE(h.undo());
    EXPECT_FALSE(h.redo());
    EXPECT_TRUE(h.is_clean());
    EXPECT_TRUE(h.is_history_thread());
    EXPECT_EQ(h.undo_name(), "");
}

TEST(History, UndoRunsAStepInReverseAndRedoForward) {
    History h;
    Log log;
    {
        History::Scope scope(h, "edit");
        h.push(entry(log, "a"));
        h.push(entry(log, "b"));
        h.push(entry(log, "c"));
        EXPECT_FALSE(h.can_undo());
    }
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_EQ(h.undo_name(), "edit");
    ASSERT_TRUE(h.undo());
    EXPECT_EQ(h.redo_name(), "edit");
    ASSERT_TRUE(h.redo());
    EXPECT_EQ(log, (Log{"undo c", "undo b", "undo a", "redo a", "redo b", "redo c"}));
}

TEST(History, NestedStepsMakeOneStep) {
    History h;
    Log log;
    h.begin_step("outer");
    h.push(entry(log, "a"));
    h.begin_step("inner");
    h.push(entry(log, "b"));
    h.end_step();
    EXPECT_TRUE(h.is_step_open());
    h.push(entry(log, "c"));
    h.end_step();
    EXPECT_FALSE(h.is_step_open());

    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_EQ(h.undo_name(), "outer");
    ASSERT_TRUE(h.undo());
    EXPECT_EQ(log, (Log{"undo c", "undo b", "undo a"}));
}

TEST(History, EmptyStepIsDiscarded) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.undo();
    { History::Scope scope(h, "nothing"); }
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_TRUE(h.can_redo());  // an empty step does not drop the redo side
}

TEST(History, StepTakesTheFirstEntrysNameWhenUnnamed) {
    History h;
    Log log;
    {
        History::Scope scope(h, "");
        h.push(entry(log, "a"), "first");
        h.push(entry(log, "b"), "second");
    }
    EXPECT_EQ(h.undo_name(), "first");
}

TEST(History, NewStepDropsTheRedoSide) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.push(entry(log, "b"), "b");
    h.undo();
    EXPECT_TRUE(h.can_redo());
    h.push(entry(log, "c"), "c");
    EXPECT_FALSE(h.can_redo());
    EXPECT_EQ(h.num_steps(), 2U);
    EXPECT_EQ(h.undo_name(), "c");

    h.undo();
    h.undo();
    {
        History::Scope scope(h, "d");
        h.push(entry(log, "d"));
    }
    EXPECT_FALSE(h.can_redo());
    EXPECT_EQ(h.num_steps(), 1U);
}

TEST(History, LoneWritesMerge) {
    History h;
    int value = 0;
    h.push(std::make_unique<ValueEntry>(value, "k", 0, 1), "k");
    h.push(std::make_unique<ValueEntry>(value, "k", 1, 2), "k");
    h.push(std::make_unique<ValueEntry>(value, "k", 2, 3), "k");
    value = 3;
    EXPECT_EQ(h.num_steps(), 1U);
    h.undo();
    EXPECT_EQ(value, 0);
    h.redo();
    EXPECT_EQ(value, 3);

    // Another key does not merge.
    h.push(std::make_unique<ValueEntry>(value, "other", 0, 1), "other");
    EXPECT_EQ(h.num_steps(), 2U);
}

TEST(History, NoMergeAfterUndoRedoMarkCleanOrAClosedStep) {
    int value = 0;
    auto push = [&value](History& h, int before, int after) {
        h.push(std::make_unique<ValueEntry>(value, "k", before, after), "k");
    };
    {
        History h;
        push(h, 0, 1);
        push(h, 1, 2);
        h.undo();
        h.redo();
        push(h, 2, 3);
        EXPECT_EQ(h.num_steps(), 2U);
    }
    {
        History h;
        push(h, 0, 1);
        EXPECT_FALSE(h.redo());  // a redo with nothing to apply still ends the merge
        push(h, 1, 2);
        EXPECT_EQ(h.num_steps(), 2U);
    }
    {
        History h;
        push(h, 0, 1);
        h.mark_clean();
        push(h, 1, 2);
        EXPECT_EQ(h.num_steps(), 2U);
    }
    {
        History h;
        {
            History::Scope scope(h, "step");
            push(h, 0, 1);
        }
        push(h, 1, 2);
        EXPECT_EQ(h.num_steps(), 2U);
    }
    {
        History h;
        Log log;
        push(h, 0, 1);
        {
            History::Scope scope(h, "step");
            h.push(entry(log, "a"));
            h.push(entry(log, "b"));  // inside a step: appended, never merged
        }
        EXPECT_EQ(h.num_steps(), 2U);
        h.undo();
        EXPECT_EQ(log, (Log{"undo b", "undo a"}));
    }
}

TEST(History, MergeRereadsTheSize) {
    class Growing final : public History::Entry {
    public:
        void undo() override {}
        void redo() override {}
        [[nodiscard]] std::size_t size_bytes() const override { return m_bytes; }
        bool merge(Entry& /*next*/) override {
            m_bytes += 100;
            return true;
        }
        std::size_t m_bytes = 10;
    };
    History h;
    h.push(std::make_unique<Growing>());
    EXPECT_EQ(h.num_bytes(), 10U);
    h.push(std::make_unique<Growing>());
    EXPECT_EQ(h.num_bytes(), 110U);
}

TEST(History, SuspendedAndApplyingPushesAreDropped) {
    History h;
    Log log;
    {
        History::Suspend suspend(h);
        EXPECT_TRUE(h.is_suspended());
        h.push(entry(log, "dropped"), "dropped");
        h.push("fn", [] {}, [] {});
    }
    EXPECT_FALSE(h.is_suspended());
    EXPECT_EQ(h.num_steps(), 0U);

    bool applying_seen = false;
    h.push(
        "outer",
        [&] {
            applying_seen = h.is_applying();
            h.push(entry(log, "inner"), "inner");
            EXPECT_FALSE(h.undo());
        },
        [&] { h.push(entry(log, "inner"), "inner"); });
    ASSERT_TRUE(h.undo());
    EXPECT_TRUE(applying_seen);
    EXPECT_FALSE(h.is_applying());
    EXPECT_EQ(h.num_steps(), 1U);
    ASSERT_TRUE(h.redo());
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_TRUE(log.empty());
}

TEST(History, FunctionEntriesKeepTheOrder) {
    History h;
    Log log;
    {
        History::Scope scope(h, "mixed");
        h.push(entry(log, "a"));
        h.push(
            "fn",
            [&log] { log.emplace_back("undo fn"); },
            [&log] { log.emplace_back("redo fn"); });
        h.push(entry(log, "b"));
    }
    h.undo();
    h.redo();
    EXPECT_EQ(log, (Log{"undo b", "undo fn", "undo a", "redo a", "redo fn", "redo b"}));

    // Lone function entries are steps of their own, never merged.
    h.push("x", [] {}, [] {});
    h.push("x", [] {}, [] {});
    EXPECT_EQ(h.num_steps(), 3U);
    EXPECT_EQ(h.undo_name(), "x");
    EXPECT_GT(h.num_bytes(), 0U);
}

TEST(History, StepLimitDropsTheOldest) {
    History h;
    Log log;
    h.set_limits(3, 1000);
    for (const char* name : {"a", "b", "c", "d", "e"}) { h.push(entry(log, name), name); }
    EXPECT_EQ(h.num_steps(), 3U);
    while (h.undo()) {}
    EXPECT_EQ(log, (Log{"undo e", "undo d", "undo c"}));

    // Redo steps count, but only undo steps are dropped.
    h.set_limits(1, 1000);
    EXPECT_EQ(h.num_steps(), 3U);
    h.redo();
    EXPECT_EQ(h.num_steps(), 2U);  // the oldest (c) went, d and e remain
    EXPECT_EQ(h.redo_name(), "d");
}

TEST(History, ByteLimitDropsTheOldestNeverTheNewest) {
    History h;
    Log log;
    h.set_limits(100, 100);
    h.push(entry(log, "a", 40), "a");
    h.push(entry(log, "b", 40), "b");
    EXPECT_EQ(h.num_steps(), 2U);
    h.push(entry(log, "c", 40), "c");
    EXPECT_EQ(h.num_steps(), 2U);
    EXPECT_EQ(h.num_bytes(), 80U);
    h.push(entry(log, "huge", 1000), "huge");
    EXPECT_EQ(h.num_steps(), 1U);  // the newest stays although it alone is too large
    EXPECT_EQ(h.undo_name(), "huge");
    EXPECT_EQ(h.num_bytes(), 1000U);
}

TEST(History, ApplyRereadsTheSize) {
    class Swapping final : public History::Entry {
    public:
        void undo() override { m_bytes = 550; }
        void redo() override { m_bytes = 10; }
        [[nodiscard]] std::size_t size_bytes() const override { return m_bytes; }
        std::size_t m_bytes = 10;
    };
    History h;
    Log log;
    h.set_limits(100, 600);
    h.push(entry(log, "old", 50), "old");
    h.push(std::make_unique<Swapping>(), "swap");
    EXPECT_EQ(h.num_bytes(), 60U);
    h.push(entry(log, "x", 10), "x");
    h.undo();  // x
    h.undo();  // swap grows to 550: 50 + 550 + 10 > 600, "old" goes
    EXPECT_EQ(h.num_bytes(), 560U);
    EXPECT_EQ(h.num_steps(), 2U);
    EXPECT_FALSE(h.can_undo());
}

TEST(History, CleanPointAcrossUndoAndRedo) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    EXPECT_FALSE(h.is_clean());
    h.mark_clean();
    EXPECT_TRUE(h.is_clean());
    h.push(entry(log, "b"), "b");
    EXPECT_FALSE(h.is_clean());
    h.undo();
    EXPECT_TRUE(h.is_clean());
    h.undo();
    EXPECT_FALSE(h.is_clean());
    h.redo();
    EXPECT_TRUE(h.is_clean());
}

TEST(History, CleanPointUnreachableAfterDroppedRedo) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.push(entry(log, "b"), "b");
    h.mark_clean();
    h.undo();
    h.push(entry(log, "c"), "c");  // drops b, which held the mark
    EXPECT_FALSE(h.is_clean());
    h.undo();
    EXPECT_FALSE(h.is_clean());
    h.undo();
    EXPECT_FALSE(h.is_clean());

    // A mark below the dropped redo side stays.
    History g;
    g.push(entry(log, "a"), "a");
    g.mark_clean();
    g.push(entry(log, "b"), "b");
    g.undo();
    g.push(entry(log, "c"), "c");
    g.undo();
    EXPECT_TRUE(g.is_clean());

    // The bottom stays reachable when the redo side is dropped.
    History bottom;
    bottom.push(entry(log, "a"), "a");
    bottom.undo();
    bottom.push(entry(log, "b"), "b");
    bottom.undo();
    EXPECT_TRUE(bottom.is_clean());
}

TEST(History, CleanPointAcrossTrim) {
    History h;
    Log log;
    h.set_limits(2, 1000);
    h.push(entry(log, "a"), "a");
    h.mark_clean();
    h.push(entry(log, "b"), "b");
    h.undo();
    EXPECT_TRUE(h.is_clean());
    h.redo();
    h.push(entry(log, "c"), "c");  // trims a, the step below the mark: the mark is the bottom now
    EXPECT_FALSE(h.is_clean());
    while (h.undo()) {}
    EXPECT_TRUE(h.is_clean());
    h.redo();
    h.redo();
    h.push(entry(log, "d"), "d");  // trims b: the state the mark names is gone
    while (h.undo()) {}
    EXPECT_FALSE(h.is_clean());

    // A clean bottom becomes unreachable when the oldest step is trimmed.
    History bottom;
    bottom.set_limits(1, 1000);
    bottom.push(entry(log, "a"), "a");
    bottom.push(entry(log, "b"), "b");
    bottom.undo();
    EXPECT_FALSE(bottom.is_clean());

    // A mark above the trimmed step survives.
    History above;
    above.set_limits(2, 1000);
    above.push(entry(log, "a"), "a");
    above.push(entry(log, "b"), "b");
    above.mark_clean();
    above.push(entry(log, "c"), "c");  // trims a
    above.undo();
    EXPECT_TRUE(above.is_clean());
}

TEST(History, ClearLeavesACleanEmptyHistory) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.push(entry(log, "b"), "b");
    h.undo();
    h.clear();
    EXPECT_EQ(h.num_steps(), 0U);
    EXPECT_EQ(h.num_bytes(), 0U);
    EXPECT_FALSE(h.can_undo());
    EXPECT_FALSE(h.can_redo());
    EXPECT_TRUE(h.is_clean());
    h.push(entry(log, "c"), "c");
    h.undo();
    EXPECT_TRUE(h.is_clean());
}

TEST(History, RemoveEntries) {
    History h;
    Log log;
    int owner_a = 0;
    int owner_b = 0;
    {
        History::Scope scope(h, "mixed");
        h.push(entry(log, "a1", 1, &owner_a));
        h.push(entry(log, "b1", 1, &owner_b));
    }
    h.push(entry(log, "a2", 1, &owner_a), "a2");
    h.push(entry(log, "b2", 1, &owner_b), "b2");
    h.push(entry(log, "a3", 1, &owner_a), "a3");
    h.undo();  // a3 on the redo side
    log.clear();

    h.remove_entries(&owner_a);
    EXPECT_EQ(h.num_steps(), 2U);  // a2 and a3 were alone in their steps
    EXPECT_FALSE(h.can_redo());
    EXPECT_EQ(h.num_bytes(), 2U);
    EXPECT_EQ(h.undo_name(), "b2");
    while (h.undo()) {}
    EXPECT_EQ(log, (Log{"undo b2", "undo b1"}));
}

TEST(History, RemoveEntriesNextToTheMark) {
    Log log;
    int owner = 0;
    {
        History h;
        h.push(entry(log, "a"), "a");
        h.mark_clean();
        h.push(entry(log, "b", 1, &owner), "b");  // the step above the mark
        h.remove_entries(&owner);
        EXPECT_FALSE(h.is_clean());
    }
    {
        History h;
        h.push(entry(log, "a", 1, &owner), "a");
        h.mark_clean();  // the step below the mark: applied there and applied now
        h.push(entry(log, "b"), "b");
        h.remove_entries(&owner);
        EXPECT_FALSE(h.is_clean());
        h.undo();
        EXPECT_TRUE(h.is_clean());  // the mark moved to the bottom
    }
    {
        History h;
        h.push(entry(log, "a", 1, &owner), "a");
        h.mark_clean();
        h.undo();  // a is undone for good, the marked state had it applied
        h.remove_entries(&owner);
        h.push(entry(log, "b"), "b");
        h.undo();
        EXPECT_FALSE(h.is_clean());
    }
    {
        History h;
        h.push(entry(log, "a"), "a");
        h.mark_clean();
        h.push(entry(log, "b"), "b");
        h.push(entry(log, "x", 1, &owner), "x");  // not next to the mark, applied for good
        h.remove_entries(&owner);
        h.undo();
        EXPECT_FALSE(h.is_clean());
    }
    {
        History h;
        h.push(entry(log, "a", 1, &owner), "a");
        h.push(entry(log, "b"), "b");
        h.push(entry(log, "c"), "c");
        h.mark_clean();  // far from a
        h.remove_entries(&owner);
        EXPECT_TRUE(h.is_clean());
        EXPECT_EQ(h.num_steps(), 2U);
    }
}

TEST(History, RemoveEntriesOfAnOwnerWithoutEntriesChangesNothing) {
    History h;
    Log log;
    int owner = 0;
    int stranger = 0;
    CountingListener listener(h);
    h.push(entry(log, "a", 1, &owner), "a");
    h.push("b", [&] { log.emplace_back("undo b"); }, [&] { log.emplace_back("redo b"); });
    const int calls = listener.m_calls;

    h.remove_entries(&stranger);
    h.remove_entries(nullptr);  // the function entry has no owner and stays
    EXPECT_EQ(listener.m_calls, calls);
    EXPECT_EQ(h.num_steps(), 2U);
    EXPECT_GT(h.num_bytes(), 0U);
    EXPECT_EQ(h.undo_name(), "b");
    while (h.undo()) {}
    EXPECT_EQ(log, (Log{"undo b", "undo a"}));
}

TEST(History, SetLimitsDuringAnApplyTrimsAfterIt) {
    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.push(entry(log, "b"), "b");
    {
        History::Scope scope(h, "step");
        h.push(entry(log, "c"));
        h.push("limits", [] {}, [&] { h.set_limits(1, 1000); });
        h.push(entry(log, "d"));
    }
    ASSERT_TRUE(h.undo());
    ASSERT_TRUE(h.redo());
    EXPECT_EQ(log, (Log{"undo d", "undo c", "redo c", "redo d"}));  // the whole step ran
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_EQ(h.undo_name(), "step");
}

TEST(History, MergeThatLeavesTheEntryEmptyRemovesTheStep) {
    class Toggle final : public History::Entry {
    public:
        Toggle(int before, int after) : m_before(before), m_after(after) {}
        void undo() override {}
        void redo() override {}
        [[nodiscard]] std::size_t size_bytes() const override { return 8; }
        bool merge(Entry& next) override {
            m_after = dynamic_cast<Toggle&>(next).m_after;
            return true;
        }
        [[nodiscard]] bool is_empty() const override { return m_before == m_after; }
        int m_before;
        int m_after;
    };

    History h;
    Log log;
    h.push(entry(log, "a"), "a");
    h.mark_clean();
    h.push(std::make_unique<Toggle>(0, 1), "toggle");
    EXPECT_FALSE(h.is_clean());
    h.push(std::make_unique<Toggle>(1, 2), "toggle");
    EXPECT_EQ(h.num_steps(), 2U);
    h.push(std::make_unique<Toggle>(2, 0), "toggle");  // back on its start
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_EQ(h.num_bytes(), 1U);
    EXPECT_EQ(h.undo_name(), "a");
    EXPECT_TRUE(h.is_clean());
    h.push(std::make_unique<Toggle>(0, 1), "toggle");  // a new step, nothing to merge into
    EXPECT_EQ(h.num_steps(), 2U);
}

TEST(History, NoFlushWhileSuspended) {
    History h;
    Log log;
    PendingRecorder recorder(h, log);
    recorder.m_pending = {"gesture"};
    {
        History::Suspend suspend(h);
        h.begin_step("step");
        h.end_step();
        h.mark_clean();
        EXPECT_FALSE(h.undo());
    }
    EXPECT_TRUE(log.empty());  // never flushed: the push would have been dropped
    ASSERT_EQ(recorder.m_pending.size(), 1U);

    h.begin_step("step");
    h.end_step();
    EXPECT_EQ(h.num_steps(), 1U);
    EXPECT_EQ(h.undo_name(), "gesture");
}

TEST(History, RefusedUndoInAnOpenStepDoesNotFlush) {
    History h;
    Log log;
    PendingRecorder recorder(h, log);
    h.push(entry(log, "a"), "a");
    log.clear();
    h.begin_step("step");  // flushes, nothing pending
    recorder.m_pending = {"held"};
    log.clear();
    EXPECT_FALSE(h.undo());
    EXPECT_FALSE(h.redo());
    EXPECT_TRUE(log.empty());
    ASSERT_EQ(recorder.m_pending.size(), 1U);
    h.end_step();
    EXPECT_EQ(h.undo_name(), "step");  // held joined the step at its end
}

TEST(History, ThrowingListenerDoesNotSilenceTheOthers) {
    class Thrower final : public History::Listener {
    public:
        void on_history_changed() override {
            if (m_throw) { throw std::runtime_error("boom"); }
        }
        bool m_throw = true;
    };

    History h;
    Log log;
    Thrower thrower;
    h.add_listener(&thrower);
    CountingListener listener(h);
    EXPECT_THROW(h.push(entry(log, "a"), "a"), std::runtime_error);
    thrower.m_throw = false;
    h.push(entry(log, "b"), "b");
    EXPECT_EQ(listener.m_calls, 1);
    h.remove_listener(&thrower);
}

TEST(History, RemoveEntriesDuringAnApplyRunsAfterIt) {
    History h;
    Log log;
    int owner = 0;
    h.push(entry(log, "a", 1, &owner), "a");
    {
        History::Scope scope(h, "step");
        h.push(entry(log, "b", 1, &owner));
        h.push("remover", [&] { h.remove_entries(&owner); }, [] {});
        h.push(entry(log, "c", 1, &owner));
    }
    ASSERT_TRUE(h.undo());
    EXPECT_EQ(log, (Log{"undo c", "undo b"}));  // the whole step ran
    EXPECT_EQ(h.num_steps(), 1U);               // a went; the step keeps the function entry
    EXPECT_FALSE(h.can_undo());
    ASSERT_TRUE(h.can_redo());
    EXPECT_EQ(h.redo_name(), "step");
    ASSERT_TRUE(h.redo());
    EXPECT_EQ(log, (Log{"undo c", "undo b"}));
}

TEST(History, FlushOrderAroundSteps) {
    History h;
    Log log;
    PendingRecorder recorder(h, log);

    recorder.m_pending = {"gesture"};
    h.begin_step("step");  // pending becomes its own step first
    EXPECT_EQ(h.num_steps(), 1U);
    h.push(entry(log, "x"));
    recorder.m_pending = {"held"};
    h.end_step();  // held joins the step
    EXPECT_EQ(h.num_steps(), 2U);
    EXPECT_EQ(h.undo_name(), "step");

    log.clear();
    ASSERT_TRUE(h.undo());
    EXPECT_EQ(log, (Log{"flush", "undo held", "undo x"}));
}

TEST(History, UndoFlushesFirst) {
    History h;
    Log log;
    PendingRecorder recorder(h, log);
    h.push(entry(log, "a"), "a");

    recorder.m_pending = {"gesture"};
    ASSERT_TRUE(h.undo());  // the flushed gesture is the step undone
    EXPECT_EQ(log, (Log{"flush", "undo gesture"}));
    EXPECT_EQ(h.undo_name(), "a");

    // A flush that pushes drops the redo side, so redo has nothing to apply.
    log.clear();
    recorder.m_pending = {"late"};
    EXPECT_FALSE(h.redo());
    EXPECT_EQ(log, (Log{"flush"}));
    EXPECT_EQ(h.undo_name(), "late");

    // undo() while a step is open flushes into the step and is refused.
    log.clear();
    h.begin_step("open");
    recorder.m_pending = {"inside"};
    EXPECT_FALSE(h.undo());
    h.end_step();
    EXPECT_EQ(h.undo_name(), "open");

    // mark_clean() flushes before it marks.
    recorder.m_pending = {"before mark"};
    h.mark_clean();
    EXPECT_EQ(h.undo_name(), "before mark");
    EXPECT_TRUE(h.is_clean());
}

TEST(History, ThrowingEntryIsLoggedAndTheRestRuns) {
    History h;
    Log log;
    {
        History::Scope scope(h, "step");
        h.push(entry(log, "a"));
        h.push("throws", [] { throw std::runtime_error("boom"); }, [] { throw 1; });
        h.push(entry(log, "b"));
    }
    EXPECT_TRUE(h.undo());
    EXPECT_FALSE(h.is_applying());
    EXPECT_TRUE(h.redo());
    EXPECT_FALSE(h.is_applying());
    EXPECT_EQ(log, (Log{"undo b", "undo a", "redo a", "redo b"}));
}

TEST(History, ListenerCalledOncePerOperation) {
    History h;
    Log log;
    CountingListener listener(h);
    PendingRecorder recorder(h, log);

    h.push(entry(log, "a"), "a");
    EXPECT_EQ(listener.m_calls, 1);

    {
        History::Scope scope(h, "step");
        h.push(entry(log, "b"));
        h.push(entry(log, "c"));
        EXPECT_EQ(listener.m_calls, 1);
    }
    EXPECT_EQ(listener.m_calls, 2);

    recorder.m_pending = {"g"};
    h.undo();  // a flush that pushes and the undo: one call
    EXPECT_EQ(listener.m_calls, 3);
    EXPECT_FALSE(listener.m_applying_seen);

    h.redo();
    EXPECT_EQ(listener.m_calls, 4);
    h.mark_clean();
    EXPECT_EQ(listener.m_calls, 5);
    h.mark_clean();  // already clean
    EXPECT_EQ(listener.m_calls, 5);

    EXPECT_FALSE(h.redo());  // nothing to apply
    EXPECT_EQ(listener.m_calls, 5);

    {
        History::Suspend suspend(h);
        h.push(entry(log, "dropped"));
    }
    EXPECT_EQ(listener.m_calls, 5);

    h.clear();
    EXPECT_EQ(listener.m_calls, 6);
    h.clear();  // nothing to clear
    EXPECT_EQ(listener.m_calls, 6);
}

TEST(History, Generation) {
    History h;
    Log log;
    const auto g0 = h.generation();
    h.push(entry(log, "a"), "a");
    {
        History::Scope scope(h, "s");
        h.push(entry(log, "b"));
    }
    EXPECT_EQ(h.generation(), g0);
    h.undo();
    EXPECT_EQ(h.generation(), g0 + 1);
    h.redo();
    EXPECT_EQ(h.generation(), g0 + 2);
    EXPECT_FALSE(h.redo());
    EXPECT_EQ(h.generation(), g0 + 2);
    h.mark_clean();
    EXPECT_EQ(h.generation(), g0 + 3);
    h.clear();
    EXPECT_EQ(h.generation(), g0 + 4);
}

TEST(History, BindToCurrentThread) {
    History h;
    bool other_before = true;
    bool other_after = false;
    std::thread([&] {
        other_before = h.is_history_thread();
        h.bind_to_current_thread();
        other_after = h.is_history_thread();
    }).join();
    EXPECT_FALSE(other_before);
    EXPECT_TRUE(other_after);
    EXPECT_FALSE(h.is_history_thread());
    h.bind_to_current_thread();
    EXPECT_TRUE(h.is_history_thread());
}
